# ztc ADR 0043 — Point-to-point firmware update over the radio for nRF52 repeaters

Status: proposed (2026-12-17). Study and measurements: [RADIO_OTA_STUDY.md](../../zephtacore/RADIO_OTA_STUDY.md).

## Context

Repeaters on nRF52840 with the Adafruit bootloader (ProMicro and the rest) update only over USB (UF2) or the
bootloader's BLE DFU, a few metres away. An operator wants to update one repeater from 1-2 km.

- The Adafruit bootloader has no boot-time copy of an application image. A half-written application leaves the node
  in USB DFU only, not BLE.
- The repeater image is 339 KiB and the application partition 680 KiB: a second uncompressed copy no longer fits
  once the image grows, and MCUboot with two slots does not fit at all.
- The SX126x driver already has GFSK (`CONFIG_LORA_GFSK`, +936 B flash, no RAM).
- 869.4-869.65 MHz allows 500 mW ERP at 10 % duty cycle for any non-specific SRD in the EU and Spain.

## Decision (proposed)

1. **Radio:** GFSK 50 kb/s, Fdev 25 kHz, centred on 869.475 MHz, clear of the MeshCore EU channel, at an explicitly
   configured power of at most 500 mW ERP. Duty cycle is accounted at both ends; the repeater's mesh traffic in the
   same sub-band counts. An optional fast mode uses GFSK 250 kb/s at 25 mW in 868.0-868.6 MHz.
2. **Activation:** MCUboot at 0x26000 with a MCUboot *firmware loader* image that receives over the radio and writes
   the single application slot. A power cut during the update leaves the loader running and reachable over the radio.
   The Adafruit bootloader, SoftDevice, NVS and `/lfs` stay where they are. Each node moves to the new layout once,
   over USB.
3. **Session:** opened over the mesh by an authenticated admin command in the `z.` namespace that carries the image
   SHA-256. The loader accepts only that image. The board is checked before the switch.
4. **Sender:** a companion bridges the host to the radio with one fork-only companion command whose responses are
   below 0x80. A Python script is the first host, then the web flasher (Web Serial).
5. **Incremental updates:** when the sender holds the exact image the repeater reports (its SHA-256), it sends a
   `detools` in-place patch instead of the image: about 32 KB instead of 346 KB between consecutive releases. The
   loader applies it over the application slot and saves the step, so it resumes after a power cut. The full image
   remains the fallback.
6. **Gating:** on capability. A radio whose driver implements `config_gfsk` and a board built with the loader layout.
   The common path serves every board. LR2021 and LR11xx join when their drivers get FSK.

## Open before acceptance

- Measure MCUboot and loader sizes for `promicro_sx1262`, and confirm MCUboot boots chained after Adafruit.
- Choose between this layout and an application-side copy (no migration, about 13 s unprotected per update,
  USB-only recovery) for nodes that cannot be visited once.
- Measure the size of the `detools` in-place applier in the loader and decide how it enters the tree (west module or
  vendored copy).
- Bench the GFSK link (range, packet error rate) and the E22-900M30S output power at the settings in the study.

## Consequences

- A one-time USB visit per repeater; afterwards updates and failed updates are both recoverable over the radio.
- About 96-128 KiB of the application partition go to MCUboot and the loader (estimate).
- The node and its bridging companion are off the mesh during the transfer: 1-3 minutes for a full image, seconds
  for a patch.
- Senders keep the published binaries; custom builds without a kept binary always take the full image.
- Companions are out of scope: their image only fits as a delta, and they already update over BLE DFU.
