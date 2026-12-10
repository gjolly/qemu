/*
 * ESP32-S2 QEMU Conformance Test Firmware — entry point & command dispatcher
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "conformance.h"

#include <string.h>
#include "driver/uart.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

static void run_suite(const char *name, bool (*fn)(void))
{
    printf("TEST_START %s\n", name);
    fflush(stdout);
    bool ok = fn();
    if (ok) {
        printf("TEST_PASS %s\n", name);
    }
    fflush(stdout);
}

static size_t read_uart_line(char *buf, size_t max_len)
{
    size_t pos = 0;
    while (pos + 1 < max_len) {
        uint8_t ch = 0;
        int n = uart_read_bytes(UART_NUM_0, &ch, 1, pdMS_TO_TICKS(100));
        if (n <= 0) {
            continue;
        }
        if (ch == '\r') {
            continue;
        }
        if (ch == '\n') {
            break;
        }
        buf[pos++] = (char)ch;
    }
    buf[pos] = '\0';
    return pos;
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t ota_state = ESP_OTA_IMG_UNDEFINED;
    esp_ota_get_state_partition(running, &ota_state);
    printf("CONFORMANCE_BOOT part=%s state=%d\n",
           running ? running->label : "unknown", (int)ota_state);
    fflush(stdout);

    /* If an OTA A/B rollback state machine is active, advance it immediately. */
    test_ota_check_boot_state();

    /* Install UART0 driver for deterministic command dispatch from host runner. */
    uart_config_t uart_cfg = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 512, 0, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(UART_NUM_0, &uart_cfg));

    char line[128];
    for (;;) {
        printf("CONFORMANCE_READY\n");
        fflush(stdout);
        read_uart_line(line, sizeof(line));
        if (line[0] == '\0') {
            continue;
        }

        if (strcmp(line, "run timers") == 0) {
            run_suite("timers", test_timers_clocks);
        } else if (strcmp(line, "run sha") == 0) {
            run_suite("sha", test_crypto_sha);
        } else if (strcmp(line, "run aes") == 0) {
            run_suite("aes", test_crypto_aes);
        } else if (strcmp(line, "run rsa") == 0) {
            run_suite("rsa", test_crypto_rsa);
        } else if (strcmp(line, "run rng") == 0) {
            run_suite("rng", test_crypto_rng);
        } else if (strcmp(line, "run flash") == 0) {
            run_suite("flash", test_flash_mmu_nvs);
        } else if (strcmp(line, "run nvs_check") == 0) {
            run_suite("nvs_check", test_nvs_persist_check);
        } else if (strcmp(line, "run efuse_hmac") == 0) {
            run_suite("efuse_hmac", test_efuse_and_hmac);
        } else if (strcmp(line, "run efuse_persist_check") == 0) {
            run_suite("efuse_persist_check", test_efuse_persist_check);
        } else if (strcmp(line, "run efuse_security_fields") == 0) {
            run_suite("efuse_security_fields", test_efuse_security_fields);
        } else if (strcmp(line, "run gpio0") == 0) {
            run_suite("gpio0", test_gpio0_isr);
        } else if (strcmp(line, "run ota") == 0) {
            run_suite("ota", test_ota_start);
        } else if (strcmp(line, "run flash_enc") == 0) {
            run_suite("flash_enc", test_flash_encryption);
        } else if (strcmp(line, "run flash_enc_ota") == 0) {
            run_suite("flash_enc_ota", test_flash_enc_ota);
        } else if (strcmp(line, "run usb") == 0) {
            run_suite("usb", test_tinyusb_device);
        } else if (strcmp(line, "reboot") == 0) {
            printf("REBOOTING\n");
            fflush(stdout);
            vTaskDelay(pdMS_TO_TICKS(20));
            esp_restart();
        } else {
            printf("UNKNOWN_CMD %s\n", line);
            fflush(stdout);
        }
    }
}
