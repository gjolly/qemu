/*
 * ESP32-S2 interrupt matrix
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 */
#pragma once

#include "hw/hw.h"
#include "hw/sysbus.h"
#include "hw/xtensa/esp32s3_intc.h"

#define TYPE_ESP32S2_INTMATRIX "esp32s2.intmatrix"
#define ESP32S2_INTMATRIX(obj) OBJECT_CHECK(Esp32s2IntMatrixState, (obj), TYPE_ESP32S2_INTMATRIX)

#define ESP32S2_CPU_COUNT 1

/* S2 register block: 71 maps + status + reserved */
#define ESP32S2_INTMATRIX_IO_SIZE       0x200
#define ESP32S2_INTMATRIX_STATUS_OFFSET 0x17c
#define ESP32S2_INTMATRIX_STATUS_WORDS  3

/* ESP32-S2 interrupt sources that differ from ESP32-S3 (soc/esp32s2/interrupts.h) */
#define ESP32S2_ETS_TG0_T0_LEVEL_INTR_SOURCE    15
#define ESP32S2_ETS_TG0_T1_LEVEL_INTR_SOURCE    16
#define ESP32S2_ETS_TG0_WDT_LEVEL_INTR_SOURCE   17
#define ESP32S2_ETS_TG1_T0_LEVEL_INTR_SOURCE    19
#define ESP32S2_ETS_TG1_T1_LEVEL_INTR_SOURCE    20
#define ESP32S2_ETS_TG1_WDT_LEVEL_INTR_SOURCE   21
#define ESP32S2_ETS_GPIO_INTR_SOURCE            23
#define ESP32S2_ETS_FROM_CPU_INTR0_SOURCE       28
#define ESP32S2_ETS_FROM_CPU_INTR1_SOURCE       29
#define ESP32S2_ETS_FROM_CPU_INTR2_SOURCE       30
#define ESP32S2_ETS_FROM_CPU_INTR3_SOURCE       31
#define ESP32S2_ETS_UART0_INTR_SOURCE           37
#define ESP32S2_ETS_UART1_INTR_SOURCE           38
#define ESP32S2_ETS_EFUSE_INTR_SOURCE           46
#define ESP32S2_ETS_USB_INTR_SOURCE             48
#define ESP32S2_ETS_RSA_INTR_SOURCE             54
#define ESP32S2_ETS_SHA_INTR_SOURCE             55
#define ESP32S2_ETS_AES_INTR_SOURCE             56
#define ESP32S2_ETS_SYSTIMER_TARGET0_INTR_SOURCE 71
#define ESP32S2_ETS_SYSTIMER_TARGET1_INTR_SOURCE 72
#define ESP32S2_ETS_SYSTIMER_TARGET2_INTR_SOURCE 73

typedef struct Esp32s2IntMatrixState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    MemoryRegion map_alias;
    uint32_t regs[ESP32S2_INTMATRIX_IO_SIZE / 4];

    /* Routing logic, reused from the ESP32-S3 model */
    Esp32s3IntMatrixState parent;
} Esp32s2IntMatrixState;
