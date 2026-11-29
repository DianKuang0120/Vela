#pragma once

/*
 * A small, allocation-free framebuffer writer for early boot UI code.
 *
 * The caller owns the backing memory and supplies its address.  The module
 * never probes, maps, or allocates the framebuffer; render_address must
 * already be accessible by the current execution environment and mapped as
 * device/uncached memory or otherwise coherent with the display controller.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum vela_fb_format {
    /* One pixel per bit.  The first pixel in a byte is bit 0 or bit 7. */
    VELA_FB_FORMAT_MONO1_LSB = 1,
    VELA_FB_FORMAT_MONO1_MSB = 2,
    VELA_FB_FORMAT_GRAY8 = 3,
    VELA_FB_FORMAT_RGB565 = 4,
    VELA_FB_FORMAT_XRGB8888 = 5,
    VELA_FB_FORMAT_ARGB8888 = 6,
    VELA_FB_FORMAT_XBGR8888 = 7,
    VELA_FB_FORMAT_ABGR8888 = 8,
} vela_fb_format_t;

typedef enum vela_fb_status {
    VELA_FB_OK = 0,
    VELA_FB_ERR_INVALID_ARGUMENT = -1,
    VELA_FB_ERR_UNSUPPORTED_FORMAT = -2,
    VELA_FB_ERR_OVERFLOW = -3,
    VELA_FB_ERR_OUT_OF_BOUNDS = -4,
    VELA_FB_ERR_BUFFER_TOO_SMALL = -5,
} vela_fb_status_t;

typedef struct vela_framebuffer_config {
    /* Physical or virtual address of the first byte of the first row. */
    uintptr_t render_address;
    uint32_t width;
    uint32_t height;
    /* Bytes between two rows.  Zero selects the minimum stride. */
    uint32_t stride;
    /* Bits per pixel.  It must match the selected format. */
    uint32_t bpp;
    vela_fb_format_t format;
    /* Raw pixel values used by monochrome drawing primitives. */
    uint32_t foreground;
    uint32_t background;
    /* Optional bound for validation; zero means the mapping size is unknown. */
    size_t buffer_size;
} vela_framebuffer_config_t;

typedef struct vela_framebuffer {
    uintptr_t render_address;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t bpp;
    vela_fb_format_t format;
    uint32_t foreground;
    uint32_t background;
    size_t buffer_size;
    size_t frame_size;
} vela_framebuffer_t;

/* Return the required bits per pixel for a format, or zero if unsupported. */
uint32_t vela_fb_format_bpp(vela_fb_format_t format);

/* Configure a framebuffer without touching its backing memory. */
vela_fb_status_t vela_fb_init(
    vela_framebuffer_t *framebuffer,
    const vela_framebuffer_config_t *config);

/* Change the on/off colors used by the drawing helpers. */
vela_fb_status_t vela_fb_set_colors(
    vela_framebuffer_t *framebuffer,
    uint32_t foreground,
    uint32_t background);

/* Draw one logical pixel. Coordinates outside the target return OUT_OF_BOUNDS. */
vela_fb_status_t vela_fb_set_pixel(
    vela_framebuffer_t *framebuffer,
    int32_t x,
    int32_t y,
    bool on);

/* Clear the complete configured frame to the configured background color. */
vela_fb_status_t vela_fb_clear(vela_framebuffer_t *framebuffer);

/* Rectangle helpers clip to the framebuffer. Zero-sized rectangles are OK. */
vela_fb_status_t vela_fb_fill_rect(
    vela_framebuffer_t *framebuffer,
    int32_t x,
    int32_t y,
    uint32_t width,
    uint32_t height,
    bool on);

vela_fb_status_t vela_fb_draw_rect(
    vela_framebuffer_t *framebuffer,
    int32_t x,
    int32_t y,
    uint32_t width,
    uint32_t height,
    bool on);

vela_fb_status_t vela_fb_draw_hline(
    vela_framebuffer_t *framebuffer,
    int32_t x,
    int32_t y,
    uint32_t length,
    bool on);

vela_fb_status_t vela_fb_draw_vline(
    vela_framebuffer_t *framebuffer,
    int32_t x,
    int32_t y,
    uint32_t length,
    bool on);

vela_fb_status_t vela_fb_draw_line(
    vela_framebuffer_t *framebuffer,
    int32_t x0,
    int32_t y0,
    int32_t x1,
    int32_t y1,
    bool on);

/*
 * Copy a packed 1-bit image into the target.  source_stride is in bytes and
 * source_msb_first selects bit 7-first source packing.  The destination is
 * clipped, making this useful for glyphs and menu icons near an edge.
 */
vela_fb_status_t vela_fb_draw_mono_bitmap(
    vela_framebuffer_t *framebuffer,
    int32_t dst_x,
    int32_t dst_y,
    uint32_t width,
    uint32_t height,
    const uint8_t *source,
    uint32_t source_stride,
    bool source_msb_first,
    bool on,
    bool transparent_zero);

/*
 * Copy precomposited ARGB8888 pixels (little-endian B, G, R, A bytes), clipping
 * the target rectangle and preserving row padding. Strides are in bytes and
 * need not be aligned. The caller supplies at least (height-1)*stride+width*4
 * readable bytes; the source must not overlap the framebuffer.
 * ARGB keeps alpha; XRGB writes 0xff in its unused byte. Other formats ignore
 * alpha and convert RGB, using rounded BT.601 luma for gray and a >=128 luma
 * threshold for mono. Monochrome foreground/background colors do not apply.
 * Zero width or height is a successful no-op. Like the drawing helpers, this
 * leaves the display barrier to the caller's vela_fb_sync() after flushing.
 */
int vela_fb_blit_argb8888(
    vela_framebuffer_t *framebuffer,
    int32_t x,
    int32_t y,
    uint32_t width,
    uint32_t height,
    const uint32_t *source,
    size_t source_stride_bytes);

/* Make framebuffer writes visible before handing the surface to a display. */
void vela_fb_sync(void);
