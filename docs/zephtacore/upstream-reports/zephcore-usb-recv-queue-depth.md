# Robustness note: companion USB receive queue holds 4 frames

**Affects:** `zephcore/adapters/usb/ZephyrCompanionUSB.cpp` (ZephCore 1.19.1): `USB_RECV_QUEUE_DEPTH 4`. A fifth
complete frame that arrives before the main thread drains the queue is dropped (`recv queue full, frame dropped`).

## Observed

MeshBench 0.5.0 `companion.connect` writes 16 frames in one burst (AppStart, clock, radio, power, name, AppStart,
DeviceQuery, scope, 8 × GetChannel). ZephCore answered 4 of them; MeshCore 1.19.0 (Arduino, its serial interface reads
one frame per loop from the UART buffer) answered all 16.

## Do real clients send like that?

No client checked sends several commands without waiting for the reply:

- meshcore.js 1.15.1 (commit af77cb0), `src/connection/connection.js`: `onConnected()` awaits `deviceQuery()`; each
  command method sends one frame and awaits its response before the caller sends the next.
- meshcore_py 2.3.25 (commit 7cbe8b2), `src/meshcore/meshcore.py` `connect()`: awaits `send_appstart()`;
  `commands/base.py` `send()` subscribes, sends one frame and waits for the expected event.

So this is not a bug a real app triggers today; MeshBench's burst is the only producer found. It stays a robustness
gap: an app that pipelines (or a script issuing commands from parallel tasks with meshcore_py, whose `send()` has no
global lock for non-mesh commands) loses frames silently, where MeshCore does not. No change proposed until a client
that does it is named.
