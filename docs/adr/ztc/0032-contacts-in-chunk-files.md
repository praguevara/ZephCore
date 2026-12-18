# ADR 0032 — Companion contacts in chunk files

Status: accepted (2026-12-08), amended 2026-12-17: the store is now upstream's (1.19.1), and contacts are migrated.

## Context

`ZephyrDataStore::saveContacts` rewrote the whole `contacts3` file (152-byte Arduino records) on every save. On a
128 KB `/lfs` (nRF52840 without external flash) that fails above about 320 contacts: later changes were lost at the
next reboot (measured on a T1000-E; liquidraver/ZephCore#131). The companion also kept Meshtastic public keys in an
`mtkeys` file: 5 more blocks at 510 keys, twice that while rewritten.

ZephtaCore 1.19.0 solved it with its own chunk files `contacts3.0`, `contacts3.1`, ... and without a migration.
Upstream 1.19.1 solved it with the same records in chunks of the same size under `contacts3.000`, ...
(`ZephyrFsChunks`, upstream ADR 0008), with a migration of the single file.

## Decision

- The store is upstream's `ZephyrFsChunks`. The fork's own store is gone.
- `contact_chunks_adopt()` (`adapters/datastore/ContactChunks.{h,c}`, `ZTC-CCHUNK-*`) renames the `.N` chunks of
  ZephtaCore 1.19.0 at boot, the last first, so a power cut resumes. It keeps the chunks 1.19.0 loaded, up to the
  first one not full, and removes those after it: a 1.19.0 save cut by a power loss could leave them. It writes no contact data and needs no free
  block. `.N` chunks next to complete `.NNN` ones were written by a downgrade and win; next to a single `contacts3`
  they are older and are removed.
- A contact chunk that cannot be read, or a conversion that fails, blocks contact saves until a reboot reads it.
  Upstream's load ignores a read error, and its next save would remove the contacts that were not read. The check
  compares the records read with the sizes of the chunks, so `ZephyrFsChunks` carries no fork change.
- A move of the contacts to `/ext` that fails keeps them on `/lfs` for that boot and is tried again.
- A Meshtastic contact keeps its node's X25519 key in the first 32 bytes of `out_path`, which it does not use: it has
  no MeshCore path (`helpers/meshtastic/MtContactKey.h`, `ZTC-MTCKEY-*`). An edit from the app keeps those bytes. The
  keys of nodes that are not contacts yet are held in RAM (8, `mt::KeyCache`). The companion's `mtkeys` file of before
  1.19.0 is removed without being read, before the contacts are migrated, for its space; repeaters keep theirs.
- The nRF52840 companions with only the 128 KB `/lfs` whose Zephtacore build stays at or under 90 % static RAM at
  510 contacts go to 510: T1000-E, RAK4631, RAK3401 1 W, RAK WisMesh Tag, ProMicro SX1262, ProMicro LR2021, ThinkNode M3, ThinkNode M6, Ikoka Nano 30 dBm and Muziworks R1 Neo. Heltec T114, T1, T096 and GAT562 30S (90.4 to 91.2 %), XIAO MG24
  (92.1 %) and Heltec Wireless Tracker V2 (dram0 98.9 %) stay at 350: their limit is RAM, not storage.

## Consequences

- An upgrade keeps the contacts, from ZephtaCore 1.19.0 and from the single file of 1.18 and before. Coming from 1.18
  or before, the keys of Meshtastic contacts are learned again from the next NodeInfo.
- Going back to a firmware from before this change starts with an empty list; its contacts win at the next upgrade.
- A Meshtastic contact restored from an app backup has no key until its node's next NodeInfo, which also gives it back
  its node number.
- A key of a node that is not a contact (no name yet, table full, auto-add off) is lost at a reboot.
- A power cut in the middle of a save that rewrites several chunks can bring back a removed contact or leave one in two
  chunks; the second copy is dropped at load.
- This ADR replaces ADR 0012's storage of node keys for the companion: `out_path` is exported to the app (a public
  key), and the app's edits and path resets keep it.
- One chunk that stays unreadable (flash damage) stops contact saves until a factory reset.
