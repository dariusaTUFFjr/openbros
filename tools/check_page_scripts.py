#!/usr/bin/env python3
"""Checks the syntax of the scripts that OpenBros puts into the game's pages, which Kotlin sees only as text, and OpenBreditor's.

  python3 tools/check_page_scripts.py        needs Node.js
"""
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCES = ROOT / 'android/recomp/src/main/java/org/openbros/recomp'
EDITOR = ROOT / 'android/app/src/main/assets/openbreditor/openbreditor.js'


def main() -> int:
    node = shutil.which('node')
    if node is None:
        print('Node.js is missing', file=sys.stderr)
        return 1
    scripts = [(EDITOR.name, EDITOR.read_text(encoding='utf-8'))]
    for source in sorted(SOURCES.glob('*.kt')):
        text = source.read_text(encoding='utf-8')
        for name, script in re.findall(r'const val (\w*JS) = """(.*?)"""', text, re.S):
            scripts.append((f'{source.name} {name}', script))
    failed = 0
    for name, script in scripts:
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / 'script.js'
            path.write_text(script, encoding='utf-8')
            result = subprocess.run([node, '--check', str(path)], capture_output=True, text=True)
        if result.returncode != 0:
            failed += 1
            print(f'{name}:\n{result.stderr}', file=sys.stderr)
    print(f'{len(scripts)} page scripts, {failed} with errors')
    return 0 if len(scripts) >= 4 and failed == 0 else 1


if __name__ == '__main__':
    sys.exit(main())
