.. Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>

ESP32-S2 (``esp32s2``)
======================

The ``esp32s2`` machine emulates the Espressif ESP32-S2 single-core Xtensa LX7
SoC (240 MHz) and a board layout with an active-low BOOT button on ``GPIO0``
(matching common ESP32-S2 boards such as the LOLIN S2 mini).

Supported peripherals
---------------------

- **CPU & clocks**: Xtensa LX7 single core with dynamic ``CCOUNT`` clock
  scaling (40 MHz XTAL, 80/160/240 MHz PLL via ``DPORT_SYSCLK_CONF`` /
  ``DPORT_CPU_PER_CONF``)
- **Flash & cache**: SPI0/SPI1 flash controller (``ssi.esp32s2.spi``) with SPI
  NOR read, status-register write (``WRSR`` / QIO), page program (``PP``), and
  sector/block/chip erase (``SE``/``BE``/``CE``), plus EXTMEM 64 KB-page
  I/D-cache MMU (``esp32s2.cache`` at ``0x61800000``)
- **Interrupts & timers**: ESP32-S2 interrupt matrix (``esp32s2.intmatrix``),
  software interrupts ``DPORT_CPU_INTR_FROM_CPU_0..3`` (sources 28..31),
  legacy ``TIMG0``/``TIMG1``, and 64-bit 80 MHz ``SYSTIMER``
  (``esp32s2.systimer``, sources 71..73)
- **GPIO & strapping**: GPIO0..46 controller (``esp32s2.gpio``) with edge and
  level interrupts and reset-time strapping latch on ``GPIO_STRAP_REG``
- **USB OTG**: Native Full-Speed Synopsys DWC2 Slave-FIFO device controller
  (``esp32s2.usb-otg`` at ``0x60080000``) + ``USB_WRAP`` (``0x3F439000`` /
  ``0x60039000``) + IRQ 48, with an optional USB/IP TCP server backend
- **Crypto & RNG**: ``CRYPTO_DMA`` (``esp32s2.crypto_dma`` at ``0x6003F000`` /
  ``0x3F43F000``), ``AES`` with 128/256-bit ECB/CBC/OFB/CTR/CFB/GCM PIO and
  DMA modes (``esp32s2.aes`` at ``0x6003A000`` / ``0x3F43A000``, IRQ 56),
  ``SHA`` PIO and DMA (``0x6003B000`` / ``0x3F43B000``, IRQ 55), ``RSA``
  4096-bit MPI accelerator with ``MODEXP``/``MODMULT``/``MULT``
  (``misc.esp32s2.rsa`` at ``0x6003C000`` / ``0x3F43C000``, IRQ 54), ``HMAC``
  HMAC-SHA256 accelerator with eFuse key-block lookup including ``RD_DIS``
  keys (``misc.esp32s2.hmac`` at ``0x6003E000`` / ``0x3F43E000``), and
  hardware ``RNG`` (``0x60035110``)
- **Serial & system**: ``UART0``/``UART1``, ``eFuse`` with ESP32-S2
  ``WR_DIS``/``RD_DIS`` protection and optional backing-file persistence
  (``nvram.esp32s2.efuse`` at ``0x3F41A000``, IRQ 46), and ``RTC_CNTL``

Building from source
--------------------

Configure and build ``qemu-system-xtensa`` (and optionally the ESP qtest
runner):

.. code-block:: sh

   mkdir -p build && cd build
   ../configure --target-list=xtensa-softmmu --disable-fdt --disable-docs
   ninja -j"$(nproc)" qemu-system-xtensa tests/qtest/esp/esp-qtest

CLI usage
---------

Booting an ESP-IDF 4 MB flash image
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Merge the ESP-IDF bootloader, partition table, and application into a 4 MB raw
flash image (padded to 4 MB), then boot with UART0 on stdio:

.. code-block:: sh

   esptool --chip esp32s2 merge-bin --fill-flash-size 4MB \
     -o flash-4mb.bin \
     0x1000 bootloader.bin \
     0x8000 partition-table.bin \
     0x10000 app.bin

   ./build/qemu-system-xtensa \
     -M esp32s2 \
     -drive file=flash-4mb.bin,if=mtd,format=raw \
     -snapshot \
     -nographic -serial stdio -monitor none

Omit ``-snapshot`` if you want flash writes (NVS, filesystems, or ROM USB
flashing) to persist in ``flash-4mb.bin``.

Controlling the BOOT button (GPIO0) and reset
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

The active-low BOOT button wired to board pin GPIO0 is exposed as a boolean QOM
property ``boot-button`` on ``/machine`` (default ``false`` = released/high):

- Start with BOOT held low (enters ROM download mode immediately):

  .. code-block:: sh

     ./build/qemu-system-xtensa \
       -M esp32s2,boot-button=on \
       -drive file=flash-4mb.bin,if=mtd,format=raw \
       -nographic -serial stdio -monitor none

- Control BOOT and reset at runtime over a QMP Unix socket:

  .. code-block:: sh

     ./build/qemu-system-xtensa \
       -M esp32s2 \
       -drive file=flash-4mb.bin,if=mtd,format=raw \
       -display none -serial stdio \
       -qmp unix:/tmp/esp32s2.qmp,server=on,wait=off

  Send QMP commands (after ``{"execute": "qmp_capabilities"}``):

  .. code-block:: json

     {"execute": "qom-set", "arguments": {"path": "/machine", "property": "boot-button", "value": true}}
     {"execute": "qom-set", "arguments": {"path": "/machine", "property": "boot-button", "value": false}}
     {"execute": "system_reset"}

  - When GPIO0 is high across reset, ``GPIO_STRAP_REG`` latches ``0x8``
    (``SPI_FAST_FLASH_BOOT``).
  - When GPIO0 is low across reset, ``GPIO_STRAP_REG`` latches ``0x0``
    (``DOWNLOAD_BOOT``), entering the ROM USB/UART bootloader.
  - Changing ``boot-button`` while running updates ``GPIO_IN_REG`` bit 0 and
    triggers any configured GPIO0 edge/level interrupt without resetting.

USB/IP device attachment and ROM USB flashing
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Pass ``-global driver=esp32s2.usb-otg,property=usbip-port,value=<port>`` to
expose the guest-controlled DWC2 USB device on ``127.0.0.1:<port>`` via USB/IP
(busid ``1-1``). When guest firmware clears ``DCTL.SDIS``, the device becomes
exportable; setting ``DCTL.SDIS`` or resetting the SoC disconnects any active
USB/IP client.

Example: boot into ROM USB download mode (``303a:0002``), attach via Linux
``vhci-hcd``, and flash with ``esptool``:

.. code-block:: sh

   # Terminal 1: start ESP32-S2 in ROM download mode with USB/IP on port 3240
   ./build/qemu-system-xtensa \
     -M esp32s2,boot-button=on \
     -drive file=flash-4mb.bin,if=mtd,format=raw \
     -global driver=esp32s2.usb-otg,property=usbip-port,value=3240 \
     -display none -serial stdio \
     -qmp unix:/tmp/esp32s2.qmp,server=on,wait=off

   # Terminal 2 (Linux host or VM with vhci-hcd and cdc-acm loaded):
   usbip --tcp-port 3240 list -r 127.0.0.1
   usbip --tcp-port 3240 attach -r 127.0.0.1 -b 1-1
   esptool --chip esp32s2 --port /dev/ttyACM0 \
     --before no-reset --after no-reset chip-id

Any guest USB device class implemented on the ESP32-S2 DWC2 OTG controller
(CDC-ACM, HID, CCID, custom bulk/interrupt endpoints) is exported through the
same USB/IP interface.

Persistent eFuse backing file
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

By default, eFuses are stored in RAM and start zeroed on each launch. To
persist burned eFuses (such as HMAC keys, key purposes, and ``RD_DIS`` /
``WR_DIS`` bits) across QEMU runs, attach a raw backing file (at least
4 KB, zero-initialized) to ``nvram.esp32s2.efuse``:

.. code-block:: sh

   dd if=/dev/zero of=efuse.bin bs=4096 count=1
   ./build/qemu-system-xtensa \
     -M esp32s2 \
     -drive file=flash-4mb.bin,if=mtd,format=raw \
     -drive file=efuse.bin,if=none,format=raw,id=efuse \
     -global driver=nvram.esp32s2.efuse,property=drive,value=efuse \
     -nographic -serial stdio -monitor none

GDB debugging
~~~~~~~~~~~~~

Add ``-s -S`` to listen on ``tcp::1234`` and pause at the ROM reset vector:

.. code-block:: sh

   ./build/qemu-system-xtensa -M esp32s2 -drive file=flash-4mb.bin,if=mtd,format=raw \
     -snapshot -display none -serial stdio -s -S
   xtensa-esp32s2-elf-gdb -ex "target remote :1234" build/app.elf

Revision-0 ROM image (``pc-bios/esp32s2_rev0_rom.bin``)
-------------------------------------------------------

Unlike ``esp32s3`` (whose ``esp32s3_rev0_rom.bin`` in upstream ``espressif/qemu``
is a complete silicon dump), Espressif's published ``esp-rom-elfs`` package ships
``esp32s2_rev0_rom.elf`` primarily for GDB symbolication. In that ELF, six ROM
data-initializer sections (``.data_xtos``, ``.data_usbdev``, ``.data_spi_flash``,
``.data_ets_delay``, ``.data_c``, ``.data_phyrom``) are stored without
``SHF_ALLOC`` and paired with zero-sized ``PT_LOAD`` placeholders. A plain
``PT_LOAD``-only ELF-to-binary conversion leaves ``0x4001bed4..0x4001c573``
zeroed, causing ``_ResetHandler`` to initialize ``flashchip`` to ``NULL`` and
fault in ``SPI_read_status`` before UART0 or flash boot.

``pc-bios/esp32s2_rev0_rom.bin`` includes those six ``.data_*`` initializer
blocks placed at the exact ROM addresses referenced by the ROM's reset copy
table, so ``qemu-system-xtensa -M esp32s2`` boots directly without an external
``-L`` ROM override.

Generic hardware regression tests
---------------------------------

Run all ESP32-S2 qtests from the build directory:

.. code-block:: sh

   QTEST_QEMU_BINARY=./qemu-system-xtensa ./tests/qtest/esp/esp-qtest \
     -p /xtensa/esp/gpio/esp32s2/boot-button-runtime \
     -p /xtensa/esp/gpio/esp32s2/boot-button-strap-reset \
     -p /xtensa/esp/usb/esp32s2/dwc2-usbip \
     -p /xtensa/esp/systimer/esp32s2/snapshot \
     -p /xtensa/esp/cache/esp32s2/flash-mmu \
     -p /xtensa/esp/cache/esp32s2/from-cpu-intr \
     -p /xtensa/esp/cache/esp32s2/cpu-clock-conf \
     -p /xtensa/esp/aes/esp32s2/aes128-pio \
     -p /xtensa/esp/aes/esp32s2/aes128-crypto-dma \
     -p /xtensa/esp/efuse/esp32s2/program-sticky-rd-dis \
     -p /xtensa/esp/efuse/esp32s2/wr-dis \
     -p /xtensa/esp/efuse/esp32s2/timing-and-irq \
     -p /xtensa/esp/efuse/esp32s2/backing-file-persistence \
     -p /xtensa/esp/efuse/esp32s2/secure-boot-fields \
     -p /xtensa/esp/hmac/esp32s2/date-and-purpose-error \
     -p /xtensa/esp/hmac/esp32s2/vectors-and-rd-dis \
     -p /xtensa/esp/hmac/esp32s2/subword-access \
     -p /xtensa/esp/rsa/esp32s2/regs-and-alias \
     -p /xtensa/esp/rsa/esp32s2/modexp-3072 \
     -p /xtensa/esp/rsa/esp32s2/modmult-mult-and-irq \
     -p /xtensa/esp/rng/esp32s2/wdev-register \
     -p /xtensa/esp/sha/esp32s2/sha256-pio \
     -p /xtensa/esp/timg/esp32s2/calibration \
     -p /xtensa/esp/timg/esp32s2/uart-and-irq-sources \
     -p /xtensa/esp/timg/esp32s2/periph-reset-defaults

ESP-IDF target-code conformance suite
-------------------------------------

To validate emulated peripherals against real ESP-IDF v5.5 target firmware
(drivers, HAL, ``mbedtls`` HW offload, TinyUSB, ROM CDC-ACM, ``esptool``, and
``espefuse``), see ``tests/esp32s2-conformance/README.md``:

.. code-block:: sh

   idf.py -C tests/esp32s2-conformance/firmware -B /tmp/esp32s2-conf-fw set-target esp32s2
   idf.py -C tests/esp32s2-conformance/firmware -B /tmp/esp32s2-conf-fw build
   python3 tests/esp32s2-conformance/run_conformance.py \
     --qemu ./build/qemu-system-xtensa \
     --fw-build-dir /tmp/esp32s2-conf-fw
