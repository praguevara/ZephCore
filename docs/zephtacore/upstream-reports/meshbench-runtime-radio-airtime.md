# MeshBench 0.5.0: airtime and collisions use the scenario radio, not the radio the firmware set

Draft for [MeshBench](https://github.com/MeshBench/meshbench/issues). Not filed yet.

## Summary

The engine charges every transmission with the airtime of the node's scenario radio
(`internal/sim/engine/transmissions.go` `startTransmission` → `phyOf`, `internal/sim/engine/phy.go`), and
`sameChannel` uses the same settings. A firmware that changes its modem at run time, for example with the
MeshCore CLI `tempradio`, keeps transmitting at its own settings, while the engine keeps the channel busy
for the scenario's airtime. The emulated SX1262 reports its modulation to the engine
(`VirtualSX1262Engine.cs` sends `SpreadingFactor` and `BandwidthHz`), but these do not feed the airtime.
`node.radio` shows the gap, but nothing acts on it.

## Reproduction

* MeshBench 0.5.0 headless on macOS arm64, two RAK4631 ZephtaCore repeaters linked at 95 dB, scenario radio
  left at the default (869.618 MHz, 62.5 kHz, SF8, CR 4/8).
* Both nodes get `tempradio 869.618,500,7,5,60` (500 kHz, SF7, CR 4/5), as `tests/meshbench/test_bbs.py`
  does. Two `advert` commands are sent to NodeA.

```
node.radio NodeA: assumed bandwidth_hz 62500, spreading_factor 8, coding_rate 4
60570 tx   NodeA        130 bytes, 1262 ms on air
60800 tx   NodeA        130 bytes, 1262 ms on air
61832 rx   NodeA->NodeB first time this node heard the message
62062 miss NodeA->NodeB its demodulator was already locked to NodeA; a LoRa receiver decodes one packet at a time
```

1262 ms is the airtime of 130 bytes at SF8/62.5 kHz/CR 4/8 with the 32-symbol preamble (`dsp.AirtimeMillis`).
At the node's real settings it is 59 ms by the same formula.

The chip stays in transmit until the engine sends `TxDone`, here after 1262 ms. The Zephyr driver programs
`SetTx` with a timeout of twice its own airtime plus 100 ms (`lora_radio.c`), 218 ms here, and virtual-sx1262
honours it. So the chip reports a timeout, the firmware counts the packet as not sent and starts the next one
230 ms after the first, while the engine still counts the first one on air and drops the second at NodeB.

Control: the same probe with the scenario radio at 500 kHz/SF7/CR 4/5 (project saved, node radios edited in
the JSON, project reopened):

```
57890 tx NodeA       130 bytes, 59 ms on air
57949 rx NodeA->NodeB first time this node heard the message
58000 tx NodeB       132 bytes, 61 ms on air
58160 tx NodeA       130 bytes, 59 ms on air
58219 rx NodeA->NodeB already had this message
```

## Effect on ZephtaCore

* In the 2026-12-18 BBS runs, five of the nine cases at 500 kHz recorded a node starting a transmission while
  the engine still counted its previous one on air. No relay run in the local labs, and no BBS case at 62.5 kHz,
  recorded one.
* `bbs_sync_route_recovery` (NodeA - Relay1 - NodeB, 500 kHz) failed this way. NodeA's flood `Discover`
  reached NodeB at 104.6 s. NodeB's direct reply (56 bytes, 106.0 s) was dropped at Relay1 as "demodulator
  already locked to NodeB" on NodeB's own 134-byte packet from 105.8 s, whose modelled airtime is 1295 ms. NodeA
  never got a route, and the next `Discover` is not due for `DISCOVERY_MS` (15 min), beyond the test's 480 s
  window. The radio trace after 164 s is empty.
* The relay suite sets `tempradio 869.618,62.5,8,5` against a model at CR 4/8, so its packets are also charged
  longer than they last (1295 ms against 877 ms for 134 bytes). It shows no overlap, but the collision
  windows are longer than real.

## Expected

The airtime, the channel match and the collision windows follow the modulation the emulated radio was set to
when the transmission started, as the comment in `startTransmission` intends ("Airtime is a property of the
transmitter's own modem settings").

## Options

1. MeshBench uses the emulated chip's modulation for airtime and `sameChannel`.
2. Until then, the tests set the scenario radio to the firmware's, by editing the saved project as in the
   control (no `radio.preset` is 500 kHz/SF7). Moving the firmware to 62.5 kHz instead does not work for BBS sync:
   its 0.1 % airtime budget then spaces 54-byte frames 640 s apart.
