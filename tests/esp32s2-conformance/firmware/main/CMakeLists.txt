# Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>

idf_component_register(
    SRCS
        "main.c"
        "test_timers.c"
        "test_crypto.c"
        "test_flash_ota.c"
        "test_efuse_hmac.c"
        "test_gpio_usb.c"
    INCLUDE_DIRS "."
    REQUIRES
        app_update
        efuse
        esp_driver_gpio
        esp_driver_gptimer
        esp_driver_uart
        esp_hw_support
        esp_partition
        esp_system
        esp_timer
        mbedtls
        nvs_flash
        spi_flash
        espressif__esp_tinyusb
)
