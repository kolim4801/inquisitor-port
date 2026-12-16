/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "render/gl_present.h"
#include "render/xbr_gl.h"
#include "render/xbr_cpu.h"

#if defined(__APPLE__) || defined(_WIN32)
#include <SDL_opengl.h>
#else
#ifndef SDL_USE_BUILTIN_OPENGL_DEFINITIONS
#define SDL_USE_BUILTIN_OPENGL_DEFINITIONS 1
#endif
#include <SDL_opengles2.h>
#endif
#include <SDL.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define GL_PROCS(X) \
 X(void, ActiveTexture, (GLenum)) X(void, AttachShader, (GLuint, GLuint)) \
 X(void, BindAttribLocation, (GLuint, GLuint, const GLchar *)) \
 X(void, BindBuffer, (GLenum, GLuint)) X(void, BindTexture, (GLenum, GLuint)) \
 X(void, BlendFunc, (GLenum, GLenum)) X(void, BufferData, (GLenum, GLsizeiptr, const void *, GLenum)) \
 X(void, Clear, (GLbitfield)) X(void, ClearColor, (GLfloat, GLfloat, GLfloat, GLfloat)) \
 X(void, CompileShader, (GLuint)) X(GLuint, CreateProgram, (void)) X(GLuint, CreateShader, (GLenum)) \
 X(void, DeleteBuffers, (GLsizei, const GLuint *)) X(void, DeleteProgram, (GLuint)) \
 X(void, DeleteShader, (GLuint)) X(void, DeleteTextures, (GLsizei, const GLuint *)) \
 X(void, Disable, (GLenum)) X(void, DrawArrays, (GLenum, GLint, GLsizei)) \
 X(void, Enable, (GLenum)) X(void, EnableVertexAttribArray, (GLuint)) \
 X(void, GenBuffers, (GLsizei, GLuint *)) X(void, GenTextures, (GLsizei, GLuint *)) \
 X(GLenum, GetError, (void)) X(void, GetProgramiv, (GLuint, GLenum, GLint *)) \
 X(void, GetShaderiv, (GLuint, GLenum, GLint *)) X(void, GetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) \
 X(const GLubyte *, GetString, (GLenum)) X(GLint, GetUniformLocation, (GLuint, const GLchar *)) \
 X(void, LinkProgram, (GLuint)) X(void, PixelStorei, (GLenum, GLint)) \
 X(void, ReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *)) \
 X(void, ShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *)) \
 X(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *)) \
 X(void, TexParameteri, (GLenum, GLenum, GLint)) \
 X(void, TexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *)) \
 X(void, Uniform1i, (GLint, GLint)) X(void, Uniform4f, (GLint, GLfloat, GLfloat, GLfloat, GLfloat)) \
 X(void, UseProgram, (GLuint)) X(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *)) \
 X(void, Viewport, (GLint, GLint, GLsizei, GLsizei))
#define FBO_PROCS(X) \
 X(void, GenFramebuffers, (GLsizei, GLuint *)) X(void, DeleteFramebuffers, (GLsizei, const GLuint *)) \
 X(void, BindFramebuffer, (GLenum, GLuint)) X(GLenum, CheckFramebufferStatus, (GLenum)) \
 X(void, FramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint))
#define DECL(ret, name, args) ret (APIENTRY *name) args;
struct gl_api { GL_PROCS(DECL) FBO_PROCS(DECL) };
#undef DECL

struct inq_gl_presenter {
    SDL_Window *win; SDL_GLContext ctx; struct gl_api gl;
    struct inq_display_opts opts;
    struct inq_xbr_gl *xbr; bool xbr_tried, curve_active, fbo_available, fbo_failed;
    GLuint prog, vbo, game_tex, border_tex[2], fbo, fbo_tex;
    GLint u_tex, u_dst, u_src, u_crt, u_scan_rect;
    int32_t fbo_w, fbo_h, tex_w, tex_h;
    uint8_t *scaled_buf; size_t scaled_cap;
    const uint8_t *border[2]; int32_t bw[2], bh[2];
    int32_t border_tex_w[2], border_tex_h[2];
    uint32_t gen; bool visible, border_dirty;
};

static bool load_proc(void *dst, size_t sz, const char *name)
{
    void *p = SDL_GL_GetProcAddress(name);
    if (!p || sz != sizeof p) return false;
    memcpy(dst, &p, sizeof p);
    return true;
}

static const char kVs[] =
    "attribute vec2 a_p; uniform vec4 u_dst; uniform vec4 u_src; varying vec2 v_uv;\n"
    "void main() { v_uv = u_src.xy + a_p * u_src.zw; gl_Position = vec4(u_dst.xy + a_p * u_dst.zw, 0.0, 1.0); }\n";
static const char kFsFrame[] =
    "#ifdef GL_ES\n#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#else\nprecision mediump float;\n#endif\n#endif\n"
    "varying vec2 v_uv; uniform sampler2D u_tex; uniform vec4 u_crt; uniform vec4 u_scan_rect;\n"
    "void main() {\n"
    " vec2 sample_uv = v_uv; float screen = 1.0;\n"
    " if (u_crt.z > 0.0) { vec2 p = v_uv * 2.0 - 1.0; vec2 q = p * (1.0 + u_crt.z * p.yx * p.yx);"
    " sample_uv = q * 0.5 + 0.5; vec2 edge = 1.0 - abs(q); screen = smoothstep(0.0, u_crt.w, min(edge.x, edge.y)); }\n"
    " vec3 rgb = texture2D(u_tex, sample_uv).rgb;\n"
    " if (u_crt.x > 0.0 && all(greaterThanEqual(sample_uv, u_scan_rect.xy)) && all(lessThanEqual(sample_uv, u_scan_rect.xy + u_scan_rect.zw))) {"
    " float y = (sample_uv.y - u_scan_rect.y) / u_scan_rect.w; rgb *= 1.0 - u_crt.x * (0.5 - 0.5 * cos(y * u_crt.y * 6.2831853)); }\n"
    " gl_FragColor = vec4(rgb * screen, 1.0); }\n";

static GLuint shader(struct gl_api *g, GLenum type, const char *source)
{
    GLuint s = g->CreateShader(type); GLint ok = 0;
    if (!s) return 0;
    g->ShaderSource(s, 1, &source, NULL); g->CompileShader(s);
    g->GetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[1024]; GLsizei n = 0; g->GetShaderInfoLog(s, sizeof log - 1, &n, log); log[n >= 0 && n < (GLsizei)sizeof log ? n : 0] = '\0'; fprintf(stderr, "GL shader: %s\n", log); g->DeleteShader(s); return 0; }
    return s;
}
static void texture_params(struct gl_api *g, GLint filter)
{
    g->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    g->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    g->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    g->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}
static void game_filter(struct inq_gl_presenter *p)
{
    GLint f = p->opts.filter == INQ_FILTER_LINEAR || (p->opts.filter == INQ_FILTER_XBR && !p->xbr) ? GL_LINEAR : GL_NEAREST;
    p->gl.BindTexture(GL_TEXTURE_2D, p->game_tex); texture_params(&p->gl, f);
}
struct inq_gl_presenter *inq_gl_present_create(SDL_Window *win, const struct inq_display_opts *opts, bool vsync)
{
    static const GLfloat quad[] = {0,0, 1,0, 0,1, 1,1};
    struct inq_gl_presenter *p; GLuint vs = 0, fs = 0; GLint ok = 0;
    if (!win || !opts || getenv("INQ_TEST_GLES_FAIL")) return NULL;
    p = calloc(1, sizeof *p); if (!p) return NULL;
    p->win = win; p->opts = *opts; p->ctx = SDL_GL_CreateContext(win);
    if (!p->ctx || SDL_GL_MakeCurrent(win, p->ctx) != 0) goto fail;
#define LOAD(ret, name, args) if (!load_proc(&p->gl.name, sizeof p->gl.name, "gl" #name)) goto fail;
    GL_PROCS(LOAD)
#undef LOAD
    p->fbo_available = true;
#define LOAD_FBO(ret, name, args) if (!load_proc(&p->gl.name, sizeof p->gl.name, "gl" #name) && !load_proc(&p->gl.name, sizeof p->gl.name, "gl" #name "EXT")) p->fbo_available = false;
    FBO_PROCS(LOAD_FBO)
#undef LOAD_FBO
    vs = shader(&p->gl, GL_VERTEX_SHADER, kVs); fs = shader(&p->gl, GL_FRAGMENT_SHADER, kFsFrame);
    if (!vs || !fs) goto fail;
    p->prog = p->gl.CreateProgram(); if (!p->prog) goto fail;
    p->gl.AttachShader(p->prog, vs); p->gl.AttachShader(p->prog, fs);
    p->gl.BindAttribLocation(p->prog, 0, "a_p"); p->gl.LinkProgram(p->prog);
    p->gl.GetProgramiv(p->prog, GL_LINK_STATUS, &ok);
    p->gl.DeleteShader(vs); vs = 0; p->gl.DeleteShader(fs); fs = 0;
    if (!ok) goto fail;
    p->u_tex = p->gl.GetUniformLocation(p->prog, "u_tex");
    p->u_dst = p->gl.GetUniformLocation(p->prog, "u_dst");
    p->u_src = p->gl.GetUniformLocation(p->prog, "u_src");
    p->u_crt = p->gl.GetUniformLocation(p->prog, "u_crt");
    p->u_scan_rect = p->gl.GetUniformLocation(p->prog, "u_scan_rect");
    p->gl.GenBuffers(1, &p->vbo); p->gl.BindBuffer(GL_ARRAY_BUFFER, p->vbo);
    p->gl.BufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
    p->gl.GenTextures(1, &p->game_tex); p->gl.GenTextures(2, p->border_tex);
    if (!p->vbo || !p->game_tex || !p->border_tex[0] || !p->border_tex[1] || p->gl.GetError() != GL_NO_ERROR) goto fail;
    game_filter(p); p->border_dirty = true; (void)SDL_GL_SetSwapInterval(vsync ? 1 : 0);
    return p;
fail:
    if (vs && p->gl.DeleteShader) p->gl.DeleteShader(vs);
    if (fs && p->gl.DeleteShader) p->gl.DeleteShader(fs);
    inq_gl_present_destroy(p); return NULL;
}
void inq_gl_present_destroy(struct inq_gl_presenter *p)
{
    if (!p) return;
    if (p->ctx && SDL_GL_MakeCurrent(p->win, p->ctx) == 0) {
        if (p->xbr) inq_xbr_gl_destroy(p->xbr);
        if (p->fbo && p->gl.DeleteFramebuffers) p->gl.DeleteFramebuffers(1, &p->fbo);
        if (p->gl.DeleteTextures) { if (p->fbo_tex) p->gl.DeleteTextures(1, &p->fbo_tex); if (p->game_tex) p->gl.DeleteTextures(1, &p->game_tex); p->gl.DeleteTextures(2, p->border_tex); }
        if (p->vbo && p->gl.DeleteBuffers) p->gl.DeleteBuffers(1, &p->vbo);
        if (p->prog && p->gl.DeleteProgram) p->gl.DeleteProgram(p->prog);
    }
    if (p->ctx) SDL_GL_DeleteContext(p->ctx);
    free(p->scaled_buf);
    free(p);
}
void inq_gl_present_set_opts(struct inq_gl_presenter *p, const struct inq_display_opts *opts)
{
    if (!p || !opts) return;
    p->opts = *opts;
    if (SDL_GL_MakeCurrent(p->win, p->ctx) == 0) game_filter(p);
}
bool inq_gl_present_prepare_xbr(struct inq_gl_presenter *p)
{
    if (!p) return false;
    if (!p->xbr_tried && SDL_GL_MakeCurrent(p->win, p->ctx) == 0) { p->xbr_tried = true; p->xbr = inq_xbr_gl_create(); game_filter(p); }
    return p->xbr != NULL;
}
bool inq_gl_present_is_xbr_gpu(const struct inq_gl_presenter *p) { return p && p->opts.filter == INQ_FILTER_XBR && p->xbr; }
bool inq_gl_present_is_curve_active(const struct inq_gl_presenter *p) { return p && p->curve_active; }
void inq_gl_present_set_borders(struct inq_gl_presenter *p, const uint8_t *l, int32_t lw, int32_t lh, const uint8_t *r, int32_t rw, int32_t rh, uint32_t gen, bool visible)
{
    if (!p) return;
    if (p->border[0] != l || p->border[1] != r || p->bw[0] != lw || p->bh[0] != lh || p->bw[1] != rw || p->bh[1] != rh || p->gen != gen || p->visible != visible) p->border_dirty = true;
    p->border[0] = l; p->border[1] = r; p->bw[0] = lw; p->bh[0] = lh; p->bw[1] = rw; p->bh[1] = rh; p->gen = gen; p->visible = visible;
}
static bool framebuffer(struct inq_gl_presenter *p, int32_t w, int32_t h)
{
    struct gl_api *g = &p->gl;
    if (!p->fbo_available || p->fbo_failed) return false;
    if (!p->fbo) { g->GenFramebuffers(1, &p->fbo); g->GenTextures(1, &p->fbo_tex); }
    if (!p->fbo || !p->fbo_tex) { p->fbo_failed = true; return false; }
    if (p->fbo_w != w || p->fbo_h != h) {
        g->BindTexture(GL_TEXTURE_2D, p->fbo_tex); texture_params(g, GL_LINEAR);
        g->TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        g->BindFramebuffer(GL_FRAMEBUFFER, p->fbo);
        g->FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, p->fbo_tex, 0);
        if (g->CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE || g->GetError() != GL_NO_ERROR) {
            g->BindFramebuffer(GL_FRAMEBUFFER, 0); p->fbo_w = p->fbo_h = 0; p->fbo_failed = true; return false;
        }
        p->fbo_w = w; p->fbo_h = h;
    }
    g->BindFramebuffer(GL_FRAMEBUFFER, p->fbo); return true;
}
static void bind_quad(struct inq_gl_presenter *p)
{
    p->gl.BindBuffer(GL_ARRAY_BUFFER, p->vbo);
    p->gl.EnableVertexAttribArray(0);
    p->gl.VertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, NULL);
}
static void frame(struct inq_gl_presenter *p, GLuint tex, float x, float y, float w, float h,
                  bool flip, float scan, float lines, float curve,
                  float sx, float sy, float sw, float sh)
{
    struct gl_api *g = &p->gl; GLuint prog = p->prog;
    g->UseProgram(prog); g->ActiveTexture(GL_TEXTURE0); g->BindTexture(GL_TEXTURE_2D, tex);
    g->Uniform1i(p->u_tex, 0);
    g->Uniform4f(p->u_dst, x, y, w, h);
    g->Uniform4f(p->u_src, 0, flip ? 1.0f : 0.0f, 1, flip ? -1.0f : 1.0f);
    g->Uniform4f(p->u_crt, scan, lines, curve, 0.0040f);
    g->Uniform4f(p->u_scan_rect, sx, sy, sw, sh);
    g->DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}
static bool render(struct inq_gl_presenter *p, const uint8_t *rgba, int32_t gw, int32_t gh, const struct inq_display_layout *layout)
{
    struct gl_api *g; int32_t dw, dh, vy; bool gpu, use_fbo;
    const uint8_t *pixels = rgba; int32_t tw = gw, th = gh;
    if (!p || !rgba || !layout || gw <= 0 || gh <= 0 || layout->drawable_w <= 0 || layout->drawable_h <= 0 || layout->game.w <= 0 || layout->game.h <= 0) return false;
    if (SDL_GL_GetCurrentContext() != p->ctx && SDL_GL_MakeCurrent(p->win, p->ctx) != 0) return false;
    g = &p->gl; dw = layout->drawable_w; dh = layout->drawable_h;
    vy = dh - layout->game.y - (int32_t)layout->game.h;
    gpu = p->opts.filter == INQ_FILTER_XBR && p->xbr;
    if (p->opts.filter == INQ_FILTER_XBR && !gpu) {
        size_t bytes;
        if (gw > INT32_MAX / 2 || gh > INT32_MAX / 2 || (size_t)gw > SIZE_MAX / (size_t)gh / 16) return false;
        bytes = (size_t)gw * (size_t)gh * 16;
        if (bytes > p->scaled_cap) {
            uint8_t *buf = realloc(p->scaled_buf, bytes);
            if (!buf) return false;
            p->scaled_buf = buf; p->scaled_cap = bytes;
        }
        if (!inq_xbr_scale_rgba(rgba, gw, gh, p->scaled_buf, 2)) return false;
        pixels = p->scaled_buf; tw = gw * 2; th = gh * 2;
    }
    g->ActiveTexture(GL_TEXTURE0); g->PixelStorei(GL_UNPACK_ALIGNMENT, 4);
    g->BindTexture(GL_TEXTURE_2D, p->game_tex); game_filter(p);
    if (p->tex_w == tw && p->tex_h == th)
        g->TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, tw, th, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    else {
        g->TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        p->tex_w = tw; p->tex_h = th;
    }
    if (p->border_dirty) {
        int i;
        for (i = 0; i < 2; ++i) if (p->border[i] && p->bw[i] > 0 && p->bh[i] > 0) {
            g->BindTexture(GL_TEXTURE_2D, p->border_tex[i]);
            if (p->border_tex_w[i] == p->bw[i] && p->border_tex_h[i] == p->bh[i])
                g->TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, p->bw[i], p->bh[i], GL_RGBA, GL_UNSIGNED_BYTE, p->border[i]);
            else {
                texture_params(g, GL_LINEAR);
                g->TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, p->bw[i], p->bh[i], 0, GL_RGBA, GL_UNSIGNED_BYTE, p->border[i]);
                p->border_tex_w[i] = p->bw[i]; p->border_tex_h[i] = p->bh[i];
            }
        }
        p->border_dirty = false;
    }
    use_fbo = (p->opts.curved_screen || (gpu && p->opts.crt_scanlines)) && framebuffer(p, dw, dh);
    p->curve_active = p->opts.curved_screen && use_fbo;
    if (!use_fbo && p->fbo_available) g->BindFramebuffer(GL_FRAMEBUFFER, 0);
    g->Viewport(0, 0, dw, dh); g->Disable(GL_BLEND); g->ClearColor(0, 0, 0, 1); g->Clear(GL_COLOR_BUFFER_BIT); bind_quad(p);
    if (p->visible && layout->borders_visible) {
        int i;
        for (i = 0; i < 2; ++i) {
            const struct inq_rect_i32 *r = i ? &layout->right : &layout->left;
            if (p->border[i] && p->bw[i] > 0 && p->bh[i] > 0 && r->w > 0 && r->h > 0)
                frame(p, p->border_tex[i], 2.0f * r->x / dw - 1.0f, 1.0f - 2.0f * (r->y + r->h) / dh, 2.0f * r->w / dw, 2.0f * r->h / dh, true, 0, 0, 0, 0, 0, 1, 1);
        }
    }
    if (gpu) {
        g->Viewport(layout->game.x, vy, layout->game.w, layout->game.h);
        g->ActiveTexture(GL_TEXTURE0); g->BindTexture(GL_TEXTURE_2D, p->game_tex);
        inq_xbr_gl_draw(p->xbr, gw, gh, NULL); bind_quad(p); g->Viewport(0, 0, dw, dh);
    } else {
        frame(p, p->game_tex, 2.0f * layout->game.x / dw - 1.0f, 2.0f * vy / dh - 1.0f, 2.0f * layout->game.w / dw, 2.0f * layout->game.h / dh, true,
              !use_fbo && p->opts.crt_scanlines ? 0.16f : 0, (float)gh, 0, 0, 0, 1, 1);
    }
    if (use_fbo) {
        g->BindFramebuffer(GL_FRAMEBUFFER, 0); g->Viewport(0, 0, dw, dh); g->ClearColor(0, 0, 0, 1); g->Clear(GL_COLOR_BUFFER_BIT);
        frame(p, p->fbo_tex, -1, -1, 2, 2, false, p->opts.crt_scanlines ? 0.16f : 0, (float)gh,
              p->curve_active ? (float)INQ_MONITOR_CURVE : 0, (float)layout->game.x / dw, (float)vy / dh,
              (float)layout->game.w / dw, (float)layout->game.h / dh);
    }
    return true;
}
bool inq_gl_present_draw(struct inq_gl_presenter *p, const uint8_t *rgba, int32_t gw, int32_t gh, const struct inq_display_layout *layout)
{
    if (!render(p, rgba, gw, gh, layout)) return false;
    SDL_GL_SwapWindow(p->win); return true;
}
bool inq_gl_present_readback_rgba(struct inq_gl_presenter *p, const uint8_t *rgba, int32_t gw, int32_t gh, const struct inq_display_layout *layout, uint8_t **out_rgba, int32_t *out_w, int32_t *out_h)
{
    uint8_t *buf, *row; size_t stride; int32_t y, h;
    if (!out_rgba || !out_w || !out_h) return false;
    *out_rgba = NULL; *out_w = *out_h = 0;
    if (!render(p, rgba, gw, gh, layout)) return false;
    h = layout->drawable_h; stride = (size_t)layout->drawable_w * 4;
    if (stride / 4 != (size_t)layout->drawable_w || (size_t)h > SIZE_MAX / stride) return false;
    buf = malloc(stride * (size_t)h); row = malloc(stride);
    if (!buf || !row) { free(buf); free(row); return false; }
    p->gl.PixelStorei(GL_PACK_ALIGNMENT, 4);
    p->gl.ReadPixels(0, 0, layout->drawable_w, h, GL_RGBA, GL_UNSIGNED_BYTE, buf);
    if (p->gl.GetError() != GL_NO_ERROR) { free(buf); free(row); return false; }
    for (y = 0; y < h / 2; ++y) {
        uint8_t *a = buf + (size_t)y * stride, *b = buf + (size_t)(h - 1 - y) * stride;
        memcpy(row, a, stride); memcpy(a, b, stride); memcpy(b, row, stride);
    }
    free(row); *out_rgba = buf; *out_w = layout->drawable_w; *out_h = h; return true;
}
