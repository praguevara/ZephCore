#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""release_test.py <images>: tools/meshfw/release.py makes a package from two nRF52840 builds, given as .bin and as UF2.

The test images come from before the option: they get the tag that a real build carries. Needs what release.py needs.
"""

from pathlib import Path
import struct
import subprocess
import sys
import tempfile

TOOLS = Path(__file__).resolve().parents[2] / "zephcore" / "tools" / "meshfw"
sys.path.insert(0, str(TOOLS))
import meshfw
import mkseed
import release

BASE = 0x27000


def build(images, version, room=0, store=0):
    """An image as the option makes it: with the tag"""
    data = (Path(images) / f"{version}.bin").read_bytes()
    word = int.from_bytes(bytes(map(int, version.split("."))), "big") << 8
    return data + release.TAG.pack(release.TAG_MAGIC, BASE, len(data) + release.TAG.size, word, room, store, 3, b"zephcore/test/repeater")


def run(*args):
    return subprocess.run([sys.executable, TOOLS / "release.py", *args], capture_output=True, text=True)


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "old.bin").write_bytes(build(sys.argv[1], "1.19.0"))
    (tmp / "new.uf2").write_bytes(mkseed.uf2(build(sys.argv[1], "1.19.1"), BASE))
    p = run(tmp / "old.bin", tmp / "new.uf2", "--out", tmp)
    if p.returncode or "identical" not in p.stdout or not list(tmp.glob("*-1.19.0-1.19.1.mfw")):
        sys.exit(p.stderr or p.stdout)
    package = meshfw.Package(next(tmp.glob("*-1.19.0-1.19.1.mfw")).read_bytes())
    if package.version != "1.19.1" or package.manifest[57] != 3 or package.fingerprint not in p.stdout:
        sys.exit("release.py: wrong version, settings number or fingerprint")
    p = run(tmp / "new.uf2", tmp / "old.bin", "--out", tmp)
    if "is not newer than" not in p.stderr:
        sys.exit("release.py made a package that goes back")
    (tmp / "ext.bin").write_bytes(build(sys.argv[1], "1.19.1", 652 * 1024, 40))
    p = run(tmp / "old.bin", tmp / "ext.bin", "--out", tmp)
    if "flash layout" not in p.stderr:
        sys.exit("release.py made a package between two flash layouts")
print("PASS release.py: package of two nRF52840 builds")
