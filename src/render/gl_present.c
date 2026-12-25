/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "render/gl_present.h"
#include "render/gl_scene.h"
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
 X(void, Scissor, (GLint, GLint, GLsizei, GLsizei)) \
 X(void, ShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *)) \
 X(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *)) \
 X(void, TexParameteri, (GLenum, GLenum, GLint)) \
 X(void, TexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *)) \
 X(void, Uniform1i, (GLint, GLint)) X(void, Uniform2f, (GLint, GLfloat, GLfloat)) \
 X(void, Uniform4f, (GLint, GLfloat, GLfloat, GLfloat, GLfloat)) \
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
    struct inq_gl_scene *gl_scene;
    bool gl_scene_tried, last_scene_gpu;
    GLuint prog, vbo, game_tex[2], border_tex[2], fbo, fbo_tex;
    GLint u_tex, u_dst, u_src, u_crt, u_scan_rect, u_alpha;
    GLint u_enhance, u_src_size, u_scale, u_bloom_tex, u_biome;
    int32_t fbo_w, fbo_h;
    uint8_t last_gfx_biome; float last_gfx_time;
    GLuint bloom_prog_extract, bloom_prog_blur, bloom_fbo[2], bloom_tex[2];
    int32_t bloom_w, bloom_h; bool bloom_failed;
    GLint be_tex, be_rect, be_thresh, bb_tex, bb_step;
    GLuint xbr_fbo, xbr_tex;
    int32_t xbr_w, xbr_h;
    GLuint xbr_src_tex;
    int32_t xbr_src_gw, xbr_src_gh;
    uint64_t scene_rev, xbr_rev;
    bool xbr_fbo_failed;
    int tex_idx;
    int32_t tex_w[2], tex_h[2];
    GLint tex_filter[2];
    GLuint last_src_tex;
    GLuint last_hud_tex;
    int32_t last_world_w, last_world_h;
    bool last_subpan, last_world_subpan_active;
    float last_subpan_x, last_subpan_y;
    int32_t last_gw, last_gh;
    GLint last_src_filter;
    GLuint last_filtered_tex;
    int32_t last_filtered_w, last_filtered_h;
    GLuint cursor_tex;
    uint64_t cursor_cache_id;
    const uint8_t *cursor_ptr;
    int32_t cursor_w, cursor_h, cursor_x, cursor_y;
    bool cursor_visible, cursor_dirty;
    GLint cursor_filter;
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

#define FRAME_VARYING \
    "#ifdef GL_ES\n#ifdef GL_FRAGMENT_PRECISION_HIGH\n" \
    "varying highp vec2 v_uv;\n#else\nvarying mediump vec2 v_uv;\n#endif\n" \
    "#else\nvarying vec2 v_uv;\n#endif\n"

static const char kVs[] =
    FRAME_VARYING
    "attribute vec2 a_p; uniform vec4 u_dst; uniform vec4 u_src;\n"
    "void main() { v_uv = u_src.xy + a_p * u_src.zw; gl_Position = vec4(u_dst.xy + a_p * u_dst.zw, 0.0, 1.0); }\n";
static const char *const kFsFrame[] = {
    "#ifdef GL_ES\n#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#else\nprecision mediump float;\n#endif\n#endif\n"
    FRAME_VARYING
    "uniform sampler2D u_tex; uniform vec4 u_crt; uniform vec4 u_scan_rect; uniform int u_alpha;\n"
    "uniform vec4 u_enhance; uniform vec2 u_src_size; uniform vec2 u_scale;\n"
    "uniform sampler2D u_bloom_tex; uniform vec4 u_biome;\n"
    "vec4 sharpen(vec2 uv, vec2 low, vec2 high) {\n"
    " vec2 texel = uv * u_src_size;\n"
    " vec2 f = fract(texel);\n"
    " vec2 blend = min(f * u_scale, 0.5) + max((f - 1.0) * u_scale + 0.5, 0.0);\n"
    " vec2 step_uv = u_enhance.zw;\n"
    " uv = clamp((floor(texel) + blend) * step_uv, low, high);\n"
    " vec4 center = texture2D(u_tex, uv);\n"
    " vec2 dx = vec2(step_uv.x, 0.0), dy = vec2(0.0, step_uv.y);\n"
    " vec3 l = texture2D(u_tex, clamp(uv - dx, low, high)).rgb;\n"
    " vec3 r = texture2D(u_tex, clamp(uv + dx, low, high)).rgb;\n"
    " vec3 d = texture2D(u_tex, clamp(uv - dy, low, high)).rgb;\n"
    " vec3 u = texture2D(u_tex, clamp(uv + dy, low, high)).rgb;\n"
    " vec3 lo = min(center.rgb, min(min(l, r), min(d, u)));\n"
    " vec3 hi = max(center.rgb, max(max(l, r), max(d, u)));\n"
    " vec3 headroom = min(lo, 1.0 - hi);\n"
    " vec3 weight = -0.25 * u_enhance.x * sqrt(clamp(headroom / max(hi, 0.001), 0.0, 1.0));\n"
    " return vec4(clamp((center.rgb + weight * (l + r + d + u)) / (1.0 + 4.0 * weight),"
    " lo, hi), center.a);\n"
    "}\n"
    "void main() {\n"
    " vec2 sample_uv = v_uv; float screen = 1.0;\n"
    " if (u_crt.z > 0.0) { vec2 p = v_uv * 2.0 - 1.0; vec2 q = p * (1.0 + u_crt.z * p.yx * p.yx);"
    " sample_uv = q * 0.5 + 0.5; vec2 edge = 1.0 - abs(q); screen = smoothstep(0.0, u_crt.w, min(edge.x, edge.y)); }\n"
    " vec2 low = u_scan_rect.xy, high = low + u_scan_rect.zw;\n"
    " bool inside = all(greaterThanEqual(sample_uv, low)) && all(lessThanEqual(sample_uv, high));\n"
    " vec4 color;\n"
    " if (inside && u_enhance.x > 0.0) color = sharpen(sample_uv, low, high);\n"
    " else color = texture2D(u_tex, sample_uv);\n"
    " vec3 rgb = color.rgb;\n"
    " if (inside && u_enhance.y > 0.0) {\n"
    "rgb = mix(rgb, rgb * rgb * (3.0 - 2.0 * rgb), (u_biome.x == 4.0 ? 0.28 : 0.22) * u_enhance.y);\n"
    "float luma = dot(rgb, vec3(0.2126, 0.7152, 0.0722));\n"
    "rgb = clamp(mix(vec3(luma), rgb, 1.18), 0.0, 1.0);\n"
    "vec2 norm_uv = (sample_uv - low) / u_scan_rect.zw;\n"
    "if (u_biome.z > 0.0) {\n"
    "  vec3 bl = texture2D(u_bloom_tex, clamp(norm_uv, 0.0, 1.0)).rgb;\n"
    "  rgb = 1.0 - (1.0 - rgb) * (1.0 - clamp(bl * u_biome.z, 0.0, 0.92));\n"
    "}\n",
    "if (u_biome.w > 0.5) {\n"
    "  vec2 nuv = norm_uv; float top_v = u_biome.w > 1.5 ? 1.0 - nuv.y : nuv.y;\n"
    "  float vignette = 0.12;\n"
    "  if (u_biome.x == 1.0) {\n"
    "    rgb *= mix(vec3(0.86, 0.94, 1.18), vec3(1.16, 1.02, 0.82), smoothstep(0.16, 0.76, luma));\n"
    "    rgb = mix(rgb, vec3(0.10, 0.14, 0.28), smoothstep(0.58, 1.0, top_v) * 0.12); vignette = 0.22;\n"
    "  } else if (u_biome.x == 2.0) {\n"
    "    float sun = clamp(1.0 - length(nuv - vec2(0.08, 0.04)) * 0.95, 0.0, 1.0);\n"
    "    float proj = nuv.x * 0.78 + top_v * 0.48;\n"
    "    float rays = pow(0.5 + 0.5 * sin(proj * 16.0 + u_biome.y * 0.35), 2.2) * (1.0 - smoothstep(0.0, 0.92, top_v)) * (1.0 - smoothstep(0.0, 0.92, nuv.x));\n"
    "    rgb *= vec3(1.05, 1.08, 0.90);\n"
    "    rgb += vec3(0.18, 0.125, 0.035) * sun + vec3(1.0, 0.88, 0.52) * rays * 0.26; vignette = 0.18;\n"
    "  } else if (u_biome.x == 3.0) {\n"
    "    rgb *= mix(vec3(0.68, 0.83, 1.18), vec3(0.92, 1.02, 1.14), smoothstep(0.18, 0.82, luma));\n"
    "    rgb = mix(rgb, vec3(0.28, 0.38, 0.52), (1.0 - smoothstep(0.0, 0.54, top_v)) * 0.24); vignette = 0.22;\n"
    "  } else if (u_biome.x == 4.0) {\n"
    "    rgb = mix(rgb, vec3(0.76, 0.22, 0.08), (1.0 - smoothstep(0.0, 0.58, top_v)) * 0.28);\n"
    "    rgb *= mix(vec3(0.82, 0.76, 0.78), vec3(1.20, 1.00, 0.82), smoothstep(0.16, 0.76, luma)); vignette = 0.24;\n"
    "  } else rgb *= mix(vec3(1.0), vec3(1.03, 1.005, 0.965), luma);\n"
    "  rgb *= 1.0 - vignette * smoothstep(0.45, 1.0, length(abs(2.0 * norm_uv - 1.0)));\n"
    "}\n"
    "rgb = clamp(rgb, 0.0, 1.0);\n"
    " }\n"
    " if (inside && u_crt.x > 0.0) {\n"
    "   float y = (sample_uv.y - low.y) / u_scan_rect.w;\n"
    "   float scan = 1.0 - u_crt.x * (0.5 - 0.5 * cos(y * u_crt.y * 6.2831853));\n"
    "   if (u_enhance.y > 0.0) {\n"
    "   float phase = mod(gl_FragCoord.x, 3.0);\n"
    "   vec3 phosphor = vec3(phase < 1.0 ? 1.035 : 0.965,"
    "     phase >= 1.0 && phase < 2.0 ? 1.035 : 0.965, phase >= 2.0 ? 1.035 : 0.965);\n"
    "   rgb = clamp(rgb * (1.06 * scan) * phosphor, 0.0, 1.0);\n"
    "   } else rgb *= scan;\n"
    " }\n"
    " gl_FragColor = vec4(rgb * screen, u_alpha != 0 ? color.a : 1.0); }\n" };

static const char kFsBloomExtract[] =
    "#ifdef GL_ES\n#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#else\nprecision mediump float;\n#endif\n#endif\n"
    FRAME_VARYING
    "uniform sampler2D u_tex; uniform vec4 u_rect; uniform vec4 u_thresh;\n"
    "void main() { vec3 c = texture2D(u_tex, clamp(v_uv, u_rect.xy, u_rect.xy + u_rect.zw)).rgb;\n"
    " float em = max(max(c.r, c.g), c.b) * 0.45 + dot(c, vec3(0.2126, 0.7152, 0.0722)) * 0.55;\n"
    " float k = smoothstep(u_thresh.x, u_thresh.x + 0.35, em); gl_FragColor = vec4(c * k, 1.0); }\n";
static const char kFsBloomBlur[] =
    "#ifdef GL_ES\n#ifdef GL_FRAGMENT_PRECISION_HIGH\nprecision highp float;\n#else\nprecision mediump float;\n#endif\n#endif\n"
    FRAME_VARYING
    "uniform sampler2D u_tex; uniform vec2 u_step;\n"
    "void main() { vec3 c = texture2D(u_tex, v_uv).rgb * 0.227027;\n"
    " c += (texture2D(u_tex, v_uv + u_step * 1.384615).rgb + texture2D(u_tex, v_uv - u_step * 1.384615).rgb) * 0.316216;\n"
    " c += (texture2D(u_tex, v_uv + u_step * 3.230769).rgb + texture2D(u_tex, v_uv - u_step * 3.230769).rgb) * 0.070270;\n"
    " gl_FragColor = vec4(c, 1.0); }\n";

static GLuint shader_parts(struct gl_api *g, GLenum type, GLsizei count, const char *const *source)
{
    GLuint s = g->CreateShader(type); GLint ok = 0;
    if (!s) return 0;
    g->ShaderSource(s, count, source, NULL); g->CompileShader(s);
    g->GetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[1024]; GLsizei n = 0; g->GetShaderInfoLog(s, sizeof log - 1, &n, log); log[n >= 0 && n < (GLsizei)sizeof log ? n : 0] = '\0'; fprintf(stderr, "GL shader: %s\n", log); g->DeleteShader(s); return 0; }
    return s;
}
static GLuint shader(struct gl_api *g, GLenum type, const char *source)
{
    return shader_parts(g, type, 1, &source);
}
static void texture_params(struct gl_api *g, GLint filter)
{
    g->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    g->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    g->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    g->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}
static GLint desired_filter(const struct inq_gl_presenter *p, bool gpu_xbr)
{
    return p->opts.filter == INQ_FILTER_LINEAR || p->opts.filter == INQ_FILTER_HD ||
           (p->opts.filter == INQ_FILTER_XBR && !gpu_xbr) ? GL_LINEAR : GL_NEAREST;
}
static void game_filter(struct inq_gl_presenter *p, GLint filter)
{
    texture_params(&p->gl, filter);
    p->tex_filter[p->tex_idx] = filter;
}
static bool make_current(struct inq_gl_presenter *p)
{
    return (SDL_GL_GetCurrentContext() == p->ctx && SDL_GL_GetCurrentWindow() == p->win) ||
           SDL_GL_MakeCurrent(p->win, p->ctx) == 0;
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
    vs = shader(&p->gl, GL_VERTEX_SHADER, kVs); fs = shader_parts(&p->gl, GL_FRAGMENT_SHADER, 2, kFsFrame);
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
    p->u_alpha = p->gl.GetUniformLocation(p->prog, "u_alpha");
    p->u_enhance = p->gl.GetUniformLocation(p->prog, "u_enhance");
    p->u_src_size = p->gl.GetUniformLocation(p->prog, "u_src_size");
    p->u_scale = p->gl.GetUniformLocation(p->prog, "u_scale");
    p->u_bloom_tex = p->gl.GetUniformLocation(p->prog, "u_bloom_tex");
    p->u_biome = p->gl.GetUniformLocation(p->prog, "u_biome");
    p->gl.GenBuffers(1, &p->vbo); p->gl.BindBuffer(GL_ARRAY_BUFFER, p->vbo);
    p->gl.BufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
    p->gl.GenTextures(2, p->game_tex); p->gl.GenTextures(2, p->border_tex);
    if (!p->vbo || !p->game_tex[0] || !p->game_tex[1] || !p->border_tex[0] ||
        !p->border_tex[1] || p->gl.GetError() != GL_NO_ERROR) goto fail;
    p->border_dirty = true;
    if (vsync) {
        if (SDL_GL_SetSwapInterval(-1) != 0) (void)SDL_GL_SetSwapInterval(1);
    } else {
        (void)SDL_GL_SetSwapInterval(0);
    }
    return p;
fail:
    if (vs && p->gl.DeleteShader) p->gl.DeleteShader(vs);
    if (fs && p->gl.DeleteShader) p->gl.DeleteShader(fs);
    inq_gl_present_destroy(p); return NULL;
}
void inq_gl_present_destroy(struct inq_gl_presenter *p)
{
    if (!p) return;
    inq_gl_scene_destroy(p->gl_scene);
    if (p->ctx && SDL_GL_MakeCurrent(p->win, p->ctx) == 0) {
        if (p->xbr) inq_xbr_gl_destroy(p->xbr);
        if (p->fbo && p->gl.DeleteFramebuffers) p->gl.DeleteFramebuffers(1, &p->fbo);
        if (p->gl.DeleteFramebuffers) p->gl.DeleteFramebuffers(2, p->bloom_fbo);
        if (p->xbr_fbo && p->gl.DeleteFramebuffers) p->gl.DeleteFramebuffers(1, &p->xbr_fbo);
        if (p->gl.DeleteTextures) {
            p->gl.DeleteTextures(2, p->bloom_tex);
            if (p->fbo_tex) p->gl.DeleteTextures(1, &p->fbo_tex);
            if (p->xbr_tex) p->gl.DeleteTextures(1, &p->xbr_tex);
            if (p->cursor_tex) p->gl.DeleteTextures(1, &p->cursor_tex);
            p->gl.DeleteTextures(2, p->game_tex);
            p->gl.DeleteTextures(2, p->border_tex);
        }
        if (p->vbo && p->gl.DeleteBuffers) p->gl.DeleteBuffers(1, &p->vbo);
        if (p->bloom_prog_extract && p->gl.DeleteProgram) p->gl.DeleteProgram(p->bloom_prog_extract);
        if (p->bloom_prog_blur && p->gl.DeleteProgram) p->gl.DeleteProgram(p->bloom_prog_blur);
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
}
bool inq_gl_present_prepare_xbr(struct inq_gl_presenter *p)
{
    if (!p) return false;
    if (!p->xbr_tried && make_current(p)) { p->xbr_tried = true; p->xbr = inq_xbr_gl_create(); }
    return p->xbr != NULL;
}
bool inq_gl_present_prepare_scene(struct inq_gl_presenter *p)
{
    if (!p) return false;
    if (!p->gl_scene_tried) {
        const char *enabled = getenv("INQ_RENDER_GPU_SCENE");
        p->gl_scene_tried = true;
        if ((!enabled || strcmp(enabled, "0") != 0) && make_current(p))
            p->gl_scene = inq_gl_scene_create();
    }
    return p->gl_scene != NULL;
}
size_t inq_gl_present_preupload_sprites(struct inq_gl_presenter *p,
                                        const struct inq_surface_view *sprites, size_t count)
{
    if (!p || !p->gl_scene || !sprites || count == 0u || !make_current(p)) return 0u;
    return inq_gl_scene_preupload_sprites(p->gl_scene, sprites, count);
}
bool inq_gl_present_is_xbr_gpu(const struct inq_gl_presenter *p) { return p && p->opts.filter == INQ_FILTER_XBR && p->xbr; }
bool inq_gl_present_is_scene_gpu(const struct inq_gl_presenter *p) { return p && p->last_scene_gpu; }
bool inq_gl_present_is_curve_active(const struct inq_gl_presenter *p) { return p && p->curve_active; }
void inq_gl_present_set_borders(struct inq_gl_presenter *p, const uint8_t *l, int32_t lw, int32_t lh, const uint8_t *r, int32_t rw, int32_t rh, uint32_t gen, bool visible)
{
    if (!p) return;
    if (p->border[0] != l || p->border[1] != r || p->bw[0] != lw || p->bh[0] != lh || p->bw[1] != rw || p->bh[1] != rh || p->gen != gen || p->visible != visible) p->border_dirty = true;
    p->border[0] = l; p->border[1] = r; p->bw[0] = lw; p->bh[0] = lh; p->bw[1] = rw; p->bh[1] = rh; p->gen = gen; p->visible = visible;
}
void inq_gl_present_set_cursor(struct inq_gl_presenter *p, const uint8_t *rgba,
                               int32_t w, int32_t h, uint64_t cache_id,
                               int32_t x, int32_t y, bool visible)
{
    if (!p) return;
    if (cache_id != p->cursor_cache_id || w != p->cursor_w || h != p->cursor_h ||
        (!cache_id && rgba != p->cursor_ptr))
        p->cursor_dirty = true;
    p->cursor_cache_id = cache_id;
    p->cursor_ptr = p->cursor_dirty ? rgba : NULL;
    p->cursor_w = w; p->cursor_h = h;
    p->cursor_x = x; p->cursor_y = y;
    p->cursor_visible = visible;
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
static GLuint bloom_program(struct gl_api *g, const char *fragment)
{
    GLuint vs = shader(g, GL_VERTEX_SHADER, kVs), fs = shader(g, GL_FRAGMENT_SHADER, fragment);
    GLuint prog = 0; GLint ok = 0;
    if (vs && fs && (prog = g->CreateProgram()) != 0) {
        g->AttachShader(prog, vs); g->AttachShader(prog, fs);
        g->BindAttribLocation(prog, 0, "a_p"); g->LinkProgram(prog);
        g->GetProgramiv(prog, GL_LINK_STATUS, &ok);
        if (!ok) { g->DeleteProgram(prog); prog = 0; }
    }
    if (vs) g->DeleteShader(vs);
    if (fs) g->DeleteShader(fs);
    return prog;
}
static bool render_bloom(struct inq_gl_presenter *p, GLuint src, float x, float y, float w, float h,
                         int32_t gw, int32_t gh, uint8_t biome, GLuint target)
{
    struct gl_api *g = &p->gl;
    int32_t bw = gw / 4 > 64 ? gw / 4 : 64, bh = gh / 4 > 48 ? gh / 4 : 48;
    int i; bool ok = false;
    if (!p->bloom_prog_extract) {
        p->bloom_prog_extract = bloom_program(g, kFsBloomExtract);
        p->bloom_prog_blur = bloom_program(g, kFsBloomBlur);
        if (!p->bloom_prog_extract || !p->bloom_prog_blur) goto done;
        p->be_tex = g->GetUniformLocation(p->bloom_prog_extract, "u_tex");
        p->be_rect = g->GetUniformLocation(p->bloom_prog_extract, "u_rect");
        p->be_thresh = g->GetUniformLocation(p->bloom_prog_extract, "u_thresh");
        p->bb_tex = g->GetUniformLocation(p->bloom_prog_blur, "u_tex");
        p->bb_step = g->GetUniformLocation(p->bloom_prog_blur, "u_step");
        g->GenFramebuffers(2, p->bloom_fbo); g->GenTextures(2, p->bloom_tex);
    }
    if (!p->bloom_fbo[0] || !p->bloom_fbo[1] || !p->bloom_tex[0] || !p->bloom_tex[1]) goto done;
    if (p->bloom_w != bw || p->bloom_h != bh) {
        for (i = 0; i < 2; ++i) {
            g->BindTexture(GL_TEXTURE_2D, p->bloom_tex[i]); texture_params(g, GL_LINEAR);
            g->TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, bw, bh, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
            g->BindFramebuffer(GL_FRAMEBUFFER, p->bloom_fbo[i]);
            g->FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, p->bloom_tex[i], 0);
            if (g->CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE || g->GetError() != GL_NO_ERROR) goto done;
        }
        p->bloom_w = bw; p->bloom_h = bh;
    }
    g->Disable(GL_BLEND); g->Viewport(0, 0, bw, bh); bind_quad(p);
    g->BindFramebuffer(GL_FRAMEBUFFER, p->bloom_fbo[0]);
    g->UseProgram(p->bloom_prog_extract); g->ActiveTexture(GL_TEXTURE0); g->BindTexture(GL_TEXTURE_2D, src);
    g->Uniform1i(p->be_tex, 0); g->Uniform4f(p->be_rect, x, y, w, h);
    g->Uniform4f(p->be_thresh, biome == 1 ? 0.48f : 0.58f, 0, 0, 0);
    g->Uniform4f(g->GetUniformLocation(p->bloom_prog_extract, "u_dst"), -1, -1, 2, 2);
    g->Uniform4f(g->GetUniformLocation(p->bloom_prog_extract, "u_src"), x, y, w, h);
    g->DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    g->UseProgram(p->bloom_prog_blur); g->Uniform1i(p->bb_tex, 0);
    g->Uniform4f(g->GetUniformLocation(p->bloom_prog_blur, "u_dst"), -1, -1, 2, 2);
    g->Uniform4f(g->GetUniformLocation(p->bloom_prog_blur, "u_src"), 0, 0, 1, 1);
    for (i = 0; i < 2; ++i) {
        g->BindFramebuffer(GL_FRAMEBUFFER, p->bloom_fbo[1 - i]);
        g->BindTexture(GL_TEXTURE_2D, p->bloom_tex[i]);
        g->Uniform2f(p->bb_step, i == 0 ? 1.0f / bw : 0, i == 1 ? 1.0f / bh : 0);
        g->DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    ok = g->GetError() == GL_NO_ERROR;
done:
    if (!ok) p->bloom_failed = true;
    g->BindFramebuffer(GL_FRAMEBUFFER, target); g->ActiveTexture(GL_TEXTURE0);
    return ok;
}
static bool render_xbr_cached(struct inq_gl_presenter *p, GLuint src_tex, int32_t gw, int32_t gh,
                              int32_t out_w, int32_t out_h, GLuint target_fbo)
{
    struct gl_api *g = &p->gl;
    bool resized = p->xbr_w != out_w || p->xbr_h != out_h;
    if (!resized && p->xbr_rev == p->scene_rev && p->xbr_src_tex == src_tex &&
        p->xbr_src_gw == gw && p->xbr_src_gh == gh) return true;
    if (!p->xbr_fbo) { g->GenFramebuffers(1, &p->xbr_fbo); g->GenTextures(1, &p->xbr_tex); }
    if (!p->xbr_fbo || !p->xbr_tex) goto fail;
    g->BindFramebuffer(GL_FRAMEBUFFER, p->xbr_fbo);
    if (resized) {
        g->BindTexture(GL_TEXTURE_2D, p->xbr_tex); texture_params(g, GL_NEAREST);
        g->TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, out_w, out_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        g->FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, p->xbr_tex, 0);
        if (g->CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE || g->GetError() != GL_NO_ERROR)
            goto fail;
    }
    g->Viewport(0, 0, out_w, out_h);
    g->ActiveTexture(GL_TEXTURE0); g->BindTexture(GL_TEXTURE_2D, src_tex);
    inq_xbr_gl_draw(p->xbr, gw, gh, NULL);
    if (g->GetError() != GL_NO_ERROR) goto fail;
    p->xbr_w = out_w; p->xbr_h = out_h;
    p->xbr_src_tex = src_tex; p->xbr_src_gw = gw; p->xbr_src_gh = gh;
    p->xbr_rev = p->scene_rev;
    g->BindFramebuffer(GL_FRAMEBUFFER, target_fbo);
    return true;
fail:
    p->xbr_fbo_failed = true;
    p->xbr_w = p->xbr_h = 0;
    g->BindFramebuffer(GL_FRAMEBUFFER, target_fbo);
    return false;
}
struct frame_enhance {
    float cas, atmosphere, bloom;
    float src_w, src_h, scale_x, scale_y;
    bool flip_top_v;
};

static void frame_uv(struct inq_gl_presenter *p, GLuint tex, float x, float y, float w, float h,
                  float ux, float uy, float uw, float uh, int alpha, float scan, float lines, float curve,
                  float sx, float sy, float sw, float sh, const struct frame_enhance *enhance)
{
    struct gl_api *g = &p->gl; GLuint prog = p->prog;
    g->UseProgram(prog); g->ActiveTexture(GL_TEXTURE0); g->BindTexture(GL_TEXTURE_2D, tex);
    g->Uniform1i(p->u_tex, 0);
    g->ActiveTexture(GL_TEXTURE1); g->BindTexture(GL_TEXTURE_2D, enhance && enhance->bloom > 0.0f ? p->bloom_tex[0] : tex);
    g->Uniform1i(p->u_bloom_tex, 1); g->ActiveTexture(GL_TEXTURE0);
    g->Uniform4f(p->u_biome, enhance && p->opts.enhanced_gfx ? (float)p->last_gfx_biome : 0.0f,
                 enhance && p->opts.enhanced_gfx ? p->last_gfx_time : 0.0f,
                 enhance ? enhance->bloom : 0.0f,
                 (enhance && p->opts.enhanced_gfx) ? (enhance->flip_top_v ? 2.0f : 1.0f) : 0.0f);
    g->Uniform1i(p->u_alpha, alpha);
    g->Uniform4f(p->u_dst, x, y, w, h);
    g->Uniform4f(p->u_src, ux, uy, uw, uh);
    g->Uniform4f(p->u_crt, scan, lines, curve, 0.0040f);
    g->Uniform4f(p->u_scan_rect, sx, sy, sw, sh);
    if (enhance && (enhance->cas > 0.0f || enhance->atmosphere > 0.0f)) {
        g->Uniform4f(p->u_enhance, enhance->cas, enhance->atmosphere,
                     1.0f / enhance->src_w, 1.0f / enhance->src_h);
        g->Uniform2f(p->u_src_size, enhance->src_w, enhance->src_h);
        g->Uniform2f(p->u_scale, enhance->scale_x, enhance->scale_y);
    } else {
        g->Uniform4f(p->u_enhance, 0, 0, 0, 0);
    }
    g->DrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}
static void frame(struct inq_gl_presenter *p, GLuint tex, float x, float y, float w, float h,
                  bool flip, int alpha, float scan, float lines, float curve,
                  float sx, float sy, float sw, float sh)
{
    frame_uv(p, tex, x, y, w, h, 0, flip ? 1.0f : 0.0f, 1, flip ? -1.0f : 1.0f,
             alpha, scan, lines, curve, sx, sy, sw, sh, NULL);
}
static bool prepare_frame(struct inq_gl_presenter *p, int32_t gw, int32_t gh,
                          const struct inq_display_layout *layout)
{
    return p && layout && gw > 0 && gh > 0 &&
           layout->drawable_w > 0 && layout->drawable_h > 0 &&
           layout->game.w > 0 && layout->game.h > 0 && make_current(p);
}
static bool prepare_cursor(struct inq_gl_presenter *p, GLint filter)
{
    struct gl_api *g = &p->gl;
    if (!p->cursor_visible || p->cursor_w <= 0 || p->cursor_h <= 0 ||
        (p->cursor_dirty && !p->cursor_ptr) || (!p->cursor_tex && !p->cursor_ptr))
        return false;
    if (!p->cursor_tex) {
        g->GenTextures(1, &p->cursor_tex);
        if (!p->cursor_tex) return false;
    }
    if (p->cursor_dirty || p->cursor_filter != filter) {
        g->BindTexture(GL_TEXTURE_2D, p->cursor_tex);
        if (p->cursor_filter != filter) {
            texture_params(g, filter);
            p->cursor_filter = filter;
        }
        if (p->cursor_dirty) {
            g->TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, p->cursor_w, p->cursor_h, 0,
                          GL_RGBA, GL_UNSIGNED_BYTE, p->cursor_ptr);
            p->cursor_dirty = false;
            p->cursor_ptr = NULL;
        }
    }
    return true;
}
static float biome_bloom_strength(uint8_t biome)
{
    switch (biome) {
    case 1: return 0.68f;
    case 2: return 0.48f;
    case 3: return 0.40f;
    case 4: return 0.58f;
    default: return 0.0f;
    }
}
static void present_tex(struct inq_gl_presenter *p, GLuint src_tex, int32_t gw, int32_t gh,
                        const struct inq_display_layout *layout, bool swap, bool allow_xbr_cache)
{
    struct gl_api *g = &p->gl;
    const struct inq_rect_i32 *game = &layout->game;
    int32_t dw = layout->drawable_w, dh = layout->drawable_h;
    int32_t vy = dh - game->y - game->h;
    bool gpu = inq_gl_present_is_xbr_gpu(p) &&
               (p->last_scene_gpu || (p->tex_w[p->tex_idx] == gw && p->tex_h[p->tex_idx] == gh));
    GLint filter = desired_filter(p, gpu);

    g->ActiveTexture(GL_TEXTURE0); g->PixelStorei(GL_UNPACK_ALIGNMENT, 4);
    if (p->last_src_filter != filter || p->last_filtered_tex != src_tex ||
        p->last_filtered_w != gw || p->last_filtered_h != gh) {
        g->BindTexture(GL_TEXTURE_2D, src_tex);
        if (p->last_scene_gpu) texture_params(g, filter);
        else game_filter(p, filter);
        p->last_src_filter = filter;
        p->last_filtered_tex = src_tex;
        p->last_filtered_w = gw; p->last_filtered_h = gh;
    }
    bool cursor = prepare_cursor(p, filter);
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
    bool draw_borders = p->visible && layout->borders_visible;
    bool direct_curve = p->opts.curved_screen && !gpu && !p->last_subpan && !cursor && !draw_borders &&
                        game->x == 0 && game->y == 0 &&
                        game->w == (uint32_t)dw && game->h == (uint32_t)dh;
    bool use_fbo = ((p->opts.curved_screen && !direct_curve) ||
                    (gpu && p->opts.crt_scanlines && (!p->fbo_available || p->xbr_fbo_failed))) &&
                   framebuffer(p, dw, dh);
    allow_xbr_cache = allow_xbr_cache || p->opts.enhanced_gfx || (!use_fbo && p->opts.crt_scanlines);
    p->curve_active = direct_curve || (p->opts.curved_screen && use_fbo);
    if (!use_fbo && p->fbo_available) g->BindFramebuffer(GL_FRAMEBUFFER, 0);
    g->Viewport(0, 0, dw, dh); g->Disable(GL_BLEND); g->ClearColor(0, 0, 0, 1); g->Clear(GL_COLOR_BUFFER_BIT); bind_quad(p);
    if (draw_borders) {
        int i;
        for (i = 0; i < 2; ++i) {
            const struct inq_rect_i32 *r = i ? &layout->right : &layout->left;
            if (p->border[i] && p->bw[i] > 0 && p->bh[i] > 0 && r->w > 0 && r->h > 0)
                frame(p, p->border_tex[i], 2.0f * r->x / dw - 1.0f, 1.0f - 2.0f * (r->y + r->h) / dh, 2.0f * r->w / dw, 2.0f * r->h / dh, true, false, 0, 0, 0, 0, 0, 1, 1);
        }
    }
    struct frame_enhance enhance = {
        .cas = p->opts.filter == INQ_FILTER_HD ? 0.65f : 0.0f,
        .atmosphere = p->opts.enhanced_gfx ? 1.0f : 0.0f,
        .src_w = (float)gw, .src_h = (float)gh,
        .scale_x = game->w > (uint32_t)gw ? (float)game->w / gw : 1.0f,
        .scale_y = game->h > (uint32_t)gh ? (float)game->h / gh : 1.0f
    };
    bool cached = gpu && allow_xbr_cache && p->fbo_available && !p->xbr_fbo_failed &&
                  render_xbr_cached(p, src_tex, gw, gh, game->w, game->h, use_fbo ? p->fbo : 0);
    if (gpu) {
        g->Viewport(0, 0, dw, dh); bind_quad(p);
    }
    if (cached) {
        if (p->opts.enhanced_gfx && p->last_gfx_biome && p->fbo_available && !p->bloom_failed &&
            render_bloom(p, p->xbr_tex, 0, 0, 1, 1, gw, gh, p->last_gfx_biome, use_fbo ? p->fbo : 0))
            enhance.bloom = biome_bloom_strength(p->last_gfx_biome);
        g->Viewport(0, 0, dw, dh); bind_quad(p); g->ActiveTexture(GL_TEXTURE0);
        enhance.src_w = (float)p->xbr_w; enhance.src_h = (float)p->xbr_h;
        enhance.flip_top_v = true;
        frame_uv(p, p->xbr_tex, 2.0f * game->x / dw - 1.0f, 2.0f * vy / dh - 1.0f,
                 2.0f * game->w / dw, 2.0f * game->h / dh, 0, 0, 1, 1, 0,
                 !use_fbo && p->opts.crt_scanlines ? 0.16f : 0, (float)gh,
                 direct_curve ? (float)INQ_MONITOR_CURVE : 0, 0, 0, 1, 1, &enhance);
    } else if (gpu) {
        g->Viewport(game->x, vy, game->w, game->h);
        g->ActiveTexture(GL_TEXTURE0); g->BindTexture(GL_TEXTURE_2D, src_tex);
        inq_xbr_gl_draw(p->xbr, gw, gh, NULL); bind_quad(p); g->Viewport(0, 0, dw, dh);
    } else if (p->last_subpan) {
        float pad = p->last_world_subpan_active ? 2.0f : 0.0f;
        float u0 = (pad + p->last_subpan_x) / (float)p->last_world_w;
        float v0 = (pad + p->last_subpan_y + (float)gh) / (float)p->last_world_h;
        float uw = (float)gw / (float)p->last_world_w;
        float vh = -(float)gh / (float)p->last_world_h;
        enhance.src_w = (float)p->last_world_w; enhance.src_h = (float)p->last_world_h;
        if (p->opts.enhanced_gfx && p->last_gfx_biome && p->fbo_available && !p->bloom_failed &&
            render_bloom(p, src_tex, u0, v0 + vh, uw, -vh, gw, gh, p->last_gfx_biome, use_fbo ? p->fbo : 0))
            enhance.bloom = biome_bloom_strength(p->last_gfx_biome);
        g->Viewport(0, 0, dw, dh); bind_quad(p); g->ActiveTexture(GL_TEXTURE0);
        frame_uv(p, src_tex, 2.0f * game->x / dw - 1.0f, 2.0f * vy / dh - 1.0f,
                 2.0f * game->w / dw, 2.0f * game->h / dh, u0, v0, uw, vh, false,
                 !use_fbo && p->opts.crt_scanlines ? 0.16f : 0, (float)gh,
                 direct_curve ? (float)INQ_MONITOR_CURVE : 0, u0, v0 + vh, uw, -vh, &enhance);
    } else {
        frame_uv(p, src_tex, 2.0f * game->x / dw - 1.0f, 2.0f * vy / dh - 1.0f,
                 2.0f * game->w / dw, 2.0f * game->h / dh, 0, 1, 1, -1, 0,
                 !use_fbo && p->opts.crt_scanlines ? 0.16f : 0, (float)gh,
                 direct_curve ? (float)INQ_MONITOR_CURVE : 0, 0, 0, 1, 1, &enhance);
    }
    if (p->last_subpan && p->last_hud_tex) {
        g->ActiveTexture(GL_TEXTURE0);
        g->BindTexture(GL_TEXTURE_2D, p->last_hud_tex);
        texture_params(g, p->opts.filter == INQ_FILTER_XBR ? GL_LINEAR : filter);
        g->Enable(GL_BLEND); g->BlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        frame(p, p->last_hud_tex, 2.0f * game->x / dw - 1.0f, 2.0f * vy / dh - 1.0f,
              2.0f * game->w / dw, 2.0f * game->h / dh, true, 2,
              !use_fbo && p->opts.crt_scanlines ? 0.16f : 0, (float)gh,
              direct_curve ? (float)INQ_MONITOR_CURVE : 0, 0, 0, 1, 1);
        g->Disable(GL_BLEND);
    }
    if (cursor) {
        float sx = (float)game->w / gw, sy = (float)game->h / gh;
        float x = game->x + p->cursor_x * sx;
        float y = game->y + p->cursor_y * sy;
        float w = p->cursor_w * sx, h = p->cursor_h * sy;
        g->Scissor(game->x, vy, game->w, game->h);
        g->Enable(GL_SCISSOR_TEST);
        g->Enable(GL_BLEND);
        g->BlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        frame(p, p->cursor_tex, 2.0f * x / dw - 1.0f, 1.0f - 2.0f * (y + h) / dh,
              2.0f * w / dw, 2.0f * h / dh, true, true,
              !use_fbo && p->opts.crt_scanlines ? 0.16f : 0, (float)gh, 0,
              0, -(float)p->cursor_y / (float)p->cursor_h, 1, (float)gh / (float)p->cursor_h);
        g->Disable(GL_BLEND);
        g->Disable(GL_SCISSOR_TEST);
    }
    if (use_fbo) {
        g->BindFramebuffer(GL_FRAMEBUFFER, 0); g->Viewport(0, 0, dw, dh); g->ClearColor(0, 0, 0, 1); g->Clear(GL_COLOR_BUFFER_BIT);
        frame(p, p->fbo_tex, -1, -1, 2, 2, false, false,
              p->opts.crt_scanlines ? 0.16f : 0, (float)gh,
              p->curve_active ? (float)INQ_MONITOR_CURVE : 0, (float)game->x / dw, (float)vy / dh,
              (float)game->w / dw, (float)game->h / dh);
    }
    if (swap) SDL_GL_SwapWindow(p->win);
}
static bool render(struct inq_gl_presenter *p, const uint8_t *rgba, int32_t gw, int32_t gh,
                   const struct inq_display_layout *layout, bool swap)
{
    if (!rgba || !prepare_frame(p, gw, gh, layout)) return false;
    struct gl_api *g = &p->gl;
    const uint8_t *pixels = rgba;
    int32_t tw = gw, th = gh;
    bool gpu = inq_gl_present_is_xbr_gpu(p);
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
    p->tex_idx ^= 1;
    int i = p->tex_idx;
    GLint filter = desired_filter(p, gpu);
    g->ActiveTexture(GL_TEXTURE0); g->PixelStorei(GL_UNPACK_ALIGNMENT, 4);
    g->BindTexture(GL_TEXTURE_2D, p->game_tex[i]);
    if (p->tex_filter[i] != filter) game_filter(p, filter);
    if (p->tex_w[i] == tw && p->tex_h[i] == th)
        g->TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, tw, th, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    else {
        g->TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        p->tex_w[i] = tw; p->tex_h[i] = th;
    }
    p->scene_rev++;
    p->last_src_tex = p->game_tex[i];
    p->last_gw = gw;
    p->last_gh = gh;
    p->last_src_filter = filter;
    p->last_filtered_tex = p->game_tex[i];
    p->last_filtered_w = gw; p->last_filtered_h = gh;
    p->last_scene_gpu = false;
    p->last_subpan = false; p->last_hud_tex = 0;
    p->last_gfx_biome = 0u; p->last_gfx_time = 0.0f;
    present_tex(p, p->last_src_tex, gw, gh, layout, swap, false);
    return true;
}
bool inq_gl_present_draw(struct inq_gl_presenter *p, const uint8_t *rgba, int32_t gw, int32_t gh, const struct inq_display_layout *layout)
{
    return render(p, rgba, gw, gh, layout, true);
}
bool inq_gl_present_draw_scene(struct inq_gl_presenter *p, const struct inq_scene *scene,
                               int32_t gw, int32_t gh, const struct inq_display_layout *layout)
{
    uint32_t scene_tex = 0, hud_tex = 0;
    int32_t ww = gw, wh = gh;
    bool has_hud = false;
    if (!scene || !prepare_frame(p, gw, gh, layout)) return false;
    if (p->opts.filter == INQ_FILTER_XBR && !inq_gl_present_prepare_xbr(p))
        return false;
    if (!inq_gl_present_prepare_scene(p))
        return false;
    bool subpan_filter = p->opts.filter == INQ_FILTER_LINEAR || p->opts.filter == INQ_FILTER_HD ||
                         p->opts.filter == INQ_FILTER_SHARP || p->opts.filter == INQ_FILTER_INTEGER;
    bool allow_subpan = subpan_filter && scene->world_subpan_active;
    bool split_hud = allow_subpan || (p->opts.enhanced_gfx && scene->gfx_biome != INQ_BIOME_NONE &&
                                     (subpan_filter || p->opts.filter == INQ_FILTER_XBR));
    bool rendered = split_hud
        ? inq_gl_scene_render_world_and_hud(p->gl_scene, scene, gw, gh, allow_subpan, &scene_tex,
                                            &ww, &wh, &hud_tex, &has_hud)
        : inq_gl_scene_render(p->gl_scene, scene, gw, gh, &scene_tex);
    if (!rendered) {
        /* A failed render may have overwritten the cached scene texture. */
        if (p->last_scene_gpu) {
            p->last_src_tex = 0;
            p->last_filtered_tex = 0;
            p->last_scene_gpu = false;
        }
        return false;
    }
    p->scene_rev++;
    /* The scene renderer restores nearest filtering when it resizes its texture. */
    if (p->last_src_tex != scene_tex || p->last_gw != gw || p->last_gh != gh) {
        p->last_src_filter = GL_NEAREST;
        p->last_filtered_tex = 0;
    }
    p->last_src_tex = scene_tex;
    p->last_world_w = ww; p->last_world_h = wh;
    p->last_hud_tex = has_hud ? hud_tex : 0;
    p->last_subpan = split_hud;
    p->last_world_subpan_active = allow_subpan;
    p->last_gfx_biome = p->opts.enhanced_gfx ? scene->gfx_biome : 0u;
    p->last_gfx_time = p->opts.enhanced_gfx ? scene->gfx_time : 0.0f;
    p->last_subpan_x = allow_subpan ? scene->world_subpan_x : 0.0f;
    p->last_subpan_y = allow_subpan ? scene->world_subpan_y : 0.0f;
    p->last_gw = gw;
    p->last_gh = gh;
    p->last_scene_gpu = true;
    present_tex(p, p->last_src_tex, gw, gh, layout, true, false);
    return true;
}
bool inq_gl_present_redraw_cached(struct inq_gl_presenter *p, const struct inq_display_layout *layout)
{
    if (!p || !p->last_src_tex || !prepare_frame(p, p->last_gw, p->last_gh, layout)) return false;
    if (p->opts.filter == INQ_FILTER_XBR && !inq_gl_present_prepare_xbr(p) &&
        (p->last_scene_gpu || p->tex_w[p->tex_idx] == p->last_gw))
        return false;
    present_tex(p, p->last_src_tex, p->last_gw, p->last_gh, layout, true, true);
    return true;
}
static bool readback(struct inq_gl_presenter *p, const struct inq_display_layout *layout,
                     uint8_t **out_rgba, int32_t *out_w, int32_t *out_h)
{
    uint8_t *buf, *row; size_t stride; int32_t y, h;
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
bool inq_gl_present_readback_rgba(struct inq_gl_presenter *p, const uint8_t *rgba, int32_t gw, int32_t gh, const struct inq_display_layout *layout, uint8_t **out_rgba, int32_t *out_w, int32_t *out_h)
{
    if (!out_rgba || !out_w || !out_h) return false;
    *out_rgba = NULL; *out_w = *out_h = 0;
    return render(p, rgba, gw, gh, layout, false) && readback(p, layout, out_rgba, out_w, out_h);
}
bool inq_gl_present_readback_last_rgba(struct inq_gl_presenter *p, const struct inq_display_layout *layout,
                                       uint8_t **out_rgba, int32_t *out_w, int32_t *out_h)
{
    if (!out_rgba || !out_w || !out_h) return false;
    *out_rgba = NULL; *out_w = *out_h = 0;
    if (!p || !p->last_src_tex || !prepare_frame(p, p->last_gw, p->last_gh, layout)) return false;
    present_tex(p, p->last_src_tex, p->last_gw, p->last_gh, layout, false, false);
    return readback(p, layout, out_rgba, out_w, out_h);
}
