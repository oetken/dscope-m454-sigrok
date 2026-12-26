#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""DSCope M454 (VID 0x2A0E, PID 0x0080) UsbBsp3x probe, FPGA boot & unlock tool.

Implements the exact hal::UsbBsp3x wire protocol verified from DSWave.exe v1.3.0:
  - Control Write (0x40, bRequest=0xB0): 3 bytes [addr:u8, val_lo:u8, val_hi:u8]
  - Control Read  (0x40, bRequest=0xB1): 3 bytes [addr:u8, size:u8, param:u8]
                  sleep 10 ms -> (0xC0, bRequest=0xB2) read `size` bytes
  - Bulk OUT      (EP 0x02): FPGA bitstream upload (466,408 B XC6SLX16)
  - Security      (EEPROM 0x1000 via 0xFB -> FPGA 0x0E/0x0F, verify reg 0x01 bit 2)
  - Async Bulk IN (EP 0x86): 4096-byte queued URBs for HeadPacket + Data + TailPacket

Works on both Windows (libusb-1.0.dll next to this script, or WinUSB fallback)
and Linux/WSL (libusb-1.0.so.0 via ctypes), with zero external Python packages.
"""

import argparse
import ctypes
import ctypes.util
import pathlib
import struct
import sys
import time

DSL_VID = 0x2A0E
M454_PID = 0x0080

EP_BULK_OUT = 0x02
EP_BULK_IN_CTRL = 0x84
EP_BULK_IN_DATA = 0x86

REQ_VENDOR_WRITE = 0xB0
REQ_VENDOR_SETUP_READ = 0xB1
REQ_VENDOR_READ = 0xB2

# MSO FPGA base / security registers
REG_HW_BASE_MODE = 0x00
REG_MSO_BASE_CTRL = 0x01     # Read 2B: bit 1=sec_ready, bit 2=SEC_PASS
REG_MSO_BASE_ACTION = 0x02   # Write: 0=run, 4=flush/abort, 8=pause, 0x10=resume
REG_MSO_BASE_SYNC = 0x03
REG_MSO_SECU_ADDR = 0x0E
REG_MSO_SECU_DATA = 0x0F

# UsbBsp3x MCU / FPGA system registers (0xF0..0xFF)
REG_FW_VERSION = 0xF0       # Read 2B (expected 0x3110)
REG_BIN_VERSION = 0xF1      # Read 2B (expected 0x3100 after FPGA boot)
REG_PANEL_VERSION = 0xF2    # Read 2B (expected 0x3100)
REG_FLUSH_DATA = 0xF9       # Write 0 before StartAcquire
REG_RATIO_INFO = 0xFA       # Read 2B with param=channel (0..3)
REG_EEPROM = 0xFB           # Write 16-bit addr / Read N bytes
REG_BULK_SIZE_LOW = 0xFC    # Write filesize & 0xFFFF
REG_BULK_SIZE_HIGH = 0xFD   # Write (filesize >> 16) & 0xFFFF
REG_PROG_B = 0xFE           # Write 0xFFFE (PROG_B=0) / 0x0001 (PROG_B=1)
REG_HW_STATUS = 0xFF        # Read 2B: bit 1 (0x02)=INIT_B, bit 7 (0x80)=FPGA_DONE

HW_STATUS_INIT_B = 0x02
HW_STATUS_FPGA_DONE = 0x80
EEPROM_SEC_KEY_ADDR = 0x1000

SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
DEFAULT_BITSTREAM = SCRIPT_DIR / "bitstreams" / "dslz_1_0x00D3D520_466408B.bin"
LOCAL_WIN_LIBUSB_DLL = SCRIPT_DIR / "libusb-1.0.dll"

_TRANSFER_CB_TYPE = ctypes.CFUNCTYPE(None, ctypes.c_void_p)


class _LibusbTransfer(ctypes.Structure):
    _fields_ = [
        ("dev_handle", ctypes.c_void_p),
        ("flags", ctypes.c_uint8),
        ("endpoint", ctypes.c_uint8),
        ("type", ctypes.c_uint8),
        ("timeout", ctypes.c_uint),
        ("status", ctypes.c_int),
        ("length", ctypes.c_int),
        ("actual_length", ctypes.c_int),
        ("callback", _TRANSFER_CB_TYPE),
        ("user_data", ctypes.c_void_p),
        ("buffer", ctypes.POINTER(ctypes.c_ubyte)),
        ("num_iso_packets", ctypes.c_int),
    ]


class _Timeval(ctypes.Structure):
    _fields_ = [("tv_sec", ctypes.c_long), ("tv_usec", ctypes.c_long)]


class LibusbBackend:
    """Cross-platform libusb-1.0 ctypes backend (Linux/WSL .so and Windows .dll)."""

    def __init__(self, vid: int, pid: int, lib_path: str | None = None):
        if lib_path:
            libname = lib_path
        elif sys.platform == "win32":
            if LOCAL_WIN_LIBUSB_DLL.is_file():
                libname = str(LOCAL_WIN_LIBUSB_DLL)
            else:
                libname = "libusb-1.0.dll"
        else:
            libname = ctypes.util.find_library("usb-1.0") or "libusb-1.0.so.0"

        self.lib = ctypes.CDLL(libname)

        self.lib.libusb_init.argtypes = [ctypes.POINTER(ctypes.c_void_p)]
        self.lib.libusb_init.restype = ctypes.c_int
        self.lib.libusb_exit.argtypes = [ctypes.c_void_p]
        self.lib.libusb_open_device_with_vid_pid.argtypes = [
            ctypes.c_void_p, ctypes.c_uint16, ctypes.c_uint16,
        ]
        self.lib.libusb_open_device_with_vid_pid.restype = ctypes.c_void_p
        self.lib.libusb_claim_interface.argtypes = [ctypes.c_void_p, ctypes.c_int]
        self.lib.libusb_claim_interface.restype = ctypes.c_int
        self.lib.libusb_release_interface.argtypes = [ctypes.c_void_p, ctypes.c_int]
        self.lib.libusb_close.argtypes = [ctypes.c_void_p]
        self.lib.libusb_control_transfer.argtypes = [
            ctypes.c_void_p, ctypes.c_uint8, ctypes.c_uint8, ctypes.c_uint16,
            ctypes.c_uint16, ctypes.c_void_p, ctypes.c_uint16, ctypes.c_uint,
        ]
        self.lib.libusb_control_transfer.restype = ctypes.c_int
        self.lib.libusb_bulk_transfer.argtypes = [
            ctypes.c_void_p, ctypes.c_uint8, ctypes.c_void_p, ctypes.c_int,
            ctypes.POINTER(ctypes.c_int), ctypes.c_uint,
        ]
        self.lib.libusb_bulk_transfer.restype = ctypes.c_int
        self.lib.libusb_alloc_transfer.argtypes = [ctypes.c_int]
        self.lib.libusb_alloc_transfer.restype = ctypes.POINTER(_LibusbTransfer)
        self.lib.libusb_free_transfer.argtypes = [ctypes.POINTER(_LibusbTransfer)]
        self.lib.libusb_submit_transfer.argtypes = [ctypes.POINTER(_LibusbTransfer)]
        self.lib.libusb_submit_transfer.restype = ctypes.c_int
        self.lib.libusb_cancel_transfer.argtypes = [ctypes.POINTER(_LibusbTransfer)]
        self.lib.libusb_cancel_transfer.restype = ctypes.c_int
        self.lib.libusb_handle_events_timeout_completed.argtypes = [
            ctypes.c_void_p, ctypes.POINTER(_Timeval), ctypes.c_void_p,
        ]
        self.lib.libusb_handle_events_timeout_completed.restype = ctypes.c_int

        self.ctx = ctypes.c_void_p()
        rc = self.lib.libusb_init(ctypes.byref(self.ctx))
        if rc != 0:
            raise RuntimeError(f"libusb_init failed: {rc}")

        self.hdl = self.lib.libusb_open_device_with_vid_pid(self.ctx, vid, pid)
        if not self.hdl:
            self.lib.libusb_exit(self.ctx)
            raise RuntimeError(
                f"USB device {vid:04X}:{pid:04X} not found (or permission denied)."
            )

        rc = self.lib.libusb_claim_interface(self.hdl, 0)
        if rc != 0:
            self.lib.libusb_close(self.hdl)
            self.lib.libusb_exit(self.ctx)
            raise RuntimeError(f"libusb_claim_interface(0) failed: {rc}")

    def control_out(self, req: int, data: bytes, timeout_ms: int = 1000) -> None:
        buf = (ctypes.c_ubyte * len(data)).from_buffer_copy(data)
        rc = self.lib.libusb_control_transfer(
            self.hdl, 0x40, req, 0, 0, ctypes.byref(buf), len(data), timeout_ms
        )
        if rc != len(data):
            raise RuntimeError(f"control OUT 0x{req:02X} failed: rc={rc} (expected {len(data)})")

    def control_in(self, req: int, size: int, timeout_ms: int = 1000) -> bytes:
        buf = (ctypes.c_ubyte * size)()
        rc = self.lib.libusb_control_transfer(
            self.hdl, 0xC0, req, 0, 0, ctypes.byref(buf), size, timeout_ms
        )
        if rc != size:
            raise RuntimeError(f"control IN 0x{req:02X} failed: rc={rc} (expected {size})")
        return bytes(buf[:rc])

    def bulk_out(self, ep: int, data: bytes, timeout_ms: int = 3000) -> int:
        buf = (ctypes.c_ubyte * len(data)).from_buffer_copy(data)
        transferred = ctypes.c_int(0)
        rc = self.lib.libusb_bulk_transfer(
            self.hdl, ep, ctypes.byref(buf), len(data), ctypes.byref(transferred), timeout_ms
        )
        if rc != 0 or transferred.value != len(data):
            raise RuntimeError(
                f"bulk OUT ep=0x{ep:02X} failed: rc={rc}, transferred={transferred.value}/{len(data)}"
            )
        return transferred.value

    def bulk_in(self, ep: int, size: int, timeout_ms: int = 2000) -> bytes:
        buf = (ctypes.c_ubyte * size)()
        transferred = ctypes.c_int(0)
        rc = self.lib.libusb_bulk_transfer(
            self.hdl, ep, ctypes.byref(buf), size, ctypes.byref(transferred), timeout_ms
        )
        if rc != 0:
            raise RuntimeError(
                f"bulk IN ep=0x{ep:02X} failed: rc={rc}, transferred={transferred.value}/{size}"
            )
        return bytes(buf[: transferred.value])

    def ep84_recover_to_3(self, timeout_ms: int = 200) -> list[int]:
        """Advance CH569 EP 0x84 bus-arbitration state machine until it returns 0x03.

        Must ONLY be called while an acquisition is active and EP 0x86 stalled
        after HeadPacket (meaning a prior process left EP 0x84 paused at 0x01/0x02).
        """
        seen: list[int] = []
        for _ in range(4):
            b = (ctypes.c_ubyte * 1)()
            t = ctypes.c_int(0)
            rc = self.lib.libusb_bulk_transfer(
                self.hdl, EP_BULK_IN_CTRL, ctypes.byref(b), 1, ctypes.byref(t), timeout_ms
            )
            if rc != 0 or t.value != 1:
                break
            seen.append(b[0])
            if b[0] == 0x03:
                break
        return seen

    def async_bulk_in_capture(
        self,
        ep: int,
        n_blocks: int,
        block_size: int,
        on_armed,
        on_stop,
        timeout_s: float = 3.0,
        allow_ep84_recovery: bool = True,
    ) -> list[tuple[int, int, bytes]]:
        """Pre-submit `n_blocks` async URBs, call `on_armed()`, collect blocks, call `on_stop()`."""
        events: list[tuple[int, int, bytes]] = []
        bufs = []
        xfers = []

        def on_cb(ptr):
            t = ctypes.cast(ptr, ctypes.POINTER(_LibusbTransfer)).contents
            idx = t.user_data or 0
            data = bytes(ctypes.string_at(t.buffer, t.actual_length)) if t.actual_length > 0 else b""
            events.append((idx, t.status, data))

        cb = _TRANSFER_CB_TYPE(on_cb)
        urb_timeout_ms = max(2000, int(timeout_s * 1000) + 500)
        for idx in range(n_blocks):
            b = (ctypes.c_ubyte * block_size)()
            bufs.append(b)
            xf = self.lib.libusb_alloc_transfer(0)
            xf.contents.dev_handle = self.hdl
            xf.contents.endpoint = ep
            xf.contents.type = 2  # LIBUSB_TRANSFER_TYPE_BULK
            xf.contents.timeout = urb_timeout_ms
            xf.contents.buffer = b
            xf.contents.length = block_size
            xf.contents.callback = cb
            xf.contents.user_data = ctypes.c_void_p(idx)
            rc = self.lib.libusb_submit_transfer(xf)
            if rc != 0:
                for prev in xfers:
                    self.lib.libusb_cancel_transfer(prev)
                raise RuntimeError(f"libusb_submit_transfer({idx}) failed: rc={rc}")
            xfers.append(xf)

        on_armed()

        t0 = time.monotonic()
        tv = _Timeval(0, 10_000)
        recovered = False
        while len(events) < n_blocks and (time.monotonic() - t0) < timeout_s:
            self.lib.libusb_handle_events_timeout_completed(self.ctx, ctypes.byref(tv), None)
            # If HEAD arrived but DATA stalled (>200ms) in free-run, recover paused EP 0x84 once.
            if (
                allow_ep84_recovery
                and not recovered
                and len(events) == 1
                and (time.monotonic() - t0) > 0.25
            ):
                recovered = True
                self.ep84_recover_to_3()

        on_stop()

        for xf in xfers:
            self.lib.libusb_cancel_transfer(xf)
        t_drain = time.monotonic()
        while len(events) < n_blocks and (time.monotonic() - t_drain) < 0.2:
            self.lib.libusb_handle_events_timeout_completed(self.ctx, ctypes.byref(tv), None)
        for xf in xfers:
            self.lib.libusb_free_transfer(xf)

        events.sort(key=lambda e: e[0])
        return events

    def close(self) -> None:
        if getattr(self, "hdl", None):
            self.lib.libusb_release_interface(self.hdl, 0)
            self.lib.libusb_close(self.hdl)
            self.hdl = None
        if getattr(self, "ctx", None):
            self.lib.libusb_exit(self.ctx)
            self.ctx = None


class DSCopeM454:
    """High-level UsbBsp3x controller for the DreamSourceLab DSCope M454."""

    def __init__(self, backend: LibusbBackend):
        self.usb = backend

    def reg_write(self, addr: int, val16: int) -> None:
        payload = struct.pack("<BH", addr & 0xFF, val16 & 0xFFFF)
        self.usb.control_out(REQ_VENDOR_WRITE, payload)

    def reg_read(self, addr: int, size: int, param: int = 0) -> bytes:
        setup = struct.pack("<BBB", addr & 0xFF, size & 0xFF, param & 0xFF)
        self.usb.control_out(REQ_VENDOR_SETUP_READ, setup)
        time.sleep(0.01)  # UsbBsp3x::RegRead sleeps 10 ms between 0xB1 and 0xB2
        return self.usb.control_in(REQ_VENDOR_READ, size)

    def reg_read_u16(self, addr: int, param: int = 0) -> int:
        return struct.unpack("<H", self.reg_read(addr, 2, param))[0]

    def eeprom_read(self, addr: int, size: int) -> bytes:
        self.reg_write(REG_EEPROM, addr)
        return self.reg_read(REG_EEPROM, size)

    def get_fw_version(self) -> int:
        return self.reg_read_u16(REG_FW_VERSION)

    def get_bin_version(self) -> int:
        return self.reg_read_u16(REG_BIN_VERSION)

    def get_panel_version(self) -> int:
        return self.reg_read_u16(REG_PANEL_VERSION)

    def get_hw_status(self) -> int:
        return self.reg_read_u16(REG_HW_STATUS)

    def is_fpga_done(self) -> bool:
        return bool(self.get_hw_status() & HW_STATUS_FPGA_DONE)

    def is_sec_pass(self) -> bool:
        return bool((self.reg_read_u16(REG_MSO_BASE_CTRL) >> 2) & 1)

    def get_probe_ratio(self, ch: int) -> tuple[int, int]:
        raw = self.reg_read_u16(REG_RATIO_INFO, param=ch)
        if raw > 499:
            ratio = 1
        elif raw >= 100:
            ratio = 10
        else:
            ratio = 100
        return raw, ratio

    def fpga_config(self, bitstream: bytes) -> None:
        """Exact UsbBsp3x::FpgaConfig sequence from DSWave.exe v1.3.0."""
        size = len(bitstream)
        print(f"Starting FPGA config ({size} bytes)...")

        # 1. PROG_B = 0, wait 1 ms, PROG_B = 1
        self.reg_write(REG_PROG_B, 0xFFFE)
        time.sleep(0.001)
        self.reg_write(REG_PROG_B, 0x0001)

        # 2. Poll HW_STATUS (0xFF) every 5 ms for INIT_B (bit 1)
        deadline = time.monotonic() + 0.5
        while True:
            st = self.get_hw_status()
            if st & HW_STATUS_INIT_B:
                break
            if time.monotonic() > deadline:
                raise TimeoutError(f"Wait FPGA INIT_B timeout (last HW_STATUS=0x{st:04X})")
            time.sleep(0.005)

        # 3. Set bulk upload size (low 16 bits -> 0xFC, high 16 bits -> 0xFD)
        self.reg_write(REG_BULK_SIZE_LOW, size & 0xFFFF)
        self.reg_write(REG_BULK_SIZE_HIGH, (size >> 16) & 0xFFFF)

        # 4. Bulk OUT bitstream on EP 0x02
        sent = self.usb.bulk_out(EP_BULK_OUT, bitstream, timeout_ms=3000)
        print(f"  Sent {sent} bytes to EP 0x{EP_BULK_OUT:02X}.")

        # 5. Poll FPGA_DONE (bit 7 of HW_STATUS), up to 11 tries x 50 ms
        for attempt in range(1, 12):
            st = self.get_hw_status()
            if st & HW_STATUS_FPGA_DONE:
                print(f"  FPGA_DONE asserted on attempt {attempt} (HW_STATUS=0x{st:04X}).")
                return
            time.sleep(0.05)
        raise TimeoutError(f"FPGA configure timeout (last HW_STATUS=0x{st:04X})")

    def sec_unlock(self) -> bool:
        """Perform the post-FpgaConfig EEPROM -> FPGA security unlock handshake.

        Reads the 16-byte device security block from EEPROM 0x1000 and feeds
        the 8-word challenge into FPGA registers 0x0E/0x0F without logging key data.
        """
        if self.is_sec_pass():
            return True

        key_words = struct.unpack("<8H", self.eeprom_read(EEPROM_SEC_KEY_ADDR, 16))

        # Reset security engine (0x0E: 0 -> 10ms -> 1)
        self.reg_write(REG_MSO_SECU_ADDR, 0x0000)
        time.sleep(0.010)
        self.reg_write(REG_MSO_SECU_ADDR, 0x0001)
        time.sleep(0.005)

        # Start sequence
        self.reg_write(REG_MSO_SECU_DATA, 0x0000)
        self.reg_write(REG_MSO_SECU_ADDR, 0x0513)

        # Feed words 7..0 in reverse order, polling bit 1 (ready) of reg 0x01
        for idx in range(7, -1, -1):
            deadline = time.monotonic() + 0.5
            while not ((self.reg_read_u16(REG_MSO_BASE_CTRL) >> 1) & 1):
                if time.monotonic() > deadline:
                    raise TimeoutError(f"Security handshake ready timeout at word {idx}")
                time.sleep(0.002)
            self.reg_write(REG_MSO_SECU_DATA, key_words[idx])
            self.reg_write(REG_MSO_SECU_ADDR, 0x0219)

        # Verify SEC_PASS (bit 2 of reg 0x01)
        deadline = time.monotonic() + 0.5
        while time.monotonic() < deadline:
            if self.is_sec_pass():
                return True
            time.sleep(0.005)
        return False


def open_m454(lib_path: str | None = None) -> DSCopeM454:
    return DSCopeM454(LibusbBackend(DSL_VID, M454_PID, lib_path=lib_path))


def main() -> int:
    parser = argparse.ArgumentParser(description="Probe, boot & unlock DreamSourceLab DSCope M454")
    parser.add_argument(
        "--boot",
        action="store_true",
        help="Upload FPGA bitstream (even if FPGA_DONE is already set)",
    )
    parser.add_argument(
        "--bitstream",
        type=pathlib.Path,
        default=DEFAULT_BITSTREAM,
        help=f"Path to verified XC6SLX16 bitstream (default: {DEFAULT_BITSTREAM})",
    )
    parser.add_argument("--libusb", default=None, help="Optional explicit path to libusb-1.0")
    args = parser.parse_args()

    dev = open_m454(lib_path=args.libusb)
    try:
        fw = dev.get_fw_version()
        panel = dev.get_panel_version()
        status = dev.get_hw_status()
        print(f"FW_VERSION    (0xF0): 0x{fw:04X} (expected 0x3110)")
        print(f"PANEL_VERSION (0xF2): 0x{panel:04X} (expected 0x3100)")
        print(
            f"HW_STATUS     (0xFF): 0x{status:04X} "
            f"(INIT_B={bool(status & HW_STATUS_INIT_B)}, "
            f"FPGA_DONE={bool(status & HW_STATUS_FPGA_DONE)})"
        )

        if args.boot or not (status & HW_STATUS_FPGA_DONE):
            if not args.bitstream.is_file():
                print(f"Error: bitstream not found at {args.bitstream}", file=sys.stderr)
                return 2
            dev.fpga_config(args.bitstream.read_bytes())
            time.sleep(0.05)

        bin_ver = dev.get_bin_version()
        print(f"BIN_VERSION   (0xF1): 0x{bin_ver:04X} (expected 0x3100)")

        sec_ok = dev.sec_unlock()
        print(f"SEC_PASS      (0x01): {sec_ok}")
        if not sec_ok:
            print("Error: FPGA security unlock failed!", file=sys.stderr)
            return 3

        for ch in range(4):
            raw, ratio = dev.get_probe_ratio(ch)
            print(f"CH{ch+1} RATIO_INFO (0xFA): raw={raw} -> {ratio}x probe")
    finally:
        dev.usb.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
