"""Pure-Python USB/IP client + CDC-ACM PTY bridge for QEMU esp32s2.usb-otg.

Talks directly to QEMU's USB/IP TCP server without requiring host Linux kernel
modules (vhci-hcd / cdc-acm) or root privileges.
"""
# Copyright (c) 2026 Gauthier Jolly <contact@gjolly.fr>
# SPDX-License-Identifier: GPL-2.0-or-later

from __future__ import annotations

import errno
import os
import pty
import select
import socket
import struct
import termios
import threading
import time
from typing import Optional

USBIP_VERSION = 0x0111
OP_REQ_DEVLIST = 0x8005
OP_REP_DEVLIST = 0x0005
OP_REQ_IMPORT = 0x8003
OP_REP_IMPORT = 0x0003
USBIP_CMD_SUBMIT = 0x00000001
USBIP_CMD_UNLINK = 0x00000002
USBIP_RET_SUBMIT = 0x00000003
USBIP_RET_UNLINK = 0x00000004


def _recv_exact(sock: socket.socket, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError(f"USB/IP socket closed (got {len(buf)}/{n} bytes)")
        buf.extend(chunk)
    return bytes(buf)


def usbip_devlist(host: str, port: int, timeout: float = 5.0) -> list[str]:
    """Query OP_REQ_DEVLIST and return list of exported busids."""
    with socket.create_connection((host, port), timeout=timeout) as sock:
        sock.settimeout(timeout)
        sock.sendall(struct.pack(">HHI", USBIP_VERSION, OP_REQ_DEVLIST, 0))
        hdr = _recv_exact(sock, 12)
        _ver, code, status, count = struct.unpack(">HHII", hdr)
        if code != OP_REP_DEVLIST or status != 0:
            raise RuntimeError(f"DEVLIST failed: code=0x{code:04x} status={status}")
        busids = []
        for _ in range(count):
            devinfo = _recv_exact(sock, 312)
            busid = devinfo[256:288].split(b"\x00", 1)[0].decode("ascii", "replace")
            busids.append(busid)
        return busids


def wait_for_usbip_device(host: str, port: int, busid: str = "1-1",
                          timeout: float = 10.0) -> None:
    """Poll OP_REQ_DEVLIST until `busid` is exported."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            if busid in usbip_devlist(host, port, timeout=1.0):
                return
        except OSError:
            pass
        time.sleep(0.05)
    raise TimeoutError(f"USB/IP device {busid} not exported on {host}:{port}")


class UsbipClient:
    """Thread-safe USB/IP client supporting concurrent IN/OUT URBs."""

    def __init__(self, host: str, port: int, busid: str = "1-1",
                 timeout: float = 10.0):
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.settimeout(None)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

        busid_bytes = busid.encode("ascii")[:32].ljust(32, b"\x00")
        self.sock.sendall(struct.pack(">HHI32s", USBIP_VERSION, OP_REQ_IMPORT,
                                      0, busid_bytes))
        rep = _recv_exact(self.sock, 8)
        _ver, code, status = struct.unpack(">HHI", rep)
        if code != OP_REP_IMPORT or status != 0:
            self.sock.close()
            raise RuntimeError(f"IMPORT {busid} failed: code=0x{code:04x} status={status}")
        _devinfo = _recv_exact(self.sock, 312)

        self._tx_lock = threading.Lock()
        self._pending_lock = threading.Lock()
        self._seq = 0
        self._pending: dict[int, tuple[int, threading.Event, list]] = {}
        self._closed = False
        self._rx_thread = threading.Thread(target=self._rx_loop, daemon=True)
        self._rx_thread.start()

    def _rx_loop(self) -> None:
        try:
            while not self._closed:
                hdr = _recv_exact(self.sock, 48)
                cmd, seqnum, _devid, _dir, _ep, status, actual_len = struct.unpack(
                    ">IIIIIiI", hdr[:28]
                )
                with self._pending_lock:
                    entry = self._pending.pop(seqnum, None)
                if cmd == USBIP_RET_SUBMIT:
                    direction = entry[0] if entry else 0
                    data = b""
                    if direction == 1 and actual_len > 0:
                        data = _recv_exact(self.sock, actual_len)
                    if entry:
                        _, ev, res = entry
                        res.extend([status, data])
                        ev.set()
                elif cmd == USBIP_RET_UNLINK:
                    if entry:
                        _, ev, res = entry
                        res.extend([status, b""])
                        ev.set()
        except (OSError, EOFError):
            pass
        finally:
            self._closed = True
            with self._pending_lock:
                for _, (_, ev, res) in list(self._pending.items()):
                    if not res:
                        res.extend([-errno.ESHUTDOWN, b""])
                    ev.set()
                self._pending.clear()

    def submit(self, direction: int, ep: int, transfer_len: int = 0,
               data: bytes = b"", setup: bytes = b"\x00" * 8,
               timeout: float = 5.0) -> tuple[int, bytes]:
        """Submit a USB/IP URB and wait for its completion."""
        if direction == 0:
            transfer_len = len(data)
        ev = threading.Event()
        res: list = []
        with self._pending_lock:
            if self._closed:
                raise EOFError("USB/IP connection closed")
            self._seq += 1
            seq = self._seq
            self._pending[seq] = (direction, ev, res)

        hdr = struct.pack(
            ">IIIIIIIIII8s",
            USBIP_CMD_SUBMIT,
            seq,
            0x00010001,
            direction,
            ep,
            0,
            transfer_len,
            0,
            0,
            0,
            setup,
        )
        with self._tx_lock:
            self.sock.sendall(hdr + (data if direction == 0 else b""))

        if not ev.wait(timeout=timeout):
            self._unlink(seq)
            raise TimeoutError(f"USB/IP URB timeout (ep={ep} dir={direction} seq={seq})")
        return res[0], res[1]

    def _unlink(self, unlink_seq: int) -> None:
        with self._pending_lock:
            if self._closed:
                return
            self._seq += 1
            seq = self._seq
            self._pending[seq] = (0, threading.Event(), [])
        hdr = struct.pack(">IIIIII24s", USBIP_CMD_UNLINK, seq, 0x00010001,
                          0, 0, unlink_seq, b"\x00" * 24)
        try:
            with self._tx_lock:
                self.sock.sendall(hdr)
        except OSError:
            pass

    def control_in(self, bmRequestType: int, bRequest: int, wValue: int,
                   wIndex: int, wLength: int, timeout: float = 5.0) -> bytes:
        setup = struct.pack("<BBHHH", bmRequestType, bRequest, wValue, wIndex, wLength)
        status, data = self.submit(1, 0, transfer_len=wLength, setup=setup, timeout=timeout)
        if status != 0:
            raise RuntimeError(f"Control IN failed: status={status} setup={setup.hex()}")
        return data

    def control_out(self, bmRequestType: int, bRequest: int, wValue: int,
                    wIndex: int, data: bytes = b"", timeout: float = 5.0) -> None:
        setup = struct.pack("<BBHHH", bmRequestType, bRequest, wValue, wIndex, len(data))
        status, _ = self.submit(0, 0, data=data, setup=setup, timeout=timeout)
        if status != 0:
            raise RuntimeError(f"Control OUT failed: status={status} setup={setup.hex()}")

    def get_device_descriptor(self) -> tuple[int, int, bytes]:
        data = self.control_in(0x80, 0x06, 0x0100, 0, 18)
        if len(data) < 18 or data[1] != 0x01:
            raise RuntimeError(f"Invalid device descriptor: {data.hex()}")
        vid, pid = struct.unpack_from("<HH", data, 8)
        return vid, pid, data

    def get_config_descriptor(self) -> bytes:
        hdr = self.control_in(0x80, 0x06, 0x0200, 0, 9)
        total_len = struct.unpack_from("<H", hdr, 2)[0]
        return self.control_in(0x80, 0x06, 0x0200, 0, total_len)

    def get_string_descriptor(self, idx: int) -> str:
        data = self.control_in(0x80, 0x06, 0x0300 | idx, 0x0409, 255)
        if len(data) < 2:
            return ""
        return data[2:data[0]].decode("utf-16-le", errors="replace")

    def set_address(self, addr: int) -> None:
        self.control_out(0x00, 0x05, addr, 0)

    def set_configuration(self, cfg: int) -> None:
        self.control_out(0x00, 0x09, cfg, 0)

    def bulk_out(self, ep: int, data: bytes, timeout: float = 5.0) -> None:
        status, _ = self.submit(0, ep & 0x0F, data=data, timeout=timeout)
        if status != 0:
            raise RuntimeError(f"Bulk OUT ep={ep} failed: status={status}")

    def bulk_in(self, ep: int, length: int, timeout: float = 5.0) -> bytes:
        status, data = self.submit(1, ep & 0x0F, transfer_len=length, timeout=timeout)
        if status != 0:
            raise RuntimeError(f"Bulk IN ep={ep} failed: status={status}")
        return data

    def close(self) -> None:
        self._closed = True
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        try:
            self.sock.close()
        except OSError:
            pass


class CdcAcmPtyBridge:
    """Expose a USB/IP CDC-ACM device as a local Linux PTY for esptool/espefuse."""

    def __init__(self, client: UsbipClient, ep_out: int, ep_in: int):
        self.client = client
        self.ep_out = ep_out & 0x0F
        self.ep_in = ep_in & 0x0F
        self.master_fd, self.slave_fd = pty.openpty()
        self.slave_path = os.ttyname(self.slave_fd)

        # Put PTY in raw mode so binary SLIP frames are untouched
        attrs = termios.tcgetattr(self.slave_fd)
        attrs[0] = 0  # iflag
        attrs[1] = 0  # oflag
        attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        attrs[3] = 0  # lflag
        termios.tcsetattr(self.slave_fd, termios.TCSANOW, attrs)

        self._stop = threading.Event()
        self._t_in = threading.Thread(target=self._usb_to_pty, daemon=True)
        self._t_out = threading.Thread(target=self._pty_to_usb, daemon=True)
        self._t_in.start()
        self._t_out.start()

    def _usb_to_pty(self) -> None:
        while not self._stop.is_set():
            try:
                data = self.client.bulk_in(self.ep_in, 64, timeout=0.5)
                if data:
                    os.write(self.master_fd, data)
            except TimeoutError:
                continue
            except (OSError, EOFError, RuntimeError):
                break

    def _pty_to_usb(self) -> None:
        while not self._stop.is_set():
            try:
                r, _, _ = select.select([self.master_fd], [], [], 0.1)
                if not r:
                    continue
                data = os.read(self.master_fd, 256)
                if not data:
                    break
                # Send in 64-byte full-speed bulk chunks
                for off in range(0, len(data), 64):
                    self.client.bulk_out(self.ep_out, data[off:off + 64], timeout=5.0)
            except (OSError, EOFError, RuntimeError):
                break

    def close(self) -> None:
        self._stop.set()
        for fd in (self.master_fd, self.slave_fd):
            try:
                os.close(fd)
            except OSError:
                pass
