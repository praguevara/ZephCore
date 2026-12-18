# ztc ADR 0042 — Repeater availability and recoverable BBS storage

Status: proposed, internal profiles awaiting bench qualification.

The V4.3 development map moved the secondary image from 0x7d6000 to 0x5d0000.
Installed MCUboot still expects the published address. BBS content is expendable
during an update. Node administration and future updates take priority.

## Decision

Keep the published 1.19.0-ztc.1 slots, settings and system filesystem boundaries.
Only repeaters host a BBS. The release backend uses /ext/bbs on provisioned flash,
reserving at least 5% or two blocks for other files. BBS recovery never formats /ext.

Internal profiles are compile-only. Their bounded flash area aliases part of the application
slot. The linker and artifact checks limit writes by the new application. They cannot
control an older bootloader, a factory erase, or a previous firmware. Recheck the active
image extent and erase alignment before mounting or formatting. No general format path
may erase this alias. The OTA driver must continue addressing the historical slot.

| Profile | App start | BBS interval (exclusive end) | Raw capacity |
|---|---|---|---|
| SD v6 / v7 Lite | 0x26000 / 0x27000 | [0xa8000, 0xd0000) | 160 KiB |
| MCUboot 4 MiB Lite | 0x10000 | [0x190000, 0x1c0000) | 192 KiB |
| MCUboot 8 MiB | 0x10000 | [0x210000, 0x3c0000) | 1728 KiB |
| MCUboot 16 MiB | 0x10000 | [0x310000, 0x7c0000) | 4800 KiB |

MCUboot profiles require overwrite-only mode and leave at least 64 KiB for
the trailer. Verify the actual loader, all erase paths and the signed artifact before
promotion. Existing users of the short-lived experimental V4.3 map need a coordinated
USB bootloader and application restore. A header at 0x10000 alone cannot identify
the loader installed on the device.

## Recovery

Mount on demand without automatic formatting. Startup rebuilds indexes from complete
records. A failed mount or scan leaves forwarding and the primary administrative CLI
available. Offline repair accepts complete packed streams and restores validated
temporary files only where the committed file is missing. Ambiguous corruption
requires operator intervention. Reset persists the disabled state and a pending
marker before deleting data. Repeating the confirmed command completes interrupted
work. The external backend removes one entry per maintenance turn under /ext/bbs.
The internal backend uses LittleFS mkfs on the validated view.

Reset retains the BBS identity and discards sync links. Persist a fresh `publication`
nonce (hashed with the BBS identity to derive the local shared-post origin) to prevent
local sequence reuse when rejoining a previously known shared board. After reset this
node may originate new shared board IDs or rejoin existing ones with distinct post keys.
Ensure role switching preserves all existing volumes (only explicit `erase` formats).

This supersedes internal layout and persistence assumptions of ztc ADRs 0033 and 0036.
Keep the packed formats and external provisioning of ADRs 0038, 0040 and 0041.

## Beta amendment — local capacity and promotion

The RAM window supersedes the index ceiling in ztc ADRs 0037 and 0038.
The packed board is the source of truth. A bounded heap keeps the next window
ordered by pin, descending sequence and physical offset. Deep reads exchange
additional sequential scans for bounded RAM and no extra flash writes.
The atomic byte budget and 16-bit record count remain binding. The independent
32-entry shared replication window is unchanged. Read errors abort recovery.

Use the published target geometry of 3ab96427 for the packaging check. Keep
experimental ProMicro builds in a separate CI artifact. Community hardware
reports are required before promotion, including recovery with the actual loader.
