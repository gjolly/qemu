/*
 * ESP32-S2 QEMU Conformance Test Firmware
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define CONF_CHECK(cond, suite, fmt, ...)                                      \
    do {                                                                       \
        if (!(cond)) {                                                         \
            printf("TEST_FAIL %s: " fmt "\n", (suite), ##__VA_ARGS__);         \
            fflush(stdout);                                                    \
            return false;                                                      \
        }                                                                      \
    } while (0)

/* Timers, clocks, and software interrupts */
bool test_timers_clocks(void);

/* Crypto accelerators (SHA, AES/GCM, RSA/MPI, RNG) */
bool test_crypto_sha(void);
bool test_crypto_aes(void);
bool test_crypto_rsa(void);
bool test_crypto_rng(void);

/* Flash, 64 KB EXTMEM MMU, NVS persistence, and OTA A/B switch + rollback */
bool test_flash_mmu_nvs(void);
bool test_nvs_persist_check(void);
bool test_ota_start(void);
void test_ota_check_boot_state(void);
bool test_flash_encryption(void);
bool test_flash_enc_ota(void);

/* eFuse controller & HMAC-SHA256 peripheral */
bool test_efuse_and_hmac(void);
bool test_efuse_persist_check(void);
bool test_efuse_security_fields(void);

/* GPIO0 (BOOT button) runtime + ISR & TinyUSB device stack */
bool test_gpio0_isr(void);
bool test_tinyusb_device(void);
