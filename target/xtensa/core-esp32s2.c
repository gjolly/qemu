/*
 * ESP32-S2 core configuration
 *
 * Copyright (c) 2024 Espressif Systems (Shanghai) Co. Ltd.
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 *
 * Generated from the Espressif Xtensa core overlay for the ESP32-S2
 * (espressif/xtensa-overlays, xtensa_esp32s2, CoreID "test_0731_1_TIE_GPIO_f",
 * LX7.0.8). The configuration carries the CORE ID verification registers
 * (XTHAL_SREG_CORE_ID and XTHAL_SREG_CORE_ID_1) that the ROM and ESP-IDF read
 * back at boot, plus the standard optional instructions enabled on this core.
 */

#include "qemu/osdep.h"
#include "cpu.h"
#include "gdbstub/helpers.h"
#include "qemu/host-utils.h"

#include "core-esp32s2/core-isa.h"
#include "core-esp32s2/core-matmap.h"
#include "overlay_tool.h"

#define xtensa_modules xtensa_modules_esp32s2
#include "core-esp32s2/xtensa-modules.inc.c"

static XtensaConfig esp32s2 __attribute__((unused)) = {
    .name = "esp32s2",
    .gdb_regmap = {
        .reg = {
#include "core-esp32s2/gdb-config.inc.c"
        }
    },
    .isa_internal = &xtensa_modules,
    .clock_freq_khz = 40000,
    DEFAULT_SECTIONS
};

REGISTER_CORE(esp32s2)
