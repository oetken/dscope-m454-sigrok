#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Live multi-channel waveform capture tool for DreamSourceLab DSCope M454 (UsbBsp3x).

Implements the full verified buffer-mode acquisition sequence from DSWave.exe v1.3.0:
  - FPGA boot + EEPROM->FPGA security unlock (if needed)
  - Exact CalcMsoAcquirePlan (hw_samples = depth + 64, hw_rd_bytes = ((depth/64)+2)*n_ch*64)
  - Matched ADIV/DDIV sample-rate dividers (1 kHz .. 100 MHz)
  - Verified MSO_HORI_BASE = 0x0006 (free-run) / 0x0007 (analog trigger)
  - Verified trigger LUT programming (none, rising, falling)
  - Pre-submitted async libusb-1.0 4096 B URBs on EP 0x86
  - Exact HeadPacket (0x55555555) & TailPacket (0x005AA500) validation + HW stats cross-check
  - Verified 8-byte chunk multi-channel deinterleaving and voltage conversion
"""

import argparse
import csv
import pathlib
import struct
import sys
import time

from m454_probe import (
    DEFAULT_BITSTREAM,
    EP_BULK_IN_DATA,
    HW_STATUS_FPGA_DONE,
    REG_FLUSH_DATA,
    REG_HW_BASE_MODE,
    REG_MSO_BASE_ACTION,
    REG_MSO_BASE_CTRL,
    REG_MSO_BASE_SYNC,
    open_m454,
)

# Verified M454 VDIV -> MSO_ANA<ch>_VERT (0x41 + ch*0x10) lookup table
VDIV_TABLE = {
    1_000: 0x0031,      # 1 mV/div
    2_000: 0x0011,      # 2 mV/div
    5_000: 0x0010,      # 5 mV/div
    10_000: 0x0000,     # 10 mV/div
    20_000: 0x0018,     # 20 mV/div
    50_000: 0x0002,     # 50 mV/div
    100_000: 0x001A,    # 100 mV/div
    200_000: 0x8001,    # 200 mV/div
    500_000: 0x8000,    # 500 mV/div
    1_000_000: 0x8018,  # 1 V/div
    2_000_000: 0x8008,  # 2 V/div
    5_000_000: 0x801A,  # 5 V/div
}

SUPPORTED_SAMPLERATES = (
    1_000, 2_000, 5_000,
    10_000, 20_000, 50_000,
    100_000, 200_000, 500_000,
    1_000_000, 2_000_000, 5_000_000,
    10_000_000, 20_000_000, 25_000_000, 50_000_000, 100_000_000,
)

# Verified MsoRegAddr addresses (16-bit registers written via UsbBsp3x::RegWrite)
MSO_BASE_TRIG_ADDR = 0x09
MSO_BASE_TRIG_DATA = 0x0A
MSO_BASE_TRIG_SHFT = 0x0B
MSO_HORI_BASE = 0x10
MSO_HORI_DEPTH0 = 0x11
MSO_HORI_DEPTH1 = 0x12
MSO_HORI_RWORDS0 = 0x13
MSO_HORI_RWORDS1 = 0x14
MSO_HORI_ADIVL = 0x15
MSO_HORI_ADIVH = 0x16
MSO_HORI_DDIVL = 0x17
MSO_HORI_DDIVH = 0x18
MSO_HORI_AMTXS = 0x19
MSO_HORI_DMTXS = 0x1A
MSO_HORI_SLOWCNT = 0x1B
MSO_VERT_DFOLD = 0x20
MSO_VERT_DTHR = 0x21
MSO_VERT_DUP = 0x22
MSO_VERT_DEN0 = 0x23
MSO_VERT_AFOLD = 0x28
MSO_VERT_ACROSS = 0x29
MSO_VERT_ABRH_INV = 0x2A
MSO_VERT_AWR = 0x2B
MSO_VERT_ABRH_MASK = 0x2C
MSO_TRIG_BASE = 0x30
MSO_TRIG_PRES0 = 0x31
MSO_TRIG_PRES1 = 0x32
MSO_TRIG_PREW0 = 0x33
MSO_TRIG_PREW1 = 0x34
MSO_TRIG_LEVEL = 0x35
MSO_TRIG_INDEX = 0x36
MSO_TRIG_MARGIN = 0x37
MSO_TRIG_HOLD0 = 0x38
MSO_TRIG_HOLD1 = 0x39
MSO_TRIG_PULSE = 0x3A

# Verified MSO_VERT_ACROSS (0x29) 16-entry lookup table indexed by 4-bit ch mask
ACROSS_TABLE = (
    0x000F, 0x000F, 0x000F, 0x000A,
    0x000F, 0x0005, 0x0005, 0x0000,
    0x000F, 0x0005, 0x000A, 0x0000,
    0x000A, 0x0000, 0x0000, 0x0000,
)

# ADC usable span from M454 profile (ref_min=10, ref_max=245, 8 vertical divisions)
ADC_REF_MIN = 10
ADC_REF_MAX = 245
VERT_DIVS = 8.0


def deinterleave_8b(raw: bytes, n_ch: int, depth: int) -> list[bytes]:
    """Deinterleave M454 8-byte per-channel interleaved sample stream."""
    if n_ch == 1:
        return [raw[:depth]]
    out = [bytearray() for _ in range(n_ch)]
    stride = n_ch * 8
    limit = min(len(raw), (depth // 8) * stride)
    for off in range(0, limit, stride):
        for c in range(n_ch):
            out[c].extend(raw[off + c * 8 : off + (c + 1) * 8])
    return [bytes(ch_buf[:depth]) for ch_buf in out]


def code_to_volts(code: int, vdiv_uv: int, voff: int = 128) -> float:
    """Convert an 8-bit ADC code to volts given V/div in microvolts (inverting AFE)."""
    vdiv_v = vdiv_uv * 1e-6
    return (voff - code) * (vdiv_v * VERT_DIVS / float(ADC_REF_MAX - ADC_REF_MIN))


def capture_once(
    channels: list[int],
    samplerate: int = 10_000_000,
    depth: int = 8192,
    vdiv_uv: int = 1_000_000,
    coupling: str = "DC",
    bw_limit: bool = False,
    vpwms: list[int] | None = None,
    voff: int = 0x80,
    trigger: str = "none",
    trig_ch: int | None = None,
    trig_level: int = 0x80,
    boot: bool = False,
    init_lut: bool = False,
    settle_s: float = 0.05,
    csv_path: pathlib.Path | None = None,
) -> dict[int, bytes]:
    if not channels or any(c not in (0, 1, 2, 3) for c in channels):
        raise ValueError("channels must be a non-empty subset of [0, 1, 2, 3]")
    channels = sorted(set(channels))
    if depth % 64 != 0 or depth < 64:
        raise ValueError("depth must be a positive multiple of 64")
    if samplerate not in SUPPORTED_SAMPLERATES:
        raise ValueError(f"Unsupported samplerate {samplerate}; choices: {SUPPORTED_SAMPLERATES}")
    if vdiv_uv not in VDIV_TABLE:
        raise ValueError(f"Unsupported vdiv_uv {vdiv_uv}; choices: {sorted(VDIV_TABLE)}")

    if vpwms is None:
        vpwm_list = [0x200, 0x200, 0x200, 0x200]
    elif len(vpwms) == 1:
        vpwm_list = [vpwms[0]] * 4
    elif len(vpwms) == 4:
        vpwm_list = list(vpwms)
    else:
        raise ValueError("vpwms must have 1 or 4 entries")

    dev = open_m454()
    try:
        st = dev.get_hw_status()
        if boot or not (st & HW_STATUS_FPGA_DONE):
            dev.fpga_config(DEFAULT_BITSTREAM.read_bytes())
            time.sleep(0.05)
            init_lut = True
        if not dev.sec_unlock():
            raise RuntimeError("FPGA security unlock (SEC_PASS) failed")

        # Stop any active run before reconfiguring
        dev.reg_write(REG_MSO_BASE_CTRL, 0x0000)
        dev.reg_write(REG_MSO_BASE_ACTION, 0x0008)
        time.sleep(0.002)

        n_ch = len(channels)
        ch_mask = 0
        for ch in channels:
            ch_mask |= 1 << ch

        # 1. Configure analog channels CH0..CH3
        cpl_bit = 1 if coupling.upper() == "DC" else 0
        bw_bit = 1 if bw_limit else 0
        vert_val = VDIV_TABLE[vdiv_uv]
        for ch in range(4):
            en = 1 if ch in channels else 0
            base_val = (en & 1) | (cpl_bit << 2) | (bw_bit << 3)
            dev.reg_write(0x40 + ch * 0x10, base_val)
            dev.reg_write(MSO_VERT_AFOLD, (n_ch << 8) | 0x00)
            dev.reg_write(MSO_VERT_AWR, 0x0000)
            dev.reg_write(0x41 + ch * 0x10, vert_val)
            dev.reg_write(MSO_VERT_AWR, 0x0000)
            dev.reg_write(0x42 + ch * 0x10, voff & 0xFF)
            dev.reg_write(0x43 + ch * 0x10, vpwm_list[ch] & 0x3FF)
            if init_lut:
                dev.reg_write(0x44 + ch * 0x10, 0xFFFF)
                for i in range(256):
                    dev.reg_write(0x44 + ch * 0x10, i)

        # Analog fold/cross & disable digital channels
        dev.reg_write(MSO_VERT_AFOLD, (n_ch << 8) | 0x00)
        dev.reg_write(MSO_VERT_ACROSS, ACROSS_TABLE[ch_mask & 0xF])
        dev.reg_write(MSO_VERT_ABRH_INV, 0x0000)
        dev.reg_write(MSO_VERT_DEN0, 0x0000)
        dev.reg_write(MSO_VERT_DFOLD, 0x0000)
        dev.reg_write(MSO_VERT_DUP, 0x0000)

        # 2. Horizontal / depth / matched ADIV & DDIV clocks (CalcMsoAcquirePlan)
        amtxs = 1
        block_bytes = n_ch * amtxs * 64
        hw_samples = depth + 64
        hw_rd_bytes = ((depth // 64) + 2) * block_bytes
        aligned_data_bytes = (hw_rd_bytes + 4095) & ~4095
        rwords = (hw_rd_bytes // 4) - 1
        div = 100_000_000 // samplerate

        dev.reg_write(MSO_HORI_ADIVL, div & 0xFFFF)
        dev.reg_write(MSO_HORI_ADIVH, (div >> 16) & 0xFFFF)
        dev.reg_write(MSO_HORI_DDIVL, div & 0xFFFF)
        dev.reg_write(MSO_HORI_DDIVH, (div >> 16) & 0xFFFF)
        dev.reg_write(MSO_HORI_AMTXS, amtxs - 1)
        dev.reg_write(MSO_HORI_DMTXS, 0)
        trig_en = trigger != "none"
        dev.reg_write(MSO_HORI_BASE, 0x0007 if trig_en else 0x0006)
        dev.reg_write(MSO_HORI_SLOWCNT, (0x1000 - block_bytes) >> 2)
        dev.reg_write(MSO_HORI_DEPTH0, (hw_samples >> 6) & 0xFFFF)
        dev.reg_write(MSO_HORI_DEPTH1, (hw_samples >> 22) & 0xFFFF)
        dev.reg_write(MSO_HORI_RWORDS0, rwords & 0xFFFF)
        dev.reg_write(MSO_HORI_RWORDS1, (rwords >> 16) & 0xFFFF)

        # 3. Trigger configuration & LUT
        t_ch = channels[0] if trig_ch is None else trig_ch
        dev.reg_write(MSO_TRIG_BASE, 0x0001 if trig_en else 0x0000)
        dev.reg_write(MSO_BASE_TRIG_ADDR, 0x0000)
        dev.reg_write(MSO_TRIG_PULSE, 0x0000)
        if not trig_en:
            dev.reg_write(MSO_TRIG_INDEX, 0x0000)
            lut = ((0x0000, 0xFFFF), (0x0010, 0xFFFF), (0x0100, 0), (0x0200, 0), (0x0400, 0), (0x0401, 0))
        elif trigger == "rising":
            dev.reg_write(MSO_TRIG_INDEX, 0x8000 | (t_ch & 0x3))
            lut = ((0x0000, 0xFFFE), (0x0010, 0xFFFF), (0x0100, 0x0001), (0x0200, 0x0001), (0x0400, 0), (0x0401, 0))
        elif trigger == "falling":
            dev.reg_write(MSO_TRIG_INDEX, 0x8000 | (t_ch & 0x3))
            lut = ((0x0000, 0xFFFE), (0x0010, 0xFFFF), (0x0100, 0x0001), (0x0200, 0x0000), (0x0400, 0), (0x0401, 0))
        else:
            raise ValueError(f"Unsupported trigger mode: {trigger}")
        for addr, val in lut:
            dev.reg_write(MSO_BASE_TRIG_ADDR, addr)
            dev.reg_write(MSO_BASE_TRIG_DATA, val)
        dev.reg_write(MSO_BASE_TRIG_SHFT, 0x0000)

        dev.reg_write(MSO_TRIG_PRES0, 64)
        dev.reg_write(MSO_TRIG_PRES1, 0)
        dev.reg_write(MSO_TRIG_PREW0, 16)
        dev.reg_write(MSO_TRIG_PREW1, 0)
        dev.reg_write(MSO_TRIG_LEVEL, trig_level & 0xFF)
        dev.reg_write(MSO_TRIG_MARGIN, 2)
        dev.reg_write(MSO_TRIG_HOLD0, 0)
        dev.reg_write(MSO_TRIG_HOLD1, 0)
        dev.reg_write(MSO_VERT_DTHR, 0)

        # 4. Buffer mode + flush USB pipeline
        dev.reg_write(REG_HW_BASE_MODE, 0x0000)
        dev.reg_write(REG_FLUSH_DATA, 0x0000)

        if settle_s > 0:
            time.sleep(settle_s)

        # 5. Pre-submit async 4096 B URBs for exact HEAD + DATA + TAIL, then StartAcquire
        n_data_blks = aligned_data_bytes // 4096
        n_urbs = 1 + n_data_blks + 1
        sync_word = int(time.monotonic() * 1000) & 0xFFFF
        if sync_word == 0:
            sync_word = 0x1001

        expected_acq_s = hw_samples / float(samplerate)
        timeout_s = max(2.0, expected_acq_s * 3.0 + 1.5)

        def on_armed():
            dev.reg_write(REG_MSO_BASE_SYNC, sync_word)
            dev.reg_write(REG_MSO_BASE_ACTION, 0x0000)
            dev.reg_write(REG_MSO_BASE_CTRL, 0x0001)

        def on_stop():
            dev.reg_write(REG_MSO_BASE_CTRL, 0x0000)
            dev.reg_write(REG_MSO_BASE_ACTION, 0x0008)

        t0 = time.monotonic()
        events = dev.usb.async_bulk_in_capture(
            EP_BULK_IN_DATA,
            n_urbs,
            4096,
            on_armed=on_armed,
            on_stop=on_stop,
            timeout_s=timeout_s,
            allow_ep84_recovery=(not trig_en),
        )
        elapsed_ms = (time.monotonic() - t0) * 1000.0

        ok_blocks = [data for _, status, data in events if status == 0 and len(data) == 4096]
        if len(ok_blocks) < n_urbs:
            raise RuntimeError(
                f"Incomplete capture: got {len(ok_blocks)}/{n_urbs} 4096-byte blocks in {elapsed_ms:.1f} ms"
            )

        head = ok_blocks[0]
        data_blks = ok_blocks[1 : 1 + n_data_blks]
        tail = ok_blocks[1 + n_data_blks]

        h_magic, h_sync, h_trig = struct.unpack_from("<III", head, 0)
        if h_magic != 0x55555555:
            raise RuntimeError(f"Bad HeadPacket magic: 0x{h_magic:08X} (expected 0x55555555)")

        t_magic = struct.unpack_from("<H", tail, 0)[0]
        t_sync = struct.unpack_from("<H", tail, 0x400)[0]
        t_words = struct.unpack_from("<I", tail, 0x800)[0]
        if t_magic != 0xA500:
            raise RuntimeError(f"Bad TailPacket magic: 0x{t_magic:04X} (expected 0xA500)")

        print(
            f"Capture OK ({elapsed_ms:.1f} ms): ch={channels} sr={samplerate/1e6:.3f} MSa/s "
            f"depth={depth} vdiv={vdiv_uv/1e3:.0f} mV/div {coupling}"
        )
        print(
            f"  HEAD: sync=0x{h_sync & 0xFFFF:04X} (exp 0x{sync_word:04X}), "
            f"triggered={not bool(h_trig & 0x80000000)}, trig_off={h_trig & 0x3FFFFFFF}"
        )
        print(
            f"  TAIL: sync=0x{t_sync:04X}, words=0x{t_words:X} ({t_words*4} B, exp {hw_rd_bytes} B)"
        )

        raw = b"".join(data_blks)[:hw_rd_bytes]
        per_ch = deinterleave_8b(raw, n_ch, depth)
        result: dict[int, bytes] = {}
        for idx, ch in enumerate(channels):
            samples = per_ch[idx]
            result[ch] = samples
            lo, hi = min(samples), max(samples)
            mean = sum(samples) / len(samples)
            v_lo = code_to_volts(lo, vdiv_uv, voff)
            v_hi = code_to_volts(hi, vdiv_uv, voff)
            v_mean = code_to_volts(mean, vdiv_uv, voff)
            hw_mn, hw_mx = struct.unpack_from("<HH", tail, 4 + ch * 0x400 + 4)
            print(
                f"  CH{ch+1}: n={len(samples)} raw=[0x{lo:02X}..0x{hi:02X}] mean={mean:.2f} "
                f"| V=[{v_lo:+.4f}..{v_hi:+.4f}] mean={v_mean:+.4f} V "
                f"| HW_TAIL=[0x{hw_mn:02X},0x{hw_mx:02X}]"
            )

        if csv_path is not None:
            with csv_path.open("w", newline="", encoding="utf-8") as f:
                wr = csv.writer(f)
                header = ["sample", "time_s"]
                for ch in channels:
                    header.extend([f"CH{ch+1}_raw", f"CH{ch+1}_V"])
                wr.writerow(header)
                dt = 1.0 / samplerate
                for i in range(depth):
                    row = [i, f"{i * dt:.12g}"]
                    for ch in channels:
                        c = result[ch][i]
                        row.extend([c, f"{code_to_volts(c, vdiv_uv, voff):.6f}"])
                    wr.writerow(row)
            print(f"  Saved CSV: {csv_path}")

        return result
    finally:
        dev.usb.close()


def main() -> int:
    parser = argparse.ArgumentParser(description="Live multi-channel capture on DSCope M454")
    parser.add_argument("--ch", default="0", help="Comma-separated 0-based channels (e.g. 0 or 0,1,2,3)")
    parser.add_argument("--sr", type=int, default=10_000_000, help="Sample rate in Hz (1k..100M)")
    parser.add_argument("--depth", type=int, default=8192, help="Samples per channel (multiple of 64)")
    parser.add_argument("--vdiv", type=int, default=1_000_000, help="V/div in microvolts")
    parser.add_argument("--coupling", default="DC", choices=["DC", "AC"])
    parser.add_argument("--bw20", action="store_true", help="Enable 20 MHz bandwidth limit")
    parser.add_argument("--vpwm", default="0x200", help="Single VPWM or 4 comma-separated values (0..1023)")
    parser.add_argument("--trigger", default="none", choices=["none", "rising", "falling"])
    parser.add_argument("--trig-ch", type=int, default=None, help="0-based trigger channel")
    parser.add_argument("--trig-level", type=lambda x: int(x, 0), default=0x80, help="8-bit trigger level")
    parser.add_argument("--boot", action="store_true", help="Force FPGA re-upload + LUT init")
    parser.add_argument("--init-lut", action="store_true", help="Upload identity 0..255 cross LUT")
    parser.add_argument("--settle", type=float, default=0.05, help="Analog settle time in seconds")
    parser.add_argument("--csv", type=pathlib.Path, default=None, help="Optional CSV output path")
    args = parser.parse_args()

    chs = [int(x) for x in args.ch.split(",") if x.strip()]
    vpwms = [int(x, 0) for x in args.vpwm.split(",") if x.strip()]
    capture_once(
        channels=chs,
        samplerate=args.sr,
        depth=args.depth,
        vdiv_uv=args.vdiv,
        coupling=args.coupling,
        bw_limit=args.bw20,
        vpwms=vpwms,
        trigger=args.trigger,
        trig_ch=args.trig_ch,
        trig_level=args.trig_level,
        boot=args.boot,
        init_lut=args.init_lut,
        settle_s=args.settle,
        csv_path=args.csv,
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
