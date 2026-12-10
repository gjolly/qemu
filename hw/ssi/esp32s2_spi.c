/*
 * ESP32-S2 SPI0/SPI1 (flash) controller
 *
 * Copyright (c) 2024 Espressif Systems (Shanghai) Co. Ltd.
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or
 * (at your option) any later version.
 *
 * The ESP32-S2 flash controller has the same register layout as the ESP32-S3
 * one (soc/esp32s2/register/soc/spi_mem_reg.h), so the register definitions of
 * hw/ssi/esp32s3_spi.h are reused. This model follows esp32s3_spi.c but only
 * implements what the ROM and the bootloader use to read the image:
 *
 *  - USER transactions for DIO / QIO reads and MOSI writes (including status
 *    register writes such as QIE enable);
 *  - special commands: FLASH_READ, RDID, RDSR, RES, WREN, WRDI, WRSR, PP,
 *    SE, BE, and CE forwarded to the attached SPI NOR flash model.
 */

#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "sysemu/sysemu.h"
#include "hw/hw.h"
#include "hw/sysbus.h"
#include "hw/registerfields.h"
#include "hw/irq.h"
#include "hw/qdev-properties.h"
#include "hw/ssi/ssi.h"
#include "hw/ssi/esp32s2_spi.h"
#include "qemu/error-report.h"

#define SPI_DEBUG    0
#define SPI_WARNING  1

enum {
    CMD_RES = 0xab,
    CMD_WRSR = 0x01,
    CMD_PP = 0x02,
    CMD_READ = 0x03,
    CMD_WRDI = 0x04,
    CMD_RDSR = 0x05,
    CMD_WREN = 0x06,
    CMD_SE = 0x20,
    CMD_RDID = 0x9f,
    CMD_CE = 0xc7,
    CMD_BE = 0xd8,
};

static void esp32s2_spi_reset(DeviceState *dev);

static uint64_t esp32s2_spi_read(void *opaque, hwaddr addr, unsigned int size)
{
    ESP32S2SpiState *s = ESP32S2_SPI(opaque);
    uint64_t r = 0;

    if (addr >= A_SPI_MEM_W0 && addr <= A_SPI_MEM_W15) {
        return s->data_reg[(addr - A_SPI_MEM_W0) / sizeof(uint32_t)];
    }

    switch (addr) {
    case A_SPI_MEM_CMD:       r = 0;                break;
    case A_SPI_MEM_ADDR:      r = s->mem_addr;      break;
    case A_SPI_MEM_CTRL:      r = s->mem_ctrl;      break;
    case A_SPI_MEM_CTRL1:     r = s->mem_ctrl1;     break;
    case A_SPI_MEM_CTRL2:     r = s->mem_ctrl2;     break;
    case A_SPI_MEM_CLOCK:     r = s->mem_clock;     break;
    case A_SPI_MEM_USER:      r = s->mem_user;      break;
    case A_SPI_MEM_USER1:     r = s->mem_user1;     break;
    case A_SPI_MEM_USER2:     r = s->mem_user2;     break;
    case A_SPI_MEM_MISO_DLEN: r = s->mem_miso_len;  break;
    case A_SPI_MEM_MOSI_DLEN: r = s->mem_mosi_len;  break;
    case A_SPI_MEM_RD_STATUS: r = s->mem_rd_st;     break;
    case A_SPI_MEM_MISC:      r = s->misc;          break;
    case A_SPI_MEM_CACHE_FCTRL: r = s->cache_fctrl; break;
    case A_SPI_MEM_FSM:       r = s->fsm;           break;
    case A_SPI_MEM_SUS_STATUS: r = s->mem_sus_st;   break;
    case A_SPI_MEM_DATE:      r = s->date;          break;
    default:
#if SPI_WARNING
        warn_report("[SPI0] Unsupported read to 0x%lx", addr);
#endif
        break;
    }
#if SPI_DEBUG
    info_report("[SPI0] Read 0x%03lx = 0x%08lx", addr, r);
#endif
    return r;
}

static void esp32s2_spi_cs_set(ESP32S2SpiState *s, int level)
{
    const int cs0_dis = FIELD_EX32(s->misc, SPI_MEM_MISC, CS0_DIS);
    const int cs1_dis = FIELD_EX32(s->misc, SPI_MEM_MISC, CS1_DIS);

    /* The flash model expects 0 for "selected", like the ESP32-S3 model. */
    qemu_set_irq(s->cs_gpio[0], cs0_dis ? 1 : level);
    qemu_set_irq(s->cs_gpio[1], cs1_dis ? 1 : level);
}

static void esp32s2_spi_txrx(ESP32S2SpiState *s, const void *tx, int tx_bytes,
                             void *rx, int rx_bytes)
{
    const uint8_t *txb = tx;
    uint8_t *rxb = rx;
    const int bytes = MAX(tx_bytes, rx_bytes);

    for (int i = 0; i < bytes; ++i) {
        const uint8_t byte = i < tx_bytes ? txb[i] : 0;
        const uint32_t res = ssi_transfer(s->spi, byte);
        if (i < rx_bytes) {
            rxb[i] = res & 0xff;
        }
    }
}

static inline void esp32s2_spi_get_addr(ESP32S2SpiState *s, uint32_t *addr, uint32_t *len)
{
    const uint32_t address = FIELD_EX32(s->mem_addr, SPI_MEM_ADDR, USR_ADDR_VALUE);
    const uint32_t address_len = FIELD_EX32(s->mem_user1, SPI_MEM_USER1, USR_ADDR_BITLEN);

    /* The flash wants the address MSB first; the register holds it in the low bits. */
    *addr = bswap32(address);
    *len = (address_len + 1) / 8;
}

static inline void esp32s2_spi_get_dummy(ESP32S2SpiState *s, uint32_t *len)
{
    const uint32_t field = FIELD_EX32(s->mem_user1, SPI_MEM_USER1, USR_DUMMY_CYCLELEN);

    if (FIELD_EX32(s->mem_ctrl, SPI_MEM_CTRL, FREAD_QIO)) {
        *len = (field + 1) * 4 / 8;
    } else if (FIELD_EX32(s->mem_ctrl, SPI_MEM_CTRL, FREAD_DIO)) {
        *len = (field + 1) * 2 / 8;
    } else {
        *len = (field + 7) / 8;
    }
}

static void esp32s2_spi_transaction(ESP32S2SpiState *s, uint8_t cmd,
                                   const uint8_t *addr, int addr_bytes,
                                   int dummy_bytes,
                                   const uint8_t *tx, int tx_bytes,
                                   uint8_t *rx, int rx_bytes)
{
    uint32_t xts_data[ESP32S2_SPI_BUF_WORDS];
    uint32_t xts_addr_val = 0;
    uint32_t xts_addr_bytes = 0;
    uint32_t xts_tx_bytes = 0;
    uint8_t xts_addr_buf[4] = { 0 };

    if (s->xts_aes != NULL && cmd == CMD_PP) {
        ESP32S2XtsAesClass *xts_aes_class = ESP32S2_XTS_AES_GET_CLASS(s->xts_aes);
        if (xts_aes_class->is_manual_enc_enabled(s->xts_aes) &&
            xts_aes_class->is_ciphertext_spi_visible(s->xts_aes)) {
            xts_aes_class->read_ciphertext(s->xts_aes, xts_data, &xts_tx_bytes,
                                           &xts_addr_val, &xts_addr_bytes);
            memcpy(xts_addr_buf, &xts_addr_val, sizeof(xts_addr_buf));
            addr = xts_addr_buf;
            addr_bytes = xts_addr_bytes;
            tx = (const uint8_t *)xts_data;
            tx_bytes = xts_tx_bytes;
        }
    }

    esp32s2_spi_cs_set(s, 0);
    esp32s2_spi_txrx(s, &cmd, 1, NULL, 0);
    if (addr_bytes > 0) {
        esp32s2_spi_txrx(s, addr, addr_bytes, NULL, 0);
    }
    for (int i = 0; i < dummy_bytes; i++) {
        ssi_transfer(s->spi, 0);
    }
    if (tx_bytes > 0) {
        esp32s2_spi_txrx(s, tx, tx_bytes, NULL, 0);
    }
    if (rx_bytes > 0) {
        esp32s2_spi_txrx(s, NULL, 0, rx, rx_bytes);
    }
    esp32s2_spi_cs_set(s, 1);
}

static void esp32s2_spi_user_transaction(ESP32S2SpiState *s)
{
    const uint8_t cmd = FIELD_EX32(s->mem_user2, SPI_MEM_USER2, USR_COMMAND_VALUE);
    uint32_t addr = 0;
    uint32_t addr_bytes = 0;
    uint32_t tx_bytes = 0;
    uint32_t rx_bytes = 0;
    uint32_t dummy_bytes = 0;
    uint8_t a[4] = { 0 };
    uint8_t rx[ESP32S2_SPI_BUF_WORDS * 4] = { 0 };

    if (s->mem_user & R_SPI_MEM_USER_USR_MISO_MASK) {
        rx_bytes = (FIELD_EX32(s->mem_miso_len, SPI_MEM_MISO_DLEN, USR_MISO_DBITLEN) + 1) / 8;
        rx_bytes = MIN(rx_bytes, sizeof(rx));
    }

    if (s->mem_user & R_SPI_MEM_USER_USR_MOSI_MASK) {
        tx_bytes = (FIELD_EX32(s->mem_mosi_len, SPI_MEM_MOSI_DLEN, USR_MOSI_DBITLEN) + 1) / 8;
        tx_bytes = MIN(tx_bytes, sizeof(s->data_reg));
    }

    if (s->mem_user & R_SPI_MEM_USER_USR_ADDR_MASK) {
        esp32s2_spi_get_addr(s, &addr, &addr_bytes);
        if (addr_bytes > 0 && addr_bytes <= 4) {
            addr >>= (32 - addr_bytes * 8);
        }
        if (s->mem_user & R_SPI_MEM_USER_USR_DUMMY_MASK) {
            esp32s2_spi_get_dummy(s, &dummy_bytes);
        }
    }
    memcpy(a, &addr, 4);

#if SPI_DEBUG
    info_report("[SPI0] USER cmd=%02x addr=%06x (%u) tx=%u rx=%u dummy=%u user=%08x",
                cmd, addr, addr_bytes, tx_bytes, rx_bytes, dummy_bytes, s->mem_user);
#endif

    esp32s2_spi_transaction(s, cmd, a, addr_bytes, dummy_bytes,
                            (const uint8_t *)s->data_reg, tx_bytes,
                            rx, rx_bytes);
    if (rx_bytes > 0) {
        memcpy(s->data_reg, rx, rx_bytes);
    }
}

static void esp32s2_spi_special_command(ESP32S2SpiState *s, uint32_t command)
{
    uint32_t addr = 0;
    uint32_t addr_bytes = 0;
    uint8_t rxb[ESP32S2_SPI_BUF_WORDS * 4] = { 0 };
    uint8_t a[4] = { 0 };

    switch (command >> 19 << 19) {
    case R_SPI_MEM_CMD_FLASH_READ_MASK: {
        const uint32_t rx_bytes =
            (FIELD_EX32(s->mem_miso_len, SPI_MEM_MISO_DLEN, USR_MISO_DBITLEN) + 1) / 8;
        esp32s2_spi_get_addr(s, &addr, &addr_bytes);
        addr >>= (32 - addr_bytes * 8);
        memcpy(a, &addr, 4);
        esp32s2_spi_transaction(s, CMD_READ, a, addr_bytes, 0, NULL, 0,
                                rxb, MIN(rx_bytes, sizeof(rxb)));
        memcpy(s->data_reg, rxb, MIN(rx_bytes, sizeof(rxb)));
        break;
    }
    case R_SPI_MEM_CMD_FLASH_WRSR_MASK: {
        uint8_t sr = (uint8_t)(s->mem_rd_st & 0xff);
        esp32s2_spi_transaction(s, CMD_WRSR, NULL, 0, 0, &sr, 1, NULL, 0);
        break;
    }
    case R_SPI_MEM_CMD_FLASH_PP_MASK: {
        uint32_t tx_bytes = (s->mem_addr >> 24) & 0xff;
        tx_bytes = MIN(tx_bytes, sizeof(s->data_reg));
        esp32s2_spi_get_addr(s, &addr, &addr_bytes);
        addr >>= 8;
        memcpy(a, &addr, 4);
        esp32s2_spi_transaction(s, CMD_PP, a, 3, 0,
                                (const uint8_t *)s->data_reg, tx_bytes,
                                NULL, 0);
        break;
    }
    case R_SPI_MEM_CMD_FLASH_SE_MASK:
        esp32s2_spi_get_addr(s, &addr, &addr_bytes);
        addr >>= (32 - addr_bytes * 8);
        memcpy(a, &addr, 4);
        esp32s2_spi_transaction(s, CMD_SE, a, addr_bytes, 0, NULL, 0, NULL, 0);
        break;
    case R_SPI_MEM_CMD_FLASH_BE_MASK:
        esp32s2_spi_get_addr(s, &addr, &addr_bytes);
        addr >>= (32 - addr_bytes * 8);
        memcpy(a, &addr, 4);
        esp32s2_spi_transaction(s, CMD_BE, a, addr_bytes, 0, NULL, 0, NULL, 0);
        break;
    case R_SPI_MEM_CMD_FLASH_CE_MASK:
        esp32s2_spi_transaction(s, CMD_CE, NULL, 0, 0, NULL, 0, NULL, 0);
        break;
    case R_SPI_MEM_CMD_FLASH_RDID_MASK:
        esp32s2_spi_transaction(s, CMD_RDID, NULL, 0, 0, NULL, 0, rxb, 3);
        memcpy(s->data_reg, rxb, 3);
        break;
    case R_SPI_MEM_CMD_FLASH_RDSR_MASK:
        esp32s2_spi_transaction(s, CMD_RDSR, NULL, 0, 0, NULL, 0, rxb, 1);
        s->mem_rd_st = (s->mem_rd_st & ~0xff) | rxb[0];
        break;
    case R_SPI_MEM_CMD_FLASH_RES_MASK:
        esp32s2_spi_transaction(s, CMD_RES, NULL, 0, 0, NULL, 0, rxb, 3);
        memcpy(s->data_reg, rxb, 3);
        break;
    case R_SPI_MEM_CMD_FLASH_WREN_MASK:
        esp32s2_spi_transaction(s, CMD_WREN, NULL, 0, 0, NULL, 0, NULL, 0);
        break;
    case R_SPI_MEM_CMD_FLASH_WRDI_MASK:
        esp32s2_spi_transaction(s, CMD_WRDI, NULL, 0, 0, NULL, 0, NULL, 0);
        break;
    default:
#if SPI_WARNING
        warn_report("[SPI0] Unsupported special command %08x", command);
#endif
        break;
    }
}

static void esp32s2_spi_write(void *opaque, hwaddr addr, uint64_t value,
                              unsigned int size)
{
    ESP32S2SpiState *s = ESP32S2_SPI(opaque);
    const uint32_t wvalue = value;

#if SPI_DEBUG
    info_report("[SPI0] Write 0x%03lx = 0x%08lx", addr, value);
#endif

    if (addr >= A_SPI_MEM_W0 && addr <= A_SPI_MEM_W15) {
        s->data_reg[(addr - A_SPI_MEM_W0) / sizeof(uint32_t)] = wvalue;
        return;
    }

    switch (addr) {
    case A_SPI_MEM_CMD:
        if (wvalue & R_SPI_MEM_CMD_USR_MASK) {
            esp32s2_spi_user_transaction(s);
        } else {
            esp32s2_spi_special_command(s, wvalue);
        }
        break;
    case A_SPI_MEM_ADDR:      s->mem_addr = wvalue;      break;
    case A_SPI_MEM_CTRL:      s->mem_ctrl = wvalue;      break;
    case A_SPI_MEM_CTRL1:     s->mem_ctrl1 = wvalue;     break;
    case A_SPI_MEM_CTRL2:     s->mem_ctrl2 = wvalue;     break;
    case A_SPI_MEM_CLOCK:     s->mem_clock = wvalue;     break;
    case A_SPI_MEM_USER:      s->mem_user = wvalue;      break;
    case A_SPI_MEM_USER1:     s->mem_user1 = wvalue;     break;
    case A_SPI_MEM_USER2:     s->mem_user2 = wvalue;     break;
    case A_SPI_MEM_MISO_DLEN: s->mem_miso_len = wvalue;  break;
    case A_SPI_MEM_MOSI_DLEN: s->mem_mosi_len = wvalue;  break;
    case A_SPI_MEM_RD_STATUS: s->mem_rd_st = wvalue;     break;
    case A_SPI_MEM_MISC:      s->misc = wvalue;          break;
    case A_SPI_MEM_CACHE_FCTRL: s->cache_fctrl = wvalue; break;
    case A_SPI_MEM_SUS_STATUS: s->mem_sus_st = wvalue;   break;
    default:
        break;
    }
}

static const MemoryRegionOps esp32s2_spi_ops = {
    .read = esp32s2_spi_read,
    .write = esp32s2_spi_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

static void esp32s2_spi_reset(DeviceState *dev)
{
    ESP32S2SpiState *s = ESP32S2_SPI(dev);

    memset(s->data_reg, 0, sizeof(s->data_reg));
    s->mem_cmd = 0;
    s->mem_addr = 0;
    s->mem_ctrl = 0;
    s->mem_ctrl1 = 0;
    s->mem_ctrl2 = 0;
    s->mem_clock = 0;
    s->mem_user = 0;
    s->mem_user1 = 0;
    s->mem_user2 = 0;
    s->mem_miso_len = 0;
    s->mem_mosi_len = 0;
    s->mem_rd_st = 0;
    s->misc = 0;
    s->cache_fctrl = 0;
    s->fsm = 0;
    s->mem_sus_st = 0;
}

static void esp32s2_spi_init(Object *obj)
{
    ESP32S2SpiState *s = ESP32S2_SPI(obj);
    SysBusDevice *sbd = SYS_BUS_DEVICE(obj);

    memory_region_init_io(&s->iomem, obj, &esp32s2_spi_ops, s,
                          TYPE_ESP32S2_SPI, ESP32S2_SPI_IO_SIZE);
    sysbus_init_mmio(sbd, &s->iomem);

    s->spi = ssi_create_bus(DEVICE(obj), "spi");
    qdev_init_gpio_out_named(DEVICE(obj), s->cs_gpio, SSI_GPIO_CS, ESP32S2_SPI_CS_COUNT);

    s->date = 0x2008800;
    esp32s2_spi_reset(DEVICE(obj));
}

static const TypeInfo esp32s2_spi_info = {
    .name = TYPE_ESP32S2_SPI,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(ESP32S2SpiState),
    .instance_init = esp32s2_spi_init
};

static void esp32s2_spi_register_types(void)
{
    type_register_static(&esp32s2_spi_info);
}

type_init(esp32s2_spi_register_types)
