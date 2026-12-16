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
	flash[SLOT0_OFF:SLOT0_OFF + len(app)] = app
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
	proc = subprocess.Popen(
		[
			str(qemu),
			"-nographic",
			"-machine", "esp32s3",
			"-drive", f"file={flash_path},if=mtd,format=raw",
			"-serial", "stdio",
			"-monitor", "none",
		],
		stdout=subprocess.PIPE,
		stderr=subprocess.STDOUT,
		text=True,
		errors="replace",
	)
	output_lines = []
	jumped = False
	try:
		assert proc.stdout is not None
		import time
		deadline = time.monotonic() + 60
		while time.monotonic() < deadline:
			line = proc.stdout.readline()
			if not line:
				if proc.poll() is not None:
					break
				continue
			output_lines.append(line)
			if "Jumping to the first image slot" in line:
				jumped = True
				break
	finally:
		proc.terminate()
		try:
			proc.wait(timeout=5)
		except subprocess.TimeoutExpired:
			proc.kill()

	log_text = "".join(output_lines)
	assert jumped, f"MCUboot did not complete slot1->slot0 overwrite:\n{log_text}"

	after = flash_path.read_bytes()
	assert after[BBS_START:BBS_END] == bbs_sentinel, "MCUboot overwrite modified bbs_data region"
	assert after[NVS_OFF:NVS_END] == nvs_sentinel, "MCUboot overwrite modified NVS region"
	assert after[LFS_OFF:LFS_END] == lfs_sentinel, "MCUboot overwrite modified LittleFS region"
