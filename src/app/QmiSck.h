#pragma once
// QMI SCK rules: the one place that says which divider a flash / PSRAM limit
// (Options > Overclock, Config::max_flash_freq / max_psram_freq) gives at a clk_sys.
// main.cpp programs the QMI with them (flash_timing_for, psram_retiming) and the
// menu labels its rows with them, so a row shows the SCK the board will really run.
//
// The QMI divides clk_sys by a whole number: the smallest divider that keeps SCK at
// or under the limit, never 1 above 100 MHz. A limit is therefore not a clock
// (504 MHz: 66 -> 63, 84/100 -> 84, 133/166 -> 126; 378 MHz: 84 -> 75.6, 100 -> 94.5).
#include <stdint.h>

// Hard ceiling on the butter PSRAM SCK, whatever the menu's 166 says: the highest
// SCK hw-proven on these APS6404s is 135 MHz (540 / 4); 168 (504 / 3) failed. At
// every other clock the menu limit already lands lower (252/378/504 -> 126, 540 -> 135);
// it only bites at 630, where /4 would be 157.5 MHz - /5 = 126 instead.
#define PSRAM_QMI_SCK_HW_MAX_MHZ 135

static inline uint32_t qmi_flash_clkdiv(uint32_t clk_hz, uint32_t limit_mhz) {
    const uint32_t lim = (limit_mhz ? limit_mhz : 1u) * 1000000u;
    uint32_t d = (clk_hz + lim - 1u) / lim;
    if (d < 1u) d = 1u;
    if (d == 1u && clk_hz > 100000000u) d = 2u;
    return d;
}

static inline uint32_t qmi_psram_clkdiv(uint32_t clk_hz, uint32_t limit_mhz) {
    if (limit_mhz > PSRAM_QMI_SCK_HW_MAX_MHZ) limit_mhz = PSRAM_QMI_SCK_HW_MAX_MHZ;
    return qmi_flash_clkdiv(clk_hz, limit_mhz);    // same divider rule under the ceiling
}

// The SCK (kHz) a limit gives at a CPU clock (MHz): the menu's row labels.
static inline uint32_t qmi_flash_sck_khz(uint32_t cpu_mhz, uint32_t limit_mhz) {
    return cpu_mhz * 1000u / qmi_flash_clkdiv(cpu_mhz * 1000000u, limit_mhz);
}
static inline uint32_t qmi_psram_sck_khz(uint32_t cpu_mhz, uint32_t limit_mhz) {
    return cpu_mhz * 1000u / qmi_psram_clkdiv(cpu_mhz * 1000000u, limit_mhz);
}

// "126 MHz" / "100.8 MHz": one decimal only when it is not zero.
#include <stdio.h>
static inline int qmi_khz_str(char* buf, unsigned sz, uint32_t khz) {
    if (khz % 1000u >= 100u)
        return snprintf(buf, sz, "%u.%u MHz", (unsigned)(khz / 1000u), (unsigned)(khz % 1000u / 100u));
    return snprintf(buf, sz, "%u MHz", (unsigned)(khz / 1000u));
}
