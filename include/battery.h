#pragma once

#include <stdint.h>

/* Read the PM8550B VBAT_SNS channel through the PMK8550 ADC5 Gen3 block.
 * Returns 0 and fills millivolts/percent, or a negative value when the
 * PMIC does not answer. */
int vela_battery_read(uint32_t *millivolts, uint32_t *percent,
                       int32_t mv_offset);
