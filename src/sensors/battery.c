/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Minimal PMK8550 ADC5 Gen3 read for the Ace 5 battery menu indicator.
 *
 * The register sequence follows the mainline qcom-spmi-adc5-gen3 driver:
 * poll the PBS handshake, program the SDAM block, request an immediate
 * conversion, poll EOC and read CH_DATA0.  Channels are addressed by a
 * virtual SID: PM8550B is SID 7 and VBAT_SNS_QBG is channel 0x8f.
 */
#include <battery.h>
#include <pmic_key.h>

#define VADC_SID          0U
#define VADC_BASE         0x9000U
#define VADC_HS           0x45U
#define VADC_STATUS1      0x46U
#define VADC_EOC_STS      0x4aU
#define VADC_EOC_CLR      0x4bU
#define VADC_SID_REG      0x4fU
#define VADC_PERPH_CH     0x50U
#define VADC_CONV_REQ     0xe5U
#define VADC_CH_DATA0     0x5cU

#define ADC_HANDSHAKE_READY 1U
#define ADC_EOC             1U
#define ADC_CONV_FAULT      0x80U
#define ADC_USR_DATA_CHECK  0xffffU
#define PM8550B_SID         7U
#define VBAT_SNS_CHANNEL    0x8fU

static void battery_delay_us(uint32_t microseconds)
{
    uint64_t frequency;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    if (!frequency) {
        for (volatile uint32_t i = 0; i < microseconds * 32U; ++i) { }
        return;
    }
    uint64_t start;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(start));
    uint64_t ticks = (frequency * microseconds) / 1000000ULL;
    uint64_t now;
    do {
        __asm__ volatile("mrs %0, cntpct_el0" : "=r"(now));
    } while (now - start < ticks);
}

static int vadc_read8(uint8_t offset, uint8_t *value)
{
    return vela_spmi_read8(VADC_SID, (uint16_t)(VADC_BASE + offset), value);
}

static int vadc_write8(uint8_t offset, uint8_t value)
{
    return vela_spmi_write8(VADC_SID, (uint16_t)(VADC_BASE + offset), value);
}

static uint32_t battery_percent(uint32_t millivolts)
{
    static const struct {
        uint16_t millivolts;
        uint8_t percent;
    } curve[] = {
        {4350, 100}, {4250, 95}, {4150, 88}, {4050, 80}, {3950, 70},
        {3850, 58},  {3750, 45}, {3650, 32}, {3600, 24}, {3550, 16},
        {3500, 8},   {3400, 0},
    };
    if (millivolts >= curve[0].millivolts) return 100;
    for (unsigned i = 1; i < sizeof(curve) / sizeof(curve[0]); ++i) {
        if (millivolts >= curve[i].millivolts) {
            uint32_t high = curve[i - 1].millivolts;
            uint32_t low = curve[i].millivolts;
            uint32_t high_pct = curve[i - 1].percent;
            uint32_t low_pct = curve[i].percent;
            uint32_t span = high - low;
            return low_pct + (millivolts - low) * (high_pct - low_pct) / span;
        }
    }
    return 0;
}

int vela_battery_read(uint32_t *millivolts, uint32_t *percent,
                       int32_t mv_offset)
{
    if (!millivolts || !percent) return -1;

    uint8_t handshake = 0;
    uint8_t request = 1;
    unsigned spin;
    for (spin = 0; spin < 150; ++spin) {
        if (vadc_read8(VADC_HS, &handshake) ||
            vadc_read8(VADC_CONV_REQ, &request))
            return -1;
        if ((handshake & ADC_HANDSHAKE_READY) && !(request & 1U))
            break;
        battery_delay_us(100);
    }
    if (spin == 150) return -1;

    /* Clear any stale EOC before programming the new channel. */
    (void)vadc_write8(VADC_EOC_CLR, 1U);

    uint8_t config[7];
    if (vela_spmi_read_block(VADC_SID,
                              (uint16_t)(VADC_BASE + VADC_SID_REG),
                              config, sizeof(config)))
        return -1;

    config[0] = PM8550B_SID;
    config[1] = 0x80U;                 /* conversion request, channel 0 */
    config[2] = 0x01U;                 /* immediate conversion */
    /* Absolute calibration + default 1360-sample decimation.  The mainline
     * driver leaves DIG_PARAM=0x28 for this channel; 0x00 (NO_CAL) gives a
     * badly high battery voltage. */
    config[3] &= (uint8_t)~0x3cU;
    config[3] |= 0x28U;
    config[4] |= 0x80U;                /* fast average enable */
    config[5] = VBAT_SNS_CHANNEL;
    config[6] = 0;                     /* default hardware settle index */
    if (vela_spmi_write_block(VADC_SID,
                               (uint16_t)(VADC_BASE + VADC_SID_REG),
                               config, sizeof(config)))
        return -1;

    if (vadc_write8(VADC_CONV_REQ, 1U)) return -1;

    uint8_t status = 0;
    uint8_t eoc = 0;
    for (spin = 0; spin < 150; ++spin) {
        if (vadc_read8(VADC_STATUS1, &status) ||
            vadc_read8(VADC_EOC_STS, &eoc))
            return -1;
        if (status & ADC_CONV_FAULT) return -1;
        if (eoc & ADC_EOC) break;
        battery_delay_us(1000);
    }
    if (spin == 150) return -1;

    uint8_t data[2];
    if (vela_spmi_read_block(VADC_SID,
                              (uint16_t)(VADC_BASE + VADC_CH_DATA0),
                              data, sizeof(data)))
        return -1;
    uint16_t code = (uint16_t)(data[0] | ((uint16_t)data[1] << 8));
    if (!code || code == ADC_USR_DATA_CHECK) return -1;

    /* Follow the mainline status_clear sequence. */
    (void)vadc_write8(VADC_EOC_CLR, 1U);
    (void)vadc_write8(VADC_PERPH_CH, 0U);
    (void)vadc_write8(VADC_CONV_REQ, 1U);

    /* VBAT_SNS uses the 1/3 pre-scaler and the 0x70e4 full-scale code
     * against a 1.875 V reference. */
    int32_t mv = (int32_t)((uint64_t)code * 1875U * 3U / 0x70e4U) +
                 mv_offset;
    if (mv < 0) mv = 0;
    *millivolts = (uint32_t)mv;
    *percent = battery_percent((uint32_t)mv);
    return 0;
}
