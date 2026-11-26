#define ZANPS_CORE_BUILD_DLL
#include "zanps_core.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static inline uint32_t u32_clamp(int32_t v) {
    if (v < 0) return 0u;
    if (v > 255) return 255u;
    return (uint32_t)v;
}

static inline int32_t i32_clamp(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* Exact division by 255 for x in [0, 65025] */
static inline uint32_t div255(uint32_t x) {
    return (x + 1u + (x >> 8)) >> 8;
}

static inline uint32_t blend_channel(uint32_t dc, uint32_t sc, int32_t mode) {
    switch (mode) {
    case ZANPS_BLEND_MULTIPLY:
        return div255(dc * sc);
    case ZANPS_BLEND_SCREEN:
        return 255u - div255((255u - dc) * (255u - sc));
    case ZANPS_BLEND_OVERLAY:
        if (dc < 128u) {
            return div255(2u * dc * sc);
        } else {
            return 255u - div255(2u * (255u - dc) * (255u - sc));
        }
    case ZANPS_BLEND_SOFT_LIGHT: {
        /* Pegtop soft-light approximation: (1 - 2s)*d^2 + 2*s*d */
        uint32_t d2 = div255(dc * dc);
        int32_t term1 = (int32_t)(255u - 2u * sc) * (int32_t)d2;
        int32_t term2 = (int32_t)(2u * sc * dc);
        int32_t res = (term1 + term2 + 127) / 255;
        return u32_clamp(res);
    }
    case ZANPS_BLEND_DARKEN:
        return dc < sc ? dc : sc;
    case ZANPS_BLEND_LIGHTEN:
        return dc > sc ? dc : sc;
    case ZANPS_BLEND_NORMAL:
    default:
        return sc;
    }
}

static inline uint32_t composite_pixel_straight(uint32_t d, uint32_t s, int32_t mode, uint32_t eff_sa) {
    if (eff_sa == 0u) return d;

    uint32_t sr = (s >> 16) & 0xFFu;
    uint32_t sg = (s >> 8) & 0xFFu;
    uint32_t sb = s & 0xFFu;

    uint32_t da = (d >> 24) & 0xFFu;
    if (da == 0u) {
        return (eff_sa << 24) | (sr << 16) | (sg << 8) | sb;
    }

    uint32_t dr = (d >> 16) & 0xFFu;
    uint32_t dg = (d >> 8) & 0xFFu;
    uint32_t db = d & 0xFFu;

    uint32_t br = blend_channel(dr, sr, mode);
    uint32_t bg = blend_channel(dg, sg, mode);
    uint32_t bb = blend_channel(db, sb, mode);

    if (eff_sa == 255u && da == 255u) {
        return 0xFF000000u | (br << 16) | (bg << 8) | bb;
    }

    uint32_t inv_sa = 255u - eff_sa;
    uint32_t out_a = eff_sa + da - div255(eff_sa * da);
    if (out_a == 0u) return 0u;

    if (da == 255u) {
        uint32_t or_c = (eff_sa * br + inv_sa * dr + 127u) / 255u;
        uint32_t og_c = (eff_sa * bg + inv_sa * dg + 127u) / 255u;
        uint32_t ob_c = (eff_sa * bb + inv_sa * db + 127u) / 255u;
        return 0xFF000000u | (or_c << 16) | (og_c << 8) | ob_c;
    }

    uint32_t inv_da = 255u - da;
    uint32_t src_w_r = div255(da * br + inv_da * sr);
    uint32_t src_w_g = div255(da * bg + inv_da * sg);
    uint32_t src_w_b = div255(da * bb + inv_da * sb);

    uint32_t p_r = eff_sa * src_w_r + div255(inv_sa * da) * dr;
    uint32_t p_g = eff_sa * src_w_g + div255(inv_sa * da) * dg;
    uint32_t p_b = eff_sa * src_w_b + div255(inv_sa * da) * db;

    uint32_t half_a = out_a >> 1;
    uint32_t or_c = u32_clamp((int32_t)((p_r + half_a) / out_a));
    uint32_t og_c = u32_clamp((int32_t)((p_g + half_a) / out_a));
    uint32_t ob_c = u32_clamp((int32_t)((p_b + half_a) / out_a));
    return (out_a << 24) | (or_c << 16) | (og_c << 8) | ob_c;
}

ZANPS_API void zanps_tile_blend(
    uint32_t* dst,
    const uint32_t* src,
    int32_t w,
    int32_t h,
    int32_t mode,
    int32_t opacity,
    const uint8_t* mask)
{
    if (!dst || !src || w <= 0 || h <= 0) return;
    uint32_t op = (uint32_t)i32_clamp(opacity, 0, 255);
    if (op == 0u) return;

    size_t count = (size_t)w * (size_t)h;
    for (size_t i = 0; i < count; ++i) {
        uint32_t s = src[i];
        uint32_t sa = (s >> 24) & 0xFFu;
        if (sa == 0u) continue;
        uint32_t eff_sa = (op == 255u) ? sa : div255(sa * op);
        if (mask) {
            uint32_t m = mask[i];
            if (m == 0u) continue;
            if (m < 255u) eff_sa = div255(eff_sa * m);
        }
        if (eff_sa == 0u) continue;
        dst[i] = composite_pixel_straight(dst[i], s, mode, eff_sa);
    }
}

ZANPS_API void zanps_stamp_brush(
    uint32_t* dst,
    int32_t buf_w,
    int32_t buf_h,
    int32_t cx_q8,
    int32_t cy_q8,
    int32_t radius_q8,
    int32_t hardness,
    uint32_t argb,
    int32_t flow,
    int32_t is_eraser,
    const uint8_t* mask)
{
    if (!dst || buf_w <= 0 || buf_h <= 0 || radius_q8 <= 0) return;
    int32_t flow_c = i32_clamp(flow, 0, 255);
    if (flow_c == 0) return;

    float cx = (float)cx_q8 / 256.0f;
    float cy = (float)cy_q8 / 256.0f;
    float r = (float)radius_q8 / 256.0f;
    if (r < 0.5f) r = 0.5f;

    float hard = (float)i32_clamp(hardness, 0, 1000) / 1000.0f;
    float inner_r = r * hard;
    float feather = r - inner_r;

    int32_t x0 = i32_clamp((int32_t)floorf(cx - r - 1.0f), 0, buf_w - 1);
    int32_t y0 = i32_clamp((int32_t)floorf(cy - r - 1.0f), 0, buf_h - 1);
    int32_t x1 = i32_clamp((int32_t)ceilf(cx + r + 1.0f), 0, buf_w - 1);
    int32_t y1 = i32_clamp((int32_t)ceilf(cy + r + 1.0f), 0, buf_h - 1);

    uint32_t base_a = is_eraser ? 255u : ((argb >> 24) & 0xFFu);
    uint32_t mod_a = div255(base_a * (uint32_t)flow_c);
    if (mod_a == 0u) return;

    float r2 = r * r;
    for (int32_t py = y0; py <= y1; ++py) {
        float dy = (float)py - cy;
        float dy2 = dy * dy;
        int32_t row_off = py * buf_w;
        for (int32_t px = x0; px <= x1; ++px) {
            float dx = (float)px - cx;
            float d2 = dx * dx + dy2;
            if (d2 >= r2) continue;

            float cov = 1.0f;
            if (feather > 0.001f) {
                float dist = sqrtf(d2);
                if (dist > inner_r) {
                    float t = (dist - inner_r) / feather;
                    if (t >= 1.0f) continue;
                    /* Smoothstep Hermite falloff */
                    cov = 1.0f - (t * t * (3.0f - 2.0f * t));
                }
            } else if (r - sqrtf(d2) < 1.0f) {
                /* 1px anti-aliasing for hard brush edge */
                cov = r - sqrtf(d2);
                if (cov < 0.0f) cov = 0.0f;
                if (cov > 1.0f) cov = 1.0f;
            }

            uint32_t eff = (uint32_t)(cov * (float)mod_a + 0.5f);
            if (mask) {
                uint32_t m = mask[row_off + px];
                if (m == 0u) continue;
                if (m < 255u) eff = div255(eff * m);
            }
            if (eff == 0u) continue;

            int32_t idx = row_off + px;
            if (is_eraser) {
                uint32_t d = dst[idx];
                uint32_t da = (d >> 24) & 0xFFu;
                if (da == 0u) continue;
                uint32_t na = div255(da * (255u - eff));
                dst[idx] = (na << 24) | (d & 0x00FFFFFFu);
            } else {
                dst[idx] = composite_pixel_straight(dst[idx], argb, ZANPS_BLEND_NORMAL, eff);
            }
        }
    }
}

ZANPS_API int32_t zanps_gaussian_blur(
    uint32_t* dst,
    const uint32_t* src,
    int32_t w,
    int32_t h,
    int32_t radius)
{
    if (!dst || !src || w <= 0 || h <= 0) return -1;
    int32_t r = i32_clamp(radius, 0, 64);
    size_t count = (size_t)w * (size_t)h;
    if (r == 0) {
        if (dst != src) memcpy(dst, src, count * sizeof(uint32_t));
        return 0;
    }

    int32_t ksize = r * 2 + 1;
    float sigma = (float)r * 0.45f;
    if (sigma < 0.5f) sigma = 0.5f;

    float* kernel = (float*)malloc((size_t)ksize * sizeof(float));
    uint32_t* tmp = (uint32_t*)malloc(count * 4u * sizeof(uint32_t));
    uint32_t* premul = (uint32_t*)malloc(count * 4u * sizeof(uint32_t));
    if (!kernel || !tmp || !premul) {
        free(kernel);
        free(tmp);
        free(premul);
        return -1;
    }

    float sum = 0.0f;
    for (int32_t i = -r; i <= r; ++i) {
        float v = expf(-((float)(i * i)) / (2.0f * sigma * sigma));
        kernel[i + r] = v;
        sum += v;
    }
    int32_t* ikern = (int32_t*)malloc((size_t)ksize * sizeof(int32_t));
    if (!ikern) {
        free(kernel);
        free(tmp);
        free(premul);
        return -1;
    }
    int32_t isum = 0;
    for (int32_t i = 0; i < ksize; ++i) {
        ikern[i] = (int32_t)(kernel[i] / sum * 65536.0f + 0.5f);
        isum += ikern[i];
    }
    ikern[r] += (65536 - isum);
    free(kernel);

    /* Premultiply source into [A, R*A/255, G*A/255, B*A/255] */
    for (size_t i = 0; i < count; ++i) {
        uint32_t p = src[i];
        uint32_t a = (p >> 24) & 0xFFu;
        uint32_t rr = div255(((p >> 16) & 0xFFu) * a);
        uint32_t gg = div255(((p >> 8) & 0xFFu) * a);
        uint32_t bb = div255((p & 0xFFu) * a);
        premul[i * 4u + 0u] = a;
        premul[i * 4u + 1u] = rr;
        premul[i * 4u + 2u] = gg;
        premul[i * 4u + 3u] = bb;
    }

    /* Horizontal pass: premul -> tmp */
    for (int32_t y = 0; y < h; ++y) {
        size_t row = (size_t)y * (size_t)w;
        for (int32_t x = 0; x < w; ++x) {
            uint64_t acc_a = 0, acc_r = 0, acc_g = 0, acc_b = 0;
            for (int32_t k = -r; k <= r; ++k) {
                int32_t sx = i32_clamp(x + k, 0, w - 1);
                uint32_t wgt = (uint32_t)ikern[k + r];
                size_t si = (row + (size_t)sx) * 4u;
                acc_a += (uint64_t)premul[si + 0u] * wgt;
                acc_r += (uint64_t)premul[si + 1u] * wgt;
                acc_g += (uint64_t)premul[si + 2u] * wgt;
                acc_b += (uint64_t)premul[si + 3u] * wgt;
            }
            size_t di = (row + (size_t)x) * 4u;
            tmp[di + 0u] = (uint32_t)((acc_a + 32768u) >> 16);
            tmp[di + 1u] = (uint32_t)((acc_r + 32768u) >> 16);
            tmp[di + 2u] = (uint32_t)((acc_g + 32768u) >> 16);
            tmp[di + 3u] = (uint32_t)((acc_b + 32768u) >> 16);
        }
    }

    /* Vertical pass: tmp -> dst (un-premultiply back to straight ARGB) */
    for (int32_t y = 0; y < h; ++y) {
        size_t row = (size_t)y * (size_t)w;
        for (int32_t x = 0; x < w; ++x) {
            uint64_t acc_a = 0, acc_r = 0, acc_g = 0, acc_b = 0;
            for (int32_t k = -r; k <= r; ++k) {
                int32_t sy = i32_clamp(y + k, 0, h - 1);
                uint32_t wgt = (uint32_t)ikern[k + r];
                size_t si = ((size_t)sy * (size_t)w + (size_t)x) * 4u;
                acc_a += (uint64_t)tmp[si + 0u] * wgt;
                acc_r += (uint64_t)tmp[si + 1u] * wgt;
                acc_g += (uint64_t)tmp[si + 2u] * wgt;
                acc_b += (uint64_t)tmp[si + 3u] * wgt;
            }
            uint32_t oa = u32_clamp((int32_t)((acc_a + 32768u) >> 16));
            if (oa == 0u) {
                dst[row + (size_t)x] = 0u;
                continue;
            }
            uint32_t pr = (uint32_t)((acc_r + 32768u) >> 16);
            uint32_t pg = (uint32_t)((acc_g + 32768u) >> 16);
            uint32_t pb = (uint32_t)((acc_b + 32768u) >> 16);
            uint32_t sr = u32_clamp((int32_t)((pr * 255u + (oa >> 1)) / oa));
            uint32_t sg = u32_clamp((int32_t)((pg * 255u + (oa >> 1)) / oa));
            uint32_t sb = u32_clamp((int32_t)((pb * 255u + (oa >> 1)) / oa));
            dst[row + (size_t)x] = (oa << 24) | (sr << 16) | (sg << 8) | sb;
        }
    }

    free(ikern);
    free(tmp);
    free(premul);
    return 0;
}

ZANPS_API void zanps_adjust_color(
    uint32_t* pixels,
    int32_t count,
    int32_t brightness,
    int32_t contrast,
    int32_t saturation,
    int32_t warmth,
    const uint8_t* mask)
{
    if (!pixels || count <= 0) return;

    int32_t bri = i32_clamp(brightness, -100, 100);
    int32_t con = i32_clamp(contrast, -100, 100);
    int32_t sat = i32_clamp(saturation, -100, 100);
    int32_t wrm = i32_clamp(warmth, -100, 100);

    float bri_off = (float)bri * 2.55f;
    float con_f = (259.0f * ((float)con + 255.0f)) / (255.0f * (259.0f - (float)con));
    float sat_f = 1.0f + (float)sat / 100.0f;
    float wrm_r = (float)wrm * 0.45f;
    float wrm_g = (float)wrm * 0.10f;
    float wrm_b = -(float)wrm * 0.45f;

    for (int32_t i = 0; i < count; ++i) {
        uint32_t m = mask ? (uint32_t)mask[i] : 255u;
        if (m == 0u) continue;

        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) continue;

        float r = (float)((p >> 16) & 0xFFu);
        float g = (float)((p >> 8) & 0xFFu);
        float b = (float)(p & 0xFFu);

        /* Brightness & contrast */
        r = con_f * (r + bri_off - 128.0f) + 128.0f;
        g = con_f * (g + bri_off - 128.0f) + 128.0f;
        b = con_f * (b + bri_off - 128.0f) + 128.0f;

        /* Warmth / color temperature */
        r += wrm_r;
        g += wrm_g;
        b += wrm_b;

        /* Saturation around Rec.709 luminance */
        if (sat != 0) {
            float luma = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            r = luma + (r - luma) * sat_f;
            g = luma + (g - luma) * sat_f;
            b = luma + (b - luma) * sat_f;
        }

        uint32_t nr = u32_clamp((int32_t)(r + 0.5f));
        uint32_t ng = u32_clamp((int32_t)(g + 0.5f));
        uint32_t nb = u32_clamp((int32_t)(b + 0.5f));

        if (m < 255u) {
            uint32_t dr = (p >> 16) & 0xFFu;
            uint32_t dg = (p >> 8) & 0xFFu;
            uint32_t db = p & 0xFFu;
            nr = div255(nr * m + dr * (255u - m));
            ng = div255(ng * m + dg * (255u - m));
            nb = div255(nb * m + db * (255u - m));
        }

        pixels[i] = (a << 24) | (nr << 16) | (ng << 8) | nb;
    }
}

static inline int color_within_tol(uint32_t p, uint32_t seed, int32_t tol) {
    int32_t da = (int32_t)((p >> 24) & 0xFFu) - (int32_t)((seed >> 24) & 0xFFu);
    int32_t dr = (int32_t)((p >> 16) & 0xFFu) - (int32_t)((seed >> 16) & 0xFFu);
    int32_t dg = (int32_t)((p >> 8) & 0xFFu) - (int32_t)((seed >> 8) & 0xFFu);
    int32_t db = (int32_t)(p & 0xFFu) - (int32_t)(seed & 0xFFu);
    if (da < 0) da = -da;
    if (dr < 0) dr = -dr;
    if (dg < 0) dg = -dg;
    if (db < 0) db = -db;
    int32_t maxd = da;
    if (dr > maxd) maxd = dr;
    if (dg > maxd) maxd = dg;
    if (db > maxd) maxd = db;
    return maxd <= tol;
}

typedef struct SpanNode {
    int32_t x0;
    int32_t x1;
    int32_t y;
    int32_t dy;
} SpanNode;

static int32_t flood_scanline_core(
    const uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t seed_x,
    int32_t seed_y,
    int32_t tol,
    const uint8_t* clip_mask,
    uint8_t* visited_mask)
{
    uint32_t seed = pixels[(size_t)seed_y * (size_t)w + (size_t)seed_x];
    if (clip_mask && clip_mask[(size_t)seed_y * (size_t)w + (size_t)seed_x] == 0u) {
        return 0;
    }

    size_t cap = 4096u;
    size_t sp = 0u;
    SpanNode* stack = (SpanNode*)malloc(cap * sizeof(SpanNode));
    if (!stack) return -1;

    int32_t count = 0;

    #define PUSH_SPAN(lx0, lx1, ly, ldy) do { \
        if ((ly) >= 0 && (ly) < h) { \
            if (sp == cap) { \
                size_t ncap = cap * 2u; \
                SpanNode* tmp_s = (SpanNode*)realloc(stack, ncap * sizeof(SpanNode)); \
                if (!tmp_s) { free(stack); return -1; } \
                stack = tmp_s; \
                cap = ncap; \
            } \
            stack[sp].x0 = (lx0); \
            stack[sp].x1 = (lx1); \
            stack[sp].y = (ly); \
            stack[sp].dy = (ldy); \
            sp++; \
        } \
    } while (0)

    #define CAN_FILL(px, py) ( \
        !visited_mask[(size_t)(py) * (size_t)w + (size_t)(px)] && \
        (!clip_mask || clip_mask[(size_t)(py) * (size_t)w + (size_t)(px)] > 0u) && \
        color_within_tol(pixels[(size_t)(py) * (size_t)w + (size_t)(px)], seed, tol) \
    )

    PUSH_SPAN(seed_x, seed_x, seed_y, 1);
    PUSH_SPAN(seed_x, seed_x, seed_y - 1, -1);

    while (sp > 0u) {
        SpanNode cur = stack[--sp];
        int32_t x = cur.x0;
        if (CAN_FILL(x, cur.y)) {
            while (x > 0 && CAN_FILL(x - 1, cur.y)) {
                x--;
                visited_mask[(size_t)cur.y * (size_t)w + (size_t)x] = 255u;
                count++;
            }
            if (x < cur.x0) {
                PUSH_SPAN(x, cur.x0 - 1, cur.y - cur.dy, -cur.dy);
            }
        }

        int32_t x0 = cur.x0;
        while (x0 <= cur.x1) {
            while (x0 <= cur.x1 && !CAN_FILL(x0, cur.y)) {
                x0++;
            }
            if (x0 > cur.x1) break;

            int32_t span_start = (x0 == cur.x0 && x < cur.x0) ? x : x0;
            while (x0 < w && CAN_FILL(x0, cur.y)) {
                visited_mask[(size_t)cur.y * (size_t)w + (size_t)x0] = 255u;
                count++;
                x0++;
            }
            int32_t span_end = x0 - 1;
            PUSH_SPAN(span_start, span_end, cur.y + cur.dy, cur.dy);
            if (span_end > cur.x1) {
                PUSH_SPAN(cur.x1 + 1, span_end, cur.y - cur.dy, -cur.dy);
            }
        }
    }

    #undef PUSH_SPAN
    #undef CAN_FILL
    free(stack);
    return count;
}

ZANPS_API int32_t zanps_flood_fill(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t seed_x,
    int32_t seed_y,
    uint32_t fill_argb,
    int32_t tolerance,
    const uint8_t* mask)
{
    if (!pixels || w <= 0 || h <= 0) return -1;
    if (seed_x < 0 || seed_x >= w || seed_y < 0 || seed_y >= h) return 0;

    int32_t tol = i32_clamp(tolerance, 0, 255);
    size_t total = (size_t)w * (size_t)h;
    uint8_t* visited = (uint8_t*)calloc(total, 1u);
    if (!visited) return -1;

    int32_t count = flood_scanline_core(pixels, w, h, seed_x, seed_y, tol, mask, visited);
    if (count > 0) {
        for (size_t i = 0; i < total; ++i) {
            if (visited[i]) {
                uint32_t m = mask ? (uint32_t)mask[i] : 255u;
                if (m == 255u) {
                    pixels[i] = fill_argb;
                } else if (m > 0u) {
                    pixels[i] = composite_pixel_straight(pixels[i], fill_argb, ZANPS_BLEND_NORMAL, m);
                }
            }
        }
    }

    free(visited);
    return count;
}

ZANPS_API int32_t zanps_magic_wand_mask(
    const uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t seed_x,
    int32_t seed_y,
    int32_t tolerance,
    int32_t contiguous,
    uint8_t* out_mask)
{
    if (!pixels || !out_mask || w <= 0 || h <= 0) return -1;
    size_t total = (size_t)w * (size_t)h;
    memset(out_mask, 0, total);
    if (seed_x < 0 || seed_x >= w || seed_y < 0 || seed_y >= h) return 0;

    int32_t tol = i32_clamp(tolerance, 0, 255);
    if (contiguous) {
        return flood_scanline_core(pixels, w, h, seed_x, seed_y, tol, NULL, out_mask);
    }

    uint32_t seed = pixels[(size_t)seed_y * (size_t)w + (size_t)seed_x];
    int32_t count = 0;
    for (size_t i = 0; i < total; ++i) {
        if (color_within_tol(pixels[i], seed, tol)) {
            out_mask[i] = 255u;
            count++;
        }
    }
    return count;
}

ZANPS_API int32_t zanps_feather_mask(
    uint8_t* mask,
    int32_t w,
    int32_t h,
    int32_t radius)
{
    if (!mask || w <= 0 || h <= 0) return -1;
    int32_t r = i32_clamp(radius, 0, 64);
    if (r == 0) return 0;

    size_t total = (size_t)w * (size_t)h;
    uint8_t* tmp = (uint8_t*)malloc(total);
    if (!tmp) return -1;

    int32_t ksize = r * 2 + 1;
    /* 2-pass separable box blur approximates triangle/smooth feather cleanly */
    for (int32_t pass = 0; pass < 2; ++pass) {
        for (int32_t y = 0; y < h; ++y) {
            size_t row = (size_t)y * (size_t)w;
            for (int32_t x = 0; x < w; ++x) {
                int32_t sum = 0;
                for (int32_t k = -r; k <= r; ++k) {
                    int32_t sx = i32_clamp(x + k, 0, w - 1);
                    sum += mask[row + (size_t)sx];
                }
                tmp[row + (size_t)x] = (uint8_t)((sum + r) / ksize);
            }
        }
        for (int32_t y = 0; y < h; ++y) {
            size_t row = (size_t)y * (size_t)w;
            for (int32_t x = 0; x < w; ++x) {
                int32_t sum = 0;
                for (int32_t k = -r; k <= r; ++k) {
                    int32_t sy = i32_clamp(y + k, 0, h - 1);
                    sum += tmp[(size_t)sy * (size_t)w + (size_t)x];
                }
                mask[row + (size_t)x] = (uint8_t)((sum + r) / ksize);
            }
        }
    }

    free(tmp);
    return 0;
}

ZANPS_API void zanps_resize_bilinear(
    uint32_t* dst,
    int32_t dst_w,
    int32_t dst_h,
    const uint32_t* src,
    int32_t src_w,
    int32_t src_h)
{
    if (!dst || !src || dst_w <= 0 || dst_h <= 0 || src_w <= 0 || src_h <= 0) return;

    for (int32_t dy = 0; dy < dst_h; ++dy) {
        float sy_f = ((float)dy + 0.5f) * ((float)src_h / (float)dst_h) - 0.5f;
        int32_t sy0 = (int32_t)floorf(sy_f);
        float fy = sy_f - (float)sy0;
        int32_t sy1 = sy0 + 1;
        sy0 = i32_clamp(sy0, 0, src_h - 1);
        sy1 = i32_clamp(sy1, 0, src_h - 1);
        if (fy < 0.0f) fy = 0.0f;
        if (fy > 1.0f) fy = 1.0f;

        uint32_t wy1 = (uint32_t)(fy * 256.0f + 0.5f);
        uint32_t wy0 = 256u - wy1;

        size_t drow = (size_t)dy * (size_t)dst_w;
        size_t srow0 = (size_t)sy0 * (size_t)src_w;
        size_t srow1 = (size_t)sy1 * (size_t)src_w;

        for (int32_t dx = 0; dx < dst_w; ++dx) {
            float sx_f = ((float)dx + 0.5f) * ((float)src_w / (float)dst_w) - 0.5f;
            int32_t sx0 = (int32_t)floorf(sx_f);
            float fx = sx_f - (float)sx0;
            int32_t sx1 = sx0 + 1;
            sx0 = i32_clamp(sx0, 0, src_w - 1);
            sx1 = i32_clamp(sx1, 0, src_w - 1);
            if (fx < 0.0f) fx = 0.0f;
            if (fx > 1.0f) fx = 1.0f;

            uint32_t wx1 = (uint32_t)(fx * 256.0f + 0.5f);
            uint32_t wx0 = 256u - wx1;

            uint32_t p00 = src[srow0 + (size_t)sx0];
            uint32_t p10 = src[srow0 + (size_t)sx1];
            uint32_t p01 = src[srow1 + (size_t)sx0];
            uint32_t p11 = src[srow1 + (size_t)sx1];

            uint32_t w00 = wx0 * wy0;
            uint32_t w10 = wx1 * wy0;
            uint32_t w01 = wx0 * wy1;
            uint32_t w11 = wx1 * wy1;

            uint32_t oa = (((p00 >> 24) & 0xFFu) * w00 + ((p10 >> 24) & 0xFFu) * w10 +
                           ((p01 >> 24) & 0xFFu) * w01 + ((p11 >> 24) & 0xFFu) * w11 + 32768u) >> 16;
            uint32_t or_c = (((p00 >> 16) & 0xFFu) * w00 + ((p10 >> 16) & 0xFFu) * w10 +
                             ((p01 >> 16) & 0xFFu) * w01 + ((p11 >> 16) & 0xFFu) * w11 + 32768u) >> 16;
            uint32_t og_c = (((p00 >> 8) & 0xFFu) * w00 + ((p10 >> 8) & 0xFFu) * w10 +
                             ((p01 >> 8) & 0xFFu) * w01 + ((p11 >> 8) & 0xFFu) * w11 + 32768u) >> 16;
            uint32_t ob_c = ((p00 & 0xFFu) * w00 + (p10 & 0xFFu) * w10 +
                             (p01 & 0xFFu) * w01 + (p11 & 0xFFu) * w11 + 32768u) >> 16;

            dst[drow + (size_t)dx] = (oa << 24) | (or_c << 16) | (og_c << 8) | ob_c;
        }
    }
}
