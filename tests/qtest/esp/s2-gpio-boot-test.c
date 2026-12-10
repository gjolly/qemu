/*
 * ESP32-S2 GPIO0 / BOOT button board-pin, interrupt, and strapping reset qtest.
 *
 * Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "esp-qtest.h"
#include "qapi/qmp/qdict.h"

#define S2_GPIO_BASE            0x3f404000U
#define S2_GPIO_STRAP           (S2_GPIO_BASE + 0x38)
#define S2_GPIO_IN              (S2_GPIO_BASE + 0x3c)
#define S2_GPIO_STATUS          (S2_GPIO_BASE + 0x44)
#define S2_GPIO_STATUS_W1TC     (S2_GPIO_BASE + 0x4c)
#define S2_GPIO_PCPU_INT        (S2_GPIO_BASE + 0x5c)
#define S2_GPIO_PIN0            (S2_GPIO_BASE + 0x74)

#define S2_INTMATRIX_BASE       0x3f4c2000U
#define S2_INTMATRIX_STATUS0    (S2_INTMATRIX_BASE + 0x17c)
#define S2_GPIO_INTR_SOURCE     23U

#define GPIO_PIN_INT_TYPE_POSEDGE   (1U << 7)
#define GPIO_PIN_INT_TYPE_NEGEDGE   (2U << 7)
#define GPIO_PIN_INT_ENA_PCPU       (1U << 13)

static void qmp_set_boot_button(QTestState *qts, bool pressed)
{
    QDict *resp = qtest_qmp(qts,
        "{ 'execute': 'qom-set', 'arguments': "
        "{ 'path': '/machine', 'property': 'boot-button', 'value': %i } }",
        pressed ? 1 : 0);
    g_assert_false(qdict_haskey(resp, "error"));
    qobject_unref(resp);
}

static bool qmp_get_boot_button(QTestState *qts)
{
    QDict *resp = qtest_qmp(qts,
        "{ 'execute': 'qom-get', 'arguments': "
        "{ 'path': '/machine', 'property': 'boot-button' } }");
    g_assert_false(qdict_haskey(resp, "error"));
    bool val = qdict_get_bool(resp, "return");
    qobject_unref(resp);
    return val;
}

static void qmp_system_reset(QTestState *qts)
{
    QDict *resp = qtest_qmp(qts, "{ 'execute': 'system_reset' }");
    g_assert_false(qdict_haskey(resp, "error"));
    qobject_unref(resp);
}

static void test_s2_boot_button_gpio_and_irq(void)
{
    QTestState *qts = qtest_init("-machine esp32s2");

    /* Default: BOOT released -> GPIO0 high (1), SPI_FAST_FLASH_BOOT (0x8). */
    g_assert_false(qmp_get_boot_button(qts));
    g_assert_cmphex(qtest_readl(qts, S2_GPIO_IN) & 1U, ==, 1U);
    g_assert_cmphex(qtest_readl(qts, S2_GPIO_STRAP), ==, 0x8U);

    /* Configure falling-edge interrupt on GPIO0 routed to PRO CPU. */
    qtest_writel(qts, S2_GPIO_PIN0,
                 GPIO_PIN_INT_TYPE_NEGEDGE | GPIO_PIN_INT_ENA_PCPU);
    g_assert_cmphex(qtest_readl(qts, S2_GPIO_STATUS), ==, 0U);
    g_assert_cmphex(qtest_readl(qts, S2_GPIO_PCPU_INT), ==, 0U);

    /* Press BOOT at runtime: GPIO0 drops to 0, falling-edge IRQ fires, strap unchanged. */
    qmp_set_boot_button(qts, true);
    g_assert_true(qmp_get_boot_button(qts));
    g_assert_cmphex(qtest_readl(qts, S2_GPIO_IN) & 1U, ==, 0U);
    g_assert_cmphex(qtest_readl(qts, S2_GPIO_STRAP), ==, 0x8U);
    g_assert_cmphex(qtest_readl(qts, S2_GPIO_STATUS) & 1U, ==, 1U);
    g_assert_cmphex(qtest_readl(qts, S2_GPIO_PCPU_INT) & 1U, ==, 1U);
    g_assert_cmphex(qtest_readl(qts, S2_INTMATRIX_STATUS0) & (1U << S2_GPIO_INTR_SOURCE),
                    !=, 0U);

    /* Clear interrupt status and verify deassertion. */
    qtest_writel(qts, S2_GPIO_STATUS_W1TC, 1U);
    g_assert_cmphex(qtest_readl(qts, S2_GPIO_STATUS), ==, 0U);
    g_assert_cmphex(qtest_readl(qts, S2_GPIO_PCPU_INT), ==, 0U);

    /* Switch to rising-edge interrupt, release BOOT -> GPIO0 rises to 1 and IRQ fires. */
    qtest_writel(qts, S2_GPIO_PIN0,
                 GPIO_PIN_INT_TYPE_POSEDGE | GPIO_PIN_INT_ENA_PCPU);
    qmp_set_boot_button(qts, false);
    g_assert_false(qmp_get_boot_button(qts));
    g_assert_cmphex(qtest_readl(qts, S2_GPIO_IN) & 1U, ==, 1U);
    g_assert_cmphex(qtest_readl(qts, S2_GPIO_STATUS) & 1U, ==, 1U);
    g_assert_cmphex(qtest_readl(qts, S2_GPIO_PCPU_INT) & 1U, ==, 1U);

    qtest_quit(qts);
}

static void test_s2_boot_button_strap_reset(void)
{
    QTestState *qts = qtest_init("-machine esp32s2");

    /* Hold BOOT across system_reset -> latches DOWNLOAD_BOOT (0x0). */
    qmp_set_boot_button(qts, true);
    qmp_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, S2_GPIO_STRAP), ==, 0x0U);
    g_assert_cmphex(qtest_readl(qts, S2_GPIO_IN) & 1U, ==, 0U);

    /* Release BOOT after reset -> GPIO_IN returns to 1, strap remains 0x0 until next reset. */
    qmp_set_boot_button(qts, false);
    g_assert_cmphex(qtest_readl(qts, S2_GPIO_IN) & 1U, ==, 1U);
    g_assert_cmphex(qtest_readl(qts, S2_GPIO_STRAP), ==, 0x0U);

    /* Reset with BOOT released -> latches SPI_FAST_FLASH_BOOT (0x8). */
    qmp_system_reset(qts);
    g_assert_cmphex(qtest_readl(qts, S2_GPIO_STRAP), ==, 0x8U);
    g_assert_cmphex(qtest_readl(qts, S2_GPIO_IN) & 1U, ==, 1U);

    qtest_quit(qts);
}

static void register_s2_gpio_boot_tests(void)
{
    if (qtest_has_machine("esp32s2")) {
        qtest_add_func("/esp/gpio/esp32s2/boot-button-runtime",
                       test_s2_boot_button_gpio_and_irq);
        qtest_add_func("/esp/gpio/esp32s2/boot-button-strap-reset",
                       test_s2_boot_button_strap_reset);
    }
}

ESP_QTEST_SUITE(register_s2_gpio_boot_tests)
