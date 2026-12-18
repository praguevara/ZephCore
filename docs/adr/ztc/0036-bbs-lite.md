# ztc ADR 0036 — Optional BBS Lite for repeaters

Keep the published nRF52 images unchanged. An explicit repeater build with
`bbs_lite.conf` enables the integrated server code and its paired overlay.
The existing runtime setting defaults to off. Keep eight users and four sessions. Use eight
board slots, seeding four on a clean installation. This leaves space for
multiple shared boards on an intermediate peer. The local index
has 160 slots (ztc ADR 0038). The actual limit depends on the volume (ztc ADR 0037). Shared boards retain the same 32-entry window
as their peers so synchronization semantics remain unchanged.

On the SD v6/v7 partition layouts, reserve [0xa8000, 0xd0000) for /bbs.
The SoftDevice, NVS, /lfs and UF2 boundaries stay fixed. Never share /lfs.
The overlay requires the layout's application origin. The normal application
slot extends through this new volume, so changing role or returning to a
normal image can destroy it. Keep this profile out of release artifacts
until update, rollback, stack usage, full storage and power loss have been
tested on hardware. See [measurements](../../zephtacore/BBS_RELEASE_CHECK.md).
