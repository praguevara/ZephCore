# MeshBench issue: companion reader hangs on a `>` in console text

**Affects:** MeshBench 0.5.0, `internal/app/session/companionsession.go` (`compSession.Write`).

## What happens

The companion session reader looks for `>`, reads a little-endian 16-bit length and then waits until that many bytes
have arrived. It has no upper bound on the length and never resynchronises. Any text on the port that contains `>`
(firmware console output such as `[RNG] ... -> FAIL`) is taken as a header: `-> ` gives a length of 0x4620 = 17952
bytes, the reader waits for them, and every real frame after it is swallowed. The session never sees `SELF_INFO` and
`companion.connect` times out.

The official clients guard against this:

- meshcore_py 2.3.25, `src/meshcore/serial_cx.py` `handle_rx`: a length above 300 resets the parser and rescans the
  rest of the data; the comment says some radios interleave console text on the same UART.
- meshcore.js 1.15.1, `src/connection/serial_connection.js` `onDataReceived`: skips any byte that is not a frame
  type and any zero length.

## Reproduction

Any companion image that prints a line containing `>` after the session opens. With ZephCore 1.19.1 on a RAK4631
companion, connect as soon as the boot banner appears: the first-boot RNG report (`-> PASS`/`-> FAIL`) arrives after
the connect and the session stalls 3/3 runs (ZephCore side reported separately).

## Suggested fix

Do what meshcore_py does: reject a length above the companion maximum frame size (`MAX_FRAME_SIZE` 176 in
MeshCore `helpers/BaseSerialInterface.h`; meshcore_py uses 300), drop the `>` and rescan from the next byte.
