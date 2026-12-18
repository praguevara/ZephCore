# Hardware-in-the-Loop (HIL) Bench Guide

> **Status:** Scaffolding and runbook only (Phase 6). **Not executed on physical hardware yet.**

`tests/meshbench/test_hil.py` provides opt-in smoke checks against real flashed hardware connected over USB CDC / UART. When the HIL environment variables are unset, `pytest` skips all tests in `test_hil.py` cleanly so regular CI and local MeshBench runs are unaffected.

---

## 1. RF Safety & Bench Wiring

Never transmit across boards on a bench without proper attenuation:

1. **Coax + attenuators (recommended):** Connect Node A and Node B antenna ports (and optional Repeater R via a 3-way resistive splitter) through **>= 30 dB** inline SMA attenuators (or inside closed RF shield boxes). Do **not** power on an SX126x/LR1110/LR2021 transmitter without a 50-ohm load or antenna attached.
2. **Isolation from live local mesh:** Use non-production `tempradio` test parameters (`869.618,62.5,8,5,10` by default) inside shielded enclosures or with >= 60 dB total path loss so test frames do not pollute nearby community repeaters.
3. **Flash matching builds:** Flash the target repeater build to both boards before running `test_hil.py`. Wait >= 55 s after boot (or let startup NodeInfo traffic complete) before running RF checks.

---

## 2. Environment Variables

| Variable | Required | Default | Description |
|---|---|---|---|
| `ZTC_HIL_PORT_A` | Yes (all HIL tests) | — | Serial device path for Node A (e.g. `/dev/cu.usbmodem1101` on macOS, `/dev/ttyACM0` on Linux) |
| `ZTC_HIL_PORT_B` | Yes (`test_hil_rf_advert`) | — | Serial device path for Node B |
| `ZTC_HIL_BAUD` | No | `115200` | Serial baud rate |
| `ZTC_HIL_TEMPRADIO` | No | `869.618,62.5,8,5,10` | `tempradio` parameters applied to both nodes for the 10-minute test window |

---

## 3. Running the HIL Checks

`pyserial` is required in the Python environment used for HIL (`pip install pyserial`).

```bash
ZTC_HIL_PORT_A=/dev/cu.usbmodem1101 \
ZTC_HIL_PORT_B=/dev/cu.usbmodem1102 \
python3 -m pytest -v tests/meshbench/test_hil.py
```

Without `ZTC_HIL_PORT_A` set:

```bash
python3 -m pytest -v tests/meshbench/test_hil.py
# -> 2 skipped
```
