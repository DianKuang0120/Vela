/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <menu.h>
#include <string.h>

/* Tiny purpose-built 5x7 glyphs; no font decompression or scratch reservation. */
static const struct { char letter; uint8_t rows[7]; } glyphs[] = {
    {'A', {14,17,17,31,17,17,17}}, {'B', {30,17,17,30,17,17,30}},
    {'C', {14,17,16,16,16,17,14}}, {'D', {30,17,17,17,17,17,30}},
    {'E', {31,16,16,30,16,16,31}}, {'F', {31,16,16,30,16,16,16}},
    {'H', {17,17,17,31,17,17,17}},
    {'I', {31,4,4,4,4,4,31}}, {'K', {17,18,20,24,20,18,17}},
    {'L', {16,16,16,16,16,16,31}}, {'M', {17,27,21,21,17,17,17}},
    {'N', {17,25,21,19,17,17,17}}, {'O', {14,17,17,17,17,17,14}},
    {'P', {30,17,17,30,16,16,16}}, {'R', {30,17,17,30,20,18,17}},
    {'S', {15,16,16,14,1,1,30}}, {'T', {31,4,4,4,4,4,4}},
    {'U', {17,17,17,17,17,17,14}}, {'V', {17,17,17,17,17,10,4}},
    {'W', {17,17,17,21,21,21,10}},
    {'X', {17,17,10,4,10,17,17}},
    {'0', {14,17,19,21,25,17,14}}, {'1', {4,12,4,4,4,4,14}},
    {'2', {14,17,1,2,4,8,31}}, {'3', {31,2,4,2,1,17,14}},
    {'4', {2,6,10,18,31,2,2}}, {'5', {31,16,16,30,1,17,14}},
    {'6', {14,16,16,30,17,17,14}}, {'7', {31,1,2,4,8,8,8}},
    {'8', {14,17,17,14,17,17,14}}, {'9', {14,17,17,15,1,1,14}},
    {':', {0,4,4,0,4,4,0}},
    {'-', {0,0,0,31,0,0,0}},
    {'(', {2,4,8,8,8,4,2}},
    {')', {8,4,2,2,2,4,8}},
    {'%', {17,18,4,8,17,0,0}},
};
void vela_text(vela_framebuffer_t *fb, const char *label,
                      int32_t x, int32_t y, uint32_t scale)
{
    if (!fb || !label || !scale) return;
    (void)vela_fb_set_colors(fb, fb->bpp == 16 ? 0xffff : 0xffffffff, 0);
    for (; *label; ++label, x += (int32_t)(6 * scale)) {
        if (*label == ' ') continue;
        for (size_t i = 0; i < sizeof(glyphs) / sizeof(glyphs[0]); ++i) {
            if (glyphs[i].letter != *label) continue;
            for (unsigned row = 0; row < 7; ++row)
                for (unsigned col = 0; col < 5; ++col)
                    if (glyphs[i].rows[row] & (1U << (4 - col)))
                        (void)vela_fb_fill_rect(fb, x + (int32_t)(col * scale),
                            y + (int32_t)(row * scale), scale, scale, true);
        }
    }
}
