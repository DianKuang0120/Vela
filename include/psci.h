#pragma once

#include <stdint.h>

typedef enum {
    VELA_PSCI_CONDUIT_NONE = 0,
    VELA_PSCI_CONDUIT_SMC,
    VELA_PSCI_CONDUIT_HVC,
} vela_psci_conduit_t;

enum {
    VELA_PSCI_SUCCESS = 0,
    VELA_PSCI_NOT_SUPPORTED = -1,
    VELA_PSCI_INVALID_PARAMETERS = -2,
    VELA_PSCI_DENIED = -3,
    VELA_PSCI_ALREADY_ON = -4,
    VELA_PSCI_ON_PENDING = -5,
    VELA_PSCI_INTERNAL_FAILURE = -6,
    VELA_PSCI_NOT_PRESENT = -7,
    VELA_PSCI_DISABLED = -8,
    VELA_PSCI_INVALID_ADDRESS = -9,
};

enum {
    VELA_PSCI_AFFINITY_ON = 0,
    VELA_PSCI_AFFINITY_OFF = 1,
    VELA_PSCI_AFFINITY_ON_PENDING = 2,
};

int vela_psci_init(const void *fdt);
vela_psci_conduit_t vela_psci_conduit(void);
uint32_t vela_psci_version(void);

int64_t vela_psci_call(
    uint32_t function_id, uint64_t arg0, uint64_t arg1, uint64_t arg2);
int64_t vela_psci_features(uint32_t function_id);
int64_t vela_psci_cpu_on(
    uint64_t target_mpidr, uintptr_t entry_point, uintptr_t context_id);
int64_t vela_psci_cpu_off(void);
int64_t vela_psci_affinity_info(uint64_t target_mpidr, uint32_t level);
void vela_psci_system_off(void) __attribute__((noreturn));

/* Weak architecture calls let host tests replace the firmware conduit. */
int64_t vela_psci_arch_smc(
    uint64_t function_id, uint64_t arg0, uint64_t arg1, uint64_t arg2);
int64_t vela_psci_arch_hvc(
    uint64_t function_id, uint64_t arg0, uint64_t arg1, uint64_t arg2);
