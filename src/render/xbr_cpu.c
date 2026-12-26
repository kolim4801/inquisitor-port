/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "render/xbr_cpu.h"
#include "render/band_pool.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

enum { DIAGONAL = 1, SHALLOW = 2, STEEP = 4 };

static size_t clamp_index(int64_t index, int32_t extent)
{
    return index < 0 ? 0 : (size_t)(index >= extent ? extent - 1 : index);
}

/* Offsets rotate the same corner rule through SE, NE, NW and SW. */
static unsigned edge_rules(const float *p, ptrdiff_t r, ptrdiff_t s)
{
    const float e = p[0], f = p[r], h = p[s];
    if (e == f || e == h)
        return 0;

    const float b = p[-s], c = p[r - s], d = p[-r], g = p[s - r], i = p[r + s];
    const float across = fabsf(e - c) + fabsf(e - g) + fabsf(i - p[2 * s]) +
                         fabsf(i - p[2 * r]) + 4 * fabsf(h - f);
    const float along = fabsf(h - d) + fabsf(h - p[r + 2 * s]) +
                        fabsf(f - p[2 * r + s]) + fabsf(f - b) + 4 * fabsf(e - i);
    if (across + 0.1f > along)
        return 0;

    const float fg = fabsf(f - g), hc = fabsf(h - c);
    unsigned rules = DIAGONAL;
    if (2 * fg <= hc && e != g && d != g)
        rules |= SHALLOW;
    if (2 * hc <= fg && e != c && b != c)
        rules |= STEEP;
    return rules;
}

static void subpixel_masks(unsigned masks[9][4], int32_t factor)
{
    const float diagonal[] = {1.5f, 0.5f, -0.5f, 0.5f};
    const float shallow_slope[] = {0.5f, 2, -0.5f, -2};
    const float steep_slope[] = {2, 0.5f, -2, -0.5f};
    const float shallow_cut[] = {1, 1, -0.5f, 0}, steep_cut[] = {2, 0, -1, 0.5f};

    for (int n = 0; n < factor * factor; ++n) {
        const float x = (n % factor + 0.5f) / factor;
        const float y = (n / factor + 0.5f) / factor;
        for (int corner = 0; corner < 4; ++corner) {
            const float v = corner == 0 || corner == 3 ? y : -y;
            unsigned mask = 0;
            if (v + (corner < 2 ? x : -x) >= diagonal[corner])
                mask |= DIAGONAL;
            if (v + shallow_slope[corner] * x > shallow_cut[corner])
                mask |= SHALLOW;
            if (v + steep_slope[corner] * x > steep_cut[corner])
                mask |= STEEP;
            masks[n][corner] = mask;
        }
    }
}

struct xbr_job {
    const uint8_t *src;
    uint8_t *dst;
    float *luma;
    int32_t w, h, factor;
    size_t width, pitch, scale;
    unsigned masks[9][4];
};

static void xbr_luma_band(int32_t by0, int32_t by1, void *opaque)
{
    struct xbr_job *job = opaque;
    const uint8_t *src = job->src;
    float *luma = job->luma;
    int32_t w = job->w, h = job->h;
    size_t width = job->width, pitch = job->pitch;
    for (size_t y = (size_t)by0; y < (size_t)by1; ++y) {
        const uint8_t *row = src + 4 * width * clamp_index((int64_t)y - 2, h);
        float *out = luma + y * pitch;
        for (int32_t x = 0; x < w; ++x) {
            const uint8_t *rgba = row + 4u * (size_t)x;
            out[(size_t)x + 2u] = (0.2126f * rgba[0] + 0.7152f * rgba[1] +
                                   0.0722f * rgba[2]) / 255;
        }
        for (size_t x = 0u; x < 2u; ++x) {
            out[x] = out[2u];
            out[(size_t)w + 2u + x] = out[(size_t)w + 1u];
        }
    }
}

static void xbr_scale_band(int32_t by0, int32_t by1, void *opaque)
{
    const struct xbr_job *job = opaque;
    const uint8_t *src = job->src;
    uint8_t *dst = job->dst;
    const float *luma = job->luma;
    int32_t factor = job->factor;
    size_t width = job->width, pitch = job->pitch, scale = job->scale;
    const unsigned (*masks)[4] = job->masks;
    const ptrdiff_t offsets[] = {1, -(ptrdiff_t)pitch, -1, (ptrdiff_t)pitch};
    const ptrdiff_t pixels[] = {1, -(ptrdiff_t)width, -1, (ptrdiff_t)width};
    const size_t stride = width * scale * 4;
    for (size_t y = (size_t)by0; y < (size_t)by1; ++y) {
        for (size_t x = 0; x < width; ++x) {
            const float *p = luma + (y + 2) * pitch + x + 2;
            const uint8_t *center = src + 4 * (y * width + x);
            uint8_t *out = dst + y * scale * stride + x * scale * 4;
            if (factor == 2) {
                uint32_t pixel;
                memcpy(&pixel, center, sizeof pixel);
                memcpy(out, &pixel, 4u);
                memcpy(out + 4u, &pixel, 4u);
                memcpy(out + stride, &pixel, 4u);
                memcpy(out + stride + 4u, &pixel, 4u);
                /* Edge pixels can still be replaced below by the xBR rules. */
            }
            const float e = p[0], r = p[1], l = p[-1];
            const float u = p[-(ptrdiff_t)pitch], d = p[pitch];
            if ((e == r || e == d) && (e == u || e == r) &&
                (e == l || e == u) && (e == d || e == l)) {
                if (factor == 2) continue;
                for (int row = 0; row < factor; ++row)
                    for (int col = 0; col < factor; ++col)
                        memcpy(out + (size_t)row * stride + 4 * col, center, 4);
                continue;
            }
            const uint8_t *colors[4];
            unsigned rules[4];
            float distances[4];
            for (int corner = 0; corner < 4; ++corner) {
                const int next = (corner + 3) % 4;
                const ptrdiff_t r = offsets[corner], s = offsets[next];
                rules[corner] = edge_rules(p, r, s);
                if (!rules[corner])
                    continue;
                const int pick = fabsf(*p - p[r]) <= fabsf(*p - p[s]) ? corner : next;
                distances[corner] = fabsf(*p - p[offsets[pick]]);
                /* An outward neighbor has the center luma and fails the edge rule. */
                colors[corner] = center + 4 * pixels[pick];
            }

            for (int n = 0; n < factor * factor; ++n) {
                int first = -1, last = -1;
                for (int corner = 0; corner < 4; ++corner) {
                    if (rules[corner] & masks[n][corner]) {
                        if (first < 0)
                            first = corner;
                        last = corner;
                    }
                }
                const uint8_t *color = center;
                if (first >= 0)
                    color = colors[distances[first] <= distances[last] ? last : first];
                if (factor == 2) {
                    uint32_t pixel;
                    memcpy(&pixel, color, sizeof pixel);
                    memcpy(out + (size_t)(n / 2) * stride + 4u * (size_t)(n % 2), &pixel, 4u);
                } else {
                    memcpy(out + (size_t)(n / factor) * stride + 4 * (n % factor), color, 4);
                }
            }
        }
    }
}

bool inq_xbr_scale_rgba(const uint8_t *src, int32_t w, int32_t h,
                        uint8_t *dst, int32_t factor)
{
    if (!src || !dst || src == dst || w <= 0 || h <= 0 ||
        (factor != 2 && factor != 3))
        return false;

    const size_t width = (size_t)w, height = (size_t)h, scale = (size_t)factor;
    if (width > SIZE_MAX / 4 / scale / scale / height ||
        width > SIZE_MAX - 4 || height > SIZE_MAX - 4 || height > (size_t)INT32_MAX - 4)
        return false;
    const size_t pitch = width + 4, rows = height + 4;
    if (pitch > SIZE_MAX / rows || pitch * rows > SIZE_MAX / sizeof(float) ||
        pitch > (size_t)PTRDIFF_MAX / sizeof(float) / rows)
        return false;
    float *luma = (float *)inq_band_pool_scratch(pitch * rows * sizeof *luma);
    if (!luma)
        return false;

    struct xbr_job job = {src, dst, luma, w, h, factor, width, pitch, scale, {{0}}};
    inq_band_pool_run((int32_t)rows, 48, xbr_luma_band, &job);
    subpixel_masks(job.masks, factor);
    inq_band_pool_run(h, 48, xbr_scale_band, &job);
    return true;
}
