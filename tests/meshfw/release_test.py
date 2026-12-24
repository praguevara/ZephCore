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


def build(images, version):
    """An image as the option makes it: with the tag"""
    data = (Path(images) / f"{version}.bin").read_bytes()
    word = int.from_bytes(bytes(map(int, version.split("."))), "big") << 8
    return data + release.TAG.pack(release.TAG_MAGIC, BASE, len(data) + release.TAG.size, word, b"zephcore/test/repeater")


def run(*args):
    return subprocess.run([sys.executable, TOOLS / "release.py", *args], capture_output=True, text=True)


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "old.bin").write_bytes(build(sys.argv[1], "1.19.0"))
    (tmp / "new.uf2").write_bytes(mkseed.uf2(build(sys.argv[1], "1.19.1"), BASE))
    p = run(tmp / "old.bin", tmp / "new.uf2", "--out", tmp, "--test-key", "1")
    if p.returncode or "identical" not in p.stdout or not list(tmp.glob("*-1.19.0-1.19.1-TEST.mfw")):
        sys.exit(p.stderr or p.stdout)
    p = run(tmp / "old.bin", tmp / "new.uf2", "--out", tmp)
    package = meshfw.Package(next(tmp.glob("*-1.19.0-1.19.1.mfw")).read_bytes())
    if package.signer or package.version != "1.19.1":
        sys.exit("release.py: the package should be unsigned")
    p = run(tmp / "new.uf2", tmp / "old.bin", "--out", tmp, "--test-key", "1")
    if "is not newer than" not in p.stderr:
        sys.exit("release.py made a package that goes back")
print("PASS release.py: package of two nRF52840 builds")
