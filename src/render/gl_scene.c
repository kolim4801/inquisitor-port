/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "render/gl_scene.h"
#include "core/core.h"

#if defined(__APPLE__) || defined(_WIN32)
#include <SDL_opengl.h>
#else
#ifndef SDL_USE_BUILTIN_OPENGL_DEFINITIONS
#define SDL_USE_BUILTIN_OPENGL_DEFINITIONS 1
#endif
#include <SDL_opengles2.h>
#endif
#include <SDL.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define GL_PROCS(X) \
    X(void, ActiveTexture, (GLenum)) \
    X(void, AttachShader, (GLuint, GLuint)) \
    X(void, BindAttribLocation, (GLuint, GLuint, const GLchar *)) \
    X(void, BindBuffer, (GLenum, GLuint)) \
    X(void, BindTexture, (GLenum, GLuint)) \
    X(void, BlendEquation, (GLenum)) \
    X(void, BlendFuncSeparate, (GLenum, GLenum, GLenum, GLenum)) \
    X(void, BufferData, (GLenum, GLsizeiptr, const void *, GLenum)) \
    X(void, BufferSubData, (GLenum, GLintptr, GLsizeiptr, const void *)) \
    X(void, Clear, (GLbitfield)) \
    X(void, ClearColor, (GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, ColorMask, (GLboolean, GLboolean, GLboolean, GLboolean)) \
    X(void, CompileShader, (GLuint)) \
    X(GLuint, CreateProgram, (void)) \
    X(GLuint, CreateShader, (GLenum)) \
    X(void, DeleteBuffers, (GLsizei, const GLuint *)) \
    X(void, DeleteProgram, (GLuint)) \
    X(void, DeleteShader, (GLuint)) \
    X(void, DeleteTextures, (GLsizei, const GLuint *)) \
    X(void, Disable, (GLenum)) \
    X(void, DisableVertexAttribArray, (GLuint)) \
    X(void, DrawArrays, (GLenum, GLint, GLsizei)) \
    X(void, Enable, (GLenum)) \
    X(void, EnableVertexAttribArray, (GLuint)) \
    X(void, GenBuffers, (GLsizei, GLuint *)) \
    X(void, GenTextures, (GLsizei, GLuint *)) \
    X(GLenum, GetError, (void)) \
    X(void, GetIntegerv, (GLenum, GLint *)) \
    X(void, GetProgramiv, (GLuint, GLenum, GLint *)) \
    X(void, GetShaderiv, (GLuint, GLenum, GLint *)) \
    X(GLint, GetUniformLocation, (GLuint, const GLchar *)) \
    X(void, LinkProgram, (GLuint)) \
    X(void, PixelStorei, (GLenum, GLint)) \
    X(void, Scissor, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, ShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *)) \
    X(void, TexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *)) \
    X(void, TexParameteri, (GLenum, GLenum, GLint)) \
    X(void, TexSubImage2D, (GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *)) \
    X(void, Uniform1f, (GLint, GLfloat)) \
    X(void, Uniform1i, (GLint, GLint)) \
    X(void, Uniform2f, (GLint, GLfloat, GLfloat)) \
    X(void, UseProgram, (GLuint)) \
    X(void, VertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *)) \
    X(void, Viewport, (GLint, GLint, GLsizei, GLsizei))

#define FBO_PROCS(X) \
    X(void, GenFramebuffers, (GLsizei, GLuint *)) \
    X(void, DeleteFramebuffers, (GLsizei, const GLuint *)) \
    X(void, BindFramebuffer, (GLenum, GLuint)) \
    X(GLenum, CheckFramebufferStatus, (GLenum)) \
    X(void, FramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint))

#define DECL(ret, name, args) ret (APIENTRY *name) args;
struct gl_api {
    GL_PROCS(DECL)
    FBO_PROCS(DECL)
};
#undef DECL

#define FRAME_VERTS (INQ_SCENE_MAX_CMDS * 6u)
#define FRAME_RUNS (INQ_SCENE_MAX_CMDS + 4u)
#define CACHE_ENTRIES 2048u
#define CACHE_BUCKETS 4096u
#define HASH_EMPTY 0xFFFFu
#define HASH_TOMB 0xFFFEu
#define CACHE_BYTES (48u * 1024u * 1024u)
#define ATLAS_PAGES 4u
#define SCENE_VBO_RING 3u
#define SCENE_VBO_INIT_VERTS 4096u
#define ATLAS_PAD 1u

struct vertex {
    float x, y, u, v;
    uint8_t r, g, b, a;
};
_Static_assert(sizeof(struct vertex) == 20u, "scene vertex layout");

struct target {
    GLuint fbo, tex;
    GLsizei w, h;
};

struct cache_entry {
    uint64_t id, used;
    GLuint tex;
    uint32_t w, h;
    size_t bytes;
    int8_t atlas_page;
    uint16_t atlas_x, atlas_y;
    uint16_t lru_prev, lru_next;
};

struct atlas_page {
    GLuint tex;
    uint16_t shelf_x, shelf_y, shelf_h;
    uint64_t last_used, last_used_frame;
    bool allocated;
};

struct tex_ref {
    GLuint tex;
    uint32_t tex_w, tex_h, off_x, off_y;
};

struct draw_run {
    GLuint tex;
    enum inq_blend_mode blend;
    bool has_clip, warm_tint;
    struct inq_rect_i32 clip;
    uint32_t first, count;
};

struct batch {
    uint32_t vert_count, run_count;
    bool uses_dynamic_tex;
};

struct inq_gl_scene {
    struct gl_api gl;
    SDL_GLContext ctx;
    SDL_Window *window;
    struct target scene_target, lightmap_target, world_target, hud_target;
    uint64_t hud_cache_hash;
    int32_t hud_cache_w, hud_cache_h;
    bool hud_cache_valid;
    uint64_t world_cache_hash;
    uint32_t world_cache_cmd_count;
    int32_t world_cache_w, world_cache_h;
    bool world_cache_valid, world_cache_split, world_reused;
    GLuint scene_fast_prog, scene_special_prog, light_prog;
    GLuint vbos[SCENE_VBO_RING], white_tex, dynamic_tex;
    GLsizeiptr vbo_cap[SCENE_VBO_RING];
    uint32_t vbo_idx;
    GLuint active_prog;
    GLint active_mode, cur_gw, cur_gh;
    bool active_warm;
    GLint fast_size, fast_tex, special_size, special_tex, special_mode, u_warm;
    GLint light_size, light_center, light_radius, light_peak;
    uint32_t dynamic_w, dynamic_h;

    struct cache_entry cache[CACHE_ENTRIES];
    uint16_t cache_hash[CACHE_BUCKETS];
    size_t cache_tombs;
    size_t cache_count, cache_bytes;
    uint16_t lru_head, lru_tail;
    uint64_t cache_clock;
    struct atlas_page atlas[ATLAS_PAGES];
    uint32_t atlas_dim, atlas_max_sprite, atlas_page_limit;
    uint64_t frame_seq;
    uint8_t *scratch;
    size_t scratch_cap;

    struct vertex *frame_verts;
    struct draw_run *runs;
};

struct blend_state {
    GLint mode;
    GLenum src_rgb, dst_rgb, src_a, dst_a;
};

static const struct blend_state blends[] = {
    [INQ_BLEND_ALPHA]        = {0, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA},
    [INQ_BLEND_SHADOW_MUL]   = {1, GL_ZERO, GL_ONE_MINUS_SRC_COLOR, GL_ZERO, GL_ONE},
    /* Premultiplied 0x62 textures (including zero-alpha additive glow texels) match render.c. */
    [INQ_BLEND_PREMUL]       = {0, GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA},
    [INQ_BLEND_ADDITIVE]     = {0, GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE},
    [INQ_BLEND_ADD_ONE]      = {0, GL_ONE, GL_ONE, GL_ZERO, GL_ONE},
    [INQ_BLEND_LIGHT_MUL]    = {0, GL_DST_COLOR, GL_ONE, GL_ZERO, GL_ONE},
    [INQ_BLEND_ADD_SRCCOLOR] = {0, GL_SRC_COLOR, GL_ONE, GL_ZERO, GL_ONE},
    [INQ_BLEND_COLORKEY]     = {2, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA},
    [INQ_BLEND_MODULATE]     = {0, GL_DST_COLOR, GL_ZERO, GL_ZERO, GL_ONE},
    [INQ_BLEND_SCREEN]       = {0, GL_ONE, GL_ONE_MINUS_SRC_COLOR, GL_ZERO, GL_ONE},
    [INQ_BLEND_LIGHTMAP_ADD] = {4, GL_ONE, GL_ONE, GL_ZERO, GL_ONE}
};

#define GLSL_VARYINGS \
    "#ifdef GL_ES\n" \
    "#ifdef GL_FRAGMENT_PRECISION_HIGH\n" \
    "#define SCENE_PRECISION highp\n" \
    "#else\n" \
    "#define SCENE_PRECISION mediump\n" \
    "#endif\n" \
    "#else\n" \
    "#define SCENE_PRECISION\n" \
    "#endif\n" \
    "varying SCENE_PRECISION vec2 v_uv;\n" \
    "varying SCENE_PRECISION vec4 v_color;\n"

#define GLSL_FRAGMENT_PRECISION \
    "#ifdef GL_ES\n" \
    "#ifdef GL_FRAGMENT_PRECISION_HIGH\n" \
    "precision highp float;\n" \
    "#else\n" \
    "precision mediump float;\n" \
    "#endif\n" \
    "#endif\n"

static const char scene_vs[] =
    GLSL_VARYINGS
    "attribute vec2 a_pos;\n"
    "attribute vec2 a_uv;\n"
    "attribute vec4 a_color;\n"
    "uniform vec2 u_size;\n"
    "void main() {\n"
    "    vec2 ndc = (a_pos / u_size) * 2.0 - 1.0;\n"
    "    gl_Position = vec4(ndc, 0.0, 1.0);\n"
    "    v_uv = a_uv;\n"
    "    v_color = a_color;\n"
    "}\n";

static const char scene_fast_fs[] =
    GLSL_FRAGMENT_PRECISION
    GLSL_VARYINGS
    "uniform sampler2D u_tex;\n"
    "void main() {\n"
    "    gl_FragColor = texture2D(u_tex, v_uv) * v_color;\n"
    "}\n";

static const char scene_special_fs[] =
    GLSL_FRAGMENT_PRECISION
    GLSL_VARYINGS
    "uniform sampler2D u_tex;\n"
    "uniform int u_mode;\n"
    "uniform bool u_warm;\n"
    "void main() {\n"
    "    vec4 t = texture2D(u_tex, v_uv);\n"
    "    if (u_warm) {\n"
    "        float L = clamp(t.r, 0.0, 1.0);\n"
        "        float Ld = max(0.008899 + L * (1.028947 - 0.038219 * L), 0.14);\n"
    "        float w = smoothstep(0.20, 0.82, L);\n"
    "        vec3 tint = mix(vec3(0.54, 0.70, 1.16), vec3(1.48, 1.08, 0.60), w) * Ld;\n"
    "        tint = tint / (1.0 + 0.18 * max(tint - 0.85, vec3(0.0)));\n"
    "        gl_FragColor = vec4(clamp(tint, 0.0, 1.0), 1.0);\n"
    "    } else if (u_mode == 1) {\n"
    "        gl_FragColor = vec4(t.rgb * v_color.rgb * t.a * v_color.a, 0.0);\n"
    "    } else if (u_mode == 4) {\n"
    "        gl_FragColor = vec4(vec3((1.0 - t.a) * v_color.a), 1.0);\n"
    "    } else {\n"
    "        if (u_mode == 2 && t.r >= 247.5/255.0 && t.g <= 8.5/255.0 && t.b >= 247.5/255.0) discard;\n"
    "        gl_FragColor = t * v_color;\n"
    "    }\n"
    "}\n";

static const char light_fs[] =
    GLSL_FRAGMENT_PRECISION
    "uniform vec2 u_center;\n"
    "uniform float u_radius;\n"
    "uniform float u_peak;\n"
    "void main() {\n"
    "    vec2 d = gl_FragCoord.xy - u_center;\n"
    /* Normalize before squaring when fragment highp is unavailable. */
    "#if defined(GL_ES) && !defined(GL_FRAGMENT_PRECISION_HIGH)\n"
    "    d /= u_radius;\n"
    "    float r2 = 1.0;\n"
    "#else\n"
    "    float r2 = u_radius * u_radius;\n"
    "#endif\n"
    "    float d2 = dot(d, d);\n"
    "    float add = 0.0;\n"
    "    if (d2 < r2) {\n"
    "        float t = 1.0 - d2 / r2;\n"
    "        add = t * t * u_peak;\n"
    "    }\n"
    "    gl_FragColor = vec4(add, add, add, 0.0);\n"
    "}\n";

static bool load_proc(void *dst, size_t size, const char *name)
{
    void *proc = SDL_GL_GetProcAddress(name);
    if (!proc || size != sizeof proc) return false;
    memcpy(dst, &proc, sizeof proc);
    return true;
}

static GLuint compile_shader(struct gl_api *gl, GLenum type, const char *source)
{
    GLuint shader = gl->CreateShader(type);
    GLint ok = 0;
    if (!shader) return 0;
    gl->ShaderSource(shader, 1, &source, NULL);
    gl->CompileShader(shader);
    gl->GetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok) return shader;
    gl->DeleteShader(shader);
    return 0;
}

static GLuint link_program(struct gl_api *gl, GLuint vs, const char *source)
{
    GLuint fs = compile_shader(gl, GL_FRAGMENT_SHADER, source);
    if (!fs) return 0;
    GLuint program = gl->CreateProgram();
    GLint ok = 0;
    if (program) {
        gl->AttachShader(program, vs);
        gl->AttachShader(program, fs);
        gl->BindAttribLocation(program, 0, "a_pos");
        gl->BindAttribLocation(program, 1, "a_uv");
        gl->BindAttribLocation(program, 2, "a_color");
        gl->LinkProgram(program);
        gl->GetProgramiv(program, GL_LINK_STATUS, &ok);
    }
    gl->DeleteShader(fs);
    if (ok) return program;
    if (program) gl->DeleteProgram(program);
    return 0;
}

static void texture_params(struct gl_api *gl)
{
    gl->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    gl->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    gl->TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

static bool resize_target(struct gl_api *gl, struct target *target, GLsizei w, GLsizei h)
{
    if (target->w == w && target->h == h) return true;
    if (!target->fbo) gl->GenFramebuffers(1, &target->fbo);
    if (!target->tex) gl->GenTextures(1, &target->tex);
    if (!target->fbo || !target->tex) return false;

    target->w = target->h = 0;
    gl->BindTexture(GL_TEXTURE_2D, target->tex);
    texture_params(gl);
    gl->TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    gl->BindFramebuffer(GL_FRAMEBUFFER, target->fbo);
    gl->FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target->tex, 0);
    GLenum status = gl->CheckFramebufferStatus(GL_FRAMEBUFFER);
    if (gl->GetError() != GL_NO_ERROR || status != GL_FRAMEBUFFER_COMPLETE) return false;
    target->w = w;
    target->h = h;
    return true;
}

static void hash_hud_command(struct inq_hash64 *hash, const struct inq_draw_cmd *cmd);

bool inq_gl_scene_world_reused(const struct inq_gl_scene *gs)
{
    return gs && gs->world_reused;
}

struct inq_gl_scene *inq_gl_scene_create(void)
{
    static const uint8_t white[] = {255, 255, 255, 255};
    SDL_GLContext ctx = SDL_GL_GetCurrentContext();
    if (!ctx || getenv("INQ_TEST_GL_SCENE_FAIL")) return NULL;

    struct inq_gl_scene *gs = calloc(1, sizeof *gs);
    if (!gs) return NULL;
    gs->lru_head = gs->lru_tail = UINT16_MAX;
    gs->active_warm = false;
    gs->ctx = ctx;
    gs->window = SDL_GL_GetCurrentWindow();
    struct gl_api *gl = &gs->gl;

    for (size_t i = 0u; i < CACHE_BUCKETS; ++i) gs->cache_hash[i] = HASH_EMPTY;
    gs->frame_verts = malloc(FRAME_VERTS * sizeof gs->frame_verts[0]);
    gs->runs = malloc(FRAME_RUNS * sizeof gs->runs[0]);
    if (!gs->frame_verts || !gs->runs) goto fail;

#define LOAD(ret, name, args) \
    if (!load_proc(&gl->name, sizeof gl->name, "gl" #name)) goto fail;
    GL_PROCS(LOAD)
#undef LOAD
#define LOAD_FBO(ret, name, args) \
    if (!load_proc(&gl->name, sizeof gl->name, "gl" #name) && \
        !load_proc(&gl->name, sizeof gl->name, "gl" #name "EXT")) goto fail;
    FBO_PROCS(LOAD_FBO)
#undef LOAD_FBO

    GLint max_tex = 0;
    gl->GetIntegerv(GL_MAX_TEXTURE_SIZE, &max_tex);
    gs->atlas_dim = max_tex >= 2048 ? 2048u : 1024u;
    gs->atlas_max_sprite = max_tex >= 2048 ? 512u : 256u;
    gs->atlas_page_limit = max_tex >= 2048 ? 3u : 4u;

    GLuint vs = compile_shader(gl, GL_VERTEX_SHADER, scene_vs);
    if (!vs) goto fail;
    gs->scene_fast_prog = link_program(gl, vs, scene_fast_fs);
    gs->scene_special_prog = link_program(gl, vs, scene_special_fs);
    gs->light_prog = link_program(gl, vs, light_fs);
    gl->DeleteShader(vs);
    if (!gs->scene_fast_prog || !gs->scene_special_prog || !gs->light_prog) goto fail;

    gs->fast_size = gl->GetUniformLocation(gs->scene_fast_prog, "u_size");
    gs->fast_tex = gl->GetUniformLocation(gs->scene_fast_prog, "u_tex");
    gs->special_size = gl->GetUniformLocation(gs->scene_special_prog, "u_size");
    gs->special_tex = gl->GetUniformLocation(gs->scene_special_prog, "u_tex");
    gs->special_mode = gl->GetUniformLocation(gs->scene_special_prog, "u_mode");
    gs->u_warm = gl->GetUniformLocation(gs->scene_special_prog, "u_warm");
    gs->light_size = gl->GetUniformLocation(gs->light_prog, "u_size");
    gs->light_center = gl->GetUniformLocation(gs->light_prog, "u_center");
    gs->light_radius = gl->GetUniformLocation(gs->light_prog, "u_radius");
    gs->light_peak = gl->GetUniformLocation(gs->light_prog, "u_peak");
    if (gs->fast_size < 0 || gs->fast_tex < 0 || gs->special_size < 0 ||
        gs->special_tex < 0 || gs->special_mode < 0 || gs->u_warm < 0 ||
        gs->light_size < 0 || gs->light_center < 0 || gs->light_radius < 0 ||
        gs->light_peak < 0) goto fail;
    gl->UseProgram(gs->scene_fast_prog);
    gl->Uniform1i(gs->fast_tex, 0);
    gl->UseProgram(gs->scene_special_prog);
    gl->Uniform1i(gs->special_tex, 0);

    gl->GenBuffers(SCENE_VBO_RING, gs->vbos);
    GLsizeiptr init_bytes = (GLsizeiptr)(SCENE_VBO_INIT_VERTS * sizeof(struct vertex));
    for (size_t i = 0u; i < SCENE_VBO_RING; ++i) {
        if (!gs->vbos[i]) goto fail;
        gl->BindBuffer(GL_ARRAY_BUFFER, gs->vbos[i]);
        gl->BufferData(GL_ARRAY_BUFFER, init_bytes, NULL, GL_STREAM_DRAW);
        gs->vbo_cap[i] = init_bytes;
    }
    gl->GenTextures(1, &gs->white_tex);
    gl->GenTextures(1, &gs->dynamic_tex);
    if (!gs->white_tex || !gs->dynamic_tex) goto fail;
    gl->ActiveTexture(GL_TEXTURE0);
    gl->PixelStorei(GL_UNPACK_ALIGNMENT, 4);
    gl->BindTexture(GL_TEXTURE_2D, gs->white_tex);
    texture_params(gl);
    gl->TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);

    /* Probe framebuffer support before offering the scene renderer. */
    bool ready = resize_target(gl, &gs->scene_target, 1, 1);
    gl->BindFramebuffer(GL_FRAMEBUFFER, 0);
    gl->BindTexture(GL_TEXTURE_2D, 0);
    if (gl->GetError() == GL_NO_ERROR && ready) return gs;
fail:
    inq_gl_scene_destroy(gs);
    return NULL;
}

static bool same_rect(const struct inq_rect_i32 *a, const struct inq_rect_i32 *b)
{
    return a->x == b->x && a->y == b->y && a->w == b->w && a->h == b->h;
}

static void bind_scene_attribs(struct gl_api *gl)
{
    gl->VertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(struct vertex),
                            (const void *)offsetof(struct vertex, x));
    gl->VertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(struct vertex),
                            (const void *)offsetof(struct vertex, u));
    gl->VertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(struct vertex),
                            (const void *)offsetof(struct vertex, r));
}

static void use_scene_program(struct inq_gl_scene *gs, GLuint prog, int32_t gw, int32_t gh)
{
    struct gl_api *gl = &gs->gl;
    gl->UseProgram(prog);
    gl->Uniform2f(prog == gs->scene_fast_prog ? gs->fast_size : gs->special_size,
                  (float)gw, (float)gh);
    gs->active_prog = prog;
    if (prog == gs->scene_special_prog) gs->active_mode = -1;
}

static void upload_vertices(struct inq_gl_scene *gs, uint32_t count)
{
    struct gl_api *gl = &gs->gl;
    gs->vbo_idx = (gs->vbo_idx + 1u) % SCENE_VBO_RING;
    gl->BindBuffer(GL_ARRAY_BUFFER, gs->vbos[gs->vbo_idx]);
    bind_scene_attribs(gl);
    GLsizeiptr bytes = (GLsizeiptr)(count * sizeof gs->frame_verts[0]);
    if (bytes > gs->vbo_cap[gs->vbo_idx]) {
        gl->BufferData(GL_ARRAY_BUFFER, bytes, NULL, GL_STREAM_DRAW);
        gs->vbo_cap[gs->vbo_idx] = bytes;
    }
    gl->BufferSubData(GL_ARRAY_BUFFER, 0, bytes, gs->frame_verts);
}

static void flush_runs(struct inq_gl_scene *gs, struct batch *batch)
{
    if (batch->run_count == 0u) return;

    struct gl_api *gl = &gs->gl;
    const struct draw_run *last = NULL;
    upload_vertices(gs, batch->vert_count);
    for (uint32_t i = 0u; i < batch->run_count; ++i) {
        const struct draw_run *run = &gs->runs[i];
        const struct blend_state *blend = &blends[run->blend];
        GLuint target_prog = blend->mode == 0 && !run->warm_tint
            ? gs->scene_fast_prog : gs->scene_special_prog;
        if (target_prog != gs->active_prog)
            use_scene_program(gs, target_prog, gs->cur_gw, gs->cur_gh);
        if (target_prog == gs->scene_special_prog) {
            if (run->warm_tint != gs->active_warm) {
                gl->Uniform1i(gs->u_warm, run->warm_tint);
                gs->active_warm = run->warm_tint;
            }
            if (blend->mode != gs->active_mode) {
                gl->Uniform1i(gs->special_mode, blend->mode);
                gs->active_mode = blend->mode;
            }
        }
        if (!last || run->tex != last->tex) gl->BindTexture(GL_TEXTURE_2D, run->tex);
        if (!last || run->blend != last->blend) {
            const struct blend_state *prev = last ? &blends[last->blend] : NULL;
            if (!prev || blend->src_rgb != prev->src_rgb || blend->dst_rgb != prev->dst_rgb ||
                blend->src_a != prev->src_a || blend->dst_a != prev->dst_a)
                gl->BlendFuncSeparate(blend->src_rgb, blend->dst_rgb, blend->src_a, blend->dst_a);
        }
        if (!last || run->has_clip != last->has_clip) {
            if (run->has_clip) gl->Enable(GL_SCISSOR_TEST);
            else gl->Disable(GL_SCISSOR_TEST);
        }
        if (run->has_clip &&
            (!last || !last->has_clip || !same_rect(&run->clip, &last->clip))) {
            const struct inq_rect_i32 *clip = &run->clip;
            gl->Scissor(clip->x, clip->y, (GLsizei)clip->w, (GLsizei)clip->h);
        }
        gl->DrawArrays(GL_TRIANGLES, (GLint)run->first, (GLsizei)run->count);
        last = run;
    }
    *batch = (struct batch){0};
}

static bool batch_uses_tex(const struct inq_gl_scene *gs, const struct batch *batch, GLuint tex)
{
    for (uint32_t i = 0u; i < batch->run_count; ++i) {
        if (gs->runs[i].tex == tex) return true;
    }
    return false;
}

static bool clip_to_target(int64_t x0, int64_t y0, int64_t x1, int64_t y1,
                           int32_t gw, int32_t gh, struct inq_rect_i32 *clip)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > gw) x1 = gw;
    if (y1 > gh) y1 = gh;
    if (x0 >= x1 || y0 >= y1) return false;
    *clip = (struct inq_rect_i32){(int32_t)x0, (int32_t)y0,
                                 (uint32_t)(x1 - x0), (uint32_t)(y1 - y0)};
    return true;
}

static uint32_t cache_bucket(uint64_t id)
{
    return (uint32_t)((id * UINT64_C(11400714819323198485)) >> 52) & (CACHE_BUCKETS - 1u);
}

static uint16_t *cache_hash_find(struct inq_gl_scene *gs, uint64_t id)
{
    uint32_t start = cache_bucket(id);
    uint32_t bucket = start;
    do {
        uint16_t slot = gs->cache_hash[bucket];
        if (slot == HASH_EMPTY) break;
        if (slot != HASH_TOMB && gs->cache[slot].id == id) return &gs->cache_hash[bucket];
        bucket = (bucket + 1u) & (CACHE_BUCKETS - 1u);
    } while (bucket != start);
    return NULL;
}

/* The caller inserts only IDs that are absent from the table. */
static bool cache_hash_place(struct inq_gl_scene *gs, uint64_t id, uint16_t slot_idx)
{
    uint32_t start = cache_bucket(id);
    uint32_t bucket = start;
    do {
        uint16_t *slot = &gs->cache_hash[bucket];
        if (*slot == HASH_EMPTY || *slot == HASH_TOMB) {
            if (*slot == HASH_TOMB) --gs->cache_tombs;
            *slot = slot_idx;
            return true;
        }
        bucket = (bucket + 1u) & (CACHE_BUCKETS - 1u);
    } while (bucket != start);
    return false;
}

static void cache_hash_rebuild(struct inq_gl_scene *gs)
{
    for (size_t i = 0u; i < CACHE_BUCKETS; ++i) gs->cache_hash[i] = HASH_EMPTY;
    gs->cache_tombs = 0u;
    for (size_t i = 0u; i < gs->cache_count; ++i)
        cache_hash_place(gs, gs->cache[i].id, (uint16_t)i);
}

static void cache_hash_insert(struct inq_gl_scene *gs, uint64_t id, uint16_t slot_idx)
{
    if (gs->cache_tombs > 1024u) cache_hash_rebuild(gs);
    if (!cache_hash_place(gs, id, slot_idx)) {
        cache_hash_rebuild(gs);
        cache_hash_place(gs, id, slot_idx);
    }
}

static void cache_hash_erase(struct inq_gl_scene *gs, uint64_t id)
{
    uint16_t *slot = cache_hash_find(gs, id);
    if (slot) {
        *slot = HASH_TOMB;
        ++gs->cache_tombs;
    }
}

static void cache_lru_unlink(struct inq_gl_scene *gs, uint16_t index)
{
    struct cache_entry *entry = &gs->cache[index];
    if (entry->lru_prev != UINT16_MAX)
        gs->cache[entry->lru_prev].lru_next = entry->lru_next;
    else
        gs->lru_head = entry->lru_next;
    if (entry->lru_next != UINT16_MAX)
        gs->cache[entry->lru_next].lru_prev = entry->lru_prev;
    else
        gs->lru_tail = entry->lru_prev;
    entry->lru_prev = entry->lru_next = UINT16_MAX;
}

static void cache_lru_append(struct inq_gl_scene *gs, uint16_t index)
{
    struct cache_entry *entry = &gs->cache[index];
    entry->lru_prev = gs->lru_tail;
    entry->lru_next = UINT16_MAX;
    if (gs->lru_tail != UINT16_MAX)
        gs->cache[gs->lru_tail].lru_next = index;
    else
        gs->lru_head = index;
    gs->lru_tail = index;
}

static void cache_lru_touch(struct inq_gl_scene *gs, uint16_t index)
{
    if (gs->lru_tail == index) return;
    cache_lru_unlink(gs, index);
    cache_lru_append(gs, index);
}

static void drop_cache_entry(struct inq_gl_scene *gs, struct batch *batch, size_t index)
{
    if (gs->cache_count == 0u || index >= gs->cache_count) return;
    struct cache_entry *entry = &gs->cache[index];
    uint16_t removed = (uint16_t)index;
    cache_lru_unlink(gs, removed);
    if (entry->atlas_page < 0) {
        if (batch_uses_tex(gs, batch, entry->tex)) flush_runs(gs, batch);
        gs->gl.DeleteTextures(1, &entry->tex);
    }
    gs->cache_bytes -= entry->bytes;
    cache_hash_erase(gs, entry->id);
    --gs->cache_count;
    if (index != gs->cache_count) {
        gs->cache[index] = gs->cache[gs->cache_count];
        *cache_hash_find(gs, gs->cache[index].id) = (uint16_t)index;
        if (gs->cache[index].lru_prev != UINT16_MAX)
            gs->cache[gs->cache[index].lru_prev].lru_next = (uint16_t)index;
        else
            gs->lru_head = (uint16_t)index;
        if (gs->cache[index].lru_next != UINT16_MAX)
            gs->cache[gs->cache[index].lru_next].lru_prev = (uint16_t)index;
        else
            gs->lru_tail = (uint16_t)index;
    }
}

static bool atlas_alloc_page(struct inq_gl_scene *gs, size_t page_idx)
{
    uint8_t *zero = calloc((size_t)gs->atlas_dim * gs->atlas_dim * 4u, 1);
    if (!zero) return false;

    struct gl_api *gl = &gs->gl;
    GLuint tex = 0;
    gl->GenTextures(1, &tex);
    if (!tex) {
        free(zero);
        return false;
    }
    gl->BindTexture(GL_TEXTURE_2D, tex);
    texture_params(gl);
    uint8_t white_tile[4u * 4u * 4u];
    memset(white_tile, 255, sizeof white_tile);
    gl->TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, gs->atlas_dim, gs->atlas_dim, 0,
                   GL_RGBA, GL_UNSIGNED_BYTE, zero);
    free(zero);
    if (gl->GetError() != GL_NO_ERROR) {
        gl->DeleteTextures(1, &tex);
        return false;
    }
    gl->TexSubImage2D(GL_TEXTURE_2D, 0, 1, 1, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, white_tile);

    gs->atlas[page_idx] = (struct atlas_page){
        .tex = tex, .shelf_x = 6u, .shelf_y = ATLAS_PAD, .shelf_h = 4u, .allocated = true
    };
    return true;
}

static bool atlas_try_place(struct atlas_page *page, uint32_t dim, uint32_t w, uint32_t h,
                            uint16_t *ox, uint16_t *oy)
{
    uint32_t x = page->shelf_x, y = page->shelf_y, shelf_h = page->shelf_h;
    if (x + w + ATLAS_PAD > dim) {
        y += shelf_h + ATLAS_PAD;
        x = ATLAS_PAD;
        shelf_h = 0u;
    }
    if (y + h + ATLAS_PAD > dim) return false;
    *ox = (uint16_t)x;
    *oy = (uint16_t)y;
    page->shelf_x = (uint16_t)(x + w + ATLAS_PAD);
    page->shelf_y = (uint16_t)y;
    page->shelf_h = (uint16_t)(shelf_h > h ? shelf_h : h);
    return true;
}

static int8_t atlas_place(struct inq_gl_scene *gs, struct batch *batch, uint32_t w,
                          uint32_t h, uint16_t *ox, uint16_t *oy)
{
    size_t unused = ATLAS_PAGES, oldest = ATLAS_PAGES;
    for (size_t i = 0u; i < gs->atlas_page_limit; ++i) {
        struct atlas_page *page = &gs->atlas[i];
        if (!page->allocated) {
            if (unused == ATLAS_PAGES) unused = i;
        } else {
            if (atlas_try_place(page, gs->atlas_dim, w, h, ox, oy)) return (int8_t)i;
            if (page->last_used_frame != gs->frame_seq &&
                (oldest == ATLAS_PAGES || page->last_used < gs->atlas[oldest].last_used))
                oldest = i;
        }
    }
    if (unused != ATLAS_PAGES) {
        if (!atlas_alloc_page(gs, unused)) return -2;
        if (atlas_try_place(&gs->atlas[unused], gs->atlas_dim, w, h, ox, oy)) return (int8_t)unused;
    }
    if (oldest == ATLAS_PAGES) return -1;

    struct atlas_page *page = &gs->atlas[oldest];
    if (batch_uses_tex(gs, batch, page->tex)) flush_runs(gs, batch);
    size_t kept = 0u;
    for (size_t i = 0u; i < gs->cache_count; ++i) {
        const struct cache_entry *entry = &gs->cache[i];
        if (entry->atlas_page == (int8_t)oldest) gs->cache_bytes -= entry->bytes;
        else gs->cache[kept++] = *entry;
    }
    gs->cache_count = kept;
    gs->lru_head = gs->lru_tail = UINT16_MAX;
    for (size_t i = 0u; i < kept; ++i) {
        gs->cache[i].lru_prev = gs->cache[i].lru_next = UINT16_MAX;
        cache_lru_append(gs, (uint16_t)i);
    }
    cache_hash_rebuild(gs);
    page->shelf_x = 6u;
    page->shelf_y = ATLAS_PAD;
    page->shelf_h = 4u;
    return atlas_try_place(page, gs->atlas_dim, w, h, ox, oy) ? (int8_t)oldest : -1;
}

static struct tex_ref cache_touch(struct inq_gl_scene *gs, struct cache_entry *entry)
{
    entry->used = ++gs->cache_clock;
    cache_lru_touch(gs, (uint16_t)(entry - gs->cache));
    if (entry->atlas_page < 0)
        return (struct tex_ref){entry->tex, entry->w, entry->h, 0u, 0u};

    struct atlas_page *page = &gs->atlas[entry->atlas_page];
    page->last_used = entry->used;
    page->last_used_frame = gs->frame_seq;
    return (struct tex_ref){entry->tex, gs->atlas_dim, gs->atlas_dim, entry->atlas_x, entry->atlas_y};
}

static struct tex_ref sprite_texture(struct inq_gl_scene *gs, struct batch *batch,
                                    const struct inq_surface_view *sprite)
{
    const struct tex_ref invalid = {0};
    uint32_t w = sprite->w, h = sprite->h;
    if (!sprite->rgba || w == 0u || h == 0u ||
        w > INQ_RENDER_MAX_DIM || h > INQ_RENDER_MAX_DIM ||
        sprite->stride_bytes < w * 4u) return invalid;

    const uint16_t *slot = sprite->cache_id ? cache_hash_find(gs, sprite->cache_id) : NULL;
    if (slot) {
        struct cache_entry *entry = &gs->cache[*slot];
        if (entry->w == w && entry->h == h) return cache_touch(gs, entry);
    }

    size_t row_bytes = (size_t)w * 4u;
    size_t bytes = row_bytes * h;
    const uint8_t *pixels = sprite->rgba;
    if (sprite->stride_bytes != row_bytes) {
        if (gs->scratch_cap < bytes) {
            uint8_t *scratch = realloc(gs->scratch, bytes);
            if (!scratch) return invalid;
            gs->scratch = scratch;
            gs->scratch_cap = bytes;
        }
        for (uint32_t y = 0u; y < h; ++y) {
            memcpy(gs->scratch + (size_t)y * row_bytes,
                   pixels + (size_t)y * sprite->stride_bytes, row_bytes);
        }
        pixels = gs->scratch;
    }

    struct gl_api *gl = &gs->gl;
    if (slot) drop_cache_entry(gs, batch, *slot);
    /* A valid sprite can exceed the cache budget on its own. */
    if (sprite->cache_id == 0u || bytes > CACHE_BYTES) {
        if (batch->uses_dynamic_tex) flush_runs(gs, batch);
        gl->BindTexture(GL_TEXTURE_2D, gs->dynamic_tex);
        if (gs->dynamic_w == w && gs->dynamic_h == h) {
            gl->TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, (GLsizei)w, (GLsizei)h,
                              GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        } else {
            texture_params(gl);
            gl->TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)w, (GLsizei)h, 0,
                           GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        }
        if (gs->dynamic_w != w || gs->dynamic_h != h) {
            if (gl->GetError() != GL_NO_ERROR) {
                gs->dynamic_w = gs->dynamic_h = 0u;
                return invalid;
            }
        }
        gs->dynamic_w = w;
        gs->dynamic_h = h;
        return (struct tex_ref){gs->dynamic_tex, w, h, 0u, 0u};
    }

    uint16_t ox = 0u, oy = 0u;
    int8_t page_idx = -1;
    if (w <= gs->atlas_max_sprite && h <= gs->atlas_max_sprite)
        page_idx = atlas_place(gs, batch, w, h, &ox, &oy);
    if (page_idx == -2) return invalid;

    while (gs->cache_bytes + bytes > CACHE_BYTES || gs->cache_count >= CACHE_ENTRIES) {
        if (gs->cache_count == 0u || gs->lru_head == UINT16_MAX) break;
        drop_cache_entry(gs, batch, gs->lru_head);
    }
    GLuint tex = 0;
    if (page_idx >= 0) {
        tex = gs->atlas[page_idx].tex;
        gl->BindTexture(GL_TEXTURE_2D, tex);
        gl->TexSubImage2D(GL_TEXTURE_2D, 0, (GLint)ox, (GLint)oy, (GLsizei)w, (GLsizei)h,
                          GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    } else {
        gl->GenTextures(1, &tex);
        if (!tex) return invalid;
        gl->BindTexture(GL_TEXTURE_2D, tex);
        texture_params(gl);
        gl->TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)w, (GLsizei)h, 0,
                       GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        if (gl->GetError() != GL_NO_ERROR) {
            gl->DeleteTextures(1, &tex);
            return invalid;
        }
    }
    struct cache_entry *entry = &gs->cache[gs->cache_count];
    *entry = (struct cache_entry){
        .id = sprite->cache_id, .tex = tex, .w = w, .h = h, .bytes = bytes,
        .atlas_page = page_idx, .atlas_x = ox, .atlas_y = oy,
        .lru_prev = UINT16_MAX, .lru_next = UINT16_MAX
    };
    cache_lru_append(gs, (uint16_t)gs->cache_count);
    cache_hash_insert(gs, entry->id, (uint16_t)gs->cache_count);
    ++gs->cache_count;
    gs->cache_bytes += bytes;
    return cache_touch(gs, entry);
}

size_t inq_gl_scene_preupload_sprites(struct inq_gl_scene *gs,
                                     const struct inq_surface_view *sprites, size_t count)
{
    if (!gs || !sprites || count == 0u) return 0u;
    SDL_GLContext previous_ctx = SDL_GL_GetCurrentContext();
    SDL_Window *previous_window = SDL_GL_GetCurrentWindow();
    bool switched = previous_ctx != gs->ctx;
    if (switched && SDL_GL_MakeCurrent(gs->window, gs->ctx) != 0) return 0u;

    gs->gl.ActiveTexture(GL_TEXTURE0);
    struct batch empty_batch = {0};
    size_t uploaded = 0u;
    for (size_t i = 0u; i < count; ++i) {
        if (sprites[i].cache_id == 0u || cache_hash_find(gs, sprites[i].cache_id)) continue;
        if (sprite_texture(gs, &empty_batch, &sprites[i]).tex) ++uploaded;
    }
    if (switched) SDL_GL_MakeCurrent(previous_ctx ? previous_window : gs->window, previous_ctx);
    return uploaded;
}

static struct vertex make_vertex(float x, float y, float u, float v, struct inq_rgba8 color)
{
    return (struct vertex){x, y, u, v, color.r, color.g, color.b, color.a};
}

static void rect_corners(struct vertex corners[4], struct inq_rect_i32 rect,
                         float u0, float v0, float u1, float v1, struct inq_rgba8 color)
{
    float x0 = (float)rect.x, x1 = (float)((int64_t)rect.x + rect.w);
    float y0 = (float)rect.y, y1 = (float)((int64_t)rect.y + rect.h);
    corners[0] = make_vertex(x0, y0, u0, v0, color);
    corners[1] = make_vertex(x1, y0, u1, v0, color);
    corners[2] = make_vertex(x0, y1, u0, v1, color);
    corners[3] = make_vertex(x1, y1, u1, v1, color);
}

static void write_quad(struct vertex *dst, const struct vertex corners[4])
{
    dst[0] = corners[0];
    dst[1] = corners[1];
    dst[2] = corners[2];
    dst[3] = corners[1];
    dst[4] = corners[2];
    dst[5] = corners[3];
}

static void emit_quad(struct inq_gl_scene *gs, struct batch *batch, GLuint tex,
                      enum inq_blend_mode blend, const struct inq_rect_i32 *clip,
                      bool warm_tint, const struct vertex corners[4])
{
    if (batch->vert_count + 6u > FRAME_VERTS || batch->run_count == FRAME_RUNS)
        flush_runs(gs, batch);

    struct draw_run *run = batch->run_count ? &gs->runs[batch->run_count - 1u] : NULL;
    if (!run || run->warm_tint != warm_tint || run->tex != tex || run->blend != blend || run->has_clip != (clip != NULL) ||
        (clip && !same_rect(&run->clip, clip))) {
        run = &gs->runs[batch->run_count++];
        *run = (struct draw_run){
            .tex = tex, .blend = blend, .has_clip = clip != NULL, .warm_tint = warm_tint, .first = batch->vert_count
        };
        if (clip) run->clip = *clip;
    }
    write_quad(&gs->frame_verts[batch->vert_count], corners);
    run->count += 6u;
    batch->vert_count += 6u;
    if (tex == gs->dynamic_tex) batch->uses_dynamic_tex = true;
}

static bool emit_command(struct inq_gl_scene *gs, struct batch *batch,
                         const struct inq_draw_cmd *cmd, int32_t gw, int32_t gh)
{
    if ((unsigned)cmd->blend >= sizeof blends / sizeof blends[0]) return false;
    struct inq_rect_i32 clip;
    if (cmd->has_clip &&
        !clip_to_target(cmd->clip.x, cmd->clip.y, (int64_t)cmd->clip.x + cmd->clip.w,
                        (int64_t)cmd->clip.y + cmd->clip.h, gw, gh, &clip)) return true;

    struct vertex corners[4];
    GLuint tex = gs->white_tex;
    switch (cmd->kind) {
    case INQ_DRAW_RECT:
        if (gs->atlas[0].allocated) {
            tex = gs->atlas[0].tex;
            float uv = 2.5f / (float)gs->atlas_dim;
            rect_corners(corners, cmd->dst, uv, uv, uv, uv, cmd->color);
        } else {
            rect_corners(corners, cmd->dst, 0.0f, 0.0f, 1.0f, 1.0f, cmd->color);
        }
        for (size_t i = 0u; i < 4u; ++i) { corners[i].x += cmd->sub_x; corners[i].y += cmd->sub_y; }
        break;
    case INQ_DRAW_SPRITE: {
        const struct inq_surface_view *sprite = &cmd->sprite;
        struct inq_rect_i32 src = cmd->src;
        if (src.x == 0 && src.y == 0 && src.w == 0u && src.h == 0u) {
            src.w = sprite->w;
            src.h = sprite->h;
        }
        if (src.x < 0 || src.y < 0 || src.w == 0u || src.h == 0u ||
            (uint64_t)src.x + src.w > sprite->w || (uint64_t)src.y + src.h > sprite->h)
            return false;
        if (cmd->dst.w == 0u || cmd->dst.h == 0u) return false;
        struct tex_ref ref = sprite_texture(gs, batch, sprite);
        tex = ref.tex;
        if (!tex) return false;
        uint32_t sx = (uint32_t)src.x + ref.off_x, sy = (uint32_t)src.y + ref.off_y;
        double u_shift = (src.w != cmd->dst.w)
            ? (0.5 - 0.5 * (double)src.w) / (double)cmd->dst.w : 0.0;
        double v_shift = (src.h != cmd->dst.h)
            ? (0.5 - 0.5 * (double)src.h) / (double)cmd->dst.h : 0.0;
        float u_left = (float)((cmd->flip_x
            ? ((double)(sx + src.w) - u_shift)
            : ((double)sx + u_shift)) / (double)ref.tex_w);
        float u_right = (float)((cmd->flip_x
            ? ((double)sx - u_shift)
            : ((double)(sx + src.w) + u_shift)) / (double)ref.tex_w);
        float v0 = (float)(((double)sy + v_shift) / (double)ref.tex_h);
        float v1 = (float)(((double)(sy + src.h) + v_shift) / (double)ref.tex_h);
        rect_corners(corners, cmd->dst, u_left, v0, u_right, v1, cmd->color);
        for (size_t i = 0u; i < 4u; ++i) { corners[i].x += cmd->sub_x; corners[i].y += cmd->sub_y; }
        break;
    }
    case INQ_DRAW_QUAD: {
        const struct inq_surface_view *sprite = &cmd->sprite;
        struct tex_ref ref = sprite_texture(gs, batch, sprite);
        tex = ref.tex;
        if (!tex) return false;
        for (uint32_t i = 0u; i < 4u; ++i) {
            float u = (float)(ref.off_x + (i % 2u) * sprite->w) / (float)ref.tex_w;
            float v = (float)(ref.off_y + (i / 2u) * sprite->h) / (float)ref.tex_h;
            corners[i] = make_vertex((float)cmd->quad[2u * i] + cmd->sub_x, (float)cmd->quad[2u * i + 1u] + cmd->sub_y,
                                     u, v, cmd->corner_color[i]);
        }
        break;
    }
    default:
        return false;
    }
    if (cmd->blend == INQ_BLEND_PREMUL) {
        /* Textures are already premultiplied; scale only vertex tint RGB, matching render.c's div255_round. */
        for (size_t i = 0u; i < 4u; ++i) {
            corners[i].r = (uint8_t)(((uint16_t)corners[i].r * corners[i].a + 127u) / 255u);
            corners[i].g = (uint8_t)(((uint16_t)corners[i].g * corners[i].a + 127u) / 255u);
            corners[i].b = (uint8_t)(((uint16_t)corners[i].b * corners[i].a + 127u) / 255u);
        }
    }
    emit_quad(gs, batch, tex, cmd->blend, cmd->has_clip ? &clip : NULL, false, corners);
    return true;
}

static bool cmd_index_leq(const struct inq_scene *s, uint16_t ia, uint16_t ib)
{
    const struct inq_draw_cmd *a = &s->cmds[ia];
    const struct inq_draw_cmd *b = &s->cmds[ib];
    if (a->layer != b->layer) return a->layer < b->layer;
    if (a->y_sort_key != b->y_sort_key) return a->y_sort_key < b->y_sort_key;
    if (a->submit_order != b->submit_order) return a->submit_order < b->submit_order;
    return ia <= ib;
}

static void build_sorted_order(const struct inq_scene *s, uint16_t *order, uint32_t layer_off[5])
{
    uint16_t tmp[INQ_SCENE_MAX_CMDS];
    uint32_t count[4] = {0}, offset[5] = {0}, next[4];
    bool sorted[4] = {true, true, true, true};
    for (uint32_t i = 0; i < s->count; ++i)
        ++count[s->cmds[i].layer < 3u ? s->cmds[i].layer : 3u];
    for (uint32_t b = 0; b < 4; ++b) {
        offset[b + 1] = offset[b] + count[b];
        next[b] = offset[b];
    }
    memcpy(layer_off, offset, sizeof offset);
    for (uint32_t i = 0; i < s->count; ++i) {
        uint32_t b = s->cmds[i].layer < 3u ? s->cmds[i].layer : 3u;
        if (next[b] > offset[b] && !cmd_index_leq(s, order[next[b] - 1], (uint16_t)i))
            sorted[b] = false;
        order[next[b]++] = (uint16_t)i;
    }
    for (uint32_t b = 0; b < 4; ++b) {
      if (sorted[b]) continue;
      uint32_t n = offset[b + 1];
      for (uint32_t width = 1u; width < count[b]; width *= 2u) {
        for (uint32_t i = offset[b]; i < n; i += 2u * width) {
            uint32_t mid = (i + width < n) ? (i + width) : n;
            uint32_t end = (i + 2u * width < n) ? (i + 2u * width) : n;
            uint32_t l = i, r = mid, k = i;
            while (l < mid && r < end) {
                tmp[k++] = cmd_index_leq(s, order[l], order[r]) ? order[l++] : order[r++];
            }
            while (l < mid) tmp[k++] = order[l++];
            while (r < end) tmp[k++] = order[r++];
        }
        memcpy(order + offset[b], tmp + offset[b], (size_t)count[b] * sizeof order[0]);
      }
    }
}

static void draw_player_light_offset(struct inq_gl_scene *gs, const struct inq_scene *scene,
                                     int32_t gw, int32_t gh, int32_t px_off, int32_t py_off)
{
    int64_t r = scene->player_light_radius;
    if (!scene->has_player_light || r <= 0 || scene->player_light_peak == 0u) return;

    int64_t px = (int64_t)scene->player_light_x + px_off, py = (int64_t)scene->player_light_y + py_off;
    struct inq_rect_i32 bounds;
    int64_t pad = (scene->player_light_sub_x != 0.0f || scene->player_light_sub_y != 0.0f) ? 1 : 0;
    if (!clip_to_target(px - r - pad, py - r - pad, px + r + pad, py + r + pad,
                        gw, gh, &bounds)) return;

    struct gl_api *gl = &gs->gl;
    gl->UseProgram(gs->light_prog);
    gl->Uniform2f(gs->light_size, (float)gw, (float)gh);
    gl->Uniform2f(gs->light_center, (float)px + scene->player_light_sub_x + 0.5f,
                  (float)py + scene->player_light_sub_y + 0.5f);
    gl->Uniform1f(gs->light_radius, (float)r);
    gl->Uniform1f(gs->light_peak, scene->player_light_peak / 255.0f);
    gl->BlendFuncSeparate(GL_ONE, GL_ONE, GL_ZERO, GL_ONE);

    struct vertex corners[4];
    rect_corners(corners, bounds, 0.0f, 0.0f, 1.0f, 1.0f,
                 (struct inq_rgba8){255, 255, 255, 255});
    write_quad(gs->frame_verts, corners);
    upload_vertices(gs, 6u);
    gl->DrawArrays(GL_TRIANGLES, 0, 6);
}

static void draw_player_light(struct inq_gl_scene *gs, const struct inq_scene *scene,
                              int32_t gw, int32_t gh)
{
    draw_player_light_offset(gs, scene, gw, gh, 0, 0);
}

static void apply_lightmap(struct inq_gl_scene *gs, struct batch *batch, int32_t gw, int32_t gh,
                           bool warm_tint)
{
    struct vertex corners[4];
    rect_corners(corners, (struct inq_rect_i32){0, 0, (uint32_t)gw, (uint32_t)gh},
                 0.0f, 0.0f, 1.0f, 1.0f, (struct inq_rgba8){255, 255, 255, 255});
    emit_quad(gs, batch, gs->lightmap_target.tex, INQ_BLEND_MODULATE, NULL, warm_tint, corners);
}

bool inq_gl_scene_render(struct inq_gl_scene *gs, const struct inq_scene *scene,
                         int32_t gw, int32_t gh, uint32_t *out_tex)
{
    if (!gs || !scene || !out_tex || gw <= 0 || gh <= 0 ||
        gw > (int32_t)INQ_RENDER_MAX_DIM || gh > (int32_t)INQ_RENDER_MAX_DIM ||
        scene->count > INQ_SCENE_MAX_CMDS) return false;
    ++gs->frame_seq;

    SDL_GLContext previous_ctx = SDL_GL_GetCurrentContext();
    SDL_Window *previous_window = SDL_GL_GetCurrentWindow();
    bool switched = previous_ctx != gs->ctx || previous_window != gs->window;
    if (switched && SDL_GL_MakeCurrent(gs->window, gs->ctx) != 0) return false;

    struct gl_api *gl = &gs->gl;
    bool ok = false;
    gs->world_reused = false;
    gl->ActiveTexture(GL_TEXTURE0);
    bool scene_resized = gs->scene_target.w != gw || gs->scene_target.h != gh;
    if (scene_resized) gs->world_cache_valid = false;
    if (!resize_target(gl, &gs->scene_target, gw, gh)) goto restore;

    uint16_t order[INQ_SCENE_MAX_CMDS];
    uint32_t layer_off[5];
    build_sorted_order(scene, order, layer_off);
    struct inq_hash64 world_hash_state;
    inq_hash64_init(&world_hash_state);
    bool can_cache = true;
    for (uint32_t i = layer_off[0]; i < layer_off[4]; ++i) {
        const struct inq_draw_cmd *cmd = &scene->cmds[order[i]];
        if ((cmd->kind == INQ_DRAW_SPRITE || cmd->kind == INQ_DRAW_QUAD) && cmd->sprite.cache_id == 0u)
            can_cache = false;
        hash_hud_command(&world_hash_state, cmd);
    }
    inq_hash64_bytes(&world_hash_state, &scene->clear_color, sizeof scene->clear_color);
    inq_hash64_u32_le(&world_hash_state, (uint32_t)scene->use_lightmap);
    inq_hash64_u32_le(&world_hash_state, (uint32_t)scene->player_light_x);
    inq_hash64_u32_le(&world_hash_state, (uint32_t)scene->player_light_y);
    inq_hash64_u32_le(&world_hash_state, scene->player_light_radius);
    inq_hash64_u32_le(&world_hash_state, scene->player_light_peak);
    inq_hash64_u32_le(&world_hash_state, scene->lightmap_ambient);
    inq_hash64_u32_le(&world_hash_state, (uint32_t)scene->lightmap_warm_tint);
    inq_hash64_u32_le(&world_hash_state, 0u);
    inq_hash64_bytes(&world_hash_state, &scene->world_subpan_x, sizeof scene->world_subpan_x);
    inq_hash64_bytes(&world_hash_state, &scene->world_subpan_y, sizeof scene->world_subpan_y);
    uint64_t world_hash = inq_hash64_finish(&world_hash_state);
    if (can_cache && gs->world_cache_valid && !gs->world_cache_split &&
        world_hash == gs->world_cache_hash &&
        gw == gs->world_cache_w && gh == gs->world_cache_h) {
        gs->world_reused = true;
        ok = true;
        goto cleanup;
    }
    gs->world_cache_valid = false;
    struct batch batch = {0};
    gs->cur_gw = gw;
    gs->cur_gh = gh;
    gs->active_prog = 0;
    gs->active_mode = -1;
    gl->EnableVertexAttribArray(0);
    gl->EnableVertexAttribArray(1);
    gl->EnableVertexAttribArray(2);
    gl->Viewport(0, 0, gw, gh);
    gl->Enable(GL_BLEND);
    gl->Disable(GL_SCISSOR_TEST);

    if (scene->use_lightmap) {
        if (!resize_target(gl, &gs->lightmap_target, gw, gh)) goto cleanup;
        gl->BindFramebuffer(GL_FRAMEBUFFER, gs->lightmap_target.fbo);
        float ambient = scene->lightmap_ambient / 255.0f;
        gl->ClearColor(ambient, ambient, ambient, 1.0f);
        gl->Clear(GL_COLOR_BUFFER_BIT);
        draw_player_light(gs, scene, gw, gh);
        gs->active_prog = 0;
        gs->active_mode = -1;
        for (uint32_t i = layer_off[0]; i < layer_off[4]; ++i) {
            const struct inq_draw_cmd *cmd = &scene->cmds[order[i]];
            if (cmd->blend == INQ_BLEND_LIGHTMAP_ADD &&
                !emit_command(gs, &batch, cmd, gw, gh)) goto cleanup;
        }
        flush_runs(gs, &batch);
    }

    gl->BindFramebuffer(GL_FRAMEBUFFER, gs->scene_target.fbo);
    gl->Disable(GL_SCISSOR_TEST);
    struct inq_rgba8 clear = scene->clear_color;
    gl->ClearColor(clear.r / 255.0f, clear.g / 255.0f, clear.b / 255.0f, clear.a / 255.0f);
    gl->Clear(GL_COLOR_BUFFER_BIT);
    gs->active_prog = 0;
    gs->active_mode = -1;

    bool lightmap_applied = false;
    for (uint32_t i = layer_off[0]; i < layer_off[4]; ++i) {
        const struct inq_draw_cmd *cmd = &scene->cmds[order[i]];
        if (cmd->blend == INQ_BLEND_LIGHTMAP_ADD) continue;
        if (scene->use_lightmap && !lightmap_applied && cmd->layer >= 2u) {
            apply_lightmap(gs, &batch, gw, gh, scene->lightmap_warm_tint);
            lightmap_applied = true;
        }
        if (!emit_command(gs, &batch, cmd, gw, gh)) goto cleanup;
    }
    if (scene->use_lightmap && !lightmap_applied)
        apply_lightmap(gs, &batch, gw, gh, scene->lightmap_warm_tint);
    flush_runs(gs, &batch);
    gs->world_cache_valid = can_cache;
    gs->world_cache_split = false;
    gs->world_cache_hash = world_hash;
    gs->world_cache_w = gw;
    gs->world_cache_h = gh;
    ok = true;

cleanup:
    if (!ok) gs->world_cache_valid = false;
    gl->Disable(GL_SCISSOR_TEST);
    gl->Disable(GL_BLEND);
    gl->DisableVertexAttribArray(2);
    gl->DisableVertexAttribArray(1);
    gl->DisableVertexAttribArray(0);
restore:
    gl->BindFramebuffer(GL_FRAMEBUFFER, 0);
    if (switched &&
        SDL_GL_MakeCurrent(previous_ctx ? previous_window : gs->window, previous_ctx) != 0)
        ok = false;
    if (ok) *out_tex = gs->scene_target.tex;
    return ok;
}

static bool is_world(const struct inq_draw_cmd *cmd)
{
    return cmd->layer < 2u || (cmd->layer == 2u && cmd->y_sort_key <= 0);
}

static void hash_hud_rect(struct inq_hash64 *hash, struct inq_rect_i32 rect)
{
    inq_hash64_u32_le(hash, (uint32_t)rect.x);
    inq_hash64_u32_le(hash, (uint32_t)rect.y);
    inq_hash64_u32_le(hash, rect.w);
    inq_hash64_u32_le(hash, rect.h);
}

static void hash_hud_command(struct inq_hash64 *hash, const struct inq_draw_cmd *cmd)
{
    inq_hash64_u32_le(hash, (uint32_t)cmd->kind);
    inq_hash64_u32_le(hash, cmd->layer);
    inq_hash64_u32_le(hash, (uint32_t)cmd->y_sort_key);
    inq_hash64_u32_le(hash, (uint32_t)cmd->blend);
    inq_hash64_u32_le(hash, (uint32_t)cmd->flip_x);
    hash_hud_rect(hash, cmd->dst);
    hash_hud_rect(hash, cmd->src);
    inq_hash64_bytes(hash, &cmd->color, sizeof cmd->color);
    inq_hash64_u32_le(hash, (uint32_t)cmd->has_clip);
    hash_hud_rect(hash, cmd->clip);
    inq_hash64_bytes(hash, &cmd->sub_x, sizeof cmd->sub_x);
    inq_hash64_bytes(hash, &cmd->sub_y, sizeof cmd->sub_y);
    if (cmd->kind == INQ_DRAW_SPRITE || cmd->kind == INQ_DRAW_QUAD) {
        inq_hash64_u64_le(hash, cmd->sprite.cache_id);
        inq_hash64_u32_le(hash, cmd->sprite.w);
        inq_hash64_u32_le(hash, cmd->sprite.h);
    }
    if (cmd->kind == INQ_DRAW_QUAD) {
        for (size_t i = 0; i < 8u; ++i)
            inq_hash64_u32_le(hash, (uint32_t)cmd->quad[i]);
        for (size_t i = 0; i < 4u; ++i)
            inq_hash64_bytes(hash, &cmd->corner_color[i], sizeof cmd->corner_color[i]);
    }
}

static bool emit_world_command(struct inq_gl_scene *gs, struct batch *batch,
                               const struct inq_draw_cmd *cmd, int32_t ww, int32_t wh, int pad)
{
    if (pad == 0) return emit_command(gs, batch, cmd, ww, wh);
    struct inq_draw_cmd shifted = *cmd;
    shifted.sub_x += (float)pad;
    shifted.sub_y += (float)pad;
    if (shifted.has_clip) {
        /* Saturation is safe here: these coordinates are beyond the target. */
        shifted.clip.x = shifted.clip.x > INT32_MAX - pad ? INT32_MAX : shifted.clip.x + pad;
        shifted.clip.y = shifted.clip.y > INT32_MAX - pad ? INT32_MAX : shifted.clip.y + pad;
    }
    return emit_command(gs, batch, &shifted, ww, wh);
}

bool inq_gl_scene_render_world_and_hud(struct inq_gl_scene *gs, const struct inq_scene *scene,
                                      int32_t gw, int32_t gh, bool allow_subpan, uint32_t *out_world_tex,
                                      int32_t *out_world_w, int32_t *out_world_h,
                                      uint32_t *out_hud_tex, bool *out_has_hud)
{
    if (!gs || !scene || !out_world_tex || !out_world_w || !out_world_h ||
        !out_hud_tex || !out_has_hud) return false;
    gs->world_reused = false;
    bool use_subpan = allow_subpan && scene->world_subpan_active;
    if (!use_subpan && scene->gfx_biome == INQ_BIOME_NONE) {
        gs->hud_cache_valid = false;
        if (!inq_gl_scene_render(gs, scene, gw, gh, out_world_tex)) return false;
        *out_world_w = gw; *out_world_h = gh; *out_hud_tex = 0; *out_has_hud = false;
        return true;
    }
    int pad = use_subpan ? 2 : 0;
    if (gw <= 0 || gh <= 0 || gw > (int32_t)INQ_RENDER_MAX_DIM - 2 * pad ||
        gh > (int32_t)INQ_RENDER_MAX_DIM - 2 * pad || scene->count > INQ_SCENE_MAX_CMDS) return false;
    int32_t ww = gw + 2 * pad, wh = gh + 2 * pad;
    bool has_hud = false, ok = false;
    for (uint32_t i = 0; i < scene->count; ++i)
        if (!is_world(&scene->cmds[i]) && scene->cmds[i].blend != INQ_BLEND_LIGHTMAP_ADD)
            has_hud = true;
    if (!has_hud) gs->hud_cache_valid = false;
    SDL_GLContext previous_ctx = SDL_GL_GetCurrentContext();
    SDL_Window *previous_window = SDL_GL_GetCurrentWindow();
    bool switched = previous_ctx != gs->ctx || previous_window != gs->window;
    if (switched && SDL_GL_MakeCurrent(gs->window, gs->ctx) != 0) return false;
    ++gs->frame_seq;
    struct gl_api *gl = &gs->gl;
    gl->ActiveTexture(GL_TEXTURE0);
    bool hud_resized = gs->hud_target.w != gw || gs->hud_target.h != gh;
    if (has_hud && hud_resized) gs->hud_cache_valid = false;
    bool world_resized = gs->world_target.w != ww || gs->world_target.h != wh ||
                         (scene->use_lightmap &&
                          (gs->lightmap_target.w != ww || gs->lightmap_target.h != wh));
    if (world_resized) gs->world_cache_valid = false;
    if (!resize_target(gl, &gs->world_target, ww, wh) ||
        (has_hud && !resize_target(gl, &gs->hud_target, gw, gh)) ||
        (scene->use_lightmap && !resize_target(gl, &gs->lightmap_target, ww, wh))) goto restore_split;
    uint16_t order[INQ_SCENE_MAX_CMDS];
    uint32_t layer_off[5];
    build_sorted_order(scene, order, layer_off);
    struct inq_hash64 hash;
    inq_hash64_init(&hash);
    bool world_cacheable = true;
    uint32_t world_cmd_count = layer_off[3] - layer_off[0];
    uint64_t world_hash = 0;
    if (world_cmd_count != gs->world_cache_cmd_count || world_cacheable) {
        struct inq_hash64 world_hash_state;
        inq_hash64_init(&world_hash_state);
        for (uint32_t i = layer_off[0]; i < layer_off[4]; ++i) {
            const struct inq_draw_cmd *cmd = &scene->cmds[order[i]];
            if (!is_world(cmd) && cmd->blend != INQ_BLEND_LIGHTMAP_ADD) continue;
            if ((cmd->kind == INQ_DRAW_SPRITE || cmd->kind == INQ_DRAW_QUAD) && cmd->sprite.cache_id == 0u)
                world_cacheable = false;
            hash_hud_command(&world_hash_state, cmd);
        }
        inq_hash64_bytes(&world_hash_state, &scene->clear_color, sizeof scene->clear_color);
        inq_hash64_u32_le(&world_hash_state, (uint32_t)scene->use_lightmap);
        inq_hash64_u32_le(&world_hash_state, (uint32_t)scene->player_light_x);
        inq_hash64_u32_le(&world_hash_state, (uint32_t)scene->player_light_y);
        inq_hash64_u32_le(&world_hash_state, scene->player_light_radius);
        inq_hash64_u32_le(&world_hash_state, scene->player_light_peak);
        inq_hash64_u32_le(&world_hash_state, scene->lightmap_ambient);
        inq_hash64_u32_le(&world_hash_state, (uint32_t)scene->lightmap_warm_tint);
        inq_hash64_u32_le(&world_hash_state, (uint32_t)pad);
        inq_hash64_bytes(&world_hash_state, &scene->world_subpan_x, sizeof scene->world_subpan_x);
        inq_hash64_bytes(&world_hash_state, &scene->world_subpan_y, sizeof scene->world_subpan_y);
        world_hash = inq_hash64_finish(&world_hash_state);
    }
    bool world_matches = world_cacheable && gs->world_cache_valid && gs->world_cache_split &&
                         gs->world_cache_hash == world_hash &&
                         gs->world_cache_w == ww && gs->world_cache_h == wh;
    gs->world_reused = world_matches;
    bool hud_cacheable = true;
    if (has_hud) {
        for (uint32_t i = layer_off[0]; i < layer_off[4]; ++i) {
            const struct inq_draw_cmd *cmd = &scene->cmds[order[i]];
            if (is_world(cmd) || cmd->blend == INQ_BLEND_LIGHTMAP_ADD) continue;
            if ((cmd->kind == INQ_DRAW_SPRITE || cmd->kind == INQ_DRAW_QUAD) &&
                cmd->sprite.cache_id == 0u) hud_cacheable = false;
            hash_hud_command(&hash, cmd);
        }
    }
    uint64_t hud_hash = inq_hash64_finish(&hash);
    struct batch batch = {0};
    gs->cur_gw = ww; gs->cur_gh = wh; gs->active_prog = 0; gs->active_mode = -1;
    gl->EnableVertexAttribArray(0); gl->EnableVertexAttribArray(1); gl->EnableVertexAttribArray(2);
    gl->Viewport(0, 0, ww, wh); gl->Enable(GL_BLEND); gl->Disable(GL_SCISSOR_TEST);
    if (!world_matches) gs->world_cache_valid = false;
    if (!world_matches && scene->use_lightmap) {
        gl->BindFramebuffer(GL_FRAMEBUFFER, gs->lightmap_target.fbo);
        float ambient = scene->lightmap_ambient / 255.0f;
        gl->ClearColor(ambient, ambient, ambient, 1.0f); gl->Clear(GL_COLOR_BUFFER_BIT);
        draw_player_light_offset(gs, scene, ww, wh, pad, pad);
        gs->active_prog = 0; gs->active_mode = -1;
        for (uint32_t i = layer_off[0]; i < layer_off[4]; ++i) {
            const struct inq_draw_cmd *cmd = &scene->cmds[order[i]];
            if (cmd->blend == INQ_BLEND_LIGHTMAP_ADD &&
                !emit_world_command(gs, &batch, cmd, ww, wh, pad)) goto cleanup_split;
        }
        flush_runs(gs, &batch);
    }
    if (!world_matches) {
    gl->BindFramebuffer(GL_FRAMEBUFFER, gs->world_target.fbo); gl->Disable(GL_SCISSOR_TEST);
    struct inq_rgba8 clear = scene->clear_color;
    gl->ClearColor(clear.r / 255.0f, clear.g / 255.0f, clear.b / 255.0f, clear.a / 255.0f);
    gl->Clear(GL_COLOR_BUFFER_BIT); gs->active_prog = 0; gs->active_mode = -1;
    for (uint32_t i = layer_off[0]; i < layer_off[2]; ++i) {
        const struct inq_draw_cmd *cmd = &scene->cmds[order[i]];
        if (cmd->layer < 2u && cmd->blend != INQ_BLEND_LIGHTMAP_ADD &&
            !emit_world_command(gs, &batch, cmd, ww, wh, pad)) goto cleanup_split;
    }
    if (scene->use_lightmap) apply_lightmap(gs, &batch, ww, wh, scene->lightmap_warm_tint);
    for (uint32_t i = layer_off[2]; i < layer_off[3]; ++i) {
        const struct inq_draw_cmd *cmd = &scene->cmds[order[i]];
        if (cmd->layer == 2u && is_world(cmd) && cmd->blend != INQ_BLEND_LIGHTMAP_ADD &&
            !emit_world_command(gs, &batch, cmd, ww, wh, pad)) goto cleanup_split;
    }
    flush_runs(gs, &batch);
    gs->world_cache_valid = world_cacheable;
    gs->world_cache_split = true;
    gs->world_cache_hash = world_hash;
    gs->world_cache_cmd_count = world_cmd_count;
    gs->world_cache_w = ww;
    gs->world_cache_h = wh;
    }
    if (has_hud && !(hud_cacheable && !hud_resized && gs->hud_cache_valid &&
                     gs->hud_cache_w == gw && gs->hud_cache_h == gh &&
                     gs->hud_cache_hash == hud_hash)) {
        gs->hud_cache_valid = false;
        gl->BindFramebuffer(GL_FRAMEBUFFER, gs->hud_target.fbo); gl->Disable(GL_SCISSOR_TEST);
        gl->Viewport(0, 0, gw, gh); gl->ClearColor(0, 0, 0, 0); gl->Clear(GL_COLOR_BUFFER_BIT);
        gs->cur_gw = gw; gs->cur_gh = gh; gs->active_prog = 0; gs->active_mode = -1;
        for (uint32_t i = layer_off[0]; i < layer_off[4]; ++i) {
            const struct inq_draw_cmd *cmd = &scene->cmds[order[i]];
            if (!is_world(cmd) && cmd->blend != INQ_BLEND_LIGHTMAP_ADD &&
                !emit_command(gs, &batch, cmd, gw, gh)) goto cleanup_split;
        }
        flush_runs(gs, &batch);
        gs->hud_cache_valid = hud_cacheable;
        gs->hud_cache_hash = hud_hash;
        gs->hud_cache_w = gw;
        gs->hud_cache_h = gh;
    }
    ok = true;
cleanup_split:
    if (!ok) { gs->hud_cache_valid = false; gs->world_cache_valid = false; }
    gl->Disable(GL_SCISSOR_TEST); gl->Disable(GL_BLEND);
    gl->DisableVertexAttribArray(2); gl->DisableVertexAttribArray(1); gl->DisableVertexAttribArray(0);
restore_split:
    gl->BindFramebuffer(GL_FRAMEBUFFER, 0);
    if (switched && SDL_GL_MakeCurrent(previous_ctx ? previous_window : gs->window, previous_ctx) != 0)
        ok = false;
    if (ok) {
        *out_world_tex = gs->world_target.tex; *out_world_w = ww; *out_world_h = wh;
        *out_hud_tex = has_hud ? gs->hud_target.tex : 0; *out_has_hud = has_hud;
    }
    return ok;
}

void inq_gl_scene_destroy(struct inq_gl_scene *gs)
{
    if (!gs) return;
    SDL_GLContext previous_ctx = SDL_GL_GetCurrentContext();
    SDL_Window *previous_window = SDL_GL_GetCurrentWindow();
    if (previous_ctx == gs->ctx || SDL_GL_MakeCurrent(gs->window, gs->ctx) == 0) {
        struct gl_api *gl = &gs->gl;
        if (gs->scene_target.fbo) gl->DeleteFramebuffers(1, &gs->scene_target.fbo);
        if (gs->lightmap_target.fbo) gl->DeleteFramebuffers(1, &gs->lightmap_target.fbo);
        if (gs->world_target.fbo) gl->DeleteFramebuffers(1, &gs->world_target.fbo);
        if (gs->hud_target.fbo) gl->DeleteFramebuffers(1, &gs->hud_target.fbo);
        if (gs->scene_target.tex) gl->DeleteTextures(1, &gs->scene_target.tex);
        if (gs->lightmap_target.tex) gl->DeleteTextures(1, &gs->lightmap_target.tex);
        if (gs->world_target.tex) gl->DeleteTextures(1, &gs->world_target.tex);
        if (gs->hud_target.tex) gl->DeleteTextures(1, &gs->hud_target.tex);
        if (gs->white_tex) gl->DeleteTextures(1, &gs->white_tex);
        if (gs->dynamic_tex) gl->DeleteTextures(1, &gs->dynamic_tex);
        for (size_t i = 0; i < gs->cache_count; ++i) {
            if (gs->cache[i].atlas_page < 0) gl->DeleteTextures(1, &gs->cache[i].tex);
        }
        for (size_t i = 0; i < ATLAS_PAGES; ++i) {
            if (gs->atlas[i].allocated) gl->DeleteTextures(1, &gs->atlas[i].tex);
        }
        if (gl->DeleteBuffers) gl->DeleteBuffers(SCENE_VBO_RING, gs->vbos);
        if (gs->scene_fast_prog) gl->DeleteProgram(gs->scene_fast_prog);
        if (gs->scene_special_prog) gl->DeleteProgram(gs->scene_special_prog);
        if (gs->light_prog) gl->DeleteProgram(gs->light_prog);
        if (previous_ctx != gs->ctx) {
            SDL_GL_MakeCurrent(previous_ctx ? previous_window : gs->window, previous_ctx);
        }
    }
    free(gs->scratch);
    free(gs->frame_verts);
    free(gs->runs);
    free(gs);
}
