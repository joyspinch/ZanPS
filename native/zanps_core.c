#define ZANPS_CORE_BUILD_DLL
#include "zanps_core.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif
#if defined(__SSE2__)
#include <emmintrin.h>
#endif

static int32_t g_zanps_worker_override = 0;

static int32_t zanps_detect_cores(void) {
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    int32_t n = (int32_t)si.dwNumberOfProcessors;
#else
    long n_raw = sysconf(_SC_NPROCESSORS_ONLN);
    int32_t n = (n_raw > 0) ? (int32_t)n_raw : 1;
#endif
    if (n < 1) n = 1;
    if (n > 8) n = 8;
    return n;
}

ZANPS_API int32_t zanps_get_worker_count(void) {
    if (g_zanps_worker_override > 0) return g_zanps_worker_override;
    return zanps_detect_cores();
}

ZANPS_API void zanps_set_worker_count(int32_t worker_count) {
    if (worker_count <= 0) {
        g_zanps_worker_override = 0;
    } else if (worker_count > 8) {
        g_zanps_worker_override = 8;
    } else {
        g_zanps_worker_override = worker_count;
    }
}

typedef void (*zanps_range_fn)(int32_t start, int32_t end, void* ctx);

typedef struct ZanpsParallelSlice {
    zanps_range_fn fn;
    void* ctx;
    int32_t start;
    int32_t end;
} ZanpsParallelSlice;

#ifdef _WIN32
static unsigned __stdcall zanps_win_thread_entry(void* arg) {
    ZanpsParallelSlice* s = (ZanpsParallelSlice*)arg;
    s->fn(s->start, s->end, s->ctx);
    return 0;
}
#else
static void* zanps_posix_thread_entry(void* arg) {
    ZanpsParallelSlice* s = (ZanpsParallelSlice*)arg;
    s->fn(s->start, s->end, s->ctx);
    return NULL;
}
#endif

static void zanps_parallel_for(int32_t total, int32_t min_grain, zanps_range_fn fn, void* ctx) {
    if (total <= 0 || !fn) return;
    int32_t workers = zanps_get_worker_count();
    if (min_grain < 1) min_grain = 1;
    if (workers <= 1 || total < min_grain * 2) {
        fn(0, total, ctx);
        return;
    }
    int32_t max_slices = total / min_grain;
    if (max_slices < 2) {
        fn(0, total, ctx);
        return;
    }
    int32_t n = workers < max_slices ? workers : max_slices;
    if (n > 8) n = 8;

    ZanpsParallelSlice slices[8];
    int32_t chunk = total / n;
    int32_t rem = total % n;
    int32_t cur = 0;
    for (int32_t i = 0; i < n; ++i) {
        int32_t len = chunk + (i < rem ? 1 : 0);
        slices[i].fn = fn;
        slices[i].ctx = ctx;
        slices[i].start = cur;
        slices[i].end = cur + len;
        cur += len;
    }

#ifdef _WIN32
    HANDLE handles[8];
    int32_t spawned = 0;
    for (int32_t i = 0; i < n - 1; ++i) {
        uintptr_t h = _beginthreadex(NULL, 0, zanps_win_thread_entry, &slices[i], 0, NULL);
        if (h != 0) {
            handles[spawned++] = (HANDLE)h;
        } else {
            slices[i].fn(slices[i].start, slices[i].end, slices[i].ctx);
        }
    }
    slices[n - 1].fn(slices[n - 1].start, slices[n - 1].end, slices[n - 1].ctx);
    if (spawned > 0) {
        WaitForMultipleObjects((DWORD)spawned, handles, TRUE, INFINITE);
        for (int32_t i = 0; i < spawned; ++i) CloseHandle(handles[i]);
    }
#else
    pthread_t threads[8];
    int32_t spawned = 0;
    for (int32_t i = 0; i < n - 1; ++i) {
        if (pthread_create(&threads[spawned], NULL, zanps_posix_thread_entry, &slices[i]) == 0) {
            spawned++;
        } else {
            slices[i].fn(slices[i].start, slices[i].end, slices[i].ctx);
        }
    }
    slices[n - 1].fn(slices[n - 1].start, slices[n - 1].end, slices[n - 1].ctx);
    for (int32_t i = 0; i < spawned; ++i) {
        pthread_join(threads[i], NULL);
    }
#endif
}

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
    case ZANPS_BLEND_COLOR_DODGE:
        if (dc == 0u) return 0u;
        if (sc >= 255u) return 255u;
        return u32_clamp((int32_t)((dc * 255u) / (255u - sc)));
    case ZANPS_BLEND_COLOR_BURN:
        if (dc >= 255u) return 255u;
        if (sc == 0u) return 0u;
        return u32_clamp(255 - (int32_t)(((255u - dc) * 255u) / sc));
    case ZANPS_BLEND_DIFFERENCE:
        return dc >= sc ? (dc - sc) : (sc - dc);
    case ZANPS_BLEND_EXCLUSION:
        return dc + sc - 2u * div255(dc * sc);
    case ZANPS_BLEND_LINEAR_BURN:
        return u32_clamp((int32_t)dc + (int32_t)sc - 255);
    case ZANPS_BLEND_LINEAR_DODGE:
        return u32_clamp((int32_t)dc + (int32_t)sc);
    case ZANPS_BLEND_HARD_LIGHT:
        if (sc < 128u) {
            return div255(2u * dc * sc);
        } else {
            return 255u - div255(2u * (255u - dc) * (255u - sc));
        }
    case ZANPS_BLEND_SUBTRACT:
        return dc > sc ? (dc - sc) : 0u;
    case ZANPS_BLEND_DIVIDE:
        if (sc == 0u) return dc == 0u ? 0u : 255u;
        return u32_clamp((int32_t)((dc * 255u + (sc >> 1)) / sc));
    case ZANPS_BLEND_VIVID_LIGHT:
        if (sc < 128u) {
            uint32_t s2 = sc * 2u;
            if (dc >= 255u) return 255u;
            if (s2 == 0u) return 0u;
            return u32_clamp(255 - (int32_t)(((255u - dc) * 255u) / s2));
        } else {
            uint32_t s2 = (sc - 128u) * 2u;
            if (dc == 0u) return 0u;
            if (s2 >= 255u) return 255u;
            return u32_clamp((int32_t)((dc * 255u) / (255u - s2)));
        }
    case ZANPS_BLEND_LINEAR_LIGHT:
        return u32_clamp((int32_t)dc + 2 * (int32_t)sc - 255);
    case ZANPS_BLEND_PIN_LIGHT:
        if (sc < 128u) {
            uint32_t s2 = sc * 2u;
            return dc < s2 ? dc : s2;
        } else {
            uint32_t s2 = (sc - 128u) * 2u;
            return dc > s2 ? dc : s2;
        }
    case ZANPS_BLEND_HARD_MIX:
        return (dc + sc >= 255u) ? 255u : 0u;
    case ZANPS_BLEND_NORMAL:
    case ZANPS_BLEND_DISSOLVE:
    default:
        return sc;
    }
}

/* ISO 32000-1 / Adobe Photoshop non-separable HSL component helpers */
static inline double pdf_lum(double r, double g, double b) {
    return 0.30 * r + 0.59 * g + 0.11 * b;
}

static inline double pdf_sat(double r, double g, double b) {
    double mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    double mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    return mx - mn;
}

static inline void pdf_clip_color(double* r, double* g, double* b) {
    double l = pdf_lum(*r, *g, *b);
    double n = *r < *g ? (*r < *b ? *r : *b) : (*g < *b ? *g : *b);
    double x = *r > *g ? (*r > *b ? *r : *b) : (*g > *b ? *g : *b);
    if (n < 0.0 && l > n + 1e-12) {
        double inv = l / (l - n);
        *r = l + (*r - l) * inv;
        *g = l + (*g - l) * inv;
        *b = l + (*b - l) * inv;
    }
    if (x > 1.0 && x > l + 1e-12) {
        double inv = (1.0 - l) / (x - l);
        *r = l + (*r - l) * inv;
        *g = l + (*g - l) * inv;
        *b = l + (*b - l) * inv;
    }
}

static inline void pdf_set_lum(double* r, double* g, double* b, double l) {
    double d = l - pdf_lum(*r, *g, *b);
    *r += d;
    *g += d;
    *b += d;
    pdf_clip_color(r, g, b);
}

static inline void pdf_set_sat(double* r, double* g, double* b, double s) {
    double* c[3] = { r, g, b };
    if (*c[0] > *c[1]) { double* t = c[0]; c[0] = c[1]; c[1] = t; }
    if (*c[1] > *c[2]) { double* t = c[1]; c[1] = c[2]; c[2] = t; }
    if (*c[0] > *c[1]) { double* t = c[0]; c[0] = c[1]; c[1] = t; }
    double span = *c[2] - *c[0];
    if (span > 1e-12) {
        *c[1] = ((*c[1] - *c[0]) * s) / span;
        *c[2] = s;
    } else {
        *c[1] = 0.0;
        *c[2] = 0.0;
    }
    *c[0] = 0.0;
}

static inline void blend_rgb(
    uint32_t dr, uint32_t dg, uint32_t db,
    uint32_t sr, uint32_t sg, uint32_t sb,
    int32_t mode,
    uint32_t* br, uint32_t* bg, uint32_t* bb)
{
    if (mode == ZANPS_BLEND_DARKER_COLOR || mode == ZANPS_BLEND_LIGHTER_COLOR) {
        uint32_t dl = 77u * dr + 150u * dg + 29u * db;
        uint32_t sl = 77u * sr + 150u * sg + 29u * sb;
        int take_src = (mode == ZANPS_BLEND_DARKER_COLOR) ? (sl < dl) : (sl > dl);
        if (take_src) {
            *br = sr; *bg = sg; *bb = sb;
        } else {
            *br = dr; *bg = dg; *bb = db;
        }
        return;
    }
    if (mode >= ZANPS_BLEND_HUE && mode <= ZANPS_BLEND_LUMINOSITY) {
        double drf = (double)dr / 255.0;
        double dgf = (double)dg / 255.0;
        double dbf = (double)db / 255.0;
        double srf = (double)sr / 255.0;
        double sgf = (double)sg / 255.0;
        double sbf = (double)sb / 255.0;
        double orf = srf, ogf = sgf, obf = sbf;
        if (mode == ZANPS_BLEND_HUE) {
            pdf_set_sat(&orf, &ogf, &obf, pdf_sat(drf, dgf, dbf));
            pdf_set_lum(&orf, &ogf, &obf, pdf_lum(drf, dgf, dbf));
        } else if (mode == ZANPS_BLEND_SATURATION) {
            orf = drf; ogf = dgf; obf = dbf;
            pdf_set_sat(&orf, &ogf, &obf, pdf_sat(srf, sgf, sbf));
            pdf_set_lum(&orf, &ogf, &obf, pdf_lum(drf, dgf, dbf));
        } else if (mode == ZANPS_BLEND_COLOR) {
            pdf_set_lum(&orf, &ogf, &obf, pdf_lum(drf, dgf, dbf));
        } else {
            /* ZANPS_BLEND_LUMINOSITY */
            orf = drf; ogf = dgf; obf = dbf;
            pdf_set_lum(&orf, &ogf, &obf, pdf_lum(srf, sgf, sbf));
        }
        *br = u32_clamp((int32_t)floor(orf * 255.0 + 0.5));
        *bg = u32_clamp((int32_t)floor(ogf * 255.0 + 0.5));
        *bb = u32_clamp((int32_t)floor(obf * 255.0 + 0.5));
        return;
    }
    *br = blend_channel(dr, sr, mode);
    *bg = blend_channel(dg, sg, mode);
    *bb = blend_channel(db, sb, mode);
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

    uint32_t br = 0u, bg = 0u, bb = 0u;
    blend_rgb(dr, dg, db, sr, sg, sb, mode, &br, &bg, &bb);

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

static inline uint32_t dissolve_hash_u8(uint32_t idx) {
    uint32_t h = idx * 0x9E3779B1u + 0x85EBCA77u;
    h ^= (h >> 15);
    h *= 0x2C1B3C6Du;
    h ^= (h >> 12);
    return h & 0xFFu;
}

typedef struct TileBlendCtx {
    uint32_t* dst;
    const uint32_t* src;
    const uint8_t* mask;
    int32_t mode;
    uint32_t op;
} TileBlendCtx;

#if defined(__SSE2__)
static inline void tile_blend_normal_opaque_sse2(uint32_t* dst, const uint32_t* src, size_t start, size_t end) {
    /* Fast SIMD pass for Normal blend at full opacity without mask:
     * skips all-transparent 4-pixel blocks and bulk-copies all-opaque 4-pixel blocks. */
    const __m128i alpha_mask = _mm_set1_epi32((int)0xFF000000u);
    size_t i = start;
    for (; i + 4u <= end; i += 4u) {
        __m128i sv = _mm_loadu_si128((const __m128i*)(src + i));
        __m128i av = _mm_and_si128(sv, alpha_mask);
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(av, _mm_setzero_si128())) == 0xFFFF) {
            continue;
        }
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(av, alpha_mask)) == 0xFFFF) {
            _mm_storeu_si128((__m128i*)(dst + i), sv);
            continue;
        }
        for (size_t k = 0; k < 4u; ++k) {
            uint32_t s = src[i + k];
            uint32_t sa = (s >> 24) & 0xFFu;
            if (sa == 0u) continue;
            if (sa == 255u) { dst[i + k] = s; continue; }
            dst[i + k] = composite_pixel_straight(dst[i + k], s, ZANPS_BLEND_NORMAL, sa);
        }
    }
    for (; i < end; ++i) {
        uint32_t s = src[i];
        uint32_t sa = (s >> 24) & 0xFFu;
        if (sa == 0u) continue;
        if (sa == 255u) { dst[i] = s; continue; }
        dst[i] = composite_pixel_straight(dst[i], s, ZANPS_BLEND_NORMAL, sa);
    }
}
#endif

static void tile_blend_worker(int32_t start, int32_t end, void* raw_ctx) {
    TileBlendCtx* c = (TileBlendCtx*)raw_ctx;
    uint32_t* dst = c->dst;
    const uint32_t* src = c->src;
    const uint8_t* mask = c->mask;
    int32_t mode = c->mode;
    uint32_t op = c->op;

#if defined(__SSE2__)
    if (mode == ZANPS_BLEND_NORMAL && op == 255u && mask == NULL) {
        tile_blend_normal_opaque_sse2(dst, src, (size_t)start, (size_t)end);
        return;
    }
#endif

    for (size_t i = (size_t)start; i < (size_t)end; ++i) {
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
        if (mode == ZANPS_BLEND_DISSOLVE && eff_sa < 255u) {
            if (dissolve_hash_u8((uint32_t)i) >= eff_sa) continue;
            eff_sa = 255u;
        }
        dst[i] = composite_pixel_straight(dst[i], s, mode, eff_sa);
    }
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

    int64_t count64 = (int64_t)w * (int64_t)h;
    if (count64 <= 0 || count64 > 2147483647LL) return;
    TileBlendCtx ctx = { dst, src, mask, mode, op };
    zanps_parallel_for((int32_t)count64, 65536, tile_blend_worker, &ctx);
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

typedef struct BoxBlurPassCtx {
    uint32_t* cur;
    uint32_t* tmp;
    int32_t w;
    int32_t h;
    int32_t br;
    uint32_t ksize;
    uint32_t half;
} BoxBlurPassCtx;

static void box_blur_h_worker(int32_t y_start, int32_t y_end, void* raw_ctx) {
    BoxBlurPassCtx* c = (BoxBlurPassCtx*)raw_ctx;
    uint32_t* cur = c->cur;
    uint32_t* tmp = c->tmp;
    int32_t w = c->w;
    int32_t br = c->br;
    uint32_t ksize = c->ksize;
    uint32_t half = c->half;
    for (int32_t y = y_start; y < y_end; ++y) {
        size_t row = (size_t)y * (size_t)w;
        uint64_t sa = 0, sr = 0, sg = 0, sb = 0;
        for (int32_t k = -br; k <= br; ++k) {
            int32_t sx = i32_clamp(k, 0, w - 1);
            size_t si = (row + (size_t)sx) * 4u;
            sa += cur[si + 0u]; sr += cur[si + 1u]; sg += cur[si + 2u]; sb += cur[si + 3u];
        }
        for (int32_t x = 0; x < w; ++x) {
            size_t di = (row + (size_t)x) * 4u;
            tmp[di + 0u] = (uint32_t)((sa + half) / ksize);
            tmp[di + 1u] = (uint32_t)((sr + half) / ksize);
            tmp[di + 2u] = (uint32_t)((sg + half) / ksize);
            tmp[di + 3u] = (uint32_t)((sb + half) / ksize);
            int32_t x_out = i32_clamp(x - br, 0, w - 1);
            int32_t x_in = i32_clamp(x + br + 1, 0, w - 1);
            size_t oi = (row + (size_t)x_out) * 4u;
            size_t ii = (row + (size_t)x_in) * 4u;
            sa = sa + cur[ii + 0u] - cur[oi + 0u];
            sr = sr + cur[ii + 1u] - cur[oi + 1u];
            sg = sg + cur[ii + 2u] - cur[oi + 2u];
            sb = sb + cur[ii + 3u] - cur[oi + 3u];
        }
    }
}

static void box_blur_v_worker(int32_t x_start, int32_t x_end, void* raw_ctx) {
    BoxBlurPassCtx* c = (BoxBlurPassCtx*)raw_ctx;
    uint32_t* cur = c->cur;
    uint32_t* tmp = c->tmp;
    int32_t w = c->w;
    int32_t h = c->h;
    int32_t br = c->br;
    uint32_t ksize = c->ksize;
    uint32_t half = c->half;
    for (int32_t x = x_start; x < x_end; ++x) {
        uint64_t sa = 0, sr = 0, sg = 0, sb = 0;
        for (int32_t k = -br; k <= br; ++k) {
            int32_t sy = i32_clamp(k, 0, h - 1);
            size_t si = ((size_t)sy * (size_t)w + (size_t)x) * 4u;
            sa += tmp[si + 0u]; sr += tmp[si + 1u]; sg += tmp[si + 2u]; sb += tmp[si + 3u];
        }
        for (int32_t y = 0; y < h; ++y) {
            size_t di = ((size_t)y * (size_t)w + (size_t)x) * 4u;
            cur[di + 0u] = (uint32_t)((sa + half) / ksize);
            cur[di + 1u] = (uint32_t)((sr + half) / ksize);
            cur[di + 2u] = (uint32_t)((sg + half) / ksize);
            cur[di + 3u] = (uint32_t)((sb + half) / ksize);
            int32_t y_out = i32_clamp(y - br, 0, h - 1);
            int32_t y_in = i32_clamp(y + br + 1, 0, h - 1);
            size_t oi = ((size_t)y_out * (size_t)w + (size_t)x) * 4u;
            size_t ii = ((size_t)y_in * (size_t)w + (size_t)x) * 4u;
            sa = sa + tmp[ii + 0u] - tmp[oi + 0u];
            sr = sr + tmp[ii + 1u] - tmp[oi + 1u];
            sg = sg + tmp[ii + 2u] - tmp[oi + 2u];
            sb = sb + tmp[ii + 3u] - tmp[oi + 3u];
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
    int32_t r = i32_clamp(radius, 0, 128);
    size_t count = (size_t)w * (size_t)h;
    if (r == 0) {
        if (dst != src) memcpy(dst, src, count * sizeof(uint32_t));
        return 0;
    }

    /* Fast O(1) 3-pass sliding-window premultiplied box blur for r > 3 */
    if (r > 3) {
        int32_t br = (int32_t)((float)r * 0.62f + 0.5f);
        if (br < 1) br = 1;
        uint32_t* cur = (uint32_t*)malloc(count * 4u * sizeof(uint32_t));
        uint32_t* tmp = (uint32_t*)malloc(count * 4u * sizeof(uint32_t));
        if (!cur || !tmp) {
            free(cur);
            free(tmp);
            return -1;
        }
        for (size_t i = 0; i < count; ++i) {
            uint32_t p = src[i];
            uint32_t a = (p >> 24) & 0xFFu;
            cur[i * 4u + 0u] = a;
            cur[i * 4u + 1u] = div255(((p >> 16) & 0xFFu) * a);
            cur[i * 4u + 2u] = div255(((p >> 8) & 0xFFu) * a);
            cur[i * 4u + 3u] = div255((p & 0xFFu) * a);
        }
        uint32_t ksize = (uint32_t)(br * 2 + 1);
        uint32_t half = ksize >> 1;
        BoxBlurPassCtx pctx = { cur, tmp, w, h, br, ksize, half };
        int32_t h_grain = w > 0 ? i32_clamp(32768 / w, 16, 128) : 64;
        int32_t v_grain = h > 0 ? i32_clamp(32768 / h, 16, 128) : 64;
        for (int pass = 0; pass < 3; ++pass) {
            zanps_parallel_for(h, h_grain, box_blur_h_worker, &pctx);
            zanps_parallel_for(w, v_grain, box_blur_v_worker, &pctx);
        }
        for (size_t i = 0; i < count; ++i) {
            uint32_t oa = u32_clamp((int32_t)cur[i * 4u + 0u]);
            if (oa == 0u) { dst[i] = 0u; continue; }
            uint32_t sr_c = u32_clamp((int32_t)((cur[i * 4u + 1u] * 255u + (oa >> 1)) / oa));
            uint32_t sg_c = u32_clamp((int32_t)((cur[i * 4u + 2u] * 255u + (oa >> 1)) / oa));
            uint32_t sb_c = u32_clamp((int32_t)((cur[i * 4u + 3u] * 255u + (oa >> 1)) / oa));
            dst[i] = (oa << 24) | (sr_c << 16) | (sg_c << 8) | sb_c;
        }
        free(cur);
        free(tmp);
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

static inline float lanczos3_w(float x) {
    if (x < 0.0f) x = -x;
    if (x < 1e-6f) return 1.0f;
    if (x >= 3.0f) return 0.0f;
    const float pi = 3.14159265358979323846f;
    float px = pi * x;
    return (sinf(px) / px) * (sinf(px / 3.0f) / (px / 3.0f));
}

ZANPS_API int32_t zanps_resize_lanczos3(
    uint32_t* dst,
    int32_t dst_w,
    int32_t dst_h,
    const uint32_t* src,
    int32_t src_w,
    int32_t src_h)
{
    if (!dst || !src || dst_w <= 0 || dst_h <= 0 || src_w <= 0 || src_h <= 0) return -1;
    if (dst_w == src_w && dst_h == src_h) {
        if (dst != src) memcpy(dst, src, (size_t)dst_w * (size_t)dst_h * sizeof(uint32_t));
        return 0;
    }

    size_t tmp_count = (size_t)src_h * (size_t)dst_w;
    float* tmp = (float*)malloc(tmp_count * 4u * sizeof(float));
    if (!tmp) return -1;

    float scale_x = (float)src_w / (float)dst_w;
    float support_x = scale_x > 1.0f ? (3.0f * scale_x) : 3.0f;
    float inv_scale_x = scale_x > 1.0f ? (1.0f / scale_x) : 1.0f;

    /* Horizontal pass: src -> tmp (premultiplied float RGBA) */
    for (int32_t dx = 0; dx < dst_w; ++dx) {
        float center = ((float)dx + 0.5f) * scale_x - 0.5f;
        int32_t left = (int32_t)floorf(center - support_x);
        int32_t right = (int32_t)ceilf(center + support_x);
        if (left < 0) left = 0;
        if (right >= src_w) right = src_w - 1;

        float wsum = 0.0f;
        for (int32_t sx = left; sx <= right; ++sx) {
            wsum += lanczos3_w(((float)sx - center) * inv_scale_x);
        }
        float norm = (fabsf(wsum) > 1e-6f) ? (1.0f / wsum) : 1.0f;

        for (int32_t sy = 0; sy < src_h; ++sy) {
            float aa = 0.0f, ar = 0.0f, ag = 0.0f, ab = 0.0f;
            size_t srow = (size_t)sy * (size_t)src_w;
            for (int32_t sx = left; sx <= right; ++sx) {
                float w = lanczos3_w(((float)sx - center) * inv_scale_x) * norm;
                uint32_t p = src[srow + (size_t)sx];
                float a = (float)((p >> 24) & 0xFFu);
                float af = a / 255.0f;
                aa += a * w;
                ar += (float)((p >> 16) & 0xFFu) * af * w;
                ag += (float)((p >> 8) & 0xFFu) * af * w;
                ab += (float)(p & 0xFFu) * af * w;
            }
            size_t ti = ((size_t)sy * (size_t)dst_w + (size_t)dx) * 4u;
            tmp[ti + 0u] = aa;
            tmp[ti + 1u] = ar;
            tmp[ti + 2u] = ag;
            tmp[ti + 3u] = ab;
        }
    }

    float scale_y = (float)src_h / (float)dst_h;
    float support_y = scale_y > 1.0f ? (3.0f * scale_y) : 3.0f;
    float inv_scale_y = scale_y > 1.0f ? (1.0f / scale_y) : 1.0f;

    /* Vertical pass: tmp -> dst */
    for (int32_t dy = 0; dy < dst_h; ++dy) {
        float center = ((float)dy + 0.5f) * scale_y - 0.5f;
        int32_t top = (int32_t)floorf(center - support_y);
        int32_t bot = (int32_t)ceilf(center + support_y);
        if (top < 0) top = 0;
        if (bot >= src_h) bot = src_h - 1;

        float wsum = 0.0f;
        for (int32_t sy = top; sy <= bot; ++sy) {
            wsum += lanczos3_w(((float)sy - center) * inv_scale_y);
        }
        float norm = (fabsf(wsum) > 1e-6f) ? (1.0f / wsum) : 1.0f;

        size_t drow = (size_t)dy * (size_t)dst_w;
        for (int32_t dx = 0; dx < dst_w; ++dx) {
            float aa = 0.0f, ar = 0.0f, ag = 0.0f, ab = 0.0f;
            for (int32_t sy = top; sy <= bot; ++sy) {
                float w = lanczos3_w(((float)sy - center) * inv_scale_y) * norm;
                size_t ti = ((size_t)sy * (size_t)dst_w + (size_t)dx) * 4u;
                aa += tmp[ti + 0u] * w;
                ar += tmp[ti + 1u] * w;
                ag += tmp[ti + 2u] * w;
                ab += tmp[ti + 3u] * w;
            }
            uint32_t oa = u32_clamp((int32_t)(aa + 0.5f));
            if (oa == 0u) {
                dst[drow + (size_t)dx] = 0u;
                continue;
            }
            float inv_af = 255.0f / (float)oa;
            uint32_t or_c = u32_clamp((int32_t)(ar * inv_af + 0.5f));
            uint32_t og_c = u32_clamp((int32_t)(ag * inv_af + 0.5f));
            uint32_t ob_c = u32_clamp((int32_t)(ab * inv_af + 0.5f));
            dst[drow + (size_t)dx] = (oa << 24) | (or_c << 16) | (og_c << 8) | ob_c;
        }
    }

    free(tmp);
    return 0;
}

ZANPS_API int32_t zanps_unsharp_mask(
    uint32_t* dst,
    const uint32_t* src,
    int32_t w,
    int32_t h,
    int32_t radius,
    int32_t amount_pct,
    int32_t threshold)
{
    if (!dst || !src || w <= 0 || h <= 0) return -1;
    int32_t r = i32_clamp(radius, 1, 16);
    int32_t amt = i32_clamp(amount_pct, 0, 400);
    int32_t thr = i32_clamp(threshold, 0, 64);
    size_t count = (size_t)w * (size_t)h;
    if (amt == 0) {
        if (dst != src) memcpy(dst, src, count * sizeof(uint32_t));
        return 0;
    }

    uint32_t* blurred = (uint32_t*)malloc(count * sizeof(uint32_t));
    if (!blurred) return -1;
    if (zanps_gaussian_blur(blurred, src, w, h, r) != 0) {
        free(blurred);
        return -1;
    }

    for (size_t i = 0; i < count; ++i) {
        uint32_t sp = src[i];
        uint32_t bp = blurred[i];
        uint32_t a = (sp >> 24) & 0xFFu;
        if (a == 0u) {
            dst[i] = 0u;
            continue;
        }
        int32_t sr = (int32_t)((sp >> 16) & 0xFFu);
        int32_t sg = (int32_t)((sp >> 8) & 0xFFu);
        int32_t sb = (int32_t)(sp & 0xFFu);

        int32_t dr = sr - (int32_t)((bp >> 16) & 0xFFu);
        int32_t dg = sg - (int32_t)((bp >> 8) & 0xFFu);
        int32_t db = sb - (int32_t)(bp & 0xFFu);

        if (dr >= thr || dr <= -thr) sr += (dr * amt) / 100;
        if (dg >= thr || dg <= -thr) sg += (dg * amt) / 100;
        if (db >= thr || db <= -thr) sb += (db * amt) / 100;

        dst[i] = (a << 24) | (u32_clamp(sr) << 16) | (u32_clamp(sg) << 8) | u32_clamp(sb);
    }

    free(blurred);
    return 0;
}

static inline float hue_to_rgb(float p, float q, float t) {
    if (t < 0.0f) t += 1.0f;
    if (t > 1.0f) t -= 1.0f;
    if (t < 1.0f / 6.0f) return p + (q - p) * 6.0f * t;
    if (t < 0.5f) return q;
    if (t < 2.0f / 3.0f) return p + (q - p) * (2.0f / 3.0f - t) * 6.0f;
    return p;
}

ZANPS_API void zanps_adjust_hsl(
    uint32_t* pixels,
    int32_t count,
    int32_t hue_deg,
    int32_t sat_pct,
    int32_t light_pct,
    const uint8_t* mask)
{
    if (!pixels || count <= 0) return;
    float h_shift = (float)i32_clamp(hue_deg, -180, 180) / 360.0f;
    float s_pct = (float)i32_clamp(sat_pct, -100, 100) / 100.0f;
    float l_pct = (float)i32_clamp(light_pct, -100, 100) / 100.0f;

    for (int32_t i = 0; i < count; ++i) {
        uint32_t m = mask ? (uint32_t)mask[i] : 255u;
        if (m == 0u) continue;
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) continue;

        float r = (float)((p >> 16) & 0xFFu) / 255.0f;
        float g = (float)((p >> 8) & 0xFFu) / 255.0f;
        float b = (float)(p & 0xFFu) / 255.0f;

        float mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
        float mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
        float h = 0.0f, s = 0.0f, l = (mx + mn) * 0.5f;
        float d = mx - mn;

        if (d > 1e-5f) {
            s = l > 0.5f ? d / (2.0f - mx - mn) : d / (mx + mn);
            if (mx == r) h = (g - b) / d + (g < b ? 6.0f : 0.0f);
            else if (mx == g) h = (b - r) / d + 2.0f;
            else h = (r - g) / d + 4.0f;
            h /= 6.0f;
        }

        h += h_shift;
        if (h < 0.0f) h += 1.0f;
        if (h >= 1.0f) h -= 1.0f;

        if (s_pct < 0.0f) s *= (1.0f + s_pct);
        else s = s + (1.0f - s) * s_pct;
        if (s < 0.0f) s = 0.0f;
        if (s > 1.0f) s = 1.0f;

        if (l_pct < 0.0f) l *= (1.0f + l_pct);
        else l = l + (1.0f - l) * l_pct;
        if (l < 0.0f) l = 0.0f;
        if (l > 1.0f) l = 1.0f;

        float nr_f, ng_f, nb_f;
        if (s <= 1e-5f) {
            nr_f = ng_f = nb_f = l;
        } else {
            float q = l < 0.5f ? l * (1.0f + s) : l + s - l * s;
            float pp = 2.0f * l - q;
            nr_f = hue_to_rgb(pp, q, h + 1.0f / 3.0f);
            ng_f = hue_to_rgb(pp, q, h);
            nb_f = hue_to_rgb(pp, q, h - 1.0f / 3.0f);
        }

        uint32_t nr = u32_clamp((int32_t)(nr_f * 255.0f + 0.5f));
        uint32_t ng = u32_clamp((int32_t)(ng_f * 255.0f + 0.5f));
        uint32_t nb = u32_clamp((int32_t)(nb_f * 255.0f + 0.5f));

        if (m < 255u) {
            nr = div255(nr * m + ((p >> 16) & 0xFFu) * (255u - m));
            ng = div255(ng * m + ((p >> 8) & 0xFFu) * (255u - m));
            nb = div255(nb * m + (p & 0xFFu) * (255u - m));
        }
        pixels[i] = (a << 24) | (nr << 16) | (ng << 8) | nb;
    }
}

ZANPS_API void zanps_apply_lut_rgb(
    uint32_t* pixels,
    int32_t count,
    const uint8_t* lut_r,
    const uint8_t* lut_g,
    const uint8_t* lut_b,
    const uint8_t* mask)
{
    if (!pixels || count <= 0 || !lut_r || !lut_g || !lut_b) return;
    for (int32_t i = 0; i < count; ++i) {
        uint32_t m = mask ? (uint32_t)mask[i] : 255u;
        if (m == 0u) continue;
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) continue;

        uint32_t r0 = (p >> 16) & 0xFFu;
        uint32_t g0 = (p >> 8) & 0xFFu;
        uint32_t b0 = p & 0xFFu;

        uint32_t nr = lut_r[r0];
        uint32_t ng = lut_g[g0];
        uint32_t nb = lut_b[b0];
        if (m < 255u) {
            nr = div255(nr * m + r0 * (255u - m));
            ng = div255(ng * m + g0 * (255u - m));
            nb = div255(nb * m + b0 * (255u - m));
        }
        pixels[i] = (a << 24) | (nr << 16) | (ng << 8) | nb;
    }
}

ZANPS_API void zanps_transform_affine(
    uint32_t* dst,
    int32_t dst_w,
    int32_t dst_h,
    const uint32_t* src,
    int32_t src_w,
    int32_t src_h,
    int32_t cx_q8,
    int32_t cy_q8,
    int32_t scale_x_q8,
    int32_t scale_y_q8,
    int32_t angle_mdeg,
    int32_t tx_q8,
    int32_t ty_q8)
{
    if (!dst || !src || dst_w <= 0 || dst_h <= 0 || src_w <= 0 || src_h <= 0) return;
    float cx = (float)cx_q8 / 256.0f;
    float cy = (float)cy_q8 / 256.0f;
    float sx = (float)scale_x_q8 / 256.0f;
    float sy = (float)scale_y_q8 / 256.0f;
    if (fabsf(sx) < 0.01f) sx = sx < 0.0f ? -0.01f : 0.01f;
    if (fabsf(sy) < 0.01f) sy = sy < 0.0f ? -0.01f : 0.01f;
    float inv_sx = 1.0f / sx;
    float inv_sy = 1.0f / sy;
    float rad = (float)angle_mdeg * (3.14159265358979323846f / 180000.0f);
    float cs = cosf(rad);
    float sn = sinf(rad);
    float tx = (float)tx_q8 / 256.0f;
    float ty = (float)ty_q8 / 256.0f;

    for (int32_t dy = 0; dy < dst_h; ++dy) {
        size_t drow = (size_t)dy * (size_t)dst_w;
        float ry = (float)dy - (cy + ty);
        for (int32_t dx = 0; dx < dst_w; ++dx) {
            float rx = (float)dx - (cx + tx);
            float u = (rx * cs + ry * sn) * inv_sx + cx;
            float v = (-rx * sn + ry * cs) * inv_sy + cy;
            int32_t x0 = (int32_t)floorf(u);
            int32_t y0 = (int32_t)floorf(v);
            if (x0 + 1 < 0 || x0 >= src_w || y0 + 1 < 0 || y0 >= src_h) {
                dst[drow + (size_t)dx] = 0u;
                continue;
            }
            float fx = u - (float)x0;
            float fy = v - (float)y0;
            float w00 = (1.0f - fx) * (1.0f - fy);
            float w10 = fx * (1.0f - fy);
            float w01 = (1.0f - fx) * fy;
            float w11 = fx * fy;

            uint32_t p00 = (x0 >= 0 && x0 < src_w && y0 >= 0 && y0 < src_h) ? src[(size_t)y0 * (size_t)src_w + (size_t)x0] : 0u;
            uint32_t p10 = (x0 + 1 >= 0 && x0 + 1 < src_w && y0 >= 0 && y0 < src_h) ? src[(size_t)y0 * (size_t)src_w + (size_t)(x0 + 1)] : 0u;
            uint32_t p01 = (x0 >= 0 && x0 < src_w && y0 + 1 >= 0 && y0 + 1 < src_h) ? src[(size_t)(y0 + 1) * (size_t)src_w + (size_t)x0] : 0u;
            uint32_t p11 = (x0 + 1 >= 0 && x0 + 1 < src_w && y0 + 1 >= 0 && y0 + 1 < src_h) ? src[(size_t)(y0 + 1) * (size_t)src_w + (size_t)(x0 + 1)] : 0u;

            float a00 = (float)((p00 >> 24) & 0xFFu), a10 = (float)((p10 >> 24) & 0xFFu);
            float a01 = (float)((p01 >> 24) & 0xFFu), a11 = (float)((p11 >> 24) & 0xFFu);
            float aa = a00 * w00 + a10 * w10 + a01 * w01 + a11 * w11;
            uint32_t oa = u32_clamp((int32_t)(aa + 0.5f));
            if (oa == 0u) {
                dst[drow + (size_t)dx] = 0u;
                continue;
            }
            float pr = ((float)((p00 >> 16) & 0xFFu) * a00 * w00 + (float)((p10 >> 16) & 0xFFu) * a10 * w10 +
                        (float)((p01 >> 16) & 0xFFu) * a01 * w01 + (float)((p11 >> 16) & 0xFFu) * a11 * w11) / aa;
            float pg = ((float)((p00 >> 8) & 0xFFu) * a00 * w00 + (float)((p10 >> 8) & 0xFFu) * a10 * w10 +
                        (float)((p01 >> 8) & 0xFFu) * a01 * w01 + (float)((p11 >> 8) & 0xFFu) * a11 * w11) / aa;
            float pb = ((float)(p00 & 0xFFu) * a00 * w00 + (float)(p10 & 0xFFu) * a10 * w10 +
                        (float)(p01 & 0xFFu) * a01 * w01 + (float)(p11 & 0xFFu) * a11 * w11) / aa;

            dst[drow + (size_t)dx] = (oa << 24) | (u32_clamp((int32_t)(pr + 0.5f)) << 16) |
                                     (u32_clamp((int32_t)(pg + 0.5f)) << 8) | u32_clamp((int32_t)(pb + 0.5f));
        }
    }
}

ZANPS_API void zanps_tile_blend_ex(
    uint32_t* dst,
    const uint32_t* src,
    int32_t w,
    int32_t h,
    int32_t mode,
    int32_t opacity,
    const uint8_t* mask,
    int32_t preserve_dst_alpha)
{
    if (!preserve_dst_alpha) {
        zanps_tile_blend(dst, src, w, h, mode, opacity, mask);
        return;
    }
    if (!dst || !src || w <= 0 || h <= 0) return;
    uint32_t op = (uint32_t)i32_clamp(opacity, 0, 255);
    if (op == 0u) return;

    size_t count = (size_t)w * (size_t)h;
    for (size_t i = 0; i < count; ++i) {
        uint32_t d = dst[i];
        uint32_t da = (d >> 24) & 0xFFu;
        if (da == 0u) continue;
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
        uint32_t blended = composite_pixel_straight(d, s, mode, eff_sa);
        dst[i] = (da << 24) | (blended & 0x00FFFFFFu);
    }
}

ZANPS_API int32_t zanps_packbits_decode(
    const uint8_t* src,
    int32_t src_len,
    uint8_t* dst,
    int32_t dst_len)
{
    if (!src || !dst || src_len < 0 || dst_len < 0) return -1;
    int32_t si = 0;
    int32_t di = 0;
    while (si < src_len && di < dst_len) {
        int8_t hdr = (int8_t)src[si++];
        if (hdr >= 0) {
            int32_t cnt = (int32_t)hdr + 1;
            if (si + cnt > src_len) cnt = src_len - si;
            if (di + cnt > dst_len) cnt = dst_len - di;
            if (cnt > 0) {
                memcpy(dst + di, src + si, (size_t)cnt);
                si += cnt;
                di += cnt;
            }
        } else if (hdr > -128) {
            int32_t cnt = 1 - (int32_t)hdr;
            if (si >= src_len) break;
            uint8_t val = src[si++];
            if (di + cnt > dst_len) cnt = dst_len - di;
            if (cnt > 0) {
                memset(dst + di, val, (size_t)cnt);
                di += cnt;
            }
        }
    }
    return di;
}

ZANPS_API int32_t zanps_packbits_encode(
    const uint8_t* src,
    int32_t src_len,
    uint8_t* dst,
    int32_t dst_cap)
{
    if (!src || !dst || src_len < 0 || dst_cap < 0) return -1;
    int32_t si = 0;
    int32_t di = 0;
    while (si < src_len) {
        int32_t run = 1;
        while (si + run < src_len && run < 128 && src[si + run] == src[si]) {
            run++;
        }
        if (run >= 3) {
            if (di + 2 > dst_cap) return -1;
            dst[di++] = (uint8_t)(257 - run);
            dst[di++] = src[si];
            si += run;
        } else {
            int32_t lit_start = si;
            int32_t lit = 0;
            while (si < src_len && lit < 128) {
                if (si + 2 < src_len && src[si] == src[si + 1] && src[si] == src[si + 2]) {
                    break;
                }
                si++;
                lit++;
            }
            if (lit == 0) {
                if (si < src_len) { si++; lit = 1; }
                else break;
            }
            if (di + 1 + lit > dst_cap) return -1;
            dst[di++] = (uint8_t)(lit - 1);
            memcpy(dst + di, src + lit_start, (size_t)lit);
            di += lit;
        }
    }
    return di;
}

ZANPS_API void zanps_argb_to_planes(
    const uint32_t* argb,
    int32_t count,
    uint8_t* plane_r,
    uint8_t* plane_g,
    uint8_t* plane_b,
    uint8_t* plane_a)
{
    if (!argb || count <= 0) return;
    for (int32_t i = 0; i < count; ++i) {
        uint32_t p = argb[i];
        if (plane_a) plane_a[i] = (uint8_t)((p >> 24) & 0xFFu);
        if (plane_r) plane_r[i] = (uint8_t)((p >> 16) & 0xFFu);
        if (plane_g) plane_g[i] = (uint8_t)((p >> 8) & 0xFFu);
        if (plane_b) plane_b[i] = (uint8_t)(p & 0xFFu);
    }
}

ZANPS_API void zanps_planes_to_argb(
    const uint8_t* plane_r,
    const uint8_t* plane_g,
    const uint8_t* plane_b,
    const uint8_t* plane_a,
    int32_t count,
    uint32_t* argb)
{
    if (!argb || count <= 0) return;
    for (int32_t i = 0; i < count; ++i) {
        uint32_t a = plane_a ? (uint32_t)plane_a[i] : 255u;
        uint32_t r = plane_r ? (uint32_t)plane_r[i] : 0u;
        uint32_t g = plane_g ? (uint32_t)plane_g[i] : 0u;
        uint32_t b = plane_b ? (uint32_t)plane_b[i] : 0u;
        argb[i] = (a << 24) | (r << 16) | (g << 8) | b;
    }
}

ZANPS_API void zanps_vignette(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t strength_pct,
    int32_t midpoint_pct)
{
    if (!pixels || w <= 0 || h <= 0 || strength_pct <= 0) return;
    float strength = (float)strength_pct / 100.0f;
    if (strength > 1.0f) strength = 1.0f;
    float inner = (float)midpoint_pct / 100.0f;
    if (inner < 0.1f) inner = 0.1f;
    if (inner > 0.9f) inner = 0.9f;
    float inv_span = 1.0f / (1.0f - inner);
    float half_w = (float)w * 0.5f;
    float half_h = (float)h * 0.5f;
    const float inv_diag = 1.0f / 1.41421356f;

    for (int32_t y = 0; y < h; ++y) {
        float ny = ((float)y + 0.5f) / half_h - 1.0f;
        float ny2 = ny * ny;
        size_t row = (size_t)y * (size_t)w;
        for (int32_t x = 0; x < w; ++x) {
            uint32_t p = pixels[row + (size_t)x];
            uint32_t a = (p >> 24) & 0xFFu;
            if (a == 0u) continue;
            float nx = ((float)x + 0.5f) / half_w - 1.0f;
            float r = sqrtf(nx * nx + ny2) * inv_diag;
            if (r <= inner) continue;
            float t = (r - inner) * inv_span;
            if (t > 1.0f) t = 1.0f;
            float smooth = t * t * (3.0f - 2.0f * t);
            float f = 1.0f - strength * smooth;
            uint32_t nr = u32_clamp((int32_t)((float)((p >> 16) & 0xFFu) * f + 0.5f));
            uint32_t ng = u32_clamp((int32_t)((float)((p >> 8) & 0xFFu) * f + 0.5f));
            uint32_t nb = u32_clamp((int32_t)((float)(p & 0xFFu) * f + 0.5f));
            pixels[row + (size_t)x] = (a << 24) | (nr << 16) | (ng << 8) | nb;
        }
    }
}

ZANPS_API void zanps_mosaic(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t block_size,
    const uint8_t* mask)
{
    if (!pixels || w <= 0 || h <= 0) return;
    int32_t bs = block_size < 2 ? 2 : (block_size > 64 ? 64 : block_size);
    for (int32_t by = 0; by < h; by += bs) {
        int32_t y1 = by + bs;
        if (y1 > h) y1 = h;
        for (int32_t bx = 0; bx < w; bx += bs) {
            int32_t x1 = bx + bs;
            if (x1 > w) x1 = w;
            uint64_t sum_a = 0, sum_r = 0, sum_g = 0, sum_b = 0;
            uint64_t cnt = 0;
            for (int32_t y = by; y < y1; ++y) {
                size_t row = (size_t)y * (size_t)w;
                for (int32_t x = bx; x < x1; ++x) {
                    uint32_t p = pixels[row + (size_t)x];
                    uint32_t a = (p >> 24) & 0xFFu;
                    sum_a += a;
                    sum_r += ((p >> 16) & 0xFFu) * a;
                    sum_g += ((p >> 8) & 0xFFu) * a;
                    sum_b += (p & 0xFFu) * a;
                    cnt++;
                }
            }
            if (cnt == 0) continue;
            uint32_t avg_a = (uint32_t)(sum_a / cnt);
            uint32_t block_px = 0u;
            if (avg_a > 0u && sum_a > 0u) {
                uint32_t avg_r = (uint32_t)(sum_r / sum_a);
                uint32_t avg_g = (uint32_t)(sum_g / sum_a);
                uint32_t avg_b = (uint32_t)(sum_b / sum_a);
                block_px = (avg_a << 24) | (avg_r << 16) | (avg_g << 8) | avg_b;
            }
            for (int32_t y = by; y < y1; ++y) {
                size_t row = (size_t)y * (size_t)w;
                for (int32_t x = bx; x < x1; ++x) {
                    if (!mask) {
                        pixels[row + (size_t)x] = block_px;
                    } else {
                        uint8_t mv = mask[row + (size_t)x];
                        if (mv == 0u) continue;
                        if (mv == 255u) {
                            pixels[row + (size_t)x] = block_px;
                        } else {
                            uint32_t dst = pixels[row + (size_t)x];
                            uint32_t inv = 255u - (uint32_t)mv;
                            uint32_t oa = (((block_px >> 24) & 0xFFu) * mv + ((dst >> 24) & 0xFFu) * inv + 127u) / 255u;
                            uint32_t or_c = (((block_px >> 16) & 0xFFu) * mv + ((dst >> 16) & 0xFFu) * inv + 127u) / 255u;
                            uint32_t og_c = (((block_px >> 8) & 0xFFu) * mv + ((dst >> 8) & 0xFFu) * inv + 127u) / 255u;
                            uint32_t ob_c = ((block_px & 0xFFu) * mv + (dst & 0xFFu) * inv + 127u) / 255u;
                            pixels[row + (size_t)x] = (oa << 24) | (or_c << 16) | (og_c << 8) | ob_c;
                        }
                    }
                }
            }
        }
    }
}

static inline uint32_t xorshift32_next(uint32_t* state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

ZANPS_API void zanps_add_noise(
    uint32_t* pixels,
    int32_t count,
    int32_t amount_pct,
    int32_t monochrome,
    uint32_t seed,
    const uint8_t* mask)
{
    if (!pixels || count <= 0 || amount_pct <= 0) return;
    int32_t amp = amount_pct > 100 ? 100 : amount_pct;
    amp = (amp * 128) / 100;
    if (amp < 1) amp = 1;
    int32_t span = amp * 2 + 1;
    uint32_t rng = seed != 0u ? seed : 0x9E3779B9u;

    for (int32_t i = 0; i < count; ++i) {
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) continue;
        int32_t cov = mask ? (int32_t)mask[i] : 255;
        if (cov <= 0) continue;

        int32_t dr, dg, db;
        if (monochrome) {
            int32_t d = (int32_t)(xorshift32_next(&rng) % (uint32_t)span) - amp;
            dr = dg = db = d;
        } else {
            dr = (int32_t)(xorshift32_next(&rng) % (uint32_t)span) - amp;
            dg = (int32_t)(xorshift32_next(&rng) % (uint32_t)span) - amp;
            db = (int32_t)(xorshift32_next(&rng) % (uint32_t)span) - amp;
        }
        if (cov < 255) {
            dr = (dr * cov) / 255;
            dg = (dg * cov) / 255;
            db = (db * cov) / 255;
        }
        uint32_t nr = u32_clamp((int32_t)((p >> 16) & 0xFFu) + dr);
        uint32_t ng = u32_clamp((int32_t)((p >> 8) & 0xFFu) + dg);
        uint32_t nb = u32_clamp((int32_t)(p & 0xFFu) + db);
        pixels[i] = (a << 24) | (nr << 16) | (ng << 8) | nb;
    }
}

ZANPS_API void zanps_color_balance(
    uint32_t* pixels,
    int32_t count,
    int32_t cyan_red,
    int32_t magenta_green,
    int32_t yellow_blue,
    int32_t preserve_luma,
    const uint8_t* mask)
{
    if (!pixels || count <= 0) return;
    int32_t cr = cyan_red < -100 ? -100 : (cyan_red > 100 ? 100 : cyan_red);
    int32_t mg = magenta_green < -100 ? -100 : (magenta_green > 100 ? 100 : magenta_green);
    int32_t yb = yellow_blue < -100 ? -100 : (yellow_blue > 100 ? 100 : yellow_blue);
    if (cr == 0 && mg == 0 && yb == 0) return;

    for (int32_t i = 0; i < count; ++i) {
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) continue;
        int32_t cov = mask ? (int32_t)mask[i] : 255;
        if (cov <= 0) continue;

        float r = (float)((p >> 16) & 0xFFu);
        float g = (float)((p >> 8) & 0xFFu);
        float b = (float)(p & 0xFFu);
        float luma0 = 0.299f * r + 0.587f * g + 0.114f * b;

        /* Smooth midtone roll-off so shadows/highlights do not blow out immediately */
        float norm_l = (luma0 - 127.5f) / 127.5f;
        float weight = 1.0f - 0.35f * norm_l * norm_l;

        float dr = ((float)cr - 0.5f * (float)mg - 0.5f * (float)yb) * 0.85f * weight;
        float dg = ((float)mg - 0.5f * (float)cr - 0.5f * (float)yb) * 0.85f * weight;
        float db = (-(float)yb - 0.5f * (float)cr - 0.5f * (float)mg) * 0.85f * weight;

        float nr = r + dr;
        float ng = g + dg;
        float nb = b + db;

        if (preserve_luma) {
            float luma1 = 0.299f * (nr < 0.0f ? 0.0f : (nr > 255.0f ? 255.0f : nr))
                        + 0.587f * (ng < 0.0f ? 0.0f : (ng > 255.0f ? 255.0f : ng))
                        + 0.114f * (nb < 0.0f ? 0.0f : (nb > 255.0f ? 255.0f : nb));
            float dl = luma0 - luma1;
            nr += dl;
            ng += dl;
            nb += dl;
        }

        if (cov < 255) {
            float f = (float)cov / 255.0f;
            nr = r + (nr - r) * f;
            ng = g + (ng - g) * f;
            nb = b + (nb - b) * f;
        }

        pixels[i] = (a << 24)
                  | (u32_clamp((int32_t)(nr + 0.5f)) << 16)
                  | (u32_clamp((int32_t)(ng + 0.5f)) << 8)
                  | u32_clamp((int32_t)(nb + 0.5f));
    }
}

ZANPS_API void zanps_threshold(
    uint32_t* pixels,
    int32_t count,
    int32_t level,
    const uint8_t* mask)
{
    if (!pixels || count <= 0) return;
    int32_t lv = level < 1 ? 1 : (level > 254 ? 254 : level);
    for (int32_t i = 0; i < count; ++i) {
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) continue;
        int32_t cov = mask ? (int32_t)mask[i] : 255;
        if (cov <= 0) continue;

        uint32_t r = (p >> 16) & 0xFFu;
        uint32_t g = (p >> 8) & 0xFFu;
        uint32_t b = p & 0xFFu;
        int32_t lum = (int32_t)((77u * r + 150u * g + 29u * b) >> 8);
        uint32_t tv = (lum >= lv) ? 255u : 0u;
        if (cov < 255) {
            uint32_t inv = 255u - (uint32_t)cov;
            uint32_t nr = (tv * (uint32_t)cov + r * inv + 127u) / 255u;
            uint32_t ng = (tv * (uint32_t)cov + g * inv + 127u) / 255u;
            uint32_t nb = (tv * (uint32_t)cov + b * inv + 127u) / 255u;
            pixels[i] = (a << 24) | (nr << 16) | (ng << 8) | nb;
        } else {
            pixels[i] = (a << 24) | (tv << 16) | (tv << 8) | tv;
        }
    }
}

static inline uint32_t stroke_blend_px(uint32_t dst, uint32_t src_argb, uint32_t cov_alpha) {
    if (cov_alpha == 0u) return dst;
    uint32_t sa = (((src_argb >> 24) & 0xFFu) * cov_alpha + 127u) / 255u;
    if (sa == 0u) return dst;
    uint32_t sr = (src_argb >> 16) & 0xFFu;
    uint32_t sg = (src_argb >> 8) & 0xFFu;
    uint32_t sb = src_argb & 0xFFu;
    if (sa == 255u) return (255u << 24) | (sr << 16) | (sg << 8) | sb;
    uint32_t da = (dst >> 24) & 0xFFu;
    uint32_t dr = (dst >> 16) & 0xFFu;
    uint32_t dg = (dst >> 8) & 0xFFu;
    uint32_t db = dst & 0xFFu;
    uint32_t inv = 255u - sa;
    uint32_t out_a = sa + (da * inv + 127u) / 255u;
    if (out_a == 0u) return 0u;
    uint32_t pm_r = sr * sa + dr * da * inv / 255u;
    uint32_t pm_g = sg * sa + dg * da * inv / 255u;
    uint32_t pm_b = sb * sa + db * da * inv / 255u;
    uint32_t out_r = u32_clamp((int32_t)(pm_r / out_a));
    uint32_t out_g = u32_clamp((int32_t)(pm_g / out_a));
    uint32_t out_b = u32_clamp((int32_t)(pm_b / out_a));
    return (out_a << 24) | (out_r << 16) | (out_g << 8) | out_b;
}

ZANPS_API int32_t zanps_stroke_mask(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    const uint8_t* mask,
    uint32_t argb,
    int32_t width_px)
{
    if (!pixels || w <= 0 || h <= 0) return -1;
    int32_t bw = width_px < 1 ? 1 : (width_px > 32 ? 32 : width_px);

    if (!mask) {
        for (int32_t y = 0; y < h; ++y) {
            size_t row = (size_t)y * (size_t)w;
            for (int32_t x = 0; x < w; ++x) {
                if (x < bw || x >= w - bw || y < bw || y >= h - bw) {
                    pixels[row + (size_t)x] = stroke_blend_px(pixels[row + (size_t)x], argb, 255u);
                }
            }
        }
        return 0;
    }

    size_t n = (size_t)w * (size_t)h;
    uint8_t* dil_h = (uint8_t*)malloc(n);
    uint8_t* dil_v = (uint8_t*)malloc(n);
    uint8_t* ero_h = (uint8_t*)malloc(n);
    uint8_t* ero_v = (uint8_t*)malloc(n);
    if (!dil_h || !dil_v || !ero_h || !ero_v) {
        free(dil_h); free(dil_v); free(ero_h); free(ero_v);
        return -1;
    }

    int32_t r_out = (bw + 1) / 2;
    int32_t r_in = bw / 2;

    /* Separable horizontal dilation & erosion */
    for (int32_t y = 0; y < h; ++y) {
        size_t row = (size_t)y * (size_t)w;
        for (int32_t x = 0; x < w; ++x) {
            int32_t x0 = x - r_out; if (x0 < 0) x0 = 0;
            int32_t x1 = x + r_out; if (x1 >= w) x1 = w - 1;
            uint8_t mx = 0u;
            for (int32_t k = x0; k <= x1; ++k) {
                uint8_t v = mask[row + (size_t)k];
                if (v > mx) mx = v;
            }
            dil_h[row + (size_t)x] = mx;

            int32_t e0 = x - r_in;
            int32_t e1 = x + r_in;
            uint8_t mn = (e0 < 0 || e1 >= w) ? 0u : 255u;
            if (mn > 0u) {
                for (int32_t k = e0; k <= e1; ++k) {
                    uint8_t v = mask[row + (size_t)k];
                    if (v < mn) mn = v;
                }
            }
            ero_h[row + (size_t)x] = mn;
        }
    }

    /* Separable vertical dilation & erosion */
    for (int32_t y = 0; y < h; ++y) {
        size_t row = (size_t)y * (size_t)w;
        int32_t y0 = y - r_out; if (y0 < 0) y0 = 0;
        int32_t y1 = y + r_out; if (y1 >= h) y1 = h - 1;
        int32_t ey0 = y - r_in;
        int32_t ey1 = y + r_in;
        int out_y = (ey0 < 0 || ey1 >= h);
        for (int32_t x = 0; x < w; ++x) {
            uint8_t mx = 0u;
            for (int32_t k = y0; k <= y1; ++k) {
                uint8_t v = dil_h[(size_t)k * (size_t)w + (size_t)x];
                if (v > mx) mx = v;
            }
            dil_v[row + (size_t)x] = mx;

            uint8_t mn = out_y ? 0u : 255u;
            if (mn > 0u) {
                for (int32_t k = ey0; k <= ey1; ++k) {
                    uint8_t v = ero_h[(size_t)k * (size_t)w + (size_t)x];
                    if (v < mn) mn = v;
                }
            }
            ero_v[row + (size_t)x] = mn;
        }
    }

    for (size_t i = 0; i < n; ++i) {
        if (dil_v[i] > ero_v[i]) {
            uint32_t sa = (uint32_t)(dil_v[i] - ero_v[i]);
            pixels[i] = stroke_blend_px(pixels[i], argb, sa);
        }
    }

    free(dil_h);
    free(dil_v);
    free(ero_h);
    free(ero_v);
    return 0;
}

ZANPS_API int32_t zanps_modify_mask(
    uint8_t* mask,
    int32_t w,
    int32_t h,
    int32_t delta_px)
{
    if (!mask || w <= 0 || h <= 0) return -1;
    size_t n = (size_t)w * (size_t)h;
    if (delta_px == 0) {
        int32_t cnt = 0;
        for (size_t i = 0; i < n; ++i) {
            if (mask[i] > 0u) cnt++;
        }
        return cnt;
    }

    int32_t is_dilate = delta_px > 0 ? 1 : 0;
    int32_t rad = is_dilate ? delta_px : -delta_px;
    if (rad > 64) rad = 64;

    uint8_t* tmp = (uint8_t*)malloc(n);
    if (!tmp) return -1;

    /* Horizontal separable pass */
    for (int32_t y = 0; y < h; ++y) {
        size_t row = (size_t)y * (size_t)w;
        for (int32_t x = 0; x < w; ++x) {
            int32_t x0 = x - rad; if (x0 < 0) x0 = 0;
            int32_t x1 = x + rad; if (x1 >= w) x1 = w - 1;
            if (is_dilate) {
                uint8_t mx = 0u;
                for (int32_t k = x0; k <= x1; ++k) {
                    uint8_t v = mask[row + (size_t)k];
                    if (v > mx) mx = v;
                }
                tmp[row + (size_t)x] = mx;
            } else {
                uint8_t mn = 255u;
                for (int32_t k = x0; k <= x1; ++k) {
                    uint8_t v = mask[row + (size_t)k];
                    if (v < mn) mn = v;
                }
                tmp[row + (size_t)x] = mn;
            }
        }
    }

    /* Vertical separable pass */
    int32_t non_zero = 0;
    for (int32_t y = 0; y < h; ++y) {
        size_t row = (size_t)y * (size_t)w;
        int32_t y0 = y - rad; if (y0 < 0) y0 = 0;
        int32_t y1 = y + rad; if (y1 >= h) y1 = h - 1;
        for (int32_t x = 0; x < w; ++x) {
            uint8_t out_v;
            if (is_dilate) {
                uint8_t mx = 0u;
                for (int32_t k = y0; k <= y1; ++k) {
                    uint8_t v = tmp[(size_t)k * (size_t)w + (size_t)x];
                    if (v > mx) mx = v;
                }
                out_v = mx;
            } else {
                uint8_t mn = 255u;
                for (int32_t k = y0; k <= y1; ++k) {
                    uint8_t v = tmp[(size_t)k * (size_t)w + (size_t)x];
                    if (v < mn) mn = v;
                }
                out_v = mn;
            }
            mask[row + (size_t)x] = out_v;
            if (out_v > 0u) non_zero++;
        }
    }

    free(tmp);
    return non_zero;
}

ZANPS_API void zanps_spot_heal_dab(
    uint32_t* dst,
    const uint32_t* src_ref,
    int32_t w,
    int32_t h,
    int32_t cx,
    int32_t cy,
    int32_t radius,
    int32_t hardness,
    int32_t flow,
    const uint8_t* sel_mask,
    int32_t preserve_alpha)
{
    if (!dst || w <= 0 || h <= 0 || radius <= 0) return;
    const uint32_t* ref = src_ref ? src_ref : dst;

    int32_t r = i32_clamp(radius, 1, 256);
    int32_t r_out = r + (r >= 8 ? (r / 4) : 2);
    double r_out_d = (double)r_out;
    double r_out2 = r_out_d * r_out_d;
    double r_d = (double)r;
    double r2 = r_d * r_d;
    double hard = (double)i32_clamp(hardness, 0, 1000) / 1000.0;
    double inner_r = r_d * hard * 0.85;
    double feather = r_d - inner_r;
    double flow_norm = (double)i32_clamp(flow, 1, 255) / 255.0;

    int32_t x0 = cx - r; if (x0 < 0) x0 = 0;
    int32_t y0 = cy - r; if (y0 < 0) y0 = 0;
    int32_t x1 = cx + r; if (x1 >= w) x1 = w - 1;
    int32_t y1 = cy + r; if (y1 >= h) y1 = h - 1;
    if (x1 < x0 || y1 < y0) return;

    double ux[16];
    double uy[16];
    for (int k = 0; k < 16; ++k) {
        double ang = (double)k * (6.283185307179586 / 16.0);
        ux[k] = cos(ang);
        uy[k] = sin(ang);
    }

    for (int32_t py = y0; py <= y1; ++py) {
        double dy = (double)(py - cy);
        double dy2 = dy * dy;
        size_t row = (size_t)py * (size_t)w;
        for (int32_t px = x0; px <= x1; ++px) {
            double dx = (double)(px - cx);
            double d2 = dx * dx + dy2;
            if (d2 > r2) continue;

            size_t idx = row + (size_t)px;
            uint32_t dp = dst[idx];
            uint32_t da = (dp >> 24) & 0xFFu;
            if (preserve_alpha && da == 0u) continue;

            double cov = 1.0;
            if (feather > 0.001) {
                double dist = sqrt(d2);
                if (dist > inner_r) {
                    double t = (dist - inner_r) / feather;
                    if (t >= 1.0) continue;
                    cov = 1.0 - (t * t * (3.0 - 2.0 * t));
                }
            }
            cov *= flow_norm;
            if (sel_mask) {
                uint32_t sv = (uint32_t)sel_mask[idx];
                if (sv == 0u) continue;
                cov *= (double)sv / 255.0;
            }
            if (cov <= 0.001) continue;

            double c = d2 - r_out2;
            double sum_w = 0.0;
            double sum_r = 0.0;
            double sum_g = 0.0;
            double sum_b = 0.0;
            double sum_a = 0.0;
            for (int k = 0; k < 16; ++k) {
                double b = dx * ux[k] + dy * uy[k];
                double disc = b * b - c;
                if (disc <= 0.0) continue;
                double t = -b + sqrt(disc);
                int32_t sx = (int32_t)((double)px + t * ux[k] + 0.5);
                int32_t sy = (int32_t)((double)py + t * uy[k] + 0.5);
                if (sx < 0 || sx >= w || sy < 0 || sy >= h) continue;
                uint32_t sp = ref[(size_t)sy * (size_t)w + (size_t)sx];
                uint32_t sa = (sp >> 24) & 0xFFu;
                double w_ray = 1.0 / (t * t + 1.0);
                sum_w += w_ray;
                sum_a += w_ray * (double)sa;
                sum_r += w_ray * (double)((sp >> 16) & 0xFFu) * (double)sa / 255.0;
                sum_g += w_ray * (double)((sp >> 8) & 0xFFu) * (double)sa / 255.0;
                sum_b += w_ray * (double)(sp & 0xFFu) * (double)sa / 255.0;
            }
            if (sum_w <= 1e-9) continue;

            double heal_a = sum_a / sum_w;
            uint32_t hr = 0u, hg = 0u, hb = 0u;
            if (heal_a > 0.5) {
                double inv_ha = 255.0 / heal_a;
                hr = u32_clamp((int32_t)((sum_r / sum_w) * inv_ha + 0.5));
                hg = u32_clamp((int32_t)((sum_g / sum_w) * inv_ha + 0.5));
                hb = u32_clamp((int32_t)((sum_b / sum_w) * inv_ha + 0.5));
            }
            uint32_t ha = preserve_alpha ? da : u32_clamp((int32_t)(heal_a + 0.5));
            if (cov >= 0.999) {
                dst[idx] = (ha << 24) | (hr << 16) | (hg << 8) | hb;
            } else {
                uint32_t dr = (dp >> 16) & 0xFFu;
                uint32_t dg = (dp >> 8) & 0xFFu;
                uint32_t db = dp & 0xFFu;
                uint32_t out_r = u32_clamp((int32_t)((double)dr + ((double)hr - (double)dr) * cov + 0.5));
                uint32_t out_g = u32_clamp((int32_t)((double)dg + ((double)hg - (double)dg) * cov + 0.5));
                uint32_t out_b = u32_clamp((int32_t)((double)db + ((double)hb - (double)db) * cov + 0.5));
                uint32_t out_a = preserve_alpha ? da : u32_clamp((int32_t)((double)da + ((double)ha - (double)da) * cov + 0.5));
                dst[idx] = (out_a << 24) | (out_r << 16) | (out_g << 8) | out_b;
            }
        }
    }
}

static void box_blur_u8_zero_pad(uint8_t* buf, uint8_t* tmp, int32_t w, int32_t h, int32_t r) {
    if (r <= 0 || w <= 0 || h <= 0) return;
    int32_t ksize = r * 2 + 1;
    for (int32_t pass = 0; pass < 2; ++pass) {
        for (int32_t y = 0; y < h; ++y) {
            size_t row = (size_t)y * (size_t)w;
            int32_t sum = 0;
            for (int32_t k = 0; k <= r; ++k) {
                if (k < w) sum += (int32_t)buf[row + (size_t)k];
            }
            for (int32_t x = 0; x < w; ++x) {
                tmp[row + (size_t)x] = (uint8_t)((sum + r) / ksize);
                int32_t rem_x = x - r;
                int32_t add_x = x + r + 1;
                if (rem_x >= 0) sum -= (int32_t)buf[row + (size_t)rem_x];
                if (add_x < w) sum += (int32_t)buf[row + (size_t)add_x];
            }
        }
        for (int32_t x = 0; x < w; ++x) {
            int32_t sum = 0;
            for (int32_t k = 0; k <= r; ++k) {
                if (k < h) sum += (int32_t)tmp[(size_t)k * (size_t)w + (size_t)x];
            }
            for (int32_t y = 0; y < h; ++y) {
                buf[(size_t)y * (size_t)w + (size_t)x] = (uint8_t)((sum + r) / ksize);
                int32_t rem_y = y - r;
                int32_t add_y = y + r + 1;
                if (rem_y >= 0) sum -= (int32_t)tmp[(size_t)rem_y * (size_t)w + (size_t)x];
                if (add_y < h) sum += (int32_t)tmp[(size_t)add_y * (size_t)w + (size_t)x];
            }
        }
    }
}

ZANPS_API int32_t zanps_render_layer_fx(
    const uint32_t* layer_argb,
    const uint8_t* layer_mask,
    int32_t w,
    int32_t h,
    int32_t shadow_en,
    uint32_t shadow_color,
    int32_t shadow_op_255,
    int32_t off_x,
    int32_t off_y,
    int32_t shadow_blur,
    int32_t stroke_en,
    uint32_t stroke_color,
    int32_t stroke_size,
    int32_t stroke_op_255,
    uint32_t* out_shadow_argb,
    uint32_t* out_stroke_argb)
{
    if (!layer_argb || w <= 0 || h <= 0) return -1;
    size_t n = (size_t)w * (size_t)h;
    uint8_t* eff_a = (uint8_t*)malloc(n);
    if (!eff_a) return -1;

    for (size_t i = 0; i < n; ++i) {
        uint32_t a = (layer_argb[i] >> 24) & 0xFFu;
        if (layer_mask) a = div255(a * (uint32_t)layer_mask[i]);
        eff_a[i] = (uint8_t)a;
    }

    if (shadow_en && out_shadow_argb) {
        int32_t op = i32_clamp(shadow_op_255, 0, 255);
        int32_t blur_r = i32_clamp(shadow_blur, 0, 48);
        uint32_t sh_rgb = shadow_color & 0x00FFFFFFu;
        uint8_t* sh_a = (uint8_t*)malloc(n);
        uint8_t* tmp = (uint8_t*)malloc(n);
        if (!sh_a || !tmp) {
            free(sh_a);
            free(tmp);
            free(eff_a);
            return -1;
        }
        memset(sh_a, 0, n);
        for (int32_t y = 0; y < h; ++y) {
            int32_t sy = y - off_y;
            if (sy < 0 || sy >= h) continue;
            size_t drow = (size_t)y * (size_t)w;
            size_t srow = (size_t)sy * (size_t)w;
            for (int32_t x = 0; x < w; ++x) {
                int32_t sx = x - off_x;
                if (sx >= 0 && sx < w) {
                    sh_a[drow + (size_t)x] = eff_a[srow + (size_t)sx];
                }
            }
        }
        if (blur_r > 0) {
            box_blur_u8_zero_pad(sh_a, tmp, w, h, blur_r);
        }
        for (size_t i = 0; i < n; ++i) {
            uint32_t a = div255((uint32_t)sh_a[i] * (uint32_t)op);
            out_shadow_argb[i] = a > 0u ? ((a << 24) | sh_rgb) : 0u;
        }
        free(sh_a);
        free(tmp);
    }

    if (stroke_en && out_stroke_argb) {
        int32_t op = i32_clamp(stroke_op_255, 0, 255);
        int32_t sz = i32_clamp(stroke_size, 1, 24);
        int32_t limit = sz * 3;
        const int32_t inf = 1000000;
        uint32_t st_rgb = stroke_color & 0x00FFFFFFu;
        int32_t* dist = (int32_t*)malloc(n * sizeof(int32_t));
        if (!dist) {
            free(eff_a);
            return -1;
        }
        for (size_t i = 0; i < n; ++i) {
            dist[i] = (eff_a[i] >= 128u) ? 0 : inf;
        }
        /* Chamfer 3-4 forward pass */
        for (int32_t y = 0; y < h; ++y) {
            size_t row = (size_t)y * (size_t)w;
            for (int32_t x = 0; x < w; ++x) {
                int32_t d = dist[row + (size_t)x];
                if (d == 0) continue;
                if (x > 0) {
                    int32_t v = dist[row + (size_t)(x - 1)] + 3;
                    if (v < d) d = v;
                }
                if (y > 0) {
                    size_t prow = (size_t)(y - 1) * (size_t)w;
                    int32_t v = dist[prow + (size_t)x] + 3;
                    if (v < d) d = v;
                    if (x > 0) {
                        int32_t vd = dist[prow + (size_t)(x - 1)] + 4;
                        if (vd < d) d = vd;
                    }
                    if (x + 1 < w) {
                        int32_t vd = dist[prow + (size_t)(x + 1)] + 4;
                        if (vd < d) d = vd;
                    }
                }
                dist[row + (size_t)x] = d;
            }
        }
        /* Chamfer 3-4 backward pass */
        for (int32_t y = h - 1; y >= 0; --y) {
            size_t row = (size_t)y * (size_t)w;
            for (int32_t x = w - 1; x >= 0; --x) {
                int32_t d = dist[row + (size_t)x];
                if (d == 0) continue;
                if (x + 1 < w) {
                    int32_t v = dist[row + (size_t)(x + 1)] + 3;
                    if (v < d) d = v;
                }
                if (y + 1 < h) {
                    size_t nrow = (size_t)(y + 1) * (size_t)w;
                    int32_t v = dist[nrow + (size_t)x] + 3;
                    if (v < d) d = v;
                    if (x + 1 < w) {
                        int32_t vd = dist[nrow + (size_t)(x + 1)] + 4;
                        if (vd < d) d = vd;
                    }
                    if (x > 0) {
                        int32_t vd = dist[nrow + (size_t)(x - 1)] + 4;
                        if (vd < d) d = vd;
                    }
                }
                dist[row + (size_t)x] = d;
            }
        }
        for (size_t i = 0; i < n; ++i) {
            int32_t d = dist[i];
            uint32_t cov = 0u;
            if (d <= limit) {
                cov = 255u;
            } else if (d < limit + 3) {
                cov = (uint32_t)((limit + 3 - d) * 255 / 3);
            }
            if (cov > 0u) {
                uint32_t out_mask = 255u - (uint32_t)eff_a[i];
                uint32_t a = div255(div255(cov * out_mask) * (uint32_t)op);
                out_stroke_argb[i] = a > 0u ? ((a << 24) | st_rgb) : 0u;
            } else {
                out_stroke_argb[i] = 0u;
            }
        }
        free(dist);
    }

    free(eff_a);
    return 0;
}

ZANPS_API void zanps_dodge_burn_dab(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t cx,
    int32_t cy,
    int32_t radius,
    int32_t hardness,
    int32_t exposure_255,
    int32_t mode,
    const uint8_t* sel_mask,
    int32_t preserve_alpha)
{
    if (!pixels || w <= 0 || h <= 0 || radius <= 0) return;
    int32_t r = i32_clamp(radius, 1, 256);
    double r_d = (double)r;
    double r2 = r_d * r_d;
    double hard = (double)i32_clamp(hardness, 0, 1000) / 1000.0;
    double inner_r = r_d * hard * 0.85;
    double feather = r_d - inner_r;
    double exp_norm = (double)i32_clamp(exposure_255, 1, 255) / 255.0;

    int32_t x0 = cx - r; if (x0 < 0) x0 = 0;
    int32_t y0 = cy - r; if (y0 < 0) y0 = 0;
    int32_t x1 = cx + r; if (x1 >= w) x1 = w - 1;
    int32_t y1 = cy + r; if (y1 >= h) y1 = h - 1;
    if (x1 < x0 || y1 < y0) return;

    (void)preserve_alpha;
    for (int32_t py = y0; py <= y1; ++py) {
        double dy = (double)(py - cy);
        double dy2 = dy * dy;
        size_t row = (size_t)py * (size_t)w;
        for (int32_t px = x0; px <= x1; ++px) {
            double dx = (double)(px - cx);
            double d2 = dx * dx + dy2;
            if (d2 >= r2) continue;

            size_t idx = row + (size_t)px;
            uint32_t p = pixels[idx];
            uint32_t a = (p >> 24) & 0xFFu;
            if (a == 0u) continue;

            double cov = 1.0;
            if (feather > 0.001) {
                double dist = sqrt(d2);
                if (dist > inner_r) {
                    double t = (dist - inner_r) / feather;
                    if (t >= 1.0) continue;
                    cov = 1.0 - (t * t * (3.0 - 2.0 * t));
                }
            }
            cov *= exp_norm * 0.55;
            if (sel_mask) {
                uint32_t sv = (uint32_t)sel_mask[idx];
                if (sv == 0u) continue;
                cov *= (double)sv / 255.0;
            }
            if (cov <= 0.001) continue;

            double rf = (double)((p >> 16) & 0xFFu);
            double gf = (double)((p >> 8) & 0xFFu);
            double bf = (double)(p & 0xFFu);
            if (mode == 0) {
                rf += (255.0 - rf) * cov * (0.35 + 0.65 * (rf / 255.0));
                gf += (255.0 - gf) * cov * (0.35 + 0.65 * (gf / 255.0));
                bf += (255.0 - bf) * cov * (0.35 + 0.65 * (bf / 255.0));
            } else {
                rf -= rf * cov * (0.35 + 0.65 * (1.0 - rf / 255.0));
                gf -= gf * cov * (0.35 + 0.65 * (1.0 - gf / 255.0));
                bf -= bf * cov * (0.35 + 0.65 * (1.0 - bf / 255.0));
            }
            uint32_t nr = u32_clamp((int32_t)(rf + 0.5));
            uint32_t ng = u32_clamp((int32_t)(gf + 0.5));
            uint32_t nb = u32_clamp((int32_t)(bf + 0.5));
            pixels[idx] = (a << 24) | (nr << 16) | (ng << 8) | nb;
        }
    }
}

ZANPS_API void zanps_blend_adjustment(
    uint32_t* dst,
    const uint32_t* adj,
    int32_t w,
    int32_t h,
    int32_t mode,
    int32_t opacity,
    const uint8_t* mask)
{
    if (!dst || !adj || w <= 0 || h <= 0) return;
    uint32_t op = (uint32_t)i32_clamp(opacity, 0, 255);
    if (op == 0u) return;

    size_t count = (size_t)w * (size_t)h;
    for (size_t i = 0; i < count; ++i) {
        uint32_t d = dst[i];
        uint32_t da = (d >> 24) & 0xFFu;
        if (da == 0u) continue;

        uint32_t cov = op;
        if (mask) {
            uint32_t m = mask[i];
            if (m == 0u) continue;
            if (m < 255u) cov = div255(cov * m);
        }
        if (cov == 0u) continue;

        uint32_t a_px = adj[i];
        uint32_t dr = (d >> 16) & 0xFFu;
        uint32_t dg = (d >> 8) & 0xFFu;
        uint32_t db = d & 0xFFu;
        uint32_t sr = (a_px >> 16) & 0xFFu;
        uint32_t sg = (a_px >> 8) & 0xFFu;
        uint32_t sb = a_px & 0xFFu;

        uint32_t br = 0u, bg = 0u, bb = 0u;
        blend_rgb(dr, dg, db, sr, sg, sb, mode, &br, &bg, &bb);

        if (cov == 255u) {
            dst[i] = (da << 24) | (br << 16) | (bg << 8) | bb;
        } else {
            uint32_t inv = 255u - cov;
            uint32_t or_c = (br * cov + dr * inv + 127u) / 255u;
            uint32_t og_c = (bg * cov + dg * inv + 127u) / 255u;
            uint32_t ob_c = (bb * cov + db * inv + 127u) / 255u;
            dst[i] = (da << 24) | (or_c << 16) | (og_c << 8) | ob_c;
        }
    }
}

static inline void sample_patch_bilinear_premul(
    const uint32_t* patch,
    int32_t bx0,
    int32_t by0,
    int32_t bw,
    int32_t bh,
    double sx,
    double sy,
    double* out_pa,
    double* out_pr,
    double* out_pg,
    double* out_pb)
{
    double lx = sx - (double)bx0;
    double ly = sy - (double)by0;
    if (lx < 0.0) lx = 0.0;
    if (ly < 0.0) ly = 0.0;
    if (lx > (double)(bw - 1)) lx = (double)(bw - 1);
    if (ly > (double)(bh - 1)) ly = (double)(bh - 1);

    int32_t ix = (int32_t)lx;
    int32_t iy = (int32_t)ly;
    int32_t ix1 = ix + 1 < bw ? ix + 1 : ix;
    int32_t iy1 = iy + 1 < bh ? iy + 1 : iy;
    double fx = lx - (double)ix;
    double fy = ly - (double)iy;
    double w00 = (1.0 - fx) * (1.0 - fy);
    double w10 = fx * (1.0 - fy);
    double w01 = (1.0 - fx) * fy;
    double w11 = fx * fy;

    uint32_t p00 = patch[(size_t)iy * (size_t)bw + (size_t)ix];
    uint32_t p10 = patch[(size_t)iy * (size_t)bw + (size_t)ix1];
    uint32_t p01 = patch[(size_t)iy1 * (size_t)bw + (size_t)ix];
    uint32_t p11 = patch[(size_t)iy1 * (size_t)bw + (size_t)ix1];

    double a00 = (double)((p00 >> 24) & 0xFFu);
    double a10 = (double)((p10 >> 24) & 0xFFu);
    double a01 = (double)((p01 >> 24) & 0xFFu);
    double a11 = (double)((p11 >> 24) & 0xFFu);

    *out_pa = a00 * w00 + a10 * w10 + a01 * w01 + a11 * w11;
    *out_pr = ((double)((p00 >> 16) & 0xFFu) * a00) * w00
            + ((double)((p10 >> 16) & 0xFFu) * a10) * w10
            + ((double)((p01 >> 16) & 0xFFu) * a01) * w01
            + ((double)((p11 >> 16) & 0xFFu) * a11) * w11;
    *out_pg = ((double)((p00 >> 8) & 0xFFu) * a00) * w00
            + ((double)((p10 >> 8) & 0xFFu) * a10) * w10
            + ((double)((p01 >> 8) & 0xFFu) * a01) * w01
            + ((double)((p11 >> 8) & 0xFFu) * a11) * w11;
    *out_pb = ((double)(p00 & 0xFFu) * a00) * w00
            + ((double)(p10 & 0xFFu) * a10) * w10
            + ((double)(p01 & 0xFFu) * a01) * w01
            + ((double)(p11 & 0xFFu) * a11) * w11;
}

ZANPS_API void zanps_retouch_dab(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t cx,
    int32_t cy,
    int32_t radius,
    int32_t hardness,
    int32_t strength_255,
    int32_t mode,
    int32_t dir_x_q8,
    int32_t dir_y_q8,
    const uint8_t* sel_mask,
    int32_t preserve_alpha)
{
    if (!pixels || w <= 0 || h <= 0 || radius <= 0 || strength_255 <= 0) return;

    int32_t x0 = cx - radius - 1;
    int32_t y0 = cy - radius - 1;
    int32_t x1 = cx + radius + 1;
    int32_t y1 = cy + radius + 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= w) x1 = w - 1;
    if (y1 >= h) y1 = h - 1;
    if (x1 < x0 || y1 < y0) return;

    double push_x = 0.0;
    double push_y = 0.0;
    int32_t pad = 2;
    if (mode == 2) {
        push_x = (double)dir_x_q8 / 256.0;
        push_y = (double)dir_y_q8 / 256.0;
        double p_len = sqrt(push_x * push_x + push_y * push_y);
        double max_push = (double)radius * 0.55;
        if (max_push > 20.0) max_push = 20.0;
        if (max_push < 2.0) max_push = 2.0;
        if (p_len > max_push) {
            double sc = max_push / p_len;
            push_x *= sc;
            push_y *= sc;
        }
        if (p_len < 0.05) return;
        pad = 22;
    }

    int32_t bx0 = x0 - pad; if (bx0 < 0) bx0 = 0;
    int32_t by0 = y0 - pad; if (by0 < 0) by0 = 0;
    int32_t bx1 = x1 + pad; if (bx1 >= w) bx1 = w - 1;
    int32_t by1 = y1 + pad; if (by1 >= h) by1 = h - 1;
    int32_t bw = bx1 - bx0 + 1;
    int32_t bh = by1 - by0 + 1;

    uint32_t* patch = (uint32_t*)malloc((size_t)bw * (size_t)bh * sizeof(uint32_t));
    if (!patch) return;
    for (int32_t py = 0; py < bh; ++py) {
        memcpy(patch + (size_t)py * (size_t)bw,
               pixels + (size_t)(by0 + py) * (size_t)w + (size_t)bx0,
               (size_t)bw * sizeof(uint32_t));
    }

    double r = (double)radius;
    double r2 = r * r;
    double hard = (double)i32_clamp(hardness, 0, 1000) / 1000.0;
    double inner_r = r * hard;
    double feather = r - inner_r;
    double str_norm = (double)i32_clamp(strength_255, 1, 255) / 255.0;

    static const int32_t k5[5][5] = {
        {1,  4,  7,  4, 1},
        {4, 16, 26, 16, 4},
        {7, 26, 41, 26, 7},
        {4, 16, 26, 16, 4},
        {1,  4,  7,  4, 1}
    };

    for (int32_t py = y0; py <= y1; ++py) {
        double dy = (double)(py - cy);
        double dy2 = dy * dy;
        size_t row = (size_t)py * (size_t)w;
        for (int32_t px = x0; px <= x1; ++px) {
            double dx = (double)(px - cx);
            double d2 = dx * dx + dy2;
            if (d2 >= r2) continue;

            double cov = 1.0;
            if (feather > 0.001) {
                double dist = sqrt(d2);
                if (dist > inner_r) {
                    double t = (dist - inner_r) / feather;
                    if (t >= 1.0) continue;
                    cov = 1.0 - (t * t * (3.0 - 2.0 * t));
                }
            }
            cov *= str_norm;

            size_t idx = row + (size_t)px;
            if (sel_mask) {
                uint32_t sv = (uint32_t)sel_mask[idx];
                if (sv == 0u) continue;
                cov *= (double)sv / 255.0;
            }
            if (cov <= 0.001) continue;

            uint32_t cur = patch[(size_t)(py - by0) * (size_t)bw + (size_t)(px - bx0)];
            uint32_t ca = (cur >> 24) & 0xFFu;
            if (preserve_alpha && ca == 0u) continue;

            double cr = (double)((cur >> 16) & 0xFFu);
            double cg = (double)((cur >> 8) & 0xFFu);
            double cb = (double)(cur & 0xFFu);
            double cpa = (double)ca;
            double cpr = cr * cpa;
            double cpg = cg * cpa;
            double cpb = cb * cpa;

            if (mode == 1) {
                /* Local Sharpen (premultiplied 3x3 unsharp boost, preserves alpha) */
                if (ca == 0u) continue;
                double sum_a = 0.0, sum_r = 0.0, sum_g = 0.0, sum_b = 0.0;
                double wsum = 0.0;
                for (int32_t ky = -1; ky <= 1; ++ky) {
                    int32_t sy = py + ky;
                    if (sy < by0) sy = by0;
                    if (sy > by1) sy = by1;
                    for (int32_t kx = -1; kx <= 1; ++kx) {
                        int32_t sx = px + kx;
                        if (sx < bx0) sx = bx0;
                        if (sx > bx1) sx = bx1;
                        uint32_t sp = patch[(size_t)(sy - by0) * (size_t)bw + (size_t)(sx - bx0)];
                        double sa = (double)((sp >> 24) & 0xFFu);
                        double kw = (kx == 0 && ky == 0) ? 4.0 : ((kx == 0 || ky == 0) ? 2.0 : 1.0);
                        sum_a += sa * kw;
                        sum_r += (double)((sp >> 16) & 0xFFu) * sa * kw;
                        sum_g += (double)((sp >> 8) & 0xFFu) * sa * kw;
                        sum_b += (double)(sp & 0xFFu) * sa * kw;
                        wsum += kw;
                    }
                }
                double ba = sum_a / wsum;
                if (ba < 1.0) continue;
                double br = (sum_r / wsum) / ba;
                double bg = (sum_g / wsum) / ba;
                double bb = (sum_b / wsum) / ba;
                double gain = cov * 1.15;
                double dr_s = (cr - br) * gain;
                double dg_s = (cg - bg) * gain;
                double db_s = (cb - bb) * gain;
                if (dr_s > 96.0) dr_s = 96.0; else if (dr_s < -96.0) dr_s = -96.0;
                if (dg_s > 96.0) dg_s = 96.0; else if (dg_s < -96.0) dg_s = -96.0;
                if (db_s > 96.0) db_s = 96.0; else if (db_s < -96.0) db_s = -96.0;
                uint32_t nr = u32_clamp((int32_t)(cr + dr_s + 0.5));
                uint32_t ng = u32_clamp((int32_t)(cg + dg_s + 0.5));
                uint32_t nb = u32_clamp((int32_t)(cb + db_s + 0.5));
                pixels[idx] = (ca << 24) | (nr << 16) | (ng << 8) | nb;
            } else {
                double tpa = 0.0, tpr = 0.0, tpg = 0.0, tpb = 0.0;
                if (mode == 2) {
                    /* Smudge: sample upstream along -push */
                    sample_patch_bilinear_premul(
                        patch, bx0, by0, bw, bh,
                        (double)px - push_x, (double)py - push_y,
                        &tpa, &tpr, &tpg, &tpb);
                } else {
                    /* Blur: 5x5 premultiplied Gaussian */
                    double wsum = 0.0;
                    for (int32_t ky = -2; ky <= 2; ++ky) {
                        int32_t sy = py + ky;
                        if (sy < by0) sy = by0;
                        if (sy > by1) sy = by1;
                        for (int32_t kx = -2; kx <= 2; ++kx) {
                            int32_t sx = px + kx;
                            if (sx < bx0) sx = bx0;
                            if (sx > bx1) sx = bx1;
                            uint32_t sp = patch[(size_t)(sy - by0) * (size_t)bw + (size_t)(sx - bx0)];
                            double sa = (double)((sp >> 24) & 0xFFu);
                            double kw = (double)k5[ky + 2][kx + 2];
                            tpa += sa * kw;
                            tpr += (double)((sp >> 16) & 0xFFu) * sa * kw;
                            tpg += (double)((sp >> 8) & 0xFFu) * sa * kw;
                            tpb += (double)(sp & 0xFFu) * sa * kw;
                            wsum += kw;
                        }
                    }
                    tpa /= wsum;
                    tpr /= wsum;
                    tpg /= wsum;
                    tpb /= wsum;
                }

                double opa = cpa + (tpa - cpa) * cov;
                double opr = cpr + (tpr - cpr) * cov;
                double opg = cpg + (tpg - cpg) * cov;
                double opb = cpb + (tpb - cpb) * cov;
                uint32_t oa = preserve_alpha ? ca : u32_clamp((int32_t)(opa + 0.5));
                if (oa == 0u) {
                    pixels[idx] = 0u;
                } else {
                    double denom = preserve_alpha ? (opa > 0.5 ? opa : cpa) : opa;
                    if (denom < 0.5) denom = 1.0;
                    uint32_t nr = u32_clamp((int32_t)(opr / denom + 0.5));
                    uint32_t ng = u32_clamp((int32_t)(opg / denom + 0.5));
                    uint32_t nb = u32_clamp((int32_t)(opb / denom + 0.5));
                    pixels[idx] = (oa << 24) | (nr << 16) | (ng << 8) | nb;
                }
            }
        }
    }
    free(patch);
}

ZANPS_API int32_t zanps_color_range_mask(
    const uint32_t* pixels,
    int32_t w,
    int32_t h,
    uint32_t target_argb,
    int32_t fuzziness,
    uint8_t* out_mask)
{
    if (!pixels || !out_mask || w <= 0 || h <= 0) return -1;

    double tr = (double)((target_argb >> 16) & 0xFFu);
    double tg = (double)((target_argb >> 8) & 0xFFu);
    double tb = (double)(target_argb & 0xFFu);

    double fuzz = (double)i32_clamp(fuzziness, 1, 220);
    double inner = fuzz * 0.55;
    double outer = fuzz * 1.45;
    double span = outer - inner;
    if (span < 1.0) span = 1.0;

    size_t count = (size_t)w * (size_t)h;
    int32_t selected = 0;
    for (size_t i = 0; i < count; ++i) {
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) {
            out_mask[i] = 0u;
            continue;
        }
        double dr = (double)((p >> 16) & 0xFFu) - tr;
        double dg = (double)((p >> 8) & 0xFFu) - tg;
        double db = (double)(p & 0xFFu) - tb;
        double dist = sqrt((2.0 * dr * dr + 4.0 * dg * dg + 3.0 * db * db) / 9.0);
        uint8_t m = 0u;
        if (dist <= inner) {
            m = 255u;
        } else if (dist < outer) {
            double t = (dist - inner) / span;
            double cov = 1.0 - t * t * (3.0 - 2.0 * t);
            int32_t mv = i32_clamp((int32_t)(cov * 255.0 + 0.5), 0, 255);
            m = (uint8_t)mv;
        }
        out_mask[i] = m;
        if (m > 0u) selected += 1;
    }
    return selected;
}

static inline uint32_t shape_blend_over(uint32_t dst, uint32_t src_argb, double cov) {
    if (cov <= 0.001) return dst;
    double sa_raw = (double)((src_argb >> 24) & 0xFFu) / 255.0;
    double sa = sa_raw * cov;
    if (sa <= 0.001) return dst;
    if (sa >= 0.998) return (255u << 24) | (src_argb & 0x00FFFFFFu);
    double sr = (double)((src_argb >> 16) & 0xFFu);
    double sg = (double)((src_argb >> 8) & 0xFFu);
    double sb = (double)(src_argb & 0xFFu);
    double da = (double)((dst >> 24) & 0xFFu) / 255.0;
    double dr = (double)((dst >> 16) & 0xFFu);
    double dg = (double)((dst >> 8) & 0xFFu);
    double db = (double)(dst & 0xFFu);
    double oa = sa + da * (1.0 - sa);
    if (oa <= 0.0005) return 0u;
    double inv_oa = 1.0 / oa;
    double or_c = (sr * sa + dr * da * (1.0 - sa)) * inv_oa;
    double og_c = (sg * sa + dg * da * (1.0 - sa)) * inv_oa;
    double ob_c = (sb * sa + db * da * (1.0 - sa)) * inv_oa;
    return (u32_clamp((int32_t)(oa * 255.0 + 0.5)) << 24)
         | (u32_clamp((int32_t)(or_c + 0.5)) << 16)
         | (u32_clamp((int32_t)(og_c + 0.5)) << 8)
         | u32_clamp((int32_t)(ob_c + 0.5));
}

ZANPS_API void zanps_draw_shape(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t x0,
    int32_t y0,
    int32_t x1,
    int32_t y1,
    int32_t shape_kind,
    int32_t corner_radius,
    uint32_t fill_argb,
    uint32_t stroke_argb,
    int32_t stroke_width,
    const uint8_t* sel_mask)
{
    if (!pixels || w <= 0 || h <= 0) return;

    int32_t sw = stroke_width > 0 ? i32_clamp(stroke_width, 0, 64) : 0;
    int32_t pad = (sw / 2) + 3;

    int32_t rx0 = x0 < x1 ? x0 : x1;
    int32_t ry0 = y0 < y1 ? y0 : y1;
    int32_t rx1 = x0 > x1 ? x0 : x1;
    int32_t ry1 = y0 > y1 ? y0 : y1;

    int32_t bx0 = rx0 - pad; if (bx0 < 0) bx0 = 0;
    int32_t by0 = ry0 - pad; if (by0 < 0) by0 = 0;
    int32_t bx1 = rx1 + pad; if (bx1 >= w) bx1 = w - 1;
    int32_t by1 = ry1 + pad; if (by1 >= h) by1 = h - 1;
    if (bx1 < bx0 || by1 < by0) return;

    double cx = 0.5 * (double)(rx0 + rx1);
    double cy = 0.5 * (double)(ry0 + ry1);
    double hw = 0.5 * (double)(rx1 - rx0);
    double hh = 0.5 * (double)(ry1 - ry0);
    if (shape_kind != 2 && (hw < 0.5 || hh < 0.5)) return;

    double cr = (double)(corner_radius > 0 ? corner_radius : 0);
    double min_half = hw < hh ? hw : hh;
    if (cr > min_half) cr = min_half;

    double seg_vx = (double)(x1 - x0);
    double seg_vy = (double)(y1 - y0);
    double seg_len2 = seg_vx * seg_vx + seg_vy * seg_vy;
    double line_half_w = sw > 0 ? 0.5 * (double)sw : 1.5;
    uint32_t line_col = ((stroke_argb >> 24) & 0xFFu) > 0u ? stroke_argb : fill_argb;

    int32_t has_fill = ((fill_argb >> 24) & 0xFFu) > 0u;
    int32_t has_stroke = sw > 0 && ((stroke_argb >> 24) & 0xFFu) > 0u;

    for (int32_t py = by0; py <= by1; ++py) {
        size_t row = (size_t)py * (size_t)w;
        double pyf = (double)py + 0.5;
        for (int32_t px = bx0; px <= bx1; ++px) {
            size_t idx = row + (size_t)px;
            double m_cov = 1.0;
            if (sel_mask) {
                uint32_t mv = (uint32_t)sel_mask[idx];
                if (mv == 0u) continue;
                m_cov = (double)mv / 255.0;
            }
            double pxf = (double)px + 0.5;

            if (shape_kind == 2) {
                double t = 0.0;
                if (seg_len2 > 1e-6) {
                    t = ((pxf - (double)x0 - 0.5) * seg_vx + (pyf - (double)y0 - 0.5) * seg_vy) / seg_len2;
                    if (t < 0.0) t = 0.0;
                    if (t > 1.0) t = 1.0;
                }
                double sx = (double)x0 + 0.5 + t * seg_vx;
                double sy = (double)y0 + 0.5 + t * seg_vy;
                double d = sqrt((pxf - sx) * (pxf - sx) + (pyf - sy) * (pyf - sy)) - line_half_w;
                double cov = 0.5 - d;
                if (cov < 0.0) cov = 0.0;
                if (cov > 1.0) cov = 1.0;
                pixels[idx] = shape_blend_over(pixels[idx], line_col, cov * m_cov);
                continue;
            }

            double d = 0.0;
            if (shape_kind == 1) {
                /* Ellipse SDF via implicit gradient normalization */
                double dx = pxf - (cx + 0.5);
                double dy = pyf - (cy + 0.5);
                if (fabs(dx) < 1e-6 && fabs(dy) < 1e-6) {
                    d = -min_half;
                } else {
                    double nx = dx / hw;
                    double ny = dy / hh;
                    double f = nx * nx + ny * ny - 1.0;
                    double gx = 2.0 * dx / (hw * hw);
                    double gy = 2.0 * dy / (hh * hh);
                    double g = sqrt(gx * gx + gy * gy);
                    d = f / (g > 1e-6 ? g : 1e-6);
                }
            } else {
                /* Rounded Rectangle SDF */
                double dx = fabs(pxf - (cx + 0.5)) - (hw - cr);
                double dy = fabs(pyf - (cy + 0.5)) - (hh - cr);
                double ox = dx > 0.0 ? dx : 0.0;
                double oy = dy > 0.0 ? dy : 0.0;
                double inside = dx > dy ? dx : dy;
                if (inside > 0.0) inside = 0.0;
                d = inside + sqrt(ox * ox + oy * oy) - cr;
            }

            uint32_t out_px = pixels[idx];
            if (has_fill) {
                double fcov = 0.5 - d;
                if (fcov < 0.0) fcov = 0.0;
                if (fcov > 1.0) fcov = 1.0;
                out_px = shape_blend_over(out_px, fill_argb, fcov * m_cov);
            }
            if (has_stroke) {
                double ds = fabs(d) - 0.5 * (double)sw;
                double scov = 0.5 - ds;
                if (scov < 0.0) scov = 0.0;
                if (scov > 1.0) scov = 1.0;
                out_px = shape_blend_over(out_px, stroke_argb, scov * m_cov);
            }
            pixels[idx] = out_px;
        }
    }
}

ZANPS_API void zanps_liquify_dab(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t cx,
    int32_t cy,
    int32_t radius,
    int32_t strength_255,
    int32_t mode,
    int32_t dir_x_q8,
    int32_t dir_y_q8,
    const uint8_t* sel_mask,
    int32_t preserve_alpha)
{
    if (!pixels || w <= 0 || h <= 0 || radius <= 0 || strength_255 <= 0) return;

    int32_t x0 = cx - radius; if (x0 < 0) x0 = 0;
    int32_t y0 = cy - radius; if (y0 < 0) y0 = 0;
    int32_t x1 = cx + radius; if (x1 >= w) x1 = w - 1;
    int32_t y1 = cy + radius; if (y1 >= h) y1 = h - 1;
    if (x1 < x0 || y1 < y0) return;

    double str_norm = (double)i32_clamp(strength_255, 1, 255) / 255.0;
    double push_x = 0.0;
    double push_y = 0.0;
    if (mode == 0) {
        push_x = (double)dir_x_q8 / 256.0;
        push_y = (double)dir_y_q8 / 256.0;
        double p_len = sqrt(push_x * push_x + push_y * push_y);
        if (p_len < 0.05) return;
        double max_push = (double)radius * 0.65;
        if (p_len > max_push) {
            double sc = max_push / p_len;
            push_x *= sc;
            push_y *= sc;
        }
        push_x *= str_norm;
        push_y *= str_norm;
    }

    int32_t pad = radius + 4;
    int32_t bx0 = x0 - pad; if (bx0 < 0) bx0 = 0;
    int32_t by0 = y0 - pad; if (by0 < 0) by0 = 0;
    int32_t bx1 = x1 + pad; if (bx1 >= w) bx1 = w - 1;
    int32_t by1 = y1 + pad; if (by1 >= h) by1 = h - 1;
    int32_t bw = bx1 - bx0 + 1;
    int32_t bh = by1 - by0 + 1;

    uint32_t* patch = (uint32_t*)malloc((size_t)bw * (size_t)bh * sizeof(uint32_t));
    if (!patch) return;
    for (int32_t py = 0; py < bh; ++py) {
        memcpy(patch + (size_t)py * (size_t)bw,
               pixels + (size_t)(by0 + py) * (size_t)w + (size_t)bx0,
               (size_t)bw * sizeof(uint32_t));
    }

    double r = (double)radius;
    double r2 = r * r;

    for (int32_t py = y0; py <= y1; ++py) {
        double dy = (double)(py - cy);
        double dy2 = dy * dy;
        size_t row = (size_t)py * (size_t)w;
        for (int32_t px = x0; px <= x1; ++px) {
            double dx = (double)(px - cx);
            double d2 = dx * dx + dy2;
            if (d2 >= r2) continue;

            size_t idx = row + (size_t)px;
            double m_cov = 1.0;
            if (sel_mask) {
                uint32_t mv = (uint32_t)sel_mask[idx];
                if (mv == 0u) continue;
                m_cov = (double)mv / 255.0;
            }

            uint32_t cur = patch[(size_t)(py - by0) * (size_t)bw + (size_t)(px - bx0)];
            uint32_t ca = (cur >> 24) & 0xFFu;
            if (preserve_alpha && ca == 0u) continue;

            double r_norm2 = d2 / r2;
            double f = (1.0 - r_norm2) * (1.0 - r_norm2) * m_cov;

            double sx = (double)px;
            double sy = (double)py;
            if (mode == 0) {
                sx -= push_x * f;
                sy -= push_y * f;
            } else if (mode == 1) {
                double sc = 1.0 - 0.42 * str_norm * f;
                sx = (double)cx + dx * sc;
                sy = (double)cy + dy * sc;
            } else {
                double sc = 1.0 + 0.60 * str_norm * f;
                sx = (double)cx + dx * sc;
                sy = (double)cy + dy * sc;
            }

            double opa = 0.0, opr = 0.0, opg = 0.0, opb = 0.0;
            sample_patch_bilinear_premul(patch, bx0, by0, bw, bh, sx, sy, &opa, &opr, &opg, &opb);
            uint32_t oa = preserve_alpha ? ca : u32_clamp((int32_t)(opa + 0.5));
            if (oa == 0u) {
                pixels[idx] = 0u;
            } else {
                double denom = opa > 0.5 ? opa : (double)ca;
                if (denom < 0.5) denom = 1.0;
                uint32_t nr = u32_clamp((int32_t)(opr / denom + 0.5));
                uint32_t ng = u32_clamp((int32_t)(opg / denom + 0.5));
                uint32_t nb = u32_clamp((int32_t)(opb / denom + 0.5));
                pixels[idx] = (oa << 24) | (nr << 16) | (ng << 8) | nb;
            }
        }
    }
    free(patch);
}

ZANPS_API int32_t zanps_content_aware_fill(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    const uint8_t* sel_mask,
    int32_t preserve_alpha)
{
    if (!pixels || !sel_mask || w <= 0 || h <= 0) return -1;

    int32_t min_x = w, min_y = h, max_x = -1, max_y = -1;
    for (int32_t y = 0; y < h; ++y) {
        size_t row = (size_t)y * (size_t)w;
        for (int32_t x = 0; x < w; ++x) {
            if (sel_mask[row + (size_t)x] > 0u) {
                if (x < min_x) min_x = x;
                if (x > max_x) max_x = x;
                if (y < min_y) min_y = y;
                if (y > max_y) max_y = y;
            }
        }
    }
    if (max_x < min_x || max_y < min_y) return 0;

    int32_t margin = 6;
    int32_t px0 = min_x - margin; if (px0 < 0) px0 = 0;
    int32_t py0 = min_y - margin; if (py0 < 0) py0 = 0;
    int32_t px1 = max_x + margin; if (px1 >= w) px1 = w - 1;
    int32_t py1 = max_y + margin; if (py1 >= h) py1 = h - 1;
    int32_t pw = px1 - px0 + 1;
    int32_t ph = py1 - py0 + 1;
    size_t pcount = (size_t)pw * (size_t)ph;

    uint32_t* work = (uint32_t*)malloc(pcount * sizeof(uint32_t));
    uint8_t* known = (uint8_t*)calloc(pcount, 1);
    int32_t* dist = (int32_t*)malloc(pcount * sizeof(int32_t));
    int32_t* queue = (int32_t*)malloc(pcount * sizeof(int32_t));
    if (!work || !known || !dist || !queue) {
        free(work);
        free(known);
        free(dist);
        free(queue);
        return -1;
    }

    int32_t q_head = 0, q_tail = 0;
    for (int32_t ly = 0; ly < ph; ++ly) {
        int32_t gy = py0 + ly;
        size_t grow = (size_t)gy * (size_t)w;
        size_t lrow = (size_t)ly * (size_t)pw;
        for (int32_t lx = 0; lx < pw; ++lx) {
            int32_t gx = px0 + lx;
            size_t lidx = lrow + (size_t)lx;
            work[lidx] = pixels[grow + (size_t)gx];
            if (sel_mask[grow + (size_t)gx] == 0u) {
                known[lidx] = 1u;
                dist[lidx] = 0;
            } else {
                known[lidx] = 0u;
                dist[lidx] = 0x3FFFFFFF;
            }
        }
    }

    const int32_t dx4[4] = { 1, -1, 0, 0 };
    const int32_t dy4[4] = { 0, 0, 1, -1 };
    for (int32_t ly = 0; ly < ph; ++ly) {
        for (int32_t lx = 0; lx < pw; ++lx) {
            size_t lidx = (size_t)ly * (size_t)pw + (size_t)lx;
            if (known[lidx]) continue;
            int32_t touches_known = 0;
            for (int k = 0; k < 4; ++k) {
                int32_t nx = lx + dx4[k];
                int32_t ny = ly + dy4[k];
                if (nx >= 0 && nx < pw && ny >= 0 && ny < ph) {
                    if (known[(size_t)ny * (size_t)pw + (size_t)nx]) {
                        touches_known = 1;
                        break;
                    }
                }
            }
            if (touches_known) {
                dist[lidx] = 1;
                queue[q_tail++] = (int32_t)lidx;
            }
        }
    }

    if (q_tail == 0) {
        free(work);
        free(known);
        free(dist);
        free(queue);
        return 0;
    }

    while (q_head < q_tail) {
        int32_t cur = queue[q_head++];
        int32_t cx = cur % pw;
        int32_t cy = cur / pw;
        int32_t nd = dist[cur] + 1;
        for (int k = 0; k < 4; ++k) {
            int32_t nx = cx + dx4[k];
            int32_t ny = cy + dy4[k];
            if (nx < 0 || nx >= pw || ny < 0 || ny >= ph) continue;
            size_t nidx = (size_t)ny * (size_t)pw + (size_t)nx;
            if (!known[nidx] && dist[nidx] > nd) {
                dist[nidx] = nd;
                queue[q_tail++] = (int32_t)nidx;
            }
        }
    }

    for (int32_t qi = 0; qi < q_tail; ++qi) {
        int32_t cur = queue[qi];
        int32_t lx = cur % pw;
        int32_t ly = cur / pw;
        int32_t cur_d = dist[cur];

        int32_t d_xm = (lx > 0 && known[cur - 1]) ? dist[cur - 1] : cur_d;
        int32_t d_xp = (lx + 1 < pw && known[cur + 1]) ? dist[cur + 1] : cur_d;
        int32_t d_ym = (ly > 0 && known[cur - pw]) ? dist[cur - pw] : cur_d;
        int32_t d_yp = (ly + 1 < ph && known[cur + pw]) ? dist[cur + pw] : cur_d;
        double gtx = 0.5 * (double)(d_xp - d_xm);
        double gty = 0.5 * (double)(d_yp - d_ym);
        double gt_len = sqrt(gtx * gtx + gty * gty);
        if (gt_len > 1e-6) {
            gtx /= gt_len;
            gty /= gt_len;
        }

        double sum_w = 0.0, sum_a = 0.0, sum_r = 0.0, sum_g = 0.0, sum_b = 0.0;
        const int32_t r_win = 4;
        int32_t wy0 = ly - r_win; if (wy0 < 0) wy0 = 0;
        int32_t wy1 = ly + r_win; if (wy1 >= ph) wy1 = ph - 1;
        int32_t wx0 = lx - r_win; if (wx0 < 0) wx0 = 0;
        int32_t wx1 = lx + r_win; if (wx1 >= pw) wx1 = pw - 1;

        for (int32_t qy = wy0; qy <= wy1; ++qy) {
            for (int32_t qx = wx0; qx <= wx1; ++qx) {
                size_t qidx = (size_t)qy * (size_t)pw + (size_t)qx;
                if (!known[qidx]) continue;
                int32_t rx = lx - qx;
                int32_t ry = ly - qy;
                double d2 = (double)(rx * rx + ry * ry);
                if (d2 < 0.5 || d2 > (double)(r_win * r_win + 1)) continue;

                double len = sqrt(d2);
                double dir_w = gt_len > 1e-6 ? fabs(((double)rx * gtx + (double)ry * gty) / len) : 0.7;
                if (dir_w < 0.05) dir_w = 0.05;
                double dst_w = 1.0 / (d2 * len);
                double lev_w = 1.0 / (1.0 + fabs((double)(dist[qidx] - cur_d)));
                double w_tot = dir_w * dst_w * lev_w;

                uint32_t qp = work[qidx];
                double qa = (double)((qp >> 24) & 0xFFu);
                double qr = (double)((qp >> 16) & 0xFFu);
                double qg = (double)((qp >> 8) & 0xFFu);
                double qb = (double)(qp & 0xFFu);

                double ix_r = 0.0, iy_r = 0.0, ix_g = 0.0, iy_g = 0.0, ix_b = 0.0, iy_b = 0.0;
                if (qx > 0 && qx + 1 < pw && known[qidx - 1] && known[qidx + 1]) {
                    uint32_t pl = work[qidx - 1], pr = work[qidx + 1];
                    ix_r = 0.25 * ((double)((pr >> 16) & 0xFFu) - (double)((pl >> 16) & 0xFFu));
                    ix_g = 0.25 * ((double)((pr >> 8) & 0xFFu) - (double)((pl >> 8) & 0xFFu));
                    ix_b = 0.25 * ((double)(pr & 0xFFu) - (double)(pl & 0xFFu));
                }
                if (qy > 0 && qy + 1 < ph && known[qidx - pw] && known[qidx + pw]) {
                    uint32_t pu = work[qidx - pw], pd = work[qidx + pw];
                    iy_r = 0.25 * ((double)((pd >> 16) & 0xFFu) - (double)((pu >> 16) & 0xFFu));
                    iy_g = 0.25 * ((double)((pd >> 8) & 0xFFu) - (double)((pu >> 8) & 0xFFu));
                    iy_b = 0.25 * ((double)(pd & 0xFFu) - (double)(pu & 0xFFu));
                }
                double er = qr + ix_r * (double)rx + iy_r * (double)ry;
                double eg = qg + ix_g * (double)rx + iy_g * (double)ry;
                double eb = qb + ix_b * (double)rx + iy_b * (double)ry;
                if (er < 0.0) er = 0.0;
                if (er > 255.0) er = 255.0;
                if (eg < 0.0) eg = 0.0;
                if (eg > 255.0) eg = 255.0;
                if (eb < 0.0) eb = 0.0;
                if (eb > 255.0) eb = 255.0;

                double af = qa / 255.0;
                sum_w += w_tot;
                sum_a += w_tot * qa;
                sum_r += w_tot * er * af;
                sum_g += w_tot * eg * af;
                sum_b += w_tot * eb * af;
            }
        }

        if (sum_w > 1e-12) {
            double oa = sum_a / sum_w;
            uint32_t fa = u32_clamp((int32_t)(oa + 0.5));
            uint32_t fr = 0u, fg = 0u, fb = 0u;
            if (oa > 0.5) {
                double inv_a = 255.0 / oa;
                fr = u32_clamp((int32_t)((sum_r / sum_w) * inv_a + 0.5));
                fg = u32_clamp((int32_t)((sum_g / sum_w) * inv_a + 0.5));
                fb = u32_clamp((int32_t)((sum_b / sum_w) * inv_a + 0.5));
            }
            work[cur] = (fa << 24) | (fr << 16) | (fg << 8) | fb;
        }
        known[cur] = 1u;
    }

    int32_t filled_cnt = 0;
    for (int32_t ly = 0; ly < ph; ++ly) {
        int32_t gy = py0 + ly;
        size_t grow = (size_t)gy * (size_t)w;
        size_t lrow = (size_t)ly * (size_t)pw;
        for (int32_t lx = 0; lx < pw; ++lx) {
            int32_t gx = px0 + lx;
            size_t gidx = grow + (size_t)gx;
            uint32_t mv = (uint32_t)sel_mask[gidx];
            if (mv == 0u) continue;
            uint32_t orig = pixels[gidx];
            uint32_t oa = (orig >> 24) & 0xFFu;
            if (preserve_alpha && oa == 0u) continue;
            uint32_t fillp = work[lrow + (size_t)lx];
            if (preserve_alpha) {
                fillp = (oa << 24) | (fillp & 0x00FFFFFFu);
            }
            if (mv >= 255u) {
                pixels[gidx] = fillp;
            } else {
                uint32_t or_ = (orig >> 16) & 0xFFu, og = (orig >> 8) & 0xFFu, ob = orig & 0xFFu;
                uint32_t fa = (fillp >> 24) & 0xFFu, fr = (fillp >> 16) & 0xFFu, fg = (fillp >> 8) & 0xFFu, fb = fillp & 0xFFu;
                uint32_t na = oa + (uint32_t)((int32_t)(fa - oa) * (int32_t)mv / 255);
                uint32_t nr = or_ + (uint32_t)((int32_t)(fr - or_) * (int32_t)mv / 255);
                uint32_t ng = og + (uint32_t)((int32_t)(fg - og) * (int32_t)mv / 255);
                uint32_t nb = ob + (uint32_t)((int32_t)(fb - ob) * (int32_t)mv / 255);
                pixels[gidx] = (na << 24) | (nr << 16) | (ng << 8) | nb;
            }
            filled_cnt++;
        }
    }

    free(work);
    free(known);
    free(dist);
    free(queue);
    return filled_cnt;
}

ZANPS_API int32_t zanps_motion_blur(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t angle_deg,
    int32_t distance_px,
    const uint8_t* sel_mask)
{
    if (!pixels || w <= 0 || h <= 0) return -1;
    int32_t dist = i32_clamp(distance_px, 1, 64);
    if (dist <= 1) return 0;

    size_t count = (size_t)w * (size_t)h;
    uint32_t* src = (uint32_t*)malloc(count * sizeof(uint32_t));
    if (!src) return -1;
    memcpy(src, pixels, count * sizeof(uint32_t));

    double rad = (double)angle_deg * (3.14159265358979323846 / 180.0);
    double ux = cos(rad);
    double uy = sin(rad);
    double half = 0.5 * (double)dist;
    int32_t samples = dist;

    for (int32_t py = 0; py < h; ++py) {
        size_t row = (size_t)py * (size_t)w;
        for (int32_t px = 0; px < w; ++px) {
            size_t idx = row + (size_t)px;
            uint32_t mv = sel_mask ? (uint32_t)sel_mask[idx] : 255u;
            if (mv == 0u) continue;

            double sum_w = 0.0, sum_a = 0.0, sum_r = 0.0, sum_g = 0.0, sum_b = 0.0;
            for (int32_t s = 0; s <= samples; ++s) {
                double t = -half + (double)s;
                double wt = 1.0 - fabs(t) / (half + 0.75);
                if (wt < 0.1) wt = 0.1;
                double sx = (double)px + t * ux;
                double sy = (double)py + t * uy;
                double pa = 0.0, pr = 0.0, pg = 0.0, pb = 0.0;
                sample_patch_bilinear_premul(src, 0, 0, w, h, sx, sy, &pa, &pr, &pg, &pb);
                sum_w += wt;
                sum_a += wt * pa;
                sum_r += wt * pr;
                sum_g += wt * pg;
                sum_b += wt * pb;
            }
            double oa = sum_a / sum_w;
            uint32_t ba = u32_clamp((int32_t)(oa + 0.5));
            uint32_t br = 0u, bg = 0u, bb = 0u;
            if (oa > 0.5) {
                double inv_a = 1.0 / oa;
                br = u32_clamp((int32_t)((sum_r / sum_w) * inv_a + 0.5));
                bg = u32_clamp((int32_t)((sum_g / sum_w) * inv_a + 0.5));
                bb = u32_clamp((int32_t)((sum_b / sum_w) * inv_a + 0.5));
            }
            if (mv >= 255u) {
                pixels[idx] = (ba << 24) | (br << 16) | (bg << 8) | bb;
            } else {
                uint32_t orig = src[idx];
                uint32_t oa0 = (orig >> 24) & 0xFFu, or0 = (orig >> 16) & 0xFFu, og0 = (orig >> 8) & 0xFFu, ob0 = orig & 0xFFu;
                uint32_t na = oa0 + (uint32_t)((int32_t)(ba - oa0) * (int32_t)mv / 255);
                uint32_t nr = or0 + (uint32_t)((int32_t)(br - or0) * (int32_t)mv / 255);
                uint32_t ng = og0 + (uint32_t)((int32_t)(bg - og0) * (int32_t)mv / 255);
                uint32_t nb = ob0 + (uint32_t)((int32_t)(bb - ob0) * (int32_t)mv / 255);
                pixels[idx] = (na << 24) | (nr << 16) | (ng << 8) | nb;
            }
        }
    }

    free(src);
    return 0;
}

ZANPS_API int32_t zanps_high_pass(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t radius,
    const uint8_t* sel_mask)
{
    if (!pixels || w <= 0 || h <= 0) return -1;
    int32_t r = i32_clamp(radius, 1, 64);
    size_t count = (size_t)w * (size_t)h;
    uint32_t* blur = (uint32_t*)malloc(count * sizeof(uint32_t));
    if (!blur) return -1;
    if (zanps_gaussian_blur(blur, pixels, w, h, r) != 0) {
        free(blur);
        return -1;
    }

    for (size_t i = 0; i < count; ++i) {
        uint32_t mv = sel_mask ? (uint32_t)sel_mask[i] : 255u;
        if (mv == 0u) continue;
        uint32_t orig = pixels[i];
        uint32_t bp = blur[i];
        uint32_t oa = (orig >> 24) & 0xFFu;
        int32_t or_ = (int32_t)((orig >> 16) & 0xFFu);
        int32_t og = (int32_t)((orig >> 8) & 0xFFu);
        int32_t ob = (int32_t)(orig & 0xFFu);
        int32_t br = (int32_t)((bp >> 16) & 0xFFu);
        int32_t bg = (int32_t)((bp >> 8) & 0xFFu);
        int32_t bb = (int32_t)(bp & 0xFFu);
        uint32_t hr = u32_clamp(128 + or_ - br);
        uint32_t hg = u32_clamp(128 + og - bg);
        uint32_t hb = u32_clamp(128 + ob - bb);
        if (mv < 255u) {
            hr = (uint32_t)(or_ + ((int32_t)hr - or_) * (int32_t)mv / 255);
            hg = (uint32_t)(og + ((int32_t)hg - og) * (int32_t)mv / 255);
            hb = (uint32_t)(ob + ((int32_t)hb - ob) * (int32_t)mv / 255);
        }
        pixels[i] = (oa << 24) | (hr << 16) | (hg << 8) | hb;
    }

    free(blur);
    return 0;
}

ZANPS_API int32_t zanps_path_rasterize(
    uint32_t* pixels,
    uint8_t* out_mask,
    int32_t w,
    int32_t h,
    const int32_t* ax_q8,
    const int32_t* ay_q8,
    const int32_t* inx_q8,
    const int32_t* iny_q8,
    const int32_t* outx_q8,
    const int32_t* outy_q8,
    int32_t anchor_count,
    int32_t closed,
    int32_t op_mode,
    uint32_t color_argb,
    int32_t stroke_width,
    const uint8_t* sel_mask)
{
    if (w <= 0 || h <= 0 || !ax_q8 || !ay_q8 || anchor_count < 2) return -1;
    if (op_mode == 0 && !out_mask) return -1;
    if ((op_mode == 1 || op_mode == 2) && !pixels) return -1;

    int32_t seg_count = closed ? anchor_count : (anchor_count - 1);
    const int32_t subdiv = 24;
    int32_t max_pts = seg_count * subdiv + 2;
    double* px = (double*)malloc((size_t)max_pts * sizeof(double));
    double* py = (double*)malloc((size_t)max_pts * sizeof(double));
    if (!px || !py) {
        free(px);
        free(py);
        return -1;
    }

    int32_t npts = 0;
    px[npts] = (double)ax_q8[0] / 256.0;
    py[npts] = (double)ay_q8[0] / 256.0;
    npts++;

    for (int32_t s = 0; s < seg_count; ++s) {
        int32_t i0 = s;
        int32_t i1 = (s + 1) % anchor_count;
        double x0 = (double)ax_q8[i0] / 256.0;
        double y0 = (double)ay_q8[i0] / 256.0;
        double x1 = outx_q8 ? ((double)outx_q8[i0] / 256.0) : x0;
        double y1 = outy_q8 ? ((double)outy_q8[i0] / 256.0) : y0;
        double x2 = inx_q8 ? ((double)inx_q8[i1] / 256.0) : ((double)ax_q8[i1] / 256.0);
        double y2 = iny_q8 ? ((double)iny_q8[i1] / 256.0) : ((double)ay_q8[i1] / 256.0);
        double x3 = (double)ax_q8[i1] / 256.0;
        double y3 = (double)ay_q8[i1] / 256.0;

        int32_t is_line = (fabs(x1 - x0) < 1e-4 && fabs(y1 - y0) < 1e-4 && fabs(x2 - x3) < 1e-4 && fabs(y2 - y3) < 1e-4);
        int32_t steps = is_line ? 1 : subdiv;
        for (int32_t k = 1; k <= steps; ++k) {
            double t = (double)k / (double)steps;
            double u = 1.0 - t;
            double b0 = u * u * u;
            double b1 = 3.0 * u * u * t;
            double b2 = 3.0 * u * t * t;
            double b3 = t * t * t;
            px[npts] = b0 * x0 + b1 * x1 + b2 * x2 + b3 * x3;
            py[npts] = b0 * y0 + b1 * y1 + b2 * y2 + b3 * y3;
            npts++;
        }
    }

    /* Compute tight bounding box */
    double min_x = px[0], max_x = px[0], min_y = py[0], max_y = py[0];
    for (int32_t i = 1; i < npts; ++i) {
        if (px[i] < min_x) min_x = px[i];
        if (px[i] > max_x) max_x = px[i];
        if (py[i] < min_y) min_y = py[i];
        if (py[i] > max_y) max_y = py[i];
    }

    int32_t sw = stroke_width > 0 ? i32_clamp(stroke_width, 1, 64) : 2;
    int32_t pad = (op_mode == 2) ? (sw / 2 + 3) : 2;
    int32_t bx0 = (int32_t)floor(min_x) - pad; if (bx0 < 0) bx0 = 0;
    int32_t by0 = (int32_t)floor(min_y) - pad; if (by0 < 0) by0 = 0;
    int32_t bx1 = (int32_t)ceil(max_x) + pad; if (bx1 >= w) bx1 = w - 1;
    int32_t by1 = (int32_t)ceil(max_y) + pad; if (by1 >= h) by1 = h - 1;

    int32_t result_cnt = 0;

    if (op_mode == 0) {
        memset(out_mask, 0, (size_t)w * (size_t)h);
    }

    if (op_mode == 2) {
        /* Analytical capsule-segment SDF anti-aliased stroke */
        double half_w = 0.5 * (double)sw;
        int32_t num_edges = npts - 1;
        for (int32_t iy = by0; iy <= by1; ++iy) {
            double cy = (double)iy + 0.5;
            size_t row = (size_t)iy * (size_t)w;
            for (int32_t ix = bx0; ix <= bx1; ++ix) {
                size_t idx = row + (size_t)ix;
                double m_cov = 1.0;
                if (sel_mask) {
                    uint32_t mv = (uint32_t)sel_mask[idx];
                    if (mv == 0u) continue;
                    m_cov = (double)mv / 255.0;
                }
                double cx = (double)ix + 0.5;
                double min_d2 = 1e18;
                for (int32_t e = 0; e < num_edges; ++e) {
                    double x0 = px[e], y0 = py[e];
                    double vx = px[e + 1] - x0;
                    double vy = py[e + 1] - y0;
                    double len2 = vx * vx + vy * vy;
                    double t = 0.0;
                    if (len2 > 1e-8) {
                        t = ((cx - x0) * vx + (cy - y0) * vy) / len2;
                        if (t < 0.0) t = 0.0;
                        if (t > 1.0) t = 1.0;
                    }
                    double dx = cx - (x0 + t * vx);
                    double dy = cy - (y0 + t * vy);
                    double d2 = dx * dx + dy * dy;
                    if (d2 < min_d2) min_d2 = d2;
                }
                double d = sqrt(min_d2) - half_w;
                double cov = 0.5 - d;
                if (cov <= 0.0) continue;
                if (cov > 1.0) cov = 1.0;
                pixels[idx] = shape_blend_over(pixels[idx], color_argb, cov * m_cov);
                result_cnt++;
            }
        }
    } else {
        /* 4x4 supersampled even-odd polygon fill (16 sub-samples per pixel) */
        int32_t poly_n = closed ? (npts - 1) : npts;
        if (poly_n >= 3 && bx1 >= bx0 && by1 >= by0) {
            int32_t bw = bx1 - bx0 + 1;
            int32_t* xnodes = (int32_t*)malloc((size_t)(poly_n + 2) * sizeof(int32_t));
            uint8_t* row_cov = (uint8_t*)malloc((size_t)bw);
            if (!xnodes || !row_cov) {
                free(xnodes);
                free(row_cov);
                free(px);
                free(py);
                return -1;
            }
            for (int32_t iy = by0; iy <= by1; ++iy) {
                memset(row_cov, 0, (size_t)bw);
                for (int32_t sy = 0; sy < 4; ++sy) {
                    double scan_y = (double)iy + ((double)sy + 0.5) * 0.25;
                    /* Build intersection x positions scaled by 4 sub-pixels */
                    int32_t nn = 0;
                    for (int32_t i = 0; i < poly_n; ++i) {
                        int32_t j = (i + 1) % poly_n;
                        double y0 = py[i], y1 = py[j];
                        if ((y0 <= scan_y && y1 > scan_y) || (y1 <= scan_y && y0 > scan_y)) {
                            double x_hit = px[i] + (scan_y - y0) / (y1 - y0) * (px[j] - px[i]);
                            xnodes[nn++] = (int32_t)floor(x_hit * 4.0 + 0.5);
                        }
                    }
                    /* Insertion sort (small edge count) */
                    for (int32_t a = 1; a < nn; ++a) {
                        int32_t key = xnodes[a];
                        int32_t b = a - 1;
                        while (b >= 0 && xnodes[b] > key) {
                            xnodes[b + 1] = xnodes[b];
                            b--;
                        }
                        xnodes[b + 1] = key;
                    }
                    for (int32_t k = 0; k + 1 < nn; k += 2) {
                        int32_t sx0 = xnodes[k];
                        int32_t sx1 = xnodes[k + 1];
                        int32_t min_sx = bx0 * 4;
                        int32_t max_sx = (bx1 + 1) * 4;
                        if (sx0 < min_sx) sx0 = min_sx;
                        if (sx1 > max_sx) sx1 = max_sx;
                        for (int32_t sx = sx0; sx < sx1; ++sx) {
                            row_cov[(sx >> 2) - bx0]++;
                        }
                    }
                }
                size_t row = (size_t)iy * (size_t)w;
                for (int32_t lx = 0; lx < bw; ++lx) {
                    uint32_t hits = (uint32_t)row_cov[lx];
                    if (hits == 0u) continue;
                    if (hits > 16u) hits = 16u;
                    size_t idx = row + (size_t)(bx0 + lx);
                    if (op_mode == 0) {
                        uint8_t mv = (uint8_t)((hits * 255u + 8u) / 16u);
                        out_mask[idx] = mv;
                        result_cnt++;
                    } else {
                        double m_cov = 1.0;
                        if (sel_mask) {
                            uint32_t mv = (uint32_t)sel_mask[idx];
                            if (mv == 0u) continue;
                            m_cov = (double)mv / 255.0;
                        }
                        double cov = ((double)hits / 16.0) * m_cov;
                        pixels[idx] = shape_blend_over(pixels[idx], color_argb, cov);
                        result_cnt++;
                    }
                }
            }
            free(xnodes);
            free(row_cov);
        }
    }

    free(px);
    free(py);
    return result_cnt;
}

ZANPS_API int32_t zanps_shadows_highlights(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t shadows_pct,
    int32_t highlights_pct,
    int32_t radius,
    const uint8_t* sel_mask)
{
    if (!pixels || w <= 0 || h <= 0) return -1;
    int32_t sh = i32_clamp(shadows_pct, 0, 100);
    int32_t hi = i32_clamp(highlights_pct, 0, 100);
    if (sh == 0 && hi == 0) return 0;

    int32_t rad = i32_clamp(radius > 0 ? radius : 16, 4, 48);
    size_t count = (size_t)w * (size_t)h;
    uint32_t* luma_buf = (uint32_t*)malloc(count * sizeof(uint32_t));
    if (!luma_buf) return -1;

    for (size_t i = 0; i < count; ++i) {
        uint32_t p = pixels[i];
        uint32_t r = (p >> 16) & 0xFFu;
        uint32_t g = (p >> 8) & 0xFFu;
        uint32_t b = p & 0xFFu;
        uint32_t luma = (77u * r + 150u * g + 29u * b) >> 8;
        luma_buf[i] = (255u << 24) | (luma << 16) | (luma << 8) | luma;
    }

    if (zanps_gaussian_blur(luma_buf, luma_buf, w, h, rad) != 0) {
        free(luma_buf);
        return -1;
    }

    double sh_str = (double)sh / 100.0;
    double hi_str = (double)hi / 100.0;

    for (size_t i = 0; i < count; ++i) {
        uint32_t mv = sel_mask ? (uint32_t)sel_mask[i] : 255u;
        if (mv == 0u) continue;
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) continue;

        double r = (double)((p >> 16) & 0xFFu);
        double g = (double)((p >> 8) & 0xFFu);
        double b = (double)(p & 0xFFu);
        double lum = (0.299 * r + 0.587 * g + 0.114 * b) / 255.0;
        double lb = (double)((luma_buf[i] >> 16) & 0xFFu) / 255.0;

        double ws = (1.0 - lb) * (1.0 - lb);
        double wh = lb * lb;

        double new_lum = lum;
        if (sh_str > 0.0) {
            new_lum += sh_str * ws * (1.0 - new_lum) * 0.72;
        }
        if (hi_str > 0.0) {
            new_lum -= hi_str * wh * new_lum * 0.68;
        }
        if (new_lum < 0.0) new_lum = 0.0;
        if (new_lum > 1.0) new_lum = 1.0;

        double nr = r;
        double ng = g;
        double nb = b;
        if (lum > 0.002) {
            double scale = new_lum / lum;
            nr = r * scale;
            ng = g * scale;
            nb = b * scale;
        } else if (new_lum > lum) {
            double add = new_lum * 255.0;
            nr = add;
            ng = add;
            nb = add;
        }
        if (nr > 255.0) nr = 255.0;
        if (ng > 255.0) ng = 255.0;
        if (nb > 255.0) nb = 255.0;

        if (mv < 255u) {
            double m = (double)mv / 255.0;
            nr = r + (nr - r) * m;
            ng = g + (ng - g) * m;
            nb = b + (nb - b) * m;
        }

        pixels[i] = (a << 24)
                  | (u32_clamp((int32_t)(nr + 0.5)) << 16)
                  | (u32_clamp((int32_t)(ng + 0.5)) << 8)
                  | u32_clamp((int32_t)(nb + 0.5));
    }

    free(luma_buf);
    return 0;
}

ZANPS_API void zanps_vibrance(
    uint32_t* pixels,
    int32_t count,
    int32_t vibrance,
    const uint8_t* sel_mask)
{
    if (!pixels || count <= 0) return;
    int32_t vib = i32_clamp(vibrance, -100, 100);
    if (vib == 0) return;
    double v = (double)vib / 100.0;

    for (int32_t i = 0; i < count; ++i) {
        uint32_t mv = sel_mask ? (uint32_t)sel_mask[i] : 255u;
        if (mv == 0u) continue;
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) continue;

        double r = (double)((p >> 16) & 0xFFu);
        double g = (double)((p >> 8) & 0xFFu);
        double b = (double)(p & 0xFFu);

        double max_c = r > g ? (r > b ? r : b) : (g > b ? g : b);
        double min_c = r < g ? (r < b ? r : b) : (g < b ? g : b);
        double sat = (max_c - min_c) / 255.0;
        double avg = (r + g + b) / 3.0;

        double amt;
        if (v > 0.0) {
            amt = v * (1.0 - sat);
            if (r > g && g > b && (r - b) > 12.0) {
                amt *= 0.55; /* Natural skin-tone protection */
            }
        } else {
            amt = v * (0.5 + 0.5 * sat);
        }

        double nr = r + (r - avg) * amt;
        double ng = g + (g - avg) * amt;
        double nb = b + (b - avg) * amt;

        if (mv < 255u) {
            double m = (double)mv / 255.0;
            nr = r + (nr - r) * m;
            ng = g + (ng - g) * m;
            nb = b + (nb - b) * m;
        }

        pixels[i] = (a << 24)
                  | (u32_clamp((int32_t)(nr + 0.5)) << 16)
                  | (u32_clamp((int32_t)(ng + 0.5)) << 8)
                  | u32_clamp((int32_t)(nb + 0.5));
    }
}

ZANPS_API void zanps_posterize(
    uint32_t* pixels,
    int32_t count,
    int32_t levels,
    const uint8_t* sel_mask)
{
    if (!pixels || count <= 0) return;
    int32_t lv = i32_clamp(levels, 2, 32);
    uint8_t lut[256];
    double step_in = (double)(lv - 1) / 255.0;
    double step_out = 255.0 / (double)(lv - 1);
    for (int32_t v = 0; v < 256; ++v) {
        int32_t q = (int32_t)floor((double)v * step_in + 0.5);
        int32_t out_v = i32_clamp((int32_t)floor((double)q * step_out + 0.5), 0, 255);
        lut[v] = (uint8_t)out_v;
    }

    for (int32_t i = 0; i < count; ++i) {
        uint32_t mv = sel_mask ? (uint32_t)sel_mask[i] : 255u;
        if (mv == 0u) continue;
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        uint32_t r = (p >> 16) & 0xFFu;
        uint32_t g = (p >> 8) & 0xFFu;
        uint32_t b = p & 0xFFu;
        uint32_t pr = (uint32_t)lut[r];
        uint32_t pg = (uint32_t)lut[g];
        uint32_t pb = (uint32_t)lut[b];
        if (mv < 255u) {
            pr = r + (uint32_t)(((int32_t)pr - (int32_t)r) * (int32_t)mv / 255);
            pg = g + (uint32_t)(((int32_t)pg - (int32_t)g) * (int32_t)mv / 255);
            pb = b + (uint32_t)(((int32_t)pb - (int32_t)b) * (int32_t)mv / 255);
        }
        pixels[i] = (a << 24) | (pr << 16) | (pg << 8) | pb;
    }
}

ZANPS_API int32_t zanps_radial_blur(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t mode,
    int32_t amount,
    int32_t cx_pct,
    int32_t cy_pct,
    const uint8_t* sel_mask)
{
    if (!pixels || w <= 0 || h <= 0) return -1;
    int32_t amt = i32_clamp(amount, 1, 100);
    int32_t cxp = i32_clamp(cx_pct, 0, 100);
    int32_t cyp = i32_clamp(cy_pct, 0, 100);

    size_t count = (size_t)w * (size_t)h;
    uint32_t* src = (uint32_t*)malloc(count * sizeof(uint32_t));
    if (!src) return -1;
    memcpy(src, pixels, count * sizeof(uint32_t));

    double cx = (double)w * ((double)cxp / 100.0);
    double cy = (double)h * ((double)cyp / 100.0);

    const int32_t samples = 17;
    double cos_t[17];
    double sin_t[17];
    double zoom_t[17];
    double wt_arr[17];

    if (mode == 1) {
        double max_ang = ((double)amt / 100.0) * 0.55;
        for (int32_t s = 0; s < samples; ++s) {
            double u = ((double)s / (double)(samples - 1)) * 2.0 - 1.0;
            double th = u * max_ang;
            cos_t[s] = cos(th);
            sin_t[s] = sin(th);
            double wt = 1.0 - 0.65 * fabs(u);
            wt_arr[s] = wt > 0.15 ? wt : 0.15;
        }
    } else {
        double span = ((double)amt / 100.0) * 0.45;
        for (int32_t s = 0; s < samples; ++s) {
            double u = (double)s / (double)(samples - 1);
            zoom_t[s] = 1.0 - u * span;
            double wt = 1.0 - 0.60 * u;
            wt_arr[s] = wt > 0.15 ? wt : 0.15;
        }
    }

    for (int32_t py = 0; py < h; ++py) {
        double vy = (double)py - cy;
        size_t row = (size_t)py * (size_t)w;
        for (int32_t px = 0; px < w; ++px) {
            size_t idx = row + (size_t)px;
            uint32_t mv = sel_mask ? (uint32_t)sel_mask[idx] : 255u;
            if (mv == 0u) continue;
            double vx = (double)px - cx;

            double sum_w = 0.0, sum_a = 0.0, sum_r = 0.0, sum_g = 0.0, sum_b = 0.0;
            for (int32_t s = 0; s < samples; ++s) {
                double sx, sy;
                if (mode == 1) {
                    sx = cx + vx * cos_t[s] - vy * sin_t[s];
                    sy = cy + vx * sin_t[s] + vy * cos_t[s];
                } else {
                    sx = cx + vx * zoom_t[s];
                    sy = cy + vy * zoom_t[s];
                }
                double pa = 0.0, pr = 0.0, pg = 0.0, pb = 0.0;
                sample_patch_bilinear_premul(src, 0, 0, w, h, sx, sy, &pa, &pr, &pg, &pb);
                double w_s = wt_arr[s];
                sum_w += w_s;
                sum_a += w_s * pa;
                sum_r += w_s * pr;
                sum_g += w_s * pg;
                sum_b += w_s * pb;
            }
            double oa = sum_a / sum_w;
            uint32_t ba = u32_clamp((int32_t)(oa + 0.5));
            uint32_t br = 0u, bg = 0u, bb = 0u;
            if (oa > 0.5) {
                double inv_a = 1.0 / oa;
                br = u32_clamp((int32_t)((sum_r / sum_w) * inv_a + 0.5));
                bg = u32_clamp((int32_t)((sum_g / sum_w) * inv_a + 0.5));
                bb = u32_clamp((int32_t)((sum_b / sum_w) * inv_a + 0.5));
            }
            if (mv >= 255u) {
                pixels[idx] = (ba << 24) | (br << 16) | (bg << 8) | bb;
            } else {
                uint32_t orig = src[idx];
                uint32_t oa0 = (orig >> 24) & 0xFFu, or0 = (orig >> 16) & 0xFFu, og0 = (orig >> 8) & 0xFFu, ob0 = orig & 0xFFu;
                uint32_t na = oa0 + (uint32_t)((int32_t)(ba - oa0) * (int32_t)mv / 255);
                uint32_t nr = or0 + (uint32_t)((int32_t)(br - or0) * (int32_t)mv / 255);
                uint32_t ng = og0 + (uint32_t)((int32_t)(bg - og0) * (int32_t)mv / 255);
                uint32_t nb = ob0 + (uint32_t)((int32_t)(bb - ob0) * (int32_t)mv / 255);
                pixels[idx] = (na << 24) | (nr << 16) | (ng << 8) | nb;
            }
        }
    }

    free(src);
    return 0;
}

ZANPS_API int32_t zanps_emboss(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t angle_deg,
    int32_t height_px,
    int32_t amount_pct,
    const uint8_t* sel_mask)
{
    if (!pixels || w <= 0 || h <= 0) return -1;
    int32_t hp = i32_clamp(height_px, 1, 8);
    int32_t amt = i32_clamp(amount_pct, 20, 300);
    size_t count = (size_t)w * (size_t)h;
    uint32_t* src = (uint32_t*)malloc(count * sizeof(uint32_t));
    if (!src) return -1;
    memcpy(src, pixels, count * sizeof(uint32_t));

    double rad = (double)angle_deg * (3.14159265358979323846 / 180.0);
    double dx = cos(rad) * (double)hp;
    double dy = sin(rad) * (double)hp;
    double gain = (double)amt / 100.0;

    for (int32_t py = 0; py < h; ++py) {
        size_t row = (size_t)py * (size_t)w;
        for (int32_t px = 0; px < w; ++px) {
            size_t idx = row + (size_t)px;
            uint32_t mv = sel_mask ? (uint32_t)sel_mask[idx] : 255u;
            if (mv == 0u) continue;
            uint32_t orig = src[idx];
            uint32_t oa = (orig >> 24) & 0xFFu;
            if (oa == 0u) continue;

            int32_t x1 = i32_clamp((int32_t)floor((double)px + dx + 0.5), 0, w - 1);
            int32_t y1 = i32_clamp((int32_t)floor((double)py + dy + 0.5), 0, h - 1);
            int32_t x0 = i32_clamp((int32_t)floor((double)px - dx + 0.5), 0, w - 1);
            int32_t y0 = i32_clamp((int32_t)floor((double)py - dy + 0.5), 0, h - 1);

            uint32_t p1 = src[(size_t)y1 * (size_t)w + (size_t)x1];
            uint32_t p0 = src[(size_t)y0 * (size_t)w + (size_t)x0];

            int32_t er = 128 + (int32_t)(((double)((int32_t)((p1 >> 16) & 0xFFu) - (int32_t)((p0 >> 16) & 0xFFu))) * gain + 0.5);
            int32_t eg = 128 + (int32_t)(((double)((int32_t)((p1 >> 8) & 0xFFu) - (int32_t)((p0 >> 8) & 0xFFu))) * gain + 0.5);
            int32_t eb = 128 + (int32_t)(((double)((int32_t)(p1 & 0xFFu) - (int32_t)(p0 & 0xFFu))) * gain + 0.5);

            uint32_t fr = u32_clamp(er);
            uint32_t fg = u32_clamp(eg);
            uint32_t fb = u32_clamp(eb);

            if (mv < 255u) {
                uint32_t or_ = (orig >> 16) & 0xFFu, og = (orig >> 8) & 0xFFu, ob = orig & 0xFFu;
                fr = or_ + (uint32_t)(((int32_t)fr - (int32_t)or_) * (int32_t)mv / 255);
                fg = og + (uint32_t)(((int32_t)fg - (int32_t)og) * (int32_t)mv / 255);
                fb = ob + (uint32_t)(((int32_t)fb - (int32_t)ob) * (int32_t)mv / 255);
            }
            pixels[idx] = (oa << 24) | (fr << 16) | (fg << 8) | fb;
        }
    }

    free(src);
    return 0;
}

ZANPS_API int32_t zanps_find_edges(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t strength,
    int32_t invert,
    const uint8_t* sel_mask)
{
    if (!pixels || w <= 0 || h <= 0) return -1;
    int32_t str = i32_clamp(strength, 1, 5);
    size_t count = (size_t)w * (size_t)h;
    uint8_t* luma = (uint8_t*)malloc(count);
    if (!luma) return -1;

    for (size_t i = 0; i < count; ++i) {
        uint32_t p = pixels[i];
        uint32_t r = (p >> 16) & 0xFFu;
        uint32_t g = (p >> 8) & 0xFFu;
        uint32_t b = p & 0xFFu;
        luma[i] = (uint8_t)((77u * r + 150u * g + 29u * b) >> 8);
    }

    double gain = 0.5 * (double)str;
    for (int32_t py = 0; py < h; ++py) {
        int32_t ym = py > 0 ? py - 1 : 0;
        int32_t yp = py + 1 < h ? py + 1 : h - 1;
        size_t r0 = (size_t)ym * (size_t)w;
        size_t r1 = (size_t)py * (size_t)w;
        size_t r2 = (size_t)yp * (size_t)w;
        for (int32_t px = 0; px < w; ++px) {
            size_t idx = r1 + (size_t)px;
            uint32_t mv = sel_mask ? (uint32_t)sel_mask[idx] : 255u;
            if (mv == 0u) continue;
            uint32_t orig = pixels[idx];
            uint32_t oa = (orig >> 24) & 0xFFu;
            if (oa == 0u) continue;

            int32_t xm = px > 0 ? px - 1 : 0;
            int32_t xp = px + 1 < w ? px + 1 : w - 1;

            int32_t l00 = (int32_t)luma[r0 + (size_t)xm];
            int32_t l01 = (int32_t)luma[r0 + (size_t)px];
            int32_t l02 = (int32_t)luma[r0 + (size_t)xp];
            int32_t l10 = (int32_t)luma[r1 + (size_t)xm];
            int32_t l12 = (int32_t)luma[r1 + (size_t)xp];
            int32_t l20 = (int32_t)luma[r2 + (size_t)xm];
            int32_t l21 = (int32_t)luma[r2 + (size_t)px];
            int32_t l22 = (int32_t)luma[r2 + (size_t)xp];

            int32_t gx = -l00 + l02 - 2 * l10 + 2 * l12 - l20 + l22;
            int32_t gy = -l00 - 2 * l01 - l02 + l20 + 2 * l21 + l22;
            double mag = sqrt((double)(gx * gx + gy * gy)) * gain;
            uint32_t m_u8 = u32_clamp((int32_t)(mag + 0.5));
            uint32_t ev = invert ? m_u8 : (255u - m_u8);

            uint32_t fr = ev, fg = ev, fb = ev;
            if (mv < 255u) {
                uint32_t or_ = (orig >> 16) & 0xFFu, og = (orig >> 8) & 0xFFu, ob = orig & 0xFFu;
                fr = or_ + (uint32_t)(((int32_t)ev - (int32_t)or_) * (int32_t)mv / 255);
                fg = og + (uint32_t)(((int32_t)ev - (int32_t)og) * (int32_t)mv / 255);
                fb = ob + (uint32_t)(((int32_t)ev - (int32_t)ob) * (int32_t)mv / 255);
            }
            pixels[idx] = (oa << 24) | (fr << 16) | (fg << 8) | fb;
        }
    }

    free(luma);
    return 0;
}

typedef struct SurfaceBlurCtx {
    uint32_t* pixels;
    const uint32_t* src;
    const uint8_t* sel_mask;
    const float* range_lut;
    const float* spatial;
    int32_t w;
    int32_t h;
    int32_t rad;
    int32_t kdim;
} SurfaceBlurCtx;

static void surface_blur_row_worker(int32_t y_start, int32_t y_end, void* raw_ctx) {
    SurfaceBlurCtx* c = (SurfaceBlurCtx*)raw_ctx;
    uint32_t* pixels = c->pixels;
    const uint32_t* src = c->src;
    const uint8_t* sel_mask = c->sel_mask;
    const float* range_lut = c->range_lut;
    const float* spatial = c->spatial;
    int32_t w = c->w;
    int32_t h = c->h;
    int32_t rad = c->rad;
    int32_t kdim = c->kdim;

    for (int32_t py = y_start; py < y_end; ++py) {
        int32_t y0 = py - rad < 0 ? 0 : py - rad;
        int32_t y1 = py + rad >= h ? h - 1 : py + rad;
        size_t row = (size_t)py * (size_t)w;
        for (int32_t px = 0; px < w; ++px) {
            size_t idx = row + (size_t)px;
            uint32_t mv = sel_mask ? (uint32_t)sel_mask[idx] : 255u;
            if (mv == 0u) continue;
            uint32_t cp = src[idx];
            uint32_t ca = (cp >> 24) & 0xFFu;
            if (ca == 0u) continue;

            int32_t cr = (int32_t)((cp >> 16) & 0xFFu);
            int32_t cg = (int32_t)((cp >> 8) & 0xFFu);
            int32_t cb = (int32_t)(cp & 0xFFu);

            int32_t x0 = px - rad < 0 ? 0 : px - rad;
            int32_t x1 = px + rad >= w ? w - 1 : px + rad;

            double sum_w = 0.0, sum_r = 0.0, sum_g = 0.0, sum_b = 0.0;
            for (int32_t ny = y0; ny <= y1; ++ny) {
                int32_t dy = ny - py;
                int32_t krow = (dy + rad) * kdim;
                size_t nrow = (size_t)ny * (size_t)w;
                for (int32_t nx = x0; nx <= x1; ++nx) {
                    uint32_t np = src[nrow + (size_t)nx];
                    uint32_t na = (np >> 24) & 0xFFu;
                    if (na == 0u) continue;
                    int32_t nr = (int32_t)((np >> 16) & 0xFFu);
                    int32_t ng = (int32_t)((np >> 8) & 0xFFu);
                    int32_t nb = (int32_t)(np & 0xFFu);

                    int32_t dr = nr > cr ? nr - cr : cr - nr;
                    int32_t dg = ng > cg ? ng - cg : cg - ng;
                    int32_t db = nb > cb ? nb - cb : cb - nb;
                    int32_t d_avg = (dr + dg + db + 1) / 3;
                    float rw = range_lut[d_avg < 255 ? d_avg : 255];
                    if (rw <= 0.0001f) continue;

                    float sw = spatial[krow + (nx - px + rad)];
                    double wt = (double)(sw * rw) * ((double)na / 255.0);
                    sum_w += wt;
                    sum_r += wt * (double)nr;
                    sum_g += wt * (double)ng;
                    sum_b += wt * (double)nb;
                }
            }

            if (sum_w > 0.0001) {
                uint32_t fr = u32_clamp((int32_t)(sum_r / sum_w + 0.5));
                uint32_t fg = u32_clamp((int32_t)(sum_g / sum_w + 0.5));
                uint32_t fb = u32_clamp((int32_t)(sum_b / sum_w + 0.5));
                if (mv < 255u) {
                    fr = (uint32_t)cr + (uint32_t)(((int32_t)fr - cr) * (int32_t)mv / 255);
                    fg = (uint32_t)cg + (uint32_t)(((int32_t)fg - cg) * (int32_t)mv / 255);
                    fb = (uint32_t)cb + (uint32_t)(((int32_t)fb - cb) * (int32_t)mv / 255);
                }
                pixels[idx] = (ca << 24) | (fr << 16) | (fg << 8) | fb;
            }
        }
    }
}

ZANPS_API int32_t zanps_surface_blur(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t radius,
    int32_t threshold,
    const uint8_t* sel_mask)
{
    if (!pixels || w <= 0 || h <= 0) return -1;
    int32_t rad = i32_clamp(radius, 1, 12);
    int32_t th = i32_clamp(threshold, 5, 80);

    size_t count = (size_t)w * (size_t)h;
    uint32_t* src = (uint32_t*)malloc(count * sizeof(uint32_t));
    if (!src) return -1;
    memcpy(src, pixels, count * sizeof(uint32_t));

    float range_lut[256];
    double sigma_r = (double)th * 0.85;
    double inv_2sr2 = 1.0 / (2.0 * sigma_r * sigma_r);
    for (int32_t d = 0; d < 256; ++d) {
        if (d > th * 2) {
            range_lut[d] = 0.0f;
        } else {
            range_lut[d] = (float)exp(-((double)(d * d)) * inv_2sr2);
        }
    }

    int32_t kdim = rad * 2 + 1;
    float spatial[25 * 25];
    double sigma_s = (double)rad * 0.55;
    if (sigma_s < 1.0) sigma_s = 1.0;
    double inv_2ss2 = 1.0 / (2.0 * sigma_s * sigma_s);
    for (int32_t dy = -rad; dy <= rad; ++dy) {
        for (int32_t dx = -rad; dx <= rad; ++dx) {
            spatial[(dy + rad) * kdim + (dx + rad)] =
                (float)exp(-((double)(dx * dx + dy * dy)) * inv_2ss2);
        }
    }

    SurfaceBlurCtx sctx = { pixels, src, sel_mask, range_lut, spatial, w, h, rad, kdim };
    zanps_parallel_for(h, 16, surface_blur_row_worker, &sctx);

    free(src);
    return 0;
}

ZANPS_API int32_t zanps_dehaze(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t amount,
    const uint8_t* sel_mask)
{
    if (!pixels || w <= 0 || h <= 0) return -1;
    int32_t amt = i32_clamp(amount, -100, 100);
    if (amt == 0) return 0;

    size_t count = (size_t)w * (size_t)h;
    if (amt < 0) {
        double mist = ((double)(-amt) / 100.0) * 0.65;
        for (size_t i = 0; i < count; ++i) {
            uint32_t mv = sel_mask ? (uint32_t)sel_mask[i] : 255u;
            if (mv == 0u) continue;
            uint32_t p = pixels[i];
            uint32_t a = (p >> 24) & 0xFFu;
            if (a == 0u) continue;
            double m = mist * ((double)mv / 255.0);
            double r = (double)((p >> 16) & 0xFFu);
            double g = (double)((p >> 8) & 0xFFu);
            double b = (double)(p & 0xFFu);
            uint32_t fr = u32_clamp((int32_t)(r + (236.0 - r) * m + 0.5));
            uint32_t fg = u32_clamp((int32_t)(g + (239.0 - g) * m + 0.5));
            uint32_t fb = u32_clamp((int32_t)(b + (244.0 - b) * m + 0.5));
            pixels[i] = (a << 24) | (fr << 16) | (fg << 8) | fb;
        }
        return 0;
    }

    uint32_t* dark_buf = (uint32_t*)malloc(count * sizeof(uint32_t));
    if (!dark_buf) return -1;

    uint32_t best_dark = 0u;
    double air_r = 235.0, air_g = 235.0, air_b = 235.0;
    for (size_t i = 0; i < count; ++i) {
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        uint32_t r = (p >> 16) & 0xFFu;
        uint32_t g = (p >> 8) & 0xFFu;
        uint32_t b = p & 0xFFu;
        uint32_t mn = r < g ? r : g;
        if (b < mn) mn = b;
        dark_buf[i] = (255u << 24) | (mn << 16) | (mn << 8) | mn;
        if (a > 128u && mn > best_dark) {
            best_dark = mn;
            air_r = (double)r;
            air_g = (double)g;
            air_b = (double)b;
        }
    }

    if (air_r < 190.0) air_r = 190.0;
    if (air_g < 190.0) air_g = 190.0;
    if (air_b < 190.0) air_b = 190.0;
    double air_avg = (air_r + air_g + air_b) / 3.0;
    if (air_avg < 180.0) air_avg = 180.0;

    if (zanps_gaussian_blur(dark_buf, dark_buf, w, h, 6) != 0) {
        free(dark_buf);
        return -1;
    }

    double omega = ((double)amt / 100.0) * 0.85;
    for (size_t i = 0; i < count; ++i) {
        uint32_t mv = sel_mask ? (uint32_t)sel_mask[i] : 255u;
        if (mv == 0u) continue;
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) continue;

        double r = (double)((p >> 16) & 0xFFu);
        double g = (double)((p >> 8) & 0xFFu);
        double b = (double)(p & 0xFFu);
        double dv = (double)((dark_buf[i] >> 16) & 0xFFu);

        double t = 1.0 - omega * (dv / air_avg);
        if (t < 0.22) t = 0.22;
        if (t > 1.0) t = 1.0;

        double jr = (r - air_r) / t + air_r;
        double jg = (g - air_g) / t + air_g;
        double jb = (b - air_b) / t + air_b;

        if (jr < 0.0) jr = 0.0;
        if (jg < 0.0) jg = 0.0;
        if (jb < 0.0) jb = 0.0;
        if (jr > 255.0) jr = 255.0;
        if (jg > 255.0) jg = 255.0;
        if (jb > 255.0) jb = 255.0;

        if (mv < 255u) {
            double m = (double)mv / 255.0;
            jr = r + (jr - r) * m;
            jg = g + (jg - g) * m;
            jb = b + (jb - b) * m;
        }
        pixels[i] = (a << 24)
                  | (u32_clamp((int32_t)(jr + 0.5)) << 16)
                  | (u32_clamp((int32_t)(jg + 0.5)) << 8)
                  | u32_clamp((int32_t)(jb + 0.5));
    }

    free(dark_buf);
    return 0;
}

static void hue_deg_to_rgb01(int32_t hue_deg, double* out_r, double* out_g, double* out_b) {
    int32_t h = hue_deg % 360;
    if (h < 0) h += 360;
    double hf = (double)h / 60.0;
    int32_t sec = (int32_t)floor(hf);
    double f = hf - (double)sec;
    double q = 1.0 - f;
    double r = 0.0, g = 0.0, b = 0.0;
    switch (sec) {
    case 0: r = 1.0; g = f;   b = 0.0; break;
    case 1: r = q;   g = 1.0; b = 0.0; break;
    case 2: r = 0.0; g = 1.0; b = f;   break;
    case 3: r = 0.0; g = q;   b = 1.0; break;
    case 4: r = f;   g = 0.0; b = 1.0; break;
    default: r = 1.0; g = 0.0; b = q;  break;
    }
    *out_r = r;
    *out_g = g;
    *out_b = b;
}

ZANPS_API void zanps_split_toning(
    uint32_t* pixels,
    int32_t count,
    int32_t hi_hue,
    int32_t hi_sat,
    int32_t sh_hue,
    int32_t sh_sat,
    int32_t balance,
    const uint8_t* sel_mask)
{
    if (!pixels || count <= 0) return;
    int32_t h_sat = i32_clamp(hi_sat, 0, 100);
    int32_t s_sat = i32_clamp(sh_sat, 0, 100);
    if (h_sat == 0 && s_sat == 0) return;

    double hr = 0.0, hg = 0.0, hb = 0.0;
    double sr = 0.0, sg = 0.0, sb = 0.0;
    hue_deg_to_rgb01(hi_hue, &hr, &hg, &hb);
    hue_deg_to_rgb01(sh_hue, &sr, &sg, &sb);

    double bal = (double)i32_clamp(balance, -100, 100) / 100.0;
    double piv = 0.5 - 0.25 * bal;
    double hi_str = ((double)h_sat / 100.0) * 0.50;
    double sh_str = ((double)s_sat / 100.0) * 0.50;

    for (int32_t i = 0; i < count; ++i) {
        uint32_t mv = sel_mask ? (uint32_t)sel_mask[i] : 255u;
        if (mv == 0u) continue;
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) continue;

        double r = (double)((p >> 16) & 0xFFu) / 255.0;
        double g = (double)((p >> 8) & 0xFFu) / 255.0;
        double b = (double)(p & 0xFFu) / 255.0;

        double lum = 0.299 * r + 0.587 * g + 0.114 * b;

        double wh = 0.0;
        if (hi_str > 0.0 && lum > piv - 0.15) {
            double t = (lum - (piv - 0.15)) / (1.0 - (piv - 0.15));
            if (t > 1.0) t = 1.0;
            wh = (t * t * (3.0 - 2.0 * t)) * hi_str;
        }
        double ws = 0.0;
        if (sh_str > 0.0 && lum < piv + 0.15) {
            double t = ((piv + 0.15) - lum) / (piv + 0.15);
            if (t > 1.0) t = 1.0;
            ws = (t * t * (3.0 - 2.0 * t)) * sh_str;
        }

        double tr = r, tg = g, tb = b;
        if (wh > 0.0) {
            double lum_tint = 0.299 * hr + 0.587 * hg + 0.114 * hb;
            double scale = (lum_tint > 0.001) ? (lum / lum_tint) : 1.0;
            double mr = hr * scale;
            double mg = hg * scale;
            double mb = hb * scale;
            if (mr > 1.0) mr = 1.0;
            if (mg > 1.0) mg = 1.0;
            if (mb > 1.0) mb = 1.0;
            tr = tr + (mr - tr) * wh;
            tg = tg + (mg - tg) * wh;
            tb = tb + (mb - tb) * wh;
        }
        if (ws > 0.0) {
            double lum_tint = 0.299 * sr + 0.587 * sg + 0.114 * sb;
            double scale = (lum_tint > 0.001) ? (lum / lum_tint) : 1.0;
            double mr = sr * scale;
            double mg = sg * scale;
            double mb = sb * scale;
            if (mr > 1.0) mr = 1.0;
            if (mg > 1.0) mg = 1.0;
            if (mb > 1.0) mb = 1.0;
            tr = tr + (mr - tr) * ws;
            tg = tg + (mg - tg) * ws;
            tb = tb + (mb - tb) * ws;
        }

        if (mv < 255u) {
            double m = (double)mv / 255.0;
            tr = r + (tr - r) * m;
            tg = g + (tg - g) * m;
            tb = b + (tb - b) * m;
        }

        pixels[i] = (a << 24)
                  | (u32_clamp((int32_t)(tr * 255.0 + 0.5)) << 16)
                  | (u32_clamp((int32_t)(tg * 255.0 + 0.5)) << 8)
                  | u32_clamp((int32_t)(tb * 255.0 + 0.5));
    }
}

ZANPS_API int32_t zanps_refine_mask(
    uint8_t* mask,
    int32_t w,
    int32_t h,
    int32_t smooth_px,
    int32_t feather_px,
    int32_t contrast_pct,
    int32_t shift_px)
{
    if (!mask || w <= 0 || h <= 0) return -1;
    int32_t sm = i32_clamp(smooth_px, 0, 16);
    int32_t ft = i32_clamp(feather_px, 0, 32);
    int32_t ct = i32_clamp(contrast_pct, 0, 100);
    int32_t sh = i32_clamp(shift_px, -16, 16);

    if (sm > 0) {
        if (zanps_feather_mask(mask, w, h, sm) != 0) return -1;
    }
    if (sh != 0) {
        if (zanps_modify_mask(mask, w, h, sh) < 0) return -1;
    }
    if (ft > 0) {
        if (zanps_feather_mask(mask, w, h, ft) != 0) return -1;
    }

    size_t count = (size_t)w * (size_t)h;
    int32_t non_zero = 0;
    if (ct > 0) {
        double gain = 1.0 + ((double)ct / 100.0) * 6.0;
        for (size_t i = 0; i < count; ++i) {
            double v = (double)mask[i];
            double nv = (v - 127.5) * gain + 127.5;
            uint8_t cv = (uint8_t)u32_clamp((int32_t)(nv + 0.5));
            mask[i] = cv;
            if (cv > 0u) non_zero += 1;
        }
    } else {
        for (size_t i = 0; i < count; ++i) {
            if (mask[i] > 0u) non_zero += 1;
        }
    }
    return non_zero;
}

ZANPS_API void zanps_black_white_mix(
    uint32_t* pixels,
    int32_t count,
    int32_t reds,
    int32_t yellows,
    int32_t greens,
    int32_t cyans,
    int32_t blues,
    int32_t magentas,
    const uint8_t* sel_mask)
{
    if (!pixels || count <= 0) return;
    double wR = (double)i32_clamp(reds, -200, 300) / 100.0;
    double wY = (double)i32_clamp(yellows, -200, 300) / 100.0;
    double wG = (double)i32_clamp(greens, -200, 300) / 100.0;
    double wC = (double)i32_clamp(cyans, -200, 300) / 100.0;
    double wB = (double)i32_clamp(blues, -200, 300) / 100.0;
    double wM = (double)i32_clamp(magentas, -200, 300) / 100.0;

    for (int32_t i = 0; i < count; ++i) {
        uint32_t mv = sel_mask ? (uint32_t)sel_mask[i] : 255u;
        if (mv == 0u) continue;
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) continue;

        double r = (double)((p >> 16) & 0xFFu);
        double g = (double)((p >> 8) & 0xFFu);
        double b = (double)(p & 0xFFu);

        double gray;
        if (r >= g && g >= b) {
            gray = b + (r - g) * wR + (g - b) * wY;
        } else if (g >= r && r >= b) {
            gray = b + (g - r) * wG + (r - b) * wY;
        } else if (g >= b && b >= r) {
            gray = r + (g - b) * wG + (b - r) * wC;
        } else if (b >= g && g >= r) {
            gray = r + (b - g) * wB + (g - r) * wC;
        } else if (b >= r && r >= g) {
            gray = g + (b - r) * wB + (r - g) * wM;
        } else {
            gray = g + (r - b) * wR + (b - g) * wM;
        }

        uint32_t gr = u32_clamp((int32_t)(gray + 0.5));
        if (mv >= 255u) {
            pixels[i] = (a << 24) | (gr << 16) | (gr << 8) | gr;
        } else {
            uint32_t or_ = (p >> 16) & 0xFFu;
            uint32_t og = (p >> 8) & 0xFFu;
            uint32_t ob = p & 0xFFu;
            uint32_t fr = or_ + (uint32_t)(((int32_t)gr - (int32_t)or_) * (int32_t)mv / 255);
            uint32_t fg = og + (uint32_t)(((int32_t)gr - (int32_t)og) * (int32_t)mv / 255);
            uint32_t fb = ob + (uint32_t)(((int32_t)gr - (int32_t)ob) * (int32_t)mv / 255);
            pixels[i] = (a << 24) | (fr << 16) | (fg << 8) | fb;
        }
    }
}

ZANPS_API void zanps_photo_filter(
    uint32_t* pixels,
    int32_t count,
    uint32_t tint_argb,
    int32_t density_pct,
    int32_t preserve_luma,
    const uint8_t* sel_mask)
{
    if (!pixels || count <= 0) return;
    int32_t dens = i32_clamp(density_pct, 0, 100);
    if (dens == 0) return;

    double d = (double)dens / 100.0;
    double tr = (double)((tint_argb >> 16) & 0xFFu) / 255.0;
    double tg = (double)((tint_argb >> 8) & 0xFFu) / 255.0;
    double tb = (double)(tint_argb & 0xFFu) / 255.0;

    for (int32_t i = 0; i < count; ++i) {
        uint32_t mv = sel_mask ? (uint32_t)sel_mask[i] : 255u;
        if (mv == 0u) continue;
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) continue;

        double r = (double)((p >> 16) & 0xFFu);
        double g = (double)((p >> 8) & 0xFFu);
        double b = (double)(p & 0xFFu);

        double nr = r * (1.0 - d + d * tr);
        double ng = g * (1.0 - d + d * tg);
        double nb = b * (1.0 - d + d * tb);

        if (preserve_luma) {
            double lum0 = 0.299 * r + 0.587 * g + 0.114 * b;
            double lum1 = 0.299 * nr + 0.587 * ng + 0.114 * nb;
            if (lum1 > 0.5) {
                double sc = lum0 / lum1;
                nr *= sc;
                ng *= sc;
                nb *= sc;
            }
        }
        if (nr > 255.0) nr = 255.0;
        if (ng > 255.0) ng = 255.0;
        if (nb > 255.0) nb = 255.0;

        if (mv < 255u) {
            double m = (double)mv / 255.0;
            nr = r + (nr - r) * m;
            ng = g + (ng - g) * m;
            nb = b + (nb - b) * m;
        }
        pixels[i] = (a << 24)
                  | (u32_clamp((int32_t)(nr + 0.5)) << 16)
                  | (u32_clamp((int32_t)(ng + 0.5)) << 8)
                  | u32_clamp((int32_t)(nb + 0.5));
    }
}

ZANPS_API void zanps_channel_mixer(
    uint32_t* pixels,
    int32_t count,
    int32_t rr,
    int32_t rg,
    int32_t rb,
    int32_t gr,
    int32_t gg,
    int32_t gb,
    int32_t br,
    int32_t bg,
    int32_t bb,
    int32_t monochrome,
    const uint8_t* sel_mask)
{
    if (!pixels || count <= 0) return;
    double mrr = (double)i32_clamp(rr, -200, 200) / 100.0;
    double mrg = (double)i32_clamp(rg, -200, 200) / 100.0;
    double mrb = (double)i32_clamp(rb, -200, 200) / 100.0;
    double mgr = (double)i32_clamp(gr, -200, 200) / 100.0;
    double mgg = (double)i32_clamp(gg, -200, 200) / 100.0;
    double mgb = (double)i32_clamp(gb, -200, 200) / 100.0;
    double mbr = (double)i32_clamp(br, -200, 200) / 100.0;
    double mbg = (double)i32_clamp(bg, -200, 200) / 100.0;
    double mbb = (double)i32_clamp(bb, -200, 200) / 100.0;

    for (int32_t i = 0; i < count; ++i) {
        uint32_t mv = sel_mask ? (uint32_t)sel_mask[i] : 255u;
        if (mv == 0u) continue;
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) continue;

        double r = (double)((p >> 16) & 0xFFu);
        double g = (double)((p >> 8) & 0xFFu);
        double b = (double)(p & 0xFFu);

        uint32_t nr, ng, nb;
        if (monochrome) {
            uint32_t gv = u32_clamp((int32_t)(r * mrr + g * mrg + b * mrb + 0.5));
            nr = gv;
            ng = gv;
            nb = gv;
        } else {
            nr = u32_clamp((int32_t)(r * mrr + g * mrg + b * mrb + 0.5));
            ng = u32_clamp((int32_t)(r * mgr + g * mgg + b * mgb + 0.5));
            nb = u32_clamp((int32_t)(r * mbr + g * mbg + b * mbb + 0.5));
        }

        if (mv < 255u) {
            uint32_t or_ = (p >> 16) & 0xFFu;
            uint32_t og = (p >> 8) & 0xFFu;
            uint32_t ob = p & 0xFFu;
            nr = or_ + (uint32_t)(((int32_t)nr - (int32_t)or_) * (int32_t)mv / 255);
            ng = og + (uint32_t)(((int32_t)ng - (int32_t)og) * (int32_t)mv / 255);
            nb = ob + (uint32_t)(((int32_t)nb - (int32_t)ob) * (int32_t)mv / 255);
        }
        pixels[i] = (a << 24) | (nr << 16) | (ng << 8) | nb;
    }
}

ZANPS_API void zanps_equalize(
    uint32_t* pixels,
    int32_t count,
    const uint8_t* sel_mask)
{
    if (!pixels || count <= 0) return;
    uint32_t hist[256];
    memset(hist, 0, sizeof(hist));
    uint32_t total = 0u;

    for (int32_t i = 0; i < count; ++i) {
        if (sel_mask && sel_mask[i] == 0u) continue;
        uint32_t p = pixels[i];
        if (((p >> 24) & 0xFFu) == 0u) continue;
        uint32_t r = (p >> 16) & 0xFFu;
        uint32_t g = (p >> 8) & 0xFFu;
        uint32_t b = p & 0xFFu;
        uint32_t lum = (77u * r + 150u * g + 29u * b) >> 8;
        hist[lum < 256u ? lum : 255u] += 1u;
        total += 1u;
    }
    if (total < 2u) return;

    uint32_t cdf[256];
    uint32_t acc = 0u;
    uint32_t cdf_min = 0u;
    int32_t found_min = 0;
    for (int32_t b = 0; b < 256; ++b) {
        acc += hist[b];
        cdf[b] = acc;
        if (!found_min && acc > 0u) {
            cdf_min = acc;
            found_min = 1;
        }
    }
    if (total <= cdf_min) return;

    uint8_t lut[256];
    double denom = (double)(total - cdf_min);
    for (int32_t b = 0; b < 256; ++b) {
        if (cdf[b] <= cdf_min) {
            lut[b] = 0u;
        } else {
            double v = ((double)(cdf[b] - cdf_min) / denom) * 255.0;
            lut[b] = (uint8_t)u32_clamp((int32_t)(v + 0.5));
        }
    }

    for (int32_t i = 0; i < count; ++i) {
        uint32_t mv = sel_mask ? (uint32_t)sel_mask[i] : 255u;
        if (mv == 0u) continue;
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) continue;

        double r = (double)((p >> 16) & 0xFFu);
        double g = (double)((p >> 8) & 0xFFu);
        double b = (double)(p & 0xFFu);
        uint32_t lum_i = (77u * (uint32_t)r + 150u * (uint32_t)g + 29u * (uint32_t)b) >> 8;
        double target_l = (double)lut[lum_i < 256u ? lum_i : 255u];

        double nr, ng, nb;
        if (lum_i > 0u) {
            double sc = target_l / (double)lum_i;
            nr = r * sc;
            ng = g * sc;
            nb = b * sc;
        } else {
            nr = target_l;
            ng = target_l;
            nb = target_l;
        }
        if (nr > 255.0) nr = 255.0;
        if (ng > 255.0) ng = 255.0;
        if (nb > 255.0) nb = 255.0;

        if (mv < 255u) {
            double m = (double)mv / 255.0;
            nr = r + (nr - r) * m;
            ng = g + (ng - g) * m;
            nb = b + (nb - b) * m;
        }
        pixels[i] = (a << 24)
                  | (u32_clamp((int32_t)(nr + 0.5)) << 16)
                  | (u32_clamp((int32_t)(ng + 0.5)) << 8)
                  | u32_clamp((int32_t)(nb + 0.5));
    }
}

static uint32_t hist_median_u8(const uint32_t* hist, uint32_t target_rank) {
    uint32_t acc = 0u;
    for (uint32_t i = 0u; i < 256u; ++i) {
        acc += hist[i];
        if (acc >= target_rank) return i;
    }
    return 255u;
}

ZANPS_API int32_t zanps_median_filter(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t radius,
    const uint8_t* sel_mask)
{
    if (!pixels || w <= 0 || h <= 0) return -1;
    int32_t rad = i32_clamp(radius, 1, 6);
    size_t count = (size_t)w * (size_t)h;
    uint32_t* src = (uint32_t*)malloc(count * sizeof(uint32_t));
    if (!src) return -1;
    memcpy(src, pixels, count * sizeof(uint32_t));

    for (int32_t py = 0; py < h; ++py) {
        int32_t y0 = py - rad < 0 ? 0 : py - rad;
        int32_t y1 = py + rad >= h ? h - 1 : py + rad;

        uint32_t hist_r[256], hist_g[256], hist_b[256];
        memset(hist_r, 0, sizeof(hist_r));
        memset(hist_g, 0, sizeof(hist_g));
        memset(hist_b, 0, sizeof(hist_b));
        uint32_t win_cnt = 0u;

        int32_t init_x1 = rad < w ? rad : w - 1;
        for (int32_t ny = y0; ny <= y1; ++ny) {
            size_t nrow = (size_t)ny * (size_t)w;
            for (int32_t nx = 0; nx <= init_x1; ++nx) {
                uint32_t np = src[nrow + (size_t)nx];
                if (((np >> 24) & 0xFFu) == 0u) continue;
                hist_r[(np >> 16) & 0xFFu] += 1u;
                hist_g[(np >> 8) & 0xFFu] += 1u;
                hist_b[np & 0xFFu] += 1u;
                win_cnt += 1u;
            }
        }

        size_t row = (size_t)py * (size_t)w;
        for (int32_t px = 0; px < w; ++px) {
            if (px > 0) {
                int32_t rem_x = px - rad - 1;
                if (rem_x >= 0) {
                    for (int32_t ny = y0; ny <= y1; ++ny) {
                        uint32_t np = src[(size_t)ny * (size_t)w + (size_t)rem_x];
                        if (((np >> 24) & 0xFFu) == 0u) continue;
                        hist_r[(np >> 16) & 0xFFu] -= 1u;
                        hist_g[(np >> 8) & 0xFFu] -= 1u;
                        hist_b[np & 0xFFu] -= 1u;
                        win_cnt -= 1u;
                    }
                }
                int32_t add_x = px + rad;
                if (add_x < w) {
                    for (int32_t ny = y0; ny <= y1; ++ny) {
                        uint32_t np = src[(size_t)ny * (size_t)w + (size_t)add_x];
                        if (((np >> 24) & 0xFFu) == 0u) continue;
                        hist_r[(np >> 16) & 0xFFu] += 1u;
                        hist_g[(np >> 8) & 0xFFu] += 1u;
                        hist_b[np & 0xFFu] += 1u;
                        win_cnt += 1u;
                    }
                }
            }

            size_t idx = row + (size_t)px;
            uint32_t mv = sel_mask ? (uint32_t)sel_mask[idx] : 255u;
            if (mv == 0u || win_cnt == 0u) continue;

            uint32_t orig = src[idx];
            uint32_t oa = (orig >> 24) & 0xFFu;
            if (oa == 0u) continue;

            uint32_t rank = (win_cnt + 1u) >> 1;
            uint32_t mr = hist_median_u8(hist_r, rank);
            uint32_t mg = hist_median_u8(hist_g, rank);
            uint32_t mb = hist_median_u8(hist_b, rank);

            if (mv < 255u) {
                uint32_t or_ = (orig >> 16) & 0xFFu;
                uint32_t og = (orig >> 8) & 0xFFu;
                uint32_t ob = orig & 0xFFu;
                mr = or_ + (uint32_t)(((int32_t)mr - (int32_t)or_) * (int32_t)mv / 255);
                mg = og + (uint32_t)(((int32_t)mg - (int32_t)og) * (int32_t)mv / 255);
                mb = ob + (uint32_t)(((int32_t)mb - (int32_t)ob) * (int32_t)mv / 255);
            }
            pixels[idx] = (oa << 24) | (mr << 16) | (mg << 8) | mb;
        }
    }

    free(src);
    return 0;
}

static int solve_8x8_linear(double a[8][9], double x[8]) {
    for (int col = 0; col < 8; ++col) {
        int piv = col;
        double best = fabs(a[col][col]);
        for (int row = col + 1; row < 8; ++row) {
            double v = fabs(a[row][col]);
            if (v > best) {
                best = v;
                piv = row;
            }
        }
        if (best < 1e-11) return -1;
        if (piv != col) {
            for (int k = col; k < 9; ++k) {
                double tmp = a[col][k];
                a[col][k] = a[piv][k];
                a[piv][k] = tmp;
            }
        }
        double diag = a[col][col];
        for (int k = col; k < 9; ++k) a[col][k] /= diag;
        for (int row = 0; row < 8; ++row) {
            if (row == col) continue;
            double f = a[row][col];
            if (fabs(f) < 1e-15) continue;
            for (int k = col; k < 9; ++k) {
                a[row][k] -= f * a[col][k];
            }
        }
    }
    for (int i = 0; i < 8; ++i) x[i] = a[i][8];
    return 0;
}

ZANPS_API int32_t zanps_transform_perspective(
    uint32_t* dst,
    int32_t dst_w,
    int32_t dst_h,
    const uint32_t* src,
    int32_t src_w,
    int32_t src_h,
    int32_t x0_q8, int32_t y0_q8,
    int32_t x1_q8, int32_t y1_q8,
    int32_t x2_q8, int32_t y2_q8,
    int32_t x3_q8, int32_t y3_q8)
{
    if (!dst || !src || dst_w <= 0 || dst_h <= 0 || src_w <= 0 || src_h <= 0) return -1;

    double qx[4] = {
        (double)x0_q8 / 256.0, (double)x1_q8 / 256.0,
        (double)x2_q8 / 256.0, (double)x3_q8 / 256.0
    };
    double qy[4] = {
        (double)y0_q8 / 256.0, (double)y1_q8 / 256.0,
        (double)y2_q8 / 256.0, (double)y3_q8 / 256.0
    };
    static const double su[4] = { 0.0, 1.0, 1.0, 0.0 };
    static const double sv[4] = { 0.0, 0.0, 1.0, 1.0 };

    double mat[8][9];
    memset(mat, 0, sizeof(mat));
    for (int i = 0; i < 4; ++i) {
        double X = qx[i], Y = qy[i], U = su[i], V = sv[i];
        int r0 = i * 2;
        mat[r0][0] = X; mat[r0][1] = Y; mat[r0][2] = 1.0;
        mat[r0][6] = -X * U; mat[r0][7] = -Y * U; mat[r0][8] = U;
        int r1 = r0 + 1;
        mat[r1][3] = X; mat[r1][4] = Y; mat[r1][5] = 1.0;
        mat[r1][6] = -X * V; mat[r1][7] = -Y * V; mat[r1][8] = V;
    }

    double h[8];
    if (solve_8x8_linear(mat, h) != 0) return -1;

    memset(dst, 0, (size_t)dst_w * (size_t)dst_h * sizeof(uint32_t));

    double min_x = qx[0], max_x = qx[0], min_y = qy[0], max_y = qy[0];
    for (int i = 1; i < 4; ++i) {
        if (qx[i] < min_x) min_x = qx[i];
        if (qx[i] > max_x) max_x = qx[i];
        if (qy[i] < min_y) min_y = qy[i];
        if (qy[i] > max_y) max_y = qy[i];
    }
    int32_t bx0 = i32_clamp((int32_t)floor(min_x) - 1, 0, dst_w - 1);
    int32_t bx1 = i32_clamp((int32_t)ceil(max_x) + 1, 0, dst_w - 1);
    int32_t by0 = i32_clamp((int32_t)floor(min_y) - 1, 0, dst_h - 1);
    int32_t by1 = i32_clamp((int32_t)ceil(max_y) + 1, 0, dst_h - 1);

    for (int32_t dy = by0; dy <= by1; ++dy) {
        double Y = (double)dy + 0.5;
        size_t drow = (size_t)dy * (size_t)dst_w;
        for (int32_t dx = bx0; dx <= bx1; ++dx) {
            double X = (double)dx + 0.5;
            double denom = h[6] * X + h[7] * Y + 1.0;
            if (fabs(denom) < 1e-9) continue;
            double u = (h[0] * X + h[1] * Y + h[2]) / denom;
            double v = (h[3] * X + h[4] * Y + h[5]) / denom;
            if (u < -1e-4 || u > 1.0001 || v < -1e-4 || v > 1.0001) continue;

            double sx = u * (double)src_w - 0.5;
            double sy = v * (double)src_h - 0.5;
            if (sx < 0.0) sx = 0.0;
            if (sy < 0.0) sy = 0.0;
            if (sx > (double)(src_w - 1)) sx = (double)(src_w - 1);
            if (sy > (double)(src_h - 1)) sy = (double)(src_h - 1);

            int32_t x0 = (int32_t)floor(sx);
            int32_t y0 = (int32_t)floor(sy);
            int32_t x1 = (x0 + 1 < src_w) ? (x0 + 1) : x0;
            int32_t y1 = (y0 + 1 < src_h) ? (y0 + 1) : y0;
            double fx = sx - (double)x0;
            double fy = sy - (double)y0;
            double w00 = (1.0 - fx) * (1.0 - fy);
            double w10 = fx * (1.0 - fy);
            double w01 = (1.0 - fx) * fy;
            double w11 = fx * fy;

            uint32_t c00 = src[(size_t)y0 * (size_t)src_w + (size_t)x0];
            uint32_t c10 = src[(size_t)y0 * (size_t)src_w + (size_t)x1];
            uint32_t c01 = src[(size_t)y1 * (size_t)src_w + (size_t)x0];
            uint32_t c11 = src[(size_t)y1 * (size_t)src_w + (size_t)x1];

            double a00 = (double)((c00 >> 24) & 0xFFu);
            double a10 = (double)((c10 >> 24) & 0xFFu);
            double a01 = (double)((c01 >> 24) & 0xFFu);
            double a11 = (double)((c11 >> 24) & 0xFFu);

            double out_a = w00 * a00 + w10 * a10 + w01 * a01 + w11 * a11;
            if (out_a < 0.5) continue;

            double pr = w00 * a00 * (double)((c00 >> 16) & 0xFFu)
                      + w10 * a10 * (double)((c10 >> 16) & 0xFFu)
                      + w01 * a01 * (double)((c01 >> 16) & 0xFFu)
                      + w11 * a11 * (double)((c11 >> 16) & 0xFFu);
            double pg = w00 * a00 * (double)((c00 >> 8) & 0xFFu)
                      + w10 * a10 * (double)((c10 >> 8) & 0xFFu)
                      + w01 * a01 * (double)((c01 >> 8) & 0xFFu)
                      + w11 * a11 * (double)((c11 >> 8) & 0xFFu);
            double pb = w00 * a00 * (double)(c00 & 0xFFu)
                      + w10 * a10 * (double)(c10 & 0xFFu)
                      + w01 * a01 * (double)(c01 & 0xFFu)
                      + w11 * a11 * (double)(c11 & 0xFFu);

            uint32_t oa = u32_clamp((int32_t)floor(out_a + 0.5));
            uint32_t or_ = u32_clamp((int32_t)floor(pr / out_a + 0.5));
            uint32_t og = u32_clamp((int32_t)floor(pg / out_a + 0.5));
            uint32_t ob = u32_clamp((int32_t)floor(pb / out_a + 0.5));
            dst[drow + (size_t)dx] = (oa << 24) | (or_ << 16) | (og << 8) | ob;
        }
    }
    return 0;
}

ZANPS_API void zanps_gradient_map(
    uint32_t* pixels,
    int32_t count,
    uint32_t shadow_argb,
    uint32_t mid_argb,
    uint32_t highlight_argb,
    int32_t midpoint_pct,
    const uint8_t* sel_mask)
{
    if (!pixels || count <= 0) return;
    double mp = (double)i32_clamp(midpoint_pct, 10, 90) / 100.0;
    double sr = (double)((shadow_argb >> 16) & 0xFFu);
    double sg = (double)((shadow_argb >> 8) & 0xFFu);
    double sb = (double)(shadow_argb & 0xFFu);
    double mr = (double)((mid_argb >> 16) & 0xFFu);
    double mg = (double)((mid_argb >> 8) & 0xFFu);
    double mb = (double)(mid_argb & 0xFFu);
    double hr = (double)((highlight_argb >> 16) & 0xFFu);
    double hg = (double)((highlight_argb >> 8) & 0xFFu);
    double hb = (double)(highlight_argb & 0xFFu);

    uint8_t lut_r[256], lut_g[256], lut_b[256];
    for (int32_t i = 0; i < 256; ++i) {
        double t = (double)i / 255.0;
        double rr, gg, bb;
        if (t <= mp) {
            double f = t / mp;
            rr = sr + (mr - sr) * f;
            gg = sg + (mg - sg) * f;
            bb = sb + (mb - sb) * f;
        } else {
            double f = (t - mp) / (1.0 - mp);
            rr = mr + (hr - mr) * f;
            gg = mg + (hg - mg) * f;
            bb = mb + (hb - mb) * f;
        }
        lut_r[i] = (uint8_t)u32_clamp((int32_t)floor(rr + 0.5));
        lut_g[i] = (uint8_t)u32_clamp((int32_t)floor(gg + 0.5));
        lut_b[i] = (uint8_t)u32_clamp((int32_t)floor(bb + 0.5));
    }

    for (int32_t i = 0; i < count; ++i) {
        uint32_t mv = sel_mask ? (uint32_t)sel_mask[i] : 255u;
        if (mv == 0u) continue;
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) continue;
        uint32_t r = (p >> 16) & 0xFFu;
        uint32_t g = (p >> 8) & 0xFFu;
        uint32_t b = p & 0xFFu;
        uint32_t lum = (77u * r + 150u * g + 29u * b + 128u) >> 8;
        if (lum > 255u) lum = 255u;
        uint32_t nr = lut_r[lum];
        uint32_t ng = lut_g[lum];
        uint32_t nb = lut_b[lum];
        if (mv < 255u) {
            nr = r + (uint32_t)(((int32_t)nr - (int32_t)r) * (int32_t)mv / 255);
            ng = g + (uint32_t)(((int32_t)ng - (int32_t)g) * (int32_t)mv / 255);
            nb = b + (uint32_t)(((int32_t)nb - (int32_t)b) * (int32_t)mv / 255);
        }
        pixels[i] = (a << 24) | (nr << 16) | (ng << 8) | nb;
    }
}

ZANPS_API void zanps_exposure(
    uint32_t* pixels,
    int32_t count,
    int32_t exposure_x100,
    int32_t offset_x100,
    int32_t gamma_x100,
    const uint8_t* sel_mask)
{
    if (!pixels || count <= 0) return;
    double ev = (double)i32_clamp(exposure_x100, -500, 500) / 100.0;
    double mult = pow(2.0, ev);
    double off = (double)i32_clamp(offset_x100, -50, 50) / 100.0;
    double gam = (double)i32_clamp(gamma_x100, 10, 400) / 100.0;
    double inv_gam = 1.0 / gam;

    uint8_t lut[256];
    for (int32_t i = 0; i < 256; ++i) {
        double v = ((double)i / 255.0) * mult + off;
        if (v < 0.0) v = 0.0;
        if (v > 1.0) v = 1.0;
        if (fabs(inv_gam - 1.0) > 1e-6) {
            v = pow(v, inv_gam);
        }
        lut[i] = (uint8_t)u32_clamp((int32_t)floor(v * 255.0 + 0.5));
    }

    for (int32_t i = 0; i < count; ++i) {
        uint32_t mv = sel_mask ? (uint32_t)sel_mask[i] : 255u;
        if (mv == 0u) continue;
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) continue;
        uint32_t r = (p >> 16) & 0xFFu;
        uint32_t g = (p >> 8) & 0xFFu;
        uint32_t b = p & 0xFFu;
        uint32_t nr = lut[r];
        uint32_t ng = lut[g];
        uint32_t nb = lut[b];
        if (mv < 255u) {
            nr = r + (uint32_t)(((int32_t)nr - (int32_t)r) * (int32_t)mv / 255);
            ng = g + (uint32_t)(((int32_t)ng - (int32_t)g) * (int32_t)mv / 255);
            nb = b + (uint32_t)(((int32_t)nb - (int32_t)b) * (int32_t)mv / 255);
        }
        pixels[i] = (a << 24) | (nr << 16) | (ng << 8) | nb;
    }
}

static inline uint32_t blendif_factor_u8(int32_t lum, int32_t lo, int32_t hi, int32_t feather) {
    uint32_t f_lo = 255u;
    if (lo > 0) {
        if (lum <= lo) {
            f_lo = 0u;
        } else if (feather > 0 && lum < lo + feather) {
            f_lo = (uint32_t)((lum - lo) * 255 / feather);
        }
    }
    uint32_t f_hi = 255u;
    if (hi < 255) {
        if (lum >= hi) {
            f_hi = 0u;
        } else if (feather > 0 && lum > hi - feather) {
            f_hi = (uint32_t)((hi - lum) * 255 / feather);
        }
    }
    return f_lo < f_hi ? f_lo : f_hi;
}

ZANPS_API void zanps_tile_blend_blendif(
    uint32_t* dst,
    const uint32_t* src,
    int32_t w,
    int32_t h,
    int32_t mode,
    int32_t opacity,
    const uint8_t* mask,
    int32_t src_lo,
    int32_t src_hi,
    int32_t dst_lo,
    int32_t dst_hi,
    int32_t feather)
{
    if (!dst || !src || w <= 0 || h <= 0) return;
    uint32_t op = (uint32_t)i32_clamp(opacity, 0, 255);
    if (op == 0u) return;

    int32_t slo = i32_clamp(src_lo, 0, 255);
    int32_t shi = i32_clamp(src_hi, 0, 255);
    int32_t dlo = i32_clamp(dst_lo, 0, 255);
    int32_t dhi = i32_clamp(dst_hi, 0, 255);
    int32_t ft = i32_clamp(feather, 0, 64);
    int check_src = (slo > 0 || shi < 255);
    int check_dst = (dlo > 0 || dhi < 255);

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

        if (check_src) {
            int32_t slum = (int32_t)((77u * ((s >> 16) & 0xFFu) + 150u * ((s >> 8) & 0xFFu) + 29u * (s & 0xFFu) + 128u) >> 8);
            uint32_t bf = blendif_factor_u8(slum, slo, shi, ft);
            if (bf == 0u) continue;
            if (bf < 255u) eff_sa = div255(eff_sa * bf);
        }
        uint32_t d = dst[i];
        if (check_dst && ((d >> 24) & 0xFFu) > 0u) {
            int32_t dlum = (int32_t)((77u * ((d >> 16) & 0xFFu) + 150u * ((d >> 8) & 0xFFu) + 29u * (d & 0xFFu) + 128u) >> 8);
            uint32_t bf = blendif_factor_u8(dlum, dlo, dhi, ft);
            if (bf == 0u) continue;
            if (bf < 255u) eff_sa = div255(eff_sa * bf);
        }
        if (eff_sa == 0u) continue;
        if (mode == ZANPS_BLEND_DISSOLVE && eff_sa < 255u) {
            if (dissolve_hash_u8((uint32_t)i) >= eff_sa) continue;
            eff_sa = 255u;
        }
        dst[i] = composite_pixel_straight(d, s, mode, eff_sa);
    }
}

ZANPS_API int32_t zanps_render_layer_fx_extra(
    const uint32_t* layer_argb,
    const uint8_t* layer_mask,
    int32_t w,
    int32_t h,
    int32_t glow_en, uint32_t glow_color, int32_t glow_op_255, int32_t glow_radius,
    int32_t inner_en, uint32_t inner_color, int32_t inner_op_255, int32_t inner_off_x, int32_t inner_off_y, int32_t inner_blur,
    int32_t overlay_en, uint32_t overlay_color, int32_t overlay_op_255,
    uint32_t* out_glow_argb,
    uint32_t* out_inner_argb)
{
    if (!layer_argb || w <= 0 || h <= 0) return -1;
    size_t count = (size_t)w * (size_t)h;
    uint8_t* alpha = (uint8_t*)malloc(count);
    if (!alpha) return -1;

    for (size_t i = 0; i < count; ++i) {
        uint32_t a = (layer_argb[i] >> 24) & 0xFFu;
        if (layer_mask) {
            uint32_t m = layer_mask[i];
            a = div255(a * m);
        }
        alpha[i] = (uint8_t)a;
    }

    if (out_glow_argb) {
        memset(out_glow_argb, 0, count * sizeof(uint32_t));
        int32_t gop = i32_clamp(glow_op_255, 0, 255);
        int32_t grad = i32_clamp(glow_radius, 1, 48);
        if (glow_en && gop > 0) {
            uint8_t* gmask = (uint8_t*)malloc(count);
            if (!gmask) { free(alpha); return -1; }
            memcpy(gmask, alpha, count);
            zanps_feather_mask(gmask, w, h, grad);
            uint32_t grgb = glow_color & 0x00FFFFFFu;
            for (size_t i = 0; i < count; ++i) {
                uint32_t gv = gmask[i];
                if (gv == 0u) continue;
                uint32_t knockout = 255u - (uint32_t)alpha[i];
                if (knockout == 0u) continue;
                uint32_t boosted = gv * 3u / 2u;
                if (boosted > 255u) boosted = 255u;
                uint32_t ga = div255(div255(boosted * (uint32_t)gop) * knockout);
                if (ga > 0u) {
                    out_glow_argb[i] = (ga << 24) | grgb;
                }
            }
            free(gmask);
        }
    }

    if (out_inner_argb) {
        memset(out_inner_argb, 0, count * sizeof(uint32_t));
        int32_t ov_op = i32_clamp(overlay_op_255, 0, 255);
        if (overlay_en && ov_op > 0) {
            uint32_t ov_rgb = overlay_color & 0x00FFFFFFu;
            for (size_t i = 0; i < count; ++i) {
                uint32_t a = alpha[i];
                if (a == 0u) continue;
                uint32_t oa = div255(a * (uint32_t)ov_op);
                if (oa > 0u) {
                    out_inner_argb[i] = (oa << 24) | ov_rgb;
                }
            }
        }
        int32_t in_op = i32_clamp(inner_op_255, 0, 255);
        int32_t in_blur = i32_clamp(inner_blur, 0, 48);
        if (inner_en && in_op > 0) {
            uint8_t* inv_m = (uint8_t*)malloc(count);
            if (!inv_m) { free(alpha); return -1; }
            for (int32_t y = 0; y < h; ++y) {
                int32_t sy = y - inner_off_y;
                size_t drow = (size_t)y * (size_t)w;
                for (int32_t x = 0; x < w; ++x) {
                    int32_t sx = x - inner_off_x;
                    uint32_t sa = (sx >= 0 && sx < w && sy >= 0 && sy < h)
                        ? (uint32_t)alpha[(size_t)sy * (size_t)w + (size_t)sx]
                        : 0u;
                    inv_m[drow + (size_t)x] = (uint8_t)(255u - sa);
                }
            }
            if (in_blur > 0) {
                zanps_feather_mask(inv_m, w, h, in_blur);
            }
            uint32_t in_rgb = inner_color & 0x00FFFFFFu;
            for (size_t i = 0; i < count; ++i) {
                uint32_t a = alpha[i];
                if (a == 0u) continue;
                uint32_t sh = inv_m[i];
                if (sh == 0u) continue;
                uint32_t ia = div255(div255(sh * a) * (uint32_t)in_op);
                if (ia > 0u) {
                    uint32_t s_px = (ia << 24) | in_rgb;
                    out_inner_argb[i] = composite_pixel_straight(out_inner_argb[i], s_px, ZANPS_BLEND_NORMAL, ia);
                }
            }
            free(inv_m);
        }
    }

    free(alpha);
    return 0;
}

/* Compact 5x7 glyph bitmap lookup (row 0 = top, bit 4..0 = left..right). */
static void glyph_5x7(uint32_t cp, uint8_t rows[7]) {
    memset(rows, 0, 7);
    if (cp >= 'a' && cp <= 'z') cp = cp - 'a' + 'A';
    switch (cp) {
        case ' ': break;
        case '!': rows[0]=4; rows[1]=4; rows[2]=4; rows[3]=4; rows[4]=4; rows[6]=4; break;
        case '"': rows[0]=10; rows[1]=10; rows[2]=10; break;
        case '#': rows[0]=10; rows[1]=31; rows[2]=10; rows[3]=10; rows[4]=31; rows[5]=10; break;
        case '$': rows[0]=4; rows[1]=15; rows[2]=20; rows[3]=14; rows[4]=5; rows[5]=30; rows[6]=4; break;
        case '%': rows[0]=25; rows[1]=25; rows[2]=2; rows[3]=4; rows[4]=8; rows[5]=19; rows[6]=19; break;
        case '&': rows[0]=12; rows[1]=18; rows[2]=20; rows[3]=8; rows[4]=21; rows[5]=18; rows[6]=13; break;
        case '\'': rows[0]=4; rows[1]=4; rows[2]=8; break;
        case '(': rows[0]=2; rows[1]=4; rows[2]=8; rows[3]=8; rows[4]=8; rows[5]=4; rows[6]=2; break;
        case ')': rows[0]=8; rows[1]=4; rows[2]=2; rows[3]=2; rows[4]=2; rows[5]=4; rows[6]=8; break;
        case '*': rows[1]=4; rows[2]=21; rows[3]=14; rows[4]=21; rows[5]=4; break;
        case '+': rows[1]=4; rows[2]=4; rows[3]=31; rows[4]=4; rows[5]=4; break;
        case ',': rows[4]=4; rows[5]=4; rows[6]=8; break;
        case '-': rows[3]=31; break;
        case '.': rows[5]=6; rows[6]=6; break;
        case '/': rows[0]=1; rows[1]=2; rows[2]=2; rows[3]=4; rows[4]=8; rows[5]=8; rows[6]=16; break;
        case '0': rows[0]=14; rows[1]=17; rows[2]=19; rows[3]=21; rows[4]=25; rows[5]=17; rows[6]=14; break;
        case '1': rows[0]=4; rows[1]=12; rows[2]=4; rows[3]=4; rows[4]=4; rows[5]=4; rows[6]=14; break;
        case '2': rows[0]=14; rows[1]=17; rows[2]=1; rows[3]=2; rows[4]=4; rows[5]=8; rows[6]=31; break;
        case '3': rows[0]=31; rows[1]=2; rows[2]=4; rows[3]=2; rows[4]=1; rows[5]=17; rows[6]=14; break;
        case '4': rows[0]=2; rows[1]=6; rows[2]=10; rows[3]=18; rows[4]=31; rows[5]=2; rows[6]=2; break;
        case '5': rows[0]=31; rows[1]=16; rows[2]=30; rows[3]=1; rows[4]=1; rows[5]=17; rows[6]=14; break;
        case '6': rows[0]=6; rows[1]=8; rows[2]=16; rows[3]=30; rows[4]=17; rows[5]=17; rows[6]=14; break;
        case '7': rows[0]=31; rows[1]=1; rows[2]=2; rows[3]=4; rows[4]=8; rows[5]=8; rows[6]=8; break;
        case '8': rows[0]=14; rows[1]=17; rows[2]=17; rows[3]=14; rows[4]=17; rows[5]=17; rows[6]=14; break;
        case '9': rows[0]=14; rows[1]=17; rows[2]=17; rows[3]=15; rows[4]=1; rows[5]=2; rows[6]=12; break;
        case ':': rows[1]=6; rows[2]=6; rows[4]=6; rows[5]=6; break;
        case ';': rows[1]=6; rows[2]=6; rows[4]=6; rows[5]=4; rows[6]=8; break;
        case '<': rows[1]=2; rows[2]=4; rows[3]=8; rows[4]=4; rows[5]=2; break;
        case '=': rows[2]=31; rows[4]=31; break;
        case '>': rows[1]=8; rows[2]=4; rows[3]=2; rows[4]=4; rows[5]=8; break;
        case '?': rows[0]=14; rows[1]=17; rows[2]=1; rows[3]=2; rows[4]=4; rows[6]=4; break;
        case '@': rows[0]=14; rows[1]=17; rows[2]=23; rows[3]=21; rows[4]=23; rows[5]=16; rows[6]=14; break;
        case 'A': rows[0]=14; rows[1]=17; rows[2]=17; rows[3]=31; rows[4]=17; rows[5]=17; rows[6]=17; break;
        case 'B': rows[0]=30; rows[1]=17; rows[2]=17; rows[3]=30; rows[4]=17; rows[5]=17; rows[6]=30; break;
        case 'C': rows[0]=14; rows[1]=17; rows[2]=16; rows[3]=16; rows[4]=16; rows[5]=17; rows[6]=14; break;
        case 'D': rows[0]=28; rows[1]=18; rows[2]=17; rows[3]=17; rows[4]=17; rows[5]=18; rows[6]=28; break;
        case 'E': rows[0]=31; rows[1]=16; rows[2]=16; rows[3]=30; rows[4]=16; rows[5]=16; rows[6]=31; break;
        case 'F': rows[0]=31; rows[1]=16; rows[2]=16; rows[3]=30; rows[4]=16; rows[5]=16; rows[6]=16; break;
        case 'G': rows[0]=14; rows[1]=17; rows[2]=16; rows[3]=23; rows[4]=17; rows[5]=17; rows[6]=15; break;
        case 'H': rows[0]=17; rows[1]=17; rows[2]=17; rows[3]=31; rows[4]=17; rows[5]=17; rows[6]=17; break;
        case 'I': rows[0]=14; rows[1]=4; rows[2]=4; rows[3]=4; rows[4]=4; rows[5]=4; rows[6]=14; break;
        case 'J': rows[0]=7; rows[1]=2; rows[2]=2; rows[3]=2; rows[4]=2; rows[5]=18; rows[6]=12; break;
        case 'K': rows[0]=17; rows[1]=18; rows[2]=20; rows[3]=24; rows[4]=20; rows[5]=18; rows[6]=17; break;
        case 'L': rows[0]=16; rows[1]=16; rows[2]=16; rows[3]=16; rows[4]=16; rows[5]=16; rows[6]=31; break;
        case 'M': rows[0]=17; rows[1]=27; rows[2]=21; rows[3]=21; rows[4]=17; rows[5]=17; rows[6]=17; break;
        case 'N': rows[0]=17; rows[1]=25; rows[2]=21; rows[3]=19; rows[4]=17; rows[5]=17; rows[6]=17; break;
        case 'O': rows[0]=14; rows[1]=17; rows[2]=17; rows[3]=17; rows[4]=17; rows[5]=17; rows[6]=14; break;
        case 'P': rows[0]=30; rows[1]=17; rows[2]=17; rows[3]=30; rows[4]=16; rows[5]=16; rows[6]=16; break;
        case 'Q': rows[0]=14; rows[1]=17; rows[2]=17; rows[3]=17; rows[4]=21; rows[5]=18; rows[6]=13; break;
        case 'R': rows[0]=30; rows[1]=17; rows[2]=17; rows[3]=30; rows[4]=20; rows[5]=18; rows[6]=17; break;
        case 'S': rows[0]=15; rows[1]=16; rows[2]=16; rows[3]=14; rows[4]=1; rows[5]=1; rows[6]=30; break;
        case 'T': rows[0]=31; rows[1]=4; rows[2]=4; rows[3]=4; rows[4]=4; rows[5]=4; rows[6]=4; break;
        case 'U': rows[0]=17; rows[1]=17; rows[2]=17; rows[3]=17; rows[4]=17; rows[5]=17; rows[6]=14; break;
        case 'V': rows[0]=17; rows[1]=17; rows[2]=17; rows[3]=17; rows[4]=17; rows[5]=10; rows[6]=4; break;
        case 'W': rows[0]=17; rows[1]=17; rows[2]=17; rows[3]=21; rows[4]=21; rows[5]=27; rows[6]=17; break;
        case 'X': rows[0]=17; rows[1]=17; rows[2]=10; rows[3]=4; rows[4]=10; rows[5]=17; rows[6]=17; break;
        case 'Y': rows[0]=17; rows[1]=17; rows[2]=10; rows[3]=4; rows[4]=4; rows[5]=4; rows[6]=4; break;
        case 'Z': rows[0]=31; rows[1]=1; rows[2]=2; rows[3]=4; rows[4]=8; rows[5]=16; rows[6]=31; break;
        case '[': rows[0]=14; rows[1]=8; rows[2]=8; rows[3]=8; rows[4]=8; rows[5]=8; rows[6]=14; break;
        case ']': rows[0]=14; rows[1]=2; rows[2]=2; rows[3]=2; rows[4]=2; rows[5]=2; rows[6]=14; break;
        case '_': rows[6]=31; break;
        default:
            /* Non-ASCII / CJK fallback stylized square glyph for headless layout determinism */
            rows[0]=31; rows[1]=17; rows[2]=21; rows[3]=21; rows[4]=17; rows[5]=17; rows[6]=31;
            break;
    }
}

static int32_t decode_utf8_next(const uint8_t* s, int32_t len, int32_t* pos, uint32_t* out_cp) {
    if (*pos >= len) return 0;
    uint8_t c0 = s[*pos];
    if (c0 < 0x80u) {
        *out_cp = c0;
        *pos += 1;
        return 1;
    } else if ((c0 & 0xE0u) == 0xC0u && *pos + 1 < len) {
        *out_cp = ((uint32_t)(c0 & 0x1Fu) << 6) | (uint32_t)(s[*pos + 1] & 0x3Fu);
        *pos += 2;
        return 1;
    } else if ((c0 & 0xF0u) == 0xE0u && *pos + 2 < len) {
        *out_cp = ((uint32_t)(c0 & 0x0Fu) << 12) | ((uint32_t)(s[*pos + 1] & 0x3Fu) << 6) | (uint32_t)(s[*pos + 2] & 0x3Fu);
        *pos += 3;
        return 1;
    } else if ((c0 & 0xF8u) == 0xF0u && *pos + 3 < len) {
        *out_cp = ((uint32_t)(c0 & 0x07u) << 18) | ((uint32_t)(s[*pos + 1] & 0x3Fu) << 12)
                | ((uint32_t)(s[*pos + 2] & 0x3Fu) << 6) | (uint32_t)(s[*pos + 3] & 0x3Fu);
        *pos += 4;
        return 1;
    }
    *out_cp = '?';
    *pos += 1;
    return 1;
}

static inline uint32_t glyph_sample_bit(const uint8_t rows[7], int32_t gx, int32_t gy, int32_t bold) {
    if (gy < 0 || gy >= 7 || gx < 0 || gx >= 5) return 0u;
    uint32_t v = (rows[gy] >> (4 - gx)) & 1u;
    if (!v && bold && gx > 0) {
        v = (rows[gy] >> (4 - (gx - 1))) & 1u;
    }
    return v;
}

ZANPS_API int32_t zanps_render_text_basic(
    uint32_t* dst,
    int32_t w,
    int32_t h,
    const uint8_t* utf8_text,
    int32_t text_len,
    int32_t x,
    int32_t y,
    int32_t font_size,
    uint32_t argb,
    int32_t bold,
    int32_t align,
    int32_t letter_spacing,
    int32_t line_height_pct)
{
    if (!dst || !utf8_text || w <= 0 || h <= 0 || text_len <= 0) return -1;
    int32_t fs = i32_clamp(font_size, 8, 240);
    int32_t lh_pct = i32_clamp(line_height_pct, 80, 250);
    int32_t sp = i32_clamp(letter_spacing, -4, 32);
    double glyph_h = (double)fs;
    double glyph_w = glyph_h * (5.0 / 7.0);
    double adv_x = glyph_w * 1.2 + (double)sp;
    if (adv_x < 2.0) adv_x = 2.0;
    double line_step = glyph_h * ((double)lh_pct / 100.0);

    uint32_t base_a = (argb >> 24) & 0xFFu;
    if (base_a == 0u) base_a = 255u;
    uint32_t rgb = argb & 0x00FFFFFFu;

    int32_t covered = 0;
    int32_t line_start = 0;
    int32_t line_idx = 0;

    while (line_start <= text_len) {
        int32_t line_end = line_start;
        while (line_end < text_len && utf8_text[line_end] != '\n') {
            line_end++;
        }
        /* Count glyphs on this line for alignment */
        int32_t char_count = 0;
        int32_t scan = line_start;
        uint32_t cp = 0;
        while (scan < line_end && decode_utf8_next(utf8_text, line_end, &scan, &cp)) {
            if (cp != '\r') char_count++;
        }
        double line_w = (char_count > 0) ? ((double)(char_count - 1) * adv_x + glyph_w) : 0.0;
        double start_x = (double)x;
        if (align == 1) start_x = (double)x - line_w * 0.5;
        else if (align == 2) start_x = (double)x - line_w;
        double start_y = (double)y + (double)line_idx * line_step;

        scan = line_start;
        int32_t ci = 0;
        while (scan < line_end && decode_utf8_next(utf8_text, line_end, &scan, &cp)) {
            if (cp == '\r') continue;
            uint8_t rows[7];
            glyph_5x7(cp, rows);
            double gx0 = start_x + (double)ci * adv_x;
            double gy0 = start_y;
            int32_t px0 = (int32_t)floor(gx0);
            int32_t py0 = (int32_t)floor(gy0);
            int32_t px1 = (int32_t)ceil(gx0 + glyph_w);
            int32_t py1 = (int32_t)ceil(gy0 + glyph_h);
            if (px0 < 0) px0 = 0;
            if (py0 < 0) py0 = 0;
            if (px1 > w) px1 = w;
            if (py1 > h) py1 = h;

            for (int32_t py = py0; py < py1; ++py) {
                for (int32_t px = px0; px < px1; ++px) {
                    /* 2x2 supersampling for crisp anti-aliased glyph edges */
                    uint32_t hits = 0u;
                    for (int32_t sy = 0; sy < 2; ++sy) {
                        double fy = (((double)py + 0.25 + 0.5 * (double)sy) - gy0) / glyph_h * 7.0;
                        int32_t gyi = (int32_t)floor(fy);
                        for (int32_t sx = 0; sx < 2; ++sx) {
                            double fx = (((double)px + 0.25 + 0.5 * (double)sx) - gx0) / glyph_w * 5.0;
                            int32_t gxi = (int32_t)floor(fx);
                            hits += glyph_sample_bit(rows, gxi, gyi, bold);
                        }
                    }
                    if (hits > 0u) {
                        uint32_t cov_a = (base_a * hits + 2u) / 4u;
                        if (cov_a > 0u) {
                            uint32_t s_px = (cov_a << 24) | rgb;
                            size_t idx = (size_t)py * (size_t)w + (size_t)px;
                            dst[idx] = composite_pixel_straight(dst[idx], s_px, ZANPS_BLEND_NORMAL, cov_a);
                            covered++;
                        }
                    }
                }
            }
            ci++;
        }

        if (line_end >= text_len) break;
        line_start = line_end + 1;
        line_idx++;
    }
    return covered;
}

static inline float clampf01(float v) {
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

ZANPS_API int32_t zanps_apply_lut3d(
    uint32_t* pixels,
    int32_t count,
    const float* lut_rgb,
    int32_t lut_size,
    int32_t intensity_pct,
    const uint8_t* sel_mask)
{
    if (!pixels || !lut_rgb || count <= 0 || lut_size < 2 || lut_size > 65) return -1;
    int32_t inten = i32_clamp(intensity_pct, 0, 100);
    if (inten == 0) return 0;
    float mix_f = (float)inten / 100.0f;
    int32_t N = lut_size;
    int32_t N1 = N - 1;
    float scale = (float)N1 / 255.0f;

    for (int32_t i = 0; i < count; ++i) {
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) continue;
        float m_w = mix_f;
        if (sel_mask) {
            uint32_t m = sel_mask[i];
            if (m == 0u) continue;
            m_w *= (float)m / 255.0f;
        }
        uint32_t r8 = (p >> 16) & 0xFFu;
        uint32_t g8 = (p >> 8) & 0xFFu;
        uint32_t b8 = p & 0xFFu;

        float rx = (float)r8 * scale;
        float gx = (float)g8 * scale;
        float bx = (float)b8 * scale;
        int32_t r0 = (int32_t)rx; if (r0 > N1) r0 = N1;
        int32_t g0 = (int32_t)gx; if (g0 > N1) g0 = N1;
        int32_t b0 = (int32_t)bx; if (b0 > N1) b0 = N1;
        int32_t r1 = (r0 < N1) ? (r0 + 1) : N1;
        int32_t g1 = (g0 < N1) ? (g0 + 1) : N1;
        int32_t b1 = (b0 < N1) ? (b0 + 1) : N1;
        float dr = rx - (float)r0;
        float dg = gx - (float)g0;
        float db = bx - (float)b0;

        /* 8 cube corner pointers (R-fastest .cube layout) */
        const float* c000 = lut_rgb + ((b0 * N + g0) * N + r0) * 3;
        const float* c100 = lut_rgb + ((b0 * N + g0) * N + r1) * 3;
        const float* c010 = lut_rgb + ((b0 * N + g1) * N + r0) * 3;
        const float* c110 = lut_rgb + ((b0 * N + g1) * N + r1) * 3;
        const float* c001 = lut_rgb + ((b1 * N + g0) * N + r0) * 3;
        const float* c101 = lut_rgb + ((b1 * N + g0) * N + r1) * 3;
        const float* c011 = lut_rgb + ((b1 * N + g1) * N + r0) * 3;
        const float* c111 = lut_rgb + ((b1 * N + g1) * N + r1) * 3;

        /* Standard 6-tetrahedra decomposition along the (0,0,0)->(1,1,1) neutral diagonal */
        float out_rgb[3];
        for (int c = 0; c < 3; ++c) {
            float v;
            if (dr >= dg) {
                if (dg >= db) {
                    v = (1.0f - dr) * c000[c] + (dr - dg) * c100[c] + (dg - db) * c110[c] + db * c111[c];
                } else if (dr >= db) {
                    v = (1.0f - dr) * c000[c] + (dr - db) * c100[c] + (db - dg) * c101[c] + dg * c111[c];
                } else {
                    v = (1.0f - db) * c000[c] + (db - dr) * c001[c] + (dr - dg) * c101[c] + dg * c111[c];
                }
            } else {
                if (db >= dg) {
                    v = (1.0f - db) * c000[c] + (db - dg) * c001[c] + (dg - dr) * c011[c] + dr * c111[c];
                } else if (db >= dr) {
                    v = (1.0f - dg) * c000[c] + (dg - db) * c010[c] + (db - dr) * c011[c] + dr * c111[c];
                } else {
                    v = (1.0f - dg) * c000[c] + (dg - dr) * c010[c] + (dr - db) * c110[c] + db * c111[c];
                }
            }
            out_rgb[c] = clampf01(v) * 255.0f;
        }

        float nr = (float)r8 + (out_rgb[0] - (float)r8) * m_w;
        float ng = (float)g8 + (out_rgb[1] - (float)g8) * m_w;
        float nb = (float)b8 + (out_rgb[2] - (float)b8) * m_w;
        uint32_t rr = (uint32_t)i32_clamp((int32_t)(nr + 0.5f), 0, 255);
        uint32_t gg = (uint32_t)i32_clamp((int32_t)(ng + 0.5f), 0, 255);
        uint32_t bb = (uint32_t)i32_clamp((int32_t)(nb + 0.5f), 0, 255);
        pixels[i] = (a << 24) | (rr << 16) | (gg << 8) | bb;
    }
    return 0;
}

static inline float sel_color_delta(float comp_val, float cmy_adj, float k_adj, int32_t abs_mode) {
    /* Photoshop CMYK Selective Color formula on normalized RGB component comp_val in [0..1] */
    float inv = 1.0f - comp_val; /* ink density (C=1-R, M=1-G, Y=1-B) */
    float limit = (abs_mode != 0) ? 1.0f : (1.0f - inv);
    float d_ink = cmy_adj * limit + k_adj * (abs_mode != 0 ? 1.0f : (1.0f - inv));
    /* Actually in Photoshop Relative mode: positive ink adds up to (1-inv), negative removes up to inv */
    if (abs_mode == 0) {
        float c_d = (cmy_adj >= 0.0f) ? (cmy_adj * (1.0f - inv)) : (cmy_adj * inv);
        float k_d = (k_adj >= 0.0f) ? (k_adj * (1.0f - inv)) : (k_adj * inv);
        d_ink = c_d + k_d;
    } else {
        d_ink = cmy_adj + k_adj;
    }
    return -d_ink; /* more ink = less RGB reflectance */
}

ZANPS_API void zanps_selective_color(
    uint32_t* pixels,
    int32_t count,
    int32_t range_idx,
    int32_t cyan,
    int32_t magenta,
    int32_t yellow,
    int32_t black,
    int32_t absolute_mode,
    const uint8_t* sel_mask)
{
    if (!pixels || count <= 0 || range_idx < 0 || range_idx > 8) return;
    float fc = (float)i32_clamp(cyan, -100, 100) / 100.0f;
    float fm = (float)i32_clamp(magenta, -100, 100) / 100.0f;
    float fy = (float)i32_clamp(yellow, -100, 100) / 100.0f;
    float fk = (float)i32_clamp(black, -100, 100) / 100.0f;
    if (fc == 0.0f && fm == 0.0f && fy == 0.0f && fk == 0.0f) return;

    for (int32_t i = 0; i < count; ++i) {
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) continue;
        float m_w = 1.0f;
        if (sel_mask) {
            uint32_t m = sel_mask[i];
            if (m == 0u) continue;
            m_w = (float)m / 255.0f;
        }
        float r = (float)((p >> 16) & 0xFFu) / 255.0f;
        float g = (float)((p >> 8) & 0xFFu) / 255.0f;
        float b = (float)(p & 0xFFu) / 255.0f;

        float mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
        float mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
        float md = r + g + b - mx - mn;

        float w = 0.0f;
        switch (range_idx) {
            case 0: /* Reds */     if (r == mx) w = mx - md; break;
            case 1: /* Yellows */  if (b == mn) w = md - mn; break;
            case 2: /* Greens */   if (g == mx) w = mx - md; break;
            case 3: /* Cyans */    if (r == mn) w = md - mn; break;
            case 4: /* Blues */    if (b == mx) w = mx - md; break;
            case 5: /* Magentas */ if (g == mn) w = md - mn; break;
            case 6: /* Whites */   if (mn > 0.5f) w = (mn - 0.5f) * 2.0f; break;
            case 7: /* Neutrals */ w = 1.0f - fabsf(mx - 0.5f) - fabsf(mn - 0.5f); break;
            case 8: /* Blacks */   if (mx < 0.5f) w = (0.5f - mx) * 2.0f; break;
            default: break;
        }
        if (w <= 0.0f) continue;
        w = clampf01(w) * m_w;

        float nr = clampf01(r + sel_color_delta(r, fc, fk, absolute_mode) * w);
        float ng = clampf01(g + sel_color_delta(g, fm, fk, absolute_mode) * w);
        float nb = clampf01(b + sel_color_delta(b, fy, fk, absolute_mode) * w);
        uint32_t rr = (uint32_t)i32_clamp((int32_t)(nr * 255.0f + 0.5f), 0, 255);
        uint32_t gg = (uint32_t)i32_clamp((int32_t)(ng * 255.0f + 0.5f), 0, 255);
        uint32_t bb = (uint32_t)i32_clamp((int32_t)(nb * 255.0f + 0.5f), 0, 255);
        pixels[i] = (a << 24) | (rr << 16) | (gg << 8) | bb;
    }
}

ZANPS_API int32_t zanps_clarity_texture(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t clarity,
    int32_t texture,
    const uint8_t* sel_mask)
{
    if (!pixels || w <= 0 || h <= 0) return -1;
    int32_t cl = i32_clamp(clarity, -100, 100);
    int32_t tx = i32_clamp(texture, -100, 100);
    if (cl == 0 && tx == 0) return 0;

    size_t count = (size_t)w * (size_t)h;
    uint8_t* luma = (uint8_t*)malloc(count);
    uint8_t* blur_fine = tx != 0 ? (uint8_t*)malloc(count) : NULL;
    uint8_t* blur_mid = cl != 0 ? (uint8_t*)malloc(count) : NULL;
    if (!luma || (tx != 0 && !blur_fine) || (cl != 0 && !blur_mid)) {
        free(luma); free(blur_fine); free(blur_mid);
        return -1;
    }

    for (size_t i = 0; i < count; ++i) {
        uint32_t p = pixels[i];
        uint32_t r = (p >> 16) & 0xFFu;
        uint32_t g = (p >> 8) & 0xFFu;
        uint32_t b = p & 0xFFu;
        luma[i] = (uint8_t)((77u * r + 150u * g + 29u * b) >> 8);
    }

    if (blur_fine) {
        memcpy(blur_fine, luma, count);
        zanps_feather_mask(blur_fine, w, h, 2);
    }
    if (blur_mid) {
        memcpy(blur_mid, luma, count);
        int32_t mid_rad = i32_clamp((w < h ? w : h) / 16, 4, 20);
        zanps_feather_mask(blur_mid, w, h, mid_rad);
    }

    float f_tx = (float)tx / 100.0f * 1.15f;
    float f_cl = (float)cl / 100.0f * 1.35f;

    for (size_t i = 0; i < count; ++i) {
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) continue;
        float m_w = 1.0f;
        if (sel_mask) {
            uint32_t m = sel_mask[i];
            if (m == 0u) continue;
            m_w = (float)m / 255.0f;
        }
        float y0 = (float)luma[i];
        float yn = y0 / 255.0f;
        float mid_bell = 4.0f * yn * (1.0f - yn); /* peaks at midtones, protects blacks/whites */
        float delta = 0.0f;
        if (blur_fine) {
            delta += (y0 - (float)blur_fine[i]) * f_tx * (0.35f + 0.65f * mid_bell);
        }
        if (blur_mid) {
            delta += (y0 - (float)blur_mid[i]) * f_cl * mid_bell;
        }
        delta *= m_w;

        int32_t r = (int32_t)((p >> 16) & 0xFFu) + (int32_t)lroundf(delta);
        int32_t g = (int32_t)((p >> 8) & 0xFFu) + (int32_t)lroundf(delta);
        int32_t b = (int32_t)(p & 0xFFu) + (int32_t)lroundf(delta);
        pixels[i] = (a << 24)
            | ((uint32_t)i32_clamp(r, 0, 255) << 16)
            | ((uint32_t)i32_clamp(g, 0, 255) << 8)
            | (uint32_t)i32_clamp(b, 0, 255);
    }

    free(luma);
    free(blur_fine);
    free(blur_mid);
    return 0;
}

static inline float hue_to_rgb_c(float p, float q, float t) {
    if (t < 0.0f) t += 1.0f;
    if (t > 1.0f) t -= 1.0f;
    if (t < 1.0f / 6.0f) return p + (q - p) * 6.0f * t;
    if (t < 0.5f) return q;
    if (t < 2.0f / 3.0f) return p + (q - p) * (2.0f / 3.0f - t) * 6.0f;
    return p;
}

ZANPS_API void zanps_hsl_8band(
    uint32_t* pixels,
    int32_t count,
    const int32_t* hue_8,
    const int32_t* sat_8,
    const int32_t* lum_8,
    const uint8_t* sel_mask)
{
    if (!pixels || count <= 0 || !hue_8 || !sat_8 || !lum_8) return;
    /* Camera Raw 8 perceptual hue band centers (degrees) */
    static const float centers[8] = { 0.0f, 30.0f, 60.0f, 120.0f, 180.0f, 240.0f, 275.0f, 315.0f };
    float dh[8], ds[8], dl[8];
    int any = 0;
    for (int k = 0; k < 8; ++k) {
        dh[k] = (float)i32_clamp(hue_8[k], -100, 100) * 0.6f; /* +/- 60 deg */
        ds[k] = (float)i32_clamp(sat_8[k], -100, 100) / 100.0f;
        dl[k] = (float)i32_clamp(lum_8[k], -100, 100) / 200.0f; /* +/- 0.5 L */
        if (dh[k] != 0.0f || ds[k] != 0.0f || dl[k] != 0.0f) any = 1;
    }
    if (!any) return;

    for (int32_t i = 0; i < count; ++i) {
        uint32_t p = pixels[i];
        uint32_t a = (p >> 24) & 0xFFu;
        if (a == 0u) continue;
        float m_w = 1.0f;
        if (sel_mask) {
            uint32_t m = sel_mask[i];
            if (m == 0u) continue;
            m_w = (float)m / 255.0f;
        }
        float r = (float)((p >> 16) & 0xFFu) / 255.0f;
        float g = (float)((p >> 8) & 0xFFu) / 255.0f;
        float b = (float)(p & 0xFFu) / 255.0f;

        float mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
        float mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
        float d = mx - mn;
        float l = 0.5f * (mx + mn);
        if (d < 1e-4f) continue; /* neutral gray unaffected by hue-targeted HSL bands */

        float s = (l > 0.5f) ? (d / (2.0f - mx - mn)) : (d / (mx + mn));
        float h_deg = 0.0f;
        if (mx == r) {
            h_deg = 60.0f * fmodf((g - b) / d + 6.0f, 6.0f);
        } else if (mx == g) {
            h_deg = 60.0f * ((b - r) / d + 2.0f);
        } else {
            h_deg = 60.0f * ((r - g) / d + 4.0f);
        }
        if (h_deg < 0.0f) h_deg += 360.0f;
        if (h_deg >= 360.0f) h_deg -= 360.0f;

        /* Find bracketing adjacent bands for smooth partition-of-unity interpolation */
        int b0 = 7, b1 = 0;
        float t = 0.0f;
        for (int k = 0; k < 8; ++k) {
            int kn = (k + 1) & 7;
            float c0 = centers[k];
            float c1 = (kn == 0) ? 360.0f : centers[kn];
            if (h_deg >= c0 && h_deg < c1) {
                b0 = k;
                b1 = kn;
                t = (h_deg - c0) / (c1 - c0);
                break;
            }
        }
        float w0 = 1.0f - t;
        float w1 = t;
        /* Smooth chroma ramp so near-neutral grays don't snap abruptly */
        float chroma_gate = clampf01(s * 4.0f) * m_w;

        float h_shift = (dh[b0] * w0 + dh[b1] * w1) * chroma_gate;
        float s_shift = (ds[b0] * w0 + ds[b1] * w1) * chroma_gate;
        float l_shift = (dl[b0] * w0 + dl[b1] * w1) * chroma_gate;

        float nh = fmodf(h_deg + h_shift + 360.0f, 360.0f) / 360.0f;
        float ns = (s_shift >= 0.0f) ? (s + (1.0f - s) * s_shift) : (s * (1.0f + s_shift));
        ns = clampf01(ns);
        float nl = clampf01(l + l_shift);

        float nr, ng, nb;
        if (ns < 1e-5f) {
            nr = ng = nb = nl;
        } else {
            float q = (nl < 0.5f) ? (nl * (1.0f + ns)) : (nl + ns - nl * ns);
            float pp = 2.0f * nl - q;
            nr = hue_to_rgb_c(pp, q, nh + 1.0f / 3.0f);
            ng = hue_to_rgb_c(pp, q, nh);
            nb = hue_to_rgb_c(pp, q, nh - 1.0f / 3.0f);
        }
        uint32_t rr = (uint32_t)i32_clamp((int32_t)(nr * 255.0f + 0.5f), 0, 255);
        uint32_t gg = (uint32_t)i32_clamp((int32_t)(ng * 255.0f + 0.5f), 0, 255);
        uint32_t bb = (uint32_t)i32_clamp((int32_t)(nb * 255.0f + 0.5f), 0, 255);
        pixels[i] = (a << 24) | (rr << 16) | (gg << 8) | bb;
    }
}

ZANPS_API int32_t zanps_decontaminate_colors(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t amount_pct,
    int32_t radius,
    const uint8_t* sel_mask)
{
    if (!pixels || w <= 0 || h <= 0) return -1;
    int32_t amt = i32_clamp(amount_pct, 0, 100);
    int32_t rad = i32_clamp(radius, 1, 12);
    if (amt == 0) return 0;

    size_t total = (size_t)w * (size_t)h;
    uint32_t* src = (uint32_t*)malloc(total * sizeof(uint32_t));
    if (!src) return -1;
    memcpy(src, pixels, total * sizeof(uint32_t));

    float amt_f = (float)amt / 100.0f;
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            size_t idx = (size_t)y * (size_t)w + (size_t)x;
            uint32_t px = src[idx];
            uint32_t a = (px >> 24) & 0xFFu;
            if (a == 0u || a >= 245u) continue;
            float sm = 1.0f;
            if (sel_mask) {
                uint8_t mv = sel_mask[idx];
                if (mv == 0u) continue;
                sm = (float)mv / 255.0f;
            }

            float sum_w = 0.0f, sum_r = 0.0f, sum_g = 0.0f, sum_b = 0.0f;
            int32_t y0 = y - rad; if (y0 < 0) y0 = 0;
            int32_t y1 = y + rad; if (y1 >= h) y1 = h - 1;
            int32_t x0 = x - rad; if (x0 < 0) x0 = 0;
            int32_t x1 = x + rad; if (x1 >= w) x1 = w - 1;

            for (int32_t ny = y0; ny <= y1; ++ny) {
                int32_t dy = ny - y;
                for (int32_t nx = x0; nx <= x1; ++nx) {
                    int32_t dx = nx - x;
                    int32_t d2 = dx * dx + dy * dy;
                    if (d2 == 0 || d2 > rad * rad) continue;
                    uint32_t np = src[(size_t)ny * (size_t)w + (size_t)nx];
                    uint32_t na = (np >> 24) & 0xFFu;
                    if (na <= a + 12u || na < 160u) continue;
                    float af = (float)na / 255.0f;
                    float wt = (af * af * af) / ((float)d2 + 0.5f);
                    sum_w += wt;
                    sum_r += (float)((np >> 16) & 0xFFu) * wt;
                    sum_g += (float)((np >> 8) & 0xFFu) * wt;
                    sum_b += (float)(np & 0xFFu) * wt;
                }
            }
            if (sum_w <= 1e-6f) continue;

            float er = sum_r / sum_w;
            float eg = sum_g / sum_w;
            float eb = sum_b / sum_w;
            float r = (float)((px >> 16) & 0xFFu);
            float g = (float)((px >> 8) & 0xFFu);
            float b = (float)(px & 0xFFu);
            float edge_factor = 1.0f - ((float)a / 255.0f);
            float t = amt_f * sm * (0.35f + 0.65f * edge_factor);
            if (t > 1.0f) t = 1.0f;

            uint32_t rr = (uint32_t)i32_clamp((int32_t)(r + (er - r) * t + 0.5f), 0, 255);
            uint32_t gg = (uint32_t)i32_clamp((int32_t)(g + (eg - g) * t + 0.5f), 0, 255);
            uint32_t bb = (uint32_t)i32_clamp((int32_t)(b + (eb - b) * t + 0.5f), 0, 255);
            pixels[idx] = (a << 24) | (rr << 16) | (gg << 8) | bb;
        }
    }
    free(src);
    return 0;
}

ZANPS_API void zanps_brush_sponge_dab(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t cx,
    int32_t cy,
    int32_t radius,
    int32_t hardness,
    int32_t flow_pct,
    int32_t saturate_mode,
    const uint8_t* sel_mask)
{
    if (!pixels || w <= 0 || h <= 0 || radius <= 0) return;
    float flow = (float)i32_clamp(flow_pct, 1, 100) / 100.0f;
    float hard = (float)i32_clamp(hardness, 0, 100) / 100.0f;
    float rad_f = (float)radius;
    int32_t x0 = cx - radius; if (x0 < 0) x0 = 0;
    int32_t y0 = cy - radius; if (y0 < 0) y0 = 0;
    int32_t x1 = cx + radius; if (x1 >= w) x1 = w - 1;
    int32_t y1 = cy + radius; if (y1 >= h) y1 = h - 1;

    for (int32_t y = y0; y <= y1; ++y) {
        float dy = (float)(y - cy);
        for (int32_t x = x0; x <= x1; ++x) {
            float dx = (float)(x - cx);
            float dist = sqrtf(dx * dx + dy * dy);
            if (dist > rad_f) continue;
            float norm = dist / rad_f;
            float falloff = 1.0f;
            if (norm > hard && hard < 0.999f) {
                float u = (norm - hard) / (1.0f - hard);
                falloff = 1.0f - u * u * (3.0f - 2.0f * u);
            }
            size_t idx = (size_t)y * (size_t)w + (size_t)x;
            uint32_t px = pixels[idx];
            uint32_t a = (px >> 24) & 0xFFu;
            if (a == 0u) continue;
            float sm = 1.0f;
            if (sel_mask) {
                uint8_t mv = sel_mask[idx];
                if (mv == 0u) continue;
                sm = (float)mv / 255.0f;
            }
            float w_eff = falloff * flow * sm;
            if (w_eff <= 0.0f) continue;

            float r = (float)((px >> 16) & 0xFFu);
            float g = (float)((px >> 8) & 0xFFu);
            float b = (float)(px & 0xFFu);
            float luma = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            float factor = (saturate_mode != 0) ? (1.0f + w_eff * 1.25f) : (1.0f - w_eff);
            uint32_t rr = (uint32_t)i32_clamp((int32_t)(luma + (r - luma) * factor + 0.5f), 0, 255);
            uint32_t gg = (uint32_t)i32_clamp((int32_t)(luma + (g - luma) * factor + 0.5f), 0, 255);
            uint32_t bb = (uint32_t)i32_clamp((int32_t)(luma + (b - luma) * factor + 0.5f), 0, 255);
            pixels[idx] = (a << 24) | (rr << 16) | (gg << 8) | bb;
        }
    }
}

static void build_box_sat(
    const uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t bx0,
    int32_t by0,
    int32_t bw,
    int32_t bh,
    int64_t* sat_r,
    int64_t* sat_g,
    int64_t* sat_b)
{
    int32_t sw = bw + 1;
    memset(sat_r, 0, (size_t)sw * (size_t)(bh + 1) * sizeof(int64_t));
    memset(sat_g, 0, (size_t)sw * (size_t)(bh + 1) * sizeof(int64_t));
    memset(sat_b, 0, (size_t)sw * (size_t)(bh + 1) * sizeof(int64_t));
    for (int32_t ly = 0; ly < bh; ++ly) {
        int32_t py = i32_clamp(by0 + ly, 0, h - 1);
        int64_t row_r = 0, row_g = 0, row_b = 0;
        for (int32_t lx = 0; lx < bw; ++lx) {
            int32_t px = i32_clamp(bx0 + lx, 0, w - 1);
            uint32_t c = pixels[(size_t)py * (size_t)w + (size_t)px];
            row_r += (int64_t)((c >> 16) & 0xFFu);
            row_g += (int64_t)((c >> 8) & 0xFFu);
            row_b += (int64_t)(c & 0xFFu);
            size_t cur = (size_t)(ly + 1) * (size_t)sw + (size_t)(lx + 1);
            size_t up  = (size_t)ly * (size_t)sw + (size_t)(lx + 1);
            sat_r[cur] = sat_r[up] + row_r;
            sat_g[cur] = sat_g[up] + row_g;
            sat_b[cur] = sat_b[up] + row_b;
        }
    }
}

static void query_box_sat(
    const int64_t* sat,
    int32_t sw,
    int32_t x0,
    int32_t y0,
    int32_t x1,
    int32_t y1,
    float* out_avg)
{
    int64_t s = sat[(size_t)(y1 + 1) * (size_t)sw + (size_t)(x1 + 1)]
              - sat[(size_t)y0 * (size_t)sw + (size_t)(x1 + 1)]
              - sat[(size_t)(y1 + 1) * (size_t)sw + (size_t)x0]
              + sat[(size_t)y0 * (size_t)sw + (size_t)x0];
    int32_t cnt = (x1 - x0 + 1) * (y1 - y0 + 1);
    *out_avg = (cnt > 0) ? ((float)s / (float)cnt) : 0.0f;
}

ZANPS_API int32_t zanps_brush_heal_freq_dab(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t src_x,
    int32_t src_y,
    int32_t dst_x,
    int32_t dst_y,
    int32_t radius,
    int32_t hardness,
    int32_t flow_pct,
    const uint8_t* sel_mask)
{
    if (!pixels || w <= 0 || h <= 0 || radius <= 0) return -1;
    int32_t rad = i32_clamp(radius, 1, 256);
    int32_t lf_r = i32_clamp(rad / 2, 2, 16);
    float flow = (float)i32_clamp(flow_pct, 1, 100) / 100.0f;
    float hard = (float)i32_clamp(hardness, 0, 100) / 100.0f;
    float rad_f = (float)rad;

    int32_t bw = 2 * (rad + lf_r) + 1;
    int32_t bh = bw;
    int32_t sw = bw + 1;
    size_t sat_sz = (size_t)sw * (size_t)(bh + 1);
    int64_t* s_sat_r = (int64_t*)malloc(sat_sz * sizeof(int64_t));
    int64_t* s_sat_g = (int64_t*)malloc(sat_sz * sizeof(int64_t));
    int64_t* s_sat_b = (int64_t*)malloc(sat_sz * sizeof(int64_t));
    int64_t* d_sat_r = (int64_t*)malloc(sat_sz * sizeof(int64_t));
    int64_t* d_sat_g = (int64_t*)malloc(sat_sz * sizeof(int64_t));
    int64_t* d_sat_b = (int64_t*)malloc(sat_sz * sizeof(int64_t));
    uint32_t* src_patch = (uint32_t*)malloc((size_t)(2 * rad + 1) * (size_t)(2 * rad + 1) * sizeof(uint32_t));
    if (!s_sat_r || !s_sat_g || !s_sat_b || !d_sat_r || !d_sat_g || !d_sat_b || !src_patch) {
        free(s_sat_r); free(s_sat_g); free(s_sat_b);
        free(d_sat_r); free(d_sat_g); free(d_sat_b);
        free(src_patch);
        return -1;
    }

    int32_t sbx0 = src_x - rad - lf_r;
    int32_t sby0 = src_y - rad - lf_r;
    int32_t dbx0 = dst_x - rad - lf_r;
    int32_t dby0 = dst_y - rad - lf_r;
    build_box_sat(pixels, w, h, sbx0, sby0, bw, bh, s_sat_r, s_sat_g, s_sat_b);
    build_box_sat(pixels, w, h, dbx0, dby0, bw, bh, d_sat_r, d_sat_g, d_sat_b);

    int32_t pw = 2 * rad + 1;
    for (int32_t dy = -rad; dy <= rad; ++dy) {
        int32_t sy = i32_clamp(src_y + dy, 0, h - 1);
        for (int32_t dx = -rad; dx <= rad; ++dx) {
            int32_t sx = i32_clamp(src_x + dx, 0, w - 1);
            src_patch[(size_t)(dy + rad) * (size_t)pw + (size_t)(dx + rad)] = pixels[(size_t)sy * (size_t)w + (size_t)sx];
        }
    }

    for (int32_t dy = -rad; dy <= rad; ++dy) {
        int32_t py = dst_y + dy;
        if (py < 0 || py >= h) continue;
        int32_t ly = dy + rad + lf_r;
        for (int32_t dx = -rad; dx <= rad; ++dx) {
            int32_t px = dst_x + dx;
            if (px < 0 || px >= w) continue;
            float dist = sqrtf((float)(dx * dx + dy * dy));
            if (dist > rad_f) continue;
            float norm = dist / rad_f;
            float falloff = 1.0f;
            if (norm > hard && hard < 0.999f) {
                float u = (norm - hard) / (1.0f - hard);
                falloff = 1.0f - u * u * (3.0f - 2.0f * u);
            }
            size_t idx = (size_t)py * (size_t)w + (size_t)px;
            float sm = 1.0f;
            if (sel_mask) {
                uint8_t mv = sel_mask[idx];
                if (mv == 0u) continue;
                sm = (float)mv / 255.0f;
            }
            float w_eff = falloff * flow * sm;
            if (w_eff <= 0.0f) continue;

            int32_t lx = dx + rad + lf_r;
            float sl_r, sl_g, sl_b, dl_r, dl_g, dl_b;
            query_box_sat(s_sat_r, sw, lx - lf_r, ly - lf_r, lx + lf_r, ly + lf_r, &sl_r);
            query_box_sat(s_sat_g, sw, lx - lf_r, ly - lf_r, lx + lf_r, ly + lf_r, &sl_g);
            query_box_sat(s_sat_b, sw, lx - lf_r, ly - lf_r, lx + lf_r, ly + lf_r, &sl_b);
            query_box_sat(d_sat_r, sw, lx - lf_r, ly - lf_r, lx + lf_r, ly + lf_r, &dl_r);
            query_box_sat(d_sat_g, sw, lx - lf_r, ly - lf_r, lx + lf_r, ly + lf_r, &dl_g);
            query_box_sat(d_sat_b, sw, lx - lf_r, ly - lf_r, lx + lf_r, ly + lf_r, &dl_b);

            uint32_t sc = src_patch[(size_t)(dy + rad) * (size_t)pw + (size_t)(dx + rad)];
            uint32_t dc = pixels[idx];
            uint32_t da = (dc >> 24) & 0xFFu;
            if (da == 0u) continue;
            float sr = (float)((sc >> 16) & 0xFFu);
            float sg = (float)((sc >> 8) & 0xFFu);
            float sb = (float)(sc & 0xFFu);
            float dr = (float)((dc >> 16) & 0xFFu);
            float dg = (float)((dc >> 8) & 0xFFu);
            float db = (float)(dc & 0xFFu);

            /* Frequency separation: dst_low + (src - src_low) */
            float hr = dl_r + (sr - sl_r);
            float hg = dl_g + (sg - sl_g);
            float hb = dl_b + (sb - sl_b);
            uint32_t rr = (uint32_t)i32_clamp((int32_t)(dr + (hr - dr) * w_eff + 0.5f), 0, 255);
            uint32_t gg = (uint32_t)i32_clamp((int32_t)(dg + (hg - dg) * w_eff + 0.5f), 0, 255);
            uint32_t bb = (uint32_t)i32_clamp((int32_t)(db + (hb - db) * w_eff + 0.5f), 0, 255);
            pixels[idx] = (da << 24) | (rr << 16) | (gg << 8) | bb;
        }
    }

    free(s_sat_r); free(s_sat_g); free(s_sat_b);
    free(d_sat_r); free(d_sat_g); free(d_sat_b);
    free(src_patch);
    return 0;
}

ZANPS_API int32_t zanps_clipboard_write_argb(
    const uint32_t* pixels,
    int32_t w,
    int32_t h)
{
    if (!pixels || w <= 0 || h <= 0 || w > 16384 || h > 16384) return -1;
#ifdef _WIN32
    size_t pixel_bytes = (size_t)w * (size_t)h * 4u;
    size_t total_bytes = sizeof(BITMAPV5HEADER) + pixel_bytes;
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, total_bytes);
    if (!hMem) return -1;
    uint8_t* mem = (uint8_t*)GlobalLock(hMem);
    if (!mem) {
        GlobalFree(hMem);
        return -1;
    }
    memset(mem, 0, sizeof(BITMAPV5HEADER));
    BITMAPV5HEADER* hdr = (BITMAPV5HEADER*)mem;
    hdr->bV5Size = (DWORD)sizeof(BITMAPV5HEADER);
    hdr->bV5Width = (LONG)w;
    hdr->bV5Height = (LONG)h; /* bottom-up DIB for universal Windows app compatibility */
    hdr->bV5Planes = 1;
    hdr->bV5BitCount = 32;
    hdr->bV5Compression = BI_BITFIELDS;
    hdr->bV5SizeImage = (DWORD)pixel_bytes;
    hdr->bV5RedMask = 0x00FF0000u;
    hdr->bV5GreenMask = 0x0000FF00u;
    hdr->bV5BlueMask = 0x000000FFu;
    hdr->bV5AlphaMask = 0xFF000000u;
    hdr->bV5CSType = 0x73524742u; /* LCS_sRGB ('sRGB') without -Wmultichar */
    hdr->bV5Intent = LCS_GM_IMAGES;

    uint32_t* dst = (uint32_t*)(mem + sizeof(BITMAPV5HEADER));
    for (int32_t y = 0; y < h; ++y) {
        const uint32_t* src_row = pixels + (size_t)(h - 1 - y) * (size_t)w;
        memcpy(dst + (size_t)y * (size_t)w, src_row, (size_t)w * 4u);
    }
    GlobalUnlock(hMem);

    if (!OpenClipboard(NULL)) {
        GlobalFree(hMem);
        return -1;
    }
    EmptyClipboard();
    if (!SetClipboardData(CF_DIBV5, hMem)) {
        CloseClipboard();
        GlobalFree(hMem);
        return -1;
    }
    CloseClipboard();
    return 0;
#else
    (void)pixels; (void)w; (void)h;
    return -1;
#endif
}

ZANPS_API int32_t zanps_clipboard_read_argb(
    uint32_t* out_pixels,
    int32_t max_pixels,
    int32_t* out_w,
    int32_t* out_h)
{
    if (!out_w || !out_h) return -1;
    *out_w = 0;
    *out_h = 0;
#ifdef _WIN32
    if (!OpenClipboard(NULL)) return -1;
    HANDLE hData = GetClipboardData(CF_DIBV5);
    if (!hData) hData = GetClipboardData(CF_DIB);
    if (!hData) {
        CloseClipboard();
        return -1;
    }
    const uint8_t* base = (const uint8_t*)GlobalLock(hData);
    if (!base) {
        CloseClipboard();
        return -1;
    }
    SIZE_T avail = GlobalSize(hData);
    if (avail < sizeof(BITMAPINFOHEADER)) {
        GlobalUnlock(hData);
        CloseClipboard();
        return -1;
    }
    const BITMAPINFOHEADER* bih = (const BITMAPINFOHEADER*)base;
    int32_t w = (int32_t)bih->biWidth;
    int32_t raw_h = (int32_t)bih->biHeight;
    int32_t top_down = (raw_h < 0);
    int32_t h = top_down ? -raw_h : raw_h;
    uint16_t bpp = bih->biBitCount;
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384 || (bpp != 32 && bpp != 24)) {
        GlobalUnlock(hData);
        CloseClipboard();
        return -1;
    }
    *out_w = w;
    *out_h = h;
    if (!out_pixels) {
        GlobalUnlock(hData);
        CloseClipboard();
        return 0;
    }
    if (max_pixels < w * h) {
        GlobalUnlock(hData);
        CloseClipboard();
        return -1;
    }

    size_t hdr_size = (size_t)bih->biSize;
    if (bih->biCompression == BI_BITFIELDS && hdr_size == sizeof(BITMAPINFOHEADER)) {
        hdr_size += 12u;
    }
    size_t stride = (bpp == 32) ? ((size_t)w * 4u) : ((((size_t)w * 3u) + 3u) & ~(size_t)3u);
    if (hdr_size + stride * (size_t)h > avail) {
        GlobalUnlock(hData);
        CloseClipboard();
        return -1;
    }

    const uint8_t* src_bits = base + hdr_size;
    int32_t has_alpha_mask = (bih->biSize >= sizeof(BITMAPV4HEADER)
        && ((const BITMAPV4HEADER*)base)->bV4AlphaMask != 0u);
    for (int32_t y = 0; y < h; ++y) {
        int32_t sy = top_down ? y : (h - 1 - y);
        const uint8_t* row = src_bits + (size_t)sy * stride;
        uint32_t* dst = out_pixels + (size_t)y * (size_t)w;
        if (bpp == 32) {
            const uint32_t* s32 = (const uint32_t*)row;
            if (has_alpha_mask) {
                memcpy(dst, s32, (size_t)w * 4u);
            } else {
                for (int32_t x = 0; x < w; ++x) {
                    dst[x] = s32[x] | 0xFF000000u;
                }
            }
        } else {
            for (int32_t x = 0; x < w; ++x) {
                uint32_t b = row[x * 3 + 0];
                uint32_t g = row[x * 3 + 1];
                uint32_t r = row[x * 3 + 2];
                dst[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
            }
        }
    }
    GlobalUnlock(hData);
    CloseClipboard();
    return 0;
#else
    (void)out_pixels; (void)max_pixels;
    return -1;
#endif
}

static inline float srgb_to_lin_c(float v) {
    if (v <= 0.04045f) return v / 12.92f;
    return powf((v + 0.055f) / 1.055f, 2.4f);
}

static inline float lin_to_srgb_c(float v) {
    if (v <= 0.0f) return 0.0f;
    if (v >= 1.0f) return 1.0f;
    if (v <= 0.0031308f) return v * 12.92f;
    return 1.055f * powf(v, 1.0f / 2.4f) - 0.055f;
}

static inline float adobergb_to_lin_c(float v) {
    if (v <= 0.0f) return 0.0f;
    return powf(v, 563.0f / 256.0f);
}

static inline float lin_to_adobergb_c(float v) {
    if (v <= 0.0f) return 0.0f;
    if (v >= 1.0f) return 1.0f;
    return powf(v, 256.0f / 563.0f);
}

ZANPS_API void zanps_convert_colorspace(
    uint32_t* pixels,
    int32_t count,
    int32_t src_space,
    int32_t dst_space,
    const uint8_t* sel_mask)
{
    if (!pixels || count <= 0 || src_space == dst_space) return;
    int32_t ss = i32_clamp(src_space, 0, 2);
    int32_t ds = i32_clamp(dst_space, 0, 2);
    if (ss == ds) return;

    static const float TO_XYZ[3][9] = {
        /* 0: sRGB -> XYZ (D65) */
        { 0.4124564f, 0.3575761f, 0.1804375f,
          0.2126729f, 0.7151522f, 0.0721750f,
          0.0193339f, 0.1191920f, 0.9503041f },
        /* 1: Display-P3 -> XYZ (D65) */
        { 0.4865709f, 0.2656677f, 0.1982173f,
          0.2289746f, 0.6917385f, 0.0792869f,
          0.0000000f, 0.0451134f, 1.0439444f },
        /* 2: AdobeRGB(1998) -> XYZ (D65) */
        { 0.5767309f, 0.1855540f, 0.1881852f,
          0.2973769f, 0.6273491f, 0.0752741f,
          0.0270343f, 0.0706872f, 0.9911085f }
    };
    static const float FROM_XYZ[3][9] = {
        /* 0: XYZ -> sRGB */
        {  3.2404542f, -1.5371385f, -0.4985314f,
          -0.9692660f,  1.8760108f,  0.0415560f,
           0.0556434f, -0.2040259f,  1.0572252f },
        /* 1: XYZ -> Display-P3 */
        {  2.4934969f, -0.9313836f, -0.4027108f,
          -0.8294890f,  1.7626641f,  0.0236247f,
           0.0358458f, -0.0761724f,  0.9568845f },
        /* 2: XYZ -> AdobeRGB(1998) */
        {  2.0413690f, -0.5649464f, -0.3446944f,
          -0.9692660f,  1.8760108f,  0.0415560f,
           0.0134474f, -0.1183897f,  1.0154096f }
    };

    /* Pre-multiply 3x3 matrix M = FROM_XYZ[ds] * TO_XYZ[ss] */
    float m[9];
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            m[r * 3 + c] = FROM_XYZ[ds][r * 3 + 0] * TO_XYZ[ss][0 * 3 + c]
                         + FROM_XYZ[ds][r * 3 + 1] * TO_XYZ[ss][1 * 3 + c]
                         + FROM_XYZ[ds][r * 3 + 2] * TO_XYZ[ss][2 * 3 + c];
        }
    }

    for (int32_t i = 0; i < count; ++i) {
        uint32_t px = pixels[i];
        uint32_t a = (px >> 24) & 0xFFu;
        if (a == 0u) continue;
        float sm = 1.0f;
        if (sel_mask) {
            uint8_t mv = sel_mask[i];
            if (mv == 0u) continue;
            sm = (float)mv / 255.0f;
        }
        float r0 = (float)((px >> 16) & 0xFFu) / 255.0f;
        float g0 = (float)((px >> 8) & 0xFFu) / 255.0f;
        float b0 = (float)(px & 0xFFu) / 255.0f;

        float lr = (ss == 2) ? adobergb_to_lin_c(r0) : srgb_to_lin_c(r0);
        float lg = (ss == 2) ? adobergb_to_lin_c(g0) : srgb_to_lin_c(g0);
        float lb = (ss == 2) ? adobergb_to_lin_c(b0) : srgb_to_lin_c(b0);

        float dr = clampf01(m[0] * lr + m[1] * lg + m[2] * lb);
        float dg = clampf01(m[3] * lr + m[4] * lg + m[5] * lb);
        float db = clampf01(m[6] * lr + m[7] * lg + m[8] * lb);

        float er = (ds == 2) ? lin_to_adobergb_c(dr) : lin_to_srgb_c(dr);
        float eg = (ds == 2) ? lin_to_adobergb_c(dg) : lin_to_srgb_c(dg);
        float eb = (ds == 2) ? lin_to_adobergb_c(db) : lin_to_srgb_c(db);

        if (sm < 1.0f) {
            er = r0 + (er - r0) * sm;
            eg = g0 + (eg - g0) * sm;
            eb = b0 + (eb - b0) * sm;
        }
        uint32_t rr = (uint32_t)i32_clamp((int32_t)(er * 255.0f + 0.5f), 0, 255);
        uint32_t gg = (uint32_t)i32_clamp((int32_t)(eg * 255.0f + 0.5f), 0, 255);
        uint32_t bb = (uint32_t)i32_clamp((int32_t)(eb * 255.0f + 0.5f), 0, 255);
        pixels[i] = (a << 24) | (rr << 16) | (gg << 8) | bb;
    }
}

ZANPS_API int32_t zanps_cmyk_soft_proof(
    uint32_t* pixels,
    int32_t count,
    int32_t ink_limit_pct,
    int32_t show_gamut_warning,
    uint32_t warning_argb,
    const uint8_t* sel_mask)
{
    if (!pixels || count <= 0) return 0;
    float ink_limit = (float)i32_clamp(ink_limit_pct, 200, 400) / 100.0f;
    uint32_t wr = (warning_argb >> 16) & 0xFFu;
    uint32_t wg = (warning_argb >> 8) & 0xFFu;
    uint32_t wb = warning_argb & 0xFFu;
    int32_t oog_count = 0;

    for (int32_t i = 0; i < count; ++i) {
        uint32_t px = pixels[i];
        uint32_t a = (px >> 24) & 0xFFu;
        if (a == 0u) continue;
        float sm = 1.0f;
        if (sel_mask) {
            uint8_t mv = sel_mask[i];
            if (mv == 0u) continue;
            sm = (float)mv / 255.0f;
        }
        float r = (float)((px >> 16) & 0xFFu) / 255.0f;
        float g = (float)((px >> 8) & 0xFFu) / 255.0f;
        float b = (float)(px & 0xFFu) / 255.0f;

        /* Ideal CMY -> GCR Black generation -> Ink-limit clamp */
        float c0 = 1.0f - r;
        float m0 = 1.0f - g;
        float y0 = 1.0f - b;
        float k_raw = fminf(c0, fminf(m0, y0));
        float k = powf(k_raw, 1.35f) * 0.90f;
        float inv_k = (k < 0.999f) ? (1.0f / (1.0f - k)) : 1.0f;
        float c = clampf01((c0 - k) * inv_k);
        float m = clampf01((m0 - k) * inv_k);
        float y = clampf01((y0 - k) * inv_k);
        float tot = c + m + y + k;
        if (tot > ink_limit) {
            float sc = ink_limit / tot;
            c *= sc; m *= sc; y *= sc; k *= sc;
        }

        /* Coated offset press (FOGRA39-inspired) ink absorption model on paper white */
        float pr = 0.970f * (1.0f - 0.84f * c) * (1.0f - 0.14f * m) * (1.0f - 0.04f * y) * (1.0f - 0.86f * k) + 0.055f;
        float pg = 0.965f * (1.0f - 0.24f * c) * (1.0f - 0.80f * m) * (1.0f - 0.10f * y) * (1.0f - 0.86f * k) + 0.055f;
        float pb = 0.950f * (1.0f - 0.08f * c) * (1.0f - 0.30f * m) * (1.0f - 0.82f * y) * (1.0f - 0.85f * k) + 0.060f;
        pr = clampf01(pr); pg = clampf01(pg); pb = clampf01(pb);

        /* Detect out-of-gamut neon/high-chroma RGB colors that print shifts noticeably */
        float sat = fmaxf(r, fmaxf(g, b)) - fminf(r, fminf(g, b));
        float dr = r - pr, dg = g - pg, db = b - pb;
        float dist = sqrtf(dr * dr + dg * dg + db * db);
        int is_oog = (sat > 0.55f && dist > 0.22f);
        if (is_oog) {
            oog_count++;
            if (show_gamut_warning) {
                float tr = r + ((float)wr / 255.0f - r) * sm;
                float tg = g + ((float)wg / 255.0f - g) * sm;
                float tb = b + ((float)wb / 255.0f - b) * sm;
                pixels[i] = (a << 24)
                          | ((uint32_t)i32_clamp((int32_t)(tr * 255.0f + 0.5f), 0, 255) << 16)
                          | ((uint32_t)i32_clamp((int32_t)(tg * 255.0f + 0.5f), 0, 255) << 8)
                          | (uint32_t)i32_clamp((int32_t)(tb * 255.0f + 0.5f), 0, 255);
                continue;
            }
        }
        if (sm < 1.0f) {
            pr = r + (pr - r) * sm;
            pg = g + (pg - g) * sm;
            pb = b + (pb - b) * sm;
        }
        pixels[i] = (a << 24)
                  | ((uint32_t)i32_clamp((int32_t)(pr * 255.0f + 0.5f), 0, 255) << 16)
                  | ((uint32_t)i32_clamp((int32_t)(pg * 255.0f + 0.5f), 0, 255) << 8)
                  | (uint32_t)i32_clamp((int32_t)(pb * 255.0f + 0.5f), 0, 255);
    }
    return oog_count;
}

static inline float aces_filmic_c(float x) {
    float num = x * (2.51f * x + 0.03f);
    float den = x * (2.43f * x + 0.59f) + 0.14f;
    return clampf01(num / den);
}

ZANPS_API void zanps_hdr_tonemap(
    uint32_t* pixels,
    int32_t count,
    int32_t operator_mode,
    int32_t exposure_ev_x100,
    int32_t highlight_rolloff_pct,
    int32_t shadow_lift_pct,
    int32_t dither_on,
    const uint8_t* sel_mask)
{
    if (!pixels || count <= 0) return;
    int32_t mode = i32_clamp(operator_mode, 0, 2);
    float ev = (float)i32_clamp(exposure_ev_x100, -400, 400) / 100.0f;
    float gain = powf(2.0f, ev);
    float roll = (float)i32_clamp(highlight_rolloff_pct, 0, 100) / 100.0f;
    float lift = (float)i32_clamp(shadow_lift_pct, -50, 50) / 100.0f;
    float white_pt = 4.0f - 2.5f * roll; /* 1.5..4.0 */

    for (int32_t i = 0; i < count; ++i) {
        uint32_t px = pixels[i];
        uint32_t a = (px >> 24) & 0xFFu;
        if (a == 0u) continue;
        float sm = 1.0f;
        if (sel_mask) {
            uint8_t mv = sel_mask[i];
            if (mv == 0u) continue;
            sm = (float)mv / 255.0f;
        }
        float r0 = (float)((px >> 16) & 0xFFu) / 255.0f;
        float g0 = (float)((px >> 8) & 0xFFu) / 255.0f;
        float b0 = (float)(px & 0xFFu) / 255.0f;

        /* Linear-light float HDR pipeline */
        float lr = srgb_to_lin_c(r0) * gain;
        float lg = srgb_to_lin_c(g0) * gain;
        float lb = srgb_to_lin_c(b0) * gain;

        /* Shadow lift in linear light */
        if (lift != 0.0f) {
            float l_lum = 0.2126f * lr + 0.7152f * lg + 0.0722f * lb;
            float sh_w = 1.0f / (1.0f + l_lum * 6.0f);
            float add = lift * 0.18f * sh_w;
            lr = fmaxf(0.0f, lr + add);
            lg = fmaxf(0.0f, lg + add);
            lb = fmaxf(0.0f, lb + add);
        }

        float tr, tg, tb;
        if (mode == 0) {
            /* ACES Filmic */
            float s = 0.85f + 0.50f * roll;
            tr = aces_filmic_c(lr * s);
            tg = aces_filmic_c(lg * s);
            tb = aces_filmic_c(lb * s);
        } else if (mode == 1) {
            /* Reinhard Extended */
            float inv_w2 = 1.0f / (white_pt * white_pt);
            tr = clampf01(lr * (1.0f + lr * inv_w2) / (1.0f + lr));
            tg = clampf01(lg * (1.0f + lg * inv_w2) / (1.0f + lg));
            tb = clampf01(lb * (1.0f + lb * inv_w2) / (1.0f + lb));
        } else {
            /* AgX-inspired cinema roll-off: soft highlight desaturation toward white */
            float lum = 0.2126f * lr + 0.7152f * lg + 0.0722f * lb;
            float tlum = aces_filmic_c(lum * (0.9f + 0.35f * roll));
            float desat = clampf01((lum - 0.5f) * (0.45f + 0.55f * roll));
            float scale = (lum > 1e-5f) ? (tlum / lum) : 1.0f;
            tr = clampf01(lr * scale * (1.0f - desat) + tlum * desat);
            tg = clampf01(lg * scale * (1.0f - desat) + tlum * desat);
            tb = clampf01(lb * scale * (1.0f - desat) + tlum * desat);
        }

        float er = lin_to_srgb_c(tr);
        float eg = lin_to_srgb_c(tg);
        float eb = lin_to_srgb_c(tb);
        if (sm < 1.0f) {
            er = r0 + (er - r0) * sm;
            eg = g0 + (eg - g0) * sm;
            eb = b0 + (eb - b0) * sm;
        }

        /* Deterministic Triangular-PDF dithering (+/- 0.5 LSB) to prevent 8-bit banding */
        float dither = 0.0f;
        if (dither_on) {
            uint32_t h1 = (uint32_t)i * 747796405u + 2891336453u;
            h1 = ((h1 >> ((h1 >> 28u) + 4u)) ^ h1) * 277803737u;
            uint32_t h2 = h1 * 1664525u + 1013904223u;
            float u1 = (float)(h1 & 0xFFFFu) / 65535.0f;
            float u2 = (float)(h2 & 0xFFFFu) / 65535.0f;
            dither = (u1 - u2) * 0.5f;
        }
        uint32_t rr = (uint32_t)i32_clamp((int32_t)(er * 255.0f + 0.5f + dither), 0, 255);
        uint32_t gg = (uint32_t)i32_clamp((int32_t)(eg * 255.0f + 0.5f + dither), 0, 255);
        uint32_t bb = (uint32_t)i32_clamp((int32_t)(eb * 255.0f + 0.5f + dither), 0, 255);
        pixels[i] = (a << 24) | (rr << 16) | (gg << 8) | bb;
    }
}

ZANPS_API int32_t zanps_render_text_truetype(
    uint32_t* dst,
    int32_t w,
    int32_t h,
    const uint8_t* utf8_text,
    int32_t text_len,
    const uint8_t* utf8_font_name,
    int32_t font_name_len,
    int32_t x,
    int32_t y,
    int32_t font_size,
    uint32_t argb,
    int32_t bold,
    int32_t italic,
    int32_t align,
    int32_t line_height_pct)
{
    if (!dst || w <= 0 || h <= 0 || !utf8_text || text_len <= 0) return -1;
#ifdef _WIN32
    int32_t fsize = i32_clamp(font_size, 6, 512);
    int32_t lh_pct = i32_clamp(line_height_pct <= 0 ? 125 : line_height_pct, 80, 300);

    int wlen = MultiByteToWideChar(CP_UTF8, 0, (const char*)utf8_text, text_len, NULL, 0);
    if (wlen <= 0) return 0;
    wchar_t* wtext = (wchar_t*)malloc((size_t)(wlen + 1) * sizeof(wchar_t));
    if (!wtext) return -1;
    MultiByteToWideChar(CP_UTF8, 0, (const char*)utf8_text, text_len, wtext, wlen);
    wtext[wlen] = L'\0';

    wchar_t wface[LF_FACESIZE];
    memset(wface, 0, sizeof(wface));
    int flen = 0;
    if (utf8_font_name && font_name_len > 0) {
        flen = MultiByteToWideChar(CP_UTF8, 0, (const char*)utf8_font_name, font_name_len, wface, LF_FACESIZE - 1);
    }
    if (flen <= 0) {
        wcsncpy(wface, L"Microsoft YaHei UI", LF_FACESIZE - 1);
    }
    wface[LF_FACESIZE - 1] = L'\0';

    HDC hdc = CreateCompatibleDC(NULL);
    if (!hdc) {
        free(wtext);
        return -1;
    }

    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; /* top-down */
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* dib_void = NULL;
    HBITMAP hbmp = CreateDIBSection(hdc, &bmi, DIB_RGB_COLORS, &dib_void, NULL, 0);
    if (!hbmp || !dib_void) {
        if (hbmp) DeleteObject(hbmp);
        DeleteDC(hdc);
        free(wtext);
        return -1;
    }
    memset(dib_void, 0, (size_t)w * (size_t)h * 4u);

    HGDIOBJ old_bmp = SelectObject(hdc, hbmp);
    HFONT hfont = CreateFontW(
        -fsize, 0, 0, 0,
        bold ? FW_BOLD : FW_NORMAL,
        italic ? TRUE : FALSE,
        FALSE, FALSE,
        DEFAULT_CHARSET,
        OUT_TT_PRECIS,
        CLIP_DEFAULT_PRECIS,
        ANTIALIASED_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE,
        wface);
    if (!hfont) {
        SelectObject(hdc, old_bmp);
        DeleteObject(hbmp);
        DeleteDC(hdc);
        free(wtext);
        return -1;
    }
    HGDIOBJ old_font = SelectObject(hdc, hfont);

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(255, 255, 255));

    int32_t line_step = (fsize * lh_pct + 50) / 100;
    if (line_step < 1) line_step = 1;
    int32_t cur_y = y;
    int pos = 0;
    while (pos <= wlen) {
        int line_start = pos;
        while (pos < wlen && wtext[pos] != L'\n') pos++;
        int line_end = pos;
        if (line_end > line_start && wtext[line_end - 1] == L'\r') line_end--;
        int line_len = line_end - line_start;
        if (line_len > 0) {
            SIZE sz;
            sz.cx = 0;
            sz.cy = 0;
            GetTextExtentPoint32W(hdc, wtext + line_start, line_len, &sz);
            int32_t lx = x;
            if (align == 1) lx = x - (int32_t)(sz.cx / 2);
            else if (align == 2) lx = x - (int32_t)sz.cx;
            ExtTextOutW(hdc, lx, cur_y, 0, NULL, wtext + line_start, (UINT)line_len, NULL);
        }
        cur_y += line_step;
        if (pos >= wlen) break;
        pos++;
    }
    GdiFlush();

    uint32_t sa = (argb >> 24) & 0xFFu;
    uint32_t sr = (argb >> 16) & 0xFFu;
    uint32_t sg = (argb >> 8) & 0xFFu;
    uint32_t sb = argb & 0xFFu;
    const uint32_t* dib = (const uint32_t*)dib_void;
    size_t count = (size_t)w * (size_t)h;
    int32_t drawn = 0;

    for (size_t i = 0; i < count; ++i) {
        uint32_t gp = dib[i];
        uint32_t gr = (gp >> 16) & 0xFFu;
        uint32_t gg = (gp >> 8) & 0xFFu;
        uint32_t gb = gp & 0xFFu;
        uint32_t cov = gr > gg ? gr : gg;
        if (gb > cov) cov = gb;
        if (cov == 0u) continue;
        uint32_t ea = div255(sa * cov);
        if (ea == 0u) continue;
        drawn++;

        uint32_t dp = dst[i];
        uint32_t da = (dp >> 24) & 0xFFu;
        if (da == 0u || ea == 255u) {
            dst[i] = (ea << 24) | (sr << 16) | (sg << 8) | sb;
        } else {
            uint32_t inv_ea = 255u - ea;
            uint32_t out_a = ea + div255(da * inv_ea);
            if (out_a == 0u) {
                dst[i] = 0u;
            } else {
                uint32_t dr = (dp >> 16) & 0xFFu;
                uint32_t dg = (dp >> 8) & 0xFFu;
                uint32_t db = dp & 0xFFu;
                uint32_t da_scaled = div255(da * inv_ea);
                uint32_t nr = (sr * ea + dr * da_scaled + out_a / 2u) / out_a;
                uint32_t ng = (sg * ea + dg * da_scaled + out_a / 2u) / out_a;
                uint32_t nb = (sb * ea + db * da_scaled + out_a / 2u) / out_a;
                dst[i] = (out_a << 24) | (u32_clamp((int32_t)nr) << 16) | (u32_clamp((int32_t)ng) << 8) | u32_clamp((int32_t)nb);
            }
        }
    }

    SelectObject(hdc, old_font);
    SelectObject(hdc, old_bmp);
    DeleteObject(hfont);
    DeleteObject(hbmp);
    DeleteDC(hdc);
    free(wtext);
    return drawn;
#else
    (void)utf8_font_name;
    (void)font_name_len;
    (void)italic;
    return zanps_render_text_basic(dst, w, h, utf8_text, text_len, x, y, font_size, argb, bold, align, 0, line_height_pct);
#endif
}

static inline float sample_channel_bilinear_c(
    const uint32_t* src, int32_t w, int32_t h, float fx, float fy, int shift)
{
    if (fx < 0.0f || fy < 0.0f || fx > (float)(w - 1) || fy > (float)(h - 1)) {
        /* Clamp edge for clean border sampling if barely outside, or 0 for alpha outside */
        if (shift == 24 && (fx < -0.5f || fy < -0.5f || fx > (float)w - 0.5f || fy > (float)h - 0.5f)) {
            return 0.0f;
        }
        if (fx < 0.0f) fx = 0.0f;
        if (fy < 0.0f) fy = 0.0f;
        if (fx > (float)(w - 1)) fx = (float)(w - 1);
        if (fy > (float)(h - 1)) fy = (float)(h - 1);
    }
    int32_t x0 = (int32_t)floorf(fx);
    int32_t y0 = (int32_t)floorf(fy);
    int32_t x1 = x0 + 1 < w ? x0 + 1 : w - 1;
    int32_t y1 = y0 + 1 < h ? y0 + 1 : h - 1;
    float tx = fx - (float)x0;
    float ty = fy - (float)y0;
    float v00 = (float)((src[y0 * w + x0] >> shift) & 0xFFu);
    float v10 = (float)((src[y0 * w + x1] >> shift) & 0xFFu);
    float v01 = (float)((src[y1 * w + x0] >> shift) & 0xFFu);
    float v11 = (float)((src[y1 * w + x1] >> shift) & 0xFFu);
    float top = v00 + (v10 - v00) * tx;
    float bot = v01 + (v11 - v01) * tx;
    return top + (bot - top) * ty;
}

ZANPS_API int32_t zanps_lens_correction(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t distortion,
    int32_t ca_red,
    int32_t ca_blue,
    int32_t vignette_fix,
    int32_t auto_scale,
    const uint8_t* sel_mask)
{
    if (!pixels || w <= 1 || h <= 1) return -1;
    int32_t dist = i32_clamp(distortion, -100, 100);
    int32_t cr = i32_clamp(ca_red, -100, 100);
    int32_t cb = i32_clamp(ca_blue, -100, 100);
    int32_t vig = i32_clamp(vignette_fix, -100, 100);
    if (dist == 0 && cr == 0 && cb == 0 && vig == 0) return 0;

    size_t count = (size_t)w * (size_t)h;
    uint32_t* src = (uint32_t*)malloc(count * sizeof(uint32_t));
    if (!src) return -1;
    memcpy(src, pixels, count * sizeof(uint32_t));

    float cx = 0.5f * (float)(w - 1);
    float cy = 0.5f * (float)(h - 1);
    float max_r = sqrtf(cx * cx + cy * cy);
    if (max_r < 1.0f) max_r = 1.0f;
    float inv_max_r = 1.0f / max_r;

    /* Brown-Conrady radial distortion: r_src = r * (1 + k1 * r^2 + k2 * r^4) */
    float k1 = (float)dist * 0.0035f;
    float k2 = k1 * 0.18f;
    float zoom = 1.0f;
    if (auto_scale && k1 < 0.0f) {
        /* When barrel-correcting (k1 < 0), corners shrink inward; zoom slightly to fill frame */
        float corner_f = 1.0f + k1 + k2;
        if (corner_f > 0.35f && corner_f < 1.0f) {
            zoom = corner_f;
        }
    }
    /* Lateral CA radial scaling for R and B channels (up to +/- 2.5% at image corner) */
    float scale_r = 1.0f + (float)cr * 0.00025f;
    float scale_b = 1.0f + (float)cb * 0.00025f;
    float vig_k = (float)vig * 0.0085f; /* positive brightens corners (compensating optical falloff) */

    for (int32_t y = 0; y < h; ++y) {
        float dy = (float)y - cy;
        for (int32_t x = 0; x < w; ++x) {
            size_t idx = (size_t)y * (size_t)w + (size_t)x;
            float sm = 1.0f;
            if (sel_mask) {
                uint8_t mv = sel_mask[idx];
                if (mv == 0u) continue;
                sm = (float)mv / 255.0f;
            }
            float dx = (float)x - cx;
            float nx = dx * inv_max_r * zoom;
            float ny = dy * inv_max_r * zoom;
            float r2 = nx * nx + ny * ny;
            float radial = 1.0f + k1 * r2 + k2 * r2 * r2;

            float gx = cx + dx * zoom * radial;
            float gy = cy + dy * zoom * radial;
            float rx = cx + dx * zoom * radial * scale_r;
            float ry = cy + dy * zoom * radial * scale_r;
            float bx = cx + dx * zoom * radial * scale_b;
            float by = cy + dy * zoom * radial * scale_b;

            float fa = sample_channel_bilinear_c(src, w, h, gx, gy, 24);
            float fr = sample_channel_bilinear_c(src, w, h, rx, ry, 16);
            float fg = sample_channel_bilinear_c(src, w, h, gx, gy, 8);
            float fb = sample_channel_bilinear_c(src, w, h, bx, by, 0);

            if (vig != 0) {
                float r2_raw = (dx * inv_max_r) * (dx * inv_max_r) + (dy * inv_max_r) * (dy * inv_max_r);
                float gain = 1.0f + vig_k * r2_raw;
                if (gain < 0.15f) gain = 0.15f;
                if (gain > 2.50f) gain = 2.50f;
                fr *= gain;
                fg *= gain;
                fb *= gain;
            }

            if (sm < 1.0f) {
                uint32_t op = src[idx];
                fa = (float)((op >> 24) & 0xFFu) + (fa - (float)((op >> 24) & 0xFFu)) * sm;
                fr = (float)((op >> 16) & 0xFFu) + (fr - (float)((op >> 16) & 0xFFu)) * sm;
                fg = (float)((op >> 8) & 0xFFu) + (fg - (float)((op >> 8) & 0xFFu)) * sm;
                fb = (float)(op & 0xFFu) + (fb - (float)(op & 0xFFu)) * sm;
            }

            uint32_t oa = u32_clamp((int32_t)(fa + 0.5f));
            uint32_t or_ = u32_clamp((int32_t)(fr + 0.5f));
            uint32_t og = u32_clamp((int32_t)(fg + 0.5f));
            uint32_t ob = u32_clamp((int32_t)(fb + 0.5f));
            pixels[idx] = (oa << 24) | (or_ << 16) | (og << 8) | ob;
        }
    }

    free(src);
    return 0;
}

ZANPS_API int32_t zanps_denoise_chroma_luma(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t luma_strength,
    int32_t chroma_strength,
    int32_t detail_preserve,
    const uint8_t* sel_mask)
{
    if (!pixels || w <= 0 || h <= 0) return -1;
    int32_t ls = i32_clamp(luma_strength, 0, 100);
    int32_t cs = i32_clamp(chroma_strength, 0, 100);
    int32_t dp = i32_clamp(detail_preserve, 0, 100);
    if (ls == 0 && cs == 0) return 0;

    size_t count = (size_t)w * (size_t)h;
    float* py = (float*)malloc(count * sizeof(float));
    float* pcb = (float*)malloc(count * sizeof(float));
    float* pcr = (float*)malloc(count * sizeof(float));
    if (!py || !pcb || !pcr) {
        free(py);
        free(pcb);
        free(pcr);
        return -1;
    }

    /* Convert RGB -> BT.601 YCbCr (full-range 0..255) */
    for (size_t i = 0; i < count; ++i) {
        uint32_t px = pixels[i];
        float r = (float)((px >> 16) & 0xFFu);
        float g = (float)((px >> 8) & 0xFFu);
        float b = (float)(px & 0xFFu);
        py[i]  =  0.299f * r + 0.587f * g + 0.114f * b;
        pcb[i] = -0.168736f * r - 0.331264f * g + 0.5f * b;
        pcr[i] =  0.5f * r - 0.418688f * g - 0.081312f * b;
    }

    /* Edge-preserving bilateral ranges: detail_preserve tightens luma sigma */
    float luma_sigma = (6.0f + (float)ls * 0.42f) * (1.25f - (float)dp * 0.0085f);
    if (luma_sigma < 3.0f) luma_sigma = 3.0f;
    float inv_2l2 = 1.0f / (2.0f * luma_sigma * luma_sigma);
    float luma_blend = (float)ls / 100.0f;

    float chroma_sigma = 10.0f + (float)cs * 0.85f;
    float inv_2c2 = 1.0f / (2.0f * chroma_sigma * chroma_sigma);
    float chroma_blend = (float)cs / 100.0f;

    int32_t l_rad = ls > 55 ? 2 : 1;
    int32_t c_rad = cs > 45 ? 3 : 2;
    int32_t max_rad = l_rad > c_rad ? l_rad : c_rad;

    float spatial_w[7 * 7];
    for (int32_t dy = -3; dy <= 3; ++dy) {
        for (int32_t dx = -3; dx <= 3; ++dx) {
            float d2 = (float)(dx * dx + dy * dy);
            spatial_w[(dy + 3) * 7 + (dx + 3)] = expf(-d2 / 8.0f);
        }
    }

    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            size_t idx = (size_t)y * (size_t)w + (size_t)x;
            uint32_t px = pixels[idx];
            uint32_t a = (px >> 24) & 0xFFu;
            if (a == 0u) continue;
            float sm = 1.0f;
            if (sel_mask) {
                uint8_t mv = sel_mask[idx];
                if (mv == 0u) continue;
                sm = (float)mv / 255.0f;
            }

            float cy0 = py[idx];
            float cb0 = pcb[idx];
            float cr0 = pcr[idx];

            float sum_y = 0.0f, w_y = 0.0f;
            float sum_cb = 0.0f, sum_cr = 0.0f, w_c = 0.0f;

            for (int32_t dy = -max_rad; dy <= max_rad; ++dy) {
                int32_t ny = i32_clamp(y + dy, 0, h - 1);
                for (int32_t dx = -max_rad; dx <= max_rad; ++dx) {
                    int32_t nx = i32_clamp(x + dx, 0, w - 1);
                    size_t nidx = (size_t)ny * (size_t)w + (size_t)nx;
                    if (((pixels[nidx] >> 24) & 0xFFu) == 0u) continue;
                    float sw = spatial_w[(dy + 3) * 7 + (dx + 3)];
                    float nyv = py[nidx];
                    float dyv = nyv - cy0;

                    if (ls > 0 && abs(dx) <= l_rad && abs(dy) <= l_rad) {
                        float wl = sw * expf(-(dyv * dyv) * inv_2l2);
                        sum_y += nyv * wl;
                        w_y += wl;
                    }
                    if (cs > 0 && abs(dx) <= c_rad && abs(dy) <= c_rad) {
                        /* Chroma bilateral guided by both chroma diff and gentle luma edge */
                        float dcb = pcb[nidx] - cb0;
                        float dcr = pcr[nidx] - cr0;
                        float wc = sw * expf(-((dcb * dcb + dcr * dcr) * inv_2c2 + (dyv * dyv) / 1800.0f));
                        sum_cb += pcb[nidx] * wc;
                        sum_cr += pcr[nidx] * wc;
                        w_c += wc;
                    }
                }
            }

            float out_y = (ls > 0 && w_y > 1e-6f) ? (cy0 + ((sum_y / w_y) - cy0) * luma_blend * sm) : cy0;
            float out_cb = (cs > 0 && w_c > 1e-6f) ? (cb0 + ((sum_cb / w_c) - cb0) * chroma_blend * sm) : cb0;
            float out_cr = (cs > 0 && w_c > 1e-6f) ? (cr0 + ((sum_cr / w_c) - cr0) * chroma_blend * sm) : cr0;

            float nr = out_y + 1.402f * out_cr;
            float ng = out_y - 0.344136f * out_cb - 0.714136f * out_cr;
            float nb = out_y + 1.772f * out_cb;
            pixels[idx] = (a << 24)
                        | (u32_clamp((int32_t)(nr + 0.5f)) << 16)
                        | (u32_clamp((int32_t)(ng + 0.5f)) << 8)
                        | u32_clamp((int32_t)(nb + 0.5f));
        }
    }

    free(py);
    free(pcb);
    free(pcr);
    return 0;
}

ZANPS_API int32_t zanps_warp_buffer(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t warp_style,
    int32_t bend_pct)
{
    if (!pixels || w <= 1 || h <= 1) return -1;
    int32_t style = i32_clamp(warp_style, 0, 4);
    int32_t bend = i32_clamp(bend_pct, -100, 100);
    if (style == 0 || bend == 0) return 0;

    int32_t x0 = w, y0 = h, x1 = -1, y1 = -1;
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            if (((pixels[(size_t)y * (size_t)w + (size_t)x] >> 24) & 0xFFu) > 0u) {
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (y < y0) y0 = y;
                if (y > y1) y1 = y;
            }
        }
    }
    if (x1 < x0 || y1 < y0) return 0;

    size_t count = (size_t)w * (size_t)h;
    uint32_t* src = (uint32_t*)malloc(count * sizeof(uint32_t));
    if (!src) return -1;
    memcpy(src, pixels, count * sizeof(uint32_t));
    memset(pixels, 0, count * sizeof(uint32_t));

    float bw = (float)(x1 - x0 + 1);
    float bh = (float)(y1 - y0 + 1);
    if (bw < 2.0f) bw = 2.0f;
    if (bh < 2.0f) bh = 2.0f;
    float cx = 0.5f * (float)(x0 + x1);
    float cy = 0.5f * (float)(y0 + y1);
    float bnorm = (float)bend / 100.0f;
    const float PI_F = 3.14159265358979323846f;

    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            float u = ((float)x - cx) / (0.5f * bw); /* ~[-1..1] inside bbox */
            float v = ((float)y - cy) / (0.5f * bh);
            float sx = (float)x;
            float sy = (float)y;

            if (style == 1) {
                /* Arc: smooth parabolic vertical arch */
                float uc = u < -1.5f ? -1.5f : (u > 1.5f ? 1.5f : u);
                float dy = bnorm * 0.45f * bh * (1.0f - uc * uc);
                sy = (float)y + dy;
            } else if (style == 2) {
                /* Wave: half-sine smooth crest */
                float dy = bnorm * 0.35f * bh * sinf(u * PI_F * 0.75f);
                sy = (float)y - dy;
            } else if (style == 3) {
                /* Flag: full S-wave ripple */
                float dy = bnorm * 0.32f * bh * sinf(u * PI_F);
                sy = (float)y - dy;
            } else if (style == 4) {
                /* Bulge: center vertical expansion / pinch */
                float uc = u < -1.2f ? -1.2f : (u > 1.2f ? 1.2f : u);
                float scale_y = 1.0f + bnorm * 0.48f * (1.0f - 0.65f * uc * uc);
                if (scale_y < 0.35f) scale_y = 0.35f;
                sy = cy + (v / scale_y) * (0.5f * bh);
            }

            if (sx < -0.5f || sy < -0.5f || sx > (float)w - 0.5f || sy > (float)h - 0.5f) {
                continue;
            }
            float fa = sample_channel_bilinear_c(src, w, h, sx, sy, 24);
            if (fa < 0.5f) continue;
            float fr = sample_channel_bilinear_c(src, w, h, sx, sy, 16);
            float fg = sample_channel_bilinear_c(src, w, h, sx, sy, 8);
            float fb = sample_channel_bilinear_c(src, w, h, sx, sy, 0);
            pixels[(size_t)y * (size_t)w + (size_t)x] =
                (u32_clamp((int32_t)(fa + 0.5f)) << 24)
              | (u32_clamp((int32_t)(fr + 0.5f)) << 16)
              | (u32_clamp((int32_t)(fg + 0.5f)) << 8)
              | u32_clamp((int32_t)(fb + 0.5f));
        }
    }

    free(src);
    return 0;
}

ZANPS_API int32_t zanps_render_layer_fx_v3(
    const uint32_t* layer_argb,
    const uint8_t* layer_mask,
    int32_t w,
    int32_t h,
    int32_t bevel_en,
    int32_t bevel_depth,
    int32_t bevel_size,
    int32_t bevel_angle_deg,
    uint32_t hi_argb,
    int32_t hi_op_255,
    uint32_t sh_argb,
    int32_t sh_op_255,
    int32_t grad_en,
    uint32_t grad_start_argb,
    uint32_t grad_end_argb,
    int32_t grad_angle_deg,
    int32_t grad_op_255,
    uint32_t* out_v3_argb)
{
    if (!layer_argb || !out_v3_argb || w <= 0 || h <= 0) return -1;
    size_t count = (size_t)w * (size_t)h;
    memset(out_v3_argb, 0, count * sizeof(uint32_t));
    if (!bevel_en && !grad_en) return 0;

    int32_t bx0 = w, by0 = h, bx1 = -1, by1 = -1;
    uint8_t* eff_a = (uint8_t*)malloc(count);
    if (!eff_a) return -1;
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            size_t idx = (size_t)y * (size_t)w + (size_t)x;
            uint32_t a = (layer_argb[idx] >> 24) & 0xFFu;
            if (layer_mask) {
                a = div255(a * (uint32_t)layer_mask[idx]);
            }
            eff_a[idx] = (uint8_t)a;
            if (a > 0u) {
                if (x < bx0) bx0 = x;
                if (x > bx1) bx1 = x;
                if (y < by0) by0 = y;
                if (y > by1) by1 = y;
            }
        }
    }
    if (bx1 < bx0 || by1 < by0) {
        free(eff_a);
        return 0;
    }

    /* 1. Optional Linear Angle Gradient Overlay clipped to layer alpha */
    if (grad_en && grad_op_255 > 0) {
        int32_t gop = i32_clamp(grad_op_255, 0, 255);
        float rad = (float)grad_angle_deg * (3.14159265358979323846f / 180.0f);
        float dx = cosf(rad);
        float dy = -sinf(rad);
        float min_p = 1e30f, max_p = -1e30f;
        float corners[4][2] = {
            { (float)bx0, (float)by0 }, { (float)bx1, (float)by0 },
            { (float)bx0, (float)by1 }, { (float)bx1, (float)by1 }
        };
        for (int c = 0; c < 4; ++c) {
            float p = corners[c][0] * dx + corners[c][1] * dy;
            if (p < min_p) min_p = p;
            if (p > max_p) max_p = p;
        }
        float span = max_p - min_p;
        if (span < 1e-4f) span = 1.0f;

        float sr = (float)((grad_start_argb >> 16) & 0xFFu);
        float sg = (float)((grad_start_argb >> 8) & 0xFFu);
        float sb = (float)(grad_start_argb & 0xFFu);
        float er = (float)((grad_end_argb >> 16) & 0xFFu);
        float eg = (float)((grad_end_argb >> 8) & 0xFFu);
        float eb = (float)(grad_end_argb & 0xFFu);

        for (int32_t y = by0; y <= by1; ++y) {
            for (int32_t x = bx0; x <= bx1; ++x) {
                size_t idx = (size_t)y * (size_t)w + (size_t)x;
                uint32_t a = eff_a[idx];
                if (a == 0u) continue;
                float t = clampf01(((float)x * dx + (float)y * dy - min_p) / span);
                uint32_t rr = u32_clamp((int32_t)(sr + (er - sr) * t + 0.5f));
                uint32_t gg = u32_clamp((int32_t)(sg + (eg - sg) * t + 0.5f));
                uint32_t bb = u32_clamp((int32_t)(sb + (eb - sb) * t + 0.5f));
                uint32_t oa = div255(a * (uint32_t)gop);
                out_v3_argb[idx] = (oa << 24) | (rr << 16) | (gg << 8) | bb;
            }
        }
    }

    /* 2. Optional Bevel & Emboss (Blurred alpha heightfield -> Sobel normal -> directional Lambert shading) */
    if (bevel_en && (hi_op_255 > 0 || sh_op_255 > 0)) {
        int32_t bsize = i32_clamp(bevel_size, 1, 24);
        float depth = (float)i32_clamp(bevel_depth, 1, 100) / 18.0f;
        uint32_t* hbuf = (uint32_t*)malloc(count * sizeof(uint32_t));
        if (hbuf) {
            for (size_t i = 0; i < count; ++i) {
                uint32_t v = eff_a[i];
                hbuf[i] = (255u << 24) | (v << 16) | (v << 8) | v;
            }
            zanps_gaussian_blur(hbuf, hbuf, w, h, bsize);

            float rad = (float)bevel_angle_deg * (3.14159265358979323846f / 180.0f);
            float lx = cosf(rad) * 0.70710678f;
            float ly = -sinf(rad) * 0.70710678f;
            float lz = 0.70710678f;

            uint32_t hr = (hi_argb >> 16) & 0xFFu;
            uint32_t hg = (hi_argb >> 8) & 0xFFu;
            uint32_t hb = hi_argb & 0xFFu;
            uint32_t sr = (sh_argb >> 16) & 0xFFu;
            uint32_t sg = (sh_argb >> 8) & 0xFFu;
            uint32_t sb = sh_argb & 0xFFu;
            float hi_str = (float)i32_clamp(hi_op_255, 0, 255) / 255.0f;
            float sh_str = (float)i32_clamp(sh_op_255, 0, 255) / 255.0f;

            for (int32_t y = by0; y <= by1; ++y) {
                int32_t ym = y > 0 ? y - 1 : 0;
                int32_t yp = y + 1 < h ? y + 1 : h - 1;
                for (int32_t x = bx0; x <= bx1; ++x) {
                    size_t idx = (size_t)y * (size_t)w + (size_t)x;
                    uint32_t a = eff_a[idx];
                    if (a == 0u) continue;
                    int32_t xm = x > 0 ? x - 1 : 0;
                    int32_t xp = x + 1 < w ? x + 1 : w - 1;

                    float h00 = (float)((hbuf[(size_t)ym * (size_t)w + (size_t)xm] >> 16) & 0xFFu) / 255.0f;
                    float h10 = (float)((hbuf[(size_t)ym * (size_t)w + (size_t)x]  >> 16) & 0xFFu) / 255.0f;
                    float h20 = (float)((hbuf[(size_t)ym * (size_t)w + (size_t)xp] >> 16) & 0xFFu) / 255.0f;
                    float h01 = (float)((hbuf[(size_t)y  * (size_t)w + (size_t)xm] >> 16) & 0xFFu) / 255.0f;
                    float h21 = (float)((hbuf[(size_t)y  * (size_t)w + (size_t)xp] >> 16) & 0xFFu) / 255.0f;
                    float h02 = (float)((hbuf[(size_t)yp * (size_t)w + (size_t)xm] >> 16) & 0xFFu) / 255.0f;
                    float h12 = (float)((hbuf[(size_t)yp * (size_t)w + (size_t)x]  >> 16) & 0xFFu) / 255.0f;
                    float h22 = (float)((hbuf[(size_t)yp * (size_t)w + (size_t)xp] >> 16) & 0xFFu) / 255.0f;

                    float gx = (h20 + 2.0f * h21 + h22) - (h00 + 2.0f * h01 + h02);
                    float gy = (h02 + 2.0f * h12 + h22) - (h00 + 2.0f * h10 + h20);
                    float nx = -gx * depth;
                    float ny = -gy * depth;
                    float nz = 1.0f;
                    float inv_len = 1.0f / sqrtf(nx * nx + ny * ny + nz * nz);
                    nx *= inv_len;
                    ny *= inv_len;
                    nz *= inv_len;

                    float ndl = nx * lx + ny * ly + nz * lz;
                    float delta = ndl - lz; /* >0 lit highlight slope, <0 shadowed slope */
                    uint32_t br = 0, bg = 0, bb = 0, ba = 0;
                    if (delta > 0.01f && hi_str > 0.0f) {
                        float w_hi = clampf01(delta * 3.2f) * hi_str;
                        ba = div255(a * u32_clamp((int32_t)(w_hi * 255.0f + 0.5f)));
                        br = hr; bg = hg; bb = hb;
                    } else if (delta < -0.01f && sh_str > 0.0f) {
                        float w_sh = clampf01((-delta) * 3.2f) * sh_str;
                        ba = div255(a * u32_clamp((int32_t)(w_sh * 255.0f + 0.5f)));
                        br = sr; bg = sg; bb = sb;
                    }
                    if (ba > 0u) {
                        uint32_t cur = out_v3_argb[idx];
                        uint32_t ca = (cur >> 24) & 0xFFu;
                        if (ca == 0u || ba == 255u) {
                            out_v3_argb[idx] = (ba << 24) | (br << 16) | (bg << 8) | bb;
                        } else {
                            uint32_t inv_ba = 255u - ba;
                            uint32_t ca_s = div255(ca * inv_ba);
                            uint32_t out_a = ba + ca_s;
                            uint32_t nr = (br * ba + ((cur >> 16) & 0xFFu) * ca_s + out_a / 2u) / out_a;
                            uint32_t ng = (bg * ba + ((cur >> 8) & 0xFFu) * ca_s + out_a / 2u) / out_a;
                            uint32_t nb = (bb * ba + (cur & 0xFFu) * ca_s + out_a / 2u) / out_a;
                            out_v3_argb[idx] = (out_a << 24) | (u32_clamp((int32_t)nr) << 16) | (u32_clamp((int32_t)ng) << 8) | u32_clamp((int32_t)nb);
                        }
                    }
                }
            }
            free(hbuf);
        }
    }

    free(eff_a);
    return 0;
}

static inline float catmull_rom_c(float p0, float p1, float p2, float p3, float t) {
    float t2 = t * t;
    float t3 = t2 * t;
    return 0.5f * ((2.0f * p1)
                 + (-p0 + p2) * t
                 + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2
                 + (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3);
}

static float sample_grid_bicubic_c(
    const int32_t* grid_q8, int32_t gc, int32_t gr, float u, float v)
{
    int32_t ix = (int32_t)floorf(u);
    int32_t iy = (int32_t)floorf(v);
    float tx = u - (float)ix;
    float ty = v - (float)iy;
    float col_v[4];
    for (int32_t j = 0; j < 4; ++j) {
        int32_t gy = i32_clamp(iy + j - 1, 0, gr - 1);
        float row_v[4];
        for (int32_t i = 0; i < 4; ++i) {
            int32_t gx = i32_clamp(ix + i - 1, 0, gc - 1);
            row_v[i] = (float)grid_q8[(size_t)gy * (size_t)gc + (size_t)gx] / 256.0f;
        }
        col_v[j] = catmull_rom_c(row_v[0], row_v[1], row_v[2], row_v[3], tx);
    }
    return catmull_rom_c(col_v[0], col_v[1], col_v[2], col_v[3], ty);
}

ZANPS_API int32_t zanps_mesh_warp(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t grid_cols,
    int32_t grid_rows,
    const int32_t* dx_q8,
    const int32_t* dy_q8)
{
    if (!pixels || !dx_q8 || !dy_q8 || w <= 1 || h <= 1) return -1;
    if (grid_cols < 2 || grid_cols > 16 || grid_rows < 2 || grid_rows > 16) return -1;

    size_t count = (size_t)w * (size_t)h;
    uint32_t* src = (uint32_t*)malloc(count * sizeof(uint32_t));
    if (!src) return -1;
    memcpy(src, pixels, count * sizeof(uint32_t));

    float inv_w = (float)(grid_cols - 1) / (float)(w - 1);
    float inv_h = (float)(grid_rows - 1) / (float)(h - 1);

    for (int32_t y = 0; y < h; ++y) {
        float v = (float)y * inv_h;
        for (int32_t x = 0; x < w; ++x) {
            float u = (float)x * inv_w;
            float dx = sample_grid_bicubic_c(dx_q8, grid_cols, grid_rows, u, v);
            float dy = sample_grid_bicubic_c(dy_q8, grid_cols, grid_rows, u, v);
            float sx = (float)x - dx;
            float sy = (float)y - dy;
            if (sx < -0.5f || sy < -0.5f || sx > (float)w - 0.5f || sy > (float)h - 0.5f) {
                pixels[(size_t)y * (size_t)w + (size_t)x] = 0u;
                continue;
            }
            float fa = sample_channel_bilinear_c(src, w, h, sx, sy, 24);
            float fr = sample_channel_bilinear_c(src, w, h, sx, sy, 16);
            float fg = sample_channel_bilinear_c(src, w, h, sx, sy, 8);
            float fb = sample_channel_bilinear_c(src, w, h, sx, sy, 0);
            pixels[(size_t)y * (size_t)w + (size_t)x] =
                (u32_clamp((int32_t)(fa + 0.5f)) << 24)
              | (u32_clamp((int32_t)(fr + 0.5f)) << 16)
              | (u32_clamp((int32_t)(fg + 0.5f)) << 8)
              | u32_clamp((int32_t)(fb + 0.5f));
        }
    }

    free(src);
    return 0;
}

static inline float px_luma01_c(uint32_t p) {
    float r = (float)((p >> 16) & 0xFFu) / 255.0f;
    float g = (float)((p >> 8) & 0xFFu) / 255.0f;
    float b = (float)(p & 0xFFu) / 255.0f;
    return 0.299f * r + 0.587f * g + 0.114f * b;
}

ZANPS_API int32_t zanps_exposure_fusion_2(
    const uint32_t* img_a,
    const uint32_t* img_b,
    uint32_t* out_dst,
    int32_t w,
    int32_t h,
    int32_t contrast_w,
    int32_t sat_w,
    int32_t exposed_w)
{
    if (!img_a || !img_b || !out_dst || w <= 0 || h <= 0) return -1;
    size_t count = (size_t)w * (size_t)h;
    float wc = (float)i32_clamp(contrast_w, 0, 100) / 100.0f;
    float ws = (float)i32_clamp(sat_w, 0, 100) / 100.0f;
    float we = (float)i32_clamp(exposed_w, 0, 100) / 100.0f;

    uint32_t* wmask = (uint32_t*)malloc(count * sizeof(uint32_t));
    if (!wmask) return -1;

    for (int32_t y = 0; y < h; ++y) {
        int32_t ym = y > 0 ? y - 1 : 0;
        int32_t yp = y + 1 < h ? y + 1 : h - 1;
        for (int32_t x = 0; x < w; ++x) {
            int32_t xm = x > 0 ? x - 1 : 0;
            int32_t xp = x + 1 < w ? x + 1 : w - 1;
            size_t idx = (size_t)y * (size_t)w + (size_t)x;

            float qw[2];
            for (int k = 0; k < 2; ++k) {
                const uint32_t* im = (k == 0) ? img_a : img_b;
                uint32_t p = im[idx];
                float r = (float)((p >> 16) & 0xFFu) / 255.0f;
                float g = (float)((p >> 8) & 0xFFu) / 255.0f;
                float b = (float)(p & 0xFFu) / 255.0f;
                float lc = px_luma01_c(p);
                float lap = fabsf(
                    px_luma01_c(im[(size_t)ym * (size_t)w + (size_t)x])
                  + px_luma01_c(im[(size_t)yp * (size_t)w + (size_t)x])
                  + px_luma01_c(im[(size_t)y * (size_t)w + (size_t)xm])
                  + px_luma01_c(im[(size_t)y * (size_t)w + (size_t)xp])
                  - 4.0f * lc);
                float mu = (r + g + b) / 3.0f;
                float sat = sqrtf(((r - mu) * (r - mu) + (g - mu) * (g - mu) + (b - mu) * (b - mu)) / 3.0f);
                float er = expf(-((r - 0.5f) * (r - 0.5f)) / 0.08f);
                float eg = expf(-((g - 0.5f) * (g - 0.5f)) / 0.08f);
                float eb = expf(-((b - 0.5f) * (b - 0.5f)) / 0.08f);
                float expo = er * eg * eb;

                float wt = 1.0f;
                if (wc > 0.0f) wt *= powf(lap + 0.02f, wc);
                if (ws > 0.0f) wt *= powf(sat + 0.02f, ws);
                if (we > 0.0f) wt *= powf(expo + 0.005f, we);
                qw[k] = wt + 1e-4f;
            }
            float wa = qw[0] / (qw[0] + qw[1]);
            uint32_t wu = u32_clamp((int32_t)(wa * 255.0f + 0.5f));
            wmask[idx] = (255u << 24) | (wu << 16) | (wu << 8) | wu;
        }
    }

    int32_t blur_r = (w < 32 || h < 32) ? 2 : 5;
    zanps_gaussian_blur(wmask, wmask, w, h, blur_r);

    for (size_t i = 0; i < count; ++i) {
        float wa = (float)((wmask[i] >> 16) & 0xFFu) / 255.0f;
        float wb = 1.0f - wa;
        uint32_t pa = img_a[i];
        uint32_t pb = img_b[i];
        uint32_t oa = u32_clamp((int32_t)((float)((pa >> 24) & 0xFFu) * wa + (float)((pb >> 24) & 0xFFu) * wb + 0.5f));
        uint32_t or_ = u32_clamp((int32_t)((float)((pa >> 16) & 0xFFu) * wa + (float)((pb >> 16) & 0xFFu) * wb + 0.5f));
        uint32_t og = u32_clamp((int32_t)((float)((pa >> 8) & 0xFFu) * wa + (float)((pb >> 8) & 0xFFu) * wb + 0.5f));
        uint32_t ob = u32_clamp((int32_t)((float)(pa & 0xFFu) * wa + (float)(pb & 0xFFu) * wb + 0.5f));
        out_dst[i] = (oa << 24) | (or_ << 16) | (og << 8) | ob;
    }

    free(wmask);
    return 0;
}

ZANPS_API int32_t zanps_focus_stack_2(
    const uint32_t* img_a,
    const uint32_t* img_b,
    uint32_t* out_dst,
    int32_t w,
    int32_t h,
    int32_t smooth_radius)
{
    if (!img_a || !img_b || !out_dst || w <= 0 || h <= 0) return -1;
    size_t count = (size_t)w * (size_t)h;
    int32_t srad = i32_clamp(smooth_radius > 0 ? smooth_radius : 4, 1, 16);

    uint32_t* sa_buf = (uint32_t*)malloc(count * sizeof(uint32_t));
    uint32_t* sb_buf = (uint32_t*)malloc(count * sizeof(uint32_t));
    if (!sa_buf || !sb_buf) {
        free(sa_buf);
        free(sb_buf);
        return -1;
    }

    for (int32_t y = 0; y < h; ++y) {
        int32_t ym = y > 0 ? y - 1 : 0;
        int32_t yp = y + 1 < h ? y + 1 : h - 1;
        for (int32_t x = 0; x < w; ++x) {
            int32_t xm = x > 0 ? x - 1 : 0;
            int32_t xp = x + 1 < w ? x + 1 : w - 1;
            size_t idx = (size_t)y * (size_t)w + (size_t)x;

            for (int k = 0; k < 2; ++k) {
                const uint32_t* im = (k == 0) ? img_a : img_b;
                float lc = px_luma01_c(im[idx]);
                float ll = px_luma01_c(im[(size_t)y * (size_t)w + (size_t)xm]);
                float lr = px_luma01_c(im[(size_t)y * (size_t)w + (size_t)xp]);
                float lt = px_luma01_c(im[(size_t)ym * (size_t)w + (size_t)x]);
                float lb = px_luma01_c(im[(size_t)yp * (size_t)w + (size_t)x]);
                float energy = fabsf(lr - ll) + fabsf(lb - lt) + fabsf(ll + lr + lt + lb - 4.0f * lc);
                uint32_t ev = u32_clamp((int32_t)(energy * 255.0f + 0.5f));
                uint32_t px = (255u << 24) | (ev << 16) | (ev << 8) | ev;
                if (k == 0) sa_buf[idx] = px;
                else sb_buf[idx] = px;
            }
        }
    }

    zanps_gaussian_blur(sa_buf, sa_buf, w, h, srad);
    zanps_gaussian_blur(sb_buf, sb_buf, w, h, srad);

    for (size_t i = 0; i < count; ++i) {
        float ea = (float)((sa_buf[i] >> 16) & 0xFFu);
        float eb = (float)((sb_buf[i] >> 16) & 0xFFu);
        float diff = ea - eb;
        float wa;
        if (diff > 6.0f) wa = 1.0f;
        else if (diff < -6.0f) wa = 0.0f;
        else wa = clampf01(0.5f + diff / 12.0f);
        float wb = 1.0f - wa;

        uint32_t pa = img_a[i];
        uint32_t pb = img_b[i];
        uint32_t oa = u32_clamp((int32_t)((float)((pa >> 24) & 0xFFu) * wa + (float)((pb >> 24) & 0xFFu) * wb + 0.5f));
        uint32_t or_ = u32_clamp((int32_t)((float)((pa >> 16) & 0xFFu) * wa + (float)((pb >> 16) & 0xFFu) * wb + 0.5f));
        uint32_t og = u32_clamp((int32_t)((float)((pa >> 8) & 0xFFu) * wa + (float)((pb >> 8) & 0xFFu) * wb + 0.5f));
        uint32_t ob = u32_clamp((int32_t)((float)(pa & 0xFFu) * wa + (float)(pb & 0xFFu) * wb + 0.5f));
        out_dst[i] = (oa << 24) | (or_ << 16) | (og << 8) | ob;
    }

    free(sa_buf);
    free(sb_buf);
    return 0;
}

/* =========================================================================
 * Stage 43: RFC 1950/1951 Zlib Compress & Decompress + Fast C11 PNG Encoder
 * + Seamless Boundary Color-Matched Blend + Linear TPDF Dithered Tonal Adjust
 * ========================================================================= */

static uint32_t zanps_adler32(const uint8_t* data, size_t len) {
    uint32_t s1 = 1u;
    uint32_t s2 = 0u;
    const uint32_t MOD = 65521u;
    size_t i = 0;
    while (i < len) {
        size_t chunk = len - i;
        if (chunk > 5552u) chunk = 5552u;
        for (size_t k = 0; k < chunk; ++k) {
            s1 += data[i + k];
            s2 += s1;
        }
        s1 %= MOD;
        s2 %= MOD;
        i += chunk;
    }
    return (s2 << 16) | s1;
}

static uint32_t zanps_crc32_update(uint32_t crc, const uint8_t* data, size_t len) {
    uint32_t c = crc ^ 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        c ^= (uint32_t)data[i];
        for (int b = 0; b < 8; ++b) {
            uint32_t mask = (uint32_t)(-(int32_t)(c & 1u));
            c = (c >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return c ^ 0xFFFFFFFFu;
}

static inline void put_be32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static uint32_t bit_reverse(uint32_t v, int bits) {
    uint32_t r = 0u;
    for (int i = 0; i < bits; ++i) {
        r = (r << 1) | (v & 1u);
        v >>= 1;
    }
    return r;
}

typedef struct ZBitWriter {
    uint8_t* dst;
    int32_t cap;
    int32_t pos;
    uint32_t acc;
    int32_t bits;
    int32_t overflow;
} ZBitWriter;

static inline void zbw_put(ZBitWriter* bw, uint32_t code, int32_t nbits) {
    bw->acc |= (code << bw->bits);
    bw->bits += nbits;
    while (bw->bits >= 8) {
        if (bw->pos < bw->cap) {
            bw->dst[bw->pos++] = (uint8_t)(bw->acc & 0xFFu);
        } else {
            bw->overflow = 1;
        }
        bw->acc >>= 8;
        bw->bits -= 8;
    }
}

static inline void zbw_flush(ZBitWriter* bw) {
    if (bw->bits > 0) {
        if (bw->pos < bw->cap) {
            bw->dst[bw->pos++] = (uint8_t)(bw->acc & 0xFFu);
        } else {
            bw->overflow = 1;
        }
        bw->acc = 0u;
        bw->bits = 0;
    }
}

static inline void zbw_emit_fixed_lit(ZBitWriter* bw, int32_t sym) {
    uint32_t code;
    int32_t nbits;
    if (sym <= 143) {
        code = (uint32_t)(0x30 + sym);
        nbits = 8;
    } else if (sym <= 255) {
        code = (uint32_t)(0x190 + (sym - 144));
        nbits = 9;
    } else if (sym <= 279) {
        code = (uint32_t)(sym - 256);
        nbits = 7;
    } else {
        code = (uint32_t)(0xC0 + (sym - 280));
        nbits = 8;
    }
    zbw_put(bw, bit_reverse(code, nbits), nbits);
}

static const int32_t Z_LEN_BASE[29] = {
    3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,
    35,43,51,59,67,83,99,115,131,163,195,227,258
};
static const int32_t Z_LEN_EXTRA[29] = {
    0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,
    3,3,3,3,4,4,4,4,5,5,5,5,0
};
static const int32_t Z_DIST_BASE[30] = {
    1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,
    257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
};
static const int32_t Z_DIST_EXTRA[30] = {
    0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,
    7,7,8,8,9,9,10,10,11,11,12,12,13,13
};

static int32_t zlib_write_stored(const uint8_t* src, int32_t src_len, uint8_t* dst, int32_t dst_cap) {
    int32_t blocks = (src_len == 0) ? 1 : ((src_len + 65534) / 65535);
    int64_t need = 2LL + (int64_t)blocks * 5LL + (int64_t)src_len + 4LL;
    if (need > (int64_t)dst_cap) return -1;
    int32_t pos = 0;
    dst[pos++] = 0x78u;
    dst[pos++] = 0x01u;
    int32_t off = 0;
    do {
        int32_t chunk = src_len - off;
        if (chunk > 65535) chunk = 65535;
        int32_t is_last = (off + chunk >= src_len) ? 1 : 0;
        dst[pos++] = (uint8_t)is_last;
        uint16_t len16 = (uint16_t)chunk;
        uint16_t nlen16 = (uint16_t)(~len16);
        dst[pos++] = (uint8_t)(len16 & 0xFFu);
        dst[pos++] = (uint8_t)((len16 >> 8) & 0xFFu);
        dst[pos++] = (uint8_t)(nlen16 & 0xFFu);
        dst[pos++] = (uint8_t)((nlen16 >> 8) & 0xFFu);
        if (chunk > 0) {
            memcpy(dst + pos, src + off, (size_t)chunk);
            pos += chunk;
        }
        off += chunk;
    } while (off < src_len);
    uint32_t adler = zanps_adler32(src, (size_t)src_len);
    put_be32(dst + pos, adler);
    pos += 4;
    return pos;
}

ZANPS_API int32_t zanps_zlib_compress(
    const uint8_t* src,
    int32_t src_len,
    uint8_t* dst,
    int32_t dst_cap)
{
    if (!dst || src_len < 0 || dst_cap < 11) return -1;
    if (src_len == 0) {
        return zlib_write_stored(src ? src : dst, 0, dst, dst_cap);
    }
    if (!src) return -1;

    /* Reserve 4 bytes at tail for Adler-32. */
    int32_t max_body = dst_cap - 4;
    if (max_body < 3) return -1;

    dst[0] = 0x78u; /* CMF: Deflate 32K window */
    dst[1] = 0x01u; /* FLG: FCHECK valid ((0x78*256+0x01)%31 == 0) */

    ZBitWriter bw;
    bw.dst = dst;
    bw.cap = max_body;
    bw.pos = 2;
    bw.acc = 0u;
    bw.bits = 0;
    bw.overflow = 0;

    /* BFINAL=1, BTYPE=01 (Fixed Huffman) */
    zbw_put(&bw, 1u, 1);
    zbw_put(&bw, 1u, 2);

    enum { HT_SIZE = 4096 };
    int32_t head[HT_SIZE];
    for (int32_t i = 0; i < HT_SIZE; ++i) head[i] = -1;

    int32_t i = 0;
    while (i < src_len && !bw.overflow) {
        int32_t best_len = 0;
        int32_t best_dist = 0;
        if (i + 3 <= src_len) {
            uint32_t h = (((uint32_t)src[i] << 8) ^ ((uint32_t)src[i + 1] << 4) ^ (uint32_t)src[i + 2]) & (HT_SIZE - 1u);
            int32_t prev = head[h];
            head[h] = i;
            if (prev >= 0 && (i - prev) <= 32768) {
                int32_t max_l = src_len - i;
                if (max_l > 258) max_l = 258;
                int32_t ml = 0;
                while (ml < max_l && src[prev + ml] == src[i + ml]) ml++;
                if (ml >= 3) {
                    best_len = ml;
                    best_dist = i - prev;
                }
            }
        }
        if (best_len >= 3) {
            int32_t lc = 0;
            while (lc < 28 && best_len >= Z_LEN_BASE[lc + 1]) lc++;
            zbw_emit_fixed_lit(&bw, 257 + lc);
            if (Z_LEN_EXTRA[lc] > 0) {
                zbw_put(&bw, (uint32_t)(best_len - Z_LEN_BASE[lc]), Z_LEN_EXTRA[lc]);
            }
            int32_t dc = 0;
            while (dc < 29 && best_dist >= Z_DIST_BASE[dc + 1]) dc++;
            zbw_put(&bw, bit_reverse((uint32_t)dc, 5), 5);
            if (Z_DIST_EXTRA[dc] > 0) {
                zbw_put(&bw, (uint32_t)(best_dist - Z_DIST_BASE[dc]), Z_DIST_EXTRA[dc]);
            }
            int32_t step_end = i + best_len;
            int32_t idx_limit = (best_len < 16) ? step_end : (i + 8);
            for (int32_t k = i + 1; k < idx_limit && k + 3 <= src_len; ++k) {
                uint32_t kh = (((uint32_t)src[k] << 8) ^ ((uint32_t)src[k + 1] << 4) ^ (uint32_t)src[k + 2]) & (HT_SIZE - 1u);
                head[kh] = k;
            }
            i = step_end;
        } else {
            zbw_emit_fixed_lit(&bw, (int32_t)src[i]);
            i++;
        }
    }
    zbw_emit_fixed_lit(&bw, 256); /* End of block */
    zbw_flush(&bw);

    if (bw.overflow) {
        return zlib_write_stored(src, src_len, dst, dst_cap);
    }

    uint32_t adler = zanps_adler32(src, (size_t)src_len);
    put_be32(dst + bw.pos, adler);
    return bw.pos + 4;
}

typedef struct ZBitReader {
    const uint8_t* src;
    int32_t len;
    int32_t pos;
    uint32_t acc;
    int32_t bits;
    int32_t err;
} ZBitReader;

static inline uint32_t zbr_get(ZBitReader* br, int32_t n) {
    while (br->bits < n) {
        if (br->pos >= br->len) {
            br->err = 1;
            return 0u;
        }
        br->acc |= ((uint32_t)br->src[br->pos++]) << br->bits;
        br->bits += 8;
    }
    uint32_t v = br->acc & ((1u << n) - 1u);
    br->acc >>= n;
    br->bits -= n;
    return v;
}

static inline void zbr_align_byte(ZBitReader* br) {
    int32_t drop = br->bits & 7;
    if (drop > 0) {
        br->acc >>= drop;
        br->bits -= drop;
    }
}

typedef struct ZHuff {
    uint16_t count[16];
    uint16_t symbol[288];
    int32_t max_bits;
} ZHuff;

static int32_t zhuff_build(ZHuff* h, const uint8_t* lengths, int32_t num_syms) {
    memset(h->count, 0, sizeof(h->count));
    h->max_bits = 0;
    for (int32_t i = 0; i < num_syms; ++i) {
        uint8_t l = lengths[i];
        if (l > 15u) return -1;
        h->count[l]++;
        if (l > h->max_bits) h->max_bits = l;
    }
    if (h->count[0] == num_syms) return 0;

    int32_t left = 1;
    for (int32_t b = 1; b <= 15; ++b) {
        left <<= 1;
        left -= h->count[b];
        if (left < 0) return -1;
    }

    uint16_t offs[16];
    offs[1] = 0;
    for (int32_t b = 1; b < 15; ++b) {
        offs[b + 1] = (uint16_t)(offs[b] + h->count[b]);
    }
    for (int32_t i = 0; i < num_syms; ++i) {
        uint8_t l = lengths[i];
        if (l != 0u) {
            h->symbol[offs[l]++] = (uint16_t)i;
        }
    }
    return 0;
}

static int32_t zhuff_decode(ZBitReader* br, const ZHuff* h) {
    int32_t code = 0;
    int32_t first = 0;
    int32_t index = 0;
    for (int32_t len = 1; len <= h->max_bits; ++len) {
        code |= (int32_t)zbr_get(br, 1);
        if (br->err) return -1;
        int32_t c = h->count[len];
        if (code - c < first) {
            return (int32_t)h->symbol[index + (code - first)];
        }
        index += c;
        first += c;
        first <<= 1;
        code <<= 1;
    }
    br->err = 1;
    return -1;
}

ZANPS_API int32_t zanps_zlib_decompress(
    const uint8_t* src,
    int32_t src_len,
    uint8_t* dst,
    int32_t dst_len)
{
    if (!src || !dst || src_len < 6 || dst_len < 0) return -1;
    uint8_t cmf = src[0];
    uint8_t flg = src[1];
    if ((cmf & 0x0Fu) != 8u) return -1;
    if ((((uint32_t)cmf * 256u + (uint32_t)flg) % 31u) != 0u) return -1;
    if ((flg & 0x20u) != 0u) return -1; /* FDICT preset dict not used in PSD/PNG */

    ZBitReader br;
    br.src = src + 2;
    br.len = src_len - 6; /* exclude 2-byte header and 4-byte Adler-32 */
    br.pos = 0;
    br.acc = 0u;
    br.bits = 0;
    br.err = 0;

    int32_t out_pos = 0;
    int32_t bfinal = 0;

    static const uint8_t CL_ORDER[19] = {
        16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
    };

    while (!bfinal && !br.err) {
        bfinal = (int32_t)zbr_get(&br, 1);
        int32_t btype = (int32_t)zbr_get(&br, 2);
        if (br.err) return -1;

        if (btype == 0) {
            zbr_align_byte(&br);
            uint32_t b0 = zbr_get(&br, 8);
            uint32_t b1 = zbr_get(&br, 8);
            uint32_t nb0 = zbr_get(&br, 8);
            uint32_t nb1 = zbr_get(&br, 8);
            if (br.err) return -1;
            uint16_t len16 = (uint16_t)(b0 | (b1 << 8));
            uint16_t nlen16 = (uint16_t)(nb0 | (nb1 << 8));
            if (((uint32_t)len16 ^ (uint32_t)nlen16) != 0xFFFFu) return -1;
            if (out_pos + (int32_t)len16 > dst_len) return -1;
            for (uint32_t k = 0; k < (uint32_t)len16; ++k) {
                dst[out_pos++] = (uint8_t)zbr_get(&br, 8);
                if (br.err) return -1;
            }
        } else if (btype == 1 || btype == 2) {
            ZHuff lit_h, dist_h;
            uint8_t lengths[320];
            if (btype == 1) {
                int32_t k = 0;
                for (; k <= 143; ++k) lengths[k] = 8u;
                for (; k <= 255; ++k) lengths[k] = 9u;
                for (; k <= 279; ++k) lengths[k] = 7u;
                for (; k <= 287; ++k) lengths[k] = 8u;
                if (zhuff_build(&lit_h, lengths, 288) != 0) return -1;
                for (k = 0; k < 30; ++k) lengths[k] = 5u;
                if (zhuff_build(&dist_h, lengths, 30) != 0) return -1;
            } else {
                int32_t hlit = (int32_t)zbr_get(&br, 5) + 257;
                int32_t hdist = (int32_t)zbr_get(&br, 5) + 1;
                int32_t hclen = (int32_t)zbr_get(&br, 4) + 4;
                if (br.err || hlit > 286 || hdist > 30) return -1;

                uint8_t cl_lens[19];
                memset(cl_lens, 0, sizeof(cl_lens));
                for (int32_t k = 0; k < hclen; ++k) {
                    cl_lens[CL_ORDER[k]] = (uint8_t)zbr_get(&br, 3);
                }
                if (br.err) return -1;
                ZHuff cl_h;
                if (zhuff_build(&cl_h, cl_lens, 19) != 0) return -1;

                int32_t total = hlit + hdist;
                int32_t idx = 0;
                while (idx < total) {
                    int32_t sym = zhuff_decode(&br, &cl_h);
                    if (sym < 0) return -1;
                    if (sym < 16) {
                        lengths[idx++] = (uint8_t)sym;
                    } else if (sym == 16) {
                        if (idx == 0) return -1;
                        uint8_t prev = lengths[idx - 1];
                        int32_t rep = (int32_t)zbr_get(&br, 2) + 3;
                        if (br.err || idx + rep > total) return -1;
                        for (int32_t r = 0; r < rep; ++r) lengths[idx++] = prev;
                    } else if (sym == 17) {
                        int32_t rep = (int32_t)zbr_get(&br, 3) + 3;
                        if (br.err || idx + rep > total) return -1;
                        for (int32_t r = 0; r < rep; ++r) lengths[idx++] = 0u;
                    } else if (sym == 18) {
                        int32_t rep = (int32_t)zbr_get(&br, 7) + 11;
                        if (br.err || idx + rep > total) return -1;
                        for (int32_t r = 0; r < rep; ++r) lengths[idx++] = 0u;
                    } else {
                        return -1;
                    }
                }
                if (zhuff_build(&lit_h, lengths, hlit) != 0) return -1;
                if (zhuff_build(&dist_h, lengths + hlit, hdist) != 0) return -1;
            }

            for (;;) {
                int32_t sym = zhuff_decode(&br, &lit_h);
                if (sym < 0) return -1;
                if (sym < 256) {
                    if (out_pos >= dst_len) return -1;
                    dst[out_pos++] = (uint8_t)sym;
                } else if (sym == 256) {
                    break;
                } else {
                    int32_t lc = sym - 257;
                    if (lc < 0 || lc >= 29) return -1;
                    int32_t match_len = Z_LEN_BASE[lc];
                    if (Z_LEN_EXTRA[lc] > 0) {
                        match_len += (int32_t)zbr_get(&br, Z_LEN_EXTRA[lc]);
                        if (br.err) return -1;
                    }
                    int32_t dc = zhuff_decode(&br, &dist_h);
                    if (dc < 0 || dc >= 30) return -1;
                    int32_t dist = Z_DIST_BASE[dc];
                    if (Z_DIST_EXTRA[dc] > 0) {
                        dist += (int32_t)zbr_get(&br, Z_DIST_EXTRA[dc]);
                        if (br.err) return -1;
                    }
                    if (dist <= 0 || dist > out_pos || out_pos + match_len > dst_len) return -1;
                    for (int32_t m = 0; m < match_len; ++m) {
                        dst[out_pos] = dst[out_pos - dist];
                        out_pos++;
                    }
                }
            }
        } else {
            return -1;
        }
    }
    if (br.err) return -1;

    uint32_t expected_adler = ((uint32_t)src[src_len - 4] << 24)
                            | ((uint32_t)src[src_len - 3] << 16)
                            | ((uint32_t)src[src_len - 2] << 8)
                            | (uint32_t)src[src_len - 1];
    uint32_t actual_adler = zanps_adler32(dst, (size_t)out_pos);
    if (actual_adler != expected_adler) return -1;

    return out_pos;
}

static int32_t png_write_chunk(uint8_t* dst, int32_t cap, int32_t pos, const char tag[4], const uint8_t* payload, int32_t len) {
    if (len < 0 || pos + 12 + len > cap) return -1;
    put_be32(dst + pos, (uint32_t)len);
    dst[pos + 4] = (uint8_t)tag[0];
    dst[pos + 5] = (uint8_t)tag[1];
    dst[pos + 6] = (uint8_t)tag[2];
    dst[pos + 7] = (uint8_t)tag[3];
    if (len > 0 && payload) {
        memcpy(dst + pos + 8, payload, (size_t)len);
    }
    uint32_t crc = zanps_crc32_update(0u, dst + pos + 4, (size_t)(len + 4));
    put_be32(dst + pos + 8 + len, crc);
    return pos + 12 + len;
}

ZANPS_API int32_t zanps_encode_png_argb(
    const uint32_t* pixels,
    int32_t w,
    int32_t h,
    uint8_t* dst,
    int32_t dst_cap)
{
    if (w <= 0 || h <= 0) return -1;
    int64_t row_raw = 1LL + (int64_t)w * 4LL;
    int64_t raw_len64 = row_raw * (int64_t)h;
    if (raw_len64 <= 0 || raw_len64 > 0x3FFFFFFFLL) return -1;
    int32_t raw_len = (int32_t)raw_len64;
    int32_t z_bound = raw_len + (raw_len / 65535 + 2) * 5 + 16;
    int32_t total_bound = 8 + 25 + 12 + z_bound + 12;
    if (!dst) return total_bound;
    if (!pixels || dst_cap < total_bound) return -1;

    uint8_t* raw = (uint8_t*)malloc((size_t)raw_len);
    uint8_t* zbuf = (uint8_t*)malloc((size_t)z_bound);
    if (!raw || !zbuf) {
        free(raw);
        free(zbuf);
        return -1;
    }

    for (int32_t y = 0; y < h; ++y) {
        const uint32_t* srow = pixels + (size_t)y * (size_t)w;
        uint8_t* drow = raw + (size_t)y * (size_t)row_raw;
        drow[0] = 1u; /* PNG Sub filter */
        uint8_t pr = 0u, pg = 0u, pb = 0u, pa = 0u;
        uint8_t* p = drow + 1;
        for (int32_t x = 0; x < w; ++x) {
            uint32_t px = srow[x];
            uint8_t a = (uint8_t)((px >> 24) & 0xFFu);
            uint8_t r = (uint8_t)((px >> 16) & 0xFFu);
            uint8_t g = (uint8_t)((px >> 8) & 0xFFu);
            uint8_t b = (uint8_t)(px & 0xFFu);
            p[0] = (uint8_t)(r - pr);
            p[1] = (uint8_t)(g - pg);
            p[2] = (uint8_t)(b - pb);
            p[3] = (uint8_t)(a - pa);
            pr = r; pg = g; pb = b; pa = a;
            p += 4;
        }
    }

    int32_t zlen = zanps_zlib_compress(raw, raw_len, zbuf, z_bound);
    free(raw);
    if (zlen <= 0) {
        free(zbuf);
        return -1;
    }

    static const uint8_t PNG_SIG[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    memcpy(dst, PNG_SIG, 8);
    int32_t pos = 8;

    uint8_t ihdr[13];
    put_be32(ihdr + 0, (uint32_t)w);
    put_be32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 8u;  /* bit depth */
    ihdr[9] = 6u;  /* RGBA */
    ihdr[10] = 0u; /* deflate */
    ihdr[11] = 0u; /* adaptive filter */
    ihdr[12] = 0u; /* non-interlaced */
    pos = png_write_chunk(dst, dst_cap, pos, "IHDR", ihdr, 13);
    if (pos < 0) { free(zbuf); return -1; }

    pos = png_write_chunk(dst, dst_cap, pos, "IDAT", zbuf, zlen);
    free(zbuf);
    if (pos < 0) return -1;

    pos = png_write_chunk(dst, dst_cap, pos, "IEND", NULL, 0);
    return pos;
}

ZANPS_API int32_t zanps_seamless_blend(
    uint32_t* dst,
    const uint32_t* src,
    int32_t w,
    int32_t h,
    const uint8_t* sel_mask,
    int32_t feather_px,
    int32_t color_match_pct)
{
    if (!dst || !src || w <= 0 || h <= 0) return -1;
    size_t count = (size_t)w * (size_t)h;
    int32_t frad = i32_clamp(feather_px, 0, 48);
    float cm_strength = (float)i32_clamp(color_match_pct, 0, 100) / 100.0f;

    uint8_t* eff_mask = (uint8_t*)malloc(count);
    if (!eff_mask) return -1;
    if (sel_mask) {
        memcpy(eff_mask, sel_mask, count);
    } else {
        memset(eff_mask, 255, count);
    }

    /* 1. Compute border ring color statistics (Reinhard boundary color/luma alignment). */
    double dst_sum_r = 0.0, dst_sum_g = 0.0, dst_sum_b = 0.0;
    double dst_sq_r = 0.0, dst_sq_g = 0.0, dst_sq_b = 0.0;
    double dst_cnt = 0.0;
    double src_sum_r = 0.0, src_sum_g = 0.0, src_sum_b = 0.0;
    double src_sq_r = 0.0, src_sq_g = 0.0, src_sq_b = 0.0;
    double src_cnt = 0.0;

    if (cm_strength > 0.001f && sel_mask != NULL) {
        int32_t band = frad > 4 ? frad : 4;
        if (band > 16) band = 16;
        for (int32_t y = 0; y < h; ++y) {
            for (int32_t x = 0; x < w; ++x) {
                size_t idx = (size_t)y * (size_t)w + (size_t)x;
                uint8_t m = eff_mask[idx];
                int32_t near_edge = 0;
                int32_t x0 = x - band < 0 ? 0 : x - band;
                int32_t x1 = x + band >= w ? w - 1 : x + band;
                int32_t y0 = y - band < 0 ? 0 : y - band;
                int32_t y1 = y + band >= h ? h - 1 : y + band;
                if (m > 128u) {
                    if (eff_mask[(size_t)y0 * (size_t)w + (size_t)x] < 128u ||
                        eff_mask[(size_t)y1 * (size_t)w + (size_t)x] < 128u ||
                        eff_mask[(size_t)y * (size_t)w + (size_t)x0] < 128u ||
                        eff_mask[(size_t)y * (size_t)w + (size_t)x1] < 128u) {
                        near_edge = 1;
                    }
                    if (near_edge) {
                        uint32_t sp = src[idx];
                        if (((sp >> 24) & 0xFFu) > 32u) {
                            double sr = (double)((sp >> 16) & 0xFFu);
                            double sg = (double)((sp >> 8) & 0xFFu);
                            double sb = (double)(sp & 0xFFu);
                            src_sum_r += sr; src_sum_g += sg; src_sum_b += sb;
                            src_sq_r += sr * sr; src_sq_g += sg * sg; src_sq_b += sb * sb;
                            src_cnt += 1.0;
                        }
                    }
                } else {
                    if (eff_mask[(size_t)y0 * (size_t)w + (size_t)x] > 128u ||
                        eff_mask[(size_t)y1 * (size_t)w + (size_t)x] > 128u ||
                        eff_mask[(size_t)y * (size_t)w + (size_t)x0] > 128u ||
                        eff_mask[(size_t)y * (size_t)w + (size_t)x1] > 128u) {
                        near_edge = 1;
                    }
                    if (near_edge) {
                        uint32_t dp = dst[idx];
                        if (((dp >> 24) & 0xFFu) > 32u) {
                            double dr = (double)((dp >> 16) & 0xFFu);
                            double dg = (double)((dp >> 8) & 0xFFu);
                            double db = (double)(dp & 0xFFu);
                            dst_sum_r += dr; dst_sum_g += dg; dst_sum_b += db;
                            dst_sq_r += dr * dr; dst_sq_g += dg * dg; dst_sq_b += db * db;
                            dst_cnt += 1.0;
                        }
                    }
                }
            }
        }
    }

    float gain_r = 1.0f, gain_g = 1.0f, gain_b = 1.0f;
    float shift_r = 0.0f, shift_g = 0.0f, shift_b = 0.0f;
    if (dst_cnt >= 8.0 && src_cnt >= 8.0 && cm_strength > 0.001f) {
        double dmr = dst_sum_r / dst_cnt, dmg = dst_sum_g / dst_cnt, dmb = dst_sum_b / dst_cnt;
        double smr = src_sum_r / src_cnt, smg = src_sum_g / src_cnt, smb = src_sum_b / src_cnt;
        double dvr = dst_sq_r / dst_cnt - dmr * dmr; if (dvr < 16.0) dvr = 16.0;
        double dvg = dst_sq_g / dst_cnt - dmg * dmg; if (dvg < 16.0) dvg = 16.0;
        double dvb = dst_sq_b / dst_cnt - dmb * dmb; if (dvb < 16.0) dvb = 16.0;
        double svr = src_sq_r / src_cnt - smr * smr; if (svr < 16.0) svr = 16.0;
        double svg = src_sq_g / src_cnt - smg * smg; if (svg < 16.0) svg = 16.0;
        double svb = src_sq_b / src_cnt - smb * smb; if (svb < 16.0) svb = 16.0;

        float gr = (float)sqrt(dvr / svr); if (gr < 0.65f) gr = 0.65f; if (gr > 1.55f) gr = 1.55f;
        float gg = (float)sqrt(dvg / svg); if (gg < 0.65f) gg = 0.65f; if (gg > 1.55f) gg = 1.55f;
        float gb = (float)sqrt(dvb / svb); if (gb < 0.65f) gb = 0.65f; if (gb > 1.55f) gb = 1.55f;

        gain_r = 1.0f + (gr - 1.0f) * cm_strength;
        gain_g = 1.0f + (gg - 1.0f) * cm_strength;
        gain_b = 1.0f + (gb - 1.0f) * cm_strength;
        shift_r = (float)(dmr - smr * (double)gain_r) * cm_strength;
        shift_g = (float)(dmg - smg * (double)gain_g) * cm_strength;
        shift_b = (float)(dmb - smb * (double)gain_b) * cm_strength;
    }

    /* 2. Apply inward-safe feathering to selection mask so edges transition smoothly. */
    if (frad > 0 && sel_mask != NULL) {
        zanps_feather_mask(eff_mask, w, h, frad);
    }

    /* 3. Color-matched alpha composite. */
    int32_t modified = 0;
    for (size_t i = 0; i < count; ++i) {
        uint32_t mv = eff_mask[i];
        if (mv == 0u) continue;
        uint32_t sp = src[i];
        uint32_t sa = (sp >> 24) & 0xFFu;
        if (sa == 0u) continue;
        uint32_t eff_sa = (mv == 255u) ? sa : div255(sa * mv);
        if (eff_sa == 0u) continue;

        float sr = (float)((sp >> 16) & 0xFFu) * gain_r + shift_r;
        float sg = (float)((sp >> 8) & 0xFFu) * gain_g + shift_g;
        float sb = (float)(sp & 0xFFu) * gain_b + shift_b;
        uint32_t cr = u32_clamp((int32_t)(sr + 0.5f));
        uint32_t cg = u32_clamp((int32_t)(sg + 0.5f));
        uint32_t cb = u32_clamp((int32_t)(sb + 0.5f));
        uint32_t adj_sp = (sa << 24) | (cr << 16) | (cg << 8) | cb;
        dst[i] = composite_pixel_straight(dst[i], adj_sp, ZANPS_BLEND_NORMAL, eff_sa);
        modified++;
    }

    free(eff_mask);
    return modified;
}

static inline float zanps_srgb8_to_linear(uint32_t c8) {
    float v = (float)c8 / 255.0f;
    if (v <= 0.04045f) return v / 12.92f;
    return powf((v + 0.055f) / 1.055f, 2.4f);
}

static inline float zanps_linear_to_srgb_f(float l) {
    if (l <= 0.0f) return 0.0f;
    if (l >= 1.0f) return 1.0f;
    if (l <= 0.0031308f) return l * 12.92f;
    return 1.055f * powf(l, 1.0f / 2.4f) - 0.055f;
}

static inline float tpdf_noise_xy(uint32_t x, uint32_t y, uint32_t ch) {
    uint32_t h1 = (x * 73856093u) ^ (y * 19349663u) ^ (ch * 83492791u);
    h1 ^= h1 >> 16; h1 *= 0x7FEB352Du; h1 ^= h1 >> 15;
    uint32_t h2 = h1 * 0x846CA68Bu;
    h2 ^= h2 >> 16;
    float u1 = (float)(h1 & 0xFFFFu) / 65536.0f;
    float u2 = (float)(h2 & 0xFFFFu) / 65536.0f;
    return (u1 + u2 - 1.0f); /* Triangular PDF in [-1, +1] */
}

ZANPS_API void zanps_tonal_adjust_dithered(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t exposure_x100,
    int32_t gamma_x100,
    int32_t lift_x100,
    int32_t gain_x100,
    const uint8_t* sel_mask)
{
    if (!pixels || w <= 0 || h <= 0) return;
    float ev = (float)i32_clamp(exposure_x100, -400, 400) / 100.0f;
    float gamma = (float)i32_clamp(gamma_x100 > 0 ? gamma_x100 : 100, 20, 400) / 100.0f;
    float lift = (float)i32_clamp(lift_x100, -50, 50) / 100.0f;
    float gain = (float)i32_clamp(gain_x100 > 0 ? gain_x100 : 100, 10, 300) / 100.0f;
    float exp_mul = powf(2.0f, ev) * gain;
    float inv_gamma = 1.0f / gamma;

    for (int32_t y = 0; y < h; ++y) {
        size_t row = (size_t)y * (size_t)w;
        for (int32_t x = 0; x < w; ++x) {
            size_t idx = row + (size_t)x;
            uint32_t mv = sel_mask ? (uint32_t)sel_mask[idx] : 255u;
            if (mv == 0u) continue;
            uint32_t p = pixels[idx];
            uint32_t a = (p >> 24) & 0xFFu;
            if (a == 0u) continue;

            uint32_t r8 = (p >> 16) & 0xFFu;
            uint32_t g8 = (p >> 8) & 0xFFu;
            uint32_t b8 = p & 0xFFu;

            float lr = zanps_srgb8_to_linear(r8) * exp_mul + lift;
            float lg = zanps_srgb8_to_linear(g8) * exp_mul + lift;
            float lb = zanps_srgb8_to_linear(b8) * exp_mul + lift;
            if (lr < 0.0f) lr = 0.0f;
            if (lg < 0.0f) lg = 0.0f;
            if (lb < 0.0f) lb = 0.0f;

            float sr = zanps_linear_to_srgb_f(powf(lr, inv_gamma)) * 255.0f;
            float sg = zanps_linear_to_srgb_f(powf(lg, inv_gamma)) * 255.0f;
            float sb = zanps_linear_to_srgb_f(powf(lb, inv_gamma)) * 255.0f;

            /* Add 1-LSB TPDF dithering before quantization to prevent 8-bit tonal banding. */
            uint32_t nr = u32_clamp((int32_t)floorf(sr + 0.5f + 0.5f * tpdf_noise_xy((uint32_t)x, (uint32_t)y, 0u)));
            uint32_t ng = u32_clamp((int32_t)floorf(sg + 0.5f + 0.5f * tpdf_noise_xy((uint32_t)x, (uint32_t)y, 1u)));
            uint32_t nb = u32_clamp((int32_t)floorf(sb + 0.5f + 0.5f * tpdf_noise_xy((uint32_t)x, (uint32_t)y, 2u)));

            if (mv < 255u) {
                nr = r8 + (uint32_t)(((int32_t)nr - (int32_t)r8) * (int32_t)mv / 255);
                ng = g8 + (uint32_t)(((int32_t)ng - (int32_t)g8) * (int32_t)mv / 255);
                nb = b8 + (uint32_t)(((int32_t)nb - (int32_t)b8) * (int32_t)mv / 255);
            }
            pixels[idx] = (a << 24) | (nr << 16) | (ng << 8) | nb;
        }
    }
}




