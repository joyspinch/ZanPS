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
    ZANPS_BLEND_NORMAL      = 0,
    ZANPS_BLEND_MULTIPLY    = 1,
    ZANPS_BLEND_SCREEN      = 2,
    ZANPS_BLEND_OVERLAY     = 3,
    ZANPS_BLEND_SOFT_LIGHT  = 4,
    ZANPS_BLEND_DARKEN      = 5,
    ZANPS_BLEND_LIGHTEN     = 6,
    ZANPS_BLEND_COLOR_DODGE = 7,
    ZANPS_BLEND_COLOR_BURN   = 8,
    ZANPS_BLEND_DIFFERENCE   = 9,
    ZANPS_BLEND_EXCLUSION    = 10,
    ZANPS_BLEND_LINEAR_BURN  = 11,
    ZANPS_BLEND_LINEAR_DODGE = 12,
    ZANPS_BLEND_HARD_LIGHT   = 13,
    ZANPS_BLEND_SUBTRACT     = 14,
    ZANPS_BLEND_DIVIDE       = 15,
    ZANPS_BLEND_HUE          = 16,
    ZANPS_BLEND_SATURATION   = 17,
    ZANPS_BLEND_COLOR        = 18,
    ZANPS_BLEND_LUMINOSITY   = 19,
    ZANPS_BLEND_VIVID_LIGHT  = 20,
    ZANPS_BLEND_LINEAR_LIGHT = 21,
    ZANPS_BLEND_PIN_LIGHT    = 22,
    ZANPS_BLEND_HARD_MIX     = 23,
    ZANPS_BLEND_DARKER_COLOR = 24,
    ZANPS_BLEND_LIGHTER_COLOR= 25,
    ZANPS_BLEND_DISSOLVE     = 26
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

/* Separable premultiplied-alpha Lanczos-3 resize for sharp downscaling & upscaling. */
ZANPS_API int32_t zanps_resize_lanczos3(
    uint32_t* dst,
    int32_t dst_w,
    int32_t dst_h,
    const uint32_t* src,
    int32_t src_w,
    int32_t src_h);

/* Unsharp Mask (USM) sharpening: radius 1..16, amount_pct 0..400, threshold 0..64. */
ZANPS_API int32_t zanps_unsharp_mask(
    uint32_t* dst,
    const uint32_t* src,
    int32_t w,
    int32_t h,
    int32_t radius,
    int32_t amount_pct,
    int32_t threshold);

/* HSL adjustment: hue_deg (-180..180), sat_pct (-100..100), light_pct (-100..100). */
ZANPS_API void zanps_adjust_hsl(
    uint32_t* pixels,
    int32_t count,
    int32_t hue_deg,
    int32_t sat_pct,
    int32_t light_pct,
    const uint8_t* mask);

/* Fast 256-entry per-channel LUT transform (Levels, Curves, Invert, etc.). */
ZANPS_API void zanps_apply_lut_rgb(
    uint32_t* pixels,
    int32_t count,
    const uint8_t* lut_r,
    const uint8_t* lut_g,
    const uint8_t* lut_b,
    const uint8_t* mask);

/* Bilinear premultiplied-alpha affine transform for Free Transform (scale + rotate + translate).
 * angle_mdeg: rotation angle in millidegrees (1000 = 1 deg); scale_x_q8/scale_y_q8: Q8 scale (256 = 1.0). */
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
    int32_t ty_q8);

/* Extended tile blend supporting alpha-lock (preserve_dst_alpha != 0). */
ZANPS_API void zanps_tile_blend_ex(
    uint32_t* dst,
    const uint32_t* src,
    int32_t w,
    int32_t h,
    int32_t mode,
    int32_t opacity,
    const uint8_t* mask,
    int32_t preserve_dst_alpha);

/* PackBits RLE decode/encode (Adobe PSD compression=1). Returns output byte count or -1 on error. */
ZANPS_API int32_t zanps_packbits_decode(
    const uint8_t* src,
    int32_t src_len,
    uint8_t* dst,
    int32_t dst_len);

ZANPS_API int32_t zanps_packbits_encode(
    const uint8_t* src,
    int32_t src_len,
    uint8_t* dst,
    int32_t dst_cap);

/* Planar ARGB <-> R,G,B,A channel conversion for PSD I/O. */
ZANPS_API void zanps_argb_to_planes(
    const uint32_t* argb,
    int32_t count,
    uint8_t* plane_r,
    uint8_t* plane_g,
    uint8_t* plane_b,
    uint8_t* plane_a);

ZANPS_API void zanps_planes_to_argb(
    const uint8_t* plane_r,
    const uint8_t* plane_g,
    const uint8_t* plane_b,
    const uint8_t* plane_a,
    int32_t count,
    uint32_t* argb);

/* Radial cinema vignette filter: strength_pct (0..100), midpoint_pct (10..90). */
ZANPS_API void zanps_vignette(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t strength_pct,
    int32_t midpoint_pct);

/* Block mosaic / pixelate filter: block_size (2..64), optional 8-bit selection mask. */
ZANPS_API void zanps_mosaic(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t block_size,
    const uint8_t* mask);

/* Fast deterministic film grain / noise filter: amount_pct (1..100), monochrome (0|1). */
ZANPS_API void zanps_add_noise(
    uint32_t* pixels,
    int32_t count,
    int32_t amount_pct,
    int32_t monochrome,
    uint32_t seed,
    const uint8_t* mask);

/* Color Balance: cyan_red (-100..100), magenta_green (-100..100), yellow_blue (-100..100). */
ZANPS_API void zanps_color_balance(
    uint32_t* pixels,
    int32_t count,
    int32_t cyan_red,
    int32_t magenta_green,
    int32_t yellow_blue,
    int32_t preserve_luma,
    const uint8_t* mask);

/* Binary threshold filter: level (1..254), optional 8-bit selection mask. */
ZANPS_API void zanps_threshold(
    uint32_t* pixels,
    int32_t count,
    int32_t level,
    const uint8_t* mask);

/* O(N) morphological boundary stroke along 8-bit mask (or canvas border if mask == NULL). */
ZANPS_API int32_t zanps_stroke_mask(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    const uint8_t* mask,
    uint32_t argb,
    int32_t width_px);

/* Separable morphological expand (delta_px > 0) or contract (delta_px < 0) on 8-bit mask.
 * Returns count of non-zero mask pixels after modification, or -1 on error. */
ZANPS_API int32_t zanps_modify_mask(
    uint8_t* mask,
    int32_t w,
    int32_t h,
    int32_t delta_px);

/* Spot Healing Brush dab: harmonic ring-weighted boundary inpainting into dst (ARGB8888).
 * src_ref: optional pre-stroke snapshot of size w*h (if NULL, samples from dst). */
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
    int32_t preserve_alpha);

/* Non-destructive Layer Effects renderer: Drop Shadow + Chamfer-distance Outer Stroke. */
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
    uint32_t* out_stroke_argb);

/* Photographic Dodge (mode=0) & Burn (mode=1) retouching brush dab. */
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
    int32_t preserve_alpha);

/* Alpha-preserving adjustment layer blender: blends adjusted RGB (adj) over dst
 * using dst's original alpha, blend mode, opacity (0..255), and optional mask. */
ZANPS_API void zanps_blend_adjustment(
    uint32_t* dst,
    const uint32_t* adj,
    int32_t w,
    int32_t h,
    int32_t mode,
    int32_t opacity,
    const uint8_t* mask);

/* Local Retouching Brush dab: mode 0 = Blur, 1 = Sharpen, 2 = Smudge.
 * dir_x_q8, dir_y_q8: stroke direction vector in Q24.8 pixels (used by Smudge).
 * strength_255: 1..255. */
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
    int32_t preserve_alpha);

/* Perceptual Color Range soft mask generator (0..255 smoothstep falloff).
 * fuzziness: 1..220. Returns selected (non-zero) pixel count, or -1 on error. */
ZANPS_API int32_t zanps_color_range_mask(
    const uint32_t* pixels,
    int32_t w,
    int32_t h,
    uint32_t target_argb,
    int32_t fuzziness,
    uint8_t* out_mask);

/* Analytical SDF anti-aliased vector shape renderer.
 * shape_kind: 0 = Rounded Rect, 1 = Ellipse, 2 = Line/Capsule. */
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
    const uint8_t* sel_mask);

/* Liquify deformation brush dab: mode 0 = Forward Warp, 1 = Bloat, 2 = Pucker.
 * dir_x_q8, dir_y_q8: warp displacement direction in Q24.8 pixels. */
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
    int32_t preserve_alpha);

/* Content-Aware Fill (Telea directional gradient-guided inpainting) across sel_mask.
 * Returns count of modified pixels, or -1 on error. */
ZANPS_API int32_t zanps_content_aware_fill(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    const uint8_t* sel_mask,
    int32_t preserve_alpha);

/* Directional premultiplied-alpha Motion Blur: angle_deg (-180..180), distance_px (1..64). */
ZANPS_API int32_t zanps_motion_blur(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t angle_deg,
    int32_t distance_px,
    const uint8_t* sel_mask);

/* High Pass detail-isolation filter: 128 + (orig - blur(radius)), radius (1..64). */
ZANPS_API int32_t zanps_high_pass(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t radius,
    const uint8_t* sel_mask);

/* Cubic Bezier vector path rasterizer (Q24.8 anchor/handle coordinates).
 * op_mode: 0 = Build anti-aliased selection mask (into out_mask),
 *          1 = Fill path (into pixels),
 *          2 = Stroke path (into pixels, width=stroke_width).
 * Returns selected/modified pixel count, or -1 on error. */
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
    const uint8_t* sel_mask);

/* Halo-free local tone mapping: Shadows/Highlights recovery.
 * shadows_pct: 0..100, highlights_pct: 0..100, radius: 4..48. */
ZANPS_API int32_t zanps_shadows_highlights(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t shadows_pct,
    int32_t highlights_pct,
    int32_t radius,
    const uint8_t* sel_mask);

/* Perceptual smart saturation (Vibrance) with skin-tone protection.
 * vibrance: -100..100. */
ZANPS_API void zanps_vibrance(
    uint32_t* pixels,
    int32_t count,
    int32_t vibrance,
    const uint8_t* sel_mask);

/* Channel quantization (Posterize): levels 2..32. */
ZANPS_API void zanps_posterize(
    uint32_t* pixels,
    int32_t count,
    int32_t levels,
    const uint8_t* sel_mask);

/* Radial Blur (Spin / Zoom) with premultiplied bilinear sampling.
 * mode: 0 = Zoom (inward speed blur), 1 = Spin (rotational blur).
 * amount: 1..100, cx_pct/cy_pct: 0..100 (50,50 = center). */
ZANPS_API int32_t zanps_radial_blur(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t mode,
    int32_t amount,
    int32_t cx_pct,
    int32_t cy_pct,
    const uint8_t* sel_mask);

/* Directional Emboss relief filter: angle_deg (-180..180), height_px (1..8), amount_pct (20..300). */
ZANPS_API int32_t zanps_emboss(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t angle_deg,
    int32_t height_px,
    int32_t amount_pct,
    const uint8_t* sel_mask);

/* Sobel 3x3 Find Edges / Sketch filter: strength (1..5), invert (0=ink on white, 1=bright neon on black). */
ZANPS_API int32_t zanps_find_edges(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t strength,
    int32_t invert,
    const uint8_t* sel_mask);

/* Edge-preserving bilateral Surface Blur: radius (1..12), threshold (5..80). */
ZANPS_API int32_t zanps_surface_blur(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t radius,
    int32_t threshold,
    const uint8_t* sel_mask);

/* Camera Raw Dehaze (dark-channel atmospheric haze removal/addition): amount (-100..100). */
ZANPS_API int32_t zanps_dehaze(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t amount,
    const uint8_t* sel_mask);

/* Camera Raw Split Toning (Color Grading): hi_hue/sh_hue (0..360), hi_sat/sh_sat (0..100), balance (-100..100). */
ZANPS_API void zanps_split_toning(
    uint32_t* pixels,
    int32_t count,
    int32_t hi_hue,
    int32_t hi_sat,
    int32_t sh_hue,
    int32_t sh_sat,
    int32_t balance,
    const uint8_t* sel_mask);

/* Select & Mask edge refinement on 8-bit selection or layer mask.
 * smooth_px (0..16), feather_px (0..32), contrast_pct (0..100), shift_px (-16..16).
 * Returns non-zero pixel count after refinement, or -1 on error. */
ZANPS_API int32_t zanps_refine_mask(
    uint8_t* mask,
    int32_t w,
    int32_t h,
    int32_t smooth_px,
    int32_t feather_px,
    int32_t contrast_pct,
    int32_t shift_px);

/* 6-Channel Black & White Mixer (weights -200..300 for R/Y/G/C/B/M). */
ZANPS_API void zanps_black_white_mix(
    uint32_t* pixels,
    int32_t count,
    int32_t reds,
    int32_t yellows,
    int32_t greens,
    int32_t cyans,
    int32_t blues,
    int32_t magentas,
    const uint8_t* sel_mask);

/* Optical Photo Filter (lens warming/cooling/sepia): density_pct (1..100), preserve_luma (0|1). */
ZANPS_API void zanps_photo_filter(
    uint32_t* pixels,
    int32_t count,
    uint32_t tint_argb,
    int32_t density_pct,
    int32_t preserve_luma,
    const uint8_t* sel_mask);

/* 3x3 RGB Channel Mixer (percentages -200..200; monochrome != 0 uses rr/rg/rb as gray weights). */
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
    const uint8_t* sel_mask);

/* 256-bin Histogram Equalization (luma-CDF stretch preserving chroma ratios). */
ZANPS_API void zanps_equalize(
    uint32_t* pixels,
    int32_t count,
    const uint8_t* sel_mask);

/* Sliding-histogram Median Noise / Dust & Scratches filter: radius (1..6). */
ZANPS_API int32_t zanps_median_filter(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t radius,
    const uint8_t* sel_mask);

/* 4-corner Perspective / Skew / Distort transform via 8-DOF inverse homography.
 * Corners (x0..x3, y0..y3) are in Q24.8 destination pixels: TL, TR, BR, BL.
 * Returns 0 on success, -1 on invalid/degenerate quad. */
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
    int32_t x3_q8, int32_t y3_q8);

/* 3-stop perceptual luminance Gradient Map (Shadow -> Midtone -> Highlight).
 * midpoint_pct: 10..90 (50 = centered midtone). */
ZANPS_API void zanps_gradient_map(
    uint32_t* pixels,
    int32_t count,
    uint32_t shadow_argb,
    uint32_t mid_argb,
    uint32_t highlight_argb,
    int32_t midpoint_pct,
    const uint8_t* sel_mask);

/* Photographic Exposure / Offset / Gamma Correction.
 * exposure_x100: -500..500 (-5..+5 EV), offset_x100: -50..50, gamma_x100: 10..400 (100=1.0). */
ZANPS_API void zanps_exposure(
    uint32_t* pixels,
    int32_t count,
    int32_t exposure_x100,
    int32_t offset_x100,
    int32_t gamma_x100,
    const uint8_t* sel_mask);

/* Blend with Photoshop Blend-If luminance clipping + smooth feathering (0..64) and Fill Opacity. */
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
    int32_t feather);

/* Extended Layer Effects v2: Outer Glow (behind layer) + Inner Shadow & Color Overlay (inside layer). */
ZANPS_API int32_t zanps_render_layer_fx_extra(
    const uint32_t* layer_argb,
    const uint8_t* layer_mask,
    int32_t w,
    int32_t h,
    int32_t glow_en, uint32_t glow_color, int32_t glow_op_255, int32_t glow_radius,
    int32_t inner_en, uint32_t inner_color, int32_t inner_op_255, int32_t inner_off_x, int32_t inner_off_y, int32_t inner_blur,
    int32_t overlay_en, uint32_t overlay_color, int32_t overlay_op_255,
    uint32_t* out_glow_argb,
    uint32_t* out_inner_argb);

/* Headless anti-aliased multi-line text rasterizer for Live Editable Text Layers.
 * align: 0 = Left, 1 = Center, 2 = Right.
 * Returns number of pixels covered (>0), or -1 on invalid arguments. */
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
    int32_t line_height_pct);

/* 3D Color Lookup Table (.cube) with Tetrahedral Interpolation (DaVinci/PS standard).
 * lut_rgb: lut_size^3 * 3 floats in [0..1] (R-fastest: idx = r + N*(g + N*b)).
 * intensity_pct: 0..100. Returns 0 on success, -1 on invalid params. */
ZANPS_API int32_t zanps_apply_lut3d(
    uint32_t* pixels,
    int32_t count,
    const float* lut_rgb,
    int32_t lut_size,
    int32_t intensity_pct,
    const uint8_t* sel_mask);

/* Photoshop Selective Color (9 ranges: 0=R,1=Y,2=G,3=C,4=B,5=M,6=Whites,7=Neutrals,8=Blacks).
 * cyan/magenta/yellow/black: -100..100. absolute_mode: 0=Relative, 1=Absolute. */
ZANPS_API void zanps_selective_color(
    uint32_t* pixels,
    int32_t count,
    int32_t range_idx,
    int32_t cyan,
    int32_t magenta,
    int32_t yellow,
    int32_t black,
    int32_t absolute_mode,
    const uint8_t* sel_mask);

/* Camera Raw Clarity (midtone local contrast) & Texture (fine detail): -100..100 each. */
ZANPS_API int32_t zanps_clarity_texture(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t clarity,
    int32_t texture,
    const uint8_t* sel_mask);

/* Camera Raw 8-band HSL (Red/Orange/Yellow/Green/Aqua/Blue/Purple/Magenta).
 * hue_8: -100..100 (maps to -60..+60 deg), sat_8: -100..100, lum_8: -100..100. */
ZANPS_API void zanps_hsl_8band(
    uint32_t* pixels,
    int32_t count,
    const int32_t* hue_8,
    const int32_t* sat_8,
    const int32_t* lum_8,
    const uint8_t* sel_mask);

/* Select & Mask Decontaminate Colors: removes green/white color fringe on semi-transparent edges
 * by estimating pure foreground color from high-opacity interior neighbors.
 * amount_pct: 0..100, radius: 1..12. Returns 0 on success, -1 on error. */
ZANPS_API int32_t zanps_decontaminate_colors(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t amount_pct,
    int32_t radius,
    const uint8_t* sel_mask);

/* Sponge Brush dab: saturate_mode=0 (Desaturate) or 1 (Saturate) in Rec.709 luminance space. */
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
    const uint8_t* sel_mask);

/* Frequency-Separated Healing Brush dab: transplants high-frequency texture (src - src_low)
 * onto destination low-frequency lighting/color (dst_low) using O(1) summed-area tables. */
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
    const uint8_t* sel_mask);

/* Win32 System Clipboard ARGB8888 Image Write (CF_DIBV5 32bpp BGRA + Alpha).
 * Returns 0 on success, -1 on failure or unsupported platform. */
ZANPS_API int32_t zanps_clipboard_write_argb(
    const uint32_t* pixels,
    int32_t w,
    int32_t h);

/* Win32 System Clipboard ARGB8888 Image Read (CF_DIBV5 / CF_DIB 32bpp or 24bpp).
 * Pass out_pixels == NULL to query dimensions (*out_w, *out_h) before allocating.
 * Returns 0 on success, -1 if no bitmap is present or buffer is too small. */
ZANPS_API int32_t zanps_clipboard_read_argb(
    uint32_t* out_pixels,
    int32_t max_pixels,
    int32_t* out_w,
    int32_t* out_h);

/* CIE XYZ (D65) Matrix Color Space Conversion: 0=sRGB, 1=Display-P3, 2=AdobeRGB(1998). */
ZANPS_API void zanps_convert_colorspace(
    uint32_t* pixels,
    int32_t count,
    int32_t src_space,
    int32_t dst_space,
    const uint8_t* sel_mask);

/* CMYK Soft-Proofing (UCR/GCR coated offset gamut simulation) + Out-of-Gamut Warning.
 * Returns count of out-of-gamut pixels detected. */
ZANPS_API int32_t zanps_cmyk_soft_proof(
    uint32_t* pixels,
    int32_t count,
    int32_t ink_limit_pct,
    int32_t show_gamut_warning,
    uint32_t warning_argb,
    const uint8_t* sel_mask);

/* Linear-Light HDR Tone Mapping with Triangular-PDF Dithering.
 * operator_mode: 0=ACES Filmic, 1=Reinhard Extended, 2=AgX Cinema Roll-off.
 * exposure_ev_x100: -400..400, highlight_rolloff_pct: 0..100, shadow_lift_pct: -50..50. */
ZANPS_API void zanps_hdr_tonemap(
    uint32_t* pixels,
    int32_t count,
    int32_t operator_mode,
    int32_t exposure_ev_x100,
    int32_t highlight_rolloff_pct,
    int32_t shadow_lift_pct,
    int32_t dither_on,
    const uint8_t* sel_mask);

/* TrueType/OpenType system font anti-aliased UTF-8 (CJK + Latin) rasterizer via Win32 GDI.
 * Falls back to zanps_render_text_basic on non-Windows targets.
 * Returns number of pixels covered (>=0), or -1 on error. */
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
    int32_t line_height_pct);

/* Camera Raw Optical Lens Correction:
 * distortion: -100..100 (negative=barrel fix / positive=pincushion fix via Brown-Conrady k1/k2),
 * ca_red, ca_blue: -100..100 (lateral chromatic aberration red/cyan & blue/yellow fringe radial scale),
 * vignette_fix: -100..100 (optical corner brightness compensation),
 * auto_scale: 1 = auto zoom to avoid empty black corners. Returns 0 on success, -1 on error. */
ZANPS_API int32_t zanps_lens_correction(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t distortion,
    int32_t ca_red,
    int32_t ca_blue,
    int32_t vignette_fix,
    int32_t auto_scale,
    const uint8_t* sel_mask);

/* YCbCr Chroma & Luminance Edge-Preserving Bilateral Denoise:
 * luma_strength: 0..100, chroma_strength: 0..100, detail_preserve: 0..100.
 * Returns 0 on success, -1 on error. */
ZANPS_API int32_t zanps_denoise_chroma_luma(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t luma_strength,
    int32_t chroma_strength,
    int32_t detail_preserve,
    const uint8_t* sel_mask);

/* Non-destructive Text / Layer Warp (centers automatically on non-zero alpha bounds):
 * warp_style: 0=None, 1=Arc, 2=Wave, 3=Flag, 4=Bulge; bend_pct: -100..100.
 * Returns 0 on success, -1 on error. */
ZANPS_API int32_t zanps_warp_buffer(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t warp_style,
    int32_t bend_pct);

/* Layer Effects v3: Bevel & Emboss (Alpha heightfield Sobel normal directional lighting)
 * + Linear Angle Gradient Overlay (composited inside layer silhouette into out_v3_argb). */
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
    uint32_t* out_v3_argb);

/* Controllable Mesh Grid Warp using Catmull-Rom bicubic displacement field interpolation.
 * grid_cols, grid_rows: 2..16; dx_q8, dy_q8: grid_cols * grid_rows Q24.8 pixel displacements. */
ZANPS_API int32_t zanps_mesh_warp(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t grid_cols,
    int32_t grid_rows,
    const int32_t* dx_q8,
    const int32_t* dy_q8);

/* Mertens Multi-Exposure HDR Fusion of two bracketed exposures (img_a, img_b -> out_dst).
 * contrast_w, sat_w, exposed_w: weight exponents 0..100 (100 = 1.0). */
ZANPS_API int32_t zanps_exposure_fusion_2(
    const uint32_t* img_a,
    const uint32_t* img_b,
    uint32_t* out_dst,
    int32_t w,
    int32_t h,
    int32_t contrast_w,
    int32_t sat_w,
    int32_t exposed_w);

/* Laplacian Sharpness Focus Stacking of two focus planes (img_a, img_b -> out_dst).
 * smooth_radius: 1..16 transition feather radius. */
ZANPS_API int32_t zanps_focus_stack_2(
    const uint32_t* img_a,
    const uint32_t* img_b,
    uint32_t* out_dst,
    int32_t w,
    int32_t h,
    int32_t smooth_radius);

/* Configure or query parallel worker count (1..8; 0 = auto detect CPU logical cores). */
ZANPS_API int32_t zanps_get_worker_count(void);
ZANPS_API void zanps_set_worker_count(int32_t worker_count);

/* Standard RFC 1950 Zlib compress (LZ77 + Fixed Huffman Deflate + Adler-32).
 * Returns compressed byte count (>0) or -1 on invalid params / insufficient dst_cap. */
ZANPS_API int32_t zanps_zlib_compress(
    const uint8_t* src,
    int32_t src_len,
    uint8_t* dst,
    int32_t dst_cap);

/* Full RFC 1950/1951 Zlib decompress (Stored + Fixed Huffman + Dynamic Huffman + Adler-32 check).
 * Returns exact decompressed byte count or -1 on corrupt stream / buffer mismatch. */
ZANPS_API int32_t zanps_zlib_decompress(
    const uint8_t* src,
    int32_t src_len,
    uint8_t* dst,
    int32_t dst_len);

/* Fast C11 RGBA PNG encoder (IHDR + Sub filter + Zlib IDAT + IEND + IEEE CRC32).
 * Pass dst == NULL to query safe upper-bound buffer capacity. Returns encoded size or -1. */
ZANPS_API int32_t zanps_encode_png_argb(
    const uint32_t* pixels,
    int32_t w,
    int32_t h,
    uint8_t* dst,
    int32_t dst_cap);

/* Seamless boundary color-matching & feathered compositing (Reinhard border color transfer + soft feather).
 * Eliminates harsh cutout seams when pasting AI generative fill / outpaint results onto dst.
 * feather_px: 0..48, color_match_pct: 0..100. Returns modified pixel count or -1 on error. */
ZANPS_API int32_t zanps_seamless_blend(
    uint32_t* dst,
    const uint32_t* src,
    int32_t w,
    int32_t h,
    const uint8_t* sel_mask,
    int32_t feather_px,
    int32_t color_match_pct);

/* High-precision linear-light 32-bit float tonal adjustment with TPDF dithering (anti-banding).
 * exposure_x100: -400..400, gamma_x100: 20..400 (100=1.0), lift_x100: -50..50, gain_x100: 10..300 (100=1.0). */
ZANPS_API void zanps_tonal_adjust_dithered(
    uint32_t* pixels,
    int32_t w,
    int32_t h,
    int32_t exposure_x100,
    int32_t gamma_x100,
    int32_t lift_x100,
    int32_t gain_x100,
    const uint8_t* sel_mask);

#ifdef __cplusplus
}
#endif

#endif /* ZANPS_CORE_H */
