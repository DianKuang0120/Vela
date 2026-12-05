/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <menu.h>
#include <arm64/boot.h>
#include <mmu.h>
#include <manifest.h>
#include <manifest_view.h>
#include <icons.h>
#include <string.h>
#include <qcom_keys.h>
#include <qcom_keys_fdt.h>
#include <psci.h>
#if defined(VELA_MANIFEST_PROBE) && VELA_MANIFEST_PROBE
#include <qcom_dt.h>
#include <pmic_key.h>
#include <battery.h>
#include <rtc.h>
#endif

extern unsigned char __image_start_address__[], __image_end_address__[];
static void clean_framebuffer(uintptr_t base, size_t size)
{
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    size_t line = (size_t)4U << ((ctr >> 16) & 0xfU);
    uintptr_t start = base & ~(uintptr_t)(line - 1U);
    uintptr_t end = base + size;
    for (uintptr_t address = start; address < end; address += line)
        __asm__ volatile("dc civac, %0" : : "r"(address) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

static uint32_t vela_native_color(const vela_framebuffer_t *fb, uint32_t argb)
{
    if (fb->bpp == 16) {
        uint32_t r = (argb >> 16) & 0xff, g = (argb >> 8) & 0xff;
        uint32_t b = argb & 0xff;
        return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
    }
    return argb;
}

/* Wide-store solid fill.  With the MMU on and the framebuffer mapped Normal
 * NC this is buffered, so a full 1264x2780 frame is milliseconds instead of
 * the multi-second per-pixel Device-nGnRnE path with the MMU off. */
static void fast_fill(vela_framebuffer_t *fb, uint32_t argb)
{
    if (!fb || !fb->width || !fb->height) return;
    uint32_t native = vela_native_color(fb, argb);
    if (fb->bpp == 32) {
        uint64_t pair = ((uint64_t)native << 32) | native;
        for (uint32_t y = 0; y < fb->height; ++y) {
            uint64_t *row = (uint64_t *)(uintptr_t)(fb->render_address +
                                                    (size_t)y * fb->stride);
            uint32_t pairs = fb->width / 2;
            for (uint32_t i = 0; i < pairs; ++i) row[i] = pair;
            if (fb->width & 1) ((uint32_t *)row)[fb->width - 1] = native;
        }
    } else if (fb->bpp == 16) {
        uint32_t pair = native | (native << 16);
        for (uint32_t y = 0; y < fb->height; ++y) {
            uint32_t *row = (uint32_t *)(uintptr_t)(fb->render_address +
                                                    (size_t)y * fb->stride);
            uint32_t pairs = fb->width / 2;
            for (uint32_t i = 0; i < pairs; ++i) row[i] = pair;
            if (fb->width & 1) ((uint16_t *)row)[fb->width - 1] = (uint16_t)native;
        }
    } else {
        (void)vela_fb_set_colors(fb, native, native);
        (void)vela_fb_clear(fb);
    }
}

/* Fill the whole splash reservation (not just the scanout rectangle) with a
 * solid colour so ABL's boot logo, stale scanout bytes and the old white
 * validation marker cannot show around the menu. */
static uintptr_t vela_splash_save;
static size_t vela_splash_save_size;

static void fill_splash(const struct vela_display *display,
                        const vela_framebuffer_t *fb, uint32_t argb)
{
    if (!display || !fb || !fb->stride || !fb->height) return;
    vela_framebuffer_t background = *fb;
    uint64_t rows = fb->height;
    if (vela_splash_save_size) {
        uintptr_t end = fb->render_address + (size_t)rows * fb->stride;
        if (end > vela_splash_save) {
            size_t available = vela_splash_save > fb->render_address ?
                vela_splash_save - fb->render_address : 0;
            rows = available / fb->stride;
        }
    }
    if (!rows || rows > UINT32_MAX) return;
    /* Clear only the scanned pixel plane.  Leaving the rest of the splash
     * reservation alone preserves the UBWC metadata plane and the saved ABL
     * frame used by the Android handoff. */
    background.render_address = fb->render_address;
    background.height = (uint32_t)rows;
    background.frame_size = (size_t)background.stride * background.height;
    background.buffer_size = background.frame_size;
    fast_fill(&background, argb);
    clean_framebuffer(background.render_address, background.frame_size);
}

/* Preserve the ABL splash frame before the menu overwrites it.  The copy
 * lives at the tail of the splash reservation, which is not scanned. */
static void vela_splash_save_frame(const struct vela_display *display,
                                    const struct vela_surface *surface)
{
    vela_splash_save = 0;
    vela_splash_save_size = 0;
    if (!display || !surface || !display->splash.size) return;

    size_t size = surface->framebuffer.buffer_size;
    uintptr_t source = surface->framebuffer.render_address;
    if (!size || !source || size > display->splash.size / 2) return;

    uintptr_t scratch = (display->splash.base + display->splash.size - size) &
                        ~(uintptr_t)15;
    if (scratch < source + size) return;

    volatile uint64_t *dst = (volatile uint64_t *)scratch;
    const volatile uint64_t *src = (const volatile uint64_t *)source;
    size_t words = size / sizeof(uint64_t);
    for (size_t i = 0; i < words; ++i) dst[i] = src[i];
    size_t tail = size & (sizeof(uint64_t) - 1U);
    if (tail) {
        const volatile uint8_t *s =
            (const volatile uint8_t *)(source + words * sizeof(uint64_t));
        volatile uint8_t *d =
            (volatile uint8_t *)(scratch + words * sizeof(uint64_t));
        for (size_t i = 0; i < tail; ++i) d[i] = s[i];
    }
    __asm__ volatile("dsb sy" ::: "memory");
    vela_splash_save = scratch;
    vela_splash_save_size = size;
}

static void vela_delay_ms(uint32_t ms);

static int vela_splash_restore(const struct vela_display *display,
                                const struct vela_io *io,
                                const struct vela_surface *surface)
{
    if (!vela_splash_save || !vela_splash_save_size || !surface) return 0;

    /* Fade the linear menu to black first.  The saved ABL frame may be UBWC,
     * so it cannot be blended as linear pixels; fading out and then
     * restoring the original fetch format avoids showing compressed data. */
    vela_framebuffer_t menu_fb;
    if (surface->framebuffer.render_address &&
        surface->framebuffer.bpp == 32 &&
        vela_fb_init(&menu_fb, &surface->framebuffer) == 0) {
        for (uint32_t step = 1; step <= 3; ++step) {
            uint32_t factor = 255U * (3U - step) / 3U;
            for (uint32_t y = 0; y < menu_fb.height; ++y) {
                uint32_t *row = (uint32_t *)(uintptr_t)(
                    menu_fb.render_address + (size_t)y * menu_fb.stride);
                for (uint32_t x = 0; x < menu_fb.width; ++x) {
                    uint32_t pixel = row[x];
                    uint32_t r = ((pixel >> 16) & 0xffU) * factor / 255U;
                    uint32_t g = ((pixel >> 8) & 0xffU) * factor / 255U;
                    uint32_t b = (pixel & 0xffU) * factor / 255U;
                    row[x] = 0xff000000U | (r << 16) | (g << 8) | b;
                }
            }
            clean_framebuffer(menu_fb.render_address, menu_fb.frame_size);
            vela_fb_sync();
            (void)vela_display_present(display, io, surface);
        }
    }

    uintptr_t dest = surface->framebuffer.render_address;
    size_t size = vela_splash_save_size;
    volatile uint64_t *dst = (volatile uint64_t *)dest;
    const volatile uint64_t *src =
        (const volatile uint64_t *)vela_splash_save;
    size_t words = size / sizeof(uint64_t);
    for (size_t i = 0; i < words; ++i) dst[i] = src[i];
    size_t tail = size & (sizeof(uint64_t) - 1U);
    if (tail) {
        const volatile uint8_t *s =
            (const volatile uint8_t *)(vela_splash_save +
                                       words * sizeof(uint64_t));
        volatile uint8_t *d =
            (volatile uint8_t *)(dest + words * sizeof(uint64_t));
        for (size_t i = 0; i < tail; ++i) d[i] = s[i];
    }
    if (surface->have_sspp_state && surface->sspp && io && io->write32) {
        io->write32(io->context, surface->sspp + 0x30, surface->sspp_format);
        io->write32(io->context, surface->sspp + 0x38, surface->sspp_op);
        io->write32(io->context, surface->sspp + 0x44,
                    surface->sspp_multirect);
        if (surface->has_second && surface->sspp2) {
            io->write32(io->context, surface->sspp2 + 0x30,
                        surface->sspp2_format);
            io->write32(io->context, surface->sspp2 + 0x38,
                        surface->sspp2_op);
            io->write32(io->context, surface->sspp2 + 0x44,
                        surface->sspp2_multirect);
        }
        __asm__ volatile("dsb sy" ::: "memory");
    }
    clean_framebuffer(dest, size);
    vela_fb_sync();
    return vela_display_present(display, io, surface);
}

/* Fill the live, already-linear scanout buffer with a solid ARGB colour and
 * latch it through the same CTL_FLUSH/START path as the final menu frame. */
static int show_solid(const struct vela_display *display,
                      const struct vela_io *io,
                      const struct vela_surface *surface,
                      vela_framebuffer_t *fb, uint32_t argb)
{
    fast_fill(fb, argb);
    if (surface && surface->has_second && !surface->second_combined &&
        surface->framebuffer2.render_address) {
        vela_framebuffer_t fb2;
        if (!vela_fb_init(&fb2, &surface->framebuffer2)) {
            fast_fill(&fb2, argb);
            clean_framebuffer(fb2.render_address, fb2.frame_size);
        }
    }
    clean_framebuffer(fb->render_address, fb->frame_size);
    vela_fb_sync();
    return vela_display_present(display, io, surface);
}

/* Short observational delay so each colour block is actually visible before
 * the next stage overwrites it.  The generic counter is running from ABL. */
static void vela_delay_us(uint64_t us)
{
    uint64_t frequency, start, now;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(start));
    uint64_t ticks = frequency * us / 1000000U;
    do {
        __asm__ volatile("mrs %0, cntpct_el0" : "=r"(now));
    } while (now - start < ticks);
}

static void vela_delay_ms(uint32_t ms)
{
    vela_delay_us((uint64_t)ms * 1000U);
}

static uint64_t vela_now_ms(void)
{
    uint64_t frequency, now;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(now));
    return frequency ? now * 1000U / frequency : 0;
}

/* Strong override of CrDK's weak key-stack stall hook; avoids pulling the
 * timer/GIC driver into the shim. */
void vela_qcom_spmi_delay_us(uint32_t us)
{
    vela_delay_us(us);
}

#if defined(VELA_MANIFEST_PROBE) && VELA_MANIFEST_PROBE
struct vela_entry {
    uint64_t offset, size, load_address;
    uint32_t type, flags, entry_offset;
    char name[32];
};

struct vela_manifest {
    struct vela_entry entries[MANIFEST_MAX_ENTRIES];
    uint32_t count, default_entry, timeout_ms;
};

static QcomKeys vela_keys;
static bool vela_keys_ready;
static bool vela_pmic_ready;
static bool vela_battery_valid;
static uint32_t vela_battery_mv;
static uint32_t vela_battery_pct;
static bool vela_clock_valid;
static uint32_t vela_clock_seconds;
static uint64_t vela_clock_base_ms;
static uint64_t vela_rtc_offset_ms;
static int32_t vela_clock_utc_offset = 8 * 3600;
static int32_t vela_battery_mv_offset;
static uint64_t vela_menu_deadline;
static uint32_t vela_menu_total_ms;
static bool vela_menu_timeout_cancelled;

static void menu_rect(vela_framebuffer_t *fb, int32_t x, int32_t y,
                      uint32_t width, uint32_t height, uint32_t argb)
{
    uint32_t native = vela_native_color(fb, argb);
    (void)vela_fb_set_colors(fb, native, native);
    (void)vela_fb_fill_rect(fb, x, y, width, height, true);
}

static void menu_text_center(vela_framebuffer_t *fb, const char *text,
                             int32_t y, uint32_t scale)
{
    int32_t width = (int32_t)(strlen(text) * 6 * scale);
    int32_t x = (int32_t)((fb->width - (uint32_t)width) / 2);
    if (x < 0) x = 0;
    vela_text(fb, text, x, y, scale);
}

/* Settings and two built-in power actions follow the selectable entries. */
#define PROBE_MENU_BUILTINS 3U

static uint32_t vela_menu_selectable(const struct vela_manifest *menu)
{
    return menu->count ? menu->count - 1 + PROBE_MENU_BUILTINS : 0;
}

static const char *vela_menu_label(const struct vela_manifest *menu,
                                    uint32_t index)
{
    uint32_t manifest_items = menu->count ? menu->count - 1 : 0;
    if (index < manifest_items) return menu->entries[index].name;
    if (index == manifest_items) return "SETTINGS";
    if (index == manifest_items + 1) return "REBOOT";
    return "POWER OFF";
}

struct vela_menu_geo {
    uint32_t scale;
    int32_t line;
    int32_t step;
    int32_t box_x;
    int32_t item_y0;
    int32_t count_y;
    int32_t icon_x;
    int32_t text_x;
    uint32_t box_w;
    uint32_t icon_col_w;
    uint32_t count_scale;
};

static void vela_menu_geo_init(const vela_framebuffer_t *fb,
                                struct vela_menu_geo *g)
{
    uint32_t scale = fb->width / 280;
    if (!scale) scale = 1;
    g->scale = scale;
    g->line = (int32_t)(18 * scale);
    g->step = g->line + (int32_t)(8 * scale);
    g->box_x = (int32_t)(fb->width / 8);
    g->box_w = fb->width - 2 * (uint32_t)g->box_x;
    g->item_y0 = (int32_t)(fb->height * 5 / 16);
    g->count_y = (int32_t)(fb->height * 11 / 16);
    g->count_scale = scale * 2U;
    g->icon_x = g->box_x + 4 * (int32_t)scale;
    g->icon_col_w = 24U * scale;
    g->text_x = g->icon_x + (int32_t)g->icon_col_w + 4 * (int32_t)scale;
}

static int32_t vela_menu_item_y(const struct vela_menu_geo *g, uint32_t index)
{
    return g->item_y0 + (int32_t)index * g->step;
}

static uint32_t vela_menu_seconds_left(void)
{
    if (!vela_menu_deadline) return 0;
    uint64_t now = vela_now_ms();
    if (now >= vela_menu_deadline) return 0;
    uint64_t left = vela_menu_deadline - now;
    uint32_t seconds = (uint32_t)((left + 999U) / 1000U);
    return seconds > 99U ? 99U : seconds;
}

static bool vela_name_has_prefix(const char *name, const char *prefix)
{
    while (*prefix) {
        if (*name++ != *prefix++) return false;
    }
    return true;
}

static const vela_icon_t *vela_menu_icon_for(
    const struct vela_manifest *menu, uint32_t index)
{
    uint32_t manifest_items = menu->count ? menu->count - 1 : 0;
    if (index < manifest_items) {
        const char *name = menu->entries[index].name;
        if (vela_name_has_prefix(name, "ANDROID"))
            return &vela_icon_android;
        if (vela_name_has_prefix(name, "UEFI"))
            return &vela_icon_uefi;
        return NULL;
    }
    if (index == manifest_items) return &vela_icon_settings;
    if (index == manifest_items + 1) return &vela_icon_reboot;
    if (index == manifest_items + 2) return &vela_icon_power;
    return NULL;
}

static uint32_t vela_fb_read32(const vela_framebuffer_t *fb,
                                uint32_t x, uint32_t y)
{
    const uint32_t *pixel = (const uint32_t *)(uintptr_t)(
        fb->render_address + (size_t)y * fb->stride +
        (size_t)x * sizeof(uint32_t));
    return *pixel;
}

static void vela_fb_write32(vela_framebuffer_t *fb,
                             uint32_t x, uint32_t y, uint32_t value)
{
    uint32_t *pixel = (uint32_t *)(uintptr_t)(
        fb->render_address + (size_t)y * fb->stride +
        (size_t)x * sizeof(uint32_t));
    *pixel = value;
}

/* Draw an ARGB icon at its configured menu scale. Icons are alpha-blended so
 * they remain clear on both the dark row and the blue highlight. */
static void vela_menu_draw_icon(vela_framebuffer_t *fb,
                                 const struct vela_manifest *menu,
                                 const struct vela_menu_geo *g,
                                 uint32_t index, int32_t item_y)
{
    const vela_icon_t *icon = vela_menu_icon_for(menu, index);
    if (!icon || !icon->pixels || fb->bpp != 32 || !icon->height) return;

    uint32_t units = icon->menu_scale ? icon->menu_scale : 12U;
    int32_t target_h = (int32_t)(units * g->scale);
    if (target_h > (int32_t)g->line) target_h = (int32_t)g->line;
    int32_t target_w = (int32_t)((uint64_t)icon->width *
                                 (uint32_t)target_h / icon->height);
    if (target_h <= 0 || target_w <= 0) return;

    int32_t x0 = g->icon_x + ((int32_t)g->icon_col_w - target_w) / 2;
    int32_t row_top = item_y - 5 * (int32_t)g->scale;
    int32_t y0 = row_top + ((int32_t)g->line - target_h) / 2;
    for (int32_t row = 0; row < target_h; ++row) {
        uint32_t src_y = (uint32_t)row * icon->height / (uint32_t)target_h;
        int32_t py = y0 + row;
        if (py < 0 || (uint32_t)py >= fb->height) continue;
        for (int32_t col = 0; col < target_w; ++col) {
            int32_t px = x0 + col;
            if (px < 0 || (uint32_t)px >= fb->width) continue;
            uint32_t src_x = (uint32_t)col * icon->width / (uint32_t)target_w;
            uint32_t src = icon->pixels[src_y * icon->width + src_x];
            uint32_t alpha = src >> 24;
            if (!alpha) continue;
            if (alpha == 0xffU) {
                vela_fb_write32(fb, (uint32_t)px, (uint32_t)py,
                                 src | 0xff000000U);
                continue;
            }
            uint32_t dst = vela_fb_read32(fb, (uint32_t)px, (uint32_t)py);
            uint32_t inv = 255U - alpha;
            uint32_t r = (((src >> 16) & 0xffU) * alpha +
                          ((dst >> 16) & 0xffU) * inv) / 255U;
            uint32_t green = (((src >> 8) & 0xffU) * alpha +
                              ((dst >> 8) & 0xffU) * inv) / 255U;
            uint32_t blue = ((src & 0xffU) * alpha +
                             (dst & 0xffU) * inv) / 255U;
            vela_fb_write32(fb, (uint32_t)px, (uint32_t)py,
                             0xff000000U | (r << 16) | (green << 8) | blue);
        }
    }
}

static void vela_menu_draw_item(vela_framebuffer_t *fb,
                                 const struct vela_manifest *menu,
                                 const struct vela_menu_geo *g,
                                 uint32_t index, bool selected,
                                 bool repaint_background)
{
    int32_t y = vela_menu_item_y(g, index);
    int32_t top = y - 5 * (int32_t)g->scale;
    if (selected)
        menu_rect(fb, g->box_x, top, g->box_w, (uint32_t)g->line,
                  0xff1f6feb);
    else if (repaint_background)
        menu_rect(fb, g->box_x, top, g->box_w, (uint32_t)g->line,
                  0xff0d1117);
    vela_menu_draw_icon(fb, menu, g, index, y);
    vela_text(fb, vela_menu_label(menu, index), g->text_x, y,
                     g->scale);
}

static void vela_menu_countdown_geometry(const vela_framebuffer_t *fb,
                                          const struct vela_menu_geo *g,
                                          int32_t *x, int32_t *y,
                                          uint32_t *w, uint32_t *h)
{
    uint32_t clear_w = 5U * 6U * g->count_scale;
    uint32_t clear_h = 7U * g->count_scale;
    *x = (int32_t)((fb->width - clear_w) / 2U);
    *y = g->count_y;
    *w = clear_w;
    *h = clear_h;
}

static void vela_menu_draw_countdown(vela_framebuffer_t *fb,
                                      const struct vela_menu_geo *g,
                                      uint32_t seconds)
{
    int32_t x, y;
    uint32_t w, h;
    vela_menu_countdown_geometry(fb, g, &x, &y, &w, &h);
    menu_rect(fb, x, y, w, h, 0xff0d1117);
    if (vela_menu_timeout_cancelled) {
        int32_t hint_y = y +
            (int32_t)((7U * g->count_scale - 7U * g->scale) / 2U);
        menu_text_center(fb, "PRESS POWER", hint_y, g->scale);
        return;
    }
    if (!seconds) return;

    char text[4];
    unsigned n = 0;
    if (seconds > 99U) seconds = 99U;
    if (seconds >= 10U) text[n++] = (char)('0' + seconds / 10U);
    text[n++] = (char)('0' + seconds % 10U);
    text[n++] = 'S';
    text[n] = '\0';

    int32_t text_w = (int32_t)(n * 6U * g->count_scale);
    int32_t text_x = (int32_t)((fb->width - (uint32_t)text_w) / 2U);
    vela_text(fb, text, text_x, y, g->count_scale);
}

static void vela_read_clock_config(uint64_t linux_base,
                                    uint64_t manifest_address,
                                    uint64_t manifest_size)
{
    if (!linux_base || !manifest_address || !manifest_size) return;
    uint64_t image_size = *(const uint64_t *)(uintptr_t)(linux_base + 0x10);
    uint64_t end = manifest_address + manifest_size;
    if (end < manifest_address || end + 16U > linux_base + image_size) return;

    const uint8_t *tail = (const uint8_t *)(uintptr_t)end;
    uint64_t offset = 0;
    int32_t timezone = 0;
    int32_t battery_offset = 0;
    memcpy(&offset, tail, sizeof(offset));
    memcpy(&timezone, tail + 8, sizeof(timezone));
    memcpy(&battery_offset, tail + 12, sizeof(battery_offset));
    if (!offset || offset > (1ULL << 46) ||
        timezone < -86400 || timezone > 86400 ||
        battery_offset < -2000 || battery_offset > 2000)
        return;
    vela_rtc_offset_ms = offset;
    vela_clock_utc_offset = timezone;
    vela_battery_mv_offset = battery_offset;
}

static void vela_clock_draw(vela_framebuffer_t *fb)
{
    if (!vela_clock_valid || !fb || !fb->width || !fb->height) return;
    uint32_t scale = fb->width / 280;
    if (!scale) scale = 1;

    uint64_t elapsed = (vela_now_ms() - vela_clock_base_ms) / 1000U;
    int64_t local = (int64_t)vela_clock_seconds + (int64_t)elapsed +
                    vela_clock_utc_offset;
    if (local < 0) return;
    uint32_t day = (uint32_t)(local % 86400);
    char text[6];
    text[0] = (char)('0' + (day / 3600) / 10);
    text[1] = (char)('0' + (day / 3600) % 10);
    text[2] = ':';
    text[3] = (char)('0' + ((day / 60) % 60) / 10);
    text[4] = (char)('0' + ((day / 60) % 60) % 10);
    text[5] = '\0';

    int32_t margin = (int32_t)(fb->width / 16);
    int32_t y = (int32_t)(fb->height / 16);
    vela_text(fb, text, margin, y, scale);
}

static void vela_battery_draw(vela_framebuffer_t *fb)
{
    if (!vela_battery_valid || !fb || !fb->width || !fb->height) return;

    uint32_t scale = fb->width / 280;
    if (!scale) scale = 1;
    int32_t icon_w = (int32_t)(14 * scale);
    int32_t icon_h = (int32_t)(7 * scale);
    int32_t nub_w = (int32_t)(2 * scale);
    int32_t nub_h = (int32_t)(3 * scale);
    uint32_t pct = vela_battery_pct > 100 ? 100 : vela_battery_pct;

    char text[5];
    unsigned n = 0;
    if (pct >= 100) {
        text[n++] = '1'; text[n++] = '0'; text[n++] = '0';
    } else {
        if (pct >= 10) text[n++] = (char)('0' + pct / 10);
        text[n++] = (char)('0' + pct % 10);
    }
    text[n++] = '%';
    text[n] = '\0';

    int32_t text_w = (int32_t)(n * 6U * scale);
    int32_t margin = (int32_t)(fb->width / 16);
    int32_t x = (int32_t)fb->width - margin - icon_w - nub_w -
                3 * (int32_t)scale - text_w;
    int32_t y = (int32_t)(fb->height / 16);

    uint32_t white = vela_native_color(fb, 0xffffffff);
    (void)vela_fb_set_colors(fb, white, white);
    (void)vela_fb_draw_rect(fb, x, y, (uint32_t)icon_w,
                             (uint32_t)icon_h, true);
    (void)vela_fb_fill_rect(fb, x + icon_w,
                             y + icon_h / 2 - nub_h / 2,
                             (uint32_t)nub_w, (uint32_t)nub_h, true);

    uint32_t inner_w = (uint32_t)(icon_w - 2 * (int32_t)scale);
    uint32_t fill_w = inner_w * pct / 100U;
    if (fill_w)
        menu_rect(fb, x + (int32_t)scale, y + (int32_t)scale, fill_w,
                  (uint32_t)(icon_h - 2 * (int32_t)scale),
                  pct <= 20U ? 0xffff5555U : 0xff3ddc84U);
    vela_text(fb, text, x + icon_w + nub_w + 3 * (int32_t)scale,
                     y, scale);
}

static void vela_menu_draw(vela_framebuffer_t *fb,
                            const struct vela_manifest *menu, uint32_t selected)
{
    if (!fb || !fb->width || !fb->height) return;
    struct vela_menu_geo g;
    vela_menu_geo_init(fb, &g);

    fast_fill(fb, 0xff0d1117);
    /* Top accent bar and a framed panel. */
    menu_rect(fb, 0, 0, fb->width, 6 * g.scale, 0xff1f6feb);
    int32_t margin = (int32_t)(fb->width / 16);
    int32_t panel_y = (int32_t)(fb->height / 8);
    int32_t panel_h = (int32_t)(fb->height * 3 / 4);
    (void)vela_fb_set_colors(fb, vela_native_color(fb, 0xff30363d),
                              vela_native_color(fb, 0xff30363d));
    (void)vela_fb_draw_rect(fb, margin, panel_y,
                             fb->width - 2 * margin, panel_h, true);

    menu_text_center(fb, "VELAC MULTIBOOT",
                     (int32_t)(fb->height / 7), g.scale);
    menu_rect(fb, (int32_t)(fb->width / 3),
              (int32_t)(fb->height / 7 + 10 * g.scale),
              fb->width / 3, 2 * g.scale, 0xff1f6feb);

    uint32_t selectable = vela_menu_selectable(menu);
    for (uint32_t i = 0; i < selectable; ++i)
        vela_menu_draw_item(fb, menu, &g, i, i == selected, false);

    /* Numeric seconds countdown; updates once per second. */
    if (vela_menu_total_ms && vela_menu_deadline)
        vela_menu_draw_countdown(fb, &g, vela_menu_seconds_left());

    vela_clock_draw(fb);
    vela_battery_draw(fb);

#if defined(VELA_KEYS) && VELA_KEYS
    if (!vela_keys_ready) {
        /* Visible fallback if the live DT or SPMI transport is rejected. */
        menu_text_center(fb, "KEYS UNAVAILABLE",
                         (int32_t)(fb->height * 3 / 4), g.scale);
        menu_text_center(fb, "AUTO BOOT",
                         (int32_t)(fb->height * 5 / 6), g.scale);
    } else {
        menu_text_center(fb, "VOL UP DOWN  SELECT",
                         (int32_t)(fb->height * 3 / 4), g.scale);
        menu_text_center(fb, "POWER  BOOT",
                         (int32_t)(fb->height * 5 / 6), g.scale);
    }
#else
    menu_text_center(fb, "AUTO BOOT",
                     (int32_t)(fb->height * 4 / 5), g.scale);
#endif
}

static int menu_present(const struct vela_display *display,
                        const struct vela_io *io,
                        const struct vela_surface *surface,
                        vela_framebuffer_t *fb, vela_framebuffer_t *fb2,
                        bool has_second, const struct vela_manifest *menu,
                        uint32_t selected)
{
    vela_menu_draw(fb, menu, selected);
    if (has_second && fb2) vela_menu_draw(fb2, menu, selected);
    clean_framebuffer((uintptr_t)surface->framebuffer.render_address,
                      surface->framebuffer.buffer_size);
    if (has_second && fb2)
        clean_framebuffer((uintptr_t)surface->framebuffer2.render_address,
                          surface->framebuffer2.buffer_size);
    vela_fb_sync();
    return vela_display_present(display, io, surface);
}

static size_t vela_settings_append(char *buffer, size_t capacity,
                                   size_t length, const char *text)
{
    while (*text && length + 1 < capacity)
        buffer[length++] = *text++;
    if (capacity) buffer[length] = '\0';
    return length;
}

static size_t vela_settings_append_u32(char *buffer, size_t capacity,
                                       size_t length, uint32_t value)
{
    char digits[10];
    size_t count = 0;
    do {
        digits[count++] = (char)('0' + value % 10U);
        value /= 10U;
    } while (value && count < sizeof(digits));
    while (count && length + 1 < capacity)
        buffer[length++] = digits[--count];
    if (capacity) buffer[length] = '\0';
    return length;
}

static void vela_settings_device_tree_model(const void *fdt,
                                             char *buffer, size_t capacity)
{
    if (!capacity) return;
    const char *model = fdt ? dt_string(fdt, 0, "model") : NULL;
    size_t length = 0;
    bool previous_space = true;
    if (model) {
        while (*model && length + 1 < capacity) {
            unsigned char c = (unsigned char)*model++;
            if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
            bool valid = (c >= 'A' && c <= 'Z') ||
                         (c >= '0' && c <= '9') || c == '-' || c == '/';
            if (!valid) {
                if (previous_space) continue;
                c = ' ';
                previous_space = true;
            } else {
                previous_space = false;
            }
            buffer[length++] = (char)c;
        }
    }
    while (length && buffer[length - 1] == ' ') --length;
    if (!length) {
        const char *fallback = "UNKNOWN";
        length = 0;
        while (fallback[length] && length + 1 < capacity) {
            buffer[length] = fallback[length];
            ++length;
        }
    }
    buffer[length] = '\0';
}

static void vela_settings_timeout_text(uint32_t timeout_ms, char *buffer,
                                       size_t capacity)
{
    if (!timeout_ms) {
        (void)vela_settings_append(buffer, capacity, 0, "OFF");
        return;
    }
    if (timeout_ms == 3000U || timeout_ms == 5000U ||
        timeout_ms == 10000U) {
        size_t length = vela_settings_append_u32(
            buffer, capacity, 0, timeout_ms / 1000U);
        (void)vela_settings_append(buffer, capacity, length, " SEC");
        return;
    }
    size_t length = vela_settings_append_u32(buffer, capacity, 0, timeout_ms);
    (void)vela_settings_append(buffer, capacity, length, " MS");
}

static uint32_t vela_settings_next_timeout(uint32_t timeout_ms)
{
    if (!timeout_ms) return 3000U;
    if (timeout_ms == 3000U) return 5000U;
    if (timeout_ms == 5000U) return 10000U;
    if (timeout_ms == 10000U) return 0;
    return 3000U;
}

static uint32_t vela_settings_next_default(const struct vela_manifest *menu)
{
    uint32_t count = menu && menu->count ? menu->count - 1U : 0U;
    if (!count) return 0;
    for (uint32_t offset = 1; offset <= count; ++offset) {
        uint32_t index = (menu->default_entry + offset) % count;
        if (menu->entries[index].flags & MF_ENTRY_FLAG_EXECUTABLE)
            return index;
    }
    return menu->default_entry;
}

static void vela_settings_draw_row(vela_framebuffer_t *fb,
                                    const char *label, const char *value,
                                    int32_t y, uint32_t scale,
                                    bool selected)
{
    uint32_t label_scale = scale >= 2U ? scale / 2U : 1U;
    uint32_t value_scale = scale >= 2U ? (scale * 3U) / 4U : 1U;
    int32_t left = (int32_t)(fb->width / 12U + 6U * scale);
    if (selected)
        menu_rect(fb, (int32_t)(fb->width / 12U),
                  y - (int32_t)(4U * scale),
                  fb->width - fb->width / 6U,
                  24U * scale, 0xff1f6febU);
    vela_text(fb, label, left, y, label_scale);
    vela_text(fb, value, left, y + (int32_t)(10U * scale),
              value_scale);
    menu_rect(fb, left, y + (int32_t)(19U * scale),
              fb->width - 2U * (uint32_t)left, 2U,
              0xff30363dU);
}

static void vela_settings_draw(vela_framebuffer_t *fb, const void *fdt,
                                const struct vela_manifest *menu,
                                uint32_t selected, uint32_t timeout_ms)
{
    if (!fb || !fb->width || !fb->height) return;
    uint32_t scale = fb->width / 280U;
    if (!scale) scale = 1;
    fast_fill(fb, 0xff0d1117U);
    menu_rect(fb, 0, 0, fb->width, 6U * scale, 0xff1f6febU);
    int32_t margin = (int32_t)(fb->width / 12U);
    int32_t panel_y = (int32_t)(fb->height / 8U);
    int32_t panel_h = (int32_t)(fb->height * 3U / 4U);
    (void)vela_fb_set_colors(fb, vela_native_color(fb, 0xff30363dU),
                              vela_native_color(fb, 0xff30363dU));
    (void)vela_fb_draw_rect(fb, margin, panel_y,
                             fb->width - 2U * (uint32_t)margin,
                             (uint32_t)panel_h, true);

    menu_text_center(fb, "SETTINGS", (int32_t)(fb->height / 12U), scale);
    menu_text_center(fb, "DEVICE INFORMATION",
                     (int32_t)(fb->height / 7U),
                     scale >= 2U ? scale / 2U : 1U);

    char model[64];
    char display[40];
    char battery[40];
    char entries[32];
    char timeout[24];
    vela_settings_device_tree_model(fdt, model, sizeof(model));
    vela_settings_timeout_text(timeout_ms, timeout, sizeof(timeout));

    size_t n = 0;
    n = vela_settings_append_u32(display, sizeof(display), n, fb->width);
    n = vela_settings_append(display, sizeof(display), n, " X ");
    n = vela_settings_append_u32(display, sizeof(display), n, fb->height);
    n = vela_settings_append(display, sizeof(display), n, " ");
    n = vela_settings_append_u32(display, sizeof(display), n, fb->bpp);
    (void)vela_settings_append(display, sizeof(display), n, " BPP");

    n = 0;
    if (vela_battery_valid) {
        n = vela_settings_append_u32(battery, sizeof(battery), n,
                                      vela_battery_mv);
        n = vela_settings_append(battery, sizeof(battery), n, " MV ");
        n = vela_settings_append_u32(battery, sizeof(battery), n,
                                      vela_battery_pct > 100U ? 100U :
                                      vela_battery_pct);
        (void)vela_settings_append(battery, sizeof(battery), n, "%");
    } else {
        (void)vela_settings_append(battery, sizeof(battery), n,
                                    "UNAVAILABLE");
    }

    n = 0;
    n = vela_settings_append_u32(entries, sizeof(entries), n,
                                  menu && menu->count ? menu->count - 1U : 0U);
    (void)vela_settings_append(entries, sizeof(entries), n, " ENTRIES");

    int32_t y = (int32_t)(fb->height / 5U);
    int32_t step = (int32_t)(fb->height / 18U);
    vela_settings_draw_row(fb, "DEVICE MODEL", "ONEPLUS ACE 5", y, scale,
                            false);
    vela_settings_draw_row(fb, "DEVICE TREE MODEL", model, y + step, scale,
                            false);
    vela_settings_draw_row(fb, "PLATFORM", "QUALCOMM SM8650",
                            y + 2 * step, scale, false);
    vela_settings_draw_row(fb, "DISPLAY", display, y + 3 * step, scale,
                            false);
    vela_settings_draw_row(fb, "BATTERY", battery, y + 4 * step, scale,
                            false);
    vela_settings_draw_row(fb, "CLOCK", vela_clock_valid ? "READY" :
                            "NOT CONFIGURED", y + 5 * step, scale, false);
    vela_settings_draw_row(fb, "BOOT OPTIONS", entries, y + 6 * step, scale,
                            false);
    const char *default_name = menu && menu->default_entry < menu->count ?
        menu->entries[menu->default_entry].name : "UNKNOWN";
    vela_settings_draw_row(fb, "DEFAULT BOOT", default_name,
                            y + 7 * step, scale, selected == 0U);
    vela_settings_draw_row(fb, "BOOT TIMEOUT", timeout,
                            y + 8 * step, scale, selected == 1U);
    vela_settings_draw_row(fb, "DISPLAY TEST", "COLOR BARS",
                            y + 9 * step, scale, selected == 2U);
    vela_settings_draw_row(fb, "BUTTON TEST", "CHECK KEYS",
                            y + 10 * step, scale, selected == 3U);
    vela_settings_draw_row(fb, "RETURN TO MENU", "PRESS POWER",
                            y + 11 * step, scale, selected == 4U);

    menu_text_center(fb, "SESSION ONLY",
                     (int32_t)(fb->height * 12U / 14U),
                     scale >= 2U ? scale / 2U : 1U);
    menu_text_center(fb, "VOL NAV POWER SELECT",
                     (int32_t)(fb->height * 13U / 14U),
                     scale >= 2U ? scale / 2U : 1U);
}

static int vela_settings_present(const struct vela_display *display,
                                  const struct vela_io *io,
                                  const struct vela_surface *surface,
                                  vela_framebuffer_t *fb,
                                  vela_framebuffer_t *fb2,
                                  bool has_second, const void *fdt,
                                  const struct vela_manifest *menu,
                                  uint32_t selected, uint32_t timeout_ms)
{
    vela_settings_draw(fb, fdt, menu, selected, timeout_ms);
    if (has_second && fb2)
        vela_settings_draw(fb2, fdt, menu, selected, timeout_ms);
    clean_framebuffer((uintptr_t)surface->framebuffer.render_address,
                      surface->framebuffer.buffer_size);
    if (has_second && fb2)
        clean_framebuffer((uintptr_t)surface->framebuffer2.render_address,
                          surface->framebuffer2.buffer_size);
    vela_fb_sync();
    return vela_display_present(display, io, surface);
}

/* Clean only the cache lines covered by a rectangle.  The full-screen
 * version was the expensive part of a menu repaint. */
static void vela_menu_clean_rect(const vela_framebuffer_t *fb,
                                  int32_t x, int32_t y,
                                  uint32_t width, uint32_t height)
{
    if (!fb || !fb->render_address || !fb->stride || !fb->bpp ||
        x < 0 || y < 0 || !width || !height)
        return;
    size_t bytes_per_pixel = fb->bpp / 8U;
    if (!bytes_per_pixel) return;
    uintptr_t start = fb->render_address + (size_t)y * fb->stride +
                      (size_t)x * bytes_per_pixel;
    size_t length = (size_t)(height - 1) * fb->stride +
                    (size_t)width * bytes_per_pixel;
    clean_framebuffer(start, length);
}

/* Repaint only the top-left clock when the minute changes. */
static int vela_clock_redraw(
    const struct vela_display *display, const struct vela_io *io,
    const struct vela_surface *surface, vela_framebuffer_t *fb,
    vela_framebuffer_t *fb2)
{
    if (!vela_clock_valid) return 0;

    struct vela_menu_geo g;
    vela_menu_geo_init(fb, &g);
    int32_t x = (int32_t)(fb->width / 16);
    int32_t y = (int32_t)(fb->height / 16);
    uint32_t w = 5U * 6U * g.scale;
    uint32_t h = 7U * g.scale;
    menu_rect(fb, x, y, w, h, 0xff0d1117);
    vela_menu_clean_rect(fb, x, y, w, h);
    vela_clock_draw(fb);

    if (fb2) {
        struct vela_menu_geo g2;
        vela_menu_geo_init(fb2, &g2);
        int32_t x2 = (int32_t)(fb2->width / 16);
        int32_t y2 = (int32_t)(fb2->height / 16);
        uint32_t w2 = 5U * 6U * g2.scale;
        uint32_t h2 = 7U * g2.scale;
        menu_rect(fb2, x2, y2, w2, h2, 0xff0d1117);
        vela_menu_clean_rect(fb2, x2, y2, w2, h2);
        vela_clock_draw(fb2);
    }

    vela_fb_sync();
    return vela_display_present(display, io, surface);
}

/* Repaint only the two rows whose highlight changed, plus the seconds
 * countdown.  Everything else on the menu is static. */
static int vela_menu_redraw_selection(
    const struct vela_display *display, const struct vela_io *io,
    const struct vela_surface *surface, vela_framebuffer_t *fb,
    vela_framebuffer_t *fb2, const struct vela_manifest *menu,
    uint32_t old_selected, uint32_t new_selected)
{
    struct vela_menu_geo g;
    vela_menu_geo_init(fb, &g);
    uint32_t seconds = vela_menu_seconds_left();
    if (old_selected != new_selected)
        vela_menu_draw_item(fb, menu, &g, old_selected, false, true);
    vela_menu_draw_item(fb, menu, &g, new_selected, true, false);
    vela_menu_draw_countdown(fb, &g, seconds);

    int32_t old_y = vela_menu_item_y(&g, old_selected);
    int32_t new_y = vela_menu_item_y(&g, new_selected);
    int32_t top = (old_y < new_y ? old_y : new_y) -
                  5 * (int32_t)g.scale;
    int32_t bottom = (old_y > new_y ? old_y : new_y) -
                     5 * (int32_t)g.scale + g.line;
    vela_menu_clean_rect(fb, g.box_x, top, g.box_w,
                          (uint32_t)(bottom - top));
    int32_t cx, cy;
    uint32_t cw, ch;
    vela_menu_countdown_geometry(fb, &g, &cx, &cy, &cw, &ch);
    vela_menu_clean_rect(fb, cx, cy, cw, ch);

    if (fb2) {
        struct vela_menu_geo g2;
        vela_menu_geo_init(fb2, &g2);
        if (old_selected != new_selected)
            vela_menu_draw_item(fb2, menu, &g2, old_selected, false, true);
        vela_menu_draw_item(fb2, menu, &g2, new_selected, true, false);
        vela_menu_draw_countdown(fb2, &g2, seconds);

        int32_t old_y2 = vela_menu_item_y(&g2, old_selected);
        int32_t new_y2 = vela_menu_item_y(&g2, new_selected);
        int32_t top2 = (old_y2 < new_y2 ? old_y2 : new_y2) -
                       5 * (int32_t)g2.scale;
        int32_t bottom2 = (old_y2 > new_y2 ? old_y2 : new_y2) -
                          5 * (int32_t)g2.scale + g2.line;
        vela_menu_clean_rect(fb2, g2.box_x, top2, g2.box_w,
                              (uint32_t)(bottom2 - top2));
        int32_t cx2, cy2;
        uint32_t cw2, ch2;
        vela_menu_countdown_geometry(fb2, &g2, &cx2, &cy2, &cw2, &ch2);
        vela_menu_clean_rect(fb2, cx2, cy2, cw2, ch2);
    }

    vela_fb_sync();
    return vela_display_present(display, io, surface);
}

/* Refresh only the seconds countdown.  This runs once per second and does
 * not touch the menu body. */
static int vela_menu_redraw_countdown(
    const struct vela_display *display, const struct vela_io *io,
    const struct vela_surface *surface, vela_framebuffer_t *fb,
    vela_framebuffer_t *fb2, uint32_t seconds)
{
    struct vela_menu_geo g;
    vela_menu_geo_init(fb, &g);
    vela_menu_draw_countdown(fb, &g, seconds);
    int32_t x, y;
    uint32_t w, h;
    vela_menu_countdown_geometry(fb, &g, &x, &y, &w, &h);
    vela_menu_clean_rect(fb, x, y, w, h);

    if (fb2) {
        struct vela_menu_geo g2;
        vela_menu_geo_init(fb2, &g2);
        vela_menu_draw_countdown(fb2, &g2, seconds);
        int32_t x2, y2;
        uint32_t w2, h2;
        vela_menu_countdown_geometry(fb2, &g2, &x2, &y2, &w2, &h2);
        vela_menu_clean_rect(fb2, x2, y2, w2, h2);
    }

    /* This command-mode panel only advances when the CTL is flushed.  The
     * countdown changes once per second, so one flush per update is cheap.
     * Do not gate this on surface->linearized: the same surface updates fine
     * on key selection through vela_display_present(). */
    vela_fb_sync();
    return vela_display_present(display, io, surface);
}

/* Validate the attached Manifest with the shared runtime validator, then
 * copy the selectable entries into the compact menu record. */
static int manifest_parse(uint64_t linux_base, uint64_t manifest_address,
                                uint64_t manifest_size,
                                struct vela_manifest *out)
{
    if (!linux_base || !manifest_address || !out)
        return VELA_DT_LAYOUT;

    MANIFEST_VIEW view;
    if (!vela_manifest_get(linux_base, manifest_address, manifest_size,
                            &view))
        return VELA_DT_LAYOUT;
    if (*(const uint64_t *)(uintptr_t)(linux_base + 0x28) != manifest_size)
        return VELA_DT_LAYOUT;

    out->count = view.manifest->header.entry_count;
    out->default_entry = view.manifest->header.default_entry;
    out->timeout_ms = view.manifest->header.timeout_ms;
    for (uint32_t index = 0; index < out->count; ++index) {
        const MANIFEST_ENTRY *entry = view.entries[index];
        struct vela_entry *dst = &out->entries[index];
        memset(dst, 0, sizeof(*dst));
        dst->offset = entry->offset;
        dst->size = entry->size;
        dst->load_address = entry->load_address;
        dst->type = entry->type;
        dst->flags = entry->flags;
        dst->entry_offset = entry->entry_offset;
        uint32_t name_len = entry->name_len;
        if (name_len >= sizeof(dst->name)) name_len = sizeof(dst->name) - 1;
        memcpy(dst->name, entry->name, name_len);
        dst->name[name_len] = '\0';
        for (uint32_t c = 0; c < name_len; ++c)
            if (dst->name[c] >= 'a' && dst->name[c] <= 'z')
                dst->name[c] -= 'a' - 'A';
    }
    return 0;
}

static int boot_copy_exec(uint64_t source, uint64_t size, uint64_t destination,
                          uint64_t fdt)
{
    if (!source || !size || !destination ||
        (source & 0xf) || (destination & 0xf)) return -1;
    volatile uint64_t *dst = (volatile uint64_t *)(uintptr_t)destination;
    const uint64_t *src = (const uint64_t *)(uintptr_t)source;
    uint64_t words = size / sizeof(uint64_t);
    for (uint64_t i = 0; i < words; ++i) dst[i] = src[i];
    clean_framebuffer((uintptr_t)destination, (size_t)size);
    __asm__ volatile("dsb sy\nic iallu\ndsb sy\nisb" ::: "memory");
    (void)vela_mmu_prepare_handoff();
    void (*entry)(uint64_t, uint64_t, uint64_t, uint64_t) =
        (void (*)(uint64_t, uint64_t, uint64_t, uint64_t))(uintptr_t)destination;
    entry(fdt, 0, 0, 0);
    return 0;
}

static void vela_boot_entry(const struct vela_manifest *menu, uint32_t index,
                             uint64_t linux_base, uint64_t fdt)
{
    const struct vela_entry *entry = &menu->entries[index];
    if (entry->type == MF_ENTRY_TYPE_LINUX) {
        uint32_t offset = (entry->flags & MF_ENTRY_FLAG_BASE_IMAGE)
            ? 4 : entry->entry_offset;
        (void)vela_mmu_prepare_handoff();
        arm64_boot_linux(linux_base + entry->offset, fdt, offset);
        return;
    }
    if (entry->flags & MF_ENTRY_FLAG_COPY) {
        (void)boot_copy_exec(linux_base + entry->offset, entry->size,
                             entry->load_address, fdt);
        return;
    }
    (void)vela_mmu_prepare_handoff();
    arm64_boot_image(linux_base + entry->offset + entry->entry_offset,
                     fdt, 0, 0, 0);
}

/* Built-in power actions use the firmware PSCI conduit described by the
 * runtime DT (arm,psci-1.0, method = "smc" on giulia). */
static void vela_psci_action(const void *fdt, bool power_off)
    __attribute__((noreturn));

static void vela_psci_action(const void *fdt, bool power_off)
{
    if (vela_psci_conduit() == VELA_PSCI_CONDUIT_NONE)
        (void)vela_psci_init(fdt);
    if (vela_psci_conduit() != VELA_PSCI_CONDUIT_NONE) {
        uint32_t function_id = power_off ? 0x84000008U  /* SYSTEM_OFF */
                                         : 0x84000009U; /* SYSTEM_RESET */
        (void)vela_psci_call(function_id, 0, 0, 0);
    }
    /* PSCI refused or returned without resetting: leave a visible marker. */
    for (;;) __asm__ volatile("wfe" ::: "memory");
}

static struct vela_resources vela_resources;

enum {
    PROBE_KEY_NONE = 0,
    PROBE_KEY_NEXT,
    PROBE_KEY_PREV,
    PROBE_KEY_BOOT,
};

/* SPMI transport for the project key state machine.  QcomKeyReadPressed
 * already folds in RegisterOffset, so this receives the final RT_STS
 * address encoded in the descriptor token. */
static int vela_key_read_status(void *context, uint64_t token,
                                 uint32_t *value)
{
    (void)context;
    if (!value || !QCOM_KEY_IS_SPMI_TOKEN(token)) return -1;
    uint8_t sample;
    if (vela_spmi_read8(QCOM_KEY_SPMI_TOKEN_SID(token),
                         (uint16_t)QCOM_KEY_SPMI_TOKEN_ADDRESS(token),
                         &sample))
        return -1;
    *value = sample;
    return 0;
}

static int vela_pmic_init(const void *fdt)
{
    if (vela_pmic_ready) return 0;
    memset(&vela_resources, 0, sizeof(vela_resources));
    if (vela_dt_spmi(fdt, &vela_resources) || !vela_resources.spmi_count)
        return -1;
    SpmiDeviceContext *controller = &vela_resources.spmi[0].controller;
    uintptr_t core =
        controller->Regions[SPMI_MEMORY_REGION_TYPE_CORE].BaseAddress;
    uintptr_t obs =
        controller->Regions[SPMI_MEMORY_REGION_TYPE_OBSERVER].BaseAddress;
    uintptr_t chnls =
        controller->Regions[SPMI_MEMORY_REGION_TYPE_CH_SLAVES].BaseAddress;
    if (vela_spmi_key_init(core, obs, chnls, controller->ActiveEE))
        return -1;
    vela_pmic_ready = true;
    return 0;
}

static int vela_keys_init(const void *fdt)
{
#if !VELA_KEYS
    (void)fdt;
    return -1;
#else
    if (vela_keys_ready) return 0;
    if (vela_pmic_init(fdt)) return -1;

    QcomKeyDescriptor descriptors[QCOM_KEYS_MAX];
    size_t count = 0;
    if (QcomKeysBuildFromDeviceTree(fdt, descriptors, QCOM_KEYS_MAX,
                                    &count) != QCOM_KEYS_OK ||
        !count)
        return -1;
    /* giulia retail PON latches RT_STS active-low: a clear bit is the
     * pressed state.  The generic binding describes the physical line, so
     * apply the board convention after descriptor construction. */
    for (size_t i = 0; i < count; ++i)
        if (descriptors[i].Source == QCOM_KEY_SOURCE_PON)
            descriptors[i].ActiveLow = 1;
    if (QcomKeysInitEx(&vela_keys, descriptors, count, NULL,
                       vela_key_read_status, NULL) != QCOM_KEYS_OK)
        return -1;
    /* Two samples is enough with the 10 ms menu poll; rapid volume taps
     * must not be swallowed by a long debounce window. */
    QcomKeysSetDebounce(&vela_keys, 2);
    vela_keys_ready = true;
    return 0;
#endif
}

static int vela_key_poll(void)
{
#if !VELA_KEYS
    return PROBE_KEY_NONE;
#else
    if (!vela_keys_ready) return PROBE_KEY_NONE;
    QcomKeyEvent event;
    if (QcomKeysPoll(&vela_keys, &event) != QCOM_KEYS_EVENT)
        return PROBE_KEY_NONE;
    switch (event.Action) {
    case QCOM_KEY_ACTION_UP: return PROBE_KEY_PREV;
    case QCOM_KEY_ACTION_DOWN: return PROBE_KEY_NEXT;
    case QCOM_KEY_ACTION_SELECT: return PROBE_KEY_BOOT;
    default: return PROBE_KEY_NONE;
    }
#endif
}

#if defined(VELA_KEYS) && VELA_KEYS
static void vela_display_test_draw(vela_framebuffer_t *fb)
{
    static const uint32_t bars[] = {
        0xffffffffU, 0xffffff00U, 0xff00ffffU, 0xff00ff00U,
        0xffff00ffU, 0xffff0000U, 0xff0000ffU, 0xff000000U,
    };
    if (!fb || !fb->width || !fb->height) return;
    for (uint32_t i = 0; i < sizeof(bars) / sizeof(bars[0]); ++i) {
        uint32_t left = (uint32_t)((uint64_t)fb->width * i /
                                   (sizeof(bars) / sizeof(bars[0])));
        uint32_t right = (uint32_t)((uint64_t)fb->width * (i + 1U) /
                                    (sizeof(bars) / sizeof(bars[0])));
        menu_rect(fb, (int32_t)left, 0, right - left, fb->height, bars[i]);
    }
    menu_rect(fb, 0, 0, fb->width, fb->height / 5U, 0xff0d1117U);
    uint32_t scale = fb->width / 280U;
    if (!scale) scale = 1;
    menu_text_center(fb, "DISPLAY TEST", (int32_t)(fb->height / 24U), scale);
    menu_text_center(fb, "PRESS POWER TO RETURN",
                     (int32_t)(fb->height / 12U),
                     scale >= 2U ? scale / 2U : 1U);
}

static void vela_button_test_draw(vela_framebuffer_t *fb,
                                   const char *last_event)
{
    if (!fb || !fb->width || !fb->height) return;
    uint32_t scale = fb->width / 280U;
    if (!scale) scale = 1;
    fast_fill(fb, 0xff0d1117U);
    menu_rect(fb, 0, 0, fb->width, 6U * scale, 0xff1f6febU);
    menu_text_center(fb, "BUTTON TEST", (int32_t)(fb->height / 8U), scale);
    menu_text_center(fb, last_event, (int32_t)(fb->height / 2U), scale);
    menu_text_center(fb, "VOL UP DOWN TO TEST",
                     (int32_t)(fb->height * 3U / 4U),
                     scale >= 2U ? scale / 2U : 1U);
    menu_text_center(fb, "PRESS POWER TWICE TO EXIT",
                     (int32_t)(fb->height * 5U / 6U),
                     scale >= 2U ? scale / 2U : 1U);
}

static int vela_test_page_present(const struct vela_display *display,
                                   const struct vela_io *io,
                                   const struct vela_surface *surface,
                                   vela_framebuffer_t *fb2,
                                   bool has_second)
{
    clean_framebuffer((uintptr_t)surface->framebuffer.render_address,
                      surface->framebuffer.buffer_size);
    if (has_second && fb2)
        clean_framebuffer((uintptr_t)surface->framebuffer2.render_address,
                          surface->framebuffer2.buffer_size);
    vela_fb_sync();
    return vela_display_present(display, io, surface);
}

static int vela_display_test_run(const struct vela_display *display,
                                  const struct vela_io *io,
                                  const struct vela_surface *surface,
                                  vela_framebuffer_t *fb,
                                  vela_framebuffer_t *fb2,
                                  bool has_second)
{
    vela_display_test_draw(fb);
    if (has_second && fb2) vela_display_test_draw(fb2);
    int status = vela_test_page_present(display, io, surface, fb2,
                                         has_second);
    if (status) return status;
    while (vela_key_poll() != PROBE_KEY_BOOT) vela_delay_ms(10);
    vela_delay_ms(100);
    return 0;
}

static int vela_button_test_run(const struct vela_display *display,
                                 const struct vela_io *io,
                                 const struct vela_surface *surface,
                                 vela_framebuffer_t *fb,
                                 vela_framebuffer_t *fb2,
                                 bool has_second)
{
    const char *last_event = "PRESS A KEY";
    bool power_seen = false;
    for (;;) {
        vela_button_test_draw(fb, last_event);
        if (has_second && fb2) vela_button_test_draw(fb2, last_event);
        int status = vela_test_page_present(display, io, surface, fb2,
                                             has_second);
        if (status) return status;

        int key = vela_key_poll();
        if (key == PROBE_KEY_BOOT) {
            if (power_seen) break;
            last_event = "POWER DETECTED - AGAIN TO EXIT";
            power_seen = true;
        } else if (key == PROBE_KEY_PREV) {
            last_event = "VOLUME UP DETECTED";
            power_seen = false;
        } else if (key == PROBE_KEY_NEXT) {
            last_event = "VOLUME DOWN DETECTED";
            power_seen = false;
        } else {
            vela_delay_ms(10);
            continue;
        }
    }
    vela_delay_ms(100);
    return 0;
}
#endif

static bool vela_key_is_down(int key)
{
    QcomKeyAction action = key == PROBE_KEY_NEXT ? QCOM_KEY_ACTION_DOWN :
                           key == PROBE_KEY_PREV ? QCOM_KEY_ACTION_UP :
                           QCOM_KEY_ACTION_NONE;
    if (action == QCOM_KEY_ACTION_NONE) return false;
    for (uint8_t i = 0; i < vela_keys.Count; ++i) {
        if (vela_keys.Descriptors[i].Action != action) continue;
        uint8_t pressed = 0;
        if (QcomKeyReadPressed(&vela_keys, &vela_keys.Descriptors[i],
                               &pressed) == QCOM_KEYS_OK && pressed)
            return true;
    }
    return false;
}

/* Draw the menu first, then arm live input.  A button already held when the
 * menu appears must not select or boot anything: settle the state machine on
 * the current sample and discard those press edges.  The user has to release
 * and press again after seeing the menu. */
static void vela_keys_prime(void)
{
#if VELA_KEYS
    QcomKeyEvent event;
    for (unsigned round = 0; round < 4; ++round)
        while (QcomKeysPoll(&vela_keys, &event) == QCOM_KEYS_EVENT) { }
#endif
}

#endif

static uint32_t native_read(void *unused, uintptr_t address)
{
    (void)unused;
    uint32_t value = *(volatile const uint32_t *)address;
    __asm__ volatile("dmb sy" ::: "memory");
    return value;
}
static void native_write(void *unused, uintptr_t address, uint32_t value)
{
    (void)unused;
    __asm__ volatile("dsb sy" ::: "memory");
    *(volatile uint32_t *)address = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
static bool overlaps(uint64_t a, uint64_t size, uint64_t b, uint64_t length)
{
    return size && length && a <= UINT64_MAX - size && b <= UINT64_MAX - length &&
        a < b + length && b < a + size;
}
static bool safe_destination(const void *fdt, const struct vela_display *d,
                              const struct vela_surface *s)
{
    uint64_t base = s->framebuffer.render_address, bytes = s->framebuffer.buffer_size;
    uint64_t image = (uintptr_t)__image_start_address__;
    uint64_t image_size = __image_end_address__ - __image_start_address__;
    /* The surface was already checked against the splash reservation by the
     * scanout parser.  For this display-only shim, only the runtime image and
     * the live DT must not be overwritten; ABL's other reservations and initrd
     * descriptors are not consumers we replace. */
    if (!dt_contains(d->splash, base, bytes)) {
        return false;
    }
    if (overlaps(base, bytes, image, image_size)) {
        return false;
    }
    if (overlaps(base, bytes, (uintptr_t)fdt, fdt_totalsize(fdt))) {
        return false;
    }
    return true;
}

int vela_main(uint64_t fdt_address, uint64_t arg1, uint64_t arg2, uint64_t arg3,
                uint64_t linux_base, uint64_t manifest_address, uint64_t manifest_size)
{
    (void)arg1; (void)arg2; (void)arg3;
    (void)linux_base; (void)manifest_address; (void)manifest_size;
    const void *fdt = (const void *)(uintptr_t)fdt_address;
    struct vela_display display;
    struct vela_surface surface;
    struct vela_io io = {NULL, native_read, native_write};
    int status = VELA_DT_LAYOUT;
#if defined(VELA_MANIFEST_PROBE) && VELA_MANIFEST_PROBE
    /* Parse the Manifest before touching the display so a rejected Manifest
     * still leaves a readable result instead of a half-reprogrammed panel. */
    struct vela_manifest menu;
    int manifest_status = manifest_parse(
        linux_base, manifest_address, manifest_size, &menu);
    vela_read_clock_config(linux_base, manifest_address, manifest_size);
#endif
    /* ABL must supply an accessible, aligned FDT under the ARM64 boot ABI. */
    if (!fdt_address || (fdt_address & 7)) goto stop;
#if defined(VELA_MANIFEST_PROBE) && VELA_MANIFEST_PROBE
    /* Bring up the identity MMU before parsing the firmware DT and reading
     * SDE registers.  With the MMU off those Device-nGnRnE accesses cost tens
     * of seconds; addresses below are the verified giulia ones. */
    vela_mmu_region_t boot_extras[4];
    size_t boot_extra_count = 0;
    boot_extras[boot_extra_count++] = (vela_mmu_region_t){
        0x0ae00000UL, 0x00084000UL, VELA_MMU_DEVICE,
        VELA_MMU_READ | VELA_MMU_WRITE};
    boot_extras[boot_extra_count++] = (vela_mmu_region_t){
        0x0ae94000UL, 0x00001000UL, VELA_MMU_DEVICE,
        VELA_MMU_READ | VELA_MMU_WRITE};
#if defined(VELA_KEYS) && VELA_KEYS
    boot_extras[boot_extra_count++] = (vela_mmu_region_t){
        0x0c000000UL, 0x01000000UL, VELA_MMU_DEVICE,
        VELA_MMU_READ | VELA_MMU_WRITE};
#endif
    for (uint32_t i = 0; i < menu.count; ++i) {
        const struct vela_entry *e = &menu.entries[i];
        if (e->type == MF_ENTRY_TYPE_FREE_EXEC &&
            (e->flags & MF_ENTRY_FLAG_COPY) && e->size &&
            boot_extra_count < 4) {
            boot_extras[boot_extra_count++] = (vela_mmu_region_t){
                linux_base + e->offset, e->size, VELA_MMU_NORMAL_WB,
                VELA_MMU_READ | VELA_MMU_WRITE | VELA_MMU_EXECUTE};
            break;
        }
    }
    vela_mmu_config_t boot_mmu = {
        .fdt = fdt,
        .framebuffer_base = 0xd5100000UL,
        .framebuffer_size = 0x02b00000UL,
        .uefi_base = 0xa7100000UL,
        .uefi_size = 0x300000UL,
        .extra_regions = boot_extras,
        .extra_region_count = boot_extra_count,
    };
    if (vela_mmu_configure(&boot_mmu) == 0)
        (void)vela_mmu_enable_current_cpu();
#endif
    status = vela_display_dt(fdt, fdt_totalsize(fdt), &display);
    if (status) goto stop;
    status = vela_display_scanout(&display, &io, &surface);
    if (status) goto stop;
    /* scanout leaves a white top band after full validation */
    status = VELA_BOUNDS;
    if (!safe_destination(fdt, &display, &surface)) {
        goto stop;
    }
    vela_framebuffer_t fb;
    status = vela_fb_init(&fb, &surface.framebuffer);
    if (status) {
        goto stop;
    }
    if (surface.ubwc) {
        status = vela_display_linearize(&display, &io, &surface);
        if (status) {
            goto stop;
        }
    }
#if defined(VELA_MANIFEST_PROBE) && VELA_MANIFEST_PROBE
    uint32_t selected = menu.default_entry;
    /* The MMU was enabled before the display DT parse; splash, SDE, DSI and
     * SPMI are already mapped. */
    /* Keep the ABL splash frame so Android can get the original boot picture
     * back after the menu choice. */
    vela_splash_save_frame(&display, &surface);
    /* Clear the splash reservation before drawing so no ABL bytes or old
     * diagnostic band remain outside the scanout rectangle. */
    fill_splash(&display, &fb, 0xff101820);

    if (vela_pmic_init(fdt) == 0) {
        if (vela_battery_read(&vela_battery_mv, &vela_battery_pct,
                               vela_battery_mv_offset) == 0)
            vela_battery_valid = true;
        if (vela_rtc_offset_ms &&
            vela_rtc_read(vela_rtc_offset_ms, &vela_clock_seconds) == 0 &&
            vela_clock_seconds >= 1577836800U) {
            vela_clock_valid = true;
            vela_clock_base_ms = vela_now_ms();
        }
    }

    if (manifest_status) {
        status = show_solid(&display, &io, &surface, &fb, 0xffff0000UL);
        goto stop;
    }
    uint32_t timeout_setting_ms = menu.timeout_ms ? menu.timeout_ms : 3000U;
    vela_framebuffer_t fb2;
    bool has_second = surface.has_second && !surface.second_combined &&
        surface.framebuffer2.render_address &&
        vela_fb_init(&fb2, &surface.framebuffer2) == 0;
#if defined(VELA_KEYS) && VELA_KEYS
    /* Key selection runs after the MMU is up: the firmware DT is cached and
     * the arbiter window is Device, so the old pre-MMU 30 s stall is gone. */
    uint32_t selectable = vela_menu_selectable(&menu);
    uint32_t manifest_items = menu.count ? menu.count - 1U : 0U;
    (void)vela_keys_init(fdt);
    if (vela_keys_ready && selectable > 1) {
        /* Three seconds by default.  Once the user moves the highlight, the
         * countdown is cancelled and the menu waits for Power. */
        vela_menu_total_ms = timeout_setting_ms;
        vela_menu_deadline = vela_now_ms() + vela_menu_total_ms;
        status = menu_present(&display, &io, &surface, &fb,
                              has_second ? &fb2 : NULL, has_second, &menu,
                              selected);
        if (status) goto stop;
        vela_keys_prime();
        uint64_t key_deadline = vela_menu_deadline;
        bool timeout_active = true;
        uint32_t last_seconds = vela_menu_seconds_left();
        uint32_t last_clock_minute =
            (uint32_t)(((int64_t)vela_clock_seconds +
                        vela_clock_utc_offset) / 60);
        int repeat_key = PROBE_KEY_NONE;
        uint64_t repeat_at = 0;
        while (!timeout_active || vela_now_ms() < key_deadline) {
            int key = vela_key_poll();
            if (key == PROBE_KEY_NEXT || key == PROBE_KEY_PREV) {
                uint32_t previous = selected;
                if (key == PROBE_KEY_NEXT)
                    selected = (selected + 1) % selectable;
                else
                    selected = selected ? selected - 1 : selectable - 1;
                timeout_active = false;
                vela_menu_timeout_cancelled = true;
                vela_menu_total_ms = 0;
                vela_menu_deadline = 0;
                status = vela_menu_redraw_selection(
                    &display, &io, &surface, &fb,
                    has_second ? &fb2 : NULL, &menu, previous, selected);
                if (status) goto stop;
                last_seconds = 0;
                /* PON resin RT_STS is latched on this retail DT, so a level
                 * read cannot tell when volume-up was released.  Repeat only
                 * the PMIC GPIO volume-down key. */
                repeat_key = key == PROBE_KEY_NEXT ? key : PROBE_KEY_NONE;
                repeat_at = vela_now_ms() + 400;
            } else if (key == PROBE_KEY_BOOT) {
                if (selected == manifest_items) {
                    vela_delay_ms(100);
                    vela_keys_prime();
                    uint32_t settings_selected = 0;
                    status = vela_settings_present(
                        &display, &io, &surface, &fb,
                        has_second ? &fb2 : NULL, has_second, fdt, &menu,
                        settings_selected, timeout_setting_ms);
                    if (status) goto stop;
                    bool settings_open = true;
                    while (settings_open) {
                        int settings_key = vela_key_poll();
                        bool redraw_settings = false;
                        if (settings_key == PROBE_KEY_NEXT ||
                            settings_key == PROBE_KEY_PREV) {
                            settings_selected = settings_key == PROBE_KEY_NEXT
                                ? (settings_selected + 1U) % 5U
                                : (settings_selected + 4U) % 5U;
                            redraw_settings = true;
                        } else if (settings_key == PROBE_KEY_BOOT) {
                            if (settings_selected == 0U) {
                                menu.default_entry =
                                    vela_settings_next_default(&menu);
                                redraw_settings = true;
                            } else if (settings_selected == 1U) {
                                timeout_setting_ms =
                                    vela_settings_next_timeout(
                                        timeout_setting_ms);
                                redraw_settings = true;
                            } else if (settings_selected == 2U) {
                                vela_keys_prime();
                                status = vela_display_test_run(
                                    &display, &io, &surface, &fb,
                                    has_second ? &fb2 : NULL, has_second);
                                if (status) goto stop;
                                vela_keys_prime();
                                redraw_settings = true;
                            } else if (settings_selected == 3U) {
                                vela_keys_prime();
                                status = vela_button_test_run(
                                    &display, &io, &surface, &fb,
                                    has_second ? &fb2 : NULL, has_second);
                                if (status) goto stop;
                                vela_keys_prime();
                                redraw_settings = true;
                            } else {
                                settings_open = false;
                            }
                        }
                        if (redraw_settings) {
                            status = vela_settings_present(
                                &display, &io, &surface, &fb,
                                has_second ? &fb2 : NULL, has_second, fdt,
                                &menu, settings_selected, timeout_setting_ms);
                            if (status) goto stop;
                        }
                        if (settings_open) vela_delay_ms(10);
                    }
                    vela_delay_ms(100);
                    vela_keys_prime();
                    repeat_key = PROBE_KEY_NONE;
                    selected = menu.default_entry;
                    timeout_active = timeout_setting_ms != 0;
                    key_deadline = timeout_active
                        ? vela_now_ms() + timeout_setting_ms : 0;
                    vela_menu_total_ms = timeout_setting_ms;
                    vela_menu_deadline = key_deadline;
                    vela_menu_timeout_cancelled = false;
                    last_seconds = vela_menu_seconds_left();
                    if (vela_clock_valid) {
                        uint32_t clock_now = vela_clock_seconds +
                            (uint32_t)((vela_now_ms() -
                                        vela_clock_base_ms) / 1000U);
                        last_clock_minute = (uint32_t)(
                            ((int64_t)clock_now + vela_clock_utc_offset) / 60);
                    }
                    status = menu_present(
                        &display, &io, &surface, &fb,
                        has_second ? &fb2 : NULL, has_second, &menu,
                        selected);
                    if (status) goto stop;
                    continue;
                }
                vela_delay_ms(100);
                break;
            } else {
                uint32_t seconds = vela_menu_seconds_left();
                if (seconds != last_seconds) {
                    status = vela_menu_redraw_countdown(
                        &display, &io, &surface, &fb,
                        has_second ? &fb2 : NULL, seconds);
                    if (status) goto stop;
                    last_seconds = seconds;
                }
            }

            if (vela_clock_valid) {
                uint32_t clock_now = vela_clock_seconds +
                    (uint32_t)((vela_now_ms() - vela_clock_base_ms) / 1000U);
                uint32_t minute = (uint32_t)(((int64_t)clock_now +
                                              vela_clock_utc_offset) / 60);
                if (minute != last_clock_minute) {
                    status = vela_clock_redraw(
                        &display, &io, &surface, &fb,
                        has_second ? &fb2 : NULL);
                    if (status) goto stop;
                    last_clock_minute = minute;
                }
            }

            if (repeat_key != PROBE_KEY_NONE) {
                if (!vela_key_is_down(repeat_key)) {
                    repeat_key = PROBE_KEY_NONE;
                } else if (vela_now_ms() >= repeat_at) {
                    uint32_t previous = selected;
                    if (repeat_key == PROBE_KEY_NEXT)
                        selected = (selected + 1) % selectable;
                    else
                        selected = selected ? selected - 1 : selectable - 1;
                    status = vela_menu_redraw_selection(
                        &display, &io, &surface, &fb,
                        has_second ? &fb2 : NULL, &menu, previous, selected);
                    if (status) goto stop;
                    repeat_at = vela_now_ms() + 100;
                }
            }
            vela_delay_ms(10);
        }
    }
#endif
    vela_menu_total_ms = 0;
    vela_menu_deadline = 0;
    status = menu_present(&display, &io, &surface, &fb,
                          has_second ? &fb2 : NULL, has_second, &menu,
                          selected);
    if (status) goto stop;
#if defined(VELA_KEYS) && VELA_KEYS
    /* The menu was already redrawn live; just let the last frame land. */
    vela_delay_ms(300);
#else
    /* Repeat-render self test: move the highlight to the other entry and
     * back.  Both transitions must be visible and fast (tens of ms). */
    if (menu.count > 2) {
        uint32_t other = (selected + 1) %
            (vela_menu_selectable(&menu) ? vela_menu_selectable(&menu) : 1);
        status = menu_present(&display, &io, &surface, &fb,
                              has_second ? &fb2 : NULL, has_second, &menu,
                              other);
        if (status) goto stop;
        vela_delay_ms(600);
        status = menu_present(&display, &io, &surface, &fb,
                              has_second ? &fb2 : NULL, has_second, &menu,
                              selected);
        if (status) goto stop;
    }
    vela_delay_ms(menu.timeout_ms ? menu.timeout_ms : 3000);
#endif
    if (selected == manifest_items) {
        /* SETTINGS is only entered from the live key loop above. */
    } else if (selected == manifest_items + 1) {
        vela_psci_action(fdt, false);
    } else if (selected == manifest_items + 2) {
        vela_psci_action(fdt, true);
    } else if (selected < manifest_items) {
        if (menu.entries[selected].type == MF_ENTRY_TYPE_LINUX) {
            /* Android: replace the menu with the original ABL splash for the
             * transition.  A display error must not block the boot. */
            (void)vela_splash_restore(&display, &io, &surface);
            vela_delay_ms(50);
        }
        vela_boot_entry(&menu, selected, linux_base, fdt_address);
    }
    goto stop; /* the handoff does not return */
#endif
stop:
    /* No OS handoff, PSCI, PMIC, watchdog changes or automatic reboot. */
    for (;;) __asm__ volatile("wfe" ::: "memory");
}
