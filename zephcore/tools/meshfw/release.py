#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Makes a firmware package (docs/MESHFW.md) from two builds with updates over LoRa. The releases of this repository have them ready;
this is for own builds.

    release.py OLD NEW --out DIR

OLD is the build that runs on the nodes, NEW the one they should get. nRF52: zephyr.elf (best), zephyr.bin or zephcore-seed.uf2.
Boards with MCUboot: zephcore/zephyr/zephyr.signed.bin. Before the package is written it is taken apart again with the code that runs on the node: tags, patch, image.

Needs a C compiler, and the Python packages bsdiff4 and pyelftools.
"""

import argparse
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

import mdz
from meshfw import Package, version_text, version_word

HERE = Path(__file__).resolve().parent
CORE = HERE.parents[1] / "lib" / "meshfw"

PAGE = 4096
SLOT_B_PAGES = 81  # meshfw.overlay
CHUNK = 152  # ZOTA_CHUNK
PIECES_PER_PAGE = PAGE // CHUNK

MCUBOOT_MAGIC = struct.pack("<I", 0x96F3B83D)
MAX_PIECES = 1536  # MAXP in meshfw_priv.h
ESP_LOAD_MAGIC = struct.pack("<I", 0xACE637D3)  # the table that tells MCUboot where an ESP32 image wants its parts

TAG_MAGIC = b"meshfw-image-v2\0"
TAG = struct.Struct("<16s6I52s")  # struct meshfw_image_tag


def store_pages(image_pages):
    """meshfw_store_pages() in adapters/meshfw/meshfw_layout.h"""
    rest = max(SLOT_B_PAGES - 1 - image_pages, 0)
    return rest - rest // 4


def pages(n):
    return -(-n // PAGE)


class Build:
    """One OTA build: exact image bytes, layout for the encoder, and what the image says about itself."""

    def __init__(self, path):
        self.path = path
        data = Path(path).read_bytes()
        self.mcuboot = data[:4] == MCUBOOT_MAGIC
        if self.mcuboot:
            self._signed(data)
            return
        with tempfile.TemporaryDirectory() as tmp:
            if data[:4] == b"\x7fELF":
                src = path
            else:
                blob, base = self._flat(path, data)
                at = blob.find(TAG_MAGIC)
                if at < 0:
                    sys.exit(f"{path}: not an OTA build (no meshfw tag)")
                _, slot, length, *_ = TAG.unpack_from(blob, at)
                blob = blob[slot - base : slot - base + length] if base is not None else blob
                src = os.path.join(tmp, "image.uf2")
                Path(src).write_bytes(self._uf2(blob, slot))
            self.img = mdz.load(str(src))
        self.data = bytes(self.img.data)
        at = self.data.find(TAG_MAGIC)
        if at < 0:
            sys.exit(f"{path}: not an OTA build (no meshfw tag)")
        self.base, length = self._read_tag(at)
        if length < len(self.data) and not self.data[length:].strip(b"\xff"):
            self.data = self.data[:length]
            self.img.data = self.data
        if length != len(self.data) or self.base != self.img.base:
            sys.exit(
                f"{path}: {len(self.data)} bytes at {self.img.base:#x}, but the image says {length} at {self.base:#x}"
            )

    def _signed(self, data):
        """The file as MCUboot takes it is the image."""
        at = data.find(TAG_MAGIC)
        if at < 0:
            sys.exit(f"{self.path}: not an OTA build (no meshfw tag)")
        header, _, size = struct.unpack_from("<HHI", data, 8)
        end = header + size
        magic, tlv = struct.unpack_from("<HH", data, end) if end + 4 <= len(data) else (0, 0)
        if magic != 0x6907 or end + tlv != len(data):
            sys.exit(f"{self.path}: not a whole signed image; use zephyr.signed.bin")
        self.data = data
        self.base, _ = self._read_tag(at)
        self.img = self._arm_layout(header, end)

    def _arm_layout(self, header, end):
        """What the patch format needs to follow Thumb code and addresses; None for other chips"""
        sp, pc = struct.unpack_from("<2I", self.data, header)
        if sp >> 20 != 0x200 or not pc & 1 or not header <= pc - self.base < end:
            return None
        with tempfile.TemporaryDirectory() as tmp:  # finds the end of the code
            src = Path(tmp) / "image.uf2"
            src.write_bytes(self._uf2(self.data[header:end], self.base + header))
            code = mdz.load(str(src))
        return mdz.Image(
            self.data, header + code.text_start, header + code.text_end, self.base, code.ram, code.ram_len
        )

    def _read_tag(self, at):
        _, base, length, version, self.room, self.store, self.settings, product = TAG.unpack_from(self.data, at)
        self.product = product.split(b"\0")[0].decode()
        self.version = version_text(struct.pack("<I", version))
        self.version_word = version
        return base, length

    @staticmethod
    def _flat(path, data):
        """bytes and address of a UF2; a plain .bin has no address (None)"""
        if data[:4] != b"UF2\n":
            return data, None
        parts = {}
        for i in range(0, len(data), 512):
            w = struct.unpack_from("<8I", data, i)
            if not w[2] & 1:
                parts[w[3]] = data[i + 32 : i + 32 + w[4]]
        base = min(parts)
        out = bytearray(b"\xff" * (max(a + len(b) for a, b in parts.items()) - base))
        for a, b in parts.items():
            out[a - base : a - base + len(b)] = b
        return bytes(out), base

    @staticmethod
    def _uf2(blob, base):
        out = []
        for i in range(0, len(blob), 256):
            part = blob[i : i + 256]
            out.append(
                struct.pack(
                    "<8I", 0x0A324655, 0x9E5D5157, 0, base + i, len(part), i // 256, -(-len(blob) // 256), 0
                )
                + part.ljust(476, b"\0")
                + struct.pack("<I", 0x0AB16F30)
            )
        return b"".join(out)


def make_patch(old, new):
    if old.data[32:36] == new.data[32:36] == ESP_LOAD_MAGIC:
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            exe = compiled(tmp, "mdz2enc", "-lm")
            (t / "old").write_bytes(old.data)
            (t / "new").write_bytes(new.data)
            run(exe, t / "old", t / "new", t / "patch")
            return (t / "patch").read_bytes()
    if old.img:
        return mdz.make(old.img, new.img)[0]
    return mdz.make(*(mdz.Image(b.data, 0, 0, 0, 0x20000000, 0x40000) for b in (old, new)))[0]


def compiled(tmp, name, *more, core=CORE):
    """one of the C programs next to this file"""
    exe = os.path.join(tmp, name)
    cc = os.environ.get("CC", "cc")
    subprocess.run([cc, "-O2", "-o", exe, core.parents[1] / "tools" / "meshfw" / f"{name}.c", "-I", core, *more], check=True)
    return exe


def pkgtool(tmp, core=CORE):
    return compiled(tmp, "pkgtool", *(core / f"{n}.c" for n in ("zota", "zota_sha256", "mdz", "mdz2")), core=core)


def run(exe, *args):
    p = subprocess.run([exe, *map(str, args)], capture_output=True, text=True)
    if p.returncode:
        sys.exit(p.stderr.strip() or f"{Path(exe).name} {args[0]} failed")
    return p.stdout


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("old")
    p.add_argument("new")
    p.add_argument("--out", required=True, type=Path)
    p.add_argument("--floor", default="0.0.0", help="lowest version nodes accept once this one is confirmed")
    p.add_argument("--node-source", type=Path, help="checkout that OLD was built from: its own code has to accept the package too")
    a = p.parse_args()

    old, new = Build(a.old), Build(a.new)
    if old.product != new.product:
        sys.exit(f"two products: {old.product} and {new.product}")
    if old.mcuboot != new.mcuboot or old.base != new.base:
        sys.exit("the builds are linked at different addresses")
    if new.version_word <= old.version_word:
        sys.exit(f"{new.version} is not newer than {old.version}")
    if (old.room, old.store) != (new.room, new.store):
        sys.exit("the builds have a different flash layout: this step needs the cable")
    if old.room:
        room, stage = old.store, old.room // PAGE
    else:
        room = store_pages(pages(len(old.data)))
        stage = SLOT_B_PAGES - 1 - room
    if pages(len(new.data)) > stage:
        sys.exit(f"does not fit: the new image needs {pages(len(new.data))} pages, the node has {stage}")

    patch = make_patch(old, new)
    a.out.mkdir(parents=True, exist_ok=True)
    name = f"{new.product.replace('/', '-')}-{old.version}-{new.version}"

    with tempfile.TemporaryDirectory() as tmp:
        t = Path(tmp)
        exe = pkgtool(tmp)
        for f, data in (("old", old.data), ("new", new.data), ("patch", patch)):
            (t / f).write_bytes(data)
        run(exe, "make", new.product, t / "old", t / "new", t / "patch", new.version_word, version_word(a.floor), new.settings, t / "pkg")
        package = Package((t / "pkg").read_bytes())
        pieces = len(package.pieces)
        need = 1 + -(-pieces // PIECES_PER_PAGE)
        if pieces > MAX_PIECES:
            sys.exit(f"does not fit: {pieces} pieces, a node takes {MAX_PIECES}. Install this step by cable or Bluetooth")
        if need > room:
            sys.exit(
                f"does not fit: patch of {len(patch)} bytes needs {need} pages next to the image, "
                f"a node running {old.version} has {room}. Install this step by cable or Bluetooth"
            )

        run(exe, "check", t / "pkg", new.product, t / "old", t / "new")
        if a.node_source:
            exe = pkgtool(tmp, a.node_source.resolve() / "zephcore/lib/meshfw")
            run(exe, "check", t / "pkg", new.product, t / "old", t / "new")

    (a.out / f"{name}.mfw").write_bytes(package.blob)
    print(
        f"{a.out / name}.mfw: {old.version} -> {new.version} for {new.product}\n"
        f"  image {len(old.data)} -> {len(new.data)} bytes, patch {len(patch)}, package {len(package.blob)}, {pieces} pieces\n"
        f"  storage {need} of {room} pages; decoded and compared with the new build: identical\n"
        f"  fw update {new.version} {package.fingerprint}"
    )


if __name__ == "__main__":
    main()
