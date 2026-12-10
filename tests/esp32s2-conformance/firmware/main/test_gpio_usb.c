/*
 * ESP32-S2 Conformance: GPIO0 (BOOT button) + ISR & TinyUSB Device Stack
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "conformance.h"

#include <string.h>
#include "class/hid/hid_device.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "tinyusb.h"
#include "tusb_cdc_acm.h"

/* --- GPIO0 (BOOT button) runtime level & edge ISR conformance --- */

static volatile int s_gpio0_isr_count = 0;
static volatile int s_gpio0_last_level = -1;
static SemaphoreHandle_t s_gpio0_sem = NULL;

static void IRAM_ATTR gpio0_isr_handler(void *arg)
{
    (void)arg;
    s_gpio0_isr_count++;
    s_gpio0_last_level = gpio_get_level(GPIO_NUM_0);
    BaseType_t woken = pdFALSE;
    if (s_gpio0_sem) {
        xSemaphoreGiveFromISR(s_gpio0_sem, &woken);
    }
    if (woken) {
        portYIELD_FROM_ISR();
    }
}

bool test_gpio0_isr(void)
{
    const char *S = "gpio0";
    s_gpio0_isr_count = 0;
    s_gpio0_last_level = -1;
    if (!s_gpio0_sem) {
        s_gpio0_sem = xSemaphoreCreateCounting(16, 0);
    }
    while (xSemaphoreTake(s_gpio0_sem, 0) == pdTRUE) {
    }

    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << GPIO_NUM_0),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_ANYEDGE,
    };
    CONF_CHECK(gpio_config(&io_conf) == ESP_OK, S, "gpio_config(GPIO0) failed");

    esp_err_t isr_err = gpio_install_isr_service(0);
    CONF_CHECK(isr_err == ESP_OK || isr_err == ESP_ERR_INVALID_STATE, S,
               "gpio_install_isr_service failed: %d", isr_err);
    CONF_CHECK(gpio_isr_handler_add(GPIO_NUM_0, gpio0_isr_handler, NULL) == ESP_OK,
               S, "gpio_isr_handler_add failed");

    /* Initially released (active-low -> high = 1) */
    int init_level = gpio_get_level(GPIO_NUM_0);
    CONF_CHECK(init_level == 1, S, "initial GPIO0 level = %d (expected 1)", init_level);

    /* Signal host runner to toggle boot-button via QMP: press, release, press, release */
    printf("GPIO0_ARMED\n");
    fflush(stdout);

    int expected_levels[4] = { 0, 1, 0, 1 };
    for (int i = 0; i < 4; i++) {
        BaseType_t got = xSemaphoreTake(s_gpio0_sem, pdMS_TO_TICKS(5000));
        CONF_CHECK(got == pdTRUE, S,
                   "timeout waiting for GPIO0 edge %d (count=%d)", i, s_gpio0_isr_count);
        int lvl = gpio_get_level(GPIO_NUM_0);
        CONF_CHECK(lvl == expected_levels[i], S,
                   "edge %d level=%d (expected %d)", i, lvl, expected_levels[i]);
        printf("GPIO0_EDGE %d level=%d\n", i, lvl);
        fflush(stdout);
    }

    gpio_isr_handler_remove(GPIO_NUM_0);
    CONF_CHECK(s_gpio0_isr_count == 4, S,
               "expected 4 GPIO0 ISRs, got %d", s_gpio0_isr_count);
    return true;
}

/* --- TinyUSB composite CDC-ACM + HID device conformance --- */

#define USB_TEST_VID 0x303A
#define USB_TEST_PID 0x4001

#define ITF_NUM_CDC       0
#define ITF_NUM_CDC_DATA  1
#define ITF_NUM_HID       2
#define ITF_NUM_TOTAL     3

#define EPNUM_CDC_NOTIF   0x81
#define EPNUM_CDC_OUT     0x02
#define EPNUM_CDC_IN      0x82
#define EPNUM_HID_IN      0x83

static const uint8_t s_hid_report_desc[] = {
    TUD_HID_REPORT_DESC_GENERIC_INOUT(8)
};

static const tusb_desc_device_t s_usb_dev_desc = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = USB_TEST_VID,
    .idProduct = USB_TEST_PID,
    .bcdDevice = 0x0100,
    .iManufacturer = 0x01,
    .iProduct = 0x02,
    .iSerialNumber = 0x03,
    .bNumConfigurations = 0x01,
};

#define USB_CFG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_HID_DESC_LEN)

static const uint8_t s_usb_cfg_desc[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, USB_CFG_TOTAL_LEN, 0x00, 100),
    TUD_CDC_DESCRIPTOR(ITF_NUM_CDC, 4, EPNUM_CDC_NOTIF, 8, EPNUM_CDC_OUT, EPNUM_CDC_IN, 64),
    TUD_HID_DESCRIPTOR(ITF_NUM_HID, 5, HID_ITF_PROTOCOL_NONE,
                       sizeof(s_hid_report_desc), EPNUM_HID_IN, 16, 10),
};

static const char *s_usb_str_desc[] = {
    (const char[]){ 0x09, 0x04 },
    "QEMU",
    "ESP32-S2 Conformance USB",
    "CONF-0001",
    "Conformance CDC",
    "Conformance HID",
};

uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance)
{
    (void)instance;
    return s_hid_report_desc;
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id,
                               hid_report_type_t report_type,
                               uint8_t *buffer, uint16_t reqlen)
{
    (void)instance;
    (void)report_id;
    (void)report_type;
    if (reqlen >= 8) {
        const uint8_t resp[8] = { 0xC0, 0xDE, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06 };
        memcpy(buffer, resp, 8);
        return 8;
    }
    return 0;
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id,
                           hid_report_type_t report_type,
                           uint8_t const *buffer, uint16_t bufsize)
{
    (void)instance;
    (void)report_id;
    (void)report_type;
    (void)buffer;
    (void)bufsize;
}

static volatile bool s_usb_done = false;
static uint8_t s_cdc_rx_buf[512];

static void cdc_rx_cb(int itf, cdcacm_event_t *event)
{
    (void)event;
    size_t rx_size = 0;
    if (tinyusb_cdcacm_read(itf, s_cdc_rx_buf, sizeof(s_cdc_rx_buf), &rx_size) != ESP_OK ||
        rx_size == 0) {
        return;
    }

    if (rx_size == 4 && memcmp(s_cdc_rx_buf, "INTR", 4) == 0) {
        const uint8_t report[8] = { 0xA5, 0x5A, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
        tud_hid_report(0, report, sizeof(report));
        return;
    }
    if (rx_size == 4 && memcmp(s_cdc_rx_buf, "DONE", 4) == 0) {
        s_usb_done = true;
        return;
    }

    /* Echo Bulk OUT payload back on Bulk IN (handles multi-packet > 64B) */
    size_t sent = 0;
    while (sent < rx_size) {
        size_t q = tinyusb_cdcacm_write_queue(itf, s_cdc_rx_buf + sent, rx_size - sent);
        if (q > 0) {
            sent += q;
        }
        tinyusb_cdcacm_write_flush(itf, pdMS_TO_TICKS(500));
    }
}

bool test_tinyusb_device(void)
{
    const char *S = "usb";
    s_usb_done = false;

    const tinyusb_config_t tusb_cfg = {
        .device_descriptor = &s_usb_dev_desc,
        .string_descriptor = s_usb_str_desc,
        .string_descriptor_count = sizeof(s_usb_str_desc) / sizeof(s_usb_str_desc[0]),
        .external_phy = false,
        .configuration_descriptor = s_usb_cfg_desc,
    };
    CONF_CHECK(tinyusb_driver_install(&tusb_cfg) == ESP_OK, S,
               "tinyusb_driver_install failed");

    const tinyusb_config_cdcacm_t acm_cfg = {
        .usb_dev = TINYUSB_USBDEV_0,
        .cdc_port = TINYUSB_CDC_ACM_0,
        .rx_unread_buf_sz = 512,
        .callback_rx = cdc_rx_cb,
        .callback_rx_wanted_char = NULL,
        .callback_line_state_changed = NULL,
        .callback_line_coding_changed = NULL,
    };
    CONF_CHECK(tusb_cdc_acm_init(&acm_cfg) == ESP_OK, S,
               "tusb_cdc_acm_init failed");

    printf("USB_READY\n");
    fflush(stdout);

    /* Wait up to 15s for host USB/IP conformance client to finish and send "DONE" */
    for (int i = 0; i < 300 && !s_usb_done; i++) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    CONF_CHECK(s_usb_done, S, "timed out waiting for host USB/IP client DONE");
    return true;
}
