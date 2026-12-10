#!/usr/bin/env python3
"""ESP32-S2 QEMU ESP-IDF Conformance Test Runner.

Exercises all in-scope ESP32-S2 peripherals using official ESP-IDF v5.5
firmware, HAL, mbedtls HW offload, TinyUSB, ROM routines, esptool, and espefuse
against `qemu-system-xtensa -M esp32s2`.
"""
# Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
# SPDX-License-Identifier: GPL-2.0-or-later

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from typing import Optional

from usbip_client import CdcAcmPtyBridge, UsbipClient, wait_for_usbip_device


def pick_free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def find_esp_tool(base_name: str) -> str:
    """Locate esptool/espefuse/espsecure in the active Python venv or PATH."""
    venv_dir = Path(sys.executable).parent
    for candidate in (f"{base_name}.py", base_name):
        p = venv_dir / candidate
        if p.is_file() and os.access(p, os.X_OK):
            return str(p)
        found = shutil.which(candidate)
        if found:
            return found
    raise RuntimeError(f"{base_name}.py / {base_name} not found in venv or PATH")


class QmpClient:
    def __init__(self, port: int, timeout: float = 10.0):
        deadline = time.monotonic() + timeout
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.settimeout(timeout)
        while True:
            try:
                self.sock.connect(("127.0.0.1", port))
                break
            except (ConnectionRefusedError, OSError):
                if time.monotonic() >= deadline:
                    raise TimeoutError(f"QMP TCP port not ready: 127.0.0.1:{port}")
                time.sleep(0.05)
        self.f = self.sock.makefile("rwb", buffering=0)
        greeting = self._recv()
        if "QMP" not in greeting:
            raise RuntimeError(f"Unexpected QMP greeting: {greeting}")
        self.cmd("qmp_capabilities")

    def _recv(self) -> dict:
        line = self.f.readline()
        if not line:
            raise EOFError("QMP connection closed")
        return json.loads(line.decode("utf-8"))

    def cmd(self, execute: str, arguments: Optional[dict] = None) -> dict:
        req: dict = {"execute": execute}
        if arguments is not None:
            req["arguments"] = arguments
        self.f.write((json.dumps(req) + "\n").encode("utf-8"))
        while True:
            msg = self._recv()
            if "return" in msg:
                return msg["return"]
            if "error" in msg:
                raise RuntimeError(f"QMP error for {execute}: {msg['error']}")

    def set_boot_button(self, pressed: bool) -> None:
        self.cmd("qom-set", {
            "path": "/machine",
            "property": "boot-button",
            "value": pressed,
        })

    def system_reset(self) -> None:
        self.cmd("system_reset")

    def close(self) -> None:
        try:
            self.f.close()
        finally:
            self.sock.close()


class QemuSession:
    """Manages a live qemu-system-xtensa -M esp32s2 process with UART0 & QMP."""

    def __init__(
        self,
        qemu_bin: Path,
        flash_bin: Path,
        efuse_bin: Optional[Path] = None,
        boot_button: bool = False,
        usbip_port: Optional[int] = None,
        snapshot: bool = False,
        workdir: Optional[Path] = None,
    ):
        self.workdir = workdir or Path(tempfile.mkdtemp(prefix="esp32s2-conf-"))
        self.qmp_port = pick_free_port()
        self.uart_log = bytearray()
        self._lock = threading.Lock()
        self._cond = threading.Condition(self._lock)

        machine = "esp32s2,boot-button=on" if boot_button else "esp32s2"
        cmd = [
            str(qemu_bin),
            "-M", machine,
            "-drive", f"file={flash_bin},if=mtd,format=raw",
            "-display", "none",
            "-serial", "stdio",
            "-qmp", f"tcp:127.0.0.1:{self.qmp_port},server=on,wait=off",
        ]
        if snapshot:
            cmd.append("-snapshot")
        if efuse_bin is not None:
            cmd.extend([
                "-drive", f"file={efuse_bin},if=none,format=raw,id=efuse",
                "-global", "driver=nvram.esp32s2.efuse,property=drive,value=efuse",
            ])
        if usbip_port is not None:
            cmd.extend([
                "-global", f"driver=esp32s2.usb-otg,property=usbip-port,value={usbip_port}",
            ])

        self.stderr_log = bytearray()
        self.proc = subprocess.Popen(
            cmd,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        self._reader = threading.Thread(target=self._read_uart, daemon=True)
        self._reader.start()
        self._stderr_reader = threading.Thread(target=self._read_stderr, daemon=True)
        self._stderr_reader.start()
        self.qmp = QmpClient(self.qmp_port)

    def _read_stderr(self) -> None:
        assert self.proc.stderr is not None
        while True:
            chunk = self.proc.stderr.read(4096)
            if not chunk:
                break
            self.stderr_log.extend(chunk)

    def _read_uart(self) -> None:
        assert self.proc.stdout is not None
        while True:
            chunk = self.proc.stdout.read(1)
            if not chunk:
                break
            with self._cond:
                self.uart_log.extend(chunk)
                self._cond.notify_all()

    def mark(self) -> int:
        with self._lock:
            return len(self.uart_log)

    def wait_for(self, marker: bytes, offset: int = 0, timeout: float = 20.0) -> tuple[int, str]:
        deadline = time.monotonic() + timeout
        with self._cond:
            while True:
                idx = self.uart_log.find(marker, offset)
                if idx != -1:
                    end = idx + len(marker)
                    text = self.uart_log[offset:end].decode("utf-8", errors="replace")
                    return end, text
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    tail = self.uart_log[offset:].decode("utf-8", errors="replace")
                    raise TimeoutError(
                        f"Timeout waiting for {marker!r} (timeout={timeout}s).\n"
                        f"--- UART tail ---\n{tail[-2000:]}\n-----------------"
                    )
                self._cond.wait(timeout=min(remaining, 0.2))

    def send_cmd(self, cmd: str) -> None:
        assert self.proc.stdin is not None
        self.proc.stdin.write((cmd + "\n").encode("ascii"))
        self.proc.stdin.flush()

    def run_fw_suite(self, suite: str, timeout: float = 30.0) -> str:
        pos = self.mark()
        self.send_cmd(f"run {suite}")
        pass_marker = f"TEST_PASS {suite}".encode("ascii")
        fail_marker = f"TEST_FAIL {suite}".encode("ascii")
        deadline = time.monotonic() + timeout
        with self._cond:
            while True:
                if self.uart_log.find(fail_marker, pos) != -1:
                    # Give a tiny bit of time for the rest of the failure line
                    self._cond.wait(timeout=0.1)
                    out = self.uart_log[pos:].decode("utf-8", errors="replace")
                    raise AssertionError(f"Firmware suite '{suite}' FAILED:\n{out}")
                idx = self.uart_log.find(pass_marker, pos)
                if idx != -1:
                    end = idx + len(pass_marker)
                    out = self.uart_log[pos:end].decode("utf-8", errors="replace")
                    break
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    tail = self.uart_log[pos:].decode("utf-8", errors="replace")
                    raise TimeoutError(
                        f"Timeout running firmware suite '{suite}'.\n"
                        f"--- UART output ---\n{tail[-2000:]}\n-------------------"
                    )
                self._cond.wait(timeout=min(remaining, 0.2))
        # Wait for next prompt so session is clean for subsequent commands
        self.wait_for(b"CONFORMANCE_READY", offset=pos, timeout=10.0)
        return out

    def close(self) -> None:
        try:
            self.qmp.close()
        except Exception:
            pass
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()


def merge_flash_image(fw_build_dir: Path, out_flash: Path) -> None:
    """Merge ESP-IDF bootloader, partition table, otadata, and app into 4 MB flash."""
    esptool = find_esp_tool("esptool")
    cmd = [
        esptool,
        "--chip", "esp32s2",
        "merge_bin",
        "--fill-flash-size", "4MB",
        "-o", str(out_flash),
        "--flash_mode", "dio",
        "--flash_freq", "40m",
        "--flash_size", "4MB",
        "0x1000", str(fw_build_dir / "bootloader/bootloader.bin"),
        "0x8000", str(fw_build_dir / "partition_table/partition-table.bin"),
        "0xf000", str(fw_build_dir / "ota_data_initial.bin"),
        "0x20000", str(fw_build_dir / "esp32s2_conformance.bin"),
    ]
    subprocess.run(cmd, check=True)


def parse_cdc_bulk_endpoints(cfg_desc: bytes) -> tuple[int, int]:
    """Parse bulk OUT and bulk IN endpoint addresses from a USB config descriptor."""
    ep_out = None
    ep_in = None
    i = 0
    while i + 2 <= len(cfg_desc):
        blen = cfg_desc[i]
        btype = cfg_desc[i + 1]
        if blen == 0 or i + blen > len(cfg_desc):
            break
        if btype == 5 and blen >= 7:  # ENDPOINT descriptor
            addr = cfg_desc[i + 2]
            attr = cfg_desc[i + 3] & 0x03
            if attr == 2:  # Bulk
                if addr & 0x80:
                    ep_in = addr
                else:
                    ep_out = addr
        i += blen
    if ep_out is None or ep_in is None:
        raise RuntimeError(f"Could not find CDC bulk endpoints in config desc: {cfg_desc.hex()}")
    return ep_out, ep_in


def phase_core_and_persistence(qemu_bin: Path, base_flash: Path, workdir: Path) -> None:
    print("=== Phase 1: Timers, Clocks, Crypto (SHA/AES/RSA/RNG), Flash/MMU/NVS, eFuse & HMAC ===")
    flash = workdir / "phase1-flash.bin"
    efuse = workdir / "phase1-efuse.bin"
    shutil.copy2(base_flash, flash)
    efuse.write_bytes(b"\x00" * 4096)

    sess = QemuSession(qemu_bin, flash, efuse_bin=efuse, workdir=workdir)
    try:
        sess.wait_for(b"boot:0x8 (SPI_FAST_FLASH_BOOT)", timeout=15.0)
        sess.wait_for(b"CONFORMANCE_BOOT part=ota_0", timeout=15.0)
        sess.wait_for(b"CONFORMANCE_READY", timeout=15.0)

        for suite in ("timers", "sha", "aes", "rsa", "rng", "flash", "efuse_hmac"):
            print(f"  running {suite}...")
            sess.run_fw_suite(suite, timeout=45.0)
            print(f"  PASS {suite}")
    finally:
        sess.close()

    # Restart QEMU with the same flash + efuse files to verify persistence across resets
    print("  restarting QEMU to verify NVS and eFuse backing-file persistence...")
    sess2 = QemuSession(qemu_bin, flash, efuse_bin=efuse, workdir=workdir)
    try:
        sess2.wait_for(b"CONFORMANCE_READY", timeout=15.0)
        for suite in ("nvs_check", "efuse_persist_check"):
            print(f"  running {suite}...")
            sess2.run_fw_suite(suite, timeout=20.0)
            print(f"  PASS {suite}")
    finally:
        sess2.close()


def phase_efuse_security_fields(qemu_bin: Path, base_flash: Path, workdir: Path) -> None:
    print("=== Phase 2: S2 Security eFuse Fields (isolated eFuse backing file) ===")
    efuse = workdir / "phase2-efuse.bin"
    efuse.write_bytes(b"\x00" * 4096)

    sess = QemuSession(qemu_bin, base_flash, efuse_bin=efuse, snapshot=True, workdir=workdir)
    try:
        sess.wait_for(b"CONFORMANCE_READY", timeout=15.0)
        sess.run_fw_suite("efuse_security_fields", timeout=20.0)
        print("  PASS efuse_security_fields")
    finally:
        sess.close()


def phase_gpio0_and_strapping(qemu_bin: Path, base_flash: Path, workdir: Path) -> None:
    print("=== Phase 3: GPIO0 (BOOT button) Runtime Level, Edge ISR & Reset Strapping ===")
    sess = QemuSession(qemu_bin, base_flash, snapshot=True, workdir=workdir)
    try:
        sess.wait_for(b"CONFORMANCE_READY", timeout=15.0)
        pos = sess.mark()
        sess.send_cmd("run gpio0")
        pos, _ = sess.wait_for(b"GPIO0_ARMED", offset=pos, timeout=10.0)

        for idx, pressed in enumerate((True, False, True, False)):
            sess.qmp.set_boot_button(pressed)
            expected = 0 if pressed else 1
            pos, _ = sess.wait_for(
                f"GPIO0_EDGE {idx} level={expected}".encode("ascii"),
                offset=pos,
                timeout=10.0,
            )

        sess.wait_for(b"TEST_PASS gpio0", offset=pos, timeout=10.0)
        print("  PASS gpio0 runtime level + edge ISR")

        # Hold BOOT across reset -> ROM download mode (boot:0x0)
        pos = sess.mark()
        sess.qmp.set_boot_button(True)
        sess.qmp.system_reset()
        pos, _ = sess.wait_for(b"boot:0x0 (DOWNLOAD", offset=pos, timeout=10.0)
        pos, _ = sess.wait_for(b"waiting for download", offset=pos, timeout=10.0)
        print("  PASS GPIO0 reset strap -> boot:0x0 DOWNLOAD mode")

        # Release BOOT + reset -> normal flash boot (boot:0x8)
        pos = sess.mark()
        sess.qmp.set_boot_button(False)
        sess.qmp.system_reset()
        pos, _ = sess.wait_for(b"boot:0x8 (SPI_FAST_FLASH_BOOT)", offset=pos, timeout=10.0)
        sess.wait_for(b"CONFORMANCE_READY", offset=pos, timeout=15.0)
        print("  PASS GPIO0 release + reset -> boot:0x8 normal boot")
    finally:
        sess.close()


def phase_ota_rollback(qemu_bin: Path, base_flash: Path, workdir: Path) -> None:
    print("=== Phase 4: OTA A/B Slot Switching & Automatic Rollback ===")
    flash = workdir / "phase4-ota-flash.bin"
    shutil.copy2(base_flash, flash)

    sess = QemuSession(qemu_bin, flash, workdir=workdir)
    try:
        sess.wait_for(b"CONFORMANCE_READY", timeout=15.0)
        pos = sess.mark()
        sess.send_cmd("run ota")
        pos, _ = sess.wait_for(b"OTA_STAGE 1", offset=pos, timeout=45.0)
        print("  OTA stage 1: copied ota_0 -> ota_1, rebooting to ota_1...")
        pos, _ = sess.wait_for(b"OTA_STAGE 2", offset=pos, timeout=20.0)
        print("  OTA stage 2: booted ota_1 (PENDING_VERIFY), rebooting unconfirmed...")
        pos, _ = sess.wait_for(b"OTA_STAGE 3", offset=pos, timeout=20.0)
        print("  OTA stage 3: bootloader rolled back to ota_0, switching to ota_1 to confirm...")
        pos, _ = sess.wait_for(b"OTA_STAGE 4", offset=pos, timeout=20.0)
        print("  OTA stage 4: confirmed ota_1, rebooting to verify VALID stickiness...")
        sess.wait_for(b"TEST_PASS ota", offset=pos, timeout=20.0)
        print("  PASS ota A/B switch + rollback + confirm")
    finally:
        sess.close()


def phase_tinyusb_device(qemu_bin: Path, base_flash: Path, workdir: Path) -> None:
    print("=== Phase 5: TinyUSB Device Stack (Control, Multi-Packet Bulk IN/OUT, Interrupt IN) ===")
    port = pick_free_port()
    sess = QemuSession(qemu_bin, base_flash, usbip_port=port, snapshot=True, workdir=workdir)
    usb: Optional[UsbipClient] = None
    try:
        sess.wait_for(b"CONFORMANCE_READY", timeout=15.0)
        pos = sess.mark()
        sess.send_cmd("run usb")
        sess.wait_for(b"USB_READY", offset=pos, timeout=15.0)

        wait_for_usbip_device("127.0.0.1", port, "1-1", timeout=10.0)
        usb = UsbipClient("127.0.0.1", port, "1-1")
        time.sleep(0.15)  # USB 2.0 post-reset recovery time for TinyUSB task

        # 1. Control transfers: descriptors, SET_ADDRESS, SET_CONFIGURATION
        vid, pid, _ = usb.get_device_descriptor()
        assert (vid, pid) == (0x303A, 0x4001), f"unexpected VID:PID {vid:04x}:{pid:04x}"
        cfg = usb.get_config_descriptor()
        ep_out, ep_in = parse_cdc_bulk_endpoints(cfg)
        mfg = usb.get_string_descriptor(1)
        prod = usb.get_string_descriptor(2)
        assert mfg == "QEMU", f"unexpected manufacturer string: {mfg!r}"
        assert prod == "ESP32-S2 Conformance USB", f"unexpected product string: {prod!r}"

        usb.set_address(1)
        usb.set_configuration(1)

        # CDC class control requests: SET_LINE_CODING, GET_LINE_CODING, SET_CONTROL_LINE_STATE
        line_coding = struct.pack("<IBBB", 115200, 0, 0, 8)
        usb.control_out(0x21, 0x20, 0, 0, line_coding)
        got_coding = usb.control_in(0xA1, 0x21, 0, 0, 7)
        assert got_coding == line_coding, f"GET_LINE_CODING mismatch: {got_coding.hex()}"
        usb.control_out(0x21, 0x22, 0x0003, 0)  # DTR=1, RTS=1
        print("  PASS TinyUSB control transfers & enumeration (303a:4001)")

        # 2. Short Bulk OUT -> Bulk IN echo
        short_payload = b"ESP32S2_USB_ECHO"
        usb.bulk_out(ep_out, short_payload)
        rx = usb.bulk_in(ep_in, 64)
        assert rx == short_payload, f"short bulk echo mismatch: {rx!r}"

        # 3. Multi-packet Bulk OUT (256 bytes = 4 x 64B packets) -> Bulk IN echo
        multi_payload = bytes((i * 29 + 3) & 0xFF for i in range(256))
        for off in range(0, len(multi_payload), 64):
            usb.bulk_out(ep_out, multi_payload[off:off + 64])
        rx_buf = bytearray()
        deadline = time.monotonic() + 5.0
        while len(rx_buf) < len(multi_payload) and time.monotonic() < deadline:
            rx_buf.extend(usb.bulk_in(ep_in, 64, timeout=2.0))
        assert bytes(rx_buf) == multi_payload, (
            f"multi-packet bulk echo mismatch (got {len(rx_buf)}/{len(multi_payload)} bytes)"
        )
        print("  PASS TinyUSB bulk IN/OUT (16B + 256B multi-packet)")

        # 4. Interrupt IN (HID report on EP 0x83 triggered via "INTR")
        usb.bulk_out(ep_out, b"INTR")
        intr_data = usb.bulk_in(0x83, 16, timeout=5.0)
        expected_report = bytes([0xA5, 0x5A, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66])
        assert intr_data == expected_report, f"Interrupt IN mismatch: {intr_data.hex()}"
        print("  PASS TinyUSB interrupt IN (HID EP 0x83)")

        # Finish cleanly
        usb.bulk_out(ep_out, b"DONE")
        sess.wait_for(b"TEST_PASS usb", offset=pos, timeout=10.0)
        print("  PASS TinyUSB device stack conformance")
    finally:
        if usb is not None:
            usb.close()
        sess.close()


def phase_rom_usb_esptool_espefuse(qemu_bin: Path, base_flash: Path, workdir: Path) -> None:
    print("=== Phase 6: ROM CDC-ACM (303a:0002) + Real esptool & espefuse over USB/IP ===")
    esptool = find_esp_tool("esptool")
    espefuse = find_esp_tool("espefuse")

    flash = workdir / "phase6-rom-flash.bin"
    efuse = workdir / "phase6-rom-efuse.bin"
    shutil.copy2(base_flash, flash)
    efuse.write_bytes(b"\x00" * 4096)

    port = pick_free_port()
    sess = QemuSession(
        qemu_bin, flash, efuse_bin=efuse, boot_button=True,
        usbip_port=port, workdir=workdir,
    )
    usb: Optional[UsbipClient] = None
    bridge: Optional[CdcAcmPtyBridge] = None
    try:
        sess.wait_for(b"boot:0x0 (DOWNLOAD", timeout=10.0)
        sess.wait_for(b"waiting for download", timeout=10.0)

        wait_for_usbip_device("127.0.0.1", port, "1-1", timeout=10.0)
        usb = UsbipClient("127.0.0.1", port, "1-1")
        time.sleep(0.15)  # USB 2.0 post-reset recovery time for TinyUSB task
        vid, pid, _ = usb.get_device_descriptor()
        assert (vid, pid) == (0x303A, 0x0002), f"unexpected ROM VID:PID {vid:04x}:{pid:04x}"
        cfg = usb.get_config_descriptor()
        ep_out, ep_in = parse_cdc_bulk_endpoints(cfg)
        usb.set_address(1)
        usb.set_configuration(1)
        usb.control_out(0x21, 0x22, 0x0003, 0)  # DTR=1, RTS=1
        print(f"  PASS ROM CDC-ACM enumerated (303a:0002, ep_out=0x{ep_out:02x}, ep_in=0x{ep_in:02x})")

        bridge = CdcAcmPtyBridge(usb, ep_out=ep_out, ep_in=ep_in)
        pty_port = bridge.slave_path

        # 1. esptool chip-id (with --no-stub to exercise ROM CDC-ACM bootloader directly)
        res = subprocess.run(
            [esptool, "--chip", "esp32s2", "--port", pty_port,
             "--before", "no_reset", "--after", "no_reset", "--no-stub", "chip_id"],
            capture_output=True, text=True, timeout=30,
        )
        assert res.returncode == 0, f"esptool chip_id failed:\n{res.stdout}\n{res.stderr}"
        assert "Chip is ESP32-S2" in res.stdout, res.stdout
        print("  PASS esptool chip_id over ROM USB CDC-ACM")

        # 2. esptool write_flash + read_flash verify on test_data partition (0x320000)
        pat_file = workdir / "usb_flash_pattern.bin"
        read_file = workdir / "usb_flash_readback.bin"
        pattern = bytes((i * 53 + 17) & 0xFF for i in range(4096))
        pat_file.write_bytes(pattern)

        res = subprocess.run(
            [esptool, "--chip", "esp32s2", "--port", pty_port,
             "--before", "no_reset", "--after", "no_reset", "--no-stub",
             "write_flash", "0x320000", str(pat_file)],
            capture_output=True, text=True, timeout=60,
        )
        assert res.returncode == 0, f"esptool write_flash failed:\n{res.stdout}\n{res.stderr}"

        # Verify written bytes directly in the backing flash file AND via esptool verify_flash
        res_v = subprocess.run(
            [esptool, "--chip", "esp32s2", "--port", pty_port,
             "--before", "no_reset", "--after", "no_reset", "--no-stub",
             "verify_flash", "0x320000", str(pat_file)],
            capture_output=True, text=True, timeout=60,
        )
        assert res_v.returncode == 0, f"esptool verify_flash failed:\n{res_v.stdout}\n{res_v.stderr}"
        assert flash.read_bytes()[0x320000:0x321000] == pattern, "backing flash file mismatch"
        print("  PASS esptool write_flash + verify_flash over ROM USB CDC-ACM")

        # 3. espefuse summary + burn_efuse + readback verification
        res_sum = subprocess.run(
            [espefuse, "--chip", "esp32s2", "--port", pty_port,
             "--before", "no_reset", "summary"],
            capture_output=True, text=True, timeout=30,
        )
        assert res_sum.returncode == 0, f"espefuse summary failed:\n{res_sum.stdout}\n{res_sum.stderr}"
        assert "SPI_BOOT_CRYPT_CNT" in res_sum.stdout and "KEY_PURPOSE_0" in res_sum.stdout, res_sum.stdout
        print("  PASS espefuse summary over ROM USB CDC-ACM")

        res_burn = subprocess.run(
            [espefuse, "--chip", "esp32s2", "--port", pty_port,
             "--before", "no_reset", "--do-not-confirm",
             "burn_efuse", "KEY_PURPOSE_0", "8"],  # 8 = HMAC_UP
            capture_output=True, text=True, timeout=30,
        )
        assert res_burn.returncode == 0, f"espefuse burn_efuse failed:\n{res_burn.stdout}\n{res_burn.stderr}"

        res_sum2 = subprocess.run(
            [espefuse, "--chip", "esp32s2", "--port", pty_port,
             "--before", "no_reset", "summary"],
            capture_output=True, text=True, timeout=30,
        )
        assert res_sum2.returncode == 0 and "HMAC_UP" in res_sum2.stdout, (
            f"espefuse failed to read back burned KEY_PURPOSE_0=HMAC_UP:\n{res_sum2.stdout}"
        )
        print("  PASS espefuse burn_efuse + coding/readback check (KEY_PURPOSE_0=HMAC_UP)")

        # 4. Detach USB, release BOOT button, reset -> boot back into app
        bridge.close()
        bridge = None
        usb.close()
        usb = None

        pos = sess.mark()
        sess.qmp.set_boot_button(False)
        sess.qmp.system_reset()
        sess.wait_for(b"boot:0x8 (SPI_FAST_FLASH_BOOT)", offset=pos, timeout=10.0)
        sess.wait_for(b"CONFORMANCE_READY", offset=pos, timeout=15.0)
        print("  PASS returned from ROM USB download mode to normal app boot")
    finally:
        if bridge is not None:
            bridge.close()
        if usb is not None:
            usb.close()
        sess.close()


def extract_esp_image(blob: bytes) -> bytes:
    """Return the exact byte length of an ESP32-S2 firmware/bootloader image."""
    if len(blob) < 24 or blob[0] != 0xE9:
        raise RuntimeError(f"Invalid ESP image magic: {blob[:4].hex()}")
    seg_cnt = blob[1]
    hash_appended = blob[23]
    off = 24
    for _ in range(seg_cnt):
        _, seg_len = struct.unpack_from("<II", blob, off)
        off += 8 + seg_len
    off = (off + 16) & ~15  # 1-byte XOR checksum padded to 16-byte boundary
    if hash_appended == 1:
        off += 32
    return blob[:off]


def phase_flash_encryption_xts256(qemu_bin: Path, base_flash: Path, workdir: Path) -> None:
    print("=== Phase 7: XTS-AES-256 Flash Encryption (Release) + Secure Boot v2 + Encrypted OTA ===")
    espefuse = find_esp_tool("espefuse")
    espsecure = find_esp_tool("espsecure")

    raw_base = base_flash.read_bytes()
    bl_bin = workdir / "p7-bootloader.bin"
    bl_signed = workdir / "p7-bootloader-signed.bin"
    pt_bin = workdir / "p7-part-table.bin"
    otadata_bin = workdir / "p7-otadata.bin"
    app_bin = workdir / "p7-app.bin"

    bl_bin.write_bytes(extract_esp_image(raw_base[0x1000:0x8000]))
    pt_bin.write_bytes(raw_base[0x8000:0x9000])
    otadata_bin.write_bytes(raw_base[0xF000:0x11000])
    app_bin.write_bytes(extract_esp_image(raw_base[0x20000:0x1A0000]))

    # 1. Generate fresh RSA-3072 Secure Boot v2 key & 512-bit XTS-AES-256 key
    sbv2_key = workdir / "p7-sbv2-key.pem"
    sbv2_digest = workdir / "p7-sbv2-digest.bin"
    xts_key = workdir / "p7-xts256-key.bin"
    xts_key.write_bytes(os.urandom(64))

    subprocess.run(
        [espsecure, "generate_signing_key", "--version", "2", "--scheme", "rsa3072", str(sbv2_key)],
        check=True, capture_output=True, text=True,
    )
    subprocess.run(
        [espsecure, "digest_sbv2_public_key", "--keyfile", str(sbv2_key), "--output", str(sbv2_digest)],
        check=True, capture_output=True, text=True,
    )
    subprocess.run(
        [espsecure, "sign_data", "--version", "2", "--keyfile", str(sbv2_key),
         "--output", str(bl_signed), str(bl_bin)],
        check=True, capture_output=True, text=True,
    )
    assert len(bl_signed.read_bytes()) <= 0x7000, (
        f"Signed bootloader ({len(bl_signed.read_bytes())} B) overflows 0x1000..0x8000"
    )

    # 2. Pre-encrypt bootloader, partition table, otadata, and ota_0 app with XTS-AES-256
    flash_buf = bytearray(b"\xFF" * (4 * 1024 * 1024))
    for addr, src in [
        (0x1000, bl_signed),
        (0x8000, pt_bin),
        (0xF000, otadata_bin),
        (0x20000, app_bin),
    ]:
        enc_out = workdir / f"p7-enc-{addr:x}.bin"
        subprocess.run(
            [espsecure, "encrypt_flash_data", "--aes_xts",
             "--keyfile", str(xts_key),
             "--address", hex(addr),
             "--output", str(enc_out),
             str(src)],
            check=True, capture_output=True, text=True,
        )
        enc_bytes = enc_out.read_bytes()
        flash_buf[addr:addr + len(enc_bytes)] = enc_bytes

    flash = workdir / "phase7-enc-flash.bin"
    efuse = workdir / "phase7-enc-efuse.bin"
    flash.write_bytes(flash_buf)
    efuse.write_bytes(b"\x00" * 4096)

    # 3. Provision eFuses via real espefuse over ROM USB CDC-ACM
    port = pick_free_port()
    sess = QemuSession(
        qemu_bin, flash, efuse_bin=efuse, boot_button=True,
        usbip_port=port, workdir=workdir,
    )
    usb: Optional[UsbipClient] = None
    bridge: Optional[CdcAcmPtyBridge] = None
    try:
        sess.wait_for(b"boot:0x0 (DOWNLOAD", timeout=10.0)
        sess.wait_for(b"waiting for download", timeout=10.0)

        wait_for_usbip_device("127.0.0.1", port, "1-1", timeout=10.0)
        usb = UsbipClient("127.0.0.1", port, "1-1")
        time.sleep(0.15)
        vid, pid, _ = usb.get_device_descriptor()
        assert (vid, pid) == (0x303A, 0x0002), f"unexpected ROM VID:PID {vid:04x}:{pid:04x}"
        cfg = usb.get_config_descriptor()
        ep_out, ep_in = parse_cdc_bulk_endpoints(cfg)
        usb.set_address(1)
        usb.set_configuration(1)
        usb.control_out(0x21, 0x22, 0x0003, 0)
        bridge = CdcAcmPtyBridge(usb, ep_out=ep_out, ep_in=ep_in)
        pty_port = bridge.slave_path

        for efuse_args in [
            ["burn_key", "BLOCK_KEY0", str(sbv2_digest), "SECURE_BOOT_DIGEST0"],
            ["burn_key", "BLOCK_KEY1", str(xts_key), "XTS_AES_256_KEY"],
            ["burn_efuse", "SPI_BOOT_CRYPT_CNT", "7", "SECURE_BOOT_EN", "1",
             "DIS_DOWNLOAD_MANUAL_ENCRYPT", "1"],
        ]:
            res = subprocess.run(
                [espefuse, "--chip", "esp32s2", "--port", pty_port,
                 "--before", "no_reset", "--do-not-confirm", *efuse_args],
                capture_output=True, text=True, timeout=30,
            )
            assert res.returncode == 0, f"espefuse {efuse_args} failed:\n{res.stdout}\n{res.stderr}"
        print("  PASS provisioned SECURE_BOOT_DIGEST0 + XTS_AES_256_KEY (RD_DIS+WR_DIS) + SPI_BOOT_CRYPT_CNT=7 + SECURE_BOOT_EN=1")

        bridge.close()
        bridge = None
        usb.close()
        usb = None

        # 4. Boot from pre-encrypted + RSA-3072-signed flash
        pos = sess.mark()
        sess.qmp.set_boot_button(False)
        sess.qmp.system_reset()
        sess.wait_for(b"boot:0x8 (SPI_FAST_FLASH_BOOT)", offset=pos, timeout=10.0)
        sess.wait_for(b"CONFORMANCE_BOOT part=ota_0", offset=pos, timeout=20.0)
        sess.wait_for(b"CONFORMANCE_READY", offset=pos, timeout=15.0)
        print("  PASS booted pre-encrypted XTS-AES-256 + RSA-3072-signed bootloader & app (ota_0)")

        # 5. Encrypted partition R/W + esp_flash_write_encrypted + mmap decryption
        sess.run_fw_suite("flash_enc", timeout=20.0)
        print("  PASS esp_partition_write/read, esp_flash_write_encrypted, and mmap decryption on enc_data")

        # 6. Hardware-encrypted OTA write (ota_0 -> ota_1) & reboot into ota_1
        sess.run_fw_suite("flash_enc_ota", timeout=60.0)
        pos = sess.mark()
        sess.send_cmd("reboot")
        sess.wait_for(b"CONFORMANCE_BOOT part=ota_1", offset=pos, timeout=20.0)
        sess.wait_for(b"CONFORMANCE_READY", offset=pos, timeout=15.0)
        print("  PASS esp_ota_write() hardware-encrypted ota_1 and booted cleanly into ota_1")
    finally:
        if bridge is not None:
            bridge.close()
        if usb is not None:
            usb.close()
        sess.close()

    # 7. Verify QEMU flash backing file holds valid XTS-AES-256 ciphertext matching espsecure
    final_flash = flash.read_bytes()
    pat1 = bytes((i * 41 + 0xA5) & 0xFF for i in range(256))
    pat2 = bytes((i * 73 + 0x3C) & 0xFF for i in range(128))

    for label, addr, expected_pt in [
        ("enc_data@0x330000", 0x330000, pat1),
        ("enc_data@0x331000", 0x331000, pat2),
    ]:
        ct = final_flash[addr:addr + len(expected_pt)]
        assert ct != expected_pt, f"{label} in flash image is plaintext!"
        ct_file = workdir / f"p7-ct-{addr:x}.bin"
        pt_file = workdir / f"p7-pt-{addr:x}.bin"
        ct_file.write_bytes(ct)
        subprocess.run(
            [espsecure, "decrypt_flash_data", "--aes_xts",
             "--keyfile", str(xts_key),
             "--address", hex(addr),
             "--output", str(pt_file),
             str(ct_file)],
            check=True, capture_output=True, text=True,
        )
        assert pt_file.read_bytes() == expected_pt, f"{label} espsecure decryption mismatch"

    # Also verify ota_1 header in flash is ciphertext and decrypts to 0xE9 ESP image magic
    ota1_ct = final_flash[0x1A0000:0x1A0080]
    assert ota1_ct[0] != 0xE9, "ota_1 in flash image is unencrypted!"
    ota1_ct_file = workdir / "p7-ota1-ct.bin"
    ota1_pt_file = workdir / "p7-ota1-pt.bin"
    ota1_ct_file.write_bytes(ota1_ct)
    subprocess.run(
        [espsecure, "decrypt_flash_data", "--aes_xts",
         "--keyfile", str(xts_key),
         "--address", "0x1a0000",
         "--output", str(ota1_pt_file),
         str(ota1_ct_file)],
        check=True, capture_output=True, text=True,
    )
    assert ota1_pt_file.read_bytes()[0] == 0xE9, "ota_1 decrypted header missing 0xE9 magic"
    print("  PASS host espsecure decrypt-flash-data --aes-xts verified enc_data & ota_1 ciphertext")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", type=Path, required=True,
                        help="Path to qemu-system-xtensa binary")
    parser.add_argument("--fw-build-dir", type=Path,
                        help="ESP-IDF firmware build directory (merges 4 MB flash image)")
    parser.add_argument("--flash-image", type=Path,
                        help="Pre-merged 4 MB flash image (alternative to --fw-build-dir)")
    parser.add_argument("--phase", choices=["all", "core", "efuse-sec", "gpio0", "ota", "usb", "rom-usb", "flash-enc"],
                        default="all", help="Run a specific phase or all phases")
    args = parser.parse_args()

    if not args.qemu.is_file():
        print(f"ERROR: QEMU binary not found: {args.qemu}", file=sys.stderr)
        return 2
    if not args.fw_build_dir and not args.flash_image:
        print("ERROR: Provide either --fw-build-dir or --flash-image", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory(prefix="esp32s2-conformance-") as tmp:
        workdir = Path(tmp)
        if args.flash_image:
            base_flash = args.flash_image.resolve()
        else:
            base_flash = workdir / "conformance-4mb.bin"
            merge_flash_image(args.fw_build_dir.resolve(), base_flash)

        phases = {
            "core": phase_core_and_persistence,
            "efuse-sec": phase_efuse_security_fields,
            "gpio0": phase_gpio0_and_strapping,
            "ota": phase_ota_rollback,
            "usb": phase_tinyusb_device,
            "rom-usb": phase_rom_usb_esptool_espefuse,
            "flash-enc": phase_flash_encryption_xts256,
        }
        to_run = list(phases.keys()) if args.phase == "all" else [args.phase]
        for name in to_run:
            phases[name](args.qemu.resolve(), base_flash, workdir)

    print("\nALL ESP32-S2 CONFORMANCE PHASES PASSED!")
    return 0


if __name__ == "__main__":
    sys.exit(main())
