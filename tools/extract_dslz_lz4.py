#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Extract and SHA-256-verify DSLZ-compressed payloads from DSWave.exe.

DSLZ container format (verified):
  0x00..0x03: b"DSLZ" magic
  0x04..0x07: uint32 big-endian uncompressed size
  0x08..0x27: 32-byte SHA-256 of uncompressed payload
  0x28..    : raw LZ4 block (no frame header)
"""

import argparse
import hashlib
import pathlib
import struct
import sys


def lz4_decompress_block(src: bytes, expected_size: int) -> tuple[bytes, int]:
    out = bytearray()
    i = 0
    n = len(src)
    while i < n and len(out) < expected_size:
        token = src[i]
        i += 1
        lit_len = token >> 4
        if lit_len == 15:
            while i < n:
                b = src[i]
                i += 1
                lit_len += b
                if b != 255:
                    break
        if i + lit_len > n:
            raise ValueError(f"Literal overrun at input offset {i}")
        out.extend(src[i : i + lit_len])
        i += lit_len
        if len(out) >= expected_size or i >= n:
            break
        if i + 2 > n:
            raise ValueError(f"Truncated match offset at input offset {i}")
        offset = src[i] | (src[i + 1] << 8)
        i += 2
        if offset == 0 or offset > len(out):
            raise ValueError(f"Invalid match offset {offset} at input offset {i} (out={len(out)})")
        match_len = (token & 0x0F) + 4
        if (token & 0x0F) == 15:
            while i < n:
                b = src[i]
                i += 1
                match_len += b
                if b != 255:
                    break
        for _ in range(match_len):
            out.append(out[-offset])
    return bytes(out), i


def bit_reverse_bytes(data: bytes) -> bytes:
    table = bytes(int(f"{b:08b}"[::-1], 2) for b in range(256))
    return data.translate(table)


def identify_fpga_bitstream(data: bytes) -> str:
    rev = bit_reverse_bytes(data[:256])
    idx = rev.find(b"\xaa\x99\x55\x66")
    if idx != -1:
        # Spartan-6 Type 1 write to IDCODE register (0x0E, 2 words): 0x31C2 <hi16> <lo16>
        id_pos = rev.find(b"\x31\xc2", idx)
        if id_pos != -1 and id_pos + 6 <= len(rev):
            idcode = struct.unpack(">I", rev[id_pos + 2 : id_pos + 6])[0]
            known = {
                0x04001093: "Xilinx Spartan-6 XC6SLX9",
                0x04002093: "Xilinx Spartan-6 XC6SLX16",
                0x04004093: "Xilinx Spartan-6 XC6SLX25",
                0x04008093: "Xilinx Spartan-6 XC6SLX45",
            }
            name = known.get(idcode, "Xilinx Spartan-6 (unknown part)")
            return f"{name} (bit-reversed, sync@{idx}, IDCODE=0x{idcode:08X})"
        return f"Xilinx bit-reversed bitstream (sync@{idx})"
    # Check non-bit-reversed Xilinx sync word
    idx = data[:256].find(b"\xaa\x99\x55\x66")
    if idx != -1:
        return f"Xilinx normal-order bitstream (sync@{idx})"
    # Check Gowin / Lattice / Altera signatures
    if data[:4] == b"\xff\x00\x00\xff" or b"\xbd\xb3" in data[:64]:
        return "Lattice/Altera-like bitstream"
    return f"Unknown payload (head={data[:16].hex()})"


def extract_all(exe_path: pathlib.Path, out_dir: pathlib.Path) -> int:
    data = exe_path.read_bytes()
    out_dir.mkdir(parents=True, exist_ok=True)
    pos = 0
    found = 0
    while True:
        idx = data.find(b"DSLZ", pos)
        if idx == -1:
            break
        pos = idx + 4
        if idx + 40 > len(data):
            break
        uncomp_size = struct.unpack(">I", data[idx + 4 : idx + 8])[0]
        expected_sha = data[idx + 8 : idx + 40].hex()
        if uncomp_size == 0 or uncomp_size > 32 * 1024 * 1024:
            print(f"[skip] DSLZ at 0x{idx:08X}: uncomp_size={uncomp_size} (0x{uncomp_size:08X})")
            continue
        try:
            payload, consumed = lz4_decompress_block(data[idx + 40 :], uncomp_size)
        except ValueError as exc:
            print(f"[skip] DSLZ at 0x{idx:08X}: LZ4 error ({exc})")
            continue
        actual_sha = hashlib.sha256(payload).hexdigest()
        if len(payload) != uncomp_size or actual_sha != expected_sha:
            print(
                f"[fail] DSLZ at 0x{idx:08X}: len={len(payload)}/{uncomp_size}, "
                f"sha match={actual_sha == expected_sha}"
            )
            continue
        found += 1
        info = identify_fpga_bitstream(payload)
        out_name = f"dslz_{found}_0x{idx:08X}_{uncomp_size}B.bin"
        out_path = out_dir / out_name
        out_path.write_bytes(payload)
        print(
            f"[OK] #{found} at 0x{idx:08X}: {consumed}B -> {uncomp_size}B "
            f"sha256={actual_sha[:16]}... -> {out_path.name}"
        )
        print(f"     {info}")
    return found


def main() -> int:
    parser = argparse.ArgumentParser(description="Extract DSLZ blocks from DSWave.exe")
    parser.add_argument(
        "exe",
        nargs="?",
        default="/mnt/c/Program Files/DSWave/DSWave.exe",
        help="Path to DSWave.exe",
    )
    parser.add_argument(
        "-o",
        "--out-dir",
        default=str(pathlib.Path(__file__).resolve().parent / "bitstreams"),
        help="Output directory for verified bitstreams",
    )
    args = parser.parse_args()
    n = extract_all(pathlib.Path(args.exe), pathlib.Path(args.out_dir))
    print(f"\nExtracted and verified {n} DSLZ payload(s).")
    return 0 if n > 0 else 1


if __name__ == "__main__":
    sys.exit(main())
