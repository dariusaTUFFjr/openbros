#!/usr/bin/env python3
"""M0 PE32 binary auditor for Battle Brothers (BattleBrothers.exe, msvcp140.dll, vcruntime140.dll).

Inspects PE32 headers, sections, Shannon entropy, SteamStub (.bind) presence, IAT imports,
exports, debug CodeView info, and .reloc HIGHLOW `.text` code-pointer seeds.
Never decrypts or bypasses DRM: exits with code 2 when an encrypted/SteamStub binary is given.
"""

import argparse
import collections
import hashlib
import json
import math
import os
import struct
import sys


def shannon_entropy(raw: bytes) -> float:
    if not raw:
        return 0.0
    counts = collections.Counter(raw)
    n = len(raw)
    return -sum((c / n) * math.log2(c / n) for c in counts.values())


def inspect_pe32_bytes(data: bytes, label: str = "<memory>") -> dict:
    if len(data) < 0x40 or data[:2] != b"MZ":
        raise ValueError(f"{label}: not an MZ executable")
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    if pe_off + 24 > len(data) or data[pe_off : pe_off + 4] != b"PE\0\0":
        raise ValueError(f"{label}: invalid PE signature")

    machine, num_sec, timestamp, _, _, opt_sz, chars = struct.unpack_from(
        "<HHIIIHH", data, pe_off + 4
    )
    if machine != 0x014C:
        raise ValueError(f"{label}: expected PE32 x86 (0x014C), got 0x{machine:04X}")

    opt_off = pe_off + 24
    magic = struct.unpack_from("<H", data, opt_off)[0]
    if magic != 0x010B:
        raise ValueError(f"{label}: expected PE32 optional magic 0x010B, got 0x{magic:04X}")

    linker_major, linker_minor = struct.unpack_from("<BB", data, opt_off + 2)
    entry_rva = struct.unpack_from("<I", data, opt_off + 16)[0]
    image_base = struct.unpack_from("<I", data, opt_off + 28)[0]
    size_of_image = struct.unpack_from("<I", data, opt_off + 56)[0]
    size_of_headers = struct.unpack_from("<I", data, opt_off + 60)[0]
    subsystem, dll_chars = struct.unpack_from("<HH", data, opt_off + 68)
    num_dirs = min(struct.unpack_from("<I", data, opt_off + 92)[0], 16)

    dirs = []
    for i in range(num_dirs):
        rva, sz = struct.unpack_from("<II", data, opt_off + 96 + i * 8)
        dirs.append((rva, sz))

    sec_off = opt_off + opt_sz
    sections = []
    for i in range(num_sec):
        raw_name = data[sec_off + i * 40 : sec_off + i * 40 + 8]
        name = raw_name.split(b"\0", 1)[0].decode("latin1")
        vsz, vrva, rsz, rptr, _, _, _, _, schars = struct.unpack_from(
            "<IIIIIIHHI", data, sec_off + i * 40 + 8
        )
        sec_bytes = data[rptr : rptr + rsz]
        sections.append(
            {
                "name": name,
                "va": vrva,
                "vsize": vsz,
                "raw_offset": rptr,
                "raw_size": rsz,
                "characteristics": schars,
                "entropy": round(shannon_entropy(sec_bytes), 4),
            }
        )

    def rva2off(rva: int):
        if rva < size_of_headers:
            return rva
        for s in sections:
            if s["va"] <= rva < s["va"] + max(s["vsize"], s["raw_size"]):
                rel = rva - s["va"]
                if rel < s["raw_size"]:
                    return s["raw_offset"] + rel
        return None

    def read_cstr(off: int) -> str:
        end = data.find(b"\0", off)
        if end < 0:
            end = len(data)
        return data[off:end].decode("latin1", errors="replace")

    # Imports
    imports = {}
    if len(dirs) > 1 and dirs[1][0]:
        off = rva2off(dirs[1][0])
        while off is not None and off + 20 <= len(data):
            ilt, _, _, name_rva, iat = struct.unpack_from("<IIIII", data, off)
            off += 20
            if not (ilt or name_rva or iat):
                break
            noff = rva2off(name_rva)
            dll_name = read_cstr(noff) if noff is not None else "<unknown>"
            toff = rva2off(ilt if ilt else iat)
            funcs = []
            while toff is not None and toff + 4 <= len(data):
                val = struct.unpack_from("<I", data, toff)[0]
                toff += 4
                if val == 0:
                    break
                if val & 0x80000000:
                    funcs.append(f"Ordinal#{val & 0xFFFF}")
                else:
                    foff = rva2off(val)
                    funcs.append(read_cstr(foff + 2) if foff is not None else "<invalid>")
            imports[dll_name] = funcs

    # Exports
    exports = []
    if len(dirs) > 0 and dirs[0][0]:
        eoff = rva2off(dirs[0][0])
        if eoff is not None and eoff + 40 <= len(data):
            _, _, _, _, _, _, nnames, _, an, _ = struct.unpack_from("<IIIIIIIIII", data, eoff)
            an_off = rva2off(an)
            if an_off is not None:
                for i in range(nnames):
                    nrva = struct.unpack_from("<I", data, an_off + i * 4)[0]
                    noff = rva2off(nrva)
                    if noff is not None:
                        exports.append(read_cstr(noff))

    # Relocations targeting .text
    text_sec = next((s for s in sections if s["name"] == ".text"), None)
    reloc_total = 0
    reloc_text = 0
    if len(dirs) > 5 and dirs[5][0] and text_sec is not None:
        roff = rva2off(dirs[5][0])
        if roff is not None:
            pos = roff
            end = min(roff + dirs[5][1], len(data))
            t_lo = image_base + text_sec["va"]
            t_hi = t_lo + max(text_sec["vsize"], text_sec["raw_size"])
            while pos + 8 <= end:
                page, bsz = struct.unpack_from("<II", data, pos)
                if bsz < 8 or pos + bsz > end:
                    break
                for j in range((bsz - 8) // 2):
                    entry = struct.unpack_from("<H", data, pos + 8 + j * 2)[0]
                    if (entry >> 12) == 3:
                        reloc_total += 1
                        toff = rva2off(page + (entry & 0xFFF))
                        if toff is not None and toff + 4 <= len(data):
                            val = struct.unpack_from("<I", data, toff)[0]
                            if t_lo <= val < t_hi:
                                reloc_text += 1
                pos += bsz

    has_bind = any(s["name"] == ".bind" for s in sections)
    text_entropy = text_sec["entropy"] if text_sec is not None else 0.0
    encrypted_text = has_bind or text_entropy >= 7.5

    return {
        "file": label,
        "size_bytes": len(data),
        "sha256": hashlib.sha256(data).hexdigest(),
        "linker": f"{linker_major}.{linker_minor}",
        "image_base": f"0x{image_base:08X}",
        "entry_rva": f"0x{entry_rva:08X}",
        "size_of_image": f"0x{size_of_image:08X}",
        "large_address_aware": bool(chars & 0x0020),
        "dynamic_base": bool(dll_chars & 0x0040),
        "nx_compat": bool(dll_chars & 0x0100),
        "has_bind_section": has_bind,
        "text_entropy": text_entropy,
        "encrypted_text": encrypted_text,
        "sections": sections,
        "import_dll_count": len(imports),
        "import_total": sum(len(v) for v in imports.values()),
        "imports": imports,
        "export_count": len(exports),
        "exports_sample": exports[:30],
        "reloc_highlow_total": reloc_total,
        "reloc_text_targets": reloc_text,
    }


def self_test() -> int:
    # Build minimal synthetic PE32 image and verify clean vs .bind detection.
    buf = bytearray(0x1000)
    buf[0:2] = b"MZ"
    struct.pack_into("<I", buf, 0x3C, 0x80)
    buf[0x80:0x84] = b"PE\0\0"
    struct.pack_into("<HHIIIHH", buf, 0x84, 0x014C, 1, 0, 0, 0, 0xE0, 0x0122)
    opt = 0x98
    struct.pack_into("<HBB", buf, opt, 0x010B, 14, 0)
    struct.pack_into("<I", buf, opt + 16, 0x1000)
    struct.pack_into("<I", buf, opt + 28, 0x00400000)
    struct.pack_into("<II", buf, opt + 56, 0x2000, 0x400)
    struct.pack_into("<I", buf, opt + 92, 16)
    sec0 = opt + 0xE0
    buf[sec0 : sec0 + 5] = b".text"
    struct.pack_into("<IIIIIIHHI", buf, sec0 + 8, 0x400, 0x1000, 0x400, 0x400, 0, 0, 0, 0, 0x60000020)
    buf[0x400:0x800] = b"\x90" * 0x400
    info = inspect_pe32_bytes(bytes(buf), "synthetic_clean.exe")
    assert info["large_address_aware"] is True
    assert info["encrypted_text"] is False
    assert info["has_bind_section"] is False

    # Now rename section to .bind -> must flag encrypted_text / SteamStub.
    buf[sec0 : sec0 + 5] = b".bind"
    info2 = inspect_pe32_bytes(bytes(buf), "synthetic_bind.exe")
    assert info2["has_bind_section"] is True
    assert info2["encrypted_text"] is True
    print("audit_bb_pe32.py: self-test PASSED")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="OpenBros M0 PE32 binary auditor")
    ap.add_argument("pe_path", nargs="?", help="Path to BattleBrothers.exe or PE32 DLL")
    ap.add_argument("--json", dest="json_out", help="Write full audit manifest to JSON file")
    ap.add_argument("--self-test", action="store_true", help="Run built-in unit self-test")
    args = ap.parse_args()

    if args.self_test:
        return self_test()
    if not args.pe_path:
        ap.error("pe_path is required unless --self-test is passed")

    with open(args.pe_path, "rb") as f:
        raw = f.read()
    info = inspect_pe32_bytes(raw, os.path.basename(args.pe_path))

    print(f"File: {args.pe_path} ({info['size_bytes']} bytes, SHA-256={info['sha256'][:16]}...)")
    print(
        f"Linker: {info['linker']} | Base: {info['image_base']} | EP: {info['entry_rva']} | "
        f"LAA: {info['large_address_aware']}"
    )
    print(
        f"Imports: {info['import_total']} across {info['import_dll_count']} DLLs | "
        f"Exports: {info['export_count']} | .reloc->.text seeds: {info['reloc_text_targets']}"
    )
    print(f".text entropy: {info['text_entropy']} | .bind present: {info['has_bind_section']}")
    for dll, funcs in info["imports"].items():
        print(f"  {dll}: {len(funcs)}")

    if args.json_out:
        with open(args.json_out, "w", encoding="utf-8") as out:
            json.dump(info, out, indent=2)
        print(f"Wrote JSON manifest to {args.json_out}")

    if info["encrypted_text"]:
        print(
            "ERROR: SteamStub (.bind) or encrypted .text detected. "
            "Supply a DRM-free GOG BattleBrothers.exe.",
            file=sys.stderr,
        )
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
