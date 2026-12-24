#!/usr/bin/env python3
"""Checks the syntax of the scripts that OpenBros puts into the game's pages, which Kotlin sees only as text.

  python3 tools/check_page_scripts.py        needs Node.js
"""
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

SOURCES = Path(__file__).resolve().parent.parent / 'android/recomp/src/main/java/org/openbros/recomp'


def main() -> int:
    node = shutil.which('node')
    if node is None:
        print('Node.js is missing', file=sys.stderr)
        return 1
    found = failed = 0
    for source in sorted(SOURCES.glob('*.kt')):
        text = source.read_text(encoding='utf-8')
        for name, script in re.findall(r'const val (\w*JS) = """(.*?)"""', text, re.S):
            found += 1
            with tempfile.TemporaryDirectory() as folder:
                path = Path(folder) / f'{name}.js'
                path.write_text(script, encoding='utf-8')
                result = subprocess.run([node, '--check', str(path)], capture_output=True, text=True)
            if result.returncode != 0:
                failed += 1
                print(f'{source.name} {name}:\n{result.stderr}', file=sys.stderr)
    print(f'{found} page scripts, {failed} with errors')
    return 0 if found >= 3 and failed == 0 else 1


if __name__ == '__main__':
    sys.exit(main())
