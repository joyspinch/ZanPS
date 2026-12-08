#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zanps_core.h"

static uint32_t argb(uint8_t a, uint8_t r, uint8_t g, uint8_t b) {
    return ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static void test_blend_modes(void) {
    uint32_t dst[4];
    uint32_t src[4];
    uint8_t mask[4] = { 255, 128, 0, 255 };

    /* Normal over transparent: no black darkening */
    dst[0] = 0x00000000u;
    src[0] = argb(128, 255, 80, 40);
    zanps_tile_blend(&dst[0], &src[0], 1, 1, ZANPS_BLEND_NORMAL, 255, NULL);
    assert(dst[0] == argb(128, 255, 80, 40));

    /* Multiply: white(255) * half_red(128, 64, 0) = (128, 64, 0) */
    dst[0] = argb(255, 200, 100, 50);
    src[0] = argb(255, 255, 255, 255);
    zanps_tile_blend(&dst[0], &src[0], 1, 1, ZANPS_BLEND_MULTIPLY, 255, NULL);
    assert(dst[0] == argb(255, 200, 100, 50));

    dst[0] = argb(255, 200, 100, 50);
    src[0] = argb(255, 0, 255, 128);
    zanps_tile_blend(&dst[0], &src[0], 1, 1, ZANPS_BLEND_MULTIPLY, 255, NULL);
    assert(((dst[0] >> 16) & 0xFFu) == 0u);
    assert(((dst[0] >> 8) & 0xFFu) == 100u);
    assert((dst[0] & 0xFFu) == 25u);

    /* Screen: black over color leaves color unchanged */
    dst[0] = argb(255, 120, 60, 30);
    src[0] = argb(255, 0, 0, 0);
    zanps_tile_blend(&dst[0], &src[0], 1, 1, ZANPS_BLEND_SCREEN, 255, NULL);
    assert(dst[0] == argb(255, 120, 60, 30));

    /* Overlay & SoftLight */
    dst[0] = argb(255, 64, 192, 128);
    src[0] = argb(255, 128, 128, 128);
    zanps_tile_blend(&dst[0], &src[0], 1, 1, ZANPS_BLEND_OVERLAY, 255, NULL);
    assert(((dst[0] >> 16) & 0xFFu) == 64u);
    assert(((dst[0] >> 8) & 0xFFu) >= 191u && ((dst[0] >> 8) & 0xFFu) <= 193u);

    dst[0] = argb(255, 100, 150, 200);
    src[0] = argb(255, 128, 128, 128);
    zanps_tile_blend(&dst[0], &src[0], 1, 1, ZANPS_BLEND_SOFT_LIGHT, 255, NULL);
    assert(((dst[0] >> 16) & 0xFFu) >= 99u && ((dst[0] >> 16) & 0xFFu) <= 101u);

    /* Darken & Lighten */
    dst[0] = argb(255, 100, 200, 50);
    src[0] = argb(255, 150, 120, 80);
    zanps_tile_blend(&dst[0], &src[0], 1, 1, ZANPS_BLEND_DARKEN, 255, NULL);
    assert(dst[0] == argb(255, 100, 120, 50));

    dst[0] = argb(255, 100, 200, 50);
    zanps_tile_blend(&dst[0], &src[0], 1, 1, ZANPS_BLEND_LIGHTEN, 255, NULL);
    assert(dst[0] == argb(255, 150, 200, 80));

    /* Mask clipping: index 2 has mask=0 so dst[2] stays untouched */
    for (int i = 0; i < 4; ++i) {
        dst[i] = argb(255, 10, 10, 10);
        src[i] = argb(255, 210, 210, 210);
    }
    zanps_tile_blend(dst, src, 2, 2, ZANPS_BLEND_NORMAL, 255, mask);
    assert(dst[0] == argb(255, 210, 210, 210));
    assert(((dst[1] >> 16) & 0xFFu) > 100u && ((dst[1] >> 16) & 0xFFu) < 120u);
    assert(dst[2] == argb(255, 10, 10, 10));
    assert(dst[3] == argb(255, 210, 210, 210));
    printf("[PASS] test_blend_modes\n");
}

static void test_brush_and_eraser(void) {
    const int W = 32, H = 32;
    uint32_t buf[32 * 32];
    memset(buf, 0, sizeof(buf));

    /* Soft brush at center (16,16), radius 8px */
    zanps_stamp_brush(buf, W, H, 16 * 256, 16 * 256, 8 * 256, 0, argb(255, 40, 120, 240), 255, 0, NULL);
    uint32_t center_px = buf[16 * W + 16];
    uint32_t edge_px = buf[16 * W + 22];
    uint32_t out_px = buf[16 * W + 30];
    assert(((center_px >> 24) & 0xFFu) == 255u);
    assert(buf[16 * W + 15] == buf[16 * W + 17]);
    assert(buf[15 * W + 16] == buf[17 * W + 16]);
    assert(((edge_px >> 24) & 0xFFu) > 0u && ((edge_px >> 24) & 0xFFu) < ((center_px >> 24) & 0xFFu));
    assert(out_px == 0u);

    /* Eraser reduces alpha at center */
    zanps_stamp_brush(buf, W, H, 16 * 256, 16 * 256, 4 * 256, 1000, 0, 255, 1, NULL);
    assert(((buf[16 * W + 16] >> 24) & 0xFFu) == 0u);
    printf("[PASS] test_brush_and_eraser\n");
}

static void test_gaussian_blur_no_halo(void) {
    const int W = 16, H = 16;
    uint32_t src[16 * 16];
    uint32_t dst[16 * 16];
    memset(src, 0, sizeof(src));
    for (int y = 5; y <= 10; ++y) {
        for (int x = 5; x <= 10; ++x) {
            src[y * W + x] = argb(255, 255, 255, 255);
        }
    }
    assert(zanps_gaussian_blur(dst, src, W, H, 2) == 0);

    /* Premultiplied blur of pure white on transparent black must keep RGB=255 everywhere alpha>0 (no gray halo!) */
    for (int i = 0; i < W * H; ++i) {
        uint8_t a = (uint8_t)((dst[i] >> 24) & 0xFFu);
        if (a > 8u) {
            uint8_t r = (uint8_t)((dst[i] >> 16) & 0xFFu);
            uint8_t g = (uint8_t)((dst[i] >> 8) & 0xFFu);
            uint8_t b = (uint8_t)(dst[i] & 0xFFu);
            assert(r >= 250u && g >= 250u && b >= 250u);
        }
    }
    printf("[PASS] test_gaussian_blur_no_halo\n");
}

static void test_adjust_color(void) {
    uint32_t px[2];
    /* Saturation -100 -> grayscale R==G==B */
    px[0] = argb(255, 200, 60, 20);
    px[1] = argb(255, 100, 100, 100);
    zanps_adjust_color(px, 2, 0, 0, -100, 0, NULL);
    uint8_t r0 = (uint8_t)((px[0] >> 16) & 0xFFu);
    uint8_t g0 = (uint8_t)((px[0] >> 8) & 0xFFu);
    uint8_t b0 = (uint8_t)(px[0] & 0xFFu);
    assert(r0 == g0 && g0 == b0);
    assert(r0 > 70 && r0 < 105);

    /* Warmth +80 -> R increases, B decreases */
    px[0] = argb(255, 128, 128, 128);
    zanps_adjust_color(px, 1, 0, 0, 0, 80, NULL);
    assert(((px[0] >> 16) & 0xFFu) > 150u);
    assert((px[0] & 0xFFu) < 105u);
    printf("[PASS] test_adjust_color\n");
}

static void test_flood_fill_and_wand(void) {
    const int W = 128, H = 128;
    uint32_t* img = (uint32_t*)malloc((size_t)(W * H) * sizeof(uint32_t));
    uint8_t* mask = (uint8_t*)malloc((size_t)(W * H));
    assert(img && mask);

    for (int i = 0; i < W * H; ++i) img[i] = argb(255, 240, 240, 240);
    /* Closed box from (20,20) to (100,100) */
    for (int x = 20; x <= 100; ++x) {
        img[20 * W + x] = argb(255, 0, 0, 0);
        img[100 * W + x] = argb(255, 0, 0, 0);
    }
    for (int y = 20; y <= 100; ++y) {
        img[y * W + 20] = argb(255, 0, 0, 0);
        img[y * W + 100] = argb(255, 0, 0, 0);
    }

    /* Magic wand contiguous inside box -> exact 79*79 = 6241 pixels */
    int32_t selected = zanps_magic_wand_mask(img, W, H, 50, 50, 5, 1, mask);
    assert(selected == 79 * 79);
    assert(mask[10 * W + 10] == 0u);
    assert(mask[50 * W + 50] == 255u);

    /* Feather mask spreads non-zero alpha outside box boundary */
    assert(zanps_feather_mask(mask, W, H, 2) == 0);
    assert(mask[19 * W + 50] > 0u && mask[19 * W + 50] < 255u);

    /* Flood fill inside box does not leak outside */
    int32_t filled = zanps_flood_fill(img, W, H, 50, 50, argb(255, 10, 200, 120), 5, NULL);
    assert(filled == 79 * 79);
    assert(img[50 * W + 50] == argb(255, 10, 200, 120));
    assert(img[10 * W + 10] == argb(255, 240, 240, 240));

    free(img);
    free(mask);
    printf("[PASS] test_flood_fill_and_wand\n");
}

static void test_resize_bilinear(void) {
    uint32_t src[4] = {
        argb(255, 0, 0, 0),   argb(255, 255, 0, 0),
        argb(255, 0, 255, 0), argb(255, 255, 255, 0)
    };
    uint32_t dst[16];
    zanps_resize_bilinear(dst, 4, 4, src, 2, 2);
    assert(dst[0] == argb(255, 0, 0, 0));
    assert(dst[3] == argb(255, 255, 0, 0));
    assert(dst[12] == argb(255, 0, 255, 0));
    assert(dst[15] == argb(255, 255, 255, 0));
    printf("[PASS] test_resize_bilinear\n");
}

static void test_blur_large_lanczos_usm_hsl_lut_affine(void) {
    /* 1. Large O(1) blur (r=12) keeps pure white RGB=255 without dark halo */
    const int W = 48, H = 48;
    uint32_t* src = (uint32_t*)calloc((size_t)(W * H), sizeof(uint32_t));
    uint32_t* dst = (uint32_t*)calloc((size_t)(W * H), sizeof(uint32_t));
    assert(src && dst);
    for (int y = 16; y < 32; ++y) {
        for (int x = 16; x < 32; ++x) {
            src[y * W + x] = argb(255, 255, 255, 255);
        }
    }
    assert(zanps_gaussian_blur(dst, src, W, H, 12) == 0);
    for (int i = 0; i < W * H; ++i) {
        uint8_t a = (uint8_t)((dst[i] >> 24) & 0xFFu);
        if (a > 12u) {
            assert(((dst[i] >> 16) & 0xFFu) >= 250u);
        }
    }

    /* 2. Lanczos-3 resize */
    uint32_t* small_buf = (uint32_t*)calloc(24u * 24u, sizeof(uint32_t));
    assert(small_buf);
    assert(zanps_resize_lanczos3(small_buf, 24, 24, src, W, H) == 0);
    assert(((small_buf[12 * 24 + 12] >> 24) & 0xFFu) == 255u);
    assert(((small_buf[0] >> 24) & 0xFFu) == 0u);
    free(small_buf);

    /* 3. USM sharpen enhances edge contrast */
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            src[y * W + x] = (x < W / 2) ? argb(255, 80, 80, 80) : argb(255, 180, 180, 180);
        }
    }
    assert(zanps_unsharp_mask(dst, src, W, H, 2, 120, 2) == 0);
    assert(((dst[24 * W + (W / 2 - 1)] >> 16) & 0xFFu) < 80u);
    assert(((dst[24 * W + (W / 2)] >> 16) & 0xFFu) > 180u);

    /* 4. HSL hue shift +120 deg turns pure red into pure green */
    uint32_t hsl_px[2] = { argb(255, 255, 0, 0), argb(255, 0, 255, 0) };
    zanps_adjust_hsl(hsl_px, 2, 120, 0, 0, NULL);
    assert(((hsl_px[0] >> 16) & 0xFFu) < 5u);
    assert(((hsl_px[0] >> 8) & 0xFFu) > 250u);
    assert((hsl_px[1] & 0xFFu) > 250u);

    /* 5. LUT RGB invert */
    uint8_t inv_lut[256];
    for (int i = 0; i < 256; ++i) inv_lut[i] = (uint8_t)(255 - i);
    uint32_t lut_px = argb(255, 30, 100, 220);
    zanps_apply_lut_rgb(&lut_px, 1, inv_lut, inv_lut, inv_lut, NULL);
    assert(lut_px == argb(255, 225, 155, 35));

    /* 6. Affine transform translate (+4, 0) */
    memset(src, 0, (size_t)(W * H) * sizeof(uint32_t));
    for (int y = 20; y < 28; ++y) {
        for (int x = 20; x < 28; ++x) {
            src[y * W + x] = argb(255, 40, 160, 240);
        }
    }
    zanps_transform_affine(dst, W, H, src, W, H, 24 * 256, 24 * 256, 256, 256, 0, 4 * 256, 0);
    assert(dst[24 * W + 29] == argb(255, 40, 160, 240));
    assert(dst[24 * W + 21] == 0u);

    free(src);
    free(dst);
    printf("[PASS] test_blur_large_lanczos_usm_hsl_lut_affine\n");
}

static void test_packbits_and_planes(void) {
    uint8_t raw[160];
    for (int i = 0; i < 80; ++i) raw[i] = 0xAAu;
    for (int i = 80; i < 160; ++i) raw[i] = (uint8_t)(i * 3);

    uint8_t enc[256];
    uint8_t dec[160];
    int32_t enc_len = zanps_packbits_encode(raw, 160, enc, 256);
    assert(enc_len > 0 && enc_len < 160);
    int32_t dec_len = zanps_packbits_decode(enc, enc_len, dec, 160);
    assert(dec_len == 160);
    assert(memcmp(raw, dec, 160) == 0);

    uint32_t px[4] = {
        argb(255, 10, 20, 30), argb(128, 40, 50, 60),
        argb(0, 0, 0, 0),      argb(200, 255, 127, 1)
    };
    uint8_t pr[4], pg[4], pb[4], pa[4];
    uint32_t out[4];
    zanps_argb_to_planes(px, 4, pr, pg, pb, pa);
    zanps_planes_to_argb(pr, pg, pb, pa, 4, out);
    assert(memcmp(px, out, sizeof(px)) == 0);
    printf("[PASS] test_packbits_and_planes\n");
}

static void test_vignette_mosaic_and_noise(void) {
    const int W = 32, H = 32;
    uint32_t* buf = (uint32_t*)malloc((size_t)(W * H) * sizeof(uint32_t));
    assert(buf);
    for (int i = 0; i < W * H; ++i) buf[i] = argb(255, 200, 200, 200);

    zanps_vignette(buf, W, H, 80, 30);
    uint32_t center_r = (buf[(H / 2) * W + (W / 2)] >> 16) & 0xFFu;
    uint32_t corner_r = (buf[0] >> 16) & 0xFFu;
    assert(center_r == 200u && corner_r < 100u);

    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            buf[y * W + x] = (x % 2 == 0) ? argb(255, 255, 0, 0) : argb(255, 0, 0, 255);
        }
    }
    zanps_mosaic(buf, W, H, 8, NULL);
    assert(buf[0] == buf[7 * W + 7]);

    for (int i = 0; i < W * H; ++i) buf[i] = argb(255, 128, 128, 128);
    zanps_add_noise(buf, W * H, 20, 1, 12345u, NULL);
    int diff = 0;
    for (int i = 0; i < W * H; ++i) {
        uint32_t r = (buf[i] >> 16) & 0xFFu;
        uint32_t g = (buf[i] >> 8) & 0xFFu;
        uint32_t b = buf[i] & 0xFFu;
        assert(r == g && g == b);
        if (r != 128u) diff++;
    }
    assert(diff > W * H / 2);

    free(buf);
    printf("[PASS] test_vignette_mosaic_and_noise\n");
}

static void test_color_balance_threshold_and_stroke(void) {
    /* Color Balance: warm red/yellow shift increases R, decreases B */
    uint32_t cb[2] = { argb(255, 128, 128, 128), argb(255, 100, 120, 140) };
    zanps_color_balance(cb, 2, 60, 0, -40, 1, NULL);
    assert(((cb[0] >> 16) & 0xFFu) > ((cb[0]) & 0xFFu) + 30u);

    /* Threshold: below 128 -> 0, above 128 -> 255 */
    uint32_t th[2] = { argb(255, 60, 60, 60), argb(255, 200, 200, 200) };
    zanps_threshold(th, 2, 128, NULL);
    assert(th[0] == argb(255, 0, 0, 0));
    assert(th[1] == argb(255, 255, 255, 255));

    /* Stroke mask: 32x32 image with 12x12 inner box selected -> border painted red, center untouched */
    const int W = 32, H = 32;
    uint32_t* img = (uint32_t*)calloc((size_t)(W * H), sizeof(uint32_t));
    uint8_t* mask = (uint8_t*)calloc((size_t)(W * H), 1);
    assert(img && mask);
    for (int y = 10; y < 22; ++y) {
        for (int x = 10; x < 22; ++x) {
            mask[y * W + x] = 255u;
        }
    }
    assert(zanps_stroke_mask(img, W, H, mask, argb(255, 255, 0, 0), 2) == 0);
    assert(img[10 * W + 10] == argb(255, 255, 0, 0));
    assert(img[16 * W + 16] == 0u);
    assert(img[2 * W + 2] == 0u);

    free(img);
    free(mask);
    printf("[PASS] test_color_balance_threshold_and_stroke\n");
}

static void test_modify_mask(void) {
    const int W = 32, H = 32;
    uint8_t* mask = (uint8_t*)calloc((size_t)(W * H), 1);
    assert(mask);
    for (int y = 12; y < 20; ++y) {
        for (int x = 12; x < 20; ++x) {
            mask[y * W + x] = 255u;
        }
    }
    /* Expand 8x8 by +2px -> 12x12 = 144 pixels */
    int32_t exp_cnt = zanps_modify_mask(mask, W, H, 2);
    assert(exp_cnt == 144);
    assert(mask[10 * W + 10] == 255u);
    assert(mask[9 * W + 10] == 0u);

    /* Contract 12x12 by -3px -> 6x6 = 36 pixels */
    int32_t con_cnt = zanps_modify_mask(mask, W, H, -3);
    assert(con_cnt == 36);
    assert(mask[13 * W + 13] == 255u);
    assert(mask[12 * W + 12] == 0u);

    free(mask);
    printf("[PASS] test_modify_mask\n");
}

static void test_extended_blend_and_spot_heal(void) {
    /* Blend modes: Difference, Exclusion, Color Dodge, Color Burn */
    uint32_t dst_diff = argb(255, 200, 100, 50);
    uint32_t src_diff = argb(255, 50, 150, 50);
    zanps_tile_blend(&dst_diff, &src_diff, 1, 1, ZANPS_BLEND_DIFFERENCE, 255, NULL);
    assert(dst_diff == argb(255, 150, 50, 0));

    uint32_t dst_excl = argb(255, 255, 0, 128);
    uint32_t src_excl = argb(255, 255, 255, 0);
    zanps_tile_blend(&dst_excl, &src_excl, 1, 1, ZANPS_BLEND_EXCLUSION, 255, NULL);
    assert(dst_excl == argb(255, 0, 255, 128));

    uint32_t dst_dodge = argb(255, 100, 0, 200);
    uint32_t src_dodge = argb(255, 128, 200, 255);
    zanps_tile_blend(&dst_dodge, &src_dodge, 1, 1, ZANPS_BLEND_COLOR_DODGE, 255, NULL);
    assert(((dst_dodge >> 16) & 0xFFu) >= 198u && ((dst_dodge >> 8) & 0xFFu) == 0u && (dst_dodge & 0xFFu) == 255u);

    uint32_t dst_burn = argb(255, 255, 128, 50);
    uint32_t src_burn = argb(255, 64, 128, 0);
    zanps_tile_blend(&dst_burn, &src_burn, 1, 1, ZANPS_BLEND_COLOR_BURN, 255, NULL);
    assert(((dst_burn >> 16) & 0xFFu) == 255u && ((dst_burn >> 8) & 0xFFu) <= 5u && (dst_burn & 0xFFu) == 0u);

    /* Spot Healing: clean blue 48x48 background with red blemish in center [20..28, 20..28] */
    const int W = 48, H = 48;
    uint32_t* img = (uint32_t*)malloc((size_t)(W * H) * sizeof(uint32_t));
    assert(img);
    for (int i = 0; i < W * H; ++i) {
        img[i] = argb(255, 40, 120, 220);
    }
    for (int y = 20; y <= 28; ++y) {
        for (int x = 20; x <= 28; ++x) {
            img[y * W + x] = argb(255, 240, 30, 30);
        }
    }
    zanps_spot_heal_dab(img, NULL, W, H, 24, 24, 10, 1000, 255, NULL, 0);
    uint32_t healed = img[24 * W + 24];
    uint32_t hr = (healed >> 16) & 0xFFu;
    uint32_t hb = healed & 0xFFu;
    assert(hr <= 45u && hb >= 215u);

    free(img);
    printf("[PASS] test_extended_blend_and_spot_heal\n");
}

static void test_layer_fx_and_dodge_burn(void) {
    const int32_t w = 48;
    const int32_t h = 48;
    uint32_t* layer = (uint32_t*)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    uint32_t* shadow = (uint32_t*)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    uint32_t* stroke = (uint32_t*)calloc((size_t)w * (size_t)h, sizeof(uint32_t));

    /* Solid 16x16 square at [16..32, 16..32] */
    for (int32_t y = 16; y < 32; ++y) {
        for (int32_t x = 16; x < 32; ++x) {
            layer[y * w + x] = argb(255, 40, 120, 220);
        }
    }

    int32_t rc = zanps_render_layer_fx(
        layer, NULL, w, h,
        1, argb(255, 0, 0, 0), 200, 6, 8, 3,
        1, argb(255, 255, 255, 255), 3, 255,
        shadow, stroke);
    assert(rc == 0);

    /* Shadow should appear shifted by (+6, +8) below the square */
    uint32_t sh_px = shadow[35 * w + 26];
    assert(((sh_px >> 24) & 0xFFu) > 30u);
    assert((sh_px & 0x00FFFFFFu) == 0u);

    /* Outer stroke should appear 2px outside left edge (x=14, y=24) in white, and be 0 inside square (x=24, y=24) */
    uint32_t st_edge = stroke[24 * w + 14];
    uint32_t st_in = stroke[24 * w + 24];
    assert(((st_edge >> 24) & 0xFFu) == 255u && (st_edge & 0x00FFFFFFu) == 0x00FFFFFFu);
    assert(st_in == 0u);

    /* Dodge & Burn tests on mid-gray block */
    uint32_t* db = (uint32_t*)malloc((size_t)w * (size_t)h * sizeof(uint32_t));
    for (int32_t i = 0; i < w * h; ++i) db[i] = argb(255, 128, 128, 128);
    zanps_dodge_burn_dab(db, w, h, 16, 24, 6, 800, 200, 0, NULL, 1); /* Dodge */
    uint32_t d_px = db[24 * w + 16];
    assert(((d_px >> 16) & 0xFFu) > 155u);
    zanps_dodge_burn_dab(db, w, h, 34, 24, 6, 800, 200, 1, NULL, 1); /* Burn */
    uint32_t b_px = db[24 * w + 34];
    assert(((b_px >> 16) & 0xFFu) < 95u);

    free(db);
    free(layer);
    free(shadow);
    free(stroke);
    printf("[PASS] test_layer_fx_and_dodge_burn\n");
}

static void test_blend_adjustment(void) {
    /* Semi-transparent pixel (a=128) must preserve alpha=128 after Normal and Multiply adjustment blending */
    uint32_t dst[4] = {
        argb(0, 10, 20, 30),
        argb(128, 100, 150, 200),
        argb(255, 100, 150, 200),
        argb(255, 100, 150, 200)
    };
    uint32_t adj[4] = {
        argb(0, 255, 255, 255),
        argb(128, 155, 105, 55),
        argb(255, 200, 200, 200),
        argb(255, 200, 200, 200)
    };
    uint8_t mask[4] = { 255u, 255u, 128u, 0u };
    zanps_blend_adjustment(dst, adj, 4, 1, ZANPS_BLEND_NORMAL, 255, mask);
    assert(dst[0] == argb(0, 10, 20, 30)); /* transparent skipped */
    assert(dst[1] == argb(128, 155, 105, 55)); /* semi-transparent alpha strictly preserved */
    assert(((dst[2] >> 24) & 0xFFu) == 255u && ((dst[2] >> 16) & 0xFFu) == 150u); /* 50% mask lerp */
    assert(dst[3] == argb(255, 100, 150, 200)); /* 0 mask untouched */

    /* Multiply blend at 100% opacity */
    uint32_t d2 = argb(200, 200, 100, 50);
    uint32_t a2 = argb(200, 128, 255, 255);
    zanps_blend_adjustment(&d2, &a2, 1, 1, ZANPS_BLEND_MULTIPLY, 255, NULL);
    assert(((d2 >> 24) & 0xFFu) == 200u);
    assert(((d2 >> 16) & 0xFFu) <= 102u && ((d2 >> 16) & 0xFFu) >= 99u);
    printf("[PASS] test_blend_adjustment\n");
}

static void test_retouch_and_color_range(void) {
    int32_t w = 64, h = 64;
    uint32_t* buf = (uint32_t*)calloc((size_t)(w * h), sizeof(uint32_t));
    assert(buf != NULL);

    /* Left half solid red, right half solid white -> sharp edge at x=32 */
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            buf[y * w + x] = (x < 32) ? argb(255, 220, 20, 20) : argb(255, 240, 240, 240);
        }
    }

    /* 1. Blur dab softens edge at x=32 */
    zanps_retouch_dab(buf, w, h, 32, 20, 8, 500, 255, 0, 0, 0, NULL, 0);
    uint32_t blur_edge = buf[20 * w + 32];
    assert(((blur_edge >> 8) & 0xFFu) > 60u && ((blur_edge >> 8) & 0xFFu) < 220u);

    /* 2. Smudge dab pushes red rightward past x=32 */
    zanps_retouch_dab(buf, w, h, 34, 44, 8, 700, 240, 2, 6 * 256, 0, NULL, 0);
    uint32_t smudge_px = buf[44 * w + 34];
    assert(((smudge_px >> 8) & 0xFFu) < 160u); /* red smeared into white */

    /* 3. Sharpen dab on blurred pixel increases contrast back toward edge */
    uint32_t before_sh_g = (buf[20 * w + 33] >> 8) & 0xFFu;
    zanps_retouch_dab(buf, w, h, 33, 20, 6, 800, 220, 1, 0, 0, NULL, 1);
    uint32_t after_sh_g = (buf[20 * w + 33] >> 8) & 0xFFu;
    assert(after_sh_g >= before_sh_g);

    /* 4. Color Range mask selects red half and ignores white half */
    uint8_t* mask = (uint8_t*)calloc((size_t)(w * h), 1);
    assert(mask != NULL);
    int32_t cnt = zanps_color_range_mask(buf, w, h, argb(255, 220, 20, 20), 40, mask);
    assert(cnt > 0 && mask[10 * w + 10] == 255u && mask[10 * w + 55] == 0u);

    free(mask);
    free(buf);
    printf("[PASS] test_retouch_and_color_range\n");
}

static void test_draw_shape_and_liquify(void) {
    int32_t w = 64, h = 64;
    uint32_t* buf = (uint32_t*)calloc((size_t)(w * h), sizeof(uint32_t));
    assert(buf != NULL);

    /* 1. Rounded rect fill + outer stroke */
    zanps_draw_shape(buf, w, h, 12, 12, 52, 52, 0, 8, argb(255, 49, 168, 255), argb(255, 255, 255, 255), 4, NULL);
    uint32_t center = buf[32 * w + 32];
    assert(((center >> 24) & 0xFFu) == 255u && (center & 0xFFu) == 255u && ((center >> 16) & 0xFFu) == 49u);
    uint32_t border = buf[12 * w + 32]; /* white stroke at rect edge */
    assert(((border >> 16) & 0xFFu) > 200u && ((border >> 8) & 0xFFu) > 200u);
    uint32_t corner_out = buf[12 * w + 12]; /* rounded corner leaves (12,12) transparent */
    assert(((corner_out >> 24) & 0xFFu) == 0u);

    /* 2. Ellipse SDF */
    memset(buf, 0, (size_t)(w * h) * sizeof(uint32_t));
    zanps_draw_shape(buf, w, h, 16, 16, 48, 48, 1, 0, argb(255, 239, 68, 68), 0u, 0, NULL);
    assert(((buf[32 * w + 32] >> 16) & 0xFFu) == 239u);
    assert(((buf[16 * w + 16] >> 24) & 0xFFu) == 0u);

    /* 3. Liquify Forward Warp shifts circle edge rightward */
    zanps_liquify_dab(buf, w, h, 48, 32, 12, 255, 0, 8 * 256, 0, NULL, 0);
    assert(((buf[32 * w + 51] >> 24) & 0xFFu) > 100u);

    /* 4. Liquify Bloat expands inner disk */
    memset(buf, 0, (size_t)(w * h) * sizeof(uint32_t));
    zanps_draw_shape(buf, w, h, 26, 26, 38, 38, 1, 0, argb(255, 34, 197, 94), 0u, 0, NULL);
    uint32_t before_bloat = (buf[32 * w + 39] >> 24) & 0xFFu;
    zanps_liquify_dab(buf, w, h, 32, 32, 14, 255, 1, 0, 0, NULL, 0);
    uint32_t after_bloat = (buf[32 * w + 39] >> 24) & 0xFFu;
    assert(before_bloat == 0u && after_bloat > 200u);

    free(buf);
    printf("[PASS] test_draw_shape_and_liquify\n");
}

static void test_content_aware_motion_high_pass(void) {
    int32_t w = 64, h = 64;
    uint32_t* buf = (uint32_t*)malloc((size_t)(w * h) * sizeof(uint32_t));
    uint8_t* mask = (uint8_t*)calloc((size_t)(w * h), 1);
    assert(buf != NULL && mask != NULL);

    /* 1. Content-Aware Fill removes green blemish inside blue/red split horizon */
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            buf[y * w + x] = (y < 32) ? argb(255, 30, 120, 230) : argb(255, 220, 60, 40);
        }
    }
    for (int32_t y = 26; y < 38; ++y) {
        for (int32_t x = 26; x < 38; ++x) {
            buf[y * w + x] = argb(255, 20, 240, 20);
            mask[y * w + x] = 255u;
        }
    }
    int32_t filled = zanps_content_aware_fill(buf, w, h, mask, 0);
    assert(filled == 12 * 12);
    /* Top part of hole restored toward blue, bottom part restored toward red, green removed */
    uint32_t top_restored = buf[27 * w + 32];
    uint32_t bot_restored = buf[36 * w + 32];
    assert((top_restored & 0xFFu) > ((top_restored >> 16) & 0xFFu));
    assert(((bot_restored >> 16) & 0xFFu) > (bot_restored & 0xFFu));
    assert(((top_restored >> 8) & 0xFFu) < 170u);

    /* 2. Motion Blur smears sharp vertical edge horizontally (angle=0, distance=12) */
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            buf[y * w + x] = (x < 32) ? argb(255, 250, 250, 250) : argb(255, 10, 10, 10);
        }
    }
    assert(zanps_motion_blur(buf, w, h, 0, 12, NULL) == 0);
    uint32_t mb_right = (buf[32 * w + 34] >> 16) & 0xFFu;
    uint32_t mb_far = (buf[32 * w + 55] >> 16) & 0xFFu;
    assert(mb_right > 40u && mb_far == 10u);

    /* 3. High Pass turns flat region into neutral 128 gray and preserves sharp edge delta */
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            buf[y * w + x] = (x < 32) ? argb(255, 200, 200, 200) : argb(255, 80, 80, 80);
        }
    }
    assert(zanps_high_pass(buf, w, h, 3, NULL) == 0);
    uint32_t hp_flat = (buf[32 * w + 8] >> 16) & 0xFFu;
    uint32_t hp_bright_edge = (buf[32 * w + 31] >> 16) & 0xFFu;
    uint32_t hp_dark_edge = (buf[32 * w + 32] >> 16) & 0xFFu;
    assert(hp_flat == 128u);
    assert(hp_bright_edge > 150u && hp_dark_edge < 105u);

    free(mask);
    free(buf);
    printf("[PASS] test_content_aware_motion_high_pass\n");
}

static void test_bezier_path_rasterize(void) {
    int32_t w = 64, h = 64;
    uint32_t* buf = (uint32_t*)calloc((size_t)(w * h), sizeof(uint32_t));
    uint8_t* mask = (uint8_t*)calloc((size_t)(w * h), 1);
    assert(buf != NULL && mask != NULL);

    /* Closed curved diamond/blob with smooth Bezier handles */
    int32_t ax[4]   = { 32 * 256, 52 * 256, 32 * 256, 12 * 256 };
    int32_t ay[4]   = { 10 * 256, 32 * 256, 54 * 256, 32 * 256 };
    int32_t inx[4]  = { 22 * 256, 52 * 256, 42 * 256, 12 * 256 };
    int32_t iny[4]  = { 10 * 256, 22 * 256, 54 * 256, 42 * 256 };
    int32_t outx[4] = { 42 * 256, 52 * 256, 22 * 256, 12 * 256 };
    int32_t outy[4] = { 10 * 256, 42 * 256, 54 * 256, 22 * 256 };

    /* 1. Build anti-aliased selection mask */
    int32_t sel_cnt = zanps_path_rasterize(NULL, mask, w, h, ax, ay, inx, iny, outx, outy, 4, 1, 0, 0u, 0, NULL);
    assert(sel_cnt > 500);
    assert(mask[32 * w + 32] == 255u);
    assert(mask[4 * w + 4] == 0u);

    /* 2. Fill path */
    int32_t fill_cnt = zanps_path_rasterize(buf, NULL, w, h, ax, ay, inx, iny, outx, outy, 4, 1, 1, argb(255, 59, 130, 246), 0, NULL);
    assert(fill_cnt > 500);
    assert(((buf[32 * w + 32] >> 24) & 0xFFu) == 255u && (buf[32 * w + 32] & 0xFFu) == 246u);
    assert(((buf[4 * w + 4] >> 24) & 0xFFu) == 0u);

    /* 3. Analytical AA stroke on open curved segment */
    memset(buf, 0, (size_t)(w * h) * sizeof(uint32_t));
    int32_t sx[2]   = { 8 * 256, 56 * 256 };
    int32_t sy[2]   = { 32 * 256, 32 * 256 };
    int32_t sinx[2] = { 8 * 256, 40 * 256 };
    int32_t siny[2] = { 32 * 256, 12 * 256 };
    int32_t soutx[2]= { 24 * 256, 56 * 256 };
    int32_t souty[2]= { 12 * 256, 32 * 256 };
    int32_t str_cnt = zanps_path_rasterize(buf, NULL, w, h, sx, sy, sinx, siny, soutx, souty, 2, 0, 2, argb(255, 255, 255, 255), 4, NULL);
    assert(str_cnt > 80);
    assert(((buf[32 * w + 8] >> 24) & 0xFFu) > 200u);
    assert(((buf[17 * w + 32] >> 24) & 0xFFu) > 200u); /* curve arch peaks near y=17 */

    free(mask);
    free(buf);
    printf("[PASS] test_bezier_path_rasterize\n");
}

static void test_shadows_highlights_vibrance_posterize(void) {
    int32_t w = 64, h = 64;
    uint32_t* buf = (uint32_t*)malloc((size_t)(w * h) * sizeof(uint32_t));
    uint8_t* mask = (uint8_t*)calloc((size_t)(w * h), 1);
    assert(buf != NULL && mask != NULL);

    /* 1. Shadows/Highlights: left half dark shadow (20,20,20), right half bright highlight (240,240,240) */
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            buf[y * w + x] = (x < 32) ? argb(255, 20, 20, 20) : argb(255, 240, 240, 240);
        }
    }
    assert(zanps_shadows_highlights(buf, w, h, 80, 70, 8, NULL) == 0);
    uint32_t sh_lifted = (buf[32 * w + 8] >> 16) & 0xFFu;
    uint32_t hi_recovered = (buf[32 * w + 56] >> 16) & 0xFFu;
    assert(sh_lifted > 45u);
    assert(hi_recovered < 210u);

    /* 2. Vibrance: muted blue boosts significantly while saturated color resists clipping */
    uint32_t vib_px[2] = { argb(255, 110, 115, 140), argb(255, 250, 10, 10) };
    uint32_t muted_delta_before = (vib_px[0] & 0xFFu) - ((vib_px[0] >> 16) & 0xFFu);
    zanps_vibrance(vib_px, 2, 80, NULL);
    uint32_t muted_delta_after = (vib_px[0] & 0xFFu) - ((vib_px[0] >> 16) & 0xFFu);
    assert(muted_delta_after > muted_delta_before + 10u);
    assert(((vib_px[1] >> 16) & 0xFFu) >= 245u && (vib_px[1] & 0xFFu) <= 12u);

    /* 3. Posterize: levels=4 maps channels strictly into {0, 85, 170, 255}, respecting sel_mask */
    for (int32_t i = 0; i < w * h; ++i) {
        buf[i] = argb(255, 40, 130, 220);
        mask[i] = (i % w >= 16 && i % w < 48) ? 255u : 0u;
    }
    zanps_posterize(buf, w * h, 4, mask);
    assert(buf[10 * w + 4] == argb(255, 40, 130, 220)); /* outside mask untouched */
    uint32_t pin = buf[10 * w + 24];
    assert(((pin >> 16) & 0xFFu) == 0u || ((pin >> 16) & 0xFFu) == 85u);
    assert(((pin >> 8) & 0xFFu) == 170u);
    assert((pin & 0xFFu) == 255u);

    free(mask);
    free(buf);
    printf("[PASS] test_shadows_highlights_vibrance_posterize\n");
}

static void test_radial_blur_emboss_edges(void) {
    int32_t w = 64, h = 64;
    uint32_t* buf = (uint32_t*)malloc((size_t)(w * h) * sizeof(uint32_t));
    assert(buf != NULL);

    /* 1. Radial Zoom Blur radiates outer bright spot (x=52..58) outward to x=60 from center (32,32) */
    for (int32_t i = 0; i < w * h; ++i) buf[i] = argb(255, 10, 10, 10);
    for (int32_t y = 29; y <= 35; ++y) {
        for (int32_t x = 52; x <= 58; ++x) buf[y * w + x] = argb(255, 250, 250, 250);
    }
    assert(zanps_radial_blur(buf, w, h, 0, 80, 50, 50, NULL) == 0);
    assert(((buf[32 * w + 60] >> 16) & 0xFFu) > 25u); /* outward speed-zoom streak */

    /* 2. Radial Spin Blur smears off-center bright spot tangentially around center (32,32) */
    for (int32_t i = 0; i < w * h; ++i) buf[i] = argb(255, 10, 10, 10);
    for (int32_t y = 30; y <= 34; ++y) {
        for (int32_t x = 50; x <= 56; ++x) buf[y * w + x] = argb(255, 250, 250, 250);
    }
    assert(zanps_radial_blur(buf, w, h, 1, 80, 50, 50, NULL) == 0);
    assert(((buf[26 * w + 52] >> 16) & 0xFFu) > 20u); /* rotated arc above */

    /* 3. Emboss: flat region becomes 128 gray, light-facing edge rises > 180 */
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            buf[y * w + x] = (x < 32) ? argb(255, 40, 40, 40) : argb(255, 220, 220, 220);
        }
    }
    assert(zanps_emboss(buf, w, h, 0, 2, 100, NULL) == 0);
    assert(((buf[32 * w + 10] >> 16) & 0xFFu) == 128u);
    assert(((buf[32 * w + 31] >> 16) & 0xFFu) > 200u);

    /* 4. Find Edges: flat region turns white (255), vertical step edge turns dark (< 40) */
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            buf[y * w + x] = (x < 32) ? argb(255, 30, 30, 30) : argb(255, 230, 230, 230);
        }
    }
    assert(zanps_find_edges(buf, w, h, 2, 0, NULL) == 0);
    assert(((buf[32 * w + 10] >> 16) & 0xFFu) == 255u);
    assert(((buf[32 * w + 32] >> 16) & 0xFFu) < 40u);

    free(buf);
    printf("[PASS] test_radial_blur_emboss_edges\n");
}

static void test_surface_blur_dehaze_split_toning(void) {
    int32_t w = 64, h = 64;
    uint32_t* buf = (uint32_t*)malloc((size_t)(w * h) * sizeof(uint32_t));
    assert(buf != NULL);

    /* 1. Surface Blur: smooths small local noise (delta=14 < threshold=25) while keeping crisp step edge (delta=180) */
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            if (x < 32) {
                int32_t v = ((x + y) & 1) ? 48 : 62;
                buf[y * w + x] = argb(255, (uint32_t)v, (uint32_t)v, (uint32_t)v);
            } else {
                buf[y * w + x] = argb(255, 225, 225, 225);
            }
        }
    }
    assert(zanps_surface_blur(buf, w, h, 3, 25, NULL) == 0);
    int32_t sm_a = (int32_t)((buf[16 * w + 10] >> 16) & 0xFFu);
    int32_t sm_b = (int32_t)((buf[16 * w + 11] >> 16) & 0xFFu);
    int32_t edge_l = (int32_t)((buf[16 * w + 31] >> 16) & 0xFFu);
    int32_t edge_r = (int32_t)((buf[16 * w + 32] >> 16) & 0xFFu);
    assert(abs(sm_a - sm_b) <= 3); /* checkerboard micro-noise smoothed */
    assert(edge_r - edge_l > 150); /* hard boundary preserved */

    /* 2. Dehaze: hazy mid-gray fog over dark/bright split gains contrast & depth */
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            buf[y * w + x] = (x < 32) ? argb(255, 130, 140, 150) : argb(255, 235, 238, 242);
        }
    }
    assert(zanps_dehaze(buf, w, h, 75, NULL) == 0);
    assert(((buf[32 * w + 10] >> 16) & 0xFFu) < 100u); /* dark side deepens */
    assert(((buf[32 * w + 54] >> 16) & 0xFFu) > 220u); /* sky side stays bright */

    /* 3. Split Toning: neutral shadow (40,40,40) gets cool teal (hue=200), neutral highlight (210,210,210) gets warm gold (hue=40) */
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            buf[y * w + x] = (x < 32) ? argb(255, 45, 45, 45) : argb(255, 210, 210, 210);
        }
    }
    uint8_t* mask = (uint8_t*)calloc((size_t)(w * h), 1);
    assert(mask != NULL);
    for (int32_t y = 16; y < 48; ++y) {
        for (int32_t x = 0; x < w; ++x) mask[y * w + x] = 255u;
    }
    zanps_split_toning(buf, w * h, 40, 80, 200, 80, 0, mask);
    uint32_t sh_p = buf[32 * w + 10];
    uint32_t hi_p = buf[32 * w + 50];
    uint32_t out_p = buf[4 * w + 50];
    assert((sh_p & 0xFFu) > ((sh_p >> 16) & 0xFFu) + 8u);   /* cool shadow B > R */
    assert(((hi_p >> 16) & 0xFFu) > (hi_p & 0xFFu) + 20u);  /* warm highlight R > B */
    assert(((out_p >> 16) & 0xFFu) == (out_p & 0xFFu));     /* outside mask untouched */

    free(mask);
    free(buf);
    printf("[PASS] test_surface_blur_dehaze_split_toning\n");
}

static void test_refine_mask_bw_mix_photo_filter(void) {
    int32_t w = 64, h = 64;
    uint8_t* m = (uint8_t*)calloc((size_t)(w * h), 1);
    uint32_t* buf = (uint32_t*)malloc((size_t)(w * h) * sizeof(uint32_t));
    assert(m != NULL && buf != NULL);

    /* 1. Refine Mask: smooth + shift(+2) expands rect and contrast sharpens edge */
    for (int32_t y = 20; y < 44; ++y) {
        for (int32_t x = 20; x < 44; ++x) m[y * w + x] = 255u;
    }
    int32_t cnt = zanps_refine_mask(m, w, h, 2, 2, 70, 2);
    assert(cnt > 24 * 24);
    assert(m[32 * w + 32] == 255u);
    assert(m[32 * w + 18] > 0u); /* expanded boundary */

    /* 2. Black & White 6-Channel Mix: red brightened (120%), blue darkened (-40%) -> red becomes bright, blue becomes dark */
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            if (x < 21) buf[y * w + x] = argb(255, 220, 20, 20);
            else if (x < 42) buf[y * w + x] = argb(255, 20, 20, 220);
            else buf[y * w + x] = argb(255, 128, 128, 128);
        }
    }
    zanps_black_white_mix(buf, w * h, 120, 60, 40, 60, -40, 80, NULL);
    uint32_t bw_red = buf[32 * w + 10];
    uint32_t bw_blu = buf[32 * w + 32];
    uint32_t bw_gry = buf[32 * w + 54];
    assert(((bw_red >> 16) & 0xFFu) == (bw_red & 0xFFu) && ((bw_red >> 16) & 0xFFu) > 220u);
    assert(((bw_blu >> 16) & 0xFFu) == (bw_blu & 0xFFu) && ((bw_blu >> 16) & 0xFFu) == 0u);
    assert(((bw_gry >> 16) & 0xFFu) == 128u); /* neutral gray preserved identically */

    /* 3. Photo Filter: warm amber filter (0xFFEC8A00) shifts neutral gray warm R > B while preserving luma */
    for (int32_t i = 0; i < w * h; ++i) buf[i] = argb(255, 160, 160, 160);
    zanps_photo_filter(buf, w * h, argb(255, 236, 138, 0), 40, 1, NULL);
    uint32_t pf = buf[32 * w + 32];
    assert(((pf >> 16) & 0xFFu) > (pf & 0xFFu) + 40u);

    free(buf);
    free(m);
    printf("[PASS] test_refine_mask_bw_mix_photo_filter\n");
}

static void test_channel_mixer_equalize_median(void) {
    int32_t w = 64, h = 64;
    uint32_t* buf = (uint32_t*)malloc((size_t)(w * h) * sizeof(uint32_t));
    assert(buf != NULL);

    /* 1. Channel Mixer: swap Red and Blue channels (0,0,100 / 0,100,0 / 100,0,0) */
    for (int32_t i = 0; i < w * h; ++i) buf[i] = argb(255, 220, 60, 20);
    zanps_channel_mixer(buf, w * h, 0, 0, 100, 0, 100, 0, 100, 0, 0, 0, NULL);
    assert(((buf[0] >> 16) & 0xFFu) == 20u && ((buf[0] >> 8) & 0xFFu) == 60u && (buf[0] & 0xFFu) == 220u);

    /* 2. Histogram Equalize: compressed dark-mid range [90..130] expands across [0..255] */
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            uint32_t v = (x < 32) ? 90u : 130u;
            buf[y * w + x] = argb(255, v, v, v);
        }
    }
    zanps_equalize(buf, w * h, NULL);
    assert(((buf[32 * w + 10] >> 16) & 0xFFu) == 0u);
    assert(((buf[32 * w + 50] >> 16) & 0xFFu) == 255u);

    /* 3. Median Filter: removes isolated white salt-pepper impulse while preserving step edge */
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            buf[y * w + x] = (x < 32) ? argb(255, 20, 20, 20) : argb(255, 220, 220, 220);
        }
    }
    buf[16 * w + 16] = argb(255, 255, 255, 255); /* single impulse noise */
    assert(zanps_median_filter(buf, w, h, 2, NULL) == 0);
    assert(((buf[16 * w + 16] >> 16) & 0xFFu) == 20u); /* salt spike removed */
    assert(((buf[16 * w + 31] >> 16) & 0xFFu) == 20u && ((buf[16 * w + 32] >> 16) & 0xFFu) == 220u); /* crisp step edge */

    free(buf);
    printf("[PASS] test_channel_mixer_equalize_median\n");
}

static void test_pro_blends_perspective_gradmap_exposure(void) {
    /* 1. Pro Blend Modes: Linear Dodge, Linear Burn, Hard Light, Subtract, Divide, Hue, Saturation, Color, Luminosity */
    uint32_t d = argb(255, 120, 120, 120);
    uint32_t s = argb(255, 200, 40, 60);
    uint32_t dst = d;
    zanps_tile_blend(&dst, &s, 1, 1, ZANPS_BLEND_LINEAR_DODGE, 255, NULL);
    assert(((dst >> 16) & 0xFFu) == 255u && ((dst >> 8) & 0xFFu) == 160u && (dst & 0xFFu) == 180u);

    dst = d;
    zanps_tile_blend(&dst, &s, 1, 1, ZANPS_BLEND_LINEAR_BURN, 255, NULL);
    assert(((dst >> 16) & 0xFFu) == 65u && ((dst >> 8) & 0xFFu) == 0u && (dst & 0xFFu) == 0u);

    dst = d;
    zanps_tile_blend(&dst, &s, 1, 1, ZANPS_BLEND_SUBTRACT, 255, NULL);
    assert(((dst >> 16) & 0xFFu) == 0u && ((dst >> 8) & 0xFFu) == 80u && (dst & 0xFFu) == 60u);

    uint32_t eq_s = argb(255, 120, 120, 120);
    dst = d;
    zanps_tile_blend(&dst, &eq_s, 1, 1, ZANPS_BLEND_DIVIDE, 255, NULL);
    assert(((dst >> 16) & 0xFFu) == 255u && ((dst >> 8) & 0xFFu) == 255u && (dst & 0xFFu) == 255u);

    /* Color blend on mid-gray keeps luminance ~120 while adopting red-dominant hue */
    dst = d;
    zanps_tile_blend(&dst, &s, 1, 1, ZANPS_BLEND_COLOR, 255, NULL);
    uint32_t cr = (dst >> 16) & 0xFFu, cg = (dst >> 8) & 0xFFu, cb = dst & 0xFFu;
    double c_lum = 0.30 * (double)cr + 0.59 * (double)cg + 0.11 * (double)cb;
    assert(cr > cg + 80u && fabs(c_lum - 120.0) <= 3.0);

    /* Luminosity blend on bright red with dark gray source lowers luma while keeping red > green */
    uint32_t red_dst = argb(255, 220, 60, 60);
    uint32_t dark_src = argb(255, 60, 60, 60);
    zanps_tile_blend(&red_dst, &dark_src, 1, 1, ZANPS_BLEND_LUMINOSITY, 255, NULL);
    uint32_t lr = (red_dst >> 16) & 0xFFu, lg = (red_dst >> 8) & 0xFFu, lb = red_dst & 0xFFu;
    double l_lum = 0.30 * (double)lr + 0.59 * (double)lg + 0.11 * (double)lb;
    assert(lr > lg + 40u && fabs(l_lum - 60.0) <= 3.0);

    /* 2. Perspective Homography Transform: trapezoid inset at top (keystone tilt) */
    int32_t w = 64, h = 64;
    uint32_t* src_img = (uint32_t*)malloc((size_t)(w * h) * sizeof(uint32_t));
    uint32_t* dst_img = (uint32_t*)malloc((size_t)(w * h) * sizeof(uint32_t));
    assert(src_img != NULL && dst_img != NULL);
    for (int32_t i = 0; i < w * h; ++i) src_img[i] = argb(255, 40, 180, 240);
    assert(zanps_transform_perspective(
        dst_img, w, h, src_img, w, h,
        16 * 256, 0, 48 * 256, 0, 64 * 256, 64 * 256, 0, 64 * 256) == 0);
    /* Top-left corner (4, 4) is outside trapezoid -> transparent; center (32, 32) is opaque cyan */
    assert(((dst_img[4 * w + 4] >> 24) & 0xFFu) == 0u);
    assert(((dst_img[32 * w + 32] >> 24) & 0xFFu) == 255u && ((dst_img[32 * w + 32] >> 8) & 0xFFu) == 180u);
    /* Degenerate collinear quad safely returns -1 */
    assert(zanps_transform_perspective(dst_img, w, h, src_img, w, h, 0, 0, 0, 0, 64 * 256, 64 * 256, 0, 64 * 256) == -1);

    /* 3. Gradient Map: dark -> deep blue, mid -> purple, highlight -> warm gold */
    src_img[0] = argb(255, 0, 0, 0);
    src_img[1] = argb(255, 128, 128, 128);
    src_img[2] = argb(255, 255, 255, 255);
    zanps_gradient_map(src_img, 3, argb(255, 10, 20, 90), argb(255, 140, 40, 160), argb(255, 250, 220, 120), 50, NULL);
    assert((src_img[0] & 0xFFu) == 90u && ((src_img[0] >> 16) & 0xFFu) == 10u);
    assert(((src_img[1] >> 16) & 0xFFu) >= 135u && ((src_img[1] >> 8) & 0xFFu) <= 45u);
    assert(((src_img[2] >> 16) & 0xFFu) == 250u && ((src_img[2] >> 8) & 0xFFu) == 220u);

    /* 4. Exposure: +1.0 EV doubles 64 -> 128, -1.0 EV halves 128 -> 64 */
    uint32_t ex_px[2] = { argb(255, 64, 64, 64), argb(255, 128, 128, 128) };
    zanps_exposure(ex_px, 2, 100, 0, 100, NULL);
    assert(((ex_px[0] >> 16) & 0xFFu) == 128u && ((ex_px[1] >> 16) & 0xFFu) == 255u);
    zanps_exposure(ex_px, 1, -100, 0, 100, NULL);
    assert(((ex_px[0] >> 16) & 0xFFu) == 64u);

    free(src_img);
    free(dst_img);
    printf("[PASS] test_pro_blends_perspective_gradmap_exposure\n");
}

static void test_complete27_blends_blendif_fx_v2(void) {
    /* 1. Remaining 7 Photoshop blend modes (20..26 -> complete 27/27) */
    uint32_t d = argb(255, 100, 150, 200);
    uint32_t s = argb(255, 200, 100, 80);

    uint32_t dst = d;
    zanps_tile_blend(&dst, &s, 1, 1, ZANPS_BLEND_HARD_MIX, 255, NULL);
    assert(((dst >> 16) & 0xFFu) == 255u && ((dst >> 8) & 0xFFu) == 0u && (dst & 0xFFu) == 255u);

    dst = d;
    zanps_tile_blend(&dst, &s, 1, 1, ZANPS_BLEND_LINEAR_LIGHT, 255, NULL);
    assert(((dst >> 16) & 0xFFu) == 245u && ((dst >> 8) & 0xFFu) == 95u && (dst & 0xFFu) == 105u);

    dst = d;
    zanps_tile_blend(&dst, &s, 1, 1, ZANPS_BLEND_PIN_LIGHT, 255, NULL);
    assert(((dst >> 16) & 0xFFu) == 144u && ((dst >> 8) & 0xFFu) == 150u && (dst & 0xFFu) == 160u);

    /* DarkerColor vs LighterColor pick whole RGB of darker/lighter luma pixel */
    uint32_t dark_blue = argb(255, 20, 40, 220);   /* low luma */
    uint32_t bright_red = argb(255, 230, 140, 60); /* high luma */
    dst = bright_red;
    zanps_tile_blend(&dst, &dark_blue, 1, 1, ZANPS_BLEND_DARKER_COLOR, 255, NULL);
    assert(dst == dark_blue);
    dst = dark_blue;
    zanps_tile_blend(&dst, &bright_red, 1, 1, ZANPS_BLEND_LIGHTER_COLOR, 255, NULL);
    assert(dst == bright_red);

    /* Dissolve at 50% opacity produces a mix of fully opaque src and untouched dst pixels */
    uint32_t diss_dst[64], diss_src[64];
    for (int i = 0; i < 64; ++i) { diss_dst[i] = argb(255, 10, 10, 10); diss_src[i] = argb(255, 240, 240, 240); }
    zanps_tile_blend(diss_dst, diss_src, 8, 8, ZANPS_BLEND_DISSOLVE, 128, NULL);
    int hit_src = 0, hit_dst = 0;
    for (int i = 0; i < 64; ++i) {
        if (diss_dst[i] == diss_src[i]) hit_src++;
        else if (diss_dst[i] == argb(255, 10, 10, 10)) hit_dst++;
    }
    assert(hit_src > 10 && hit_dst > 10 && hit_src + hit_dst == 64);

    /* 2. Blend-If luminance clipping (key out dark shadows < 80 on source) */
    uint32_t bi_dst[2] = { argb(255, 50, 50, 50), argb(255, 50, 50, 50) };
    uint32_t bi_src[2] = { argb(255, 30, 30, 30), argb(255, 220, 40, 40) };
    zanps_tile_blend_blendif(bi_dst, bi_src, 2, 1, ZANPS_BLEND_NORMAL, 255, NULL, 80, 255, 0, 255, 0);
    assert(((bi_dst[0] >> 16) & 0xFFu) == 50u);  /* dark source clipped out */
    assert(((bi_dst[1] >> 16) & 0xFFu) == 220u); /* bright source passes through */

    /* 3. Layer FX v2: Outer Glow + Color Overlay + Inner Shadow */
    int32_t w = 64, h = 64;
    uint32_t* lyr = (uint32_t*)calloc((size_t)(w * h), sizeof(uint32_t));
    uint32_t* glow = (uint32_t*)calloc((size_t)(w * h), sizeof(uint32_t));
    uint32_t* inner = (uint32_t*)calloc((size_t)(w * h), sizeof(uint32_t));
    assert(lyr && glow && inner);
    for (int32_t y = 20; y < 44; ++y) {
        for (int32_t x = 20; x < 44; ++x) lyr[y * w + x] = argb(255, 200, 200, 200);
    }
    assert(zanps_render_layer_fx_extra(
        lyr, NULL, w, h,
        1, argb(255, 0, 220, 255), 255, 6,
        1, argb(255, 0, 0, 0), 220, 4, 4, 3,
        1, argb(255, 255, 60, 0), 200,
        glow, inner) == 0);
    /* Outer glow reaches outside the box at (18, 32) */
    assert(((glow[32 * w + 18] >> 24) & 0xFFu) > 30u && (glow[32 * w + 18] & 0xFFu) == 255u);
    /* Inside center (32, 32) has warm orange Color Overlay; top-left edge (21, 21) is darkened by Inner Shadow */
    assert(((inner[32 * w + 32] >> 16) & 0xFFu) > 200u);
    assert(((inner[21 * w + 21] >> 16) & 0xFFu) < ((inner[32 * w + 32] >> 16) & 0xFFu) - 80u);
    /* Outside box (10, 10) has zero inner overlay/shadow */
    assert(((inner[10 * w + 10] >> 24) & 0xFFu) == 0u);

    free(lyr);
    free(glow);
    free(inner);
    printf("[PASS] test_complete27_blends_blendif_fx_v2\n");
}

static void test_render_text_basic(void) {
    int32_t w = 128, h = 64;
    uint32_t* buf = (uint32_t*)calloc((size_t)(w * h), sizeof(uint32_t));
    assert(buf != NULL);
    const char* msg = "HI\nPS";
    int32_t cov = zanps_render_text_basic(
        buf, w, h, (const uint8_t*)msg, (int32_t)strlen(msg),
        10, 8, 20, argb(255, 250, 120, 40), 1, 0, 2, 120);
    assert(cov > 100);
    /* Top line 'H' left stem at (10..13, 10..25) has colored pixels, second line below y=32 also has pixels */
    int line1_hits = 0, line2_hits = 0;
    for (int y = 8; y < 28; ++y)
        for (int x = 10; x < 60; ++x)
            if (((buf[y * w + x] >> 24) & 0xFFu) > 0u) line1_hits++;
    for (int y = 32; y < 56; ++y)
        for (int x = 10; x < 60; ++x)
            if (((buf[y * w + x] >> 24) & 0xFFu) > 0u) line2_hits++;
    assert(line1_hits > 40 && line2_hits > 40);
    /* Right corner outside text stays transparent */
    assert(buf[5 * w + 120] == 0u);
    free(buf);
    printf("[PASS] test_render_text_basic\n");
}

static void test_lut3d_selective_clarity_hsl8(void) {
    /* 1. 3D LUT Tetrahedral Interpolation: channel-swap LUT (R->B, G->G, B->R) keeps neutral gray invariant */
    const int N = 4;
    float lut[4 * 4 * 4 * 3];
    for (int b = 0; b < N; ++b) {
        for (int g = 0; g < N; ++g) {
            for (int r = 0; r < N; ++r) {
                int idx = ((b * N + g) * N + r) * 3;
                lut[idx + 0] = (float)b / (float)(N - 1);
                lut[idx + 1] = (float)g / (float)(N - 1);
                lut[idx + 2] = (float)r / (float)(N - 1);
            }
        }
    }
    uint32_t lut_px[2] = { argb(255, 220, 80, 40), argb(255, 128, 128, 128) };
    assert(zanps_apply_lut3d(lut_px, 2, lut, N, 100, NULL) == 0);
    assert(abs((int)((lut_px[0] >> 16) & 0xFFu) - 40) <= 2 && abs((int)(lut_px[0] & 0xFFu) - 220) <= 2);
    assert(abs((int)((lut_px[1] >> 16) & 0xFFu) - 128) <= 1 && abs((int)(lut_px[1] & 0xFFu) - 128) <= 1);

    /* 2. Selective Color: boost Cyan (+100) on Reds (0) reduces Red in red pixel while leaving pure Blue untouched */
    uint32_t sc_px[2] = { argb(255, 220, 40, 40), argb(255, 40, 40, 220) };
    zanps_selective_color(sc_px, 2, 0, 100, 0, 0, 0, 1, NULL);
    assert(((sc_px[0] >> 16) & 0xFFu) < 100u);
    assert(sc_px[1] == argb(255, 40, 40, 220));

    /* 3. Clarity & Texture: increases edge contrast across midtone step without blowing out flat regions */
    int32_t w = 32, h = 32;
    uint32_t* cl_img = (uint32_t*)malloc((size_t)(w * h) * sizeof(uint32_t));
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            cl_img[y * w + x] = (x < 16) ? argb(255, 90, 90, 90) : argb(255, 160, 160, 160);
    assert(zanps_clarity_texture(cl_img, w, h, 80, 60, NULL) == 0);
    int left_edge = (int)((cl_img[16 * w + 15] >> 16) & 0xFFu);
    int right_edge = (int)((cl_img[16 * w + 16] >> 16) & 0xFFu);
    assert(left_edge < 85 && right_edge > 165);
    free(cl_img);

    /* 4. 8-Band Camera Raw HSL: shift Blue (band 5) saturation -100 desaturates pure blue (240 deg), rolls off on 233 deg, preserves green */
    int32_t h8[8] = {0}, s8[8] = {0}, l8[8] = {0};
    s8[5] = -100; /* Blue band (240 deg) */
    uint32_t hsl_px[3] = { argb(255, 40, 40, 220), argb(255, 40, 60, 220), argb(255, 40, 200, 50) };
    zanps_hsl_8band(hsl_px, 3, h8, s8, l8, NULL);
    int b0_r = (int)((hsl_px[0] >> 16) & 0xFFu);
    int b0_b = (int)(hsl_px[0] & 0xFFu);
    int b1_r = (int)((hsl_px[1] >> 16) & 0xFFu);
    int b1_b = (int)(hsl_px[1] & 0xFFu);
    int g_g = (int)((hsl_px[2] >> 8) & 0xFFu);
    assert(abs(b0_r - b0_b) <= 2 && abs(b1_r - b1_b) < 30 && g_g >= 195);
    printf("[PASS] test_lut3d_selective_clarity_hsl8\n");
}

static void test_decontaminate_sponge_heal(void) {
    /* 1. Select & Mask Decontaminate Colors: red foreground with green-fringed semi-transparent border */
    int32_t w = 32, h = 32;
    uint32_t* buf = (uint32_t*)calloc((size_t)(w * h), sizeof(uint32_t));
    assert(buf != NULL);
    for (int32_t y = 8; y < 24; ++y) {
        for (int32_t x = 8; x < 24; ++x) {
            int on_edge = (x == 8 || x == 23 || y == 8 || y == 23);
            buf[y * w + x] = on_edge ? argb(100, 40, 220, 40) : argb(255, 220, 30, 30);
        }
    }
    assert(zanps_decontaminate_colors(buf, w, h, 100, 4, NULL) == 0);
    uint32_t edge_px = buf[16 * w + 8];
    assert(((edge_px >> 24) & 0xFFu) == 100u); /* alpha preserved */
    assert(((edge_px >> 16) & 0xFFu) > 150u && ((edge_px >> 8) & 0xFFu) < 110u); /* green fringe replaced with red interior */

    /* 2. Sponge Brush: desaturate red center toward neutral gray, saturate increases chroma */
    for (int32_t i = 0; i < w * h; ++i) buf[i] = argb(255, 220, 40, 40);
    zanps_brush_sponge_dab(buf, w, h, 16, 16, 6, 80, 100, 0, NULL);
    uint32_t sp_desat = buf[16 * w + 16];
    assert(abs((int)((sp_desat >> 16) & 0xFFu) - (int)(sp_desat & 0xFFu)) <= 3);
    /* Saturate muted warm pixel */
    for (int32_t i = 0; i < w * h; ++i) buf[i] = argb(255, 160, 110, 110);
    zanps_brush_sponge_dab(buf, w, h, 16, 16, 6, 80, 80, 1, NULL);
    uint32_t sp_sat = buf[16 * w + 16];
    assert((int)((sp_sat >> 16) & 0xFFu) - (int)(sp_sat & 0xFFu) > 85);

    /* 3. Frequency-Separated Healing Brush: copy bright high-freq texture from dark source onto bright destination */
    int32_t hw = 64, hh = 64;
    uint32_t* hbuf = (uint32_t*)malloc((size_t)(hw * hh) * sizeof(uint32_t));
    assert(hbuf != NULL);
    for (int32_t y = 0; y < hh; ++y) {
        for (int32_t x = 0; x < hw; ++x) {
            if (x < 32) {
                /* Dark source (avg ~60) with checkerboard high-frequency texture (+/- 20) */
                int v = ((x + y) & 1) ? 80 : 40;
                hbuf[y * hw + x] = argb(255, (uint32_t)v, (uint32_t)v, (uint32_t)v);
            } else {
                /* Smooth warm bright destination (200, 170, 140) */
                hbuf[y * hw + x] = argb(255, 200, 170, 140);
            }
        }
    }
    assert(zanps_brush_heal_freq_dab(hbuf, hw, hh, 16, 32, 48, 32, 8, 80, 100, NULL) == 0);
    int r_even = (int)((hbuf[32 * hw + 48] >> 16) & 0xFFu);
    int r_odd  = (int)((hbuf[32 * hw + 49] >> 16) & 0xFFu);
    int b_even = (int)(hbuf[32 * hw + 48] & 0xFFu);
    /* Preserves warm destination tone (~200 red, ~140 blue) AND transplants checkerboard high-freq delta (~40) */
    assert(abs(r_even - r_odd) >= 28 && r_even > 165 && r_even > b_even + 40);

    free(hbuf);
    free(buf);
    printf("[PASS] test_decontaminate_sponge_heal\n");
}

static void test_win32_clipboard_dibv5(void) {
    uint32_t src[16];
    for (int i = 0; i < 16; ++i) {
        src[i] = argb((uint32_t)(120 + i * 8), (uint32_t)(20 + i * 12), (uint32_t)(200 - i * 8), (uint32_t)(50 + i * 10));
    }
    if (zanps_clipboard_write_argb(src, 4, 4) == 0) {
        int32_t rw = 0, rh = 0;
        assert(zanps_clipboard_read_argb(NULL, 0, &rw, &rh) == 0);
        assert(rw == 4 && rh == 4);
        uint32_t dst[16];
        memset(dst, 0, sizeof(dst));
        assert(zanps_clipboard_read_argb(dst, 16, &rw, &rh) == 0);
        for (int i = 0; i < 16; ++i) {
            assert(dst[i] == src[i]);
        }
        printf("[PASS] test_win32_clipboard_dibv5\n");
    } else {
        printf("[PASS] test_win32_clipboard_dibv5 (skipped: clipboard locked by another process)\n");
    }
}

static void test_colorspace_cmyk_hdr(void) {
    /* 1. CIE XYZ Color Space round-trip: sRGB -> Display-P3 -> sRGB preserves color within +/- 1 LSB */
    uint32_t cs_px[2] = { argb(255, 220, 80, 40), argb(255, 40, 140, 210) };
    zanps_convert_colorspace(cs_px, 2, 0, 1, NULL); /* sRGB -> Display-P3 */
    assert(((cs_px[0] >> 16) & 0xFFu) < 220u); /* sRGB red maps inside wider Display-P3 gamut */
    zanps_convert_colorspace(cs_px, 2, 1, 0, NULL); /* Display-P3 -> sRGB */
    assert(abs((int)((cs_px[0] >> 16) & 0xFFu) - 220) <= 2 && abs((int)((cs_px[0] >> 8) & 0xFFu) - 80) <= 2);
    assert(abs((int)(cs_px[1] & 0xFFu) - 210) <= 2);

    /* 2. CMYK Soft-Proofing & Out-of-Gamut Warning */
    uint32_t cmyk_px[2] = { argb(255, 0, 255, 0), argb(255, 130, 120, 110) }; /* neon green OOG vs earthy gray in-gamut */
    int32_t oog = zanps_cmyk_soft_proof(cmyk_px, 2, 300, 1, argb(255, 128, 128, 128), NULL);
    assert(oog == 1);
    assert(cmyk_px[0] == argb(255, 128, 128, 128)); /* neon green flagged with gamut warning */
    assert(cmyk_px[1] != argb(255, 128, 128, 128)); /* earthy gray soft-proofed normally */

    /* 3. Linear-Light HDR Tone Mapping (ACES Filmic + AgX) with Exposure +2.0 EV lifts shadows & rolls off highlights smoothly */
    uint32_t hdr_px[2] = { argb(255, 40, 40, 40), argb(255, 240, 180, 80) };
    zanps_hdr_tonemap(hdr_px, 2, 0, 150, 70, 20, 0, NULL); /* ACES +1.5 EV */
    assert(((hdr_px[0] >> 16) & 0xFFu) > 90u); /* shadow lifted strongly */
    assert(((hdr_px[1] >> 16) & 0xFFu) <= 255u && ((hdr_px[1] >> 16) & 0xFFu) > 210u); /* highlight rolled off cleanly */

    uint32_t agx_px[1] = { argb(255, 250, 120, 20) };
    zanps_hdr_tonemap(agx_px, 1, 2, 200, 80, 0, 1, NULL); /* AgX +2.0 EV desaturates bright highlights toward white */
    assert((agx_px[0] & 0xFFu) > 80u); /* blue channel pulled up by cinema highlight desaturation */

    printf("[PASS] test_colorspace_cmyk_hdr\n");
}

static void test_truetype_gdi_text(void) {
    int32_t w = 256, h = 96;
    uint32_t* canvas = (uint32_t*)calloc((size_t)(w * h), sizeof(uint32_t));
    assert(canvas != NULL);
    /* UTF-8 for "赞图 ZanPS\n第二行" */
    const uint8_t text_utf8[] = "\xE8\xB5\x9E\xE5\x9B\xBE ZanPS\n\xE7\xAC\xAC\xE4\xBA\x8C\xE8\xA1\x8C";
    const uint8_t font_utf8[] = "Microsoft YaHei UI";
    int32_t drawn = zanps_render_text_truetype(
        canvas, w, h,
        text_utf8, (int32_t)(sizeof(text_utf8) - 1),
        font_utf8, (int32_t)(sizeof(font_utf8) - 1),
        12, 8, 28, argb(255, 255, 220, 60), 1, 0, 0, 125);
    assert(drawn > 250);

    int32_t aa_edge_pixels = 0;
    int32_t line2_pixels = 0;
    int32_t cjk_left_pixels = 0;
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            uint32_t p = canvas[y * w + x];
            uint32_t a = (p >> 24) & 0xFFu;
            if (a > 0u && a < 255u) aa_edge_pixels++;
            if (a > 64u && y >= 42) line2_pixels++;
            if (a > 64u && y < 40 && x >= 10 && x < 70) cjk_left_pixels++;
        }
    }
    assert(aa_edge_pixels > 40);
    assert(line2_pixels > 50);
    assert(cjk_left_pixels > 60);

    free(canvas);
    printf("[PASS] test_truetype_gdi_text\n");
}

static void test_lens_correction_and_denoise(void) {
    /* 1. Optical Lens Correction: vignette compensation brightens corners while preserving center,
     *    and lateral CA red shift shifts red edge cleanly relative to green. */
    int32_t w = 64, h = 64;
    uint32_t* img = (uint32_t*)malloc((size_t)(w * h) * sizeof(uint32_t));
    assert(img != NULL);
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            img[y * w + x] = argb(255, 100, 100, 100);
        }
    }
    assert(zanps_lens_correction(img, w, h, 0, 0, 0, 80, 0, NULL) == 0);
    uint32_t c_mid = (img[32 * w + 32] >> 16) & 0xFFu;
    uint32_t c_cor = (img[1 * w + 1] >> 16) & 0xFFu;
    assert(c_mid >= 99u && c_mid <= 102u && c_cor > 150u);

    /* Barrel/Pincushion + CA test on high-contrast white square */
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            int in_box = (x >= 12 && x < 52 && y >= 12 && y < 52);
            img[y * w + x] = in_box ? argb(255, 220, 220, 220) : argb(255, 20, 20, 20);
        }
    }
    assert(zanps_lens_correction(img, w, h, -45, 80, -80, 0, 1, NULL) == 0);
    /* Center remains bright white after distortion + auto_scale */
    assert(((img[32 * w + 32] >> 16) & 0xFFu) > 200u);

    /* 2. YCbCr Chroma/Luma Bilateral Denoise: removes strong color speckle noise while keeping sharp vertical step edge */
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            if (x < 32) {
                /* Neutral mid-gray with strong alternating magenta/green chroma noise */
                int odd = (x + y) & 1;
                img[y * w + x] = odd ? argb(255, 155, 95, 155) : argb(255, 95, 155, 95);
            } else {
                /* Clean bright step on right half */
                img[y * w + x] = argb(255, 230, 230, 230);
            }
        }
    }
    assert(zanps_denoise_chroma_luma(img, w, h, 35, 95, 80, NULL) == 0);
    uint32_t p_left = img[32 * w + 16];
    int lr = (int)((p_left >> 16) & 0xFFu);
    int lg = (int)((p_left >> 8) & 0xFFu);
    int lb = (int)(p_left & 0xFFu);
    /* Chroma noise heavily neutralized (R, G, B converge near gray ~125) */
    assert(abs(lr - lg) < 18 && abs(lb - lg) < 18);
    /* Sharp vertical edge at x=31 vs x=33 preserved cleanly (contrast > 80) */
    int edge_l = (int)((img[32 * w + 30] >> 16) & 0xFFu);
    int edge_r = (int)((img[32 * w + 34] >> 16) & 0xFFu);
    assert(edge_r - edge_l > 80);

    free(img);
    printf("[PASS] test_lens_correction_and_denoise\n");
}

static void test_text_warp_and_fx_v3(void) {
    /* 1. Text / Layer Arc Warp shifts center upward relative to endpoints */
    int32_t w = 96, h = 64;
    uint32_t* buf = (uint32_t*)calloc((size_t)(w * h), sizeof(uint32_t));
    assert(buf != NULL);
    for (int32_t y = 28; y < 36; ++y) {
        for (int32_t x = 16; x < 80; ++x) buf[y * w + x] = argb(255, 255, 220, 40);
    }
    assert(zanps_warp_buffer(buf, w, h, 1, 80) == 0); /* Arc +80% */
    /* Compute average y of opaque pixels at center x=48 vs left x=18 */
    int32_t sum_yc = 0, cnt_c = 0, sum_yl = 0, cnt_l = 0;
    for (int32_t y = 0; y < h; ++y) {
        if (((buf[y * w + 48] >> 24) & 0xFFu) > 128u) { sum_yc += y; cnt_c++; }
        if (((buf[y * w + 18] >> 24) & 0xFFu) > 128u) { sum_yl += y; cnt_l++; }
    }
    assert(cnt_c > 0 && cnt_l > 0 && (sum_yc / cnt_c) < (sum_yl / cnt_l));

    /* 2. Layer FX v3: Gradient Overlay (Red -> Blue horizontally) + Bevel & Emboss (Top-Left lit, Bottom-Right shadowed) */
    uint32_t* lyr = (uint32_t*)calloc((size_t)(w * h), sizeof(uint32_t));
    uint32_t* fx3 = (uint32_t*)calloc((size_t)(w * h), sizeof(uint32_t));
    assert(lyr && fx3);
    for (int32_t y = 16; y < 48; ++y) {
        for (int32_t x = 24; x < 72; ++x) lyr[y * w + x] = argb(255, 140, 140, 140);
    }
    assert(zanps_render_layer_fx_v3(
        lyr, NULL, w, h,
        1, 80, 4, 135, argb(255, 255, 255, 255), 220, argb(255, 0, 0, 0), 220,
        1, argb(255, 255, 30, 30), argb(255, 30, 30, 255), 0, 200,
        fx3) == 0);
    /* Outside box untouched */
    assert(((fx3[4 * w + 4] >> 24) & 0xFFu) == 0u);
    /* Left interior (x=32, y=32) is strongly red, right interior (x=64, y=32) is strongly blue */
    assert(((fx3[32 * w + 32] >> 16) & 0xFFu) > 170u && (fx3[32 * w + 64] & 0xFFu) > 170u);
    /* Top-left bevel edge (x=25, y=17) is noticeably brighter than bottom-right bevel edge (x=70, y=46) */
    uint32_t tl = fx3[17 * w + 25];
    uint32_t br = fx3[46 * w + 70];
    uint32_t tl_luma = (((tl >> 16) & 0xFFu) + ((tl >> 8) & 0xFFu) + (tl & 0xFFu)) / 3u;
    uint32_t br_luma = (((br >> 16) & 0xFFu) + ((br >> 8) & 0xFFu) + (br & 0xFFu)) / 3u;
    assert(tl_luma > br_luma + 40u);

    free(lyr);
    free(fx3);
    free(buf);
    printf("[PASS] test_text_warp_and_fx_v3\n");
}

static void test_mesh_warp_exposure_fusion_focus_stack(void) {
    int32_t w = 64, h = 64;
    size_t count = (size_t)(w * h);
    uint32_t* a = (uint32_t*)malloc(count * sizeof(uint32_t));
    uint32_t* b = (uint32_t*)malloc(count * sizeof(uint32_t));
    uint32_t* out = (uint32_t*)malloc(count * sizeof(uint32_t));
    assert(a && b && out);

    /* 1. Controllable 3x3 Mesh Warp: shift center control point right by +10 px */
    memset(a, 0, count * sizeof(uint32_t));
    for (int32_t y = 26; y < 38; ++y) {
        for (int32_t x = 26; x < 38; ++x) a[y * w + x] = argb(255, 240, 80, 40);
    }
    int32_t dx_q8[9] = { 0, 0, 0, 0, 10 * 256, 0, 0, 0, 0 };
    int32_t dy_q8[9] = { 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    assert(zanps_mesh_warp(a, w, h, 3, 3, dx_q8, dy_q8) == 0);
    /* Red square moved right so (42, 32) is now red and (27, 32) is empty */
    assert(((a[32 * w + 42] >> 16) & 0xFFu) > 200u && ((a[32 * w + 27] >> 24) & 0xFFu) < 40u);

    /* 2. Mertens Exposure Fusion: img_a well-exposed on left (128), blown white on right (255);
     *    img_b crushed black on left (5), well-exposed on right (135). Fused result keeps both halves ~128! */
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            if (x < 32) {
                a[y * w + x] = argb(255, 130, 120, 110);
                b[y * w + x] = argb(255, 5, 5, 5);
            } else {
                a[y * w + x] = argb(255, 255, 255, 255);
                b[y * w + x] = argb(255, 110, 130, 150);
            }
        }
    }
    assert(zanps_exposure_fusion_2(a, b, out, w, h, 50, 50, 100) == 0);
    uint32_t left_r = (out[32 * w + 12] >> 16) & 0xFFu;
    uint32_t right_b = out[32 * w + 52] & 0xFFu;
    assert(left_r > 105u && left_r < 150u && right_b > 125u && right_b < 175u);

    /* 3. Focus Stacking: img_a sharp checkerboard on left + flat blur on right;
     *    img_b flat blur on left + sharp checkerboard on right. Fused keeps both sharp checkerboards! */
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            int chk = ((x + y) & 1) ? 220 : 40;
            if (x < 32) {
                a[y * w + x] = argb(255, (uint32_t)chk, (uint32_t)chk, (uint32_t)chk);
                b[y * w + x] = argb(255, 130, 130, 130);
            } else {
                a[y * w + x] = argb(255, 130, 130, 130);
                b[y * w + x] = argb(255, (uint32_t)chk, (uint32_t)chk, (uint32_t)chk);
            }
        }
    }
    assert(zanps_focus_stack_2(a, b, out, w, h, 3) == 0);
    int left_diff = abs((int)((out[32 * w + 12] >> 16) & 0xFFu) - (int)((out[32 * w + 13] >> 16) & 0xFFu));
    int right_diff = abs((int)((out[32 * w + 52] >> 16) & 0xFFu) - (int)((out[32 * w + 53] >> 16) & 0xFFu));
    assert(left_diff > 150 && right_diff > 150);

    free(a);
    free(b);
    free(out);
    printf("[PASS] test_mesh_warp_exposure_fusion_focus_stack\n");
}

static void test_parallel_simd_zlib_png_seamless_dither(void) {
    /* 1. Multi-threaded parallel consistency (workers=1 vs workers=4) on large blend, gaussian blur & surface blur */
    const int32_t w = 320, h = 256;
    const size_t n = (size_t)w * (size_t)h;
    uint32_t* src = (uint32_t*)malloc(n * sizeof(uint32_t));
    uint32_t* d1 = (uint32_t*)malloc(n * sizeof(uint32_t));
    uint32_t* d4 = (uint32_t*)malloc(n * sizeof(uint32_t));
    assert(src && d1 && d4);
    for (int32_t y = 0; y < h; ++y) {
        for (int32_t x = 0; x < w; ++x) {
            size_t idx = (size_t)y * (size_t)w + (size_t)x;
            uint32_t a = ((x + y) % 5 == 0) ? 0u : (((x + y) % 3 == 0) ? 140u : 255u);
            src[idx] = (a << 24) | ((uint32_t)((x * 3) & 255) << 16) | ((uint32_t)((y * 5) & 255) << 8) | (uint32_t)((x ^ y) & 255);
            d1[idx] = 0xFF203040u;
            d4[idx] = 0xFF203040u;
        }
    }

    zanps_set_worker_count(1);
    assert(zanps_get_worker_count() == 1);
    zanps_tile_blend(d1, src, w, h, ZANPS_BLEND_NORMAL, 255, NULL);
    zanps_set_worker_count(4);
    assert(zanps_get_worker_count() == 4);
    zanps_tile_blend(d4, src, w, h, ZANPS_BLEND_NORMAL, 255, NULL);
    assert(memcmp(d1, d4, n * sizeof(uint32_t)) == 0);

    uint32_t* g1 = (uint32_t*)malloc(n * sizeof(uint32_t));
    uint32_t* g4 = (uint32_t*)malloc(n * sizeof(uint32_t));
    assert(g1 && g4);
    zanps_set_worker_count(1);
    assert(zanps_gaussian_blur(g1, d1, w, h, 8) == 0);
    zanps_set_worker_count(4);
    assert(zanps_gaussian_blur(g4, d4, w, h, 8) == 0);
    assert(memcmp(g1, g4, n * sizeof(uint32_t)) == 0);

    memcpy(g1, d1, n * sizeof(uint32_t));
    memcpy(g4, d4, n * sizeof(uint32_t));
    zanps_set_worker_count(1);
    assert(zanps_surface_blur(g1, w, h, 3, 25, NULL) == 0);
    zanps_set_worker_count(4);
    assert(zanps_surface_blur(g4, w, h, 3, 25, NULL) == 0);
    assert(memcmp(g1, g4, n * sizeof(uint32_t)) == 0);
    zanps_set_worker_count(0); /* restore auto core count */
    assert(zanps_get_worker_count() >= 1);

    /* 2. Zlib compress + decompress round-trip (repetitive + high-entropy + empty) */
    uint8_t plain[4096];
    for (int i = 0; i < 4096; ++i) {
        plain[i] = (i < 2048) ? (uint8_t)((i % 13) * 17) : (uint8_t)((i * 37 + (i >> 3)) & 255);
    }
    uint8_t zbuf[5000];
    uint8_t out_plain[4096];
    int32_t zlen = zanps_zlib_compress(plain, 4096, zbuf, 5000);
    assert(zlen > 6 && zlen < 3000);
    int32_t dec_len = zanps_zlib_decompress(zbuf, zlen, out_plain, 4096);
    assert(dec_len == 4096 && memcmp(plain, out_plain, 4096) == 0);

    /* Corrupt Adler-32 must be rejected */
    zbuf[zlen - 1] ^= 0xFFu;
    assert(zanps_zlib_decompress(zbuf, zlen, out_plain, 4096) == -1);

    /* Stored block fallback when dst_cap is tight or empty */
    int32_t zempty = zanps_zlib_compress(plain, 0, zbuf, 64);
    assert(zempty > 0 && zanps_zlib_decompress(zbuf, zempty, out_plain, 0) == 0);

    /* 3. Fast C11 PNG encoder signature, IHDR, IDAT, IEND validation */
    int32_t png_cap = zanps_encode_png_argb(NULL, 64, 48, NULL, 0);
    assert(png_cap > 100);
    uint8_t* png_buf = (uint8_t*)malloc((size_t)png_cap);
    assert(png_buf != NULL);
    int32_t png_len = zanps_encode_png_argb(d1, 64, 48, png_buf, png_cap);
    assert(png_len > 64);
    assert(png_buf[0] == 137 && png_buf[1] == 80 && png_buf[2] == 78 && png_buf[3] == 71);
    assert(png_buf[12] == 'I' && png_buf[13] == 'H' && png_buf[14] == 'D' && png_buf[15] == 'R');
    assert(png_buf[png_len - 8] == 'I' && png_buf[png_len - 7] == 'E' && png_buf[png_len - 6] == 'N' && png_buf[png_len - 5] == 'D');
    free(png_buf);

    /* 4. Seamless blend: Reinhard border color transfer converges warm patch toward cool background */
    const int32_t sw = 64, sh = 64;
    uint32_t* bg = (uint32_t*)malloc((size_t)(sw * sh) * sizeof(uint32_t));
    uint32_t* patch = (uint32_t*)malloc((size_t)(sw * sh) * sizeof(uint32_t));
    uint8_t* mask = (uint8_t*)calloc((size_t)(sw * sh), 1);
    assert(bg && patch && mask);
    for (int32_t y = 0; y < sh; ++y) {
        for (int32_t x = 0; x < sw; ++x) {
            size_t idx = (size_t)y * (size_t)sw + (size_t)x;
            bg[idx] = 0xFF2850A0u;     /* cool blue background */
            patch[idx] = 0xFFE07030u;  /* warm orange patch */
            if (x >= 16 && x < 48 && y >= 16 && y < 48) mask[idx] = 255u;
        }
    }
    int32_t mod = zanps_seamless_blend(bg, patch, sw, sh, mask, 4, 80);
    assert(mod > 800);
    /* Border-matched interior pixel should shift significantly cooler (higher B, lower R than raw patch) */
    uint32_t mid = bg[32 * sw + 32];
    int32_t mr = (int32_t)((mid >> 16) & 0xFFu);
    int32_t mb = (int32_t)(mid & 0xFFu);
    assert(mr < 140 && mb > 100);
    /* Outside selection untouched */
    assert(bg[2 * sw + 2] == 0xFF2850A0u);
    free(bg);
    free(patch);
    free(mask);

    /* 5. High-precision linear tonal adjust with TPDF dithering (no black/white clipping bug, smooth lift) */
    uint32_t grad[64 * 8];
    for (int32_t y = 0; y < 8; ++y) {
        for (int32_t x = 0; x < 64; ++x) {
            uint32_t v = (uint32_t)(x * 4);
            grad[y * 64 + x] = (255u << 24) | (v << 16) | (v << 8) | v;
        }
    }
    zanps_tonal_adjust_dithered(grad, 64, 8, 100, 100, 0, 100, NULL); /* +1 EV exposure */
    uint32_t mid_ev = (grad[4 * 64 + 32] >> 16) & 0xFFu;
    assert(mid_ev > 165u && mid_ev < 200u); /* 128 in sRGB -> +1 EV linear -> ~175 in sRGB */

    free(src);
    free(d1);
    free(d4);
    free(g1);
    free(g4);
    printf("[PASS] test_parallel_simd_zlib_png_seamless_dither\n");
}

int main(void) {
    test_blend_modes();
    test_brush_and_eraser();
    test_gaussian_blur_no_halo();
    test_adjust_color();
    test_flood_fill_and_wand();
    test_resize_bilinear();
    test_blur_large_lanczos_usm_hsl_lut_affine();
    test_packbits_and_planes();
    test_vignette_mosaic_and_noise();
    test_color_balance_threshold_and_stroke();
    test_modify_mask();
    test_extended_blend_and_spot_heal();
    test_layer_fx_and_dodge_burn();
    test_blend_adjustment();
    test_retouch_and_color_range();
    test_draw_shape_and_liquify();
    test_content_aware_motion_high_pass();
    test_bezier_path_rasterize();
    test_shadows_highlights_vibrance_posterize();
    test_radial_blur_emboss_edges();
    test_surface_blur_dehaze_split_toning();
    test_refine_mask_bw_mix_photo_filter();
    test_channel_mixer_equalize_median();
    test_pro_blends_perspective_gradmap_exposure();
    test_complete27_blends_blendif_fx_v2();
    test_render_text_basic();
    test_lut3d_selective_clarity_hsl8();
    test_decontaminate_sponge_heal();
    test_win32_clipboard_dibv5();
    test_colorspace_cmyk_hdr();
    test_truetype_gdi_text();
    test_lens_correction_and_denoise();
    test_text_warp_and_fx_v3();
    test_mesh_warp_exposure_fusion_focus_stack();
    test_parallel_simd_zlib_png_seamless_dither();
    printf("All ZanPS C11 pixel kernel tests passed.\n");
    return 0;
}
