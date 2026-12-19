# Renode nRF52840 RTC: no OVRFLW event, Zephyr uptime jumps after 512 s

Draft for [renode/renode](https://github.com/renode/renode/issues) (model) and
[MeshBench](https://github.com/MeshBench/meshbench/issues) (bundles Renode 1.16.1 in 0.5.0). Not filed yet.

## Summary

On the emulated nRF52840, a Zephyr application that uses RTC1 as its system timer (`nrf_rtc_timer.c`, the
default) sees its uptime jump by about 2^32 RTC cycles (131072 s at 32768 Hz) shortly after the 24-bit
RTC counter wraps at 2^24 / 32768 Hz = 512 s. Timers and console output then stop. On silicon the RTC
raises the OVRFLW event at the wrap; Zephyr enables that interrupt and counts it (`overflow_cnt` in
`rtc_nrf_isr`) to extend the counter to 64 bits.

In renode-infrastructure `src/Emulator/Peripherals/Peripherals/Timers/NRF52840_RTC.cs` (master, read
2026-12-18) OVRFLW is only a tagged flag in INTENSET and EVTEN, and the `TriggerOverflow` task (TRIGOVRFLW)
has no register definition. The model does not raise the overflow event or interrupt. That is the likely
cause; the exact path inside Zephyr from the missing event to a +2^32-cycle step was not traced.

## Reproduction

* MeshBench 0.5.0 bundled for macOS arm64, headless, two RAK4631 nodes running the same ZephtaCore repeater
  image (Zephyr `e642f1831`, `drivers/timer/nrf_rtc_timer.c` unmodified), linked at 95 dB.
* After boot, every 20 s of engine time each node is sent `stats-core` and `uptime_secs` is read from the reply.

| Engine time (ms) | NodeA uptime (s) | NodeB uptime (s) |
|---:|---:|---:|
| 501310 | 502 | 503 |
| 522500 | 523 | 524 |
| 543670 | 131612 | 131612 |
| 564880 | no reply (output stops mid-line) | no reply |

Until the wrap the firmware uptime follows engine time within about 2 s. Both nodes jump together, by
131089 s against 21 s of engine time. An earlier run with 30 s steps saw the same jump at 553910 ms
([BBS_STORAGE_VALIDATION.md](../BBS_STORAGE_VALIDATION.md)).

## Expected

The counter wraps to 0 and sets EVENTS_OVRFLW. When INTENSET.OVRFLW is set, the RTC interrupt fires. The
TRIGOVRFLW task sets the counter to 0xFFFFF0 (nRF52840 Product Specification, RTC chapter).

## Effect on ZephtaCore

* Every nRF52840 MeshBench run is limited to about 512 s of firmware uptime per Renode launch. In
  `tests/meshbench/test_bbs.py`, five of the six multi-sweep sync cases (`bbs_sync_reset_rejoin`,
  `bbs_sync_chain_3nodes`, `bbs_sync_peer_revoke`, `bbs_sync_window_32`, `bbs_sync_mesh_4bbs`) failed
  on 2026-12-18 with a console reply cut mid-line, the same signature as the probe.
* `bbs_sync_route_recovery` failed differently: it timed out waiting for NodeB's first post, its consoles
  replied to the end, and the recorded radio events stop at 164 s of engine time, before the wrap. Its cause
  is open.
* The firmware is not implicated by this: the wrap path is stock Zephyr, and real RTC hardware raises
  OVRFLW. Neither does the simulator clear it: nothing after 512 s of uptime is evidence about the firmware
  until the model is fixed.

## Options

1. Fix the model upstream: raise OVRFLW at the wrap (event, interrupt, PPI if modelled) and implement
   TRIGOVRFLW.
2. Until then, carry a fixed `NRF52840_RTC` in the lab the way `tests/meshbench/saadc.patch` patches
   the SAADC model, if MeshBench loads an RTC override from its support directory (not checked).
3. Splitting a case so each Renode launch stays under 500 s does not keep what it checks. MeshBench 0.5.0
   does not carry NVS, LittleFS or the BBS partition across launches (MESHBENCH.md, finding 4), so a new
   launch starts from blank storage. A CLI `reboot` inside one launch keeps flash and restarts RTC1, but it
   also drops the sync state in RAM and its timers, which a node running for hours never does. The sync
   protocol itself needs more than one 512 s sweep for these cases. Fixing the model is the way to cover them.
