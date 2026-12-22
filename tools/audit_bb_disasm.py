#!/usr/bin/env python3
"""M0 static disassembly auditor for Battle Brothers DRM-free GOG PE32 binaries.

Uses `llvm-objdump-18` (or `llvm-objdump`) to extract:
  1. Complete x87 FPU, SSE/SSE2+, and integer instruction mnemonic histograms across
     BattleBrothers.exe, msvcp140.dll, and vcruntime140.dll.
  2. Call sites targeting `irrKlang.dll` (`createIrrKlangDevice`) and `CoherentUIGT.dll`
     IAT slots, including nearby virtual-call offsets (`call dword ptr [reg + 0xNN]`).
  3. Call sites targeting `wglGetProcAddress` with resolved string literals from `.rdata`.
"""

import argparse
import collections
import json
import os
import re
import shutil
import struct
import subprocess
import sys

X87_PREFIXES = (
    "fld", "fst", "fadd", "fsub", "fmul", "fdiv", "fcom", "fucom", "ficom",
    "fiadd", "fisub", "fimul", "fidiv", "fild", "fist", "fxch", "fchs", "fabs",
    "ftst", "fxam", "fsqrt", "fsin", "fcos", "fsincos", "fptan", "fpatan",
    "f2xm1", "fyl2x", "fscale", "fprem", "frndint", "fnstcw", "fstcw", "fldcw",
    "fnstsw", "fstsw", "fninit", "finit", "fnclex", "fclex", "fwait", "wait",
    "ffree", "fcmov", "fnop", "fdecstp", "fincstp", "fndisi", "fnstenv", "fldenv",
)

SSE_PREFIXES = (
    "movs", "mova", "movu", "movd", "movq", "movh", "movl", "movnt",
    "adds", "addp", "subs", "subp", "muls", "mulp", "divs", "divp",
    "sqrts", "sqrtp", "mins", "minp", "maxs", "maxp", "comis", "ucomis",
    "cmps", "cmpp", "cvt", "cvtt", "andp", "andnp", "orp", "xorp",
    "shuf", "unpck", "padd", "psub", "pmul", "pand", "por", "pxor",
    "pcmpeq", "pcmpgt", "psll", "psrl", "psra", "pshuf", "punpck", "pack",
    "pmov", "pextr", "pinsr", "pmin", "pmax", "pavg", "psad", "pabs",
    "ldmxcsr", "stmxcsr", "lfence", "mfence", "sfence", "prefetch", "round",
    "blend", "dpps", "dppd", "extractps", "insertps", "rcp", "rsqrt",
    "hadd", "hsub", "addsub", "lddqu", "maskmovdqu", "movmsk",
)


def parse_iat_map(pe_path: str):
    data = open(pe_path, "rb").read()
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    _, nsec, _, _, _, opt_sz, _ = struct.unpack_from("<HHIIIHH", data, pe_off + 4)
    opt_off = pe_off + 24
    image_base = struct.unpack_from("<I", data, opt_off + 28)[0]
    size_of_headers = struct.unpack_from("<I", data, opt_off + 60)[0]
    imp_rva, imp_sz = struct.unpack_from("<II", data, opt_off + 96 + 8)
    sec_off = opt_off + opt_sz
    secs = []
    for i in range(nsec):
        name = data[sec_off + i * 40 : sec_off + i * 40 + 8].split(b"\0", 1)[0].decode("latin1")
        vsz, vrva, rsz, rptr = struct.unpack_from("<IIII", data, sec_off + i * 40 + 8)
        secs.append((name, vrva, vsz, rptr, rsz))

    def rva2off(rva):
        if rva < size_of_headers:
            return rva
        for _, vrva, vsz, rptr, rsz in secs:
            if vrva <= rva < vrva + max(vsz, rsz) and (rva - vrva) < rsz:
                return rptr + (rva - vrva)
        return None

    def va2cstr(va):
        if va < image_base:
            return None
        off = rva2off(va - image_base)
        if off is None or off >= len(data):
            return None
        end = data.find(b"\0", off, min(len(data), off + 256))
        if end < 0:
            return None
        raw = data[off:end]
        if raw and all(32 <= b < 127 for b in raw):
            return raw.decode("ascii")
        return None

    iat_by_va = {}
    if imp_rva:
        off = rva2off(imp_rva)
        while off is not None:
            ilt, _, _, name_rva, iat = struct.unpack_from("<IIIII", data, off)
            off += 20
            if not (ilt or name_rva or iat):
                break
            dll = va2cstr(image_base + name_rva) or "<unknown>"
            toff = rva2off(ilt if ilt else iat)
            idx = 0
            while toff is not None:
                val = struct.unpack_from("<I", data, toff)[0]
                toff += 4
                if val == 0:
                    break
                slot_va = image_base + iat + idx * 4
                idx += 1
                if val & 0x80000000:
                    fname = f"Ordinal#{val & 0xFFFF}"
                else:
                    fname = va2cstr(image_base + val + 2) or "<invalid>"
                iat_by_va[slot_va] = (dll, fname)
    return image_base, iat_by_va, va2cstr


def find_objdump() -> str:
    for cand in ("llvm-objdump-18", "llvm-objdump", "objdump"):
        p = shutil.which(cand)
        if p:
            return p
    raise RuntimeError("No llvm-objdump-18 / llvm-objdump / objdump found in PATH")


INSN_RE = re.compile(r"^\s*([0-9a-fA-F]+):\s+(?:[0-9a-fA-F]{2}\s+)+\s*([a-zA-Z0-9_]+)(?:\s+(.*))?$")
IAT_MEM_RE = re.compile(r"dword ptr \[0x([0-9a-fA-F]+)\]")
PUSH_IMM_RE = re.compile(r"^0x([0-9a-fA-F]+)$")
VCALL_RE = re.compile(r"dword ptr \[([a-z0-9]+)(?:\s*\+\s*0x([0-9a-fA-F]+))?\]")


def analyze_binary(pe_path: str, objdump_bin: str, track_sites: bool = False) -> dict:
    _, iat_by_va, va2cstr = parse_iat_map(pe_path)
    cmd = [objdump_bin, "-d", "--x86-asm-syntax=intel", pe_path]
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)

    total_insns = 0
    x87_counts = collections.Counter()
    sse_counts = collections.Counter()
    other_counts = collections.Counter()
    prefixes_seen = collections.Counter()

    # Rolling window of recent instructions for site context
    window = collections.deque(maxlen=10)
    pending_after = []  # list of [remaining_count, record_dict]
    irrklang_sites = []
    coherent_sites = []
    wgl_proc_strings = set()

    for line in proc.stdout:
        m = INSN_RE.match(line)
        if not m:
            continue
        va = int(m.group(1), 16)
        mnem = m.group(2).lower()
        ops = (m.group(3) or "").strip()

        # Strip instruction prefix tokens emitted by llvm-objdump (rep, lock, etc.)
        if mnem in ("rep", "repe", "repz", "repne", "repnz", "lock", "data16", "addr16", "cs", "ds", "es", "fs", "gs", "ss"):
            prefixes_seen[mnem] += 1
            parts = ops.split(None, 1)
            if parts:
                mnem = parts[0].lower()
                ops = parts[1] if len(parts) > 1 else ""

        total_insns += 1
        if mnem.startswith(X87_PREFIXES) and mnem not in ("movs", "movsb", "movsw", "movsd", "movsq"):
            x87_counts[mnem] += 1
        elif mnem.startswith(SSE_PREFIXES) and mnem not in ("movsb", "movsw", "movsd", "movsq", "movsx", "movsxd", "movzx", "or", "and", "xor"):
            sse_counts[mnem] += 1
        else:
            other_counts[mnem] += 1

        if track_sites:
            for item in pending_after:
                item[1]["after"].append(f"0x{va:08x}: {mnem} {ops}".strip())
                item[0] -= 1
            pending_after = [item for item in pending_after if item[0] > 0]

            if mnem in ("call", "jmp"):
                mm = IAT_MEM_RE.search(ops)
                if mm:
                    slot = int(mm.group(1), 16)
                    if slot in iat_by_va:
                        dll, fn = iat_by_va[slot]
                        dll_l = dll.lower()
                        if dll_l == "irrklang.dll":
                            rec = {
                                "va": f"0x{va:08x}",
                                "target": f"{dll}!{fn}",
                                "before": list(window)[-6:],
                                "after": [],
                            }
                            irrklang_sites.append(rec)
                            pending_after.append([16, rec])
                        elif dll_l == "coherentuigt.dll":
                            rec = {
                                "va": f"0x{va:08x}",
                                "target": f"{dll}!{fn}",
                                "before": list(window)[-4:],
                                "after": [],
                            }
                            coherent_sites.append(rec)
                            pending_after.append([14, rec])
                        elif dll_l == "opengl32.dll" and fn == "wglGetProcAddress":
                            for prev in reversed(window):
                                if " push " in prev:
                                    arg = prev.split(" push ", 1)[1].strip()
                                    pm = PUSH_IMM_RE.match(arg)
                                    if pm:
                                        s = va2cstr(int(pm.group(1), 16))
                                        if s:
                                            wgl_proc_strings.add(s)
                                    break
            window.append(f"0x{va:08x}: {mnem} {ops}".strip())

    proc.wait()
    if proc.returncode != 0:
        err = proc.stderr.read()
        raise RuntimeError(f"objdump failed ({proc.returncode}): {err}")

    return {
        "file": os.path.basename(pe_path),
        "total_insns": total_insns,
        "unique_mnemonics": len(x87_counts) + len(sse_counts) + len(other_counts),
        "x87_total": sum(x87_counts.values()),
        "x87_unique": len(x87_counts),
        "x87_histogram": dict(x87_counts.most_common()),
        "sse_total": sum(sse_counts.values()),
        "sse_unique": len(sse_counts),
        "sse_top50": dict(sse_counts.most_common(50)),
        "other_top50": dict(other_counts.most_common(50)),
        "prefixes": dict(prefixes_seen),
        "irrklang_sites": irrklang_sites,
        "coherent_site_count": len(coherent_sites),
        "coherent_init_sites": [s for s in coherent_sites if "InitializeUIGTSystem" in s["target"]],
        "wgl_get_proc_address_names": sorted(wgl_proc_strings),
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="OpenBros M0 static disassembly auditor")
    ap.add_argument("win32_dir", help="Path to Battle Brothers win32/ directory")
    ap.add_argument("--json", dest="json_out", help="Output JSON report path")
    args = ap.parse_args()

    objdump_bin = find_objdump()
    results = {}
    for name, track in (
        ("BattleBrothers.exe", True),
        ("msvcp140.dll", False),
        ("vcruntime140.dll", False),
    ):
        p = os.path.join(args.win32_dir, name)
        if not os.path.isfile(p):
            print(f"WARN: missing {p}", file=sys.stderr)
            continue
        res = analyze_binary(p, objdump_bin, track_sites=track)
        results[name] = res
        print(
            f"{name}: {res['total_insns']} insns | unique={res['unique_mnemonics']} | "
            f"x87={res['x87_total']} ({res['x87_unique']} ops) | "
            f"sse={res['sse_total']} ({res['sse_unique']} ops)"
        )
        if res["x87_histogram"]:
            top_x87 = list(res["x87_histogram"].items())[:20]
            print("  x87 top:", ", ".join(f"{k}:{v}" for k, v in top_x87))
        if track:
            print(f"  wglGetProcAddress resolved names: {len(res['wgl_get_proc_address_names'])}")
            print("   ", ", ".join(res["wgl_get_proc_address_names"][:35]))
            print(f"  irrKlang sites: {len(res['irrklang_sites'])} | Coherent sites: {res['coherent_site_count']}")
            for s in res["irrklang_sites"]:
                print(f"  [irrKlang @ {s['va']}]")
                for ln in s["after"][:12]:
                    print("   ", ln)
            for s in res["coherent_init_sites"]:
                print(f"  [Coherent Init @ {s['va']}]")
                for ln in s["after"][:12]:
                    print("   ", ln)

    if args.json_out:
        with open(args.json_out, "w", encoding="utf-8") as f:
            json.dump(results, f, indent=2)
        print(f"Wrote {args.json_out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
