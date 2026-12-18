# ZephCore issue: first-boot RNG seed report is printed into the companion's binary port

**Affects:** `zephcore/src/main_companion.cpp` with `zephcore/adapters/rng/ZephyrRNG.cpp` (ZephCore 1.19.1), every
companion whose `zephyr,console` is the same device as the companion transport: nRF52840 boards whose console is
`cdc_acm_uart` (RAK4631 and the others in `boards/nrf52840`) and ESP32 boards with `zephcore,companion-uart` equal
to `zephyr,console` (Heltec V3 `uart0`).

## What happens

On the first boot (no identity stored) `main()` opens the companion port, waits up to 1 s for DTR and then calls
`ZephyrRNG::generateFirstBootIdentity()`. That prints the seed health report with `printk` (`RNG_RPT`): about 14
lines such as `[RNG] stage1 ... -> PASS`. When the first key starts with `0x00`/`0xFF` the seed is mixed again and
the whole block is printed a second time. The console is the companion port, so this text goes out interleaved with
the binary frames of an app that has already connected.

The lines contain `>`, the companion frame start byte. A reader that takes `>` + 2-byte length as a frame header
reads `-> FAIL` / `-> PASS` as a frame of 0x4620 bytes (or 0x4150) and waits for it. The comment at the top of
`main_companion.cpp` already says a companion's USB port carries the binary app protocol, and the packet log hook is
a no-op there for that reason; the seed report is the one boot-time print that still reaches it.

## Reproduction

MeshBench 0.5.0 (Renode, RAK4631), companion image `rak4631 companion` built from ZephCore 1.19.1 (fork commit
998ae4e0 has the same code). Connect the companion session as soon as `*** Booting Zephyr` appears on the console
(that is what a phone app or script does when it opens the port at power-on): the session never gets `SELF_INFO`, 3/3
runs. Connecting after `[RNG] === end` works. With the fix below the early connect works 3/3.

## Suggested fix

`ZephyrRNG::setSeedHealthQuiet()` already exists (used by `tools/rng_selftest`). Call it before
`generateFirstBootIdentity()` when the console is the companion port, decided from the devicetree:

```c
#if DT_HAS_CHOSEN(zephyr_console) && DT_HAS_CHOSEN(zephcore_companion_uart)
#define COMPANION_PORT_IS_CONSOLE DT_SAME_NODE(DT_CHOSEN(zephyr_console), DT_CHOSEN(zephcore_companion_uart))
#elif DT_HAS_CHOSEN(zephyr_console)
#define COMPANION_PORT_IS_CONSOLE DT_NODE_HAS_COMPAT(DT_CHOSEN(zephyr_console), zephyr_cdc_acm_uart)
#else
#define COMPANION_PORT_IS_CONSOLE 0
#endif
	...
	mesh::ZephyrRNG::setSeedHealthQuiet(COMPANION_PORT_IS_CONSOLE);
	mesh::ZephyrRNG::generateFirstBootIdentity(self_identity);
```

The two branches follow the backend selection in `adapters/usb/ZephyrCompanionUSB.cpp`. Boards whose console is on
another device (ESP32 `usb_serial` with the app on BLE/Wi-Fi, nRF54L `uart20`) keep the report. Repeaters and room
servers are unchanged: their console is a text CLI.

Other console text on the same companions was checked: the Zephyr boot banner is printed before any app can talk
and has no `>`; the LBT trace needs `CONFIG_ZEPHCORE_LBT_LOGGING`; `user-io` and `crypto panic` print only on a
hardware failure or right before a reboot; `CONFIG_LOG` is off except in debug fragments.
