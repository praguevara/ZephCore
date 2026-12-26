#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""First-install image of a meshfw build: loader, two erased job pages, application at slot A, in one contiguous piece.

    mkseed.py --loader loader.bin --app zephyr.bin --base 0x27000 --slot 0xa3000 --out DIR/zephcore-seed [--sd-req 0x0123]

Writes <out>.bin and <out>.uf2 (drag and drop) and, with --sd-req, <out>.zip (Bluetooth or serial DFU). All of them rewrite
the job pages, so installing by cable also cancels an update in progress.
"""

import argparse
import json
import struct
import sys
import zipfile

PAGE = 4096
APP_PAGES = 3  # loader and two job pages in front of slot A
UF2_FAMILY = 0xADA52840  # nRF52840
UF2_MAGIC = (0x0A324655, 0x9E5D5157, 0x0AB16F30)
DEV_TYPE = 0x0052  # what the Adafruit bootloader accepts


def seed_image(loader, app, base, slot):
    slot_a = base + APP_PAGES * PAGE
    if len(loader) > PAGE:
        sys.exit("the loader does not fit its page")
    sp, pc = struct.unpack_from("<2I", app)
    if not (0x20000000 < sp <= 0x20040000 and pc & 1 and slot_a <= pc < slot_a + len(app)):
        sys.exit(f"the application is not linked at slot A ({slot_a:#x})")
    sp, pc = struct.unpack_from("<2I", loader)
    if not (sp == 0x20040000 and pc & 1 and base <= pc < base + len(loader)):
        sys.exit(f"the loader is not linked at {base:#x}")
    if len(app) > slot:
        sys.exit("the application does not fit slot A")
    image = loader.ljust(PAGE, b"\xff") + b"\xff" * (2 * PAGE) + app
    return image + b"\xff" * (-len(image) % PAGE)


def uf2(image, base):
    blocks = (len(image) + 255) // 256
    out = []
    for i in range(blocks):
        head = struct.pack("<8I", *UF2_MAGIC[:2], 0x2000, base + i * 256, 256, i, blocks, UF2_FAMILY)
        out.append(head + image[i * 256 : i * 256 + 256].ljust(476, b"\0") + struct.pack("<I", UF2_MAGIC[2]))
    return b"".join(out)


def crc16(data):
    """CRC-16/CCITT as nrfutil writes it into the init packet."""
    crc = 0xFFFF
    for byte in data:
        crc = (crc >> 8 | crc << 8) & 0xFFFF
        crc ^= byte
        crc ^= (crc & 0xFF) >> 4
        crc ^= (crc << 12) & 0xFFFF
        crc ^= (crc & 0xFF) << 5
    return crc & 0xFFFF


def dfu_zip(path, image, sd_req):
    """The legacy (SDK 11) package of adafruit-nrfutil: image, init packet, manifest."""
    crc = crc16(image)
    init = struct.pack("<HHIHHH", DEV_TYPE, 0xFFFF, 0xFFFFFFFF, 1, sd_req, crc)
    manifest = {
        "manifest": {
            "application": {
                "bin_file": "zephcore-seed.bin",
                "dat_file": "zephcore-seed.dat",
                "init_packet_data": {
                    "application_version": 0xFFFFFFFF,
                    "device_revision": 0xFFFF,
                    "device_type": DEV_TYPE,
                    "firmware_crc16": crc,
                    "softdevice_req": [sd_req],
                },
            },
            "dfu_version": 0.5,
        }
    }
    stamp = (1980, 1, 1, 0, 0, 0)  # same input, same file
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        for name, data in (
            ("zephcore-seed.bin", image),
            ("zephcore-seed.dat", init),
            ("manifest.json", json.dumps(manifest, indent=4).encode()),
        ):
            z.writestr(zipfile.ZipInfo(name, stamp), data, zipfile.ZIP_DEFLATED)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--loader", required=True)
    p.add_argument("--app", required=True)
    p.add_argument("--base", required=True, type=lambda s: int(s, 0), help="first byte after the SoftDevice")
    p.add_argument("--slot", required=True, type=lambda s: int(s, 0), help="size of slot A")
    p.add_argument("--out", required=True)
    p.add_argument("--sd-req", type=lambda s: int(s, 0), help="SoftDevice id; also writes the DFU zip")
    a = p.parse_args()
    with open(a.loader, "rb") as f:
        loader = f.read()
    with open(a.app, "rb") as f:
        app = f.read()
    image = seed_image(loader, app, a.base, a.slot)
    with open(a.out + ".bin", "wb") as f:
        f.write(image)
    with open(a.out + ".uf2", "wb") as f:
        f.write(uf2(image, a.base))
    if a.sd_req is not None:
        dfu_zip(a.out + ".zip", image, a.sd_req)
    print(f"seed: {len(image)} bytes at {a.base:#x}, loader {len(loader)}, application {len(app)}")


if __name__ == "__main__":
    main()
