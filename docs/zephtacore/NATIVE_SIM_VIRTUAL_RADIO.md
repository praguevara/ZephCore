# `native_sim` + `virtual-sx1262` Integration Spec

> **Status:** Design specification (Phase 4b). Not implemented yet.

This document specifies how to run ZephCore's `native_sim` Linux target against MeshBench's `libvirtualsx1262` shared library and RF engine TCP protocol, so `native_sim` repeaters and companions can join MeshBench scenarios at native CPU speed without full-MCU emulation.

---

## 1. Current `native_sim` Architecture

As documented in [docs/LINUX_NATIVE.md](../LINUX_NATIVE.md):

- **Board manifests & configs:** `zephcore/boards/linux_native/` (`linux_common.conf`, `linux_common.overlay`, `femtofox.*`, `rak6421.*`, `rak6421_pi5.*`).
- **Radio interface:** `native_sim` binds Zephyr's `lora_sx126x` driver over Linux `spidev` (`/dev/spidev*`) and GPIO V2 ioctls (`BUSY`, `DIO1`, `RESET`, optional RF switch GPIOs), driven through ZephCore's radio layer (`zephcore/adapters/radio/LoRaRadio.cpp` and `radio_ops_sx126x.cpp`).
- **Clock mode:** `zephcore/adapters/transport/linux_native_setup.c` registers a `NATIVE_TASK(..., PRE_BOOT_2, 1)` calling `hwtimer_set_real_time_mode(true)` because real hardware asserts `BUSY`/`DIO1` in wall-clock time.
- **Companion host transport:** TCP listener on port `5000` (`zephcore/adapters/transport/TcpCompanionTransport.c`), using MeshCore `<`/`>` USB framing.

---

## 2. MeshBench `virtual-sx1262` Contract (ABI 1.7–1.9)

MeshBench bundles `libvirtualsx1262.{so,dylib}` (`MeshBench/virtual-sx1262`, MIT license). From `VirtualSX1262Lib.cs` and `VirtualSX1262Engine.cs` in MeshBench 0.5.0:

1. **Chip C API (minimum byte-SPI floor ABI 1.3; structs laid out at ABI 1.7, 52 bytes each):**
   - Lifecycle & wiring: `AbiVersion`, `Create`, `Destroy`, `SetDio1Callback`, `SetFemEnabled`.
   - Byte-at-a-time SPI bus: `SpiBegin`, `SpiByte`, `SpiEnd`, plus `Busy` pin poll.
   - Simulation time & air delivery: `Tick`, `SetChannelBusy`, `DeliverFrame`, `TransmitFinished`, `TakeTx`.
   - Introspection structs: `VsxState` (52 bytes: `FreqHz`, `BandwidthHz`, `PreambleSyms`, `IrqMask`, `IrqFlags`, `SpreadingFactor`, `CodingRate`, `Mode`, `TxPowerDbm`, `RxGainReg`, `FemAtTx`, `Dio1Mask`, CAD/sync/modem/RX-duty fields) and `VsxCounters` (52 bytes: `IrqReads`, `BusyReads`, `BusyMs`, `SpuriousRaises`, `PreambleRaises`, `FramesDropped`, `IrqSuppressed`, `CadRuns`, `CadDetections`, `SyncMismatches`, `ParamsRejected`, `StatRxPackets`, `StatCrcErrors`, `StatHeaderErrors`).

2. **Engine TCP Wire Protocol (`VirtualSX1262Engine.cs`):**
   - Messages carried between each emulated/virtual node peripheral and MeshBench's engine over TCP socket:
     - `Frame = 0x01` (TX frame to engine / RX frame delivered to node)
     - `Tick = 0x02` (simulation clock advance)
     - `Ack = 0x03` (step acknowledgment)
     - `TxDone = 0x04` (notification that air transmission completed)
     - `ChannelBusy = 0x08` (CAD / channel occupancy state)
     - `RadioStats = 0x09` (snapshot of `VsxState` + `VsxCounters`)
     - `Signal = 0x0C` (RSSI/SNR metadata)

---

## 3. Recommended Seam in ZephCore

Two integration points are possible; **Option A** preserves the real Zephyr SX126x driver stack verbatim and matches how Renode attaches to `virtual-sx1262`:

### Option A — Zephyr SPI + GPIO Virtual Bus Driver for `native_sim` (Recommended)

Implement a POSIX/native-only Zephyr driver (`zephcore/boards/linux_native/meshbench_virtual.conf` + `meshbench_virtual.overlay` + small host shim behind a dedicated Kconfig symbol, never gated on board name per `AGENTS.md` §8):

1. **SPI device (`dt-bindings` / Zephyr `spi_driver_api`):**
   - `transceive()` translates each CS assertion into `SpiBegin()` -> loop `SpiByte()` -> `SpiEnd()` on a single loaded `vsx` instance (`dlopen(getenv("MESHBENCH_RADIO_LIB"))`).
2. **GPIO controller emulator (single DT node for SX1262 `BUSY`, `DIO1`, `RESET`, `TXEN`/`RXEN`):**
   - `BUSY` reads `Busy()`.
   - `DIO1` edge callback (`SetDio1Callback`) dispatches into a Zephyr GPIO interrupt work/ISR hook to trigger the upstream `sx1262` driver's existing `DIO1` handler cleanly on the main/work context.
   - `RESET` recreates or resets chip state (and respects `TXEN`/`RXEN` FEM control via `SetFemEnabled`).
3. **Simulation clock & TCP bridge (`virtual_clock`):**
   - **Critical constraint:** `zephcore/adapters/transport/linux_native_setup.c` forces `hwtimer_set_real_time_mode(true)` unconditionally at `PRE_BOOT_2`. With a virtual radio, virtual `Tick` advances (`Tick = 0x02`) must drive both `Tick()` in `libvirtualsx1262` AND Zephyr's POSIX OS timer (`--no-rt` or an explicit `CONFIG_ZEPHCORE_VIRTUAL_RADIO` guard skipping `hwtimer_set_real_time_mode(true)` and stepping time via engine ticks).
   - A small TCP client thread/loop connects to MeshBench's engine endpoint (configured via env/CLI), drains `Tick`/`Frame`/`ChannelBusy`/`TxDone`/`Signal`, and forwards `TakeTx()` payloads (`0x01`) + `RadioStats` (`0x09`).

### Option B — Direct `LoRaRadioOps` Replacement (Not Recommended)

Bypassing Zephyr's SPI/SX1262 driver in `zephcore/adapters/radio/` is smaller initially, but fails to test Zephyr's `sx1262` command encoding, warm-start sleep retention, PA ramp tables, and `BUSY`/`DIO1` timing bugs (violating `AGENTS.md` root-cause coverage goals).

---

## 4. Phased Implementation Plan

1. **Milestone 1 — Clock & Kconfig Gate (`virtual_radio`):**
   - Done: `CONFIG_ZEPHTACORE_VIRTUAL_SX1262` (depends on `BOARD_NATIVE_SIM`) gates off real-time wall-clock forcing in `zephcore/adapters/transport/linux_native_setup.c`. Draft fragment added at `zephcore/boards/linux_native/meshbench_virtual.conf`.
2. **Milestone 2 — Local SPI/GPIO Shim (`dlopen`):**
   - Done: `zephcore/helpers/vsx/VsxLoader.h` (`Library`, ABI 1.3–1.9, all 18 `vsx_*` symbols, `Chip`) verified by `ZTC-VSX-004` against live `libvirtualsx1262.dylib`.
   - Done: `zephcore/helpers/vsx/VsxBusBridge.h` (`BusBridge` + `loadEnvConfig()`/`parsePort()`) wraps `Chip` + `TcpEngineClient::withChip()` for `BUSY`, `DIO1`, `RESET`, `TXEN`/`RXEN` FEM tracking, and serialized byte-SPI transactions, verified by `ZTC-VSX-006`.
3. **Milestone 3 — Engine TCP Client & MeshBench `native` Runner:**
   - Done: `zephcore/helpers/vsx/VsxTcpClient.h` (`Frame 0x01`, `Tick 0x02`, `Ack 0x03`, `TxDone 0x04`, `ChannelBusy 0x08`, `RadioStats 0x09`, `Signal 0x0C`, unknown kinds skipped, `settle()` outside the chip mutex), verified by `ZTC-VSX-005` loopback test against `libvirtualsx1262.dylib`.
   - **Next (on Linux `native_sim`):**
     1. Add a Zephyr `spi_driver_api` + GPIO controller DT driver shim calling `ztc::vsx::BusBridge` (`zephcore/boards/linux_native/meshbench_virtual.overlay` replacing `spidev`/`gpio-v2`).
     2. Build `west build -b native_sim zephcore -- -DEXTRA_CONF_FILE="boards/linux_native/meshbench_virtual.conf"` inside Linux/Docker or Ubuntu CI.
     3. Add a MeshBench `native` runner preset so `native_sim` nodes attach to `MESHBENCH_ENGINE_HOST`/`MESHBENCH_ENGINE_PORT`.
4. **Milestone 4 — Companion + Repeater Hybrid Topology:**
   - Connect MeshBench `companion` / `repeater` suites across mixed nRF52840 Renode nodes and native-speed Linux `native_sim` repeaters, reusing `TcpCompanionTransport.c` (port `5000` -> `127.0.0.1:<port>` per instance).
