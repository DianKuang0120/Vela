#pragma once

#include <stdint.h>

/* Read the PMK8350 RTC seconds counter and add the Android ATS offset.
 * The offset is the 64-bit millisecond value from /persist/time/ats_2,
 * as used by TWRP/OrangeFox.  Returns 0 and a Unix timestamp, or negative
 * when the RTC/SPMI access fails. */
int vela_rtc_read(uint64_t offset_ms, uint32_t *unix_seconds);
