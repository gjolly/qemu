/*
 * ESP32-S2 RTC_CNTL (RTC block controller) device
 *
 * Copyright (c) 2024 Espressif Systems (Shanghai) Co. Ltd.
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 *
 * A single-core version of the ESP32-S3 RTC_CNTL model (esp32s3_rtc_cntl.c),
 * registered under its own type. Differences taken from ESP-IDF 5.5
 * (soc/esp32s2/register/soc/rtc_cntl_reg.h):
 *
 *  - only one CPU: SW_APPCPU_RST / SW_STALL_APPCPU_C0 do not exist;
 *  - SW_CPU_STALL_REG is at 0xB8 instead of 0xBC;
 *  - there is no APPCPU stall request.
 *
 * The RTC time, the clock-selection mirror, the store registers and the
 * SW reset / stall hand-off work like on the S3, which is the part the ROM
 * and ESP-IDF's esp_restart() use.
 */
#pragma once

#include "hw/hw.h"
#include "hw/sysbus.h"
#include "hw/registerfields.h"
/*
 * The register layout is shared with the S3 model, whose header no longer
 * pulls in esp32s3_reg.h: the S2 base addresses (EXTMEM at 0x61800000, not
 * the S3's 0x600C4000) stay the ones in effect.
 */
#include "hw/misc/esp32s2_reg.h"
#include "hw/misc/esp32s3_rtc_cntl.h"

#define TYPE_ESP32S2_RTC_CNTL "misc.esp32s2.rtc_cntl"
#define ESP32S2_RTC_CNTL(obj) OBJECT_CHECK(Esp32s2RtcCntlState, (obj), TYPE_ESP32S2_RTC_CNTL)

#define ESP32S2_RTC_CNTL_SW_CPU_STALL 0xb8
#define ESP32S2_RTC_CNTL_SCRATCH_REG_COUNT 8

typedef struct Esp32s2RtcCntlState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq dig_reset_req;
    qemu_irq cpu_reset_req;
    qemu_irq cpu_stall_req;
    qemu_irq clk_update;
    bool cpu_stall;

    Esp32s3SocClkSel soc_clk;
    Esp32s3FastClkSel rtc_fastclk;
    uint32_t rtc_fastclk_freq;
    Esp32s3SlowClkSel rtc_slowclk;
    uint32_t rtc_slowclk_freq;
    int64_t time_base_ns;

    uint32_t options0_reg;
    uint64_t time_reg;
    uint32_t sw_cpu_stall_reg;
    uint32_t scratch_reg[ESP32S2_RTC_CNTL_SCRATCH_REG_COUNT];
    Esp32s3ResetCause reset_cause;
    bool stat_vector_sel;
} Esp32s2RtcCntlState;
