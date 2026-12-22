#!/usr/bin/env python3
"""Offline Android simpleperf -> translated ARM64 guest VA symbolizer for OpenBros.

Maps anonymous or cached `.so` translated-code samples in `simpleperf report` text output
through `translated_syms.map` (emitted next to `bb_report.txt`) back to Battle Brothers 32-bit
guest VAs (`BattleBrothers.exe`, `msvcp140.dll`, `vcruntime140.dll`).

Usage:
  python3 tools/symbolize_perf.py --text simpleperf_report.txt --symmap translated_syms.map [--top 30]
  python3 tools/symbolize_perf.py --self-test
"""

from __future__ import annotations

import argparse
import bisect
import os
import re
import sys
import tempfile
from collections import Counter
from dataclasses import dataclass
from typing import Dict, List, Optional, Tuple


@dataclass(frozen=True)
class FnRange:
    addr: int
    end: int
    va: int
    image: str
    batch: str
    symbol: str


class SymMap:
    def __init__(self, fns: List[FnRange]) -> None:
        self.fns = sorted(fns, key=lambda f: f.addr)
        self.starts = [f.addr for f in self.fns]

    @classmethod
    def load(cls, path: str) -> "SymMap":
        fns: List[FnRange] = []
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            for line in f:
                s = line.strip()
                if not s or s.startswith("#"):
                    continue
                if s.startswith("FN "):
                    parts = s.split(None, 6)
                    if len(parts) >= 6:
                        addr = int(parts[1], 16)
                        size = int(parts[2], 16)
                        va = int(parts[3], 16)
                        image = parts[4]
                        batch = parts[5]
                        sym = parts[6] if len(parts) >= 7 else f"sub_{va:08x}"
                        if addr != 0 and size > 0:
                            fns.append(FnRange(addr, addr + size, va, image, batch, sym))
        return cls(fns)

    def lookup(self, pc: int) -> Optional[FnRange]:
        if not self.fns:
            return None
        i = bisect.bisect_right(self.starts, pc) - 1
        if i >= 0:
            fn = self.fns[i]
            if fn.addr <= pc < fn.end:
                return fn
        return None


_HEX_PC_RE = re.compile(r"0x([0-9a-fA-F]{6,16})")
_PCT_RE = re.compile(r"^\s*([0-9]+(?:\.[0-9]+)?)%")


def symbolize_report_text(report_text: str, symmap: SymMap) -> List[Tuple[float, str, str]]:
    """Aggregates percentage weights by resolved guest symbol."""
    totals: Dict[Tuple[str, str], float] = {}
    for line in report_text.splitlines():
        m_pct = _PCT_RE.match(line)
        if not m_pct:
            continue
        pct = float(m_pct.group(1))
        m_pc = _HEX_PC_RE.search(line)
        if not m_pc:
            continue
        pc = int(m_pc.group(1), 16)
        fn = symmap.lookup(pc)
        if fn is not None:
            key = (f"{fn.image}!0x{fn.va:08x}", f"{fn.symbol} [{fn.batch}]")
        else:
            key = (f"0x{pc:x}", "<unmapped>")
        totals[key] = totals.get(key, 0.0) + pct
    ranked = sorted(totals.items(), key=lambda kv: kv[1], reverse=True)
    return [(pct, k[0], k[1]) for k, pct in ranked]


def run_self_test() -> int:
    with tempfile.TemporaryDirectory() as td:
        sym_path = os.path.join(td, "translated_syms.map")
        with open(sym_path, "w", encoding="utf-8") as f:
            f.write("# OpenBros translated symbol map\n")
            f.write("FN 70001000 200 00412340 bb_exe bb_exe_hot_0 render_tactical_grid\n")
            f.write("FN 70002000 180 0050a100 bb_exe bb_exe_w0 sq_vm_execute\n")
        smap = SymMap.load(sym_path)
        assert smap.lookup(0x70001040) is not None
        assert smap.lookup(0x70001040).symbol == "render_tactical_grid"
        assert smap.lookup(0x70009999) is None

        sample_report = (
            "18.50%  openbros  [unknown]  [.] 0x70001040\n"
            "12.25%  openbros  [unknown]  [.] 0x70001080\n"
            " 9.00%  openbros  [unknown]  [.] 0x70002010\n"
        )
        rows = symbolize_report_text(sample_report, smap)
        assert len(rows) == 2
        assert abs(rows[0][0] - 30.75) < 1e-6
        assert rows[0][1] == "bb_exe!0x00412340"
        assert rows[1][1] == "bb_exe!0x0050a100"
    print("symbolize_perf.py: self-test PASSED")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="OpenBros offline simpleperf symbolizer")
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--text", help="Path to simpleperf report text file")
    ap.add_argument("--symmap", help="Path to translated_syms.map")
    ap.add_argument("--top", type=int, default=30)
    args = ap.parse_args()

    if args.self_test:
        return run_self_test()
    if not args.text or not args.symmap:
        ap.error("--text and --symmap are required unless --self-test is passed")
    smap = SymMap.load(args.symmap)
    with open(args.text, "r", encoding="utf-8", errors="replace") as f:
        rows = symbolize_report_text(f.read(), smap)
    for pct, addr, sym in rows[: args.top]:
        print(f"{pct:6.2f}%  {addr:<22}  {sym}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
