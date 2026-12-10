/*
 * ESP32-S2 UART emulation
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include "hw/char/esp32_uart.h"

#define TYPE_ESP32S2_UART "esp32s2.uart"
#define ESP32S2_UART(obj) OBJECT_CHECK(ESP32S2UARTState, (obj), TYPE_ESP32S2_UART)
#define ESP32S2_UART_GET_CLASS(obj) \
    OBJECT_GET_CLASS(ESP32S2UARTClass, obj, TYPE_ESP32S2_UART)
#define ESP32S2_UART_CLASS(klass) \
    OBJECT_CLASS_CHECK(ESP32S2UARTClass, klass, TYPE_ESP32S2_UART)

/* Reset defaults from ESP-IDF soc/esp32s2/register/soc/uart_reg.h */
#define ESP32S2_UART_CONF1_RESET        ((0x60u << 9) | 0x60u)
#define ESP32S2_UART_AT_CMD_CHAR_RESET  ((0x3u << 8) | 0x2bu)
#define ESP32S2_UART_MEM_CONF_RESET     ((0xau << 16) | (1u << 4) | (1u << 1))
#define ESP32S2_UART_DATE_RESET         0x19031400u
#define ESP32S2_UART_BITS_PER_SYMBOL    10u

typedef struct ESP32S2UARTState {
    ESP32UARTState parent;
    uint32_t conf1;
    uint32_t at_cmd_char;
    uint32_t mem_conf;
    uint32_t date;
} ESP32S2UARTState;

typedef struct ESP32S2UARTClass {
    ESP32UARTClass parent_class;
    DeviceRealize parent_realize;
    ResettablePhases parent_phases;
    uint64_t (*parent_uart_read)(void *opaque, hwaddr addr, unsigned int size);
    void (*parent_uart_write)(void *opaque, hwaddr addr, uint64_t value,
                              unsigned int size);
} ESP32S2UARTClass;

/* ESP32-S2 UART register differences vs ESP32 / ESP32-S3 (soc/esp32s2/uart_reg.h) */
REG32(ESP32S2_UART_CONF1, 0x24)
    FIELD(ESP32S2_UART_CONF1, RXFIFO_FULL_THRHD, 0, 9)
    FIELD(ESP32S2_UART_CONF1, TXFIFO_EMPTY_THRHD, 9, 9)
    FIELD(ESP32S2_UART_CONF1, RX_TOUT_EN, 31, 1)

REG32(ESP32S2_UART_AT_CMD_CHAR, 0x58)
    FIELD(ESP32S2_UART_AT_CMD_CHAR, AT_CMD_CHAR, 0, 8)
    FIELD(ESP32S2_UART_AT_CMD_CHAR, CHAR_NUM, 8, 8)

REG32(ESP32S2_UART_MEM_CONF, 0x5c)
    FIELD(ESP32S2_UART_MEM_CONF, RX_SIZE, 1, 3)
    FIELD(ESP32S2_UART_MEM_CONF, TX_SIZE, 4, 3)
    FIELD(ESP32S2_UART_MEM_CONF, RX_FLOW_THRHD, 7, 9)
    FIELD(ESP32S2_UART_MEM_CONF, RX_TOUT_THRHD, 16, 10)
    FIELD(ESP32S2_UART_MEM_CONF, MEM_FORCE_PD, 26, 1)
    FIELD(ESP32S2_UART_MEM_CONF, MEM_FORCE_PU, 27, 1)

REG32(ESP32S2_UART_MEM_TX_STATUS, 0x60)
    FIELD(ESP32S2_UART_MEM_TX_STATUS, APB_TX_WADDR, 0, 10)
    FIELD(ESP32S2_UART_MEM_TX_STATUS, TX_RADDR, 11, 10)

REG32(ESP32S2_UART_MEM_RX_STATUS, 0x64)
    FIELD(ESP32S2_UART_MEM_RX_STATUS, APB_RX_RADDR, 0, 10)
    FIELD(ESP32S2_UART_MEM_RX_STATUS, RX_WADDR, 11, 10)

REG32(ESP32S2_UART_DATE, 0x74)
