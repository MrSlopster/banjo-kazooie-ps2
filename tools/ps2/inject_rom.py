#!/usr/bin/env python3
"""
Inject a user-supplied Banjo-Kazooie (US v1.0) N64 ROM into a ROM-less
banjo-stub.elf (or banjo-stub.elf.gz) to produce a playable PS2 banjo.elf
and/or bootable PS2 ISO9660 image (BANJ_000.01).

Zero external dependencies (Python 3 stdlib only).
"""

from __future__ import annotations

import argparse
import gzip
import hashlib
import struct
import sys
from pathlib import Path

EXPECTED_SHA1 = "1fe1632098865f639e22c11b9a81ee8f29c75d7a"
EXPECTED_ROM_SIZE = 16 * 1024 * 1024
ROM_TRIM_SIZE = 0xF19250
STUB_MAGIC = b"BKPS2ROM_STUBv01"
GAME_ID = "BANJ_000.01"


def normalize_n64_rom(raw: bytes) -> tuple[bytes, str]:
    """Detect .z64 / .v64 / .n64 format and return big-endian .z64 bytes."""
    if len(raw) < 4:
        raise ValueError("ROM file is too small.")
    magic = raw[:4]
    if magic == b"\x80\x37\x12\x40":
        return raw, "z64 (big-endian)"
    if magic == b"\x37\x80\x40\x12":
        # Byte-swapped 16-bit (.v64)
        if len(raw) % 2 != 0:
            raise ValueError("Invalid .v64 ROM: odd byte length.")
        out = bytearray(len(raw))
        out[0::2] = raw[1::2]
        out[1::2] = raw[0::2]
        return bytes(out), "v64 (byte-swapped -> converted to z64)"
    if magic == b"\x40\x12\x37\x80":
        # Word-swapped 32-bit (.n64)
        if len(raw) % 4 != 0:
            raise ValueError("Invalid .n64 ROM: length not divisible by 4.")
        out = bytearray(len(raw))
        out[0::4] = raw[3::4]
        out[1::4] = raw[2::4]
        out[2::4] = raw[1::4]
        out[3::4] = raw[0::4]
        return bytes(out), "n64 (little-endian -> converted to z64)"
    raise ValueError(
        f"Unrecognized N64 ROM header magic {magic.hex().upper()} "
        "(expected 80371240, 37804012, or 40123780)."
    )


def find_bkrom_section(elf: bytes) -> tuple[int, int]:
    """Locate the .bkrom ELF32 section and return (sh_offset, sh_size)."""
    if len(elf) < 52 or elf[:4] != b"\x7fELF" or elf[4] != 1 or elf[5] != 1:
        raise ValueError("Stub is not a valid 32-bit little-endian ELF file.")

    e_shoff = struct.unpack_from("<I", elf, 32)[0]
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", elf, 46)
    if e_shoff == 0 or e_shnum == 0 or e_shstrndx >= e_shnum:
        raise ValueError("Stub ELF is missing its section header table.")

    str_sh_off = e_shoff + e_shstrndx * e_shentsize
    shstr_offset, shstr_size = struct.unpack_from("<II", elf, str_sh_off + 16)
    shstrtab = elf[shstr_offset : shstr_offset + shstr_size]

    for i in range(e_shnum):
        ent = e_shoff + i * e_shentsize
        sh_name, _sh_type, _sh_flags, _sh_addr, sh_offset, sh_size = struct.unpack_from(
            "<6I", elf, ent
        )
        end = shstrtab.find(b"\x00", sh_name)
        name = shstrtab[sh_name : end if end != -1 else len(shstrtab)].decode(
            "ascii", errors="replace"
        )
        if name == ".bkrom":
            return sh_offset, sh_size

    raise ValueError("Could not find .bkrom section in stub ELF.")


def build_ps2_iso(elf_bytes: bytes, volume_id: str = "BANJO_KAZOOIE_PS2") -> bytes:
    """Build a minimal bootable PS2 ISO9660 image with SYSTEM.CNF + BANJ_000.01."""
    SECTOR = 2048

    def pad_sector(data: bytes) -> bytes:
        rem = len(data) % SECTOR
        return data if rem == 0 else data + b"\x00" * (SECTOR - rem)

    def both16(v: int) -> bytes:
        return struct.pack("<H", v) + struct.pack(">H", v)

    def both32(v: int) -> bytes:
        return struct.pack("<I", v) + struct.pack(">I", v)

    def dir_record(name: bytes, lba: int, size: int, is_dir: bool) -> bytes:
        flags = 0x02 if is_dir else 0x00
        # Fixed 7-byte date (2026-01-01 00:00:00 UTC)
        rec_date = bytes([126, 1, 1, 0, 0, 0, 0])
        rec = bytearray()
        rec.append(0)  # length placeholder
        rec.append(0)  # extended attr length
        rec += both32(lba)
        rec += both32(size)
        rec += rec_date
        rec.append(flags)
        rec.append(0)  # file unit size
        rec.append(0)  # interleave gap
        rec += both16(1)  # volume seq number
        rec.append(len(name))
        rec += name
        if len(rec) % 2 == 1:
            rec.append(0)
        rec[0] = len(rec)
        return bytes(rec)

    system_cnf = (
        f"BOOT2 = cdrom0:\\{GAME_ID};1\r\n"
        "VER = 1.00\r\n"
        "VMODE = NTSC\r\n"
    ).encode("ascii")

    # Layout:
    #   LBA 0..15 : system area (zeros)
    #   LBA 16    : Primary Volume Descriptor
    #   LBA 17    : Volume Descriptor Set Terminator
    #   LBA 18    : L-Path Table
    #   LBA 19    : M-Path Table
    #   LBA 20    : Root Directory
    #   LBA 21    : SYSTEM.CNF
    #   LBA 22..  : BANJ_000.01 (banjo.elf)
    root_lba = 20
    cnf_lba = 21
    elf_lba = 22
    elf_sectors = (len(elf_bytes) + SECTOR - 1) // SECTOR
    # Add 16 trailing pad sectors for PS2 CD/DVD drive read-ahead safety
    total_sectors = elf_lba + elf_sectors + 16

    root_dir_body = (
        dir_record(b"\x00", root_lba, SECTOR, True)
        + dir_record(b"\x01", root_lba, SECTOR, True)
        + dir_record(f"{GAME_ID};1".encode("ascii"), elf_lba, len(elf_bytes), False)
        + dir_record(b"SYSTEM.CNF;1", cnf_lba, len(system_cnf), False)
    )
    root_dir = pad_sector(root_dir_body)
    root_rec = dir_record(b"\x00", root_lba, SECTOR, True)

    # Path tables (root only)
    l_path = pad_sector(struct.pack("<BBIB", 1, 0, root_lba, 0) + b"\x00\x00"[:1] + b"\x00")
    l_path_raw = bytes([1, 0]) + struct.pack("<I", root_lba) + struct.pack("<H", 1) + b"\x00\x00"
    m_path_raw = bytes([1, 0]) + struct.pack(">I", root_lba) + struct.pack(">H", 1) + b"\x00\x00"
    l_path = pad_sector(l_path_raw)
    m_path = pad_sector(m_path_raw)

    # Primary Volume Descriptor (LBA 16)
    pvd = bytearray(SECTOR)
    pvd[0] = 1
    pvd[1:6] = b"CD001"
    pvd[6] = 1
    pvd[8:40] = b"PLAYSTATION".ljust(32, b" ")
    pvd[40:72] = volume_id.encode("ascii")[:32].ljust(32, b" ")
    pvd[80:88] = both32(total_sectors)
    pvd[120:124] = both16(1)  # volume set size
    pvd[124:128] = both16(1)  # volume seq num
    pvd[128:132] = both16(SECTOR)  # logical block size
    pvd[132:140] = both32(len(l_path_raw))
    struct.pack_into("<I", pvd, 140, 18)  # L-path table LBA
    struct.pack_into(">I", pvd, 148, 19)  # M-path table LBA
    pvd[156 : 156 + len(root_rec)] = root_rec
    pvd[190:318] = b" " * 128
    pvd[318:446] = b" " * 128
    pvd[446:574] = b" " * 128
    pvd[574:702] = b" " * 128
    pvd[702:739] = b" " * 37
    pvd[739:776] = b" " * 37
    pvd[776:813] = b" " * 37
    pvd[813:830] = b"2026010100000000\x00"
    pvd[830:847] = b"2026010100000000\x00"
    pvd[847:864] = b"0000000000000000\x00"
    pvd[864:881] = b"0000000000000000\x00"
    pvd[881] = 1

    # Terminator (LBA 17)
    vdst = bytearray(SECTOR)
    vdst[0] = 255
    vdst[1:6] = b"CD001"
    vdst[6] = 1

    return b"".join(
        [
            b"\x00" * (16 * SECTOR),
            bytes(pvd),
            bytes(vdst),
            l_path,
            m_path,
            root_dir,
            pad_sector(system_cnf),
            pad_sector(elf_bytes),
            b"\x00" * (16 * SECTOR),
        ]
    )


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Inject a Banjo-Kazooie (US v1.0) N64 ROM into banjo-stub.elf."
    )
    ap.add_argument("--stub", required=True, help="Path to banjo-stub.elf or banjo-stub.elf.gz")
    ap.add_argument("--rom", required=True, help="Path to your Banjo-Kazooie (USA) .z64/.v64/.n64 ROM")
    ap.add_argument("--out", default="banjo.elf", help="Output PS2 ELF path (default: banjo.elf)")
    ap.add_argument("--iso", default=None, help="Optional output bootable PS2 ISO path")
    ap.add_argument(
        "--allow-unverified",
        action="store_true",
        help="Allow ROMs whose SHA-1 does not match retail US v1.0",
    )
    args = ap.parse_args()

    stub_path = Path(args.stub)
    rom_path = Path(args.rom)

    stub_raw = stub_path.read_bytes()
    if stub_raw[:2] == b"\x1f\x8b":
        print(f"Decompressing {stub_path.name}...")
        stub_raw = gzip.decompress(stub_raw)

    rom_raw = rom_path.read_bytes()
    rom_z64, fmt = normalize_n64_rom(rom_raw)
    print(f"ROM format: {fmt} ({len(rom_z64):,} bytes)")

    sha1 = hashlib.sha1(rom_z64).hexdigest()
    print(f"ROM SHA-1 : {sha1}")
    if sha1 != EXPECTED_SHA1:
        msg = f"SHA-1 mismatch! Expected US v1.0 ({EXPECTED_SHA1}), got {sha1}."
        if not args.allow_unverified:
            print(f"ERROR: {msg}", file=sys.stderr)
            print("Pass --allow-unverified to bypass this check.", file=sys.stderr)
            return 1
        print(f"WARNING: {msg} Continuing due to --allow-unverified.")
    else:
        print("SHA-1 verified: Banjo-Kazooie (USA) v1.0")

    if len(rom_z64) < ROM_TRIM_SIZE:
        print(f"ERROR: ROM is smaller than required 0x{ROM_TRIM_SIZE:X} bytes.", file=sys.stderr)
        return 1

    bkrom_off, bkrom_size = find_bkrom_section(stub_raw)
    if bkrom_size != ROM_TRIM_SIZE:
        print(
            f"ERROR: Unexpected .bkrom size 0x{bkrom_size:X} (expected 0x{ROM_TRIM_SIZE:X}).",
            file=sys.stderr,
        )
        return 1

    sentinel = stub_raw[bkrom_off : bkrom_off + len(STUB_MAGIC)]
    if sentinel != STUB_MAGIC:
        print(
            f"ERROR: .bkrom sentinel mismatch ({sentinel!r}); is this a valid banjo-stub.elf?",
            file=sys.stderr,
        )
        return 1

    out_elf = bytearray(stub_raw)
    out_elf[bkrom_off : bkrom_off + ROM_TRIM_SIZE] = rom_z64[:ROM_TRIM_SIZE]
    out_elf_bytes = bytes(out_elf)

    out_path = Path(args.out)
    out_path.write_bytes(out_elf_bytes)
    print(f"Wrote {out_path} ({len(out_elf_bytes):,} bytes)")

    if args.iso:
        iso_bytes = build_ps2_iso(out_elf_bytes)
        iso_path = Path(args.iso)
        iso_path.write_bytes(iso_bytes)
        print(f"Wrote {iso_path} ({len(iso_bytes):,} bytes, GameID {GAME_ID})")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
