/*
 * ESP32-S2 UART emulation
 *
 * Overrides ESP32 UART register bitfields and offsets that differ on ESP32-S2
 * (ESP-IDF soc/esp32s2/register/soc/uart_reg.h):
 *   - UART_CONF1 (0x24): RXFIFO_FULL_THRHD[8:0], TXFIFO_EMPTY_THRHD[17:9],
 *     RX_TOUT_EN[31].
 *   - UART_AT_CMD_CHAR (0x58): shifted from ESP32's 0x54 (avoids ESP32 MEM_CONF).
 *   - UART_MEM_CONF (0x5c): RX_SIZE[3:1], TX_SIZE[6:4], RX_TOUT_THRHD[25:16]
 *     (in symbol/byte times, converted to bit times for esp32_uart_set_rx_timeout).
 *   - UART_MEM_TX_STATUS (0x60): RO TX FIFO pointers (avoids ESP32 MEM_RX_STATUS).
 *   - UART_MEM_RX_STATUS (0x64): RO APB_RX_RADDR[9:0], RX_WADDR[20:11].
 *   - UART_DATE (0x74): default 0x19031400.
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/module.h"
#include "hw/char/esp32s2_uart.h"

static uint64_t esp32s2_uart_read(void *opaque, hwaddr addr, unsigned int size)
{
    ESP32S2UARTClass *klass = ESP32S2_UART_GET_CLASS(opaque);
    ESP32S2UARTState *s = ESP32S2_UART(opaque);

    switch (addr) {
    case A_ESP32S2_UART_CONF1:
        return s->conf1;
    case A_ESP32S2_UART_AT_CMD_CHAR:
        return s->at_cmd_char;
    case A_ESP32S2_UART_MEM_CONF:
        return s->mem_conf;
    case A_ESP32S2_UART_MEM_TX_STATUS:
        /* TX FIFO is drained synchronously; APB_TX_WADDR == TX_RADDR == 0 */
        return 0;
    case A_ESP32S2_UART_MEM_RX_STATUS: {
        uint32_t r = 0;
        r = FIELD_DP32(r, ESP32S2_UART_MEM_RX_STATUS, APB_RX_RADDR,
                       s->parent.rx_rd);
        r = FIELD_DP32(r, ESP32S2_UART_MEM_RX_STATUS, RX_WADDR,
                       s->parent.rx_wr);
        return r;
    }
    case A_ESP32S2_UART_DATE:
        return s->date;
    default:
        return klass->parent_uart_read(opaque, addr, size);
    }
}

static void esp32s2_uart_write(void *opaque, hwaddr addr,
                               uint64_t value, unsigned int size)
{
    ESP32S2UARTClass *klass = ESP32S2_UART_GET_CLASS(opaque);
    ESP32S2UARTState *s = ESP32S2_UART(opaque);

    switch (addr) {
    case A_ESP32S2_UART_AT_CMD_CHAR:
        s->at_cmd_char = value;
        break;

    case A_ESP32S2_UART_MEM_CONF: {
        uint32_t symbols;
        s->mem_conf = value;
        symbols = FIELD_EX32(value, ESP32S2_UART_MEM_CONF, RX_TOUT_THRHD);
        s->parent.rx_tout_thres = symbols * ESP32S2_UART_BITS_PER_SYMBOL;
        esp32_uart_set_rx_timeout(&s->parent);
        break;
    }

    case A_ESP32S2_UART_MEM_TX_STATUS:
    case A_ESP32S2_UART_MEM_RX_STATUS:
        /* Read-only status registers */
        break;

    case A_ESP32S2_UART_DATE:
        s->date = value;
        break;

    case A_ESP32S2_UART_CONF1:
        s->conf1 = value;
        s->parent.rx_tout_ena = FIELD_EX32(value, ESP32S2_UART_CONF1,
                                           RX_TOUT_EN);
        s->parent.tx_empty_threshold = FIELD_EX32(value, ESP32S2_UART_CONF1,
                                                  TXFIFO_EMPTY_THRHD);
        s->parent.rx_full_threshold = FIELD_EX32(value, ESP32S2_UART_CONF1,
                                                 RXFIFO_FULL_THRHD);
        esp32_uart_set_rx_timeout(&s->parent);
        esp32_uart_update_irq(&s->parent);
        break;

    default:
        klass->parent_uart_write(opaque, addr, value, size);
        break;
    }
}

static void esp32s2_uart_reset_hold(Object *obj, ResetType type)
{
    ESP32S2UARTClass *klass = ESP32S2_UART_GET_CLASS(obj);
    ESP32S2UARTState *s = ESP32S2_UART(obj);

    if (klass->parent_phases.hold) {
        klass->parent_phases.hold(obj, type);
    }

    s->conf1 = ESP32S2_UART_CONF1_RESET;
    s->at_cmd_char = ESP32S2_UART_AT_CMD_CHAR_RESET;
    s->mem_conf = ESP32S2_UART_MEM_CONF_RESET;
    s->date = ESP32S2_UART_DATE_RESET;

    s->parent.rx_tout_ena = false;
    s->parent.rx_full_threshold = FIELD_EX32(s->conf1, ESP32S2_UART_CONF1,
                                             RXFIFO_FULL_THRHD);
    s->parent.tx_empty_threshold = FIELD_EX32(s->conf1, ESP32S2_UART_CONF1,
                                              TXFIFO_EMPTY_THRHD);
    s->parent.rx_tout_thres = FIELD_EX32(s->mem_conf, ESP32S2_UART_MEM_CONF,
                                         RX_TOUT_THRHD) *
                              ESP32S2_UART_BITS_PER_SYMBOL;
}

static void esp32s2_uart_realize(DeviceState *dev, Error **errp)
{
    ESP32S2UARTClass *klass = ESP32S2_UART_GET_CLASS(dev);

    klass->parent_realize(dev, errp);
}

static void esp32s2_uart_class_init(ObjectClass *klass, void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    ResettableClass *rc = RESETTABLE_CLASS(klass);
    ESP32S2UARTClass *esp32s2 = ESP32S2_UART_CLASS(klass);
    ESP32UARTClass *esp32 = ESP32_UART_CLASS(klass);

    device_class_set_parent_realize(dc, esp32s2_uart_realize,
                                    &esp32s2->parent_realize);
    resettable_class_set_parent_phases(rc, NULL, esp32s2_uart_reset_hold, NULL,
                                       &esp32s2->parent_phases);
    esp32s2->parent_uart_read = esp32->uart_read;
    esp32s2->parent_uart_write = esp32->uart_write;
    esp32->uart_read = esp32s2_uart_read;
    esp32->uart_write = esp32s2_uart_write;
}

static const TypeInfo esp32s2_uart_info = {
    .name = TYPE_ESP32S2_UART,
    .parent = TYPE_ESP32_UART,
    .instance_size = sizeof(ESP32S2UARTState),
    .class_init = esp32s2_uart_class_init,
    .class_size = sizeof(ESP32S2UARTClass),
};

static void esp32s2_uart_register_types(void)
{
    type_register_static(&esp32s2_uart_info);
}

type_init(esp32s2_uart_register_types)
