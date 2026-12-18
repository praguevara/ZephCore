---
name: meshbench
description: >-
  Run and interpret MeshBench multi-node RF/Renode simulations for nRF52840 (RAK4631)
  and direct MCUboot/QEMU ESP32-S3 tests using MeshBench's bundled qemu-system-xtensa.
  Use when validating ZephtaCore firmware builds in emulation or debugging MeshBench/QEMU limits.
---

# MeshBench Simulation & QEMU Guide

MeshBench (`v0.5.0`) is an RF-accurate MeshCore network simulator bundling **Renode** (for nRF52840) and **Espressif `qemu-system-xtensa` (`v9.2.2_meshbench_sx1262_16`)** (for ESP32/ESP32-S3) with a virtual SX1262 model and shared RF engine. No external MeshBench MCP server exists; invoke it via CLI/`pytest` or direct emulator binaries.

Reference docs in this repo:
- [docs/zephtacore/MESHBENCH.md](../../docs/zephtacore/MESHBENCH.md)
- [docs/zephtacore/MESHBENCH_ROADMAP.md](../../docs/zephtacore/MESHBENCH_ROADMAP.md)

---

## 1. Preparing the Isolated Lab (`ZTC_LAB`)

Always use a short scratch directory without spaces (e.g. `/tmp/ztc-meshbench.*`), never inside the repo:

```bash
export ZTC_LAB=$(mktemp -d /tmp/ztc-meshbench.XXXXXX)
python3.12 -m venv "$ZTC_LAB/venv"
source "$ZTC_LAB/venv/bin/activate"
python -m pip install -r tests/meshbench/requirements.txt
bash tests/meshbench/prepare.sh "$ZTC_LAB"
```

`prepare.sh` downloads and SHA-256 verifies:
- Official MeshCore references (`official.uf2` 1.14.1, `peer.uf2` 1.19.0), `stable.uf2`, `upstream.uf2`
- Nordic `s140-6.1.1` SoftDevice
- MeshBench `v0.5.0` bundle (`MeshBench.app` on macOS arm64, `meshbench` tarball on Linux x86_64) and patches `NRF52840_SAADC.cs` (`saadc.patch`).

---

## 2. nRF52840 / RAK4631 Multi-Node Suite (Renode)

Build the candidate UF2s in a seeded workspace (`source "$HOME/zephyr-seed/env.sh"`):

```bash
west build -b rak4631 zephcore --pristine -d build-rak4631-rep -- \
  -DEXTRA_CONF_FILE="boards/common/repeater.conf;boards/common/zephtacore.conf"
west build -b rak4631 zephcore --pristine -d build-rak4631-comp -- \
  -DEXTRA_CONF_FILE="boards/common/zephtacore.conf"

export ZTC_UF2="$PWD/build-rak4631-rep/zephyr/zephyr.uf2"
export ZTC_COMPANION="$PWD/build-rak4631-comp/zephyr/zephyr.uf2"
```

Run sequentially (never parallelize across cases; each case launches 2–4 Renode processes):

```bash
source "$ZTC_LAB/venv/bin/activate"
python -m pytest -v tests/meshbench/test_relay.py --junitxml="$ZTC_LAB/report.xml"
# Or filter specific cases:
# -k "candidate or persistence or chain or mixed_chain or companion or relayed_interop or remote_admin"
python tests/meshbench/report.py "$ZTC_LAB"
```

### nRF52840 Gotchas & Limits
- **Persistence**: `NRF52840_NVMC.Keep()` only preserves `0xED000..0xF4000` across separate Renode launches, missing ZephtaCore `NVS` (`0xD0000`) and `LittleFS` (`0xD4000`). Use CLI `reboot` inside the same Renode instance (`persistence` case).
- **No bootloader/OTA coverage**: Renode loads the `.uf2` directly at `0x26000`; it does **not** exercise Adafruit DFU (single/dual-bank), GDFU, or BLE OTA.
- **Timing**: Do not set `MESHBENCH_RENODE_LOCKSTEP=1` (14x slower, breaks official MeshCore `TxDone`).
- **24-bit `RTC1` wrap-around (`~512 s` after boot / `~536 s` sim time)**: `2^24 / 32,768 Hz = 512.0 s`. Around `~536 s` simulated time, Renode's nRF52840 `RTC1` wraps and causes Zephyr `k_uptime_get()` on all running nodes simultaneously to jump by `+131,072 s` (`2^32 / 32,768 Hz`), stalling timers and console output. Keep single-run Renode simulations under `< 500 s` simulated time until Renode's `NRF52840_RTC` model is patched.

---

## 3. ESP32-S3 Direct Emulation (`qemu-system-xtensa`)

MeshBench's `firmware.import` currently **rejects** Zephyr `--sysbuild` ESP32-S3 images because it checks for an ESP-IDF partition table at `0x8000` (Zephyr places MCUboot directly at `0x00000` and uses devicetree partitions).

To test **MCUboot + partition layout + upgrade behavior** directly on ESP32-S3, invoke the bundled `qemu-system-xtensa` binary directly:
- macOS: `"$ZTC_LAB/MeshBench.app/Contents/Resources/emulators/qemu/bin/qemu-system-xtensa"`
- Linux: `"$ZTC_LAB/meshbench/qemu-system-xtensa"` (or under `emulators/qemu/bin/`)

### Constructing a 16 MiB Raw Flash Image

```python
from pathlib import Path

buf = bytearray([0xFF]) * (16 * 1024 * 1024)
mcuboot = Path("build/mcuboot/zephyr/zephyr.bin").read_bytes()
app = Path("build/zephcore/zephyr/zephyr.signed.bin").read_bytes()
buf[0:len(mcuboot)] = mcuboot
buf[0x10000:0x10000 + len(app)] = app
Path("/tmp/ztc-qemu-lab/flash16m.bin").write_bytes(buf)
```

Boot command:

```bash
"$QEMU" -nographic -machine esp32s3 \
  -drive file=/tmp/ztc-qemu-lab/flash16m.bin,if=mtd,format=raw \
  -serial stdio -monitor none
```

### Testing Real MCUboot `OVERWRITE_ONLY_FAST` Upgrades (`slot1 -> slot0`)
Stage `zephyr.signed.bin` at `slot1_partition` (`0x7D6000` on 16 MiB V4.3) and write the MCUboot magic trailer at `slot1_end` (`0xF9C000`):
- `slot1_end - 16`: `77 c2 95 f3 60 d2 ef 7f 35 52 50 0f 2c b6 79 80` (`BOOT_MAGIC`)
- `slot1_end - 28`: `0x01` (`image_ok`, aligned to `BOOT_MAX_ALIGN=4`)

Fill `bbs_data` (`[0x310000, 0x7C0000)`), `NVS` (`0xF9C000`), and `LittleFS` (`0xFA0000`) with known sentinels before booting, then compare the flash file byte-by-byte after MCUboot logs `Jumping to the first image slot` to verify zero unintended sector erases.

### ESP32-S3 QEMU Pitfalls (Verified on Heltec V4.3)
1. **Do NOT pass `-m 2M` to `qemu-system-xtensa -machine esp32s3`**: it overrides system RAM layout and causes MCUboot to fail primary slot verification (`E: Image in the primary slot is not valid!`). Leave `-m` unset.
2. **`usb_serial_jtag` is a stub**: boards using USB-Serial-JTAG (`heltec_wifi_lora32_v43`) produce no output on `-serial stdio` unless a temporary DTS overlay sets `chosen { zephyr,console = &uart0; zephyr,shell-uart = &uart0; };`.
3. **Unmodeled Heltec V4.3 peripherals**: Quad PSRAM (`E (quad_psram)`), WiFi PHY calibration (`PHY: error: pll_cal exceeds 2ms!!!`), and bare SX1262 SPI without `-device sx1262` block reaching the interactive CLI on V4.3 in QEMU.

---

## 4. What Still Requires Physical Hardware
Always state clearly in reports that emulation does **not** cover:
- Real WiFi HTTP OTA (`wifi_ota.c`), BLE OTA, or USB/UF2/DFU/GDFU bootloaders
- Real QSPI NOR flash / power-loss during `mc.bbs.repair` or `mc.bbs.reset`
- Real RF sensitivity, FEM/PA (`KCT8103L`), and deep-sleep current draw
