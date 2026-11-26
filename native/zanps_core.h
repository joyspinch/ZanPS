#ifndef ZANPS_CORE_H
#define ZANPS_CORE_H

#include <stdint.h>

#ifdef _WIN32
  #ifdef ZANPS_CORE_BUILD_DLL
    #define ZANPS_API __declspec(dllexport)
  #else
    #define ZANPS_API
  #endif
#else
  #define ZANPS_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum ZanpsBlendMode {
    ZANPS_BLEND_NORMAL     = 0,
    ZANPS_BLEND_MULTIPLY   = 1,
    ZANPS_BLEND_SCREEN     = 2,
    ZANPS_BLEND_OVERLAY    = 3,
    ZANPS_BLEND_SOFT_LIGHT = 4,
    ZANPS_BLEND_DARKEN     = 5,
    ZANPS_BLEND_LIGHTEN    = 6
} ZanpsBlendMode;

/* Composite src over dst (both ARGB8888: 0xAARRGGBB).
 * opacity: 0..255. mask: optional w*h alpha mask (0..255), NULL = full coverage. */
ZANPS_API void zanps_tile_blend(
    uint32_t* dst,
    const uint32_t* src,
    int32_t w,
    int32_t h,
    int32_t mode,
    int32_t opacity,
    const uint8_t* mask);

/* Stamp a soft or hard circular brush / eraser dab.
 * cx_q8, cy_q8, radius_q8 are fixed-point Q24.8 (pixel * 256).
 * hardness: 0..1000 (1000 = hard edge, 0 = full cosine/smoothstep falloff).
 * flow: 0..255. is_eraser: 0 = paint argb, 1 = erase alpha. */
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
    const uint8_t* mask);

/* Separable premultiplied-alpha Gaussian blur.
 * src and dst may alias (temp buffer allocated internally). radius: 1..64. */
ZANPS_API int32_t zanps_gaussian_blur(
    uint32_t* dst,
    const uint32_t* src,
    int32_t w,
    int32_t h,
    int32_t radius);

/* Non-destructive color/tone adjustments in-place.
 * brightness: -100..100, contrast: -100..100, saturation: -100..100, warmth: -100..100. */
ZANPS_API void zanps_adjust_color(
    uint32_t* pixels,
    int32_t count,
    int32_t brightness,
    int32_t contrast,
    int32_t saturation,
    int32_t warmth,
    const uint8_t* mask);

/* Non-recursive scanline flood fill (returns number of modified pixels, or -1 on alloc error). */
ZANPS_API int32_t zanps_flood_fill(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t seed_x,
    int32_t seed_y,
    uint32_t fill_argb,
    int32_t tolerance,
    const uint8_t* mask);

/* Magic Wand selection mask generator (out_mask must be w*h bytes).
 * contiguous: 1 = 4-way flood from seed, 0 = global color range match.
 * Returns selected pixel count, or -1 on error. */
ZANPS_API int32_t zanps_magic_wand_mask(
    const uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t seed_x,
    int32_t seed_y,
    int32_t tolerance,
    int32_t contiguous,
    uint8_t* out_mask);

/* Separable box/triangle approximation feathering on 8-bit selection/AI mask. */
ZANPS_API int32_t zanps_feather_mask(
    uint8_t* mask,
    int32_t w,
    int32_t h,
    int32_t radius);

/* High-precision fixed-point bilinear resize for ARGB8888 buffers. */
ZANPS_API void zanps_resize_bilinear(
    uint32_t* dst,
    int32_t dst_w,
    int32_t dst_h,
    const uint32_t* src,
    int32_t src_w,
    int32_t src_h);

#ifdef __cplusplus
}
#endif

#endif /* ZANPS_CORE_H */
