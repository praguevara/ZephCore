# ZephtaCore 1.19.0-ztc.2

2026-12-17.

- **Meshtastic AES-256 channels:** `mt.channel.add <name> <key>` and, on a repeater, `mt.channel <name> <key>` now
  take the 32 byte key that a new channel gets in the official Meshtastic app. Downgrading to an older firmware
  loses those keys.

- **BBS maintenance** adds `mc.bbs.status`, offline `mc.bbs.repair` and destructive `mc.bbs.reset confirm`. Reset clears BBS content and sync links. The operator must explicitly re-enable the service.
- **Heltec V4.3** retains the published `1.19.0-ztc.1` OTA map and promotes `bbs_internal_16` into the single official repeater image (disabled by default until `mc.bbs.enable on`, 4.8 MiB `/bbs` inside `slot0`, PSRAM offload, and `ZTCOTA1:` OTA board/map guard). Only boards previously flashed with the interim experimental `dev` map (`slot1=0x5d0000`) require USB restoration first. Other internal BBS profiles remain experimental.
- **External flash** supports the full repeater BBS on boards with an enabled `/ext` mount. The service defaults to off and uses `/ext/bbs` when enabled.
- **BBS routing** returns a path with the ACK on discovery. A missed direct ACK can trigger rediscovery on the next B1 request.
- **BBS Lite** is an experimental option for nRF52 SD v6/v7 repeaters. An experimental `promicro_sx1262-repeater-zephtacore-bbs-lite-experimental-*.{uf2,zip}` test build is attached separately in this prerelease alongside the unchanged standard `promicro_sx1262` repeater so community testers can validate bootloader and return-to-standard behavior before merging into one image. Switching images may overwrite BBS data. See the [test plan](../docs/zephtacore/BBS_RELEASE_CHECK.md).

- **Local boards, mail, and wall** scale dynamically with volume size and rotate at 90% usage or the atomic replacement limit (never evicting pinned posts or unread mail). Local/shared posts, private mail, and `wall.dat` store only used string bytes (legacy fixed-record `wall.dat` migrates automatically on boot/repair); SysOps are exempt from the per-sender unread mail quota, and SPIRAM boards (Heltec V4.3) offload BBS state to PSRAM (`128` users, `4096` posts/board, `256` mail, `64` wall). Check `mc.bbs.stats` for full-length capacity and index size. Use `/del <board> <post>` to remove your own post from the BBS where you published it. Shared withdrawals propagate to updated peers.
- **Optional announcements** on MeshCore Public count locally submitted posts. Use `mc.bbs.announce daily` or `news`, and `off` to stop. Private BBSes are excluded.
- **Media** is disabled in release builds. Existing media files remain on disk.
- **Companions** retain rooms and BBS contacts for 72 hours after their last local update when the contact list fills up.

- **Shared BBS boards:** Repeater SysOps can opt in to sharing text posts with trusted BBS peers over MeshCore LoRa.
  Each site can keep reading and publishing while it is disconnected. After reconnection, peers exchange up to
  32 retained posts per shared board. See [setup and moderation](../docs/zephtacore/BBS_DESIGN.md#shared-boards-over-lora).

- **BBS reliability:** Password changes revoke existing logins. Posts and mail commit their IDs with the record.
  Games and moderation report storage failures. Clients can list every board.
  The BLE modem keeps commands and replies with their originating session.
  Post-reset shared-board re-join (`mc.bbs.sync.board.join`) clears `discover_after`, promotes active `Discover` pulls on peer `Discover`, trims 3.6 KiB of sync stack, and avoids spurious `error=send` on stale replies.
