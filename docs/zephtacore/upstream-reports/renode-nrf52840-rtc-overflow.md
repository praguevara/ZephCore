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
* With the fix below, `bbs_sync_reset_rejoin` passes (2026-12-18, 24 min) and sync traffic continues past 512 s in the
  others. They stop for other reasons, not the RTC (MESHBENCH.md).
* `bbs_sync_route_recovery` failed differently: it timed out waiting for NodeB's first post, its consoles
  replied to the end, and the recorded radio events stop at 164 s of engine time, before the wrap. It is a
  different simulator gap: [meshbench-runtime-radio-airtime.md](meshbench-runtime-radio-airtime.md).
* The firmware is not implicated by this: the wrap path is stock Zephyr, and real RTC hardware raises
  OVRFLW. Neither does the simulator clear it: nothing after 512 s of uptime is evidence about the firmware
  until the model is fixed.

## Fix

`tests/meshbench/ZtcNRF52840_RTC.cs` is the 1.16.1 model (renode-infrastructure `add012af`, unchanged on master)
with the changes below. `tests/meshbench/renode` compiles it with `i @` and swaps rtc0, rtc1 and rtc2 for it on
ZephtaCore nodes. Official MeshCore nodes keep the bundled model, as for the other platform changes. The
same change as a patch against renode-infrastructure:

```diff
--- a/src/Emulator/Peripherals/Peripherals/Timers/NRF52840_RTC.cs
+++ b/src/Emulator/Peripherals/Peripherals/Timers/NRF52840_RTC.cs
@@ -13,6 +13,7 @@
 using Antmicro.Renode.Logging;
 using Antmicro.Renode.Peripherals.Bus;
 using Antmicro.Renode.Peripherals.Miscellaneous;
+using Antmicro.Renode.Time;
 
 namespace Antmicro.Renode.Peripherals.Timers
 {
@@ -36,7 +37,8 @@
             {
                 var j = i;
                 // counters are 24-bits
-                innerTimers[i] = new ComparingTimer(machine.ClockSource, InitialFrequency, this, $"compare{i}", eventEnabled: true, limit: 0xFFFFFF, compare: 0xFFFFFF);
+                // the limit is the period, 2^24, so COUNTER reaches 0xFFFFFF and CC 0xFFFFFF matches.
+                innerTimers[i] = new ComparingTimer(machine.ClockSource, InitialFrequency, this, $"compare{i}", eventEnabled: true, limit: CounterSpan, compare: 0xFFFFFF);
                 innerTimers[i].CompareReached += () =>
                 {
                     this.Log(LogLevel.Noisy, "IRQ #{0} triggered", j);
@@ -49,6 +51,18 @@
                 };
             }
 
+            // counts with the compare timers and fires when COUNTER wraps to 0.
+            overflowTimer = new LimitTimer(machine.ClockSource, InitialFrequency, this, "overflow", limit: CounterSpan, direction: Direction.Ascending, workMode: WorkMode.Periodic, eventEnabled: true);
+            overflowTimer.LimitReached += () =>
+            {
+                overflowEvent.Value = true;
+                if(overflowEventEnabled.Value)
+                {
+                    EventTriggered?.Invoke((uint)Register.Overflow);
+                }
+                UpdateInterrupts();
+            };
+
             tickTimer = new LimitTimer(machine.ClockSource, InitialFrequency, this, "tick", eventEnabled: true, limit: 0x1);
             tickTimer.LimitReached += () =>
             {
@@ -77,6 +91,7 @@
                 timer.Reset();
             }
             tickTimer.Reset();
+            overflowTimer.Reset();
             IRQ.Unset();
         }
 
@@ -94,6 +109,7 @@
                 {
                     timer.Enabled = global.Value;
                 }
+                overflowTimer.Enabled = global.Value;
             }
 
             // due to optimization reasons we try to keep
@@ -140,13 +156,29 @@
                                 timer.Value = 0;
                             }
                             tickTimer.Value = 0;
+                            overflowTimer.Value = 0;
                         }
                     })
                     .WithReservedBits(1, 31)
                 },
+                // TASKS_TRIGOVRFLW sets COUNTER to 0xFFFFF0.
+                {(long)Register.TriggerOverflow, new DoubleWordRegister(this)
+                    .WithFlag(0, FieldMode.Write, name: "TASKS_TRIGOVRFLW", writeCallback: (_, value) =>
+                    {
+                        if(value)
+                        {
+                            foreach(var timer in innerTimers)
+                            {
+                                timer.Value = TriggeredOverflowValue;
+                            }
+                            overflowTimer.Value = TriggeredOverflowValue;
+                        }
+                    })
+                    .WithReservedBits(1, 31)
+                },
                 {(long)Register.InterruptEnableSet, new DoubleWordRegister(this)
                     .WithFlag(0, out tickInterruptEnabled, FieldMode.Set | FieldMode.Read, name: "TICK")
-                    .WithTaggedFlag("OVRFLW", 1)
+                    .WithFlag(1, out overflowInterruptEnabled, FieldMode.Set | FieldMode.Read, name: "OVRFLW")
                     .WithReservedBits(2, 14)
                     .WithFlags(16, numberOfEvents, out compareInterruptEnabled, FieldMode.Set | FieldMode.Read, name: "COMPARE")
                     .WithChangeCallback((_, __) =>
@@ -159,7 +191,9 @@
                     .WithFlag(0, name: "TICK",
                           writeCallback: (_, value) => tickInterruptEnabled.Value &= !value,
                           valueProviderCallback: _ => tickInterruptEnabled.Value)
-                    .WithTaggedFlag("OVRFLW", 1)
+                    .WithFlag(1, name: "OVRFLW",
+                          writeCallback: (_, value) => overflowInterruptEnabled.Value &= !value,
+                          valueProviderCallback: _ => overflowInterruptEnabled.Value)
                     .WithReservedBits(2, 14)
                     .WithFlags(16, numberOfEvents, name: "COMPARE",
                           writeCallback: (j, _, value) => compareInterruptEnabled[j].Value &= !value,
@@ -187,21 +221,28 @@
                             timer.Divider = value + 1;
                         }
                         tickTimer.Divider = value + 1;
+                        overflowTimer.Divider = value + 1;
                     })
                     .WithReservedBits(12, 20)
                 },
                 {(long)Register.EventEnable, new DoubleWordRegister(this)
+                   .WithFlag(1, out overflowEventEnabled, name: "OVRFLW")
                    .WithFlags(16, numberOfEvents, out compareEventEnabled, name: "COMPARE")
                 },
                 {(long)Register.EventSet, new DoubleWordRegister(this)
                    .WithTaggedFlag("TICK", 0)
-                   .WithTaggedFlag("OVRFLW", 1)
+                   .WithFlag(1, name: "OVRFLW",
+                         writeCallback: (_, val) => overflowEventEnabled.Value |= val,
+                         valueProviderCallback: _ => overflowEventEnabled.Value)
                    .WithReservedBits(2, 14)
                    .WithFlags(16, numberOfEvents,
                          writeCallback: (i, _, val) => compareEventEnabled[i].Value |= val,
                          valueProviderCallback: (i, _) => compareEventEnabled[i].Value)
                 },
                 {(long)Register.EventClear, new DoubleWordRegister(this)
+                   .WithFlag(1, name: "OVRFLW",
+                         writeCallback: (_, val) => overflowEventEnabled.Value &= !val,
+                         valueProviderCallback: _ => overflowEventEnabled.Value)
                    .WithFlags(16, numberOfEvents,
                          writeCallback: (i, _, val) => compareEventEnabled[i].Value &= !val,
                          valueProviderCallback: (i, _) => compareEventEnabled[i].Value)
@@ -210,6 +251,11 @@
                    .WithFlag(0, out tickEvent, name: "EVENTS_TICK")
                    .WithReservedBits(1, 31)
                    .WithWriteCallback((_, __) => UpdateInterrupts())
+                },
+                {(long)Register.Overflow, new DoubleWordRegister(this)
+                   .WithFlag(0, out overflowEvent, name: "EVENTS_OVRFLW")
+                   .WithReservedBits(1, 31)
+                   .WithWriteCallback((_, __) => UpdateInterrupts())
                 }
             };
 
@@ -258,6 +304,7 @@
             }
 
             flag |= tickEvent.Value && tickInterruptEnabled.Value;
+            flag |= overflowEvent.Value && overflowInterruptEnabled.Value;
             IRQ.Set(flag);
         }
 
@@ -265,6 +312,12 @@
         private IValueRegisterField prescaler;
         private IFlagRegisterField tickInterruptEnabled;
         private IFlagRegisterField tickEvent;
+        private IFlagRegisterField overflowInterruptEnabled;
+        private IFlagRegisterField overflowEventEnabled;
+        private IFlagRegisterField overflowEvent;
+        private readonly LimitTimer overflowTimer;
+        private const ulong CounterSpan = 0x1000000;
+        private const ulong TriggeredOverflowValue = 0xFFFFF0;
 
         private DoubleWordRegisterCollection registers;
         private IFlagRegisterField[] compareEventEnabled;
```

The counter period also changes from 0xFFFFFF to 2^24: with `limit: 0xFFFFFF` the ComparingTimer wraps
when it reaches 0xFFFFFF, so COUNTER never reads 0xFFFFFF and a compare there never fires.

### Verification

The same probe on the same image (`zephyr.uf2` SHA-256 `1d93e6ec…`), 90 samples from 56 s to 1943 s of engine
time, so past the wraps at 512, 1024 and 1536 s: every `stats-core` was answered on both nodes, and
`uptime_secs` stayed within 6.2 s of engine time (the largest gap is before the first wrap, as in the
unpatched run).

| Engine time (ms) | NodeA uptime (s) | NodeB uptime (s) |
|---:|---:|---:|
| 522640 | 524 | 524 |
| 543850 | 545 | 545 |
| 1031270 | 1032 | 1032 |
| 1052460 | 1053 | 1054 |
| 1539950 | 1541 | 1541 |
| 1561170 | 1562 | 1562 |
| 1942630 | 1944 | 1944 |

## Options

1. Upstream the patch above. The lab copy then goes.
2. Splitting a case so each Renode launch stays under 500 s does not keep what it checks. MeshBench 0.5.0
   does not carry NVS, LittleFS or the BBS partition across launches (MESHBENCH.md, finding 4), so a new
   launch starts from blank storage. A CLI `reboot` inside one launch keeps flash and restarts RTC1, but it
   also drops the sync state in RAM and its timers, which a node running for hours never does. The sync
   protocol itself needs more than one 512 s sweep for these cases. Fixing the model is the way to cover them.
