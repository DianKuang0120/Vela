#pragma once

#include <stddef.h>
#include <stdint.h>

/* Self-contained PMIC-arbiter read for the Ace 5 volume key.
 * No CrDK linkage: core/obsrvr/chnls bases come from the firmware DT.
 * Returns 1 when pressed, 0 when released, -1 on error. */
int vela_spmi_key_init(uintptr_t core, uintptr_t obs, uintptr_t chnls,
                        unsigned ee);
/* Read one SPMI register byte (SID + 16-bit address). */
int vela_spmi_read8(uint8_t sid, uint16_t address, uint8_t *value);
/* Write one SPMI register byte through the arbiter RW channel. */
int vela_spmi_write8(uint8_t sid, uint16_t address, uint8_t value);
/* Multi-byte transfers (1..8 bytes) matching the PMIC arbiter command. */
int vela_spmi_read_block(uint8_t sid, uint16_t address, uint8_t *buffer,
                          size_t length);
int vela_spmi_write_block(uint8_t sid, uint16_t address,
                           const uint8_t *buffer, size_t length);
