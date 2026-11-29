/* SPDX-License-Identifier: GPL-3.0-or-later
 * Ace 5 bring-up only. Register semantics audited against the Ace 5 Android 16
 * source pin in config/display-provenance.json, NOT inferred from SM8450.
 * No panel, clock, power, SMMU, source-address or display-routing programming.
 */
#include <menu.h>
#include <string.h>

static const uint32_t pipe_offsets[] = {0x5000, 0x7000, 0x9000, 0xb000,
    0x25000, 0x27000, 0x29000, 0x2b000, 0x2d000, 0x2f000};
static const uint32_t ctl_offsets[] = {0x16000, 0x17000, 0x18000, 0x19000, 0x1a000, 0x1b000};
static const uint32_t mixer_offsets[] = {0x45000, 0x46000, 0x47000, 0x48000,
    0x49000, 0x4a000, 0xf0f, 0xf0f, 0xf0f, 0xf0f};
/* CTL_FLUSH bits from the pinned SM8650 sde_hw_ctl.c tables. */
static const uint8_t pipe_flush_bits[10] = {0, 1, 2, 18, 11, 12, 24, 25, 13, 14};
static const uint8_t mixer_flush_bits[6] = {6, 7, 8, 9, 10, 20};

static bool cells_equal(const void *f, int n, const char *name,
                         const uint32_t *expected, size_t count)
{
    int length;
    const fdt32_t *p = fdt_getprop(f, n, name, &length);
    if (!p || length != (int)(count * sizeof(*p))) return false;
    for (size_t i = 0; i < count; ++i)
        if (fdt32_to_cpu(p[i]) != expected[i]) return false;
    return true;
}

static bool argument_is(const char *args, const char *expected)
{
    if (!args) return false;
    size_t length = strlen(expected);
    unsigned matches = 0;
    for (const char *p = args; *p;) {
        while (*p == ' ') ++p;
        const char *end = p;
        while (*end && *end != ' ') ++end;
        if ((size_t)(end - p) == length && !memcmp(p, expected, length)) ++matches;
        p = end;
    }
    return matches == 1;
}

static bool selected_panel(const char *args)
{
    static const char prefix[] = "msm_drm.dsi_display0=";
    static const char panel[] = "qcom,mdss_dsi_panel_AA577_P_3_A0020_dsc_cmd";
    unsigned count = 0;
    if (!args) return false;
    for (const char *p = args; *p;) {
        while (*p == ' ') ++p;
        const char *end = p;
        while (*end && *end != ' ') ++end;
        size_t length = (size_t)(end - p);
        if (length >= sizeof(prefix) - 1 && !memcmp(p, prefix, sizeof(prefix) - 1)) {
            p += sizeof(prefix) - 1;
            if ((size_t)(end - p) < sizeof(panel) - 1 ||
                memcmp(p, panel, sizeof(panel) - 1) ||
                (p + sizeof(panel) - 1 != end && p[sizeof(panel) - 1] != ':')) return false;
            ++count;
        }
        p = end;
    }
    return count == 1;
}

int vela_display_dt(const void *f, size_t available,
                         struct vela_display *d)
{
    if (!d) return VELA_DT_LAYOUT;
    memset(d, 0, sizeof(*d));
    if (dt_validate(f, available)) return VELA_DT_LAYOUT;
    const char *model = dt_string(f, 0, "model");
    int chosen = fdt_path_offset(f, "/chosen");
    const char *args = chosen < 0 ? NULL : dt_string(f, chosen, "bootargs");
    const uint32_t soc[] = {0x22d, 0x20000, 0x241, 0x20000}, board[] = {8, 0};
    if (!model || strcmp(model, "Qualcomm Technologies, Inc. Pineapple MTP,giulia") ||
        fdt_node_check_compatible(f, 0, "qcom,pineapple") ||
        !cells_equal(f, 0, "qcom,msm-id", soc, 4) ||
        !cells_equal(f, 0, "qcom,board-id", board, 2) ||
        !argument_is(args, "oplusboot.prjname=23851") || !selected_panel(args))
        return VELA_IDENTITY;

    int mdp = -1;
    for (int n = fdt_node_offset_by_compatible(f, -1, "qcom,sde-kms"); n >= 0;
         n = fdt_node_offset_by_compatible(f, n, "qcom,sde-kms")) {
        if (!dt_available(f, n)) continue;
        if (mdp >= 0) return VELA_DT_LAYOUT;
        mdp = n;
    }
    if (mdp < 0 || dt_reg_named(f, mdp, "mdp_phys", &d->mdp) ||
        d->mdp.base != 0xae00000 || d->mdp.size != 0x84000 ||
        !cells_equal(f, mdp, "qcom,sde-sspp-off", pipe_offsets, 10) ||
        !cells_equal(f, mdp, "qcom,sde-ctl-off", ctl_offsets, 6) ||
        !cells_equal(f, mdp, "qcom,sde-mixer-off", mixer_offsets, 10))
        return VELA_DT_LAYOUT;
    if (fdt_stringlist_count(f, mdp, "qcom,sde-sspp-type") != 10)
        return VELA_DT_LAYOUT;
    for (unsigned i = 0; i < 10; ++i) {
        const char *type = fdt_stringlist_get(f, mdp, "qcom,sde-sspp-type", i, NULL);
        if (!type || strcmp(type, i < 4 ? "vig" : "dma")) return VELA_DT_LAYOUT;
    }
    int reserved = fdt_path_offset(f, "/reserved-memory"), n, found = -1;
    if (reserved < 0) return VELA_DT_LAYOUT;
    fdt_for_each_subnode(n, f, reserved) {
        const char *label = dt_string(f, n, "label");
        if (!dt_available(f, n) || !label || strcmp(label, "cont_splash_region")) continue;
        if (found >= 0 || dt_reg(f, n, 0, &d->splash)) return VELA_DT_LAYOUT;
        found = n;
    }
    /* Deliberately strict bring-up profile: recapture/review before expanding. */
    if (found < 0 || d->splash.base != 0xd5100000 || d->splash.size != 0x2b00000)
        return VELA_DT_LAYOUT;
    /* Command-mode panel: the DSI controller re-arms the frame-buffer DMA and
     * the INTF has the cmd-mode trigger enable.  Base addresses come from the
     * real fwdt (dsi_ctrl 0xae94000, mdp_intf_base 0xae36000). */
    int dsi = -1;
    for (int n = fdt_node_offset_by_compatible(f, -1, "qcom,dsi-ctrl-hw-v2.8");
         n >= 0; n = fdt_node_offset_by_compatible(f, n, "qcom,dsi-ctrl-hw-v2.8")) {
        if (!dt_available(f, n)) continue;
        dsi = n;    /* panel is on dsi-ctrl-num 0; ignore dsi1 */
        break;
    }
    if (dsi >= 0) {
        if (dt_reg_named(f, dsi, "dsi_ctrl", &d->dsi_ctrl))
            d->dsi_ctrl = (struct dt_range){0};
        if (dt_reg_named(f, dsi, "mdp_intf_base", &d->dsi_intf))
            d->dsi_intf = (struct dt_range){0};
    }
    memcpy(d->pipes, pipe_offsets, sizeof(d->pipes));
    memcpy(d->ctls, ctl_offsets, sizeof(d->ctls));
    /* The last four entries are documented DCWB dummy mixers, not MMIO. */
    memcpy(d->mixers, mixer_offsets, sizeof(d->mixers));
    return 0;
}

struct stage { unsigned ext, shift, bits, high; };
static const struct stage stages[10] = {
    {0, 0, 3, 1}, {0, 3, 3, 4}, {0, 6, 3, 16}, {0, 26, 3, 64},
    {0, 18, 3, 1U << 16}, {0, 21, 3, 1U << 18},
    {2, 0, 4, 0}, {2, 4, 4, 0}, {4, 0, 4, 0}, {4, 4, 4, 0},
};
struct scan {
    uint32_t src, xy, out, out_xy, address, stride, format, unpack, op, secure, rect;
};
struct snapshot {
    uint32_t active[6], top, ctl, layers[6][5], mixer_size[6], mixer_op[6];
    int pipe_mixer[10];
    uint32_t pipe_stage[10];
    unsigned mask;
    struct scan pipe[10];
};
static uint32_t read_reg(const struct vela_display *d,
                          const struct vela_io *io, uint32_t off)
{
    return io->read32(io->context, (uintptr_t)d->mdp.base + off);
}
static bool valid_layout(const struct vela_display *d)
{
    return d && d->mdp.base == 0xae00000 && d->mdp.size == 0x84000 &&
        d->splash.base == 0xd5100000 && d->splash.size == 0x2b00000 &&
        !memcmp(d->pipes, pipe_offsets, sizeof(d->pipes)) &&
        !memcmp(d->ctls, ctl_offsets, sizeof(d->ctls)) &&
        !memcmp(d->mixers, mixer_offsets, sizeof(d->mixers));
}
static int take_snapshot(const struct vela_display *d,
                          const struct vela_io *io, struct snapshot *s)
{
    memset(s, 0, sizeof(*s));
    for (unsigned i = 0; i < 10; ++i) s->pipe_mixer[i] = -1;
    int chosen = -1, dsi0 = -1;
    for (unsigned c = 0; c < 6; ++c) {
        s->active[c] = read_reg(d, io, d->ctls[c] + 0xf4);
        if (!s->active[c]) continue;
        if (chosen < 0) chosen = (int)c;
        if (s->active[c] & 2U) dsi0 = (int)c;
    }
    if (chosen < 0) { return VELA_ROUTE; }
    /* Prefer the CTL containing the DSI0 interface; tolerate extra active
     * CTLs left behind by ABL. */
    s->ctl = d->ctls[dsi0 >= 0 ? dsi0 : chosen];
    /* yellow: an active CTL was selected */
    s->top = read_reg(d, io, s->ctl + 0x14);
    /* ABL may leave WB/CWB/hardware-fence bits set.  They do not invalidate
     * the DSI0 interface or the splash source surface, so do not reject them
     * for this display-only shim.  The active DSI0 CTL remains mandatory. */
    (void)read_reg(d, io, s->ctl + 0xec);
    (void)read_reg(d, io, s->ctl + 0xf0);
    (void)read_reg(d, io, s->ctl + 0x250);
    /* BIT(24) is CTL_MIXER_BORDER_OUT, a valid ABL splash configuration. */
    const uint32_t layer_mask = 0x1ffU | (1U << 24) |
        (7U << 18) | (7U << 21) | (7U << 26);
    for (unsigned m = 0; m < 6; ++m) {
        uint32_t *v = s->layers[m];
        uint32_t offsets[] = {m == 5 ? 0x24 : m * 4, 0x40 + m * 4,
                              0x70 + m * 4, 0xa0 + m * 4, 0xb8 + m * 4};
        for (unsigned j = 0; j < 5; ++j) v[j] = read_reg(d, io, s->ctl + offsets[j]);
        /* Reject unsupported layer/extension bits, but report the exact class. */
        if (v[0] & ~layer_mask) { return VELA_ROUTE; } /* orange */
        /* EXT1 may carry SM8650 stage bits not present in the SM8150-era
         * mask.  Keep decoding the known secondary stage bits and do not
         * reject the remaining bits for this display-only shim. */
        if (v[2] & ~0xffU) { return VELA_ROUTE; }       /* blue */
        if (v[3]) { return VELA_ROUTE; }                /* orange: EXT3 */
        if (v[4] & ~0xffU) { return VELA_ROUTE; }       /* magenta: EXT4 */
        bool on_mixer = false;
        for (unsigned p = 0; p < 10; ++p) {
            struct stage t = stages[p];
            unsigned stage = (v[t.ext] >> t.shift) & ((1U << t.bits) - 1);
            if (v[1] & t.high) stage |= 8;
            if (!stage) continue;
            if (s->pipe_mixer[p] >= 0) {
                /* The same SSPP may be fanned out to more than one mixer for
                 * a split display.  It still has one source surface; keep the
                 * pipe and remember the highest blend stage. */
                if (stage > s->pipe_stage[p]) s->pipe_stage[p] = stage;
                on_mixer = true;
                continue;
            }
            s->mask |= 1U << p; s->pipe_mixer[p] = (int)m;
            s->pipe_stage[p] = stage; on_mixer = true;
        }
        if (on_mixer) {
            s->mixer_op[m] = read_reg(d, io, d->mixers[m]);
            s->mixer_size[m] = read_reg(d, io, d->mixers[m] + 4);
        }
    }
    if (!s->mask) { return VELA_ROUTE; }
    /* yellow: layer/pipe composition passed */
    for (unsigned p = 0; p < 10; ++p) {
        if (!(s->mask & (1U << p))) continue;
        struct scan *v = &s->pipe[p];
        uint32_t offsets[] = {0, 8, 12, 16, 20, 36, 48, 52, 56, 112, 0x170};
        uint32_t *fields[] = {&v->src, &v->xy, &v->out, &v->out_xy, &v->address,
            &v->stride, &v->format, &v->unpack, &v->op, &v->secure, &v->rect};
        for (unsigned i = 0; i < 11; ++i) *fields[i] = read_reg(d, io, d->pipes[p] + offsets[i]);
    }
    return s->mask ? 0 : VELA_ROUTE;
}

static int pixel_format(const struct scan *s, vela_fb_format_t *format, unsigned *bytes)
{
    uint32_t value = s->format & ~256U;
    if (value == 0x236ff && s->unpack == 0x03020001) {
        *format = s->format & 256 ? VELA_FB_FORMAT_ARGB8888 : VELA_FB_FORMAT_XRGB8888;
        *bytes = 4;
    } else if (value == 0x236ff && s->unpack == 0x03010002) {
        *format = s->format & 256 ? VELA_FB_FORMAT_ABGR8888 : VELA_FB_FORMAT_XBGR8888;
        *bytes = 4;
    } else if (s->format == 0x22216 && s->unpack == 0x00010002) {
        *format = VELA_FB_FORMAT_RGB565; *bytes = 2;
    } else return VELA_FORMAT;
    return 0;
}

int vela_display_scanout(const struct vela_display *d,
                       const struct vela_io *io, struct vela_surface *surface)
{
    if (!surface) return VELA_DT_LAYOUT;
    memset(surface, 0, sizeof(*surface));
    if (!valid_layout(d) || !io || !io->read32) return VELA_DT_LAYOUT;
    struct snapshot s, again;
    int status = take_snapshot(d, io, &s);
    if (status) return status;
    vela_framebuffer_config_t parts[4] = {{0}};
    bool ubwc[4] = {false};
    unsigned count = 0, bytes = 0, ids[4];
    for (unsigned p = 0; p < 10; ++p) {
        if (!(s.mask & (1U << p))) continue;
        if (count == 4) return VELA_ROUTE;
        struct scan *v = &s.pipe[p];
        vela_framebuffer_config_t *f = &parts[count];
        if ((status = pixel_format(v, &f->format, &bytes))) {
            return status; /* red: pixel format */
        }
        /* A source surface can be rendered even when ABL positions/scales it
         * through OUT_XY/OUT_SIZE.  Only protected/compressed/multirect pipes
         * are unsafe to touch. */
        if (v->secure) {
            return VELA_ROUTE; /* cyan: secure */
        }
        if (v->rect) {
            return VELA_ROUTE; /* magenta: rect/multirect */
        }
        ubwc[count] = (v->op & 1U) != 0U;
        f->width = v->src & 0xffff; f->height = v->src >> 16;
        f->stride = v->stride & 0xffff; f->bpp = bytes * 8;
        f->render_address = (uint64_t)v->address + (v->xy & 0xffff) * bytes;
        if (!f->width || f->width > 1264 || !f->height || f->height > 2780 ||
            f->stride < ((v->xy & 0xffff) + f->width) * bytes ||
            f->render_address % bytes) {
            return VELA_BOUNDS; /* cyan: pipe bounds */
        }
        ids[count++] = p;
    }
    /* magenta: formats recognized, split/selection next */
    bool combined = false;
    unsigned selected_part = 0;
    if (count == 1) {
        if ((s.mixer_op[s.pipe_mixer[ids[0]]] & (1U << 31)) || s.pipe[ids[0]].xy)
            return VELA_ROUTE;
    } else {
        if (count == 2 && s.pipe_mixer[ids[0]] != s.pipe_mixer[ids[1]]) {
            unsigned right0 = s.mixer_op[s.pipe_mixer[ids[0]]] >> 31;
            unsigned right1 = s.mixer_op[s.pipe_mixer[ids[1]]] >> 31;
            if (right0 != right1) {
                unsigned left = right0 ? 1 : 0, right = 1 - left;
                vela_framebuffer_config_t l = parts[left], r = parts[right];
                if (!s.pipe[ids[left]].xy && l.format == r.format && l.bpp == r.bpp &&
                    l.stride == r.stride && l.height == r.height &&
                    l.render_address + l.width * (l.bpp / 8) == r.render_address) {
                    l.width += r.width; parts[0] = l; combined = true;
                    selected_part = left;
                }
            }
        }
        if (!combined) {
            /* Multiple pipes on one mixer (typically background + splash):
             * choose the highest blend stage, then the largest area. */
            unsigned best = 0;
            uint64_t best_area = (uint64_t)parts[0].width * parts[0].height;
            for (unsigned i = 1; i < count; ++i) {
                uint64_t area = (uint64_t)parts[i].width * parts[i].height;
                if (s.pipe_stage[ids[i]] > s.pipe_stage[ids[best]] ||
                    (s.pipe_stage[ids[i]] == s.pipe_stage[ids[best]] && area > best_area)) {
                    best = i; best_area = area;
                }
            }
            selected_part = best;
        }
    }
    vela_framebuffer_config_t selected_fb =
        combined ? parts[0] : parts[selected_part];
    int second_part = -1;
    if (!combined) {
        /* A left/right split can expose two same-stage pipes.  Render the
         * second one as a separate segment; no assumption about contiguity. */
        for (unsigned i = 0; i < count; ++i) {
            if (i == selected_part) continue;
            if (s.pipe_stage[ids[i]] == s.pipe_stage[ids[selected_part]] &&
                parts[i].format == selected_fb.format &&
                parts[i].bpp == selected_fb.bpp &&
                parts[i].stride == selected_fb.stride &&
                parts[i].height == selected_fb.height &&
                parts[i].width + selected_fb.width <= 1264) {
                second_part = (int)i;
                break;
            }
        }
    }
    vela_framebuffer_config_t *f = &selected_fb;
    f->buffer_size = (size_t)f->stride * f->height;
    if (!f->width || f->width > 1264 || !f->height || f->height > 2780 ||
        f->width * (f->bpp / 8) > f->stride ||
        !dt_contains(d->splash, f->render_address, f->buffer_size)) return VELA_BOUNDS;
    bool second_combined = false;
    if (second_part >= 0) {
        vela_framebuffer_config_t *f2 = &parts[second_part];
        f2->buffer_size = (size_t)f2->stride * f2->height;
        if (!f2->width || f2->width > 1264 || !f2->height || f2->height > 2780 ||
            f2->width * (f2->bpp / 8) > f2->stride ||
            !dt_contains(d->splash, f2->render_address, f2->buffer_size))
            second_part = -1;
        else {
            /* Experimental: never write the second buffer.  If the left
             * surface's stride can hold the full panel width, draw one full
             * frame and let both split pipes fetch from it; otherwise draw
             * only the left segment.  Both pipes are linearized in present. */
            if (f->stride >= 1264U * (f->bpp / 8)) {
                f->width = 1264;
                f->buffer_size = (size_t)f->stride * f->height;
            }
            second_combined = true;
        }
    }
    status = take_snapshot(d, io, &again);
    if (status || memcmp(&s, &again, sizeof(s))) return VELA_UNSTABLE;
    /* dark: full scanout validation passed (menu background) */
    surface->framebuffer = *f;
    surface->ctl = d->mdp.base + s.ctl; surface->top = s.top;
    surface->sspp = d->mdp.base + d->pipes[ids[selected_part]];
    surface->ubwc = ubwc[selected_part];
    surface->flush_mask = 1U << 30; /* DSI0 interface flush */
    if (ids[selected_part] < 10)
        surface->flush_mask |= 1U << pipe_flush_bits[ids[selected_part]];
    int selected_mixer = s.pipe_mixer[ids[selected_part]];
    if (selected_mixer >= 0 && selected_mixer < 6)
        surface->flush_mask |= 1U << mixer_flush_bits[selected_mixer];
    if (second_part >= 0) {
        surface->framebuffer2 = parts[second_part];
        surface->sspp2 = d->mdp.base + d->pipes[ids[second_part]];
        surface->ubwc2 = ubwc[second_part];
        surface->has_second = true;
        surface->second_combined = second_combined;
        if (ids[second_part] < 10)
            surface->flush_mask |= 1U << pipe_flush_bits[ids[second_part]];
        int second_mixer = s.pipe_mixer[ids[second_part]];
        if (second_mixer >= 0 && second_mixer < 6)
            surface->flush_mask |= 1U << mixer_flush_bits[second_mixer];
    }
    return 0;
}

int vela_display_linearize(const struct vela_display *d,
                         const struct vela_io *io,
                         struct vela_surface *s)
{
    if (!d || !io || !io->read32 || !io->write32 || !s || !s->sspp)
        return VELA_ROUTE;
    if (s->ubwc) {
        uint32_t format = io->read32(io->context, s->sspp + 0x30);
        uint32_t op = io->read32(io->context, s->sspp + 0x38);
        s->sspp_format = format;
        s->sspp_op = op;
        s->sspp_multirect = io->read32(io->context, s->sspp + 0x44);
        s->have_sspp_state = true;
        io->write32(io->context, s->sspp + 0x30, format & ~(3U << 30));
        io->write32(io->context, s->sspp + 0x38, op & ~1U);
        io->write32(io->context, s->sspp + 0x44, 0);
        s->linearized = true;
    }
    if (s->has_second && s->ubwc2 && s->sspp2) {
        uint32_t format = io->read32(io->context, s->sspp2 + 0x30);
        uint32_t op = io->read32(io->context, s->sspp2 + 0x38);
        s->sspp2_format = format;
        s->sspp2_op = op;
        s->sspp2_multirect = io->read32(io->context, s->sspp2 + 0x44);
        s->have_sspp_state = true;
        io->write32(io->context, s->sspp2 + 0x30, format & ~(3U << 30));
        io->write32(io->context, s->sspp2 + 0x38, op & ~1U);
        io->write32(io->context, s->sspp2 + 0x44, 0);
        s->linearized = true;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    return 0;
}

int vela_display_present(const struct vela_display *d,
                       const struct vela_io *io, const struct vela_surface *s)
{
    if (!s) return VELA_DT_LAYOUT;
    int status = 0;
    if (!s->linearized) {
        struct vela_surface current;
        status = vela_display_scanout(d, io, &current);
        if (!status && (current.ctl != s->ctl || current.top != s->top ||
            memcmp(&current.framebuffer, &s->framebuffer, sizeof(s->framebuffer))))
            status = VELA_UNSTABLE;
    }
    if (status) return status;
    if (s->linearized && s->flush_mask) {
        if (!io->write32) return VELA_ROUTE;
        io->write32(io->context, s->ctl + 0x18, s->flush_mask);
        __asm__ volatile("dsb sy" ::: "memory");
    }
    /* Leave ABL's continuous scanout running.  A one-shot CTL_START latches
     * a single frame and starves later framebuffer writes, which is exactly
     * what kept UEFI's console invisible.  CTL_FLUSH above is enough for the
     * SDE to pick up the linear format and new pixels. */
    return 0;
}
