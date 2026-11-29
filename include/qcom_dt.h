/* SPDX-License-Identifier: MIT */
#pragma once
#include <dt.h>
#include <Library/spmi.h>
#include <Library/cr_resources.h>
#include <framebuffer.h>
#include <mmu.h>
#define VELA_SPMI_MAX 4
#define VELA_RESOURCE_MAX 96
struct vela_spmi_resource { int node; SpmiDeviceContext controller; };
struct vela_touch_resource {
    int node;
    uint16_t address;
    uint8_t generation;
    uint32_t width, height;
    bool flip_x, flip_y;
    char rail_names[2][9];
    struct CrQupResources qup;
};
struct vela_resources {
    const void *fdt;
    struct vela_spmi_resource spmi[VELA_SPMI_MAX];
    unsigned spmi_count;
    struct vela_touch_resource touch;
    vela_framebuffer_config_t framebuffer;
    /* Free display-reservation memory past the scanout frame (or the
     * Kconfig test window) for the UI's font and background textures. */
    struct dt_range ui_scratch;
    vela_mmu_region_t mappings[VELA_RESOURCE_MAX];
    size_t mapping_count;
    int spmi_status, touch_status, splash_status;
};
int vela_resources_init(const void *fdt, size_t available);
struct vela_resources *vela_resources_get(void);
int vela_dt_spmi(const void *fdt, struct vela_resources *resources);
int vela_dt_spmi_identity(const void *fdt, int node, uint8_t *controller,
                           uint8_t *bus, uint8_t *sid);
int vela_dt_touch(const void *fdt, struct vela_touch_resource *touch);
int vela_dt_gpio(const void *fdt, int provider, uint32_t pin,
                  uintptr_t *address, const char *function, uint32_t *mux);
int vela_dt_splash_reservation(const void *fdt, struct dt_range *memory, bool *no_map);
int vela_dt_splash(const void *fdt, const struct CrIo *io,
                    vela_framebuffer_config_t *framebuffer,
                    vela_mmu_region_t *mmio);
int vela_resource_map(struct vela_resources *r, uint64_t base, uint64_t size,
                       vela_mmu_memory_type_t type, uint32_t permissions);

int vela_dt_spmi_reg(const void *fdt, int node, uint16_t *offset);

unsigned vela_dt_soc(const void *fdt, int provider);
