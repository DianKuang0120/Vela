/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * PMK8350 RTC read plus the Qualcomm ATS offset.
 *
 * TWRP/OrangeFox read /persist/time/ats_2 (a little-endian 64-bit
 * millisecond offset) and add offset/1000 to the RTC's since_epoch value.
 * The raw PMK8350 counter is not Unix time (it starts around 1970-01-23 on
 * this firmware), so the ATS offset is what makes the clock meaningful.
 */
#include <rtc.h>
#include <pmic_key.h>

#define PMK8550_SID  0U
#define RTC_SECONDS  0x6148U

int vela_rtc_read(uint64_t offset_ms, uint32_t *unix_seconds)
{
    if (!unix_seconds) return -1;

    uint8_t value[4];
    uint8_t lsb;
    unsigned attempt;
    for (attempt = 0; attempt < 4; ++attempt) {
        for (unsigned i = 0; i < sizeof(value); ++i)
            if (vela_spmi_read8(PMK8550_SID,
                                 (uint16_t)(RTC_SECONDS + i), &value[i]))
                return -1;
        /* Re-read the LSB; a change means the counter carried mid-read. */
        if (vela_spmi_read8(PMK8550_SID, RTC_SECONDS, &lsb)) return -1;
        if (lsb >= value[0]) break;
    }
    if (attempt == 4) return -1;

    uint32_t raw = (uint32_t)value[0] |
                   ((uint32_t)value[1] << 8) |
                   ((uint32_t)value[2] << 16) |
                   ((uint32_t)value[3] << 24);
    uint64_t seconds = (uint64_t)raw + offset_ms / 1000U;
    if (seconds > UINT32_MAX) return -1;
    *unix_seconds = (uint32_t)seconds;
    return 0;
}
