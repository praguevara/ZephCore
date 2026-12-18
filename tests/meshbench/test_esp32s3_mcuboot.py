"""Opt-in QEMU ESP32-S3 MCUboot OVERWRITE_ONLY_FAST partition-isolation test."""
import os
from pathlib import Path
import subprocess
import sys

import pytest


FLASH_SIZE = 16 * 1024 * 1024
SLOT0_OFF = 0x010000
BBS_START = 0x310000
BBS_END = 0x7C0000
SLOT1_OFF = 0x7D6000
SLOT1_END = 0xF9C000
NVS_OFF = 0xF9C000
NVS_END = 0xFA0000
LFS_OFF = 0xFA0000
LFS_END = FLASH_SIZE

# MCUboot trailer magic (little-endian) and image_ok flag at 4-byte alignment.
BOOT_MAGIC = bytes.fromhex("77c295f360d2ef7f3552500f2cb67980")


def _find_qemu(lab: Path) -> Path:
	if sys.platform == "linux":
		candidates = [
			lab / "meshbench/qemu-system-xtensa",
			*lab.glob("meshbench/**/qemu-system-xtensa"),
		]
	else:
		candidates = [
			lab / "MeshBench.app/Contents/Resources/emulators/qemu/bin/qemu-system-xtensa",
		]
	for path in candidates:
		if path.is_file():
			return path
	pytest.fail(f"qemu-system-xtensa not found under {lab}")


def _sentinel(length: int, seed: int) -> bytes:
	block = bytes(((i * 37 + seed) & 0xFF) for i in range(4096))
	return (block * ((length + len(block) - 1) // len(block)))[:length]


@pytest.mark.skipif(
	"ZTC_LAB" not in os.environ or "ZTC_ESP32S3_BUILD" not in os.environ,
	reason="requires ZTC_LAB and sysbuild Heltec V4.3 build dir (ZTC_ESP32S3_BUILD)",
)
def test_mcuboot_overwrite_preserves_bbs_nvs_lfs(tmp_path):
	lab = Path(os.environ["ZTC_LAB"]).resolve()
	build = Path(os.environ["ZTC_ESP32S3_BUILD"]).resolve()
	qemu = _find_qemu(lab)

	mcuboot_bin = build / "mcuboot/zephyr/zephyr.bin"
	app_signed = build / "zephcore/zephyr/zephyr.signed.bin"
	assert mcuboot_bin.is_file(), f"Missing {mcuboot_bin}"
	assert app_signed.is_file(), f"Missing {app_signed}"

	mcuboot = mcuboot_bin.read_bytes()
	app = app_signed.read_bytes()
	assert len(mcuboot) <= SLOT0_OFF
	assert SLOT0_OFF + len(app) <= BBS_START
	assert SLOT1_OFF + len(app) <= SLOT1_END - 32

	bbs_sentinel = _sentinel(BBS_END - BBS_START, 0xA5)
	nvs_sentinel = _sentinel(NVS_END - NVS_OFF, 0x5A)
	lfs_sentinel = _sentinel(LFS_END - LFS_OFF, 0xC3)

	flash = bytearray([0xFF]) * FLASH_SIZE
	flash[0:len(mcuboot)] = mcuboot
	# Leave slot0 empty so slot0 == app after boot proves MCUboot executed slot1 -> slot0 overwrite.
	flash[SLOT1_OFF:SLOT1_OFF + len(app)] = app
	# Stage MCUboot trailer to trigger slot1 -> slot0 overwrite on boot.
	flash[SLOT1_END - 16:SLOT1_END] = BOOT_MAGIC
	flash[SLOT1_END - 28] = 0x01
	flash[BBS_START:BBS_END] = bbs_sentinel
	flash[NVS_OFF:NVS_END] = nvs_sentinel
	flash[LFS_OFF:LFS_END] = lfs_sentinel

	flash_path = tmp_path / "flash16m.bin"
	flash_path.write_bytes(flash)

	# Do NOT pass -m 2M to qemu-system-xtensa -machine esp32s3 (breaks MCUboot slot0 verification).
	# Boards using usb_serial_jtag (Heltec V4.3) do not log to uart0, so poll flash until MCUboot
	# clears the slot1 trailer (before the newly booted app mounts/formats LittleFS on sentinel data).
	import time
	proc = subprocess.Popen(
		[
			str(qemu),
			"-nographic",
			"-machine", "esp32s3",
			"-drive", f"file={flash_path},if=mtd,format=raw",
			"-serial", "null",
			"-monitor", "none",
		],
		stdin=subprocess.DEVNULL,
		stdout=subprocess.DEVNULL,
		stderr=subprocess.DEVNULL,
	)
	try:
		deadline = time.monotonic() + 20.0
		while time.monotonic() < deadline:
			with flash_path.open("rb") as fh:
				fh.seek(SLOT1_END - 16)
				if fh.read(16) == b"\xff" * 16:
					break
			time.sleep(0.2)
	finally:
		proc.kill()
		proc.wait(timeout=5)

	after = flash_path.read_bytes()
	# Evaluate byte-slice equality in booleans so pytest never runs difflib over multi-MiB blobs.
	slot0_ok = after[SLOT0_OFF:SLOT0_OFF + len(app)] == app
	trailer_ok = after[SLOT1_END - 16:SLOT1_END] == b"\xff" * 16
	bbs_ok = after[BBS_START:BBS_END] == bbs_sentinel
	nvs_ok = after[NVS_OFF:NVS_END] == nvs_sentinel
	lfs_ok = after[LFS_OFF:LFS_END] == lfs_sentinel
	assert slot0_ok, "MCUboot did not overwrite slot0 from slot1"
	assert trailer_ok, "MCUboot did not clear slot1 trailer"
	assert bbs_ok, "MCUboot overwrite modified bbs_data region"
	assert nvs_ok, "MCUboot overwrite modified NVS region"
	assert lfs_ok, "MCUboot overwrite modified LittleFS region"
