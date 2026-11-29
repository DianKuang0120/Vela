/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <dt.h>
#include <framebuffer.h>

/* Read-only discovery; the only optional register write is CTL_START=1. */
struct vela_io {
    void *context;
    uint32_t (*read32)(void *context, uintptr_t address);
    void (*write32)(void *context, uintptr_t address, uint32_t value);
};
struct vela_display {
    struct dt_range mdp, splash;
    struct dt_range dsi_ctrl, dsi_intf;
    uint32_t pipes[10], ctls[6], mixers[6];
};
struct vela_surface {
    vela_framebuffer_config_t framebuffer;
    vela_framebuffer_config_t framebuffer2;
    uintptr_t ctl;
    uintptr_t sspp;
    uintptr_t sspp2;
    uint32_t top;
    uint32_t flush_mask;
    /* Original SSPP fetch registers, saved before linearization so an
     * Android handoff can restore the ABL splash format. */
    uint32_t sspp_format, sspp_op, sspp_multirect;
    uint32_t sspp2_format, sspp2_op, sspp2_multirect;
    bool have_sspp_state;
    bool ubwc;
    bool ubwc2;
    bool has_second;
    bool second_combined;
    bool linearized;
};
enum vela_result {
    VELA_OK = 0,
    VELA_IDENTITY = -1,
    VELA_DT_LAYOUT = -2,
    VELA_ROUTE = -3,
    VELA_FORMAT = -4,
    VELA_BOUNDS = -5,
    VELA_UNSTABLE = -6,
};
int vela_display_dt(const void *fdt, size_t available,
                         struct vela_display *display);
int vela_display_scanout(const struct vela_display *display,
                       const struct vela_io *io,
                       struct vela_surface *surface);
int vela_display_present(const struct vela_display *display,
                       const struct vela_io *io,
                       const struct vela_surface *surface);
/* Temporary diagnostic: switch the selected SSPP from UBWC to linear fetch. */
int vela_display_linearize(const struct vela_display *display,
                         const struct vela_io *io,
                         struct vela_surface *surface);
/* Draw the small built-in 5x7 uppercase font (white) for the menu. */
void vela_text(vela_framebuffer_t *framebuffer, const char *label,
                      int32_t x, int32_t y, uint32_t scale);
