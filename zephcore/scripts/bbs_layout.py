"""Check built images against the published ZephtaCore 1.19.0-ztc.1 flash maps."""
import argparse
import json
import os
from pathlib import Path
import struct
import sys
import zipfile

zephyr = Path(os.environ.get("ZEPHYR_BASE", "zephyr"))
sys.path.insert(0, str(zephyr / "scripts/dts/python-devicetree/src"))
from devicetree import dtlib


# Published application base (nRF) or OTA slot size (ESP), from 3ab96427.
HISTORICAL = {
    "gat562_30s": 0x26000,
    "heltec_t096": 0x26000,
    "heltec_t1": 0x26000,
    "heltec_t114": 0x26000,
    "ikoka_nano_30dbm": 0x27000,
    "lilygo_techo": 0x26000,
    "lilygo_timpulse_plus": 0x26000,
    "meshtracker_x1": 0x27000,
    "muziworks_r1neo": 0x26000,
    "promicro_lr2021": 0x26000,
    "promicro_sx1262": 0x26000,
    "rak3401_1watt": 0x26000,
    "rak4631": 0x26000,
    "rak_wismesh_tag": 0x26000,
    "sensecap_solar": 0x27000,
    "t1000_e": 0x27000,
    "thinknode_m1": 0x26000,
    "thinknode_m3": 0x26000,
    "thinknode_m6": 0x26000,
    "wio_tracker_l1": 0x27000,
    "wio_tracker_l1_1w": 0x27000,
    "xiao_nrf52840": 0x27000,
    "heltec_wifi_lora32_v3": 0x3c6000,
    "heltec_wifi_lora32_v4": 0x7c6000,
    "heltec_wifi_lora32_v43": 0x7c6000,
    "heltec_wifi_lora32_v4_r8": 0x7c6000,
    "heltec_wireless_tracker": 0x3c6000,
    "heltec_wireless_tracker_v2": 0x3c6000,
    "lilygo_t3s3": 0x1c6000,
    "lilygo_tlora_c6": 0x1c8000,
    "meshnology_w12": 0x7c6000,
    "station_g2": 0x7c6000,
    "thinknode_m9": 0x7c6000,
    "xiao_esp32c3": 0x1c8000,
    "xiao_esp32c6": 0x1c8000,
    "xiao_esp32s3": 0x1c6000,
}


def check_target(board, platform, layout):
    require(board in HISTORICAL, f"unreviewed target {board}")
    actual = layout["code_partition"][0] if platform == "nrf" else layout["slot0_partition"][1]
    require(actual == HISTORICAL[board], f"unexpected map for {board}")


def require(condition, reason):
    if not condition:
        raise SystemExit(f"Unsafe flash layout: {reason}")


def partitions(folder):
    tree = dtlib.DT(str(folder / "zephyr.dts"))
    names = ("boot_partition", "code_partition", "uf2_partition", "slot0_partition",
             "slot1_partition", "lfs_partition", "storage_partition", "bbs_data")
    return {name: tuple(tree.label2node[name].props["reg"].to_nums())
            for name in names if name in tree.label2node}


def check_nrf(folder, layout):
    from intelhex import IntelHex

    start, size = layout["code_partition"]
    require(start in (0x26000, 0x27000) and start + size == 0xD0000, "SoftDevice/application")
    require(layout["boot_partition"] == (0, start), "SoftDevice")
    require(layout["storage_partition"] == (0xD0000, 0x4000), "NVS")
    require(layout["lfs_partition"] == (0xD4000, 0x20000), "LittleFS")
    require(layout["uf2_partition"] == (0xF4000, 0xC000), "UF2 loader")
    limit = start + size
    if "bbs_data" in layout:
        require(layout["bbs_data"] == (0xA8000, 0x28000), "Lite reservation")
        limit = 0xA8000
    image = IntelHex(str(folder / "zephyr.hex"))
    require(image.minaddr() == start and image.maxaddr() < limit, "HEX outside application")
    data = (folder / "zephyr.uf2").read_bytes()
    require(data and len(data) % 512 == 0, "incomplete UF2")
    for pos in range(0, len(data), 512):
        magic, magic2, flags, address, length = struct.unpack_from("<5I", data, pos)
        require((magic, magic2) == (0x0A324655, 0x9E5D5157), "UF2 signature")
        require(0 < length <= 476 and start <= address <= limit - length, "UF2 block")
    with zipfile.ZipFile(folder / "zephyr.zip") as package:
        manifest = json.loads(package.read("manifest.json"))["manifest"]
        require(set(manifest) - {"dfu_version"} == {"application"}, "DFU bundle must be application-only")
        app = manifest["application"]
        binary = package.read(app["bin_file"])
        require(binary and len(binary) <= limit - start, "DFU size")
        config = (folder / ".config").read_text().splitlines()
        expected = next(int(line.split("=")[1], 0) for line in config
                        if line.startswith("CONFIG_ZEPHCORE_SD_FWID="))
        require((start, expected) in ((0x26000, 0xB6), (0x27000, 0x123)), "SoftDevice map")
        require(expected in app["init_packet_data"]["softdevice_req"], "DFU SoftDevice")
    print(f"nRF application ends at {image.maxaddr()+1:#x}, limit {limit:#x}")


def check_esp(build, folder, layout):
    boot = build / "mcuboot" / "zephyr"
    loader = partitions(boot)
    for name in ("slot0_partition", "slot1_partition", "storage_partition", "lfs_partition"):
        require(layout[name] == loader[name], f"MCUboot/app mismatch for {name}")
    if "boot_partition" in layout and "boot_partition" in loader:
        require(layout["boot_partition"] == loader["boot_partition"],
                "MCUboot/app mismatch for boot_partition")
    start, size = layout["slot0_partition"]
    if "boot_partition" in layout:
        boot_start, boot_size = layout["boot_partition"]
        require(boot_start == 0 and boot_start + boot_size <= start, "boot_partition moved")
    require(start == 0x10000 and layout["slot1_partition"] == (start + size, size), "OTA slots")
    require(size in (0x1C6000, 0x1C8000, 0x3C6000, 0x7C6000), "unknown slot geometry")
    nvs = 0x3E0000 if size == 0x1C8000 else start + 2 * size
    lfs = (0x3B0000, 0x30000) if size == 0x1C8000 else (nvs + 0x4000, 0x60000)
    require(layout["storage_partition"] == (nvs, 0x4000) and layout["lfs_partition"] == lfs,
            "historical settings or filesystem moved")
    require((boot / "zephyr.bin").stat().st_size <= start, "loader overlaps primary")
    limit = size - 4096
    expected_bbs = {
        0x1C6000: (0x190000, 0x30000),
        0x1C8000: (0x190000, 0x30000),
        0x3C6000: (0x210000, 0x1B0000),
        0x7C6000: (0x310000, 0x4B0000),
    }
    if "bbs_data" in layout:
        offset, length = layout["bbs_data"]
        require((offset, length) == expected_bbs[size], "unexpected ESP bbs_data interval")
        limit = offset - start
        require(limit > 0 and length > 0 and (offset | length) % 4096 == 0 and
                limit + length + 0x10000 <= size, "BBS alignment or trailer")
        require("CONFIG_BOOT_UPGRADE_ONLY=y" in (boot / ".config").read_text(), "OTA mode")
    image = (folder / "zephyr.signed.bin").read_bytes()
    require(len(image) <= limit and image[:4] == bytes.fromhex("3db8f396"), "signed image")
    print(f"ESP signed image {len(image)} bytes, limit {limit}")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("platform", choices=("nrf", "esp32"))
    parser.add_argument("--build", type=Path, default=Path("build"))
    parser.add_argument("--experimental", action="store_true")
    args = parser.parse_args(argv)
    folder = args.build / "zephyr" if args.platform == "nrf" else args.build / "zephcore/zephyr"
    layout = partitions(folder)
    config = (folder / ".config").read_text().splitlines()
    board = next((line.split("=", 1)[1].strip('"') for line in config
                  if line.startswith("CONFIG_BOARD=")), "")
    check_target(board, args.platform, layout)
    if args.experimental:
        require("bbs_data" in layout, "unexpected internal BBS profile")
    elif "bbs_data" in layout:
        # Only validated 16 MiB internal BBS (0x7C6000 slots) may ship in release builds.
        require(args.platform == "esp32" and board == "heltec_wifi_lora32_v43",
                "unexpected internal BBS profile")
    if args.platform == "nrf":
        check_nrf(folder, layout)
    else:
        check_esp(args.build, folder, layout)


if __name__ == "__main__":
    main()
