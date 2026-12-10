<!-- Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr> -->

# ESP32-S2 ESP-IDF Conformance Test Suite

Validates QEMU's `esp32s2` machine (`qemu-system-xtensa -M esp32s2`) against
target firmware compiled with official **ESP-IDF v5.5** (drivers, HAL,
`mbedtls` hardware offload, TinyUSB, and ESP32-S2 ROM routines) as well as real
`esptool.py` and `espefuse.py` over USB/IP.

## Coverage

1. **Boot, Flash & EXTMEM MMU (`spi_flash`, `esp_partition`, `esp_ota_ops`, NVS)**
   - ROM -> ESP-IDF v5.5 bootloader -> app boot, 64 KB EXTMEM MMU data mapping,
     flash erase/write/read, NVS persistence across QEMU restarts, and OTA A/B
     slot switching with automatic unconfirmed rollback and confirmed stickiness.
2. **eFuse Controller (`esp_efuse_*` & `espefuse.py`)**
   - `EFUSE_BLK_KEY0..5`, `USER_DATA` RS-coding rules, `BLOCK0` sticky 1-way
     monotonic counter (`ESP_EFUSE_SECURE_VERSION`), `RD_DIS`/`WR_DIS`
     enforcement, backing-file persistence across resets, and S2 security fields
     (`SPI_BOOT_CRYPT_CNT`, `SECURE_BOOT_EN`, `SECURE_BOOT_AGGRESSIVE_REVOKE`,
     `DIS_DOWNLOAD_MODE`, `HARD_DIS_JTAG`, `KEY_PURPOSE_0..5`).
3. **HMAC-SHA256 Peripheral (`esp_hmac_calculate`)**
   - Upstream mode (`HMAC_UP`) using `RD_DIS`-protected `KEY0` (software reads
     all zeros while hardware accesses the real key), verified against software
     HMAC-SHA256 for empty, short, 64-byte-aligned, and multi-block inputs, plus
     negative checks for wrong key purpose and unprogrammed key blocks.
4. **Crypto Accelerators (`mbedtls` HW offload + RNG)**
   - SHA-256 (PIO, CRYPTO_DMA, streaming, 1-bit flip negative check).
   - AES-128/256 ECB, AES-128-CBC (DMA), AES-128-GCM with AAD and tampered-tag
     rejection against NIST vectors.
   - RSA/MPI (`mbedtls_mpi_mul_mpi` and 3072-bit RSA-PSS SHA-256 signature
     verification with tampered-signature and tampered-digest rejection).
   - Hardware RNG (`esp_random` / `esp_fill_random`).
5. **USB-OTG (DWC2 Device Mode) + USB/IP**
   - ROM CDC-ACM (`303a:0002`) enumeration and real `esptool.py` (`chip_id`,
     `write_flash`, `verify_flash`) + `espefuse.py` (`summary`, `burn_efuse`)
     over a pure-Python USB/IP-to-PTY bridge (no host `vhci-hcd` or root needed).
   - TinyUSB composite CDC-ACM + HID device (`303a:4001`): control transfers,
     short and multi-packet (> 64 B) Bulk IN/OUT loopback, and Interrupt IN.
6. **GPIO0 (BOOT button) & Interrupts (`driver/gpio`)**
   - Runtime `gpio_get_level(0)` reads and edge-triggered ISRs driven via QMP
     `boot-button` toggles, plus reset-time strapping (`boot:0x0` vs `boot:0x8`).
7. **Timers, Clocks & Software Interrupts**
   - 64-bit `SYSTIMER` (`esp_timer` one-shot/periodic, FreeRTOS ticks),
     `TIMG0`/`TIMG1` (`gptimer` counter + alarm ISR, slow-clock calibration,
     Task WDT), `DPORT_CPU_INTR_FROM_CPU_0..3`, and 80/160/240 MHz CPU clock
     scaling.
8. **XTS-AES-256 Flash Encryption (Release) & Secure Boot v2**
   - Provisioning `SECURE_BOOT_DIGEST0`, `XTS_AES_256_KEY` (`RD_DIS` + `WR_DIS`),
     `SPI_BOOT_CRYPT_CNT=7`, `SECURE_BOOT_EN=1`, and `DIS_DOWNLOAD_MANUAL_ENCRYPT=1`
     via `espefuse.py`, booting a pre-encrypted + RSA-3072-signed bootloader and
     app, exercising `esp_partition_write`/`read`, `esp_flash_write_encrypted`,
     `esp_partition_mmap`, and hardware-encrypted `esp_ota_write` A/B slot switch
     with host `espsecure.py decrypt_flash_data --aes_xts` ciphertext verification.

## Running Locally

With ESP-IDF v5.5 activated (`source $IDF_PATH/export.sh`):

```sh
# 1. Build the conformance firmware
idf.py -C tests/esp32s2-conformance/firmware -B /tmp/esp32s2-conf-fw set-target esp32s2
idf.py -C tests/esp32s2-conformance/firmware -B /tmp/esp32s2-conf-fw build

# 2. Run all 6 conformance phases against qemu-system-xtensa
python3 tests/esp32s2-conformance/run_conformance.py \
  --qemu ./build/qemu-system-xtensa \
  --fw-build-dir /tmp/esp32s2-conf-fw
```
