#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Makes a signed firmware package for meshfw nodes (docs/MESHFW.md) from two OTA builds.

    release.py OLD NEW --out DIR --test-key 1             package signed with a public TEST key
    release.py OLD NEW --out DIR --release                step 1: writes DIR/<name>.msg for the signer
      openssl pkeyutl -sign -rawin -inkey release.key -in <name>.msg -out <name>.sig
    release.py OLD NEW --out DIR --release --pub release.pub --sig <name>.sig       step 2: the package

OLD is the build that runs on the nodes, NEW the one they should get. nRF52: zephyr.elf (best), zephyr.bin or
zephcore-seed.uf2 of builds made with boards/common/meshfw.conf. Boards with MCUboot (ESP32-S3, nRF54L, MG24):
zephcore/zephyr/zephyr.signed.bin of builds made with boards/common/meshfw_mcuboot.conf. Before anything is written, the package is taken apart
again with the code that runs on the node: signature, tags, patch, image.

Writes <name>.mfw (the package; usbload.py sends it) and <name>.load.txt (its `fw load` lines, for a console by hand).
Needs a C compiler, and the Python packages bsdiff4, pyelftools and (for test keys) cryptography.
"""

import argparse
import hashlib
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

import mdz
from holder import load_lines

HERE = Path(__file__).resolve().parent
CORE = HERE.parents[1] / "lib" / "meshfw"
MONOCYPHER = HERE.parents[1] / "lib" / "monocypher"

PAGE = 4096
SLOT_B_PAGES = 81  # meshfw.overlay
CHUNK = 152  # ZOTA_CHUNK
PIECES_PER_PAGE = PAGE // CHUNK

MCUBOOT_MAGIC = struct.pack("<I", 0x96F3B83D)
MCUBOOT_STORE_PAGES = 40  # meshfw_mcuboot.c
MAX_PIECES = 960  # MAXP in meshfw_priv.h
# Address of the first image byte, start and size of RAM, as the patch format takes them: it follows one range of flash
# addresses and one of RAM. Which one helps most depends on the chip and the build, so all are tried.
MCUBOOT_RANGES = (
    (0, 0x20000000, 0x40000),  # none
    (0x3BFE0000, 0x3FC00000, 0x100000),  # ESP32-S3, C3: constants
    (0x41FE0000, 0x3FC00000, 0x100000),  # code
    (0x427E0000, 0x40800000, 0x100000),  # C6: constants
    (0x41FE0000, 0x40800000, 0x100000),
)

TAG_MAGIC = b"meshfw-image-v1\0"
TAG = struct.Struct("<16s3I52s")  # struct meshfw_image_tag


def test_seed(n):
    """Not a secret: the default keys in Kconfig are made from these."""
    return hashlib.sha256(f"ZephCore meshfw TEST key {n}, never for a release".encode()).digest()


def test_public(n):
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

    return Ed25519PrivateKey.from_private_bytes(test_seed(n)).public_key().public_bytes_raw()


def test_sign(n, msg):
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

    return Ed25519PrivateKey.from_private_bytes(test_seed(n)).sign(msg)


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
                _, slot, length, _, _ = TAG.unpack_from(blob, at)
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
        """The file as MCUboot takes it is the image; its tag holds the address of the slot and the room for a new image."""
        at = data.find(TAG_MAGIC)
        if at < 0:
            sys.exit(f"{self.path}: not an OTA build (no meshfw tag)")
        header, _, size = struct.unpack_from("<HHI", data, 8)
        end = header + size
        magic, tlv = struct.unpack_from("<HH", data, end) if end + 4 <= len(data) else (0, 0)
        if magic != 0x6907 or end + tlv != len(data):
            sys.exit(f"{self.path}: not a whole signed image; use zephyr.signed.bin")
        self.data = data
        self.base, self.room = self._read_tag(at)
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
        _, base, length, version, product = TAG.unpack_from(self.data, at)
        self.product = product.split(b"\0")[0].decode()
        self.version = ".".join(str(version >> s & 255) for s in (24, 16, 8))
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

    def has_key(self, pub):
        return pub.hex().encode() in self.data.lower()  # Kconfig takes either case

    def test_keys(self):
        return [n for n in (1, 2) if self.has_key(test_public(n))]


def make_patch(old, new):
    if old.img:
        return mdz.make(old.img, new.img)[0]
    best = None
    for base, ram, size in MCUBOOT_RANGES:
        try:
            patch, _ = mdz.make(*(mdz.Image(b.data, 0, 0, base, ram, size) for b in (old, new)))
        except AssertionError:  # a range that does not suit this chip
            continue
        if best is None or len(patch) < len(best):
            best = patch
    return best


def pkgtool(tmp):
    exe = os.path.join(tmp, "pkgtool")
    subprocess.run(
        [
            os.environ.get("CC", "cc"),
            "-O2",
            "-o",
            exe,
            HERE / "pkgtool.c",
            CORE / "zota.c",
            CORE / "zota_sha256.c",
            CORE / "mdz.c",
            MONOCYPHER / "monocypher.c",
            MONOCYPHER / "monocypher-ed25519.c",
            "-I",
            CORE,
            "-I",
            MONOCYPHER,
        ],
        check=True,
    )
    return exe


def run(exe, *args):
    p = subprocess.run([exe, *map(str, args)], capture_output=True, text=True)
    if p.returncode:
        sys.exit(p.stderr.strip() or f"pkgtool {args[0]} failed")
    return p.stdout


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("old")
    p.add_argument("new")
    p.add_argument("--out", required=True, type=Path)
    p.add_argument("--floor", default="0.0.0", help="lowest version nodes accept once this one is confirmed")
    p.add_argument("--test-key", type=int, choices=(1, 2), help="sign with a public test key")
    p.add_argument("--release", action="store_true", help="a real release: refuses test keys everywhere")
    p.add_argument("--pub", type=Path, help="public key of the signer, 32 raw bytes")
    p.add_argument("--sig", type=Path, help="signature over <name>.msg, 64 raw bytes")
    p.add_argument(
        "--retire-key",
        action="store_true",
        help="the new build no longer carries the key that signs this package",
    )
    a = p.parse_args()

    if bool(a.test_key) == a.release:
        p.error("choose --test-key N or --release")
    if bool(a.pub) != bool(a.sig):
        p.error("--pub and --sig go together")
    old, new = Build(a.old), Build(a.new)
    if old.product != new.product:
        sys.exit(f"two products: {old.product} and {new.product}")
    if old.mcuboot != new.mcuboot or old.base != new.base:
        sys.exit("the builds are linked at different addresses")
    if new.version_word <= old.version_word:
        sys.exit(f"{new.version} is not newer than {old.version}")
    if a.release:
        for b in (old, new):
            if b.test_keys():
                sys.exit(
                    f"{b.path}: carries TEST release keys, which anybody can sign with. Not a release: "
                    "set CONFIG_ZEPHCORE_MESHFW_KEY1/2 and rebuild"
                )

    if old.mcuboot:
        room, stage = MCUBOOT_STORE_PAGES, old.room // PAGE
    else:
        room = store_pages(pages(len(old.data)))
        stage = SLOT_B_PAGES - 1 - room
    if pages(len(new.data)) > stage:
        sys.exit(f"does not fit: the new image needs {pages(len(new.data))} pages, the node has {stage}")

    patch = make_patch(old, new)
    a.out.mkdir(parents=True, exist_ok=True)
    name = f"{new.product.replace('/', '-')}-{old.version}-{new.version}" + ("" if a.release else "-TEST")

    with tempfile.TemporaryDirectory() as tmp:
        t = Path(tmp)
        exe = pkgtool(tmp)
        for f, data in (("old", old.data), ("new", new.data), ("patch", patch)):
            (t / f).write_bytes(data)
        run(
            exe,
            "body",
            new.product,
            t / "old",
            t / "new",
            t / "patch",
            new.version,
            a.floor,
            t / "msg",
            t / "pages",
        )
        msg = (t / "msg").read_bytes()
        pieces = -(-len(patch) // CHUNK) + -(-(t / "pages").stat().st_size // CHUNK)
        need = 1 + -(-pieces // PIECES_PER_PAGE)
        if pieces > MAX_PIECES:
            sys.exit(f"does not fit: {pieces} pieces, a node takes {MAX_PIECES}. Install this step by cable or Bluetooth")
        if need > room:
            sys.exit(
                f"does not fit: patch of {len(patch)} bytes needs {need} pages next to the image, "
                f"a node running {old.version} has {room}. Install this step by cable or Bluetooth"
            )

        if a.release and not a.sig:
            (a.out / f"{name}.msg").write_bytes(msg)
            print(f"{a.out / name}.msg: sign it, then run again with --pub and --sig")
            return
        if a.test_key:
            pub, sig = test_public(a.test_key), test_sign(a.test_key, msg)
        else:
            pub, sig = a.pub.read_bytes(), a.sig.read_bytes()
            if pub in (test_public(1), test_public(2)):
                sys.exit("signed with a TEST key: refused for a release")
        if len(pub) != 32 or not old.has_key(pub):
            sys.exit(f"{a.old} does not carry this public key: its nodes would refuse the package")
        if not new.has_key(pub) and not a.retire_key:
            sys.exit(
                f"{a.new} does not carry this public key: after this update its nodes refuse every package signed with it. "
                "If that is the purpose, add --retire-key"
            )
        (t / "pub").write_bytes(pub)
        (t / "sig").write_bytes(sig)
        run(exe, "wrap", t / "msg", t / "pages", t / "patch", t / "pub", t / "sig", t / "pkg")
        run(exe, "check", t / "pkg", new.product, t / "old", t / "new", t / "pub")
        package = (t / "pkg").read_bytes()

    (a.out / f"{name}.mfw").write_bytes(package)
    (a.out / f"{name}.load.txt").write_text("\n".join(load_lines(package)) + "\n")
    print(
        f"{a.out / name}.mfw: {old.version} -> {new.version} for {new.product}\n"
        f"  image {len(old.data)} -> {len(new.data)} bytes, patch {len(patch)}, package {len(package)}, {pieces} pieces\n"
        f"  storage {need} of {room} pages; decoded and compared with the new build: identical"
    )
    if a.test_key:
        print("  signed with a public TEST key: for tests only")


if __name__ == "__main__":
    main()
