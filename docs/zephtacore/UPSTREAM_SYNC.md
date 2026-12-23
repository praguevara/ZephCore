# Upstream Sync Runbook (`ZephCore` → `ZephtaCore`)

Sync logs: [1.18.3](sync-1.18.3.md), [1.19.0](sync-1.19.0.md), [1.19.1](sync-1.19.1.md).

Repeatable procedure for integrating upstream `X.Y.Z-zephcore` releases into ZephtaCore while keeping the fork's delta small, auditable, and conflict-free. See [ADR 0031](../adr/ztc/0031-upstream-sync-and-fork-seams.md).

## 1. Sync Procedure

1. **Freeze references**: current `fork/dev` SHA, previous upstream tag, new tag (`git fetch origin --tags`).
   Run the baseline host tests (`python3 tests/run.py run`; `--sanitize` on Linux) and web tests
   (`node --test tests/web/*.test.*`).
2. **Worktree and merge** (normal sync, ADR 0031 §1):
   ```sh
   git worktree add -b sync/X.Y.Z ../ZephCore-sync-X.Y.Z fork/dev
   cd ../ZephCore-sync-X.Y.Z
   git config rerere.enabled true
   git merge X.Y.Z-zephcore          # real 2-parent merge; never -s ours
   bash "$HOME/zephyr-seed/setup-worktree.sh"
   ```
   A rebuild from the tag is only for a broken merge base (ADR 0031 §2); it ends with the `commit-tree` merge there.
3. **Resolve by layer** (never blindly accept either side). Re-justify each fork change in an upstream file against
   the new release: if upstream now solves it, take upstream's and drop the fork copy.
   - **Zephyr pin and radio patches:** `west.yml`, `0003-lora-sx126x-native.patch`, `0021-lora-radio-hooks.patch`,
     `lora_radio_zc.{c,h}`, the LR drivers; sync words, TX preamble, ztc ADR 0018, `busy_when_contended`.
   - **Mesh and Dispatcher:** new upstream LBT/filters (`cad.ceiling`, `twin.guard`, ...) against foreign frames:
     they must not hold MeshCore for a Meshtastic window nor force Meshtastic frames out without CAD.
   - **Prefs, CLI, roles:** `PrefsJson`, `CommonCLI` (+ `_ztc`), 510 contacts, byte-sized offline queue, `#mt-`
     channels, rescue copy.
   - **Room server:** diff `RoomServerMesh.cpp` previous→new release and carry the changes into the virtual room
     (`RepeaterRoom.cpp`), which mirrors it by hand.
   - **Kconfig renames:** grep new upstream confs for symbols the fork renamed (`ZEPHCORE_OFFLINE_QUEUE_SIZE` is now
     `ZEPHCORE_OFFLINE_QUEUE_BYTES`); a conf that sets a removed symbol merges cleanly and fails the build.
   - **Version:** `ZEPHCORE_FIRMWARE_VERSION` = `X.Y.Z-ztc.1` (ztc ADR 0020), `releasenotes/RELEASE_NOTES_X.Y.Z-ztc.1.md`;
     keep upstream's `RELEASE_NOTES_X.Y.Z-zephcore.md`.
4. **Line-level audit** (ADR 0031 §4):
   ```sh
   python3 zephcore/scripts/sync_audit.py --old-base <prev-tag> --old-fork fork/dev \
       --new-base X.Y.Z-zephcore --new-fork HEAD
   ```
   It must report nothing outside `docs/zephtacore/sync-audit-allow.txt`. An entry goes there only with its reason
   (upstream now does it, retired on purpose, moved); never to silence a loss.
5. **Verification gate:**
   - Host tests (`python3 tests/run.py run`, plus `--sanitize` on Linux), web tests, `board_manifest.py check`.
   - `--pristine` builds (`--sysbuild` for ESP32): SX126x, LR1110, LR2021, ESP32-S3, ESP32-C6, one untouched
     control board, compile-only `forwarder`.
   - Bench: mixed MC/MT traffic and RX duty cycle on the 3 radio families, ESP32 boot/OTA/USB reboot, nRF52 BLE/power,
     upgrade and rollback on a disposable copy of the node state.
6. **Land:** merge `sync/X.Y.Z` into `fork/dev` (fast-forward; for a rebuild, the `commit-tree` merge of ADR 0031 §2).

---

## 2. Live Seam Inventory (`// ZTC:` / `# ZTC:`)

Every upstream-owned file modified by ZephtaCore is listed here with its reason. Fewer is the direction (ADR 0031 §5); `git diff --diff-filter=M --name-only X.Y.Z-zephcore HEAD` is the ground truth.

| File | Seam purpose | Sidecar / owner |
|---|---|---|
| `AGENTS.md` | Fork addendum pointing to ADR 0031 & this runbook | `docs/adr/ztc/0031-*`, `docs/zephtacore/UPSTREAM_SYNC.md` |
| `docs/adr/README.md` | 1-line link to `ztc/README.md` | `docs/adr/ztc/README.md` |
| `zephcore/CMakeLists.txt` | `include(zephtacore.cmake)` | `zephcore/zephtacore.cmake` |
| `zephcore/zephtacore.cmake` | Compiles CLI sidecar, `MtKeyFile`, `RescueCopy`, `PowerPolicy`, `helpers/meshtastic/*`, `MtRelayPort`, `RepeaterMeshtastic`, `RepeaterRoom`, `RepeaterBbs`, `RepeaterBbsSync` + `helpers/bbs/*`, `RepeaterBbsFeeds` + `ZephyrWiFiStation.c` for feeds-only builds | Fork sidecar CMake |
| `zephcore/Kconfig` | `rsource "Kconfig.zephtacore"`, `ZEPHCORE_MAX_UNSYNCED_POSTS` virtual room dep, PSRAM WiFi heap and net buffers for `ZEPHCORE_REPEATER_BBS_FEEDS` (choice default ahead of `Kconfig.zephyr`) | `zephcore/Kconfig.zephtacore` |
| `tests/CMakeLists.txt` | `include(CMakeLists.ztc.cmake)` | `tests/CMakeLists.ztc.cmake` |
| `zephcore/patches/zephyr/0003-lora-sx126x-native.patch` | Per-direction sync words & TX preamble in `sx126x.{h,c}`; bounded BUSY recovery in `sx126x_hal_common.c`; DIO1 read again after each interrupt pass in `sx126x_hal.c` | `LoRaRadio.{h,cpp}`, `ztc_sx_hal_tests.cpp` |
| `zephcore/patches/zephyr/0021-lora-radio-hooks.patch` | `lora_radio_rx_survives()`: a failed interrupt read restarts an async reception | `ztc_sx_hal_tests.cpp` (`ZTC-SXHAL-005`) |
| `zephcore/patches/zephyr-new/drivers/lora/native/common/lora_radio_zc.{h,c}` | `lora_radio_zc_abort_tx()` (`RADIO-1`) | Upstream PR candidate |
| `zephcore/patches/zephyr-new/drivers/lora/native/sx126x/sx126x_zc.c` & `sx126x_ext.h` | `sx126x_abort_tx()`, `sx126x_set_sync_words()`, `sx126x_set_tx_preamble_len()` | `LoRaRadio.{h,cpp}` |
| `zephcore/patches/zephyr-new/include/zephyr/drivers/lora/ztc_lr_duty.h` | LR11xx split preambles, D5 timing, bounded acquisition and deferred floor survey | LoRaRadio, LR11xx driver and HAL, ZTC-LRSYNC-004/005 |
| `zephcore/patches/zephyr-new/drivers/lora/native/common/ztc_lr_sync.h` | Dual RX preamble IRQ, timed sync word and rearm | LR11xx and LR20xx drivers, `ztc_lr_sync_tests.cpp` |
| `zephcore/patches/zephyr-new/drivers/lora/lr11xx/lr11xx_lora.{h,c}` | Checked modem/TX setup (ZTC-LRTX-001), sync words, TX preamble, `lr11xx_abort_tx()`, `bool lr11xx_recalibrate()` (`RADIO-6`) | `LoRaRadio.{h,cpp}` |
| `zephcore/patches/zephyr-new/drivers/lora/lr20xx/lr20xx_lora.{h,c}` | Sync words (incl. `rx_rearm_prep` after CAD-busy), TX preamble, `lr20xx_abort_tx()`, `bool lr20xx_recalibrate()` (`RADIO-6`) | `LoRaRadio.{h,cpp}` |
| `zephcore/patches/zephyr-new/include/zephyr/drivers/lora/zc_lora_timing.h` | `zc_lora_rx_duty` / `zc_lora_rx_duty_window()` | `LoRaRadio.cpp`, `ztc_*_tests.cpp` |
| `zephcore/adapters/radio/LoRaRadioOps.h` & `radio_ops_{sx126x,lr1110,lr2021}.cpp` | `SyncKind`, `bool recalibrate`, `abort_tx`, `set_sync_words`, `set_tx_preamble_len` | `LoRaRadio.{h,cpp}` |
| `zephcore/adapters/radio/LoRaRadio.{h,cpp}` | Dual-protocol sync/preamble/duty window, `RADIO-1`, `RADIO-4` (`_tx_refusal`), `RADIO-6`, `RADIO-8` | `Dispatcher` |
| `zephcore/include/mesh/Packet.h` | `FOREIGN_HEADER`, `isForeign()`, `tx_window` | `ForeignTail.h`, `Dispatcher` |
| `zephcore/include/mesh/StaticPoolPacketManager.h` & `.cpp` | `rescheduleOutbound()` (`recontendForeign`) + `MESH-7` recycled slot clearing | `Dispatcher`, `ForeignTail.h` |
| `zephcore/include/mesh/ContentionTracker.h` & `.cpp` | `computeForeignHash32()` + foreign branch in `computePacketHash32()` | `Mesh` |
| `zephcore/include/mesh/LbtBackoff.h`, `tests/unit/contention_tests.cpp` | `LBT_BACKOFF_SLOTS` 16 instead of 10 and the two `UNIT-CONTENTION-003` lines that pin it (ztc ADR 0044, upstream #137) | `tests/unit/ztc_dispatcher_tests.cpp` (`ZTC-LBT-001`/`-002`) |
| `zephcore/include/mesh/Dispatcher.h` & `src/Dispatcher.cpp` | `sendForeign()`, `ForeignTail`, `onRecvForeign()`, `recontendForeign()`, `TxStall`, `3ec66041` wake guard, `ROLE-1`, `RADIO-4` and duty-budget classification for locally originated BBS sync | `TxStall.h`, `ForeignTail.h`, `Mesh` |
| `zephcore/include/mesh/Mesh.h` & `src/Mesh.cpp` | `originFloodDelay()`, `relayForeign()`, `moveForeignWindow()`, secondary virtual identity hooks (by slot: virtual room, BBS), `MESH-13` (`n < 63`) | `helpers/meshtastic/*`, `VirtualRoom.h` |
| `zephcore/include/mesh/Utils.h` & `src/Utils.cpp` | Exposes the existing PSA HMAC for authenticated BBS sync frames | `RepeaterBbsSync.cpp` |
| `zephcore/helpers/CommonCLI.cpp` | On-demand factory values (#41) | Upstream PR candidate |
| `zephcore/helpers/ContactInfo.h`, `BaseChatMesh.{h,cpp}`, `app/CompanionMesh.{h,cpp}`, `adapters/datastore/ZephyrDataStore.cpp` | Cache shared secrets and prefer eligible MT contacts on replacement | `helpers/SharedSecretCache.cpp`, ztc ADRs 0050 and 0051 |
| `zephcore/helpers/BaseChatMesh.cpp` | Protect recently heard room and BBS contacts during replacement | `helpers/bbs/BbsContact.h` |
| `zephcore/src/main_companion.cpp`, `zephcore/app/RepeaterMesh.h` | Shared Public key, BBS summary, offline maintenance and OTA exclusion | `helpers/PublicChannel.h`, `helpers/bbs/BbsAnnouncements.h` |
| `zephcore/helpers/RegionMap.cpp` & `BaseChatMesh.cpp` | `MESH-4` (`MAX_REGION_ENTRIES`) & `MESH-9` (`_pendingLoopback`) bounds fixes | Upstream PR candidate |
| `zephcore/helpers/MeshTimeSync.h` | `shiftWallStamp()` | Repeater/companion time shift |
| `zephcore/helpers/NodePrefs.h` & `PrefsJson.cpp` | `ping`, `fw`, `mtfw`, `vroom`, `bbs`, `mt`, wake-capped `auto_shutdown_mv`, NaN-safe `saneRadio()`, repeater advert intervals (ztc ADR 0048) | `PrefsJson_ztc.h`, `AutoShutdownCli.h`, `MtConfig.h` |
| `zephcore/helpers/CommonCLI.{h,cpp}` | BBS flash pause/resume, `bool savePrefs()`, `replyIfUnsaved()`, `zcmd` help/dispatch hook, `lat`/`lon`/companion validation, `cli_parse` time check | `CommonCLI_ztc.cpp`, `ZCommand.h`, `cli_parse.*`, `cli_reply.h` |
| `zephcore/helpers/ClientACL.{h,cpp}` & `boot_prefs.h` | Configurable ACL filename (`/room_acl`), boot buzzer gate restore | `VirtualRoom.h`, `RepeaterRoom.cpp` |
| `zephcore/helpers/compat/ZephyrFS.{h,cpp}` | Atomic `.tmp` + `fs_sync` + `fs_rename` commit in `"w"` mode | Upstream PR candidate |
| `zephcore/adapters/datastore/{IdentityFile.cpp,ZephyrFsFormat.*,ZephyrDataStore.*}` & `RepeaterDataStore.*` | Unreadable identity guard, role-change volume preservation (ztc ADR 0042), settings region opened on every boot (`SettingsStore`), `MtKeyFile`, `RescueCopy`, contact chunk conversion and unread-contact guard (ztc ADR 0032), room and BBS identities, `/bbs` excluded from generic format | `MtKeyFile.*`, `RescueCopy.*`, `RescuePolicy.h`, `ContactChunks.*` |
| `zephcore/adapters/ota/wifi_ota.c`, `build.sh` | Bound internal uploads, check `ZTCOTA1:` board/slot0 compatibility tag, and check packaged flash geometry | `bbs_layout.py`, `OtaCompat.h`, ztc ADR 0042 |
| `zephcore/adapters/wifi/ZephyrWiFiStation.{h,c}` | `zc_wifi_station_is_started()`; a second `zc_wifi_station_start()` is ignored (the BBS feeds share the uplink's station) | `RepeaterBbsFeeds.cpp` |
| `zephcore/helpers/oled_power.c` | `DT_HAS_COMPAT_STATUS_OKAY` + `I2C_DT_SPEC_GET` | Upstream PR candidate |
| `zephcore/adapters/transport/ZephyrUartStream.cpp` | Leave the ISR loop when the RX ring is full (patch 0023) | Upstream PR candidate |
| `zephcore/adapters/board/zephyr_poweroff.{c,h}` & `app/PowerPolicy.{h,cpp}` | `zephcore_power_off_low_battery()`, `ZEPHCORE_BATTERY_WAKE` LPCOMP prep, `msUntilNextCheck()`, `AutoShutdownCli` | `AutoShutdownCli.h` (ADR 0017) |
| `zephcore/app/RepeaterMesh.{h,cpp}` & `RepeaterUplink.cpp` | Meshtastic repeater hooks, `mc.fw.*` firewall, `#pong` ping bot, virtual room and BBS secondary identities, BBS sync TX accounting, `mc.neighbors`, `zc.stats`/`zc.tx.stalls`, rescue note, `uplink` reply cap, advert timer jitter | `AdvertJitter.h`, `MtRelayPort.{h,cpp}`, `RepeaterMeshtastic.cpp`, `RepeaterRoom.cpp`, `PingBot.h`, `McFirewall.h`, `RxStats.h`, `VirtualRoom.h` |
| `zephcore/app/RoomServerMesh.{h,cpp}` | Read-only guest reply/ACK, `timeSyncTick()` post/sync cursor shift, `zc.stats`/`zc.tx.stalls`, rescue hooks | `ZInfo.h`, `TxStall.h`, `MeshTimeSync.h` |
| `zephcore/src/server_main_common.cpp` | External BBS first-boot volume preservation and server `PowerPolicy` tick/wake (`ZEPHCORE_BATTERY_WAKE`) and `RescueCopy` boot sync/format preservation/command follow | `PowerPolicy.{h,cpp}`, `RescueCopy.{h,cpp}` |
| `zephcore/helpers/LoRaConfig.h` & `zephcore/Kconfig` | Meshtastic CR=6 default, byte-budget `ZEPHCORE_OFFLINE_QUEUE_BYTES` (ADR 0030), `DT_HAS_COMPAT` `ZEPHCORE_UI_JOYSTICK` | `zephcore/Kconfig` |
| `zephcore/boards/common/nrf52_partitions_sdv{6,7}.dtsi`, `.github/workflows/build.yml` | Expose the application origin and compile the internal reservation profiles without packaging | `bbs_lite.conf`, `bbs_lite.overlay` |
| `zephcore/app/CompanionCLI.h`, `CompanionMesh.{h,cpp}`, `VContact.cpp`, `src/main_companion.cpp` | Byte-budget `OfflineQueue`, `mc.neighbors`, `#pong`, MT channels (`CompanionMeshtastic`), `ZCommand`, notice stream, BBS direct-route recovery, modem frames and `@B1:` demux, BBS modem repeater commands (reply redirect in `writeFrame`/`sendPush`, response, trace and CLI hooks) | `CompanionMeshtastic.cpp`, `CompanionBbsModem.cpp`, `OfflineQueue.h`, `McNeighbours.h` |
| `zephcore/src/main_companion.cpp` | First-boot RNG seed report kept off the console when the console is the companion's wire port (`COMPANION_PORT_IS_CONSOLE`, devicetree) | upstream report `docs/zephtacore/upstream-reports/zephcore-rng-report-on-companion-port.md` |
| `zephcore/adapters/ble/{ZephyrBLE.{h,cpp},ble_gatt_layout.cpp,ble_internal.h}` | BBS modem GATT service and its second link (`ZEPHCORE_COMPANION_BBS_BLE`) | `CompanionBbsModem.cpp` |
| `zephcore/helpers/ui*/` (`display.*`, `ui_pages.*`, `ui_task.*`, `ui_mesh_actions.cpp`, `joystick_ui_hooks.cpp`, `ui_headless_stubs.c`) | Repeater/companion dashboard metrics, Meshtastic node count & packet summary | `helpers/ui/ui_dash.h` |
| `zephcore/CMakeLists.txt`, `cmake/zephyr_patches.cmake`, `scripts/board_manifest.py`, `boards/*` | Firmware version `"1.19.1-ztc.2"` (ADR 0020), auto-enabled `wifi_companion_zephtacore` & `zephcore,companion-uart` confs, patch lock, `zephtacore` manifest variant, 510 contacts, LPCOMP battery-wake, I2C BMP388 guard | `boards/common/zephtacore*.conf`, `wifi_companion_*` |
| `tests/CMakeLists.txt`, `tests/support/dispatcher_fixture.h` | Include `CMakeLists.ztc.cmake`; foreign-frame fixture hooks (all 7 modified upstream test suites split into `ztc_*_tests.cpp`; obsolete `test_flashsize_choice.py` dropped on Zephyr `add26c03`) | `tests/CMakeLists.ztc.cmake`, `tests/unit/ztc_*_tests.cpp`, standalone `tests/unit/*.cpp`, `tests/harness_tests/test_oled_gate.py` |
| `build.sh`, `gen_provider_catalog.py`, `.github/workflows/{build,tests,pages}.yml` | Separate BBS lab downloads, per-target layout fixtures, build failure exit, `published_variants` & SHA-256 catalog digests, `zephtacore` prerelease/Pages deploy, informational MeshBench jobs (`schedule`/`workflow_dispatch` `soak`, ELF `memory.json` capture) in `tests.yml`, `host-tests` release gate in `build.yml`, web & harness CI jobs alongside `forwarder`, `bbs_modem` and `bbs_feeds` compile checks | `custom_builder_web/`, `tests/web/`, `tests/meshbench/`, `.github/workflows/pages.yml` |
| `zephcore/app/ForwarderMesh.{h,cpp}`, `SensorMesh.{h,cpp}` | `bool savePrefs()` and `formatNeighborsReply(reply, cap)` to match the fork's `CommonCLICallbacks` | `CommonCLI.h` |
| `README.md`, `SECURITY.md`, `LICENSE`, `.gitignore` | Fork identity, licence split (Apache-2.0 Zephyr code), ignores | `README.es.md`, `LICENSE-Apache-2.0.txt` |
| `docs/{ARCHITECTURE,BUILDING,CLI_commands,DESIGN,PROVIDER_CATALOG}.md` | Pointers and CLI reference for behaviour the fork changes | `docs/zephtacore/` |

*(Sidecars in `zephcore/app/`: `MtRelayPort.{h,cpp}`, `RepeaterMeshtastic.cpp`, `RepeaterRoom.cpp`, `RepeaterBbs.cpp`, `RepeaterBbsSync.cpp`, `RepeaterBbsFeeds.cpp`, `CompanionMeshtastic.cpp`, `CompanionBbsModem.cpp`.)*

---

## 3. Upstream PR Backlog (`liquidraver/ZephCore`)

Generic improvements currently carried in ZephtaCore that do not depend on Meshtastic and should be upstreamed as small, independent PRs to shrink the fork's footprint (note: ztc ADR 0018 `HEADER_ERR` rejection, `RADIO-5` LR20xx TCXO fallback and Zephyr `add26c03` `MMU_PAGE_SIZE=0x10000` are already resolved in `1.18.3-zephcore`):

- **LR11xx IRQ acknowledgement** Preserve terminal events raised after the snapshot with the existing selective clear helper. See [forced IRQ race](lr-rx/STABILITY.md).
- **SX126x late interrupt** `sx126x_hal_dio1_irq_enable()` runs the interrupt work again while DIO1 is still high, as the LR11xx and LR20xx do: an event between GetIrqStatus and ClearIrqStatus leaves no edge (`ZTC-SXHAL-003`). Also for Zephyr. Missing in `origin/dev` on 2026-12-23.
- **Reception after a bus error** `lora_radio_rx_survives()` (`lora_radio.c`, all native radios): one failed read or clear of the interrupt status put the chip to sleep and dropped the callback, and nobody listened until the next transmit (`ZTC-SXHAL-005`). Missing in `origin/dev` on 2026-12-23.
- **SX126x BUSY recovery** `sx126x_hal_wait_busy()` and `sx126x_hal_wakeup()` called each other without end while BUSY stayed high; the recovery now sends one wake edge and returns `-ETIMEDOUT` (`ZTC-SXHAL-001`). Also in `origin/dev` on 2026-12-23.
- **LR11xx TX setup** Propagate SDK errors before SetTx, including packet RAM and IRQ setup. See [TX experiments](lr-rx/TX.md).

1. **`oled_power.c` devicetree identification (`9d433583` / `ce1d9275`):** Use `DT_HAS_COMPAT_STATUS_OKAY` + `I2C_DT_SPEC_GET` instead of hardcoded `0x3D` on `i2c0`.
2. **Bounds & pool hygiene fixes (`429894aa`):** `RegionMap::putRegion` overflow check regardless of `id == 0` (`MESH-4`), `Mesh::routeRecvPacket` 6-bit hop cap (`n < 63`, `MESH-13`), `BaseChatMesh::importContact` pending loopback overwrite guard (`MESH-9`), and `StaticPoolPacketManager::allocNew` recycled-slot clearing (`MESH-7`).
3. **Dispatcher TX wake & expiry deadlines (`3ec66041`, `ROLE-1`):**
   - `notifyTxQueued()` / `armNextScheduledTx()` (`3ec66041`) so a later queued packet never overwrites a sooner TX wake already armed.
   - `Dispatcher::msUntilNextMaintenance()` TX expiry deadline (`ROLE-1`, `3e66ddb1`) when `!_radio->isTxActive()`.
4. **`lora_radio_zc_abort_tx()` + `LoRaRadio` deferral/refusal/RSSI fixes (`RADIO-1`, `RADIO-4`, `RADIO-6`, `RADIO-8`):**
   - `lora_radio_zc_abort_tx()` (`RADIO-1`) to clear `LORA_RADIO_OP_TX` if `TX_DONE` is lost across all 3 native radios.
   - `txStartRefusal()` (`RADIO-4`) so driver errors do not increment LBT starvation / relax adaptive CAD.
   - `bool recalibrate()` (`RADIO-6`) returning whether calibration actually ran so deferred recalibrations do not advance the temperature stamp.
   - Remove duplicate `_last_rssi`/`_last_snr` write in `LoRaRadio::rxCallbackStatic()` (`RADIO-8`: single writer in `recvRaw()`).
   - `.busy_when_contended = true` in `lr11xx_lora.c` and `lr20xx_lora.c` (`RADIO-10`, `3e66ddb1`): a header can arrive while the IRQ work holds the lock and has not set `rx_packet_active` yet; SX126x already answers "receiving" there.
5. **`CommonCLI` `savePrefs()` error propagation + NaN-safe `saneRadio()` + boot buzzer restore (`a40d9d61`):** `bool savePrefs()` + `replyIfUnsaved()` so failed flash writes do not report `OK`, NaN-safe `freq` range check in `PrefsJson::saneRadio()`, and restoring `buzzer_quiet` in `boot_prefs.h`.
6. **Storage safety fixes (`ZephyrFS`, `IdentityFile`, `ZephyrDataStore`):** Atomic `.tmp` + `fs_sync` + `fs_rename` commit in `ZephyrFS::open(..., "w")`, unreadable-file guards in `IdentityFile.cpp`, and the `MAX_ADVERT_PKT_LEN` bound on the length read from flash in `ZephyrDataStore::getBlobByKey()` (`97276ae1`).
6b. **CLI input checks still missing in 1.18.3 (`a40d9d61`):** `clock sync` refuses `0xFFFFFFFF` (the `+ 1` wraps to 0 past the build-epoch floor); `sf`/`cr` range-checked before the `uint8_t` cast (`tempradio`, `set radio`); negative `advert.interval`/`flood.advert.interval` refused; `int.thresh` 0-255; a companion answers `Error: not supported on companion` to `password`, `guest.password` and the advert intervals it does not store; the unknown-key `get` reply bounded by `replyCap()`; `set radio` error text from `ZC_RADIO_BW_RANGE_STR`.
7. **Server & uplink polish:**
   - `RoomServerMesh`: ACK and reply `"Error: room is read-only"` when a guest attempts to post so companion apps stop retrying (`c6e4958c` drops without ACK).
   - `RoomServerMesh::timeSyncTick()`: shift `posts[k].post_timestamp`, `client->extra.room.sync_since`, and `push_post_timestamp` on a forward time-sync step.
   - `RepeaterUplink`: bound `handleUplinkCommand()` replies with `cap` instead of `CLI_REPLY_SIZE`.
8. **Build, DTS & board ergonomics:**
   - `cmake/zephyr_patches.cmake`: `file(LOCK ...)` guard so concurrent `west build` invocations sharing one Zephyr checkout do not race on patch application.
   - `boards/common/sensors-i2c.dtsi` (+ `lilygo_techo.dts`): do not auto-probe `bosch,bmp388` at `0x77` because its Zephyr driver soft-resets `0x7E` before reading chip ID.
   - `CMakeLists.txt` + `thinknode_m9/board.overlay`: `zephcore,companion-uart` chosen node auto-enabling `serial_companion.conf`.
   - `zephcore/Kconfig` + `gat562_30s` / `wio_tracker_l1_1w` Kconfigs: `ZEPHCORE_UI_JOYSTICK` default driven from `$(dt_nodelabel_enabled,joystick_up)`.
   - `patches/zephyr/0023-serial-esp32-usb-rx-enable-waiting-data.patch`: ESP32 USB Serial/JTAG input sent during boot no longer leaves the console deaf. Sent as liquidraver/ZephCore#136 (2026-12-18); take upstream's once merged. With it, `ZephyrUartStream::isr()` leaves its loop when the RX ring is full: `irq_rx_ready()` of that driver stays set with RX off. For Zephyr too: its `main` has the same driver (2026-12-17).
9. **Future generic feature candidates:** Byte-sized companion offline queue (ADR 0030), 510 contacts + PSRAM secret cache, pinned RX duty-cycle window unit tests (`1093b50e`), low-battery LPCOMP auto-shutdown/wake on `gat562_30s` & `promicro_sx1262` (ADR 0017), `RescueCopy` (ADR 0021).
10. **LBT window floor (ztc ADR 0044):** two forwarders released by one reception tie 1 in `LBT_BACKOFF_SLOTS`; reported as liquidraver/ZephCore#137 (issue, no PR). The fork carries 16; take upstream's answer at the next sync.
11. **Open upstream PRs the fork already carries:** liquidraver/ZephCore#125 (held reply), #126 (contact dump stays with the asking client), #127 (`ro.password` change revokes its logins; the fork also covers the sensor), #128 (pending ACK keyed by the peer; the fork also covers Meshtastic DMs, the BBS modem and contact replacement). Take upstream's once merged and keep the fork's extra paths. Candidate, not sent: `CompanionMesh::deleteContact()` with `helpers/ListCursor.h` (joystick deletion saved, no contact skipped in a dump).
