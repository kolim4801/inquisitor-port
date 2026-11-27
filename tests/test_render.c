/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "render/render.h"

#define CHECK(cond)                                             \
    do {                                                        \
        if (!(cond)) {                                          \
            fprintf(stderr, "%s:%d: check failed: %s\n",        \
                    __FILE__, __LINE__, #cond);                 \
            return 1;                                           \
        }                                                       \
    } while (0)

int main(void)
{
    CHECK(strcmp(inq_render_name(), "render") == 0);
    CHECK(inq_render_api_version() == 1u);

    /* Aspect-fit layout checks (including D-014 800x600 default) */
    struct inq_rect_i32 ar;
    CHECK(inq_render_calc_aspect_fit(800u, 600u, 1920u, 1080u, &ar));
    CHECK(ar.x == 240 && ar.y == 0 && ar.w == 1440u && ar.h == 1080u);
    CHECK(inq_render_calc_aspect_fit(800u, 600u, 1280u, 720u, &ar));
    CHECK(ar.x == 160 && ar.y == 0 && ar.w == 960u && ar.h == 720u);
    CHECK(inq_render_calc_aspect_fit(800u, 600u, 800u, 600u, &ar));
    CHECK(ar.x == 0 && ar.y == 0 && ar.w == 800u && ar.h == 600u);
    CHECK(inq_render_calc_aspect_fit(800u, 600u, 600u, 800u, &ar));
    CHECK(ar.x == 0 && ar.y == 175 && ar.w == 600u && ar.h == 450u);
    CHECK(!inq_render_calc_aspect_fit(0u, 600u, 800u, 600u, &ar));
    CHECK(!inq_render_calc_aspect_fit(800u, 600u, 0u, 600u, &ar));
    CHECK(!inq_render_calc_aspect_fit(800u, 600u, 70000u, 600u, &ar));
    CHECK(!inq_render_calc_aspect_fit(800u, 600u, 800u, 600u, NULL));

    /* Software framebuffer allocation bounds */
    struct inq_sw_fb fb;
    CHECK(!inq_sw_fb_create(&fb, 0u, 16u));
    CHECK(!inq_sw_fb_create(&fb, INQ_RENDER_MAX_DIM + 1u, 16u));
    CHECK(inq_sw_fb_create(&fb, 16u, 16u));

    /* Scene validation, sorting stability, and capacity overflow */
    struct inq_scene *s1 = calloc(1u, sizeof *s1);
    struct inq_scene *s2 = calloc(1u, sizeof *s2);
    CHECK(s1 != NULL && s2 != NULL);
    struct inq_rgba8 bg = { 10u, 20u, 30u, 255u };
    inq_scene_init(s1, bg);

    static const uint8_t sprite_px[16] = {
        200u, 40u, 20u, 255u,   40u, 200u, 20u, 255u,
        20u, 40u, 200u, 128u,    0u,   0u,  0u,   0u
    };
    struct inq_surface_view sp = { sprite_px, 2u, 2u, 8u };
    struct inq_surface_view bad_stride = { sprite_px, 2u, 2u, 4u };
    struct inq_rect_i32 full = { 0, 0, 0u, 0u };
    struct inq_rect_i32 bad_src = { -1, 0, 1u, 1u };
    struct inq_rect_i32 valid_dst = { 2, 2, 2u, 2u };
    struct inq_rgba8 white = { 255u, 255u, 255u, 255u };
    CHECK(!inq_scene_push_sprite(s1, 1u, 10, bad_stride, full, valid_dst, white, false));
    CHECK(!inq_scene_push_sprite(s1, 1u, 10, sp, bad_src, valid_dst, white, false));
    CHECK(!inq_scene_push_rect(s1, 0u, 0, (struct inq_rect_i32){ 0, 0, 0u, 4u }, bg));

    /* Push out-of-order layers/Y keys plus same-(layer, y) tie break */
    CHECK(inq_scene_push_rect(s1, 2u, 5, (struct inq_rect_i32){ 12, 12, 2u, 2u },
                              (struct inq_rgba8){ 255u, 0u, 0u, 255u }));
    CHECK(inq_scene_push_rect(s1, 1u, 30, (struct inq_rect_i32){ 2, 2, 4u, 4u },
                              (struct inq_rgba8){ 100u, 120u, 140u, 255u }));
    CHECK(inq_scene_push_sprite(s1, 1u, 30, sp, full, valid_dst, white, true));
    CHECK(inq_scene_push_rect(s1, 0u, -100, (struct inq_rect_i32){ -2, -2, 4u, 4u },
                              (struct inq_rgba8){ 0u, 255u, 0u, 255u }));

    *s2 = *s1;
    inq_scene_sort(s2);
    CHECK(s2->cmds[0].layer == 0u);
    CHECK(s2->cmds[1].layer == 1u && s2->cmds[1].submit_order == 1u);
    CHECK(s2->cmds[2].layer == 1u && s2->cmds[2].submit_order == 2u);
    CHECK(s2->cmds[3].layer == 2u);

    /* Unsorted vs sorted scene must produce bit-exact framebuffer digest */
    CHECK(inq_sw_fb_render_scene(&fb, s1));
    uint64_t d_unsorted = inq_sw_fb_digest(&fb);
    CHECK(d_unsorted != 0u);

    /* Check clipped rect at (0,0), flipped opaque sprite at (2,2)/(3,2), alpha blend at (3,3), transparent at (2,3) */
    const uint8_t *px00 = fb.rgba;
    CHECK(px00[0] == 0u && px00[1] == 255u && px00[2] == 0u && px00[3] == 255u);
    const uint8_t *px22 = fb.rgba + (2u * 16u + 2u) * 4u;
    CHECK(px22[0] == 40u && px22[1] == 200u && px22[2] == 20u && px22[3] == 255u);
    const uint8_t *px32 = fb.rgba + (2u * 16u + 3u) * 4u;
    CHECK(px32[0] == 200u && px32[1] == 40u && px32[2] == 20u && px32[3] == 255u);
    const uint8_t *px33 = fb.rgba + (3u * 16u + 3u) * 4u;
    CHECK(px33[0] == 60u && px33[3] == 255u);
    const uint8_t *px23 = fb.rgba + (3u * 16u + 2u) * 4u;
    CHECK(px23[0] == 100u && px23[1] == 120u && px23[2] == 140u && px23[3] == 255u);

    CHECK(inq_sw_fb_render_scene(&fb, s2));
    uint64_t d_sorted = inq_sw_fb_digest(&fb);
    CHECK(d_unsorted == d_sorted);
    inq_sw_fb_destroy(&fb);

    /* Capacity overflow count */
    inq_scene_clear(s2, bg);
    for (uint32_t i = 0u; i < INQ_SCENE_MAX_CMDS; ++i) {
        CHECK(inq_scene_push_rect(s2, 0u, (int32_t)i, (struct inq_rect_i32){ 0, 0, 1u, 1u }, bg));
    }
    CHECK(!inq_scene_push_rect(s2, 0u, 9999, (struct inq_rect_i32){ 0, 0, 1u, 1u }, bg));
    CHECK(s2->count == INQ_SCENE_MAX_CMDS && s2->overflow_count == 1u);

    /* Backend selection and D-014 800x600 fallback */
    CHECK(inq_renderer_create(NULL, INQ_RENDER_GLES2, 800u, 600u) == NULL);
    struct inq_renderer *ren = inq_renderer_create(NULL, INQ_RENDER_AUTO, 0u, 0u);
    CHECK(ren != NULL);
    CHECK(inq_renderer_active_backend(ren) == INQ_RENDER_SOFTWARE);
    CHECK(inq_renderer_present(ren, s1));
    uint64_t d_ren = inq_renderer_last_digest(ren);
    CHECK(d_ren != 0u);

    struct inq_sw_fb ref_800;
    CHECK(inq_sw_fb_create(&ref_800, 800u, 600u));
    CHECK(inq_sw_fb_render_scene(&ref_800, s1));
    CHECK(d_ren == inq_sw_fb_digest(&ref_800));

    inq_sw_fb_destroy(&ref_800);
    inq_renderer_destroy(ren);
    free(s1);
    free(s2);
    printf("RENDER_DIGEST=0x%016llx\n", (unsigned long long)d_ren);
    return 0;
}
