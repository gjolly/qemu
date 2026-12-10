/*
 * ESP32-S2 CRYPTO_DMA emulation (AES / SHA DMA engine)
 *
 * Adapts the ESP32-S2 CRYPTO_DMA register interface (0x6003F000 / 0x3F43F000)
 * onto the generic TYPE_ESP_GDMA descriptor engine used by esp_aes and esp_sha.
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 */
#include "qemu/osdep.h"
#include "hw/dma/esp_gdma.h"
#include "hw/dma/esp32s2_crypto_dma.h"

static bool esp32s2_crypto_dma_periph_invalid(ESPGdmaState *s, GdmaPeripheral periph)
{
    return periph != GDMA_AES && periph != GDMA_SHA;
}

static uint32_t esp32s2_crypto_dma_periph_sel(GdmaPeripheral periph)
{
    if (periph == GDMA_AES) {
        return 0;
    }
    if (periph == GDMA_SHA) {
        return 1;
    }
    return 0x3f;
}

static uint64_t esp32s2_crypto_dma_read(void *opaque, hwaddr addr, unsigned int size)
{
    ESP32S2CryptoDmaState *s = ESP32S2_CRYPTO_DMA(opaque);
    ESPGdmaState *parent = &s->parent;

    switch (addr) {
    case A_CRYPTO_DMA_CONF0:
        return s->conf0;
    case A_CRYPTO_DMA_INT_RAW:
        return esp_gdma_read_chan_register(parent, ESP_GDMA_IN_IDX, 0, GDMA_INT_RAW_REG) |
               (esp_gdma_read_chan_register(parent, ESP_GDMA_OUT_IDX, 0, GDMA_INT_RAW_REG) << 3);
    case A_CRYPTO_DMA_INT_ST:
        return esp_gdma_read_chan_register(parent, ESP_GDMA_IN_IDX, 0, GDMA_INT_ST_REG) |
               (esp_gdma_read_chan_register(parent, ESP_GDMA_OUT_IDX, 0, GDMA_INT_ST_REG) << 3);
    case A_CRYPTO_DMA_INT_ENA:
        return esp_gdma_read_chan_register(parent, ESP_GDMA_IN_IDX, 0, GDMA_INT_ENA_REG);
    case A_CRYPTO_DMA_OUT_LINK: {
        uint32_t v = esp_gdma_read_chan_register(parent, ESP_GDMA_OUT_IDX, 0, GDMA_LINK_REG);
        uint32_t r = FIELD_EX32(v, GDMA_OUT_LINK, ADDR);
        if (FIELD_EX32(v, GDMA_OUT_LINK, STOP)) {
            r |= R_CRYPTO_DMA_OUT_LINK_STOP_MASK;
        }
        if (FIELD_EX32(v, GDMA_OUT_LINK, START)) {
            r |= R_CRYPTO_DMA_OUT_LINK_START_MASK;
        }
        if (FIELD_EX32(v, GDMA_OUT_LINK, RESTART)) {
            r |= R_CRYPTO_DMA_OUT_LINK_RESTART_MASK;
        }
        return r;
    }
    case A_CRYPTO_DMA_IN_LINK: {
        uint32_t v = esp_gdma_read_chan_register(parent, ESP_GDMA_IN_IDX, 0, GDMA_LINK_REG);
        uint32_t r = FIELD_EX32(v, GDMA_IN_LINK, ADDR);
        if (FIELD_EX32(v, GDMA_IN_LINK, STOP)) {
            r |= R_CRYPTO_DMA_IN_LINK_STOP_MASK;
        }
        if (FIELD_EX32(v, GDMA_IN_LINK, START)) {
            r |= R_CRYPTO_DMA_IN_LINK_START_MASK;
        }
        if (FIELD_EX32(v, GDMA_IN_LINK, RESTART)) {
            r |= R_CRYPTO_DMA_IN_LINK_RESTART_MASK;
        }
        return r;
    }
    case A_CRYPTO_DMA_AES_SHA_SELECT:
        return s->aes_sha_select;
    case A_CRYPTO_DMA_DATE:
        return 0x19052100;
    default:
        return 0;
    }
}

static void esp32s2_crypto_dma_write(void *opaque, hwaddr addr, uint64_t value,
                                     unsigned int size)
{
    ESP32S2CryptoDmaState *s = ESP32S2_CRYPTO_DMA(opaque);
    ESPGdmaState *parent = &s->parent;
    uint32_t v = (uint32_t)value;

    switch (addr) {
    case A_CRYPTO_DMA_CONF0:
        s->conf0 = v;
        if (FIELD_EX32(v, CRYPTO_DMA_CONF0, IN_RST)) {
            esp_gdma_write_chan_register(parent, ESP_GDMA_IN_IDX, 0,
                                         GDMA_CONF0_REG, R_GDMA_IN_CONF0_RST_MASK);
        }
        if (FIELD_EX32(v, CRYPTO_DMA_CONF0, OUT_RST)) {
            esp_gdma_write_chan_register(parent, ESP_GDMA_OUT_IDX, 0,
                                         GDMA_CONF0_REG, R_GDMA_OUT_CONF0_RST_MASK);
        }
        break;
    case A_CRYPTO_DMA_INT_ENA:
        esp_gdma_write_chan_register(parent, ESP_GDMA_IN_IDX, 0, GDMA_INT_ENA_REG, v);
        esp_gdma_write_chan_register(parent, ESP_GDMA_OUT_IDX, 0, GDMA_INT_ENA_REG, v >> 3);
        break;
    case A_CRYPTO_DMA_INT_CLR:
        esp_gdma_write_chan_register(parent, ESP_GDMA_IN_IDX, 0, GDMA_INT_CLR_REG, v);
        esp_gdma_write_chan_register(parent, ESP_GDMA_OUT_IDX, 0, GDMA_INT_CLR_REG, v >> 3);
        break;
    case A_CRYPTO_DMA_OUT_LINK: {
        uint32_t g = FIELD_EX32(v, CRYPTO_DMA_OUT_LINK, ADDR);
        if (FIELD_EX32(v, CRYPTO_DMA_OUT_LINK, STOP)) {
            g |= R_GDMA_OUT_LINK_STOP_MASK;
        }
        if (FIELD_EX32(v, CRYPTO_DMA_OUT_LINK, START)) {
            g |= R_GDMA_OUT_LINK_START_MASK;
        }
        if (FIELD_EX32(v, CRYPTO_DMA_OUT_LINK, RESTART)) {
            g |= R_GDMA_OUT_LINK_RESTART_MASK;
        }
        esp_gdma_write_chan_register(parent, ESP_GDMA_OUT_IDX, 0, GDMA_LINK_REG, g);
        break;
    }
    case A_CRYPTO_DMA_IN_LINK: {
        uint32_t g = FIELD_EX32(v, CRYPTO_DMA_IN_LINK, ADDR);
        if (FIELD_EX32(v, CRYPTO_DMA_IN_LINK, STOP)) {
            g |= R_GDMA_IN_LINK_STOP_MASK;
        }
        if (FIELD_EX32(v, CRYPTO_DMA_IN_LINK, START)) {
            g |= R_GDMA_IN_LINK_START_MASK;
        }
        if (FIELD_EX32(v, CRYPTO_DMA_IN_LINK, RESTART)) {
            g |= R_GDMA_IN_LINK_RESTART_MASK;
        }
        esp_gdma_write_chan_register(parent, ESP_GDMA_IN_IDX, 0, GDMA_LINK_REG, g);
        break;
    }
    case A_CRYPTO_DMA_AES_SHA_SELECT:
        s->aes_sha_select = v & 1;
        esp_gdma_write_chan_register(parent, ESP_GDMA_IN_IDX, 0, GDMA_PERI_SEL_REG, s->aes_sha_select);
        esp_gdma_write_chan_register(parent, ESP_GDMA_OUT_IDX, 0, GDMA_PERI_SEL_REG, s->aes_sha_select);
        break;
    default:
        break;
    }
}

static const MemoryRegionOps esp32s2_crypto_dma_ops = {
    .read = esp32s2_crypto_dma_read,
    .write = esp32s2_crypto_dma_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

static void esp32s2_crypto_dma_init(Object *obj)
{
    ESP32S2CryptoDmaState *s = ESP32S2_CRYPTO_DMA(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->iomem, obj, &esp32s2_crypto_dma_ops, s,
                          TYPE_ESP32S2_CRYPTO_DMA, ESP32S2_CRYPTO_DMA_REGS_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);
}

static void esp32s2_crypto_dma_class_init(ObjectClass *klass, void *data)
{
    ESPGdmaClass *gc = ESP_GDMA_CLASS(klass);

    gc->ram_addr = ESP32S2_CRYPTO_DMA_RAM_ADDR;
    gc->m_channel_count = 1;
    gc->is_periph_invalid = esp32s2_crypto_dma_periph_invalid;
    gc->periph_sel = esp32s2_crypto_dma_periph_sel;
}

static const TypeInfo esp32s2_crypto_dma_info = {
    .name = TYPE_ESP32S2_CRYPTO_DMA,
    .parent = TYPE_ESP_GDMA,
    .instance_size = sizeof(ESP32S2CryptoDmaState),
    .instance_init = esp32s2_crypto_dma_init,
    .class_init = esp32s2_crypto_dma_class_init,
    .class_size = sizeof(ESP32S2CryptoDmaClass),
};

static void esp32s2_crypto_dma_register_types(void)
{
    type_register_static(&esp32s2_crypto_dma_info);
}

type_init(esp32s2_crypto_dma_register_types)
