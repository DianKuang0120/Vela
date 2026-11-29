/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Minimal PMIC arbiter observer read used by the Ace 5 key input.
 *
 * Addresses/derivation are taken from the real firmware DT
 * (fwdt.dtb, sha256 3a6ae39a2014077f0a1a0024383216acb5c48bc0b1c853ae9ecb8d2489fe0758):
 *
 *   qcom,spmi@c42d000 reg-names "cnfg","core","chnls","obsrvr","intr"
 *     core   0x0c400000 + 0x3000
 *     obsrvr 0x0c440000 + 0x80000
 *     chnls  0x0c500000 + 0x400000
 *   qcom,ee = 0
 *   pm8550@1 (SID 1) pinctrl@8800 gpio6 -> RT_STS 0x8800 + 5*0x100 + 0x10
 *            = 0x8D10, GPIO_ACTIVE_LOW
 *
 * The arbiter version is read from core+0.  Only the observer path needed to
 * sample one byte is implemented; no CrDK, locks, interrupts or clocks.
 */
#include <pmic_key.h>

#include <stddef.h>

/* mmu.c keeps its global configure_default() through --gc-sections even though
 * Vela calls vela_mmu_configure() directly.  Satisfy the two runtime
 * lookups it references; configure_default is never called here. */
struct vela_resources;
struct vela_resources *vela_resources_get(void) { return 0; }
uint64_t vela_console_base(void) { return 0; }
size_t vela_console_size(void) { return 0; }

/* dt/keys.c consults the TLMM provider first.  Vela has no TLMM driver,
 * so report "not mine" and let the adapter fall through to the PMIC SPMI
 * GPIO path that the volume button actually uses on giulia. */
int vela_dt_gpio(const void *fdt, int provider, uint32_t pin,
                  uintptr_t *address, const char *function, uint32_t *mux)
{
    (void)fdt; (void)provider; (void)pin;
    (void)address; (void)function; (void)mux;
    return -1;
}

#define ARB_CMD       0x00u
#define ARB_STATUS    0x08u
#define ARB_WDATA0    0x10u
#define ARB_WDATA1    0x14u
#define ARB_RDATA0    0x18u
#define ARB_RDATA1    0x1cu
#define ARB_REG_VER   0x0000u
#define ARB_REG_FEAT  0x0004u
#define ARB_OP_WRITEL 0u
#define ARB_OP_READL  1u

#define VERSION_MIN_V2  0x20010000u
#define VERSION_MIN_V3  0x30000000u
#define VERSION_MIN_V5  0x50000000u
#define VERSION_MIN_V7  0x70000000u
#define VERSION_MIN_V8  0x80000000u

struct vela_arb {
    uintptr_t core, obs, chnls;
    unsigned ee;
    unsigned apid_count;
    unsigned max_periphs;
    unsigned map_base;
    unsigned obs_stride;
    unsigned obs_ee_stride;
    unsigned write_stride;
    unsigned write_ee_stride;
};

static struct vela_arb g_arb;

static inline uint32_t arb_rd(uintptr_t address)
{
    __asm__ volatile("dsb sy" ::: "memory");
    uint32_t value = *(volatile uint32_t *)address;
    __asm__ volatile("dsb sy" ::: "memory");
    return value;
}

static inline void arb_wr(uintptr_t address, uint32_t value)
{
    __asm__ volatile("dsb sy" ::: "memory");
    *(volatile uint32_t *)address = value;
    __asm__ volatile("dsb sy" ::: "memory");
}

int vela_spmi_key_init(uintptr_t core, uintptr_t obs, uintptr_t chnls,
                        unsigned ee)
{
    if (!core || !obs) return -1;
    g_arb.chnls = chnls;
    g_arb.core = core;
    g_arb.obs = obs;
    g_arb.ee = ee;

    uint32_t version = arb_rd(core + ARB_REG_VER);
    if (version >= VERSION_MIN_V7 && version < VERSION_MIN_V8) {
        /* v7: map at core+0x2000, 0x20 per APID observer channel. */
        g_arb.max_periphs = 1024;
        g_arb.map_base = 0x2000;
        g_arb.obs_stride = 0x20;
        g_arb.obs_ee_stride = 0x8000;
        g_arb.write_stride = 0x1000;
        g_arb.write_ee_stride = 0;
    } else if (version >= VERSION_MIN_V5 && version < VERSION_MIN_V7) {
        g_arb.max_periphs = 512;
        g_arb.map_base = 0x900;
        g_arb.obs_stride = 0x80;
        g_arb.obs_ee_stride = 0x10000;
        g_arb.write_stride = 0x10000;
        g_arb.write_ee_stride = 0;
    } else if (version >= VERSION_MIN_V2 && version < VERSION_MIN_V5) {
        /* v2/v3: map at core+0x800, 0x8000 per APID observer channel. */
        g_arb.max_periphs = 512;
        g_arb.map_base = 0x800;
        g_arb.obs_stride = 0x8000;
        g_arb.obs_ee_stride = 0x1000;
        g_arb.write_stride = 0x8000;
        g_arb.write_ee_stride = 0x1000;
    } else {
        return -1;
    }

    g_arb.apid_count = arb_rd(core + ARB_REG_FEAT) & 0x3ffu;
    if (!g_arb.apid_count || g_arb.apid_count > g_arb.max_periphs)
        return -1;
    return 0;
}

static int arb_find_apid(unsigned ppid, unsigned *apid)
{
    for (unsigned index = 0; index < g_arb.apid_count; ++index) {
        uint32_t entry = arb_rd(g_arb.core + g_arb.map_base + 4u * index);
        if (!entry) continue;
        /* v5/v7 layout: PPID in bits 19:8. */
        if (((entry >> 8) & 0xfffu) == ppid) {
            *apid = index;
            return 0;
        }
    }
    return -1;
}

int vela_spmi_read8(uint8_t sid, uint16_t address, uint8_t *value)
{
    if (!g_arb.core || !value) return -1;

    unsigned ppid = ((unsigned)sid << 8) | (address >> 8);
    unsigned apid;
    if (arb_find_apid(ppid, &apid)) return -1;

    uintptr_t channel = g_arb.obs + g_arb.obs_ee_stride * g_arb.ee +
                        g_arb.obs_stride * apid;
    uint32_t command = (ARB_OP_READL << 27) | (((uint32_t)address & 0xffu) << 4);
    arb_wr(channel + ARB_CMD, command);

    for (unsigned spin = 0; spin < 2000; ++spin) {
        uint32_t status = arb_rd(channel + ARB_STATUS);
        if (status & 1u) {
            if (status & ((1u << 1) | (1u << 2) | (1u << 3)))
                return -1;
            *value = (uint8_t)(arb_rd(channel + ARB_RDATA0) & 0xffu);
            return 0;
        }
    }
    return -1;
}

int vela_spmi_write8(uint8_t sid, uint16_t address, uint8_t value)
{
    if (!g_arb.chnls || !g_arb.write_stride) return -1;

    unsigned ppid = ((unsigned)sid << 8) | (address >> 8);
    unsigned apid;
    if (arb_find_apid(ppid, &apid)) return -1;

    uintptr_t channel = g_arb.chnls +
                        g_arb.write_ee_stride * g_arb.ee +
                        g_arb.write_stride * apid;
    uint32_t command = (ARB_OP_WRITEL << 27) |
                       (((uint32_t)address & 0xffu) << 4);
    arb_wr(channel + ARB_WDATA0, value);
    arb_wr(channel + ARB_CMD, command);

    for (unsigned spin = 0; spin < 2000; ++spin) {
        uint32_t status = arb_rd(channel + ARB_STATUS);
        if (status & 1u) {
            if (status & ((1u << 1) | (1u << 2) | (1u << 3)))
                return -1;
            return 0;
        }
    }
    return -1;
}

int vela_spmi_read_block(uint8_t sid, uint16_t address, uint8_t *buffer,
                          size_t length)
{
    if (!g_arb.core || !buffer || !length || length > 8) return -1;

    unsigned ppid = ((unsigned)sid << 8) | (address >> 8);
    unsigned apid;
    if (arb_find_apid(ppid, &apid)) return -1;

    uintptr_t channel = g_arb.obs + g_arb.obs_ee_stride * g_arb.ee +
                        g_arb.obs_stride * apid;
    uint32_t command = (ARB_OP_READL << 27) |
                       (((uint32_t)address & 0xffu) << 4) |
                       ((uint32_t)length - 1U);
    arb_wr(channel + ARB_CMD, command);

    for (unsigned spin = 0; spin < 2000; ++spin) {
        uint32_t status = arb_rd(channel + ARB_STATUS);
        if (status & 1u) {
            if (status & ((1u << 1) | (1u << 2) | (1u << 3)))
                return -1;
            uint32_t data0 = arb_rd(channel + ARB_RDATA0);
            uint32_t data1 = length > 4 ? arb_rd(channel + ARB_RDATA1) : 0;
            for (size_t i = 0; i < length; ++i) {
                uint32_t word = i < 4 ? data0 : data1;
                buffer[i] = (uint8_t)(word >> (8 * (i & 3U)));
            }
            return 0;
        }
    }
    return -1;
}

int vela_spmi_write_block(uint8_t sid, uint16_t address,
                           const uint8_t *buffer, size_t length)
{
    if (!g_arb.chnls || !g_arb.write_stride || !buffer ||
        !length || length > 8)
        return -1;

    unsigned ppid = ((unsigned)sid << 8) | (address >> 8);
    unsigned apid;
    if (arb_find_apid(ppid, &apid)) return -1;

    uintptr_t channel = g_arb.chnls +
                        g_arb.write_ee_stride * g_arb.ee +
                        g_arb.write_stride * apid;
    uint32_t data0 = 0;
    uint32_t data1 = 0;
    for (size_t i = 0; i < length; ++i) {
        if (i < 4) data0 |= (uint32_t)buffer[i] << (8 * i);
        else data1 |= (uint32_t)buffer[i] << (8 * (i - 4));
    }
    arb_wr(channel + ARB_WDATA0, data0);
    if (length > 4) arb_wr(channel + ARB_WDATA1, data1);

    uint32_t command = (ARB_OP_WRITEL << 27) |
                       (((uint32_t)address & 0xffu) << 4) |
                       ((uint32_t)length - 1U);
    arb_wr(channel + ARB_CMD, command);

    for (unsigned spin = 0; spin < 2000; ++spin) {
        uint32_t status = arb_rd(channel + ARB_STATUS);
        if (status & 1u) {
            if (status & ((1u << 1) | (1u << 2) | (1u << 3)))
                return -1;
            return 0;
        }
    }
    return -1;
}
