/*
 * ESP32-S2 Conformance: Flash (SPI0/1), 64 KB EXTMEM MMU, NVS & OTA A/B Rollback
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "conformance.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include "esp_flash.h"
#include "esp_flash_encrypt.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#define NVS_NS "conf_ns"
#define NVS_KEY_MAGIC "magic"
#define NVS_KEY_BLOB "blob"
#define NVS_KEY_OTA_STAGE "ota_stage"
#define NVS_MAGIC_VAL 0x52A5C0DEU

static const uint8_t NVS_BLOB_EXPECTED[16] = {
    0x10, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76, 0x87,
    0x98, 0xa9, 0xba, 0xcb, 0xdc, 0xed, 0xfe, 0x0f,
};

bool test_flash_mmu_nvs(void)
{
    const char *S = "flash";
    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, 0x40, "test_data");
    CONF_CHECK(part != NULL, S, "test_data partition not found");
    CONF_CHECK(part->size == 0x10000, S,
               "unexpected test_data size: 0x%" PRIx32, part->size);

    /* 1. Sector erase (SE) and verify 0xFF */
    CONF_CHECK(esp_partition_erase_range(part, 0, 0x10000) == ESP_OK, S,
               "esp_partition_erase_range failed");
    uint8_t buf[512];
    CONF_CHECK(esp_partition_read(part, 0, buf, sizeof(buf)) == ESP_OK, S,
               "esp_partition_read after erase failed");
    for (size_t i = 0; i < sizeof(buf); i++) {
        CONF_CHECK(buf[i] == 0xFF, S,
                   "erased byte[%zu] = 0x%02x (expected 0xFF)", i, buf[i]);
    }

    /* 2. Page program (PP) across page boundaries and unaligned offsets */
    uint8_t pattern[512];
    for (size_t i = 0; i < sizeof(pattern); i++) {
        pattern[i] = (uint8_t)((i * 37u + 0x5Au) & 0xFFu);
    }
    CONF_CHECK(esp_partition_write(part, 0, pattern, sizeof(pattern)) == ESP_OK,
               S, "esp_partition_write at 0 failed");
    CONF_CHECK(esp_partition_write(part, 0x8003, pattern, 257) == ESP_OK,
               S, "esp_partition_write unaligned at 0x8003 failed");

    memset(buf, 0, sizeof(buf));
    CONF_CHECK(esp_partition_read(part, 0, buf, sizeof(buf)) == ESP_OK, S,
               "esp_partition_read(0) failed");
    CONF_CHECK(memcmp(buf, pattern, sizeof(pattern)) == 0, S,
               "SPI readback mismatch at offset 0");

    memset(buf, 0, sizeof(buf));
    CONF_CHECK(esp_partition_read(part, 0x8003, buf, 257) == ESP_OK, S,
               "esp_partition_read(0x8003) failed");
    CONF_CHECK(memcmp(buf, pattern, 257) == 0, S,
               "SPI readback mismatch at offset 0x8003");

    /* 3. 64 KB EXTMEM MMU data mapping readback */
    const void *mmap_ptr = NULL;
    esp_partition_mmap_handle_t mmap_handle = 0;
    CONF_CHECK(esp_partition_mmap(part, 0, part->size,
                                  ESP_PARTITION_MMAP_DATA,
                                  &mmap_ptr, &mmap_handle) == ESP_OK,
               S, "esp_partition_mmap failed");
    const uint8_t *mapped = (const uint8_t *)mmap_ptr;
    CONF_CHECK(memcmp(mapped, pattern, sizeof(pattern)) == 0, S,
               "EXTMEM MMU readback mismatch at offset 0");
    CONF_CHECK(memcmp(mapped + 0x8003, pattern, 257) == 0, S,
               "EXTMEM MMU readback mismatch at offset 0x8003");
    esp_partition_munmap(mmap_handle);

    /* 4. NVS write & immediate readback (persistence checked on next boot) */
    nvs_handle_t nvs = 0;
    CONF_CHECK(nvs_open(NVS_NS, NVS_READWRITE, &nvs) == ESP_OK, S,
               "nvs_open failed");
    CONF_CHECK(nvs_set_u32(nvs, NVS_KEY_MAGIC, NVS_MAGIC_VAL) == ESP_OK, S,
               "nvs_set_u32 failed");
    CONF_CHECK(nvs_set_blob(nvs, NVS_KEY_BLOB, NVS_BLOB_EXPECTED,
                            sizeof(NVS_BLOB_EXPECTED)) == ESP_OK,
               S, "nvs_set_blob failed");
    CONF_CHECK(nvs_commit(nvs) == ESP_OK, S, "nvs_commit failed");

    uint32_t read_val = 0;
    CONF_CHECK(nvs_get_u32(nvs, NVS_KEY_MAGIC, &read_val) == ESP_OK &&
               read_val == NVS_MAGIC_VAL,
               S, "nvs_get_u32 mismatch: 0x%" PRIx32, read_val);
    nvs_close(nvs);
    return true;
}

bool test_nvs_persist_check(void)
{
    const char *S = "nvs_check";
    nvs_handle_t nvs = 0;
    CONF_CHECK(nvs_open(NVS_NS, NVS_READONLY, &nvs) == ESP_OK, S,
               "nvs_open readonly failed");

    uint32_t read_val = 0;
    CONF_CHECK(nvs_get_u32(nvs, NVS_KEY_MAGIC, &read_val) == ESP_OK &&
               read_val == NVS_MAGIC_VAL,
               S, "persisted NVS u32 mismatch: 0x%" PRIx32, read_val);

    uint8_t blob[sizeof(NVS_BLOB_EXPECTED)] = { 0 };
    size_t blob_len = sizeof(blob);
    CONF_CHECK(nvs_get_blob(nvs, NVS_KEY_BLOB, blob, &blob_len) == ESP_OK &&
               blob_len == sizeof(NVS_BLOB_EXPECTED) &&
               memcmp(blob, NVS_BLOB_EXPECTED, sizeof(blob)) == 0,
               S, "persisted NVS blob mismatch");

    nvs_close(nvs);
    return true;
}

static void set_ota_stage(uint32_t stage)
{
    nvs_handle_t nvs = 0;
    ESP_ERROR_CHECK(nvs_open(NVS_NS, NVS_READWRITE, &nvs));
    ESP_ERROR_CHECK(nvs_set_u32(nvs, NVS_KEY_OTA_STAGE, stage));
    ESP_ERROR_CHECK(nvs_commit(nvs));
    nvs_close(nvs);
}

static uint32_t get_ota_stage(void)
{
    nvs_handle_t nvs = 0;
    uint32_t stage = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) == ESP_OK) {
        (void)nvs_get_u32(nvs, NVS_KEY_OTA_STAGE, &stage);
        nvs_close(nvs);
    }
    return stage;
}

/*
 * Copy the currently running app image from ota_0 into ota_1 using official
 * esp_ota_begin / esp_ota_write / esp_ota_end APIs.
 */
static bool copy_running_to_next_ota(const esp_partition_t **out_next)
{
    const char *S = "ota";
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    CONF_CHECK(running != NULL && next != NULL && running != next, S,
               "invalid running/next OTA partitions");

    /* Copy first 1 MB (well past app size; esp_ota_end validates exact image). */
    size_t copy_size = running->size;
    /* Read image header + segments via esp_image_get_metadata would also work;
     * copying the full partition or up to 0x100000 bytes is clean and exact. */
    if (copy_size > 0x100000) {
        copy_size = 0x100000;
    }

    esp_ota_handle_t handle = 0;
    CONF_CHECK(esp_ota_begin(next, OTA_SIZE_UNKNOWN, &handle) == ESP_OK, S,
               "esp_ota_begin failed");

    uint8_t *chunk = malloc(4096);
    CONF_CHECK(chunk != NULL, S, "malloc failed");

    bool ok = true;
    for (size_t off = 0; off < copy_size; off += 4096) {
        if (esp_partition_read(running, off, chunk, 4096) != ESP_OK ||
            esp_ota_write(handle, chunk, 4096) != ESP_OK) {
            ok = false;
            break;
        }
    }
    free(chunk);

    CONF_CHECK(ok, S, "esp_ota_write loop failed");
    CONF_CHECK(esp_ota_end(handle) == ESP_OK, S, "esp_ota_end failed");
    *out_next = next;
    return true;
}

bool test_ota_start(void)
{
    const char *S = "ota";
    const esp_partition_t *running = esp_ota_get_running_partition();
    CONF_CHECK(running != NULL && strcmp(running->label, "ota_0") == 0, S,
               "expected to start OTA test on ota_0, got %s",
               running ? running->label : "null");

    const esp_partition_t *next = NULL;
    if (!copy_running_to_next_ota(&next)) {
        return false;
    }
    CONF_CHECK(strcmp(next->label, "ota_1") == 0, S,
               "expected next partition ota_1, got %s", next->label);

    /* Stage 1: switch to ota_1 (PENDING_VERIFY), reboot without confirming -> rollback! */
    set_ota_stage(1);
    CONF_CHECK(esp_ota_set_boot_partition(next) == ESP_OK, S,
               "esp_ota_set_boot_partition(ota_1) failed");
    printf("OTA_STAGE 1 rebooting_to_ota_1_for_rollback\n");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(20));
    esp_restart();
    return true; /* unreachable */
}

void test_ota_check_boot_state(void)
{
    uint32_t stage = get_ota_stage();
    if (stage == 0) {
        return;
    }

    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    esp_ota_get_state_partition(running, &state);

    if (stage == 1) {
        if (strcmp(running->label, "ota_1") != 0 ||
            state != ESP_OTA_IMG_PENDING_VERIFY) {
            set_ota_stage(0);
            printf("TEST_FAIL ota: stage 1 expected ota_1 PENDING_VERIFY, got %s state=%d\n",
                   running->label, (int)state);
            fflush(stdout);
            return;
        }
        /* Intentionally do NOT confirm -> bootloader must roll back to ota_0! */
        set_ota_stage(2);
        printf("OTA_STAGE 2 unconfirmed_ota_1_rebooting_for_rollback\n");
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(20));
        esp_restart();
    } else if (stage == 2) {
        const esp_partition_t *ota1 = esp_partition_find_first(
            ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, NULL);
        esp_ota_img_states_t ota1_state = ESP_OTA_IMG_UNDEFINED;
        if (ota1) {
            esp_ota_get_state_partition(ota1, &ota1_state);
        }
        if (strcmp(running->label, "ota_0") != 0 ||
            ota1_state != ESP_OTA_IMG_ABORTED) {
            set_ota_stage(0);
            printf("TEST_FAIL ota: stage 2 rollback failed, running=%s ota1_state=%d\n",
                   running->label, (int)ota1_state);
            fflush(stdout);
            return;
        }
        /* Stage 3: set ota_1 bootable again and confirm it this time */
        set_ota_stage(3);
        ESP_ERROR_CHECK(esp_ota_set_boot_partition(ota1));
        printf("OTA_STAGE 3 rollback_verified_rebooting_to_ota_1_to_confirm\n");
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(20));
        esp_restart();
    } else if (stage == 3) {
        if (strcmp(running->label, "ota_1") != 0) {
            set_ota_stage(0);
            printf("TEST_FAIL ota: stage 3 expected ota_1, got %s\n",
                   running->label);
            fflush(stdout);
            return;
        }
        ESP_ERROR_CHECK(esp_ota_mark_app_valid_cancel_rollback());
        set_ota_stage(4);
        printf("OTA_STAGE 4 confirmed_ota_1_rebooting_to_verify_stickiness\n");
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(20));
        esp_restart();
    } else if (stage == 4) {
        set_ota_stage(0);
        if (strcmp(running->label, "ota_1") != 0 ||
            state != ESP_OTA_IMG_VALID) {
            printf("TEST_FAIL ota: stage 4 expected ota_1 VALID, got %s state=%d\n",
                   running->label, (int)state);
        } else {
            printf("TEST_PASS ota\n");
        }
        fflush(stdout);
    }
}

bool test_flash_encryption(void)
{
    const char *S = "flash_enc";
    CONF_CHECK(esp_flash_encryption_enabled(), S,
               "esp_flash_encryption_enabled() returned false");

    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, 0x40, "enc_data");
    CONF_CHECK(part != NULL, S, "enc_data partition not found");
    CONF_CHECK(part->encrypted, S, "enc_data partition not marked encrypted");
    CONF_CHECK(part->address == 0x330000 && part->size == 0x10000, S,
               "unexpected enc_data geometry: 0x%" PRIx32 " size 0x%" PRIx32,
               part->address, part->size);

    CONF_CHECK(esp_partition_erase_range(part, 0, 0x10000) == ESP_OK, S,
               "esp_partition_erase_range(enc_data) failed");

    /* 1. esp_partition_write() / esp_partition_read() on encrypted partition */
    uint8_t pat1[256];
    for (size_t i = 0; i < sizeof(pat1); i++) {
        pat1[i] = (uint8_t)((i * 41u + 0xA5u) & 0xFFu);
    }
    CONF_CHECK(esp_partition_write(part, 0, pat1, sizeof(pat1)) == ESP_OK, S,
               "esp_partition_write(enc_data, 0) failed");

    uint8_t rd1[256] = { 0 };
    CONF_CHECK(esp_partition_read(part, 0, rd1, sizeof(rd1)) == ESP_OK, S,
               "esp_partition_read(enc_data, 0) failed");
    CONF_CHECK(memcmp(rd1, pat1, sizeof(pat1)) == 0, S,
               "esp_partition_read(enc_data, 0) plaintext mismatch");

    /* Verify raw flash contains ciphertext, not plaintext */
    uint8_t raw1[256] = { 0 };
    CONF_CHECK(esp_partition_read_raw(part, 0, raw1, sizeof(raw1)) == ESP_OK, S,
               "esp_partition_read_raw(enc_data, 0) failed");
    CONF_CHECK(memcmp(raw1, pat1, sizeof(pat1)) != 0, S,
               "enc_data raw flash unexpectedly matches plaintext");

    /* 2. Direct esp_flash_write_encrypted() at offset 0x1000 */
    uint8_t pat2[128];
    for (size_t i = 0; i < sizeof(pat2); i++) {
        pat2[i] = (uint8_t)((i * 73u + 0x3Cu) & 0xFFu);
    }
    CONF_CHECK(esp_flash_write_encrypted(part->flash_chip,
                                         part->address + 0x1000,
                                         pat2, sizeof(pat2)) == ESP_OK,
               S, "esp_flash_write_encrypted(enc_data + 0x1000) failed");

    uint8_t rd2[128] = { 0 };
    CONF_CHECK(esp_partition_read(part, 0x1000, rd2, sizeof(rd2)) == ESP_OK, S,
               "esp_partition_read(enc_data, 0x1000) failed");
    CONF_CHECK(memcmp(rd2, pat2, sizeof(pat2)) == 0, S,
               "esp_partition_read(enc_data, 0x1000) plaintext mismatch");

    /* 3. Transparent cache decryption via esp_partition_mmap() */
    const void *mmap_ptr = NULL;
    esp_partition_mmap_handle_t mmap_handle = 0;
    CONF_CHECK(esp_partition_mmap(part, 0, part->size,
                                  ESP_PARTITION_MMAP_DATA,
                                  &mmap_ptr, &mmap_handle) == ESP_OK,
               S, "esp_partition_mmap(enc_data) failed");
    const uint8_t *mapped = (const uint8_t *)mmap_ptr;
    CONF_CHECK(memcmp(mapped, pat1, sizeof(pat1)) == 0, S,
               "esp_partition_mmap(enc_data, 0) mismatch");
    CONF_CHECK(memcmp(mapped + 0x1000, pat2, sizeof(pat2)) == 0, S,
               "esp_partition_mmap(enc_data, 0x1000) mismatch");
    esp_partition_munmap(mmap_handle);

    return true;
}

bool test_flash_enc_ota(void)
{
    const char *S = "flash_enc_ota";
    CONF_CHECK(esp_flash_encryption_enabled(), S,
               "esp_flash_encryption_enabled() returned false");

    const esp_partition_t *next = NULL;
    if (!copy_running_to_next_ota(&next)) {
        return false;
    }
    CONF_CHECK(esp_ota_set_boot_partition(next) == ESP_OK, S,
               "esp_ota_set_boot_partition(ota_1) failed");
    return true;
}
