#pragma once

#include <stddef.h>
#include <stdint.h>

#define VELA_MMU_MAX_EXTRA_REGIONS 100U

typedef enum {
    VELA_MMU_NORMAL_WB = 0,
    VELA_MMU_NORMAL_NC,
    VELA_MMU_DEVICE,
} vela_mmu_memory_type_t;

enum {
    VELA_MMU_READ = 1U << 0,
    VELA_MMU_WRITE = 1U << 1,
    VELA_MMU_EXECUTE = 1U << 2,
};

typedef struct {
    uint64_t base;
    uint64_t size;
    vela_mmu_memory_type_t type;
    uint32_t permissions;
} vela_mmu_region_t;

typedef struct {
    const void *fdt;
    uint64_t framebuffer_base;
    uint64_t framebuffer_size;
    uint64_t uefi_base;
    uint64_t uefi_size;
    const vela_mmu_region_t *extra_regions;
    size_t extra_region_count;
} vela_mmu_config_t;

int vela_mmu_configure(const vela_mmu_config_t *config);
int vela_mmu_configure_default(const void *fdt);
int vela_mmu_enable_current_cpu(void);
int vela_mmu_enable_secondary(uint64_t entry_el);
int vela_mmu_is_enabled(void);
uint64_t vela_mmu_entry_el(void);
uint64_t vela_mmu_root_table(void);
int vela_mmu_prepare_handoff(void);
void vela_mmu_cpu_off_prepare(void);

/* Compatibility entry used by the existing main path. */
void _arm64_mmu_setup(void);
