#!/usr/bin/env python3
"""M0 asset, shader, Coherent UI, DLC, and mod archive auditor for Battle Brothers `data/`."""

import argparse
import collections
import io
import os
import re
import zipfile


def audit_zip_archive(z: zipfile.ZipFile, name: str) -> dict:
    names = z.namelist()
    exts = collections.Counter(os.path.splitext(n)[1].lower() for n in names)
    shaders = sorted(n for n in names if n.startswith("shaders/") and not n.endswith("/"))
    dds = [n for n in names if n.lower().endswith(".dds")]
    engine_calls = []
    for n in sorted(names):
        if n.startswith("ui/") and n.endswith(".js") and n != "ui/coherent.js":
            txt = z.read(n).decode("utf-8", errors="replace")
            for idx, line in enumerate(txt.splitlines(), 1):
                if re.search(r"\bengine\.(call|on|trigger)\s*\(", line):
                    engine_calls.append(f"{n}:{idx}: {line.strip()}")
    return {
        "archive": name,
        "entry_count": len(names),
        "extensions": dict(exts.most_common(12)),
        "shader_count": len(shaders),
        "shaders": shaders,
        "dds_count": len(dds),
        "engine_bridge_lines": engine_calls,
    }


def self_test() -> int:
    mem = io.BytesIO()
    with zipfile.ZipFile(mem, "w") as z:
        z.writestr("shaders/sprite.vs", "attribute int a_texture0;\nvoid main(){}\n")
        z.writestr("ui/screens.js", 'engine.call("registerScreen", _name);\nengine.on("setUIScale", fn);\n')
        z.writestr("gfx/test.png", b"\x89PNG")
    mem.seek(0)
    with zipfile.ZipFile(mem, "r") as z:
        res = audit_zip_archive(z, "synthetic_data.dat")
    assert res["shader_count"] == 1
    assert res["dds_count"] == 0
    assert len(res["engine_bridge_lines"]) == 2
    print("audit_bb_data.py: self-test PASSED")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="OpenBros M0 Battle Brothers data/ auditor")
    ap.add_argument("data_dir", nargs="?", help="Path to Battle Brothers data/ directory")
    ap.add_argument("--self-test", action="store_true", help="Run built-in unit self-test")
    args = ap.parse_args()

    if args.self_test:
        return self_test()
    if not args.data_dir:
        ap.error("data_dir is required unless --self-test is passed")

    for fn in sorted(os.listdir(args.data_dir)):
        path = os.path.join(args.data_dir, fn)
        if not os.path.isfile(path) or not fn.lower().endswith((".dat", ".zip")):
            continue
        with zipfile.ZipFile(path, "r") as z:
            res = audit_zip_archive(z, fn)
        print(
            f"{fn}: {res['entry_count']} entries | shaders={res['shader_count']} | "
            f"dds={res['dds_count']} | ui_bridge_hooks={len(res['engine_bridge_lines'])}"
        )
        if res["engine_bridge_lines"]:
            for line in res["engine_bridge_lines"]:
                print(f"  {line}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
