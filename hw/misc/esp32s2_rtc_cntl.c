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
 * which this follows register by register. The ESP32-S2 differences taken
 * from ESP-IDF 5.5 (soc/esp32s2/register/soc/rtc_cntl_reg.h) are:
 *
 *  - only one CPU: SW_APPCPU_RST / SW_STALL_APPCPU_C0 do not exist;
 *  - SW_CPU_STALL_REG is at 0xB8 instead of 0xBC;
 *  - there is no APPCPU stall request.
 *
 * The RTC time, the clock selection mirror, the store registers and the
 * SW reset / stall hand-off work like on the S3, that is the part the ROM
 * and ESP-IDF's esp_restart() use.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "hw/hw.h"
#include "hw/sysbus.h"
#include "hw/irq.h"
#include "hw/qdev-properties.h"
#include "hw/misc/esp32s2_rtc_cntl.h"

static void esp32s2_rtc_update_cpu_stall(Esp32s2RtcCntlState *s);

static uint64_t esp32s2_rtc_cntl_read(void *opaque, hwaddr addr, unsigned int size)
{
    Esp32s2RtcCntlState *s = ESP32S2_RTC_CNTL(opaque);
    uint64_t r = 0;

    switch (addr) {
    case A_RTC_CNTL_OPTIONS0:
        r = s->options0_reg;
        break;
    case A_RTC_CNTL_TIME_UPDATE:
        r = R_RTC_CNTL_TIME_UPDATE_VALID_MASK;
        break;
    case A_RTC_CNTL_TIME0:
        r = s->time_reg & UINT32_MAX;
        break;
    case A_RTC_CNTL_TIME1:
        r = s->time_reg >> 32;
        break;
    case A_RTC_CNTL_RESET_STATE:
        r = FIELD_DP32(r, RTC_CNTL_RESET_STATE, RESET_CAUSE_PROCPU, s->reset_cause);
        r = FIELD_DP32(r, RTC_CNTL_RESET_STATE, PROCPU_STAT_VECTOR_SEL, s->stat_vector_sel);
        break;
    case A_RTC_CNTL_STORE0:
    case A_RTC_CNTL_STORE1:
    case A_RTC_CNTL_STORE2:
    case A_RTC_CNTL_STORE3:
        r = s->scratch_reg[(addr - A_RTC_CNTL_STORE0) / 4];
        break;
    case A_RTC_CNTL_STORE4:
    case A_RTC_CNTL_STORE5:
    case A_RTC_CNTL_STORE6:
    case A_RTC_CNTL_STORE7:
        r = s->scratch_reg[(addr - A_RTC_CNTL_STORE4) / 4 + 4];
        break;
    case A_RTC_CNTL_CLK_CONF:
        r = FIELD_DP32(r, RTC_CNTL_CLK_CONF, SOC_CLK_SEL, s->soc_clk);
        r = FIELD_DP32(r, RTC_CNTL_CLK_CONF, FAST_CLK_RTC_SEL, s->rtc_fastclk);
        r = FIELD_DP32(r, RTC_CNTL_CLK_CONF, ANA_CLK_RTC_SEL, s->rtc_slowclk);
        break;
    case ESP32S2_RTC_CNTL_SW_CPU_STALL:
        r = s->sw_cpu_stall_reg;
        break;
    default:
        break;
    }
    return r;
}

static void esp32s2_rtc_cntl_write(void *opaque, hwaddr addr, uint64_t value,
                                   unsigned int size)
{
    Esp32s2RtcCntlState *s = ESP32S2_RTC_CNTL(opaque);

    switch (addr) {
    case A_RTC_CNTL_OPTIONS0:
        if (value & R_RTC_CNTL_OPTIONS0_SW_SYS_RESET_MASK) {
            s->reset_cause = ESP32_SW_SYS_RESET;
            qemu_irq_pulse(s->dig_reset_req);
            value &= ~(R_RTC_CNTL_OPTIONS0_SW_SYS_RESET_MASK);
        }
        if (value & R_RTC_CNTL_OPTIONS0_SW_PROCPU_RESET_MASK) {
            s->reset_cause = ESP32_SW_CPU_RESET;
            qemu_irq_pulse(s->cpu_reset_req);
            value &= ~(R_RTC_CNTL_OPTIONS0_SW_PROCPU_RESET_MASK);
        }
        s->options0_reg = value;
        esp32s2_rtc_update_cpu_stall(s);
        break;

    case A_RTC_CNTL_TIME_UPDATE:
        if (value & R_RTC_CNTL_TIME_UPDATE_UPDATE_MASK) {
            s->time_reg = muldiv64(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) -
                                       s->time_base_ns,
                                   s->rtc_slowclk_freq, NANOSECONDS_PER_SECOND);
        }
        break;

    case A_RTC_CNTL_RESET_STATE:
        s->stat_vector_sel = FIELD_EX32(value, RTC_CNTL_RESET_STATE,
                                        PROCPU_STAT_VECTOR_SEL);
        break;

    case A_RTC_CNTL_STORE0:
    case A_RTC_CNTL_STORE1:
    case A_RTC_CNTL_STORE2:
    case A_RTC_CNTL_STORE3:
        s->scratch_reg[(addr - A_RTC_CNTL_STORE0) / 4] = value;
        break;

    case A_RTC_CNTL_STORE4:
    case A_RTC_CNTL_STORE5:
    case A_RTC_CNTL_STORE6:
    case A_RTC_CNTL_STORE7:
        s->scratch_reg[(addr - A_RTC_CNTL_STORE4) / 4 + 4] = value;
        break;

    case A_RTC_CNTL_CLK_CONF:
        s->soc_clk = FIELD_EX32(value, RTC_CNTL_CLK_CONF, SOC_CLK_SEL);
        s->rtc_fastclk = FIELD_EX32(value, RTC_CNTL_CLK_CONF, FAST_CLK_RTC_SEL);
        s->rtc_slowclk = FIELD_EX32(value, RTC_CNTL_CLK_CONF, ANA_CLK_RTC_SEL);
        {
            static const uint32_t slowclk_freq[] = { 150000, 32768, 8000000 / 256 };
            s->rtc_slowclk_freq = slowclk_freq[s->rtc_slowclk];
            s->rtc_fastclk_freq = (s->rtc_fastclk == ESP32_FAST_CLK_8M) ? 8000000 : 40000000 / 4;
        }
        qemu_irq_pulse(s->clk_update);
        break;

    case ESP32S2_RTC_CNTL_SW_CPU_STALL:
        s->sw_cpu_stall_reg = value;
        esp32s2_rtc_update_cpu_stall(s);
        break;

    default:
        break;
    }
}

static void esp32s2_rtc_update_cpu_stall(Esp32s2RtcCntlState *s)
{
    /* {PROCPU_C1[5:0], SW_STALL_PROCPU_C0[1:0]} == 0x86 stalls the CPU */
    const uint32_t procpu_stall =
        (FIELD_EX32(s->sw_cpu_stall_reg, RTC_CNTL_SW_CPU_STALL, PROCPU_C1) << 2) |
        FIELD_EX32(s->options0_reg, RTC_CNTL_OPTIONS0, SW_STALL_PROCPU_C0);

    s->cpu_stall = (procpu_stall == 0x86);
    qemu_set_irq(s->cpu_stall_req, s->cpu_stall);
}

static const MemoryRegionOps esp32s2_rtc_cntl_ops = {
    .read = esp32s2_rtc_cntl_read,
    .write = esp32s2_rtc_cntl_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void esp32s2_rtc_cntl_reset_hold(Object *obj, ResetType type)
{
    Esp32s2RtcCntlState *s = ESP32S2_RTC_CNTL(obj);

    s->time_base_ns = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

static void esp32s2_rtc_cntl_init(Object *obj)
{
    Esp32s2RtcCntlState *s = ESP32S2_RTC_CNTL(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->iomem, obj, &esp32s2_rtc_cntl_ops, s,
                          TYPE_ESP32S2_RTC_CNTL, ESP32S3_RTC_CNTL_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);
    qdev_init_gpio_out_named(DEVICE(sbd), &s->dig_reset_req,
                             ESP32S3_RTC_DIG_RESET_GPIO, 1);
    qdev_init_gpio_out_named(DEVICE(sbd), &s->cpu_reset_req,
                             ESP32S3_RTC_CPU_RESET_GPIO, 1);
    qdev_init_gpio_out_named(DEVICE(sbd), &s->cpu_stall_req,
                             ESP32S3_RTC_CPU_STALL_GPIO, 1);
    qdev_init_gpio_out_named(DEVICE(sbd), &s->clk_update,
                             ESP32S3_RTC_CLK_UPDATE_GPIO, 1);

    s->reset_cause = ESP32_POWERON_RESET;
    s->stat_vector_sel = true;
    s->rtc_slowclk = ESP32_SLOW_CLK_RC;
    s->rtc_fastclk = ESP32_FAST_CLK_8M;
    s->soc_clk = ESP32_SOC_CLK_XTAL;
    s->rtc_slowclk_freq = 150000;
    s->rtc_fastclk_freq = 8000000;
}

static void esp32s2_rtc_cntl_class_init(ObjectClass *klass, void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);

    rc->phases.hold = esp32s2_rtc_cntl_reset_hold;
    dc->realize = NULL;
}

static const TypeInfo esp32s2_rtc_cntl_info = {
    .name = TYPE_ESP32S2_RTC_CNTL,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(Esp32s2RtcCntlState),
    .instance_init = esp32s2_rtc_cntl_init,
    .class_init = esp32s2_rtc_cntl_class_init
};

static void esp32s2_rtc_cntl_register_types(void)
{
    type_register_static(&esp32s2_rtc_cntl_info);
}

type_init(esp32s2_rtc_cntl_register_types)
