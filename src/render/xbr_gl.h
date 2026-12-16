/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef INQ_XBR_GL_H
#define INQ_XBR_GL_H

#include <stdbool.h>
#include <stdint.h>

struct inq_xbr_gl;

/* Set context attributes before creating the SDL OpenGL window. */
void inq_xbr_gl_set_attrs(bool want_xbr);

/* Creation, drawing and destruction require a current context. Drawing
 * samples the texture bound to unit 0 in the current viewport. */
struct inq_xbr_gl *inq_xbr_gl_create(void);
void inq_xbr_gl_draw(const struct inq_xbr_gl *gl, int32_t src_w, int32_t src_h,
                     const float *transform);
void inq_xbr_gl_destroy(struct inq_xbr_gl *gl);

#endif
