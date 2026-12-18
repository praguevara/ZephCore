# MeshBench 0.5.0: frame airtime follows the project preset, not the chip's modulation

Draft for the MeshBench project. Not filed.

## Summary

The engine charges each frame's airtime, and sends the virtual SX1262 its TxDone, from the project's radio preset
(`radio.preset`, default `EU/UK (Narrow)`), whatever spreading factor and coding rate the firmware gave the chip with
SetModulationParams. A node configured for a faster modulation than the preset stays in transmit longer than its
firmware computed, and longer than the TX timeout the firmware armed on the chip.

## Evidence (macOS arm64, MeshBench 0.5.0 bundled, Renode RAK4631)

Two official Meshtastic 2.7.26 nodes and a ZephtaCore repeater, all set to 869.618 MHz, 62.5 kHz, SF7, CR 4/6
(`node.radio` showed the engine assuming SF8, `coding_rate` 4):

| Frame | Engine airtime, default preset | SF8 CR 4/8 62.5 kHz, 32-symbol preamble | SF7 CR 4/6, 16-symbol preamble |
| --- | ---: | ---: | ---: |
| 33 bytes | 476 ms | 476 ms | 180 ms |
| 104 bytes | 1065 ms | 1065 ms | 439 ms |
| 130 bytes | 1262 ms | 1263 ms | 525 ms |

After `radio.preset {"preset": "Portugal 868"}` (called once the nodes are placed; called before, it reports
`nodes: 0` and changes nothing) the same frames took 213, 471 and 557 ms, the SF7 CR 4/6 airtime with a 32-symbol
preamble.

Consequence seen on the ZephtaCore repeater: its driver arms the SX1262 TX timeout at 2 × airtime + 100 ms. A
104-byte frame armed 978 ms and the engine kept the chip in transmit for 1065 ms; the next frame started 990 ms after
the first. `stats-packets` showed `sent` 0 or 1 for 4 or 5 transmits that passed LBT, and `tx_air_secs` 0. With the
matching preset: `sent` 5 for `clr:5`.

## Expected

Airtime from the chip's own modulation and preamble (VsxState already carries `SpreadingFactor`, `CodingRate`,
`BandwidthHz`, `PreambleSyms`, `LowDataRateOptimize`, `HeaderImplicit`, `CrcOn`), or a refusal when the chip and
the preset disagree. The 32-symbol preamble also differs from the 16 symbols both firmwares set.

## Workaround in ZephtaCore's harness

`tests/meshbench/test_meshtastic_official.py` sets the preset to the radio every node is configured with.
