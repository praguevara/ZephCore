# ztc ADR 0039 — Meshtastic channels with AES-256 keys

The official Meshtastic app creates channels with a 32 byte key, which the bridge refused, so their users could
not share a channel with a Zephtacore node. The bridge had carried 1 and 16 byte keys since its first version,
where the key was the 16 byte secret of an app channel. ztc ADR 0015 moved keys into `prefs.json` and the limit
stayed without a reason.

- A channel key is 1, 16 or 32 bytes. A 32 byte key runs the channel cipher as AES-256-CTR with the same nonce,
  and the channel hash covers the whole key.
- `prefs.json` `mt{}` keeps the first 16 bytes where they were (`psk`, and `k` in each channel entry) and the
  second half of a 32 byte key in `psk2` and `k2`. A binary value loads only into a field of its own size, so
  widening `psk` and `k` would have lost every stored key on upgrade.
- There is no migration. Older firmware that reads a 32 byte key sees a length it does not know: it drops the
  companion's channel entry and puts the repeater's primary channel back on the default key.
