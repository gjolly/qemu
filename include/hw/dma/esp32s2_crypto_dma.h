/*
 * ESP32-S2 CRYPTO_DMA emulation (AES / SHA DMA engine)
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
#include "hw/registerfields.h"
#include "hw/dma/esp_gdma.h"

#define TYPE_ESP32S2_CRYPTO_DMA "esp32s2.crypto_dma"
#define ESP32S2_CRYPTO_DMA(obj) OBJECT_CHECK(ESP32S2CryptoDmaState, (obj), TYPE_ESP32S2_CRYPTO_DMA)
#define ESP32S2_CRYPTO_DMA_CLASS(klass) OBJECT_CLASS_CHECK(ESP32S2CryptoDmaClass, klass, TYPE_ESP32S2_CRYPTO_DMA)

#define ESP32S2_CRYPTO_DMA_REGS_SIZE 0x100
#define ESP32S2_CRYPTO_DMA_RAM_ADDR  0x3FF00000

REG32(CRYPTO_DMA_CONF0,          0x00)
    FIELD(CRYPTO_DMA_CONF0, IN_RST,  2, 1)
    FIELD(CRYPTO_DMA_CONF0, OUT_RST, 3, 1)
REG32(CRYPTO_DMA_INT_RAW,        0x04)
REG32(CRYPTO_DMA_INT_ST,         0x08)
REG32(CRYPTO_DMA_INT_ENA,        0x0C)
REG32(CRYPTO_DMA_INT_CLR,        0x10)
REG32(CRYPTO_DMA_OUT_LINK,       0x24)
    FIELD(CRYPTO_DMA_OUT_LINK, ADDR,    0, 20)
    FIELD(CRYPTO_DMA_OUT_LINK, STOP,    28, 1)
    FIELD(CRYPTO_DMA_OUT_LINK, START,   29, 1)
    FIELD(CRYPTO_DMA_OUT_LINK, RESTART, 30, 1)
REG32(CRYPTO_DMA_IN_LINK,        0x28)
    FIELD(CRYPTO_DMA_IN_LINK, ADDR,     0, 20)
    FIELD(CRYPTO_DMA_IN_LINK, STOP,     28, 1)
    FIELD(CRYPTO_DMA_IN_LINK, START,    29, 1)
    FIELD(CRYPTO_DMA_IN_LINK, RESTART,  30, 1)
REG32(CRYPTO_DMA_CONF1,          0x2C)
REG32(CRYPTO_DMA_AES_SHA_SELECT, 0x64)
    FIELD(CRYPTO_DMA_AES_SHA_SELECT, SELECT, 0, 1)
REG32(CRYPTO_DMA_DATE,           0xFC)

typedef struct ESP32S2CryptoDmaState {
    ESPGdmaState parent;
    MemoryRegion iomem;
    uint32_t conf0;
    uint32_t aes_sha_select;
} ESP32S2CryptoDmaState;

typedef struct ESP32S2CryptoDmaClass {
    ESPGdmaClass parent_class;
} ESP32S2CryptoDmaClass;
