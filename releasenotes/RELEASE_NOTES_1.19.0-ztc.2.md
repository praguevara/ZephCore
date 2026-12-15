# ZephtaCore 1.19.0-ztc.2

Unreleased.

- **Meshtastic AES-256 channels:** `mt.channel.add <name> <key>` and, on a repeater, `mt.channel <name> <key>` now
  take the 32 byte key that a new channel gets in the official Meshtastic app. Downgrading to an older firmware
  loses those keys.

- **BBS maintenance** adds `mc.bbs.status`, offline `mc.bbs.repair` and destructive `mc.bbs.reset confirm`. Reset clears BBS content and sync links. The operator must explicitly re-enable the service.
- **Heltec V4.3** retains the published 1.19.0-ztc.1 OTA map. Internal BBS profiles are experimental. Boards flashed with the interim smaller slots require USB restoration before returning to historical OTA.
- **External flash** supports the full repeater BBS on boards with an enabled `/ext` mount. The service defaults to off and uses `/ext/bbs` when enabled.
- **BBS routing** returns a path with the ACK on discovery. A missed direct ACK can trigger rediscovery on the next B1 request.
- **BBS Lite** is an experimental, build-only option for nRF52 SD v6/v7 repeaters. Test builds include Pro Micro SX1262 and experimental LR2021. Normal nRF52 images keep their existing storage layout. Switching images may overwrite BBS data. See the [test plan](../docs/zephtacore/BBS_RELEASE_CHECK.md).

- **Local boards** grow according to the volume size and rotate unpinned posts at 90% usage or the atomic replacement limit. Local and shared posts and mail store only used string bytes. Previous experimental BBS files have no migration. Check `mc.bbs.stats` for full-length capacity and index size. Use `/del <board> <post>` to remove your own post from the BBS where you published it. Shared withdrawals propagate to updated peers.
- **Optional announcements** on MeshCore Public count locally submitted posts. Use `mc.bbs.announce daily` or `news`, and `off` to stop. Private BBSes are excluded.
- **Media** is disabled in release builds. Existing media files remain on disk.
- **Companions** retain rooms and BBS contacts for 72 hours after their last local update when the contact list fills up.

- **Shared BBS boards:** Repeater SysOps can opt in to sharing text posts with trusted BBS peers over MeshCore LoRa.
  Each site can keep reading and publishing while it is disconnected. After reconnection, peers exchange up to
  32 retained posts per shared board. See [setup and moderation](../docs/zephtacore/BBS_DESIGN.md#shared-boards-over-lora).

- **Heltec V4.3 migration:** Install the merged firmware over USB the first time you upgrade from a build
  without the BBS partition. This applies to every V4.3 role. The new partition map moves MCUboot's
  staging slot. Use the merged image with the flasher's keep-settings option to preserve `/lfs` and
  BLE bonds. The release provides the merged image for this layout.

- **BBS reliability:** Password changes revoke existing logins. Posts and mail commit their IDs with the record.
  Games and moderation report storage failures. Clients can list every board.
  The BLE modem keeps commands and replies with their originating session.
