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
- [docs/zephtacore/MESHBENCH.md](../../../docs/zephtacore/MESHBENCH.md)
- [docs/zephtacore/MESHBENCH_ROADMAP.md](../../../docs/zephtacore/MESHBENCH_ROADMAP.md)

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
python -m pytest --collect-only -q tests/meshbench/test_relay.py > "$ZTC_LAB/collected.txt"
python -m pytest -v tests/meshbench/test_relay.py --junitxml="$ZTC_LAB/report.xml"
# Or filter specific cases (then collect with the same -k):
# -k "candidate or persistence or chain or mixed_chain or companion or relayed_interop or remote_admin"
python tests/meshbench/report.py --check --expect-skip 'test_relay.py::test_relay[soak]' "$ZTC_LAB"
```

### nRF52840 Gotchas & Limits
- **Persistence**: `NRF52840_NVMC.Keep()` only preserves `0xED000..0xF4000` across separate Renode launches, missing ZephtaCore `NVS` (`0xD0000`) and `LittleFS` (`0xD4000`). Use CLI `reboot` inside the same Renode instance (`persistence` case).
- **No bootloader/OTA coverage**: Renode loads the `.uf2` directly at `0x26000`; it does **not** exercise Adafruit DFU (single/dual-bank), GDFU, or BLE OTA.
- **Engine preset**: the engine times every frame (and the chip's TxDone) by the project preset, `EU/UK (Narrow)` by default, not by the modulation the firmware set. Call `wb.call("radio.preset", {"preset": ...})` after placing the nodes, with the preset that matches their radio, or a faster modulation outlasts the SX1262 TX timeout ([report](../../../docs/zephtacore/upstream-reports/meshbench-engine-airtime.md)).
- **Timing**: Do not set `MESHBENCH_RENODE_LOCKSTEP=1` (14x slower, breaks official MeshCore `TxDone`).
- **RTC overflow**: Renode's bundled `NRF52840_RTC` has no OVRFLW event, so Zephyr's uptime jumps and timers stop after 512 s. `tests/meshbench/renode` loads `tests/meshbench/ZtcNRF52840_RTC.cs` for ZephtaCore nodes; official nodes keep the bundled model. See `docs/zephtacore/upstream-reports/renode-nrf52840-rtc-overflow.md`.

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

## 5. BBS firmware matrix

For storage and host tests see [bbs-beta](../bbs-beta/SKILL.md). Use one immutable UF2 per run. A second build in the same folder can silently change the hash after import. Compare the SHA-256 from `results/<case>/images.json` with the exact firmware file. Preserve results before repeating a case. Use separate lab roots for concurrent runs. The tests clear old case output.

Run from the prepared checkout with the Zephyr environment active. Keep the emulator venv separate from west. Use the existing ZTC_LAB from section 1. The full RAK4631 image below is for simulation only.

```sh
conf="boards/common/repeater.conf;boards/common/zephtacore.conf"
west build --pristine -b rak4631 zephcore -d "$ZTC_LAB/lite" -- -DEXTRA_CONF_FILE="$conf;boards/common/bbs_lite.conf"
west build --pristine -b rak4631 zephcore -d "$ZTC_LAB/full" -- -DEXTRA_CONF_FILE="$conf" -DCONFIG_ROM_END_OFFSET=0x28000 -DCONFIG_ZEPHCORE_REPEATER_BBS=y -DCONFIG_FILE_SYSTEM_MKFS=y -DEXTRA_DTC_OVERLAY_FILE=boards/common/bbs_lite.overlay
west build --pristine -b rak4631 zephcore -d "$ZTC_LAB/comp" -- -DEXTRA_CONF_FILE=boards/common/zephtacore.conf
export ZTC_BBS_LITE_UF2="$ZTC_LAB/lite/zephyr/zephyr.uf2"
export ZTC_BBS_UF2="$ZTC_LAB/full/zephyr/zephyr.uf2"
export ZTC_COMPANION="$ZTC_LAB/comp/zephyr/zephyr.uf2"
"$ZTC_LAB/venv/bin/python" -m pytest -v tests/meshbench/test_bbs.py -k 'lite_rotation or lifecycle_isolation or sync_pair or private_no_public_leak or companion_dm' --junitxml="$ZTC_LAB/bbs.xml"
```

Inspect selected, skipped and failed cases independently. The six long multi-sweep cases are outside this smoke set because each takes 15 to 50 minutes. Check whether Renode still needs the RTC model when upgrading it. The Lite test posts 140 messages to a 160 KiB volume and can take over ten minutes. An empty redirected pytest log alone gives no evidence of a hang. Check the per-case engine log, process lifetime and console traces before intervening.

For the V4.3 sysbuild root containing both mcuboot and zephcore directories, use the repository test instead of manually editing a flash dump.

```sh
export ZTC_ESP32S3_BUILD="$ZTC_LAB/v43"
"$ZTC_LAB/venv/bin/python" -m pytest -v tests/meshbench/test_esp32s3_mcuboot.py
```

Report the verified memory regions and the image hash. Keep the original loader, logs and signed image together. This check covers the emulated upgrade path only.

## 6. Reading a failure

A failure is a finding until it is classified. Decide which of three it is, with evidence, before changing anything:

| Class | Action |
|---|---|
| ZephtaCore firmware | Fix the firmware, with host tests and the case before/after |
| Upstream behaviour (ZephCore, MeshCore, Meshtastic) | File an issue or PR upstream; a fork change only with an ADR |
| Simulator artefact | Prove it, fix the measurement (never the expectation) and report it to MeshBench |

Never reorder, relax or retry a test to avoid a collision or a hard case that can happen on a real mesh.
`report.py --check` gives each case a verdict (functional failure, infrastructure error, expected or
unexpected skip, missing); a functional failure is still not proof of a firmware bug.

Known causes, 2026-12:

- **Clocks disagree.** Free-running Renode nodes keep their own clock: firmware time against engine time
  measured 0.09x-3.7x, Arduino images 6-27x behind, worse on a loaded host. Engine-time gaps between two
  nodes' transmissions do not show what the firmware timing would do on air. Bound windows by the node's
  own `uptime_secs` from `stats-core` (`test_relay.py`); upstream: MeshBench/meshbench#774.
- **An engine `rx` is not a firmware reception.** virtual-sx1262 drops a frame if the chip is not back in RX
  within about 50 ms of its end; a slow firmware misses it. Compare with `stats-packets` counters;
  `node.radio` returns no chip counters for Renode nodes.
- **Engine radio differs from the chip's.** The engine takes airtime and `TxDone` from the node's project radio
  (default `EU/UK (Narrow)`, SF8 CR 4/8), not from what the firmware sets (MeshBench/meshbench#830). If it exceeds
  2 x the firmware's airtime + 100 ms the Zephyr driver aborts the TX and the node's own frames overlap. Use
  `tests/meshbench/radio_profile.py`: `apply_engine()` after placing every node (before, `radio.preset` answers
  `nodes: 0`), `tempradio()` on Zephyr repeaters, `set radio` + `reboot` on official ones. `ZTC_RADIO_PRESET`
  selects the preset (default `Portugal 868`). Check `results/<case>/radio.json` and the `ms on air` of each event
  before comparing timings. It does not explain slot ties or an official node that counts no reception.
- **CAD is modelled** (virtual-sx1262 `src/cad.cpp`): two nodes in different LBT slots do not collide,
  two in the same slot do.
- **Forward slot ties are real.** Two repeaters that hear the same flood and draw the same LBT slot collide
  at their common neighbour (about 1 in 10 at the 10-slot floor). `diamond` and `route_recovery` fail at
  that rate: liquidraver/ZephCore#137, docs/zephtacore/FORWARD_SLOT_TIE_STUDY.md when merged.
- **Host load causes failures.** One MeshBench lab at a time on a laptop; with several running (load average
  above 30) official nodes miss boot banners or do not transmit an accepted advert. Repeat on a quiet host
  before drawing a conclusion.

## 7. Local first, CI once

Iterate locally on the affected cases, several runs each. Dispatch `tests.yml` once per PR when it is
ready, for Linux evidence (the Linux runner shows failures macOS does not, e.g. a console socket
`Address already in use`). Merging a PR that changes `.github/workflows/` with `gh` needs the
`workflow` token scope (`gh auth refresh -h github.com -s workflow`).
