/*
 * ESP32-S2 GPIO controller emulation
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "hw/sysbus.h"
#include "hw/hw.h"
#include "hw/registerfields.h"

#define TYPE_ESP32S2_GPIO "esp32s2.gpio"
#define ESP32S2_GPIO(obj) OBJECT_CHECK(ESP32S2GPIOState, (obj), TYPE_ESP32S2_GPIO)

#define ESP32S2_GPIO_NUM_PINS           47
#define ESP32S2_STRAP_GPIO0_BIT         BIT(3)
#define ESP32S2_STRAP_MODE_FLASH_BOOT   0x8
#define ESP32S2_STRAP_MODE_DOWNLOAD     0x0

typedef struct ESP32S2GPIOState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    qemu_irq irq;

    uint32_t strap_mode;

    /* Output, enable, pull-up, and interrupt status for GPIO0..46 */
    uint64_t out;
    uint64_t enable;
    uint64_t pullup;
    uint64_t status;

    /* External board-level pin inputs (preserved across reset) */
    uint64_t ext_driven;
    uint64_t ext_level;

    /* Per-pin configuration registers (GPIO_PIN0_REG..GPIO_PIN46_REG) */
    uint32_t pin_reg[ESP32S2_GPIO_NUM_PINS];
} ESP32S2GPIOState;
