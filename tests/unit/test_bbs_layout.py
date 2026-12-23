"""Positive and negative unit tests for zephcore/scripts/bbs_layout.py."""
import importlib.util
import json
import os
from pathlib import Path
import struct
import sys
import tempfile
import types
import unittest
import zipfile


ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "zephcore/scripts/bbs_layout.py"


def load_bbs_layout():
    if "devicetree" not in sys.modules:
        zephyr_dts = ROOT / "zephyr/scripts/dts/python-devicetree/src"
        if zephyr_dts.exists():
            sys.path.insert(0, str(zephyr_dts))
        else:
            pkg = types.ModuleType("devicetree")
            dtlib_mod = types.ModuleType("devicetree.dtlib")

            class _FakeProp:
                def __init__(self, vals):
                    self._vals = vals

                def to_nums(self):
                    return list(self._vals)

            class _FakeNode:
                def __init__(self, regs):
                    self.props = {"reg": _FakeProp(regs)}

            class _FakeDT:
                def __init__(self, path):
                    data = json.loads(Path(path).read_text())
                    self.label2node = {k: _FakeNode(v) for k, v in data.items()}

            dtlib_mod.DT = _FakeDT
            pkg.dtlib = dtlib_mod
            sys.modules["devicetree"] = pkg
            sys.modules["devicetree.dtlib"] = dtlib_mod

    spec = importlib.util.spec_from_file_location("bbs_layout", SCRIPT)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def make_uf2(address, payload_len=256):
    header = struct.pack("<8I", 0x0A324655, 0x9E5D5157, 0x00002000, address,
                         payload_len, 0, 1, 0xADA52840)
    return header + (b"\xAA" * payload_len) + (b"\x00" * (512 - 32 - payload_len))


def make_hex(start_addr, length):
    records = []
    # Extended linear address for upper 16 bits
    upper = (start_addr >> 16) & 0xFFFF
    ext_bytes = [0x02, 0x00, 0x00, 0x04, (upper >> 8) & 0xFF, upper & 0xFF]
    csum = (-sum(ext_bytes)) & 0xFF
    records.append(":" + "".join(f"{b:02X}" for b in ext_bytes + [csum]))

    pos = 0
    cur_upper = upper
    while pos < length:
        addr = start_addr + pos
        if ((addr >> 16) & 0xFFFF) != cur_upper:
            cur_upper = (addr >> 16) & 0xFFFF
            ext_bytes = [0x02, 0x00, 0x00, 0x04, (cur_upper >> 8) & 0xFF, cur_upper & 0xFF]
            csum = (-sum(ext_bytes)) & 0xFF
            records.append(":" + "".join(f"{b:02X}" for b in ext_bytes + [csum]))
        chunk = min(16, length - pos, 0x10000 - (addr & 0xFFFF))
        rec = [chunk, (addr >> 8) & 0xFF, addr & 0xFF, 0x00] + ([0xFF] * chunk)
        csum = (-sum(rec)) & 0xFF
        records.append(":" + "".join(f"{b:02X}" for b in rec + [csum]))
        pos += chunk
    records.append(":00000001FF")
    return "\n".join(records) + "\n"


def write_dts(path, mapping):
    lines = ["/dts-v1/;\n/ {\n\tflash0 {\n\t\tpartitions {\n"]
    for label, (addr, size) in mapping.items():
        lines.append(f"\t\t\t{label}: partition@{addr:x} {{\n\t\t\t\treg = <{addr:#x} {size:#x}>;\n\t\t\t}};\n")
    lines.append("\t\t};\n\t};\n};\n")
    path.write_text("".join(lines))


def make_dfu_zip(path, bin_size, fwid):
    manifest = {
        "manifest": {
            "dfu_version": 0.5,
            "application": {
                "bin_file": "zephyr.bin",
                "dat_file": "zephyr.dat",
                "init_packet_data": {"softdevice_req": [fwid]},
            },
        }
    }
    with zipfile.ZipFile(path, "w") as zf:
        zf.writestr("manifest.json", json.dumps(manifest))
        zf.writestr("zephyr.bin", b"\x11" * bin_size)
        zf.writestr("zephyr.dat", b"\x00")


class TestBbsLayout(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.mod = load_bbs_layout()
        cls.use_json = not (ROOT / "zephyr/scripts/dts/python-devicetree/src").exists()

    def write_partitions(self, folder, mapping):
        dts = folder / "zephyr.dts"
        if self.use_json:
            dts.write_text(json.dumps(mapping))
        else:
            write_dts(dts, mapping)

    def make_nrf_build(self, root, *, sd=0x26000, fwid=0xB6, experimental=True,
                       hex_size=0x1000, uf2_addr=None, dfu_size=0x1000,
                       nvs=(0xD0000, 0x4000), lfs=(0xD4000, 0x20000),
                       bbs=(0xA8000, 0x28000)):
        folder = root / "zephyr"
        folder.mkdir(parents=True, exist_ok=True)
        layout = {
            "boot_partition": [0x0, sd],
            "code_partition": [sd, 0xD0000 - sd],
            "storage_partition": list(nvs),
            "lfs_partition": list(lfs),
            "uf2_partition": [0xF4000, 0xC000],
        }
        if experimental:
            layout["bbs_data"] = list(bbs)
        self.write_partitions(folder, layout)
        (folder / "zephyr.hex").write_text(make_hex(sd, hex_size))
        (folder / "zephyr.uf2").write_bytes(make_uf2(sd if uf2_addr is None else uf2_addr))
        (folder / ".config").write_text(f"CONFIG_BOARD=\"promicro_sx1262\"\nCONFIG_ZEPHCORE_SD_FWID={fwid:#x}\n")
        make_dfu_zip(folder / "zephyr.zip", dfu_size, fwid)
        return folder

    def make_esp_build(self, root, *, slot_size=0x7C6000, experimental=True,
                       bbs=(0x310000, 0x4B0000), img_size=0x100000,
                       mcuboot_slot1=None, upgrade_only=True, loader_size=0x8000,
                       nvs=None, lfs=None):
        app = root / "zephcore/zephyr"
        boot = root / "mcuboot/zephyr"
        app.mkdir(parents=True, exist_ok=True)
        boot.mkdir(parents=True, exist_ok=True)
        nvs_val = nvs if nvs is not None else [0x10000 + 2 * slot_size, 0x4000]
        lfs_val = lfs if lfs is not None else [nvs_val[0] + 0x4000, 0x60000]
        boot_layout = {
            "boot_partition": [0x0, 0x10000],
            "slot0_partition": [0x10000, slot_size],
            "slot1_partition": list(mcuboot_slot1) if mcuboot_slot1 else [0x10000 + slot_size, slot_size],
            "storage_partition": list(nvs_val),
            "lfs_partition": list(lfs_val),
        }
        app_layout = dict(boot_layout)
        app_layout["slot1_partition"] = [0x10000 + slot_size, slot_size]
        if experimental:
            app_layout["bbs_data"] = list(bbs)
        self.write_partitions(app, app_layout)
        self.write_partitions(boot, boot_layout)
        (boot / "zephyr.bin").write_bytes(b"\x00" * loader_size)
        (boot / ".config").write_text("CONFIG_BOOT_UPGRADE_ONLY=y\n" if upgrade_only else "")
        (app / "zephyr.signed.bin").write_bytes(bytes.fromhex("3db8f396") + b"\x00" * (img_size - 4))
        board = "heltec_wifi_lora32_v43" if slot_size == 0x7C6000 else "heltec_wifi_lora32_v3"
        (app / ".config").write_text(f'CONFIG_BOARD="{board}"\n')
        return root, app

    def test_valid_geometry_wrong_target(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self.make_nrf_build(root, sd=0x27000, fwid=0x123, experimental=False)
            with self.assertRaisesRegex(SystemExit, "unexpected map"):
                self.mod.main(["nrf", "--build", str(root)])
            build, app = self.make_esp_build(root / "esp", experimental=False)
            (app / ".config").write_text('CONFIG_BOARD="heltec_wifi_lora32_v3"\n')
            with self.assertRaisesRegex(SystemExit, "unexpected map"):
                self.mod.main(["esp32", "--build", str(build)])
            (app / ".config").write_text('CONFIG_BOARD="unknown"\n')
            with self.assertRaisesRegex(SystemExit, "unreviewed target"):
                self.mod.main(["esp32", "--build", str(build)])


    def test_nrf_valid_and_negative(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            folder = self.make_nrf_build(root / "ok", experimental=True)
            self.mod.check_nrf(folder, self.mod.partitions(folder))

            # HEX overlaps bbs_data at 0xA8000
            bad_hex = self.make_nrf_build(root / "bad_hex", hex_size=0xA8000 - 0x26000 + 16)
            with self.assertRaises(SystemExit):
                self.mod.check_nrf(bad_hex, self.mod.partitions(bad_hex))

            # UF2 block writes past limit
            bad_uf2 = self.make_nrf_build(root / "bad_uf2", uf2_addr=0xA8000)
            with self.assertRaises(SystemExit):
                self.mod.check_nrf(bad_uf2, self.mod.partitions(bad_uf2))

            # Wrong SoftDevice FWID for SD v6
            bad_fwid = self.make_nrf_build(root / "bad_fwid", sd=0x26000, fwid=0x123)
            with self.assertRaises(SystemExit):
                self.mod.check_nrf(bad_fwid, self.mod.partitions(bad_fwid))

            # Moved NVS
            bad_nvs = self.make_nrf_build(root / "bad_nvs", nvs=(0xCF000, 0x4000))
            with self.assertRaises(SystemExit):
                self.mod.check_nrf(bad_nvs, self.mod.partitions(bad_nvs))

    def test_esp_valid_and_negative(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            b, app = self.make_esp_build(root / "ok", experimental=True)
            self.mod.check_esp(b, app, self.mod.partitions(app))

            # MCUboot/app slot1 mismatch
            b, app = self.make_esp_build(root / "mismatch", mcuboot_slot1=[0x5D0000, 0x7C6000])
            with self.assertRaises(SystemExit):
                self.mod.check_esp(b, app, self.mod.partitions(app))

            # Wrong bbs_data interval
            b, app = self.make_esp_build(root / "bad_bbs", bbs=(0x320000, 0x4A0000))
            with self.assertRaises(SystemExit):
                self.mod.check_esp(b, app, self.mod.partitions(app))

            # Oversized signed image reaching into bbs_data
            b, app = self.make_esp_build(root / "big_img", img_size=0x300001)
            with self.assertRaises(SystemExit):
                self.mod.check_esp(b, app, self.mod.partitions(app))

            # Missing CONFIG_BOOT_UPGRADE_ONLY=y
            b, app = self.make_esp_build(root / "no_overwrite", upgrade_only=False)
            with self.assertRaises(SystemExit):
                self.mod.check_esp(b, app, self.mod.partitions(app))

    def test_release_gate_main(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Promoted 16 MiB ESP32 internal BBS passes release gate without --experimental.
            b16, _ = self.make_esp_build(root / "esp16", slot_size=0x7C6000, experimental=True)
            self.mod.main(["esp32", "--build", str(b16)])
            self.mod.main(["esp32", "--build", str(b16), "--experimental"])

            # Unpromoted 8 MiB ESP32 and nRF Lite remain rejected without --experimental.
            b8, _ = self.make_esp_build(root / "esp8", slot_size=0x3C6000,
                                        bbs=(0x210000, 0x1B0000), experimental=True)
            with self.assertRaises(SystemExit):
                self.mod.main(["esp32", "--build", str(b8)])
            self.mod.main(["esp32", "--build", str(b8), "--experimental"])

            nrf_lite = root / "nrf_lite"
            self.make_nrf_build(nrf_lite, experimental=True)
            with self.assertRaises(SystemExit):
                self.mod.main(["nrf", "--build", str(nrf_lite)])
            self.mod.main(["nrf", "--build", str(nrf_lite), "--experimental"])


if __name__ == "__main__":
    unittest.main()
