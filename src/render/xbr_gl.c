/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "render/xbr_gl.h"
#include "render/xbr_shader_src.h"

#include <SDL.h>
#if defined(__APPLE__) || defined(_WIN32)
#include <SDL_opengl.h>
#else
#ifndef SDL_USE_BUILTIN_OPENGL_DEFINITIONS
#define SDL_USE_BUILTIN_OPENGL_DEFINITIONS 1
#endif
#include <SDL_opengles2.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define XBR_PROCS(X) \
    X(void, glAttachShader, (GLuint, GLuint)) \
    X(void, glBindAttribLocation, (GLuint, GLuint, const GLchar *)) \
    X(void, glBindBuffer, (GLenum, GLuint)) \
    X(void, glBufferData, (GLenum, GLsizeiptr, const void *, GLenum)) \
    X(void, glCompileShader, (GLuint)) \
    X(GLuint, glCreateProgram, (void)) \
    X(GLuint, glCreateShader, (GLenum)) \
    X(void, glDeleteBuffers, (GLsizei, const GLuint *)) \
    X(void, glDeleteProgram, (GLuint)) \
    X(void, glDeleteShader, (GLuint)) \
    X(void, glDisableVertexAttribArray, (GLuint)) \
    X(void, glDrawArrays, (GLenum, GLint, GLsizei)) \
    X(void, glEnableVertexAttribArray, (GLuint)) \
    X(void, glGenBuffers, (GLsizei, GLuint *)) \
    X(GLenum, glGetError, (void)) \
    X(void, glGetProgramInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) \
    X(void, glGetProgramiv, (GLuint, GLenum, GLint *)) \
    X(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) \
    X(void, glGetShaderiv, (GLuint, GLenum, GLint *)) \
    X(const GLubyte *, glGetString, (GLenum)) \
    X(GLint, glGetUniformLocation, (GLuint, const GLchar *)) \
    X(void, glLinkProgram, (GLuint)) \
    X(void, glShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *)) \
    X(void, glUniform1i, (GLint, GLint)) \
    X(void, glUniform2f, (GLint, GLfloat, GLfloat)) \
    X(void, glUniformMatrix4fv, (GLint, GLsizei, GLboolean, const GLfloat *)) \
    X(void, glUseProgram, (GLuint)) \
    X(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *))

struct inq_xbr_gl {
#define DECLARE(result, name, args) result (APIENTRY *name) args;
    XBR_PROCS(DECLARE)
#undef DECLARE
    GLuint program, vbo;
    GLint sampler, size, mvp;
    int32_t last_w, last_h;
    bool last_mvp_identity, has_uniform_cache;
};

static bool load_proc(void *dest, size_t dest_size, const char *name)
{
    void *p = SDL_GL_GetProcAddress(name);
    if (!p || sizeof p != dest_size)
        return false;
    memcpy(dest, &p, sizeof p);
    return true;
}

void inq_xbr_gl_set_attrs(bool want_xbr)
{
#if defined(__APPLE__) || defined(_WIN32)
    (void)want_xbr;
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, 0);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
#else
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, want_xbr ? 3 : 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
#endif
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
}

static GLuint compile_shader(const struct inq_xbr_gl *gl, GLenum type,
                             const char *version)
{
    const bool vertex = type == GL_VERTEX_SHADER;
    const GLchar *sources[INQ_XBR_SHADER_CHUNK_COUNT + 4];
    sources[0] = version;
    sources[1] = strcmp(version, "#version 300 es\n") == 0 ?
        (vertex ? "precision highp float;\n" : "precision mediump float;\n") : "";
    sources[2] = vertex ? "#define VERTEX\n" : "#define FRAGMENT\n#define main xbr_main\n";
    for (size_t i = 0; i < INQ_XBR_SHADER_CHUNK_COUNT; ++i)
        sources[i + 3] = inq_xbr_shader_chunks[i];
    /* The upstream fragment shader writes RGB only. */
    sources[INQ_XBR_SHADER_CHUNK_COUNT + 3] = vertex ? "" :
        "\n#undef main\nvoid main(void) { xbr_main(); FragColor.a = 1.0; }\n";

    GLuint shader = gl->glCreateShader(type);
    if (!shader)
        return 0;
    gl->glShaderSource(shader, (GLsizei)(sizeof sources / sizeof sources[0]),
                       sources, NULL);
    gl->glCompileShader(shader);

    GLint ok = 0;
    gl->glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok)
        return shader;
    GLchar log[1024] = {0};
    gl->glGetShaderInfoLog(shader, sizeof log - 1, NULL, log);
    SDL_Log("xBR %s shader: %s", vertex ? "vertex" : "fragment", log);
    gl->glDeleteShader(shader);
    return 0;
}

static GLuint create_program(const struct inq_xbr_gl *gl, const char *version)
{
    GLuint vertex = compile_shader(gl, GL_VERTEX_SHADER, version);
    if (!vertex)
        return 0;

    GLuint fragment = compile_shader(gl, GL_FRAGMENT_SHADER, version);
    GLuint program = fragment ? gl->glCreateProgram() : 0;
    if (program) {
        gl->glAttachShader(program, vertex);
        gl->glAttachShader(program, fragment);
        gl->glBindAttribLocation(program, 0, "VertexCoord");
        gl->glBindAttribLocation(program, 1, "TexCoord");
        gl->glLinkProgram(program);
    }
    if (fragment)
        gl->glDeleteShader(fragment);
    gl->glDeleteShader(vertex);
    if (!program)
        return 0;

    GLint linked = 0;
    gl->glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (linked) {
        gl->glUseProgram(program);
        GLint sampler = gl->glGetUniformLocation(program, "decal");
        gl->glUniform1i(sampler, 0);
        return program;
    }
    GLchar log[1024] = {0};
    gl->glGetProgramInfoLog(program, sizeof log - 1, NULL, log);
    SDL_Log("xBR program link: %s", log);
    gl->glDeleteProgram(program);
    return 0;
}

struct inq_xbr_gl *inq_xbr_gl_create(void)
{
    if (!SDL_GL_GetCurrentContext() || SDL_getenv("INQ_TEST_XBR_FAIL"))
        return NULL;
    struct inq_xbr_gl *gl = calloc(1, sizeof *gl);
    if (!gl)
        return NULL;

#define LOAD(result, name, args) \
    if (!load_proc(&gl->name, sizeof gl->name, #name)) goto fail;
    XBR_PROCS(LOAD)
#undef LOAD

    const char *version = (const char *)gl->glGetString(GL_VERSION);
    if (!version)
        goto fail;
    const bool es = strncmp(version, "OpenGL ES ", 10) == 0;
    int major = 0, minor = 0;
    if (sscanf(version + (es ? 10 : 0), "%d.%d", &major, &minor) != 2 ||
        (es ? major < 2 : major < 2 || (major == 2 && minor < 1)))
        goto fail;

    gl->program = create_program(gl, es ? (major >= 3 ? "#version 300 es\n"
                                                     : "#version 100\n")
                                        : "#version 120\n");
    if (!gl->program)
        goto fail;
    gl->sampler = gl->glGetUniformLocation(gl->program, "decal");
    gl->size = gl->glGetUniformLocation(gl->program, "TextureSize");
    gl->mvp = gl->glGetUniformLocation(gl->program, "MVPMatrix");

    /* Clip-space positions and UVs for a top-down upload. */
    static const GLfloat corners[] = {
        -1, -1, 0, 1,   1, -1, 1, 1,
        -1,  1, 0, 0,   1,  1, 1, 0,
    };
    gl->glGenBuffers(1, &gl->vbo);
    if (!gl->vbo)
        goto fail;
    gl->glBindBuffer(GL_ARRAY_BUFFER, gl->vbo);
    gl->glBufferData(GL_ARRAY_BUFFER, sizeof corners, corners, GL_STATIC_DRAW);
    if (gl->glGetError() != GL_NO_ERROR)
        goto fail;
    return gl;

fail:
    inq_xbr_gl_destroy(gl);
    return NULL;
}

void inq_xbr_gl_draw(const struct inq_xbr_gl *gl, int32_t src_w, int32_t src_h,
                     const float *transform)
{
    static const GLfloat identity[] = {
        1, 0, 0, 0,   0, 1, 0, 0,   0, 0, 1, 0,   0, 0, 0, 1,
    };
    if (!gl || src_w <= 0 || src_h <= 0)
        return;
    gl->glUseProgram(gl->program);
    struct inq_xbr_gl *mutable_gl = (struct inq_xbr_gl *)gl;
    bool is_identity = transform == NULL;
    if (!gl->has_uniform_cache || gl->last_w != src_w || gl->last_h != src_h) {
        gl->glUniform2f(gl->size, (float)src_w, (float)src_h);
        mutable_gl->last_w = src_w;
        mutable_gl->last_h = src_h;
    }
    if (!gl->has_uniform_cache || gl->last_mvp_identity != is_identity || !is_identity) {
        gl->glUniformMatrix4fv(gl->mvp, 1, GL_FALSE, transform ? transform : identity);
        mutable_gl->last_mvp_identity = is_identity;
    }
    mutable_gl->has_uniform_cache = true;
    gl->glBindBuffer(GL_ARRAY_BUFFER, gl->vbo);
    gl->glEnableVertexAttribArray(0);
    gl->glEnableVertexAttribArray(1);
    gl->glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), NULL);
    gl->glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat),
                              (const void *)(uintptr_t)(2 * sizeof(GLfloat)));
    gl->glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    gl->glDisableVertexAttribArray(1);
}

void inq_xbr_gl_destroy(struct inq_xbr_gl *gl)
{
    if (!gl)
        return;
    if (gl->vbo)
        gl->glDeleteBuffers(1, &gl->vbo);
    if (gl->program)
        gl->glDeleteProgram(gl->program);
    free(gl);
}
