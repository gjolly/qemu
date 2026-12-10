/*
 * ESP32-S2 SPI0/SPI1 (flash) controller
 *
 * Copyright (c) 2024 Espressif Systems (Shanghai) Co. Ltd.
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 */
#pragma once

#include "hw/hw.h"
#include "hw/registerfields.h"
#include "hw/ssi/ssi.h"
#include "hw/qdev-core.h"
/* Same register layout as the ESP32-S3 SPI_MEM (SPI0/SPI1) block */
#include "hw/ssi/esp32s3_spi.h"
#include "hw/misc/esp32s2_xts_aes.h"

#define TYPE_ESP32S2_SPI "ssi.esp32s2.spi"
#define ESP32S2_SPI(obj) OBJECT_CHECK(ESP32S2SpiState, (obj), TYPE_ESP32S2_SPI)

#define ESP32S2_SPI_IO_SIZE   (A_SPI_MEM_DATE + 4)
#define ESP32S2_SPI_BUF_WORDS 16
#define ESP32S2_SPI_CS_COUNT  3

typedef struct ESP32S2SpiState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    SSIBus *spi;
    qemu_irq cs_gpio[ESP32S2_SPI_CS_COUNT];

    uint32_t mem_cmd;
    uint32_t mem_addr;
    uint32_t mem_ctrl;
    uint32_t mem_ctrl1;
    uint32_t mem_ctrl2;
    uint32_t mem_clock;
    uint32_t mem_user;
    uint32_t mem_user1;
    uint32_t mem_user2;
    uint32_t mem_miso_len;
    uint32_t mem_mosi_len;
    uint32_t mem_rd_st;
    uint32_t misc;
    uint32_t cache_fctrl;
    uint32_t fsm;
    uint32_t mem_sus_st;
    uint32_t date;
    uint32_t data_reg[ESP32S2_SPI_BUF_WORDS];
    ESP32S2XtsAesState *xts_aes;
} ESP32S2SpiState;
