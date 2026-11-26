#include <assert.h>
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

int main(void) {
    test_blend_modes();
    test_brush_and_eraser();
    test_gaussian_blur_no_halo();
    test_adjust_color();
    test_flood_fill_and_wand();
    test_resize_bilinear();
    printf("All ZanPS C11 pixel kernel tests passed.\n");
    return 0;
}
