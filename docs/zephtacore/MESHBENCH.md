# MeshBench relay tests and release testing spike

## Phase 1 — run the checks

[The pytest suite](../../tests/meshbench/test_relay.py) uses the bundled MeshBench 0.5.0 on Linux x86_64 or
Apple silicon with Python 3.12. It runs two to four Renode processes per case. No board, flashing, system install
or GUI is needed. Use a short scratch path without spaces. The first run downloads MeshBench, the
official MeshCore 1.14.1 RAK4631 repeater and 1.19.0 USB companion, ZephtaCore 1.18.2-ztc.1, ZephCore 1.19.0,
the previous ZephtaCore release, the ZephCore release of the last sync and Nordic s140 6.1.1. The firmware
images are listed with their SHA-256 in [references.txt](../../tests/meshbench/references.txt).
[prepare.sh](../../tests/meshbench/prepare.sh) checks the SHA-256 of every download before use.

After each release or upstream sync, run `python3 tests/meshbench/update_references.py` from the repository
root and commit the change to references.txt. It needs `gh` and the upstream tags. It rewrites two pins with
the SHA-256 GitHub reports for the RAK4631 repeater UF2. `previous.uf2` is the newest published ZephtaCore
release older than `ZEPHCORE_FIRMWARE_VERSION` in `zephcore/CMakeLists.txt`, the tag build.yml publishes
the candidate under. A dev or master build of the released version therefore compares against the release
before it. `upstream_sync.uf2` is the newest `X.Y.Z-zephcore` tag merged into HEAD. `stable.uf2` and
`upstream.uf2` stay as historical references. The Nordic licence stays beside the extracted HEX.

On Ubuntu 24.04 install the runtime dependencies before preparing the lab.

```bash
sudo apt-get update
sudo apt-get install -y libegl1 libwayland-egl1 libwayland-cursor0 libxkbcommon-x11-0 libx11-xcb1 libxcursor1 curl unzip patch libdigest-sha-perl
```

From the repository root, point ZTC_UF2 at the actual repeater artifact. The build recipe below uses
the seeded Zephyr workspace. If you already have the UF2, skip the build and export its absolute path.

```bash
# On the seeded macOS workspace only
source "$HOME/zephyr-seed/env.sh"
row=$(python3 zephcore/scripts/board_manifest.py matrix nrf | grep '^rak4631|repeater|zephtacore|')
IFS='|' read -r board role variant confs rest <<< "$row"
west build -b "$board" zephcore --pristine -d build-meshbench -- -DEXTRA_CONF_FILE="$confs"
export ZTC_UF2="$PWD/build-meshbench/zephyr/zephyr.uf2"
```

```bash
export ZTC_LAB=$(mktemp -d /tmp/ztc-meshbench.XXXXXX)
python3.12 -m venv "$ZTC_LAB/venv"
source "$ZTC_LAB/venv/bin/activate"
python -m pip install -r tests/meshbench/requirements.txt
python -m pytest --collect-only -q tests/meshbench > "$ZTC_LAB/collected.txt"
bash tests/meshbench/prepare.sh "$ZTC_LAB"
# Optional companion image from the rak4631|companion|zephtacore manifest row
# export ZTC_COMPANION=/absolute/path/to/companion.uf2
python -m pytest -v tests/meshbench --junitxml="$ZTC_LAB/report.xml"
python tests/meshbench/report.py "$ZTC_LAB"
```

Keep the two exported variables and virtual environment to rerun pytest. To focus on one case append
`-k candidate`. Without ZTC_LAB the optional tests skip during ordinary collection. Every case gets a
fresh HOME, flash and socket. Run sequentially. Results under `$ZTC_LAB/results/<case>/` include hashes,
engine log, console and emulator logs, and the event window if reached. A new run reuses those output
names. Keep the report and results together before repeating a failure.

Every case also writes `run.json` (sim state with seed, workbench and client versions, environment, image
paths, harness hashes) and `events-all.jsonl` (every event the engine holds), even when it fails. Relay
cases add `config.json` (placement, links, Zephyr nodes) and `commands.json` (each boot banner wait and
console command with the engine time it was sent and, if its reply arrived, accepted). `timing.json` has one entry per round:
Alice's origin TX, the uptime reference taken before the advert, and for each relay the engine event and
a `stats-core` sample (`uptime_secs`, `queue_len`, engine time at send and reply) taken right after
its RX of the message, its TX and its TxDone (TX start plus the airtime in the event). The firmware does
not log the enqueue: a `queue_len` above its idle value in the RX sample shows the forward was already
queued. `clock_checks` lists the clock node's samples that closed the window; `origin_reference` and
`origin_checks` are Alice's samples while her TX was awaited. `diagnosis.json` gives,
per node and round, `stats-packets` before and after with the delta, every event the node heard or sent,
and the packet IDs that carried Alice's message. USB cases write `usb.json` even when the first USB wait fails, and `messages.json`: the engine time of each
step (connect, session, startup broadcast, advert, contact, message sent, received, ACK) and, per text, the matching lines at
the sender and the receiver.

| Case | Expected observation |
| --- | --- |
| candidate, repeat | Two separate boots of the supplied UF2. One Alice flood reaches Bob through Relay per boot. |
| off | Same image and links with forwarding disabled. Relay receives the flood, Bob does not. |
| region_deny | Same image and links with `region denyf *`. Relay receives the flood, blocks forwarding, Bob does not receive it. |
| isolated | All official images with Alice cut off from both other nodes. Only Alice transmits the test message. |
| official | All official images, wildcard floods permitted. The two-hop control must work. |
| stable, upstream | Same relay topology with the pinned ZephtaCore and ZephCore references. |
| previous, upstream_sync | Same relay topology with the previous ZephtaCore release and the ZephCore release of the last sync. |
| chain | Alice → Relay → Relay2 → Bob. Both relays run the candidate. Verify three distinct packet IDs and counters on both relays and Bob. |
| mixed_chain | Alice (official) → Relay (candidate) → Relay2 (official 1.14.1) → Bob (candidate). Verify three distinct packet IDs and interoperability across mixed repeater generations. |
| diamond | Alice → Relay / Relay2 → Bob with Relay–Relay2 linked at 95 dB (Relay, Relay2, and Bob run candidate). Both relays receive Alice, at most one TX per relay, Bob receives without loops. |
| route_recovery | Same diamond topology over two rounds. Round 1 delivers normally; round 2 disables `Relay` (`set repeat off`) and verifies Alice's second advert reaches Bob solely through `Relay2`. |
| companion | Two candidate USB companions exchange channel 0 ping and pong. Each receiving console must contain the sender name and text. |
| interop | Candidate USB companion and MeshCore 1.19.0 exchange adverts, discover contacts, then send private messages both ways. Require each recipient text and the sender’s matching ACK. |
| relayed_interop | Candidate USB companion Alice and MeshCore 1.19.0 Bob separated by 200 dB, linked only through candidate repeater Relay. Exchange `CMD_SEND_SELF_ADVERT` flood adverts (`[7, 1]`), contacts, and private messages + ACKs both ways with zero direct Alice–Bob RX. |
| soak | Set `ZTC_SOAK=true` or select the manual Actions input. Ten distinct adverts on one boot, exactly one relay and delivery per message. |

The tests verify every UF2 payload against the emulator flash dump. Automatic provisioning is disabled.
One loaded run of the spike client showed a peer boot banner without its provisioning commands. The suite
waits for each banner and checks the replies to explicit name and clock commands on official nodes. It observes 35 seconds of engine time after Alice's origin TX. Official Alice lags the engine like an
official relay, so her TX is awaited until her `uptime_secs` is 6 s past a sample taken when she accepts
the advert command.
A new packet ID must carry the same message ID from Relay to Bob. The suite also checks firmware
flood counters. A later retransmission by Bob can return to Relay. The count of deliveries to Bob
is checked separately. Compare message IDs within one case only.

[The Renode wrapper](../../tests/meshbench/renode) only changes the generated platforms for
Zephyr images. [The SAADC patch](../../tests/meshbench/saadc.patch) applies to a scratch copy of
the emulator support files. Both all-official controls use the original emulator configuration.
When upgrading MeshBench, recheck the platform template, INTEN implementation, pinned hashes,
Python client, console provisioning and flash layout before trusting results.

### Radio profile

The engine takes a frame's airtime and the virtual SX1262 `TxDone` from each node's project radio, not from
the modulation the firmware sets on the chip (MeshBench/meshbench#830). The default project radio is
`EU/UK (Narrow)`: SF8, CR 4/8. `tests/meshbench/radio_profile.py` therefore applies one radio per run to both sides:

* Engine: `radio.preset` after placing every node. Before that it answers `nodes: 0` and changes nothing.
* Zephyr repeaters: `tempradio` with the same values.
* Official repeaters: `set radio`, `reboot`, then `get radio` must report the values. With `tempradio` the
  official Bob missed the relayed advert in 4 of 14 runs. Its counters show it had also missed the startup frame sent
  about when 1.14.1 applies the settings. With the reboot it happened in 1 of 30. Not traced, nor checked on a real
  SX1262.
* USB companions: `companion.connect` sends them the engine's radio.

`ZTC_RADIO_PRESET` selects `Portugal 868` (default: 869.618 MHz, SF7, 62.5 kHz, CR 4/6, ZephtaCore's own default)
or `EU/UK (Narrow)`. `results/<case>/radio.json` records what was applied. The multi-node `bbs_sync_*` cases always run at
500 kHz, SF7, CR 4/5 on both sides: BBS sync waits 1000 x airtime between frames, so on a mesh preset a
convergence takes longer than the 512 s that Renode's RTC1 allows. MeshBench has no such preset; the harness writes it into
a saved project and reopens it.

Before this, firmware and engine disagreed in every case:

| Nodes | Firmware radio | Engine radio | 116-byte frame, firmware / engine |
| --- | --- | --- | --- |
| ZephtaCore and ZephCore repeaters in `test_relay.py`, `bbs_lifecycle_isolation`, `bbs_companion_dm` | SF8, 62.5 kHz, CR 4/5 (`tempradio`) | SF8, 62.5 kHz, CR 4/8 | 796 / 1164 ms |
| Official 1.14.1 repeaters | SF8, 62.5 kHz, CR 4/5 (image default), 16-symbol preamble | same | 730 / 1164 ms |
| USB companions | SF8, 62.5 kHz, CR 4/8 (sent by MeshBench) | same | 1164 / 1164 ms |
| `bbs_sync_*`, `bbs_private_no_public_leak`, BBS-Lite | SF7, 500 kHz, CR 4/5 (`tempradio`) | same | 55 / 1164 ms |
| ZephtaCore before `tempradio` (startup NodeInfo) | SF7, 62.5 kHz, CR 4/6 | same | 508 / 1164 ms |

The Zephyr driver aborts a transmission at 2 x its own airtime + 100 ms. Only the last two rows pass that limit
(210 and 1116 ms for this frame); in the first two the frames were up to 1.6 times too long, without an abort. Timings
measured before this change are not comparable with later ones.

Local runs of 2026-12-19 (macOS, RAK4631 images of 6e69dea9, BBS image of 21f30858, harness of PR #64 plus this change):

| Suite | Result |
| --- | --- |
| `test_relay.py`, 20 cases x 3, Portugal 868 | 58 of 60 pass |
| `official`, `candidate`, `interop`, `diamond`, EU/UK (Narrow) | 4 of 4 pass |
| Four short BBS cases x 2, matched radios | 8 of 8 pass |
| Same four, previous mismatched radios, once | 4 of 4 pass |

The matched radio removes the impossible overlaps: with the old settings `bbs_sync_pair` had two pairs of transmissions by the
same node overlapping and one `receiver-busy` miss, now none. It does not remove two known failures. In `route_recovery`
both relays drew the same forward slot and collided at Bob (liquidraver/ZephCore#137). In `upstream` the official Bob
counted no reception although the engine delivered the frame. A separate run of this change without PR #64
passed `candidate` and `remote_admin` and failed `relayed_interop`: the official companion Bob also missed Alice's
relayed advert and received again only after its own transmission.

Still not matched: the engine always counts a 32-symbol preamble at SF7 and SF8. Official 1.14.1 and the Meshtastic
frames of ZephtaCore send 16, so at SF7 the engine adds 33 ms to each of them.

### Multi-hop and scale

The chain pins the three adjacent pairs at 95 dB and all other pairs at 200 dB.
In a local run the same message traversed packets 3, 4 and 5. Alice transmitted at 23710 ms,
Relay forwarded at 25110 ms, Relay2 at 26430 ms, and Bob received at 27594 ms. Each repeater
reported one flood transmission even though both heard traffic returning over the path.
In a separate ten-advert run Relay reported 20 flood receptions and ten flood transmissions.

This is small-scale MCU emulation. The current [Linux port](../LINUX_NATIVE.md) expects physical
spidev and GPIO character devices. MeshBench 0.5.0 [retired the separate radio server](https://github.com/MeshBench/meshbench/blob/v0.5.0/docs/emulated-published-firmware.md).
A native port would need to couple [virtual-sx1262](https://github.com/MeshBench/virtual-sx1262)
to the simulated SPI, NSS, BUSY and DIO1 signals and the engine clock. Validate it against the same
positive and negative traces before using it for scale. MeshBench native MeshCore peers alone do
not execute ZephtaCore.

### GitHub Actions

[Host tests](../../.github/workflows/tests.yml) runs the `quick` host job on non-documentation PRs and pushes to master. The MeshBench jobs run **only on manual
dispatch** (`workflow_dispatch`, optional `soak` and `repeats` inputs) until the suite is complete; see [MESHBENCH_ROADMAP.md](MESHBENCH_ROADMAP.md).
Every job runs on Ubuntu 24.04 x64; macOS is for local runs only. Each test job runs only its own files,
writes its own `collected.txt`, JUnit and verdict, and uploads its own artifact. Every collected case
belongs to exactly one profile:

| Profile (job) | Images | Cases |
|---|---|---|
| relay (`meshbench-relay`) | `meshbench-build`: `rak4631` repeater and companion manifest rows | `test_relay.py`, 23 cases (includes `region_hot_toggle` and `channel_echo`); `soak` is an expected skip unless requested |
| bbs (`meshbench-bbs` / `meshbench-bbs-multi` / `meshbench-bbs-window`) | `meshbench-build-bbs`: RAK4631 repeater with full BBS in the `bbs_lite` reservation (`ZTC_BBS_UF2`) and with `bbs_lite.conf` (`ZTC_BBS_LITE_UF2`); companion from `meshbench-build` (`ZTC_COMPANION`) | `test_bbs.py`, 11 cases split `6 + 4 + 1` (`meshbench-bbs-multi` runs `chain_3nodes`, `route_recovery`, `peer_revoke`, `mesh_4bbs`; `meshbench-bbs-window` runs `bbs_sync_window_32`, `max_sim_s=6600`, passing in `58m57s` with `preferReply()` in CI `50804987292`) |
| esp32s3 (`meshbench-esp32s3`) | `heltec_wifi_lora32_v43` repeater manifest row, `--sysbuild` (`ZTC_ESP32S3_BUILD`); QEMU bundled with MeshBench | `test_esp32s3_mcuboot.py`, 5 cases (`overwrite`, `corrupt`, `truncated`, `bad_header`, `second_boot_clean`) |
| official Meshtastic (`meshbench-mt-official`) | Official Meshtastic 2.7.26 UF2 (`ZTC_MT_OFFICIAL_UF2`) and, for `relay`/`hop_limit_zero`/`dual_protocol`, the candidate repeater; [MESHTASTIC_OFFICIAL_SIM.md](MESHTASTIC_OFFICIAL_SIM.md) | `test_meshtastic_official.py`, 4 cases (`pair`, `relay`, `hop_limit_zero`, `dual_protocol`) |
| bench (no job) | Physical nodes, [HIL_BENCH.md](HIL_BENCH.md) | `test_hil.py`, 2 cases |

Publication in build.yml has no dependency on any of these jobs, so a red MeshBench run does not block a
release. They build the commit separately; they do not check the published release bytes.

The `MeshBench verdict` step of each test job runs `report.py --check` and fails the job, and so the run,
unless every collected case passed or is a skip the profile expects (`--expect-skip`: only relay `soak`
when not requested). Each case is reported as one of:

| Verdict | Meaning |
|---|---|
| passed | Passed, and a relay/BBS case left `results/<case>/engine.log` |
| functional failure | `AssertionError` or `pytest.fail()`: a finding about the firmware |
| infrastructure error | Any other exception, a setup/teardown error, missing `engine.log`, no or unreadable JUnit, or no `collected.txt` |
| expected skip | Skipped and matched by `--expect-skip` |
| unexpected skip | Skipped and not expected by the profile |
| missing | In `collected.txt` (written by `pytest --collect-only` before the lab is prepared) but absent from JUnit |

JUnit, the inventory and every `results/<case>` directory are uploaded even when a step fails, as
meshbench-results, meshbench-bbs-results and meshbench-esp32s3-results (with the MCUboot and signed
application images) and meshbench-mt-official-results; the RAK4631 images are in meshbench-rak4631 and meshbench-rak4631-bbs. All are kept
seven days. Progress of the release test plan: [RELEASE_TEST_STATUS.md](RELEASE_TEST_STATUS.md).

With `repeats`, the relay job runs on ten runners (`meshbench-results-1` to `-10`), and `meshbench-repeats` prints one
row per case: attempts passed, other verdicts and the spread of durations (`report.py --repeats 10`). It fails unless
all ten attempts left evidence and every case passed or was an expected skip in each. The other jobs run once. A run
cancels the previous one of the same branch, so repeats go in one run.

### Reading the evidence

The job summary shows per-case JUnit results, image hashes, observed advert counts, and a
`Candidate vs reference` delta table comparing latency and UF2 size against `stable` and `upstream`.
The first delivery is measured from Alice TX to Bob RX in engine time. It is a single sample.
The pinned Alice name produces a 116-byte advert. An extended run also recorded independent
127-byte transmissions from Alice and Bob. Keep all events and select the 116-byte origin before
matching message and packet IDs. Recheck that discriminator when changing the official image.
The extended run spans at least 350 simulated seconds. It does not establish long-term reliability.

The official-only control also missed forwarding on [Ubuntu](https://github.com/xejarque/ZephtaCore/actions/runs/49194360905)
and [later runs](https://github.com/xejarque/ZephtaCore/actions/runs/49201868204).
By default (`MESHBENCH_RENODE_LOCKSTEP` unset), Renode runs free against the engine clock:
because Arduino MeshCore busy-loops rather than sleeping in `WFE`, its firmware `millis()`
lags ~9x locally (and further on CI) behind engine time, stretching its 0-2.91 s random flood
retransmit delay plus 1.16 s TX airtime past a fixed 35 s engine window. `MESHBENCH_RENODE_LOCKSTEP=1`
is not used because it slows execution ~14x in wall-clock time and triggers `Dispatcher::outbound_expiry`
before `TxDone` on the official firmware. The `official` case therefore extends its observation
window until Relay's own `stats-core` `uptime_secs` is at least 6 s past the sample taken after its RX
of Alice's packet (Relay2's RX of the first hop in `mixed_chain`). The reference used to be taken before
Alice sent, which did not guarantee 6 s from RX.
Keep that historical failure documented and capture firmware counters before asserting the final route.
The candidate and both negative controls passed that run.

### USB interoperability

The official RAK4631 USB companion images 1.14.1 and 1.19.0 entered CLI Rescue locally.
Setting P0.09 and P0.31 high before startup did not resolve it. For the official 1.19.0
companion only, the wrapper models the released active-low user button at each P0.IN read.
The bundled platform maps gpio0 at 0x50000500, so IN at 0x50000510 is offset 0x10.
Only bit 9 changes. This produced binary USB responses instead of the rescue banner.
See the [pin assignment](https://github.com/meshcore-dev/MeshCore/blob/companion-v1.19.0/variants/rak4631/platformio.ini)
and [long-press handling](https://github.com/meshcore-dev/MeshCore/blob/companion-v1.19.0/src/helpers/ui/companion-new/UITask.cpp).
The test cannot validate the physical button or rescue mode.

MeshBench sends the clock, radio and power commands on connect. Wait for the three OK responses.
Frame 128 signals a received advert. Refresh contacts and verify each peer by name before using
`console.cli msg`. MeshBench matches the confirmation to the ACK identifier in the send response.
In [the first extended Linux run](https://github.com/xejarque/ZephtaCore/actions/runs/49198491548/job/151352158043),
Alice transmitted 88 bytes at 40600–41534 ms while Bob transmitted his 22-byte confirmation
at 40820–41197 ms. Both events were classified as half-duplex misses. Bob showed the message,
Alice never received its ACK. The candidate schedules NodeInfo at 30 s from arming
(`MtRelayPort.cpp`). The trace exposes size and time, not the decoded broadcast type.
For the direct interoperability case, require Bob's reception of Alice's autonomous 88-byte
frame before starting private traffic. This is specific to the default candidate configuration.
Review the discriminator if startup traffic changes. There is no retransmission by the test.
Collision recovery is outside this case.

The test requires both the delivered line for the intended name and text, and the separate receiving
transcript. Inspect `usb.json` alongside the raw console logs. Local pytest passed both directions
with the official peer. Native simulation at scale and physical validation remain open.

### Phase 1.1 runner comparison

Both builds produced UF2 SHA-256 `72a513c1c0f73f0e6cffd530c661cd9d6d6fd2b8caaf79a4f153e20e3828acd9`.
The [Ubuntu job](https://github.com/xejarque/ZephtaCore/actions/runs/49166935120/job/151250022558)
passed all five cases in 357 s of pytest time. The
[macOS job](https://github.com/xejarque/ZephtaCore/actions/runs/49166754409/job/151249460412)
passed both candidate runs and both negative controls. Its all-official control saw Alice TX and
Relay RX but no Relay TX during the fixed 35 s engine window due to the free-running Renode CPU-clock
lag described above. This comparison uses one run
per platform. Standard hosted compute is [free for public repositories](https://docs.github.com/en/billing/concepts/product-billing/github-actions).
The choice of Ubuntu reflects the observed results and shorter job duration.

## Original investigation and proposed coverage

Use a virtual network for frequent integration checks and retain a small physical bench for release candidates.
This is a proposal. No release gate should depend on an emulator until a known-good reference passes, a broken
route fails and repeated runs produce reproducible evidence.

## Coverage by layer

| When | Runner | Evidence |
| --- | --- | --- |
| Every PR | Existing host suite, ASan/UBSan, Python harness and web tests | Protocol bytes, parsers, prefs, dispatcher and fake-bus driver tests. Add short parser fuzz runs. |
| Relevant PRs | Manifest builds | Nordic, ESP32, STM32WL and Linux representatives. Compare RAM, flash and warnings per role. |
| Manual dispatch (later PRs and nightly) | Zephyr native_sim and pytest | Start small networks, then increase load. The [Linux port](../LINUX_NATIVE.md) has TCP and file flash but currently needs physical SPI/GPIO. Evaluate the virtual chip boundary described above. |
| Nightly and release | MeshBench with Renode for nRF52840 and compatible QEMU for ESP32 | Exercise actual release images. Native MeshBench runs host MeshCore and is useful for peers. Validate each board separately. |
| Release candidates and hardware changes | Dedicated Nordic and ESP32 nodes plus a stable MeshCore peer | Flash once per image. Verify boot, USB, BLE reconnect, RF, sleep, current, reset and persistent data. |

[Renode directly](https://renode.readthedocs.io/en/latest/tutorials/zephyr-ptp-testing.html) offers ELF debugging
and Robot Framework if the board model needs changes. [Twister](https://docs.zephyrproject.org/latest/develop/test/twister.html)
can organize device tests. Evaluate BabbleSim separately for BLE. MeshCore-only simulators such as
[meshcore_sim](https://github.com/matthewdgreen/meshcore_sim) and [mcsim](https://github.com/Brent-A/mcsim)
cannot establish that a shipped Zephyr driver works.

## Regression plan

1. Make publication depend on host tests for the same SHA. Currently tests.yml runs on PRs and master pushes,
   while build.yml also builds zephtacore and create-release depends on build jobs alone. Promote the exact
   tested artifacts by SHA-256. Keep ELFs, configuration, simulator version, topology, seeds, traces and JUnit.
2. Test direct delivery, relay chains, alternate paths, duplicate suppression, loss of a relay or ACK,
   simultaneous TX, CAD/backoff, congestion, corrupt frames and RX after sleep. Cover private messages,
   adverts and companion frames in both directions with official MeshCore, upstream ZephCore and the previous release.
3. Exercise contact chunks, secret cache, message policy, offline queues, time sync, BBS where enabled,
   full tables, interrupted writes, corrupt prefs, upgrades, reconnection, timer wrap and sustained traffic.
4. Compare delivery, p95 latency, duplicates, ACK loss, retransmissions, crashes and resource usage against
   stable using identical inputs. Block deterministic failures. Measure variance across seeds before setting
   statistical thresholds or runtime budgets. Simulated RF does not certify receiver sensitivity or timing.

## Phase 0 acceptance

Use the RAK4631 repeater zephtacore manifest row. Import the UF2 without automatic provisioning
([dialect none](https://meshbench.github.io/docs/firmware-integration.html)). Check boot address 0x26000,
console (USB CDC ACM), SPI instance, SX1262 IRQs and matching RF settings. The
[emulator](https://meshbench.github.io/docs/emulation.html) documents 28 KiB persistence at 0xED000.
[Our layout](../../zephcore/boards/common/nrf52_partitions_sdv6.dtsi) needs 16 KiB NVS at 0xD0000 and
128 KiB LittleFS at 0xD4000. Do not infer upgrade or persistence safety from this run.

Isolate official MeshCore A and B. Verify no direct delivery, then a positive control with an official
repeater. Substitute the candidate without changing the links. Require a fresh A packet, correlated RX and TX
at the candidate and a single B delivery with the relay path. Disable the relay and repeat with a fresh packet.
Archive traces and repeat via the [headless test interface](https://meshbench.github.io/docs/testing.html).

## Phase 0 experiment (2026-12-13)

On macOS arm64, use the [bundled v0.5.0 release](https://github.com/MeshBench/meshbench/releases/tag/v0.5.0)
(dmg SHA-256 `e772c2832ab2bce72f1c59fe6e4713e1f8fb55142129b397b6a67502f744122a`).
Run Contents/MacOS/meshbench-bin directly. The meshbench wrapper launches the GUI. Use the matching Python
client (the v0.5.0 tag still needs the packaging workflow's version stamp). Use separate HOME directories
for independent runs. Fetch Nordic s140 6.1.1 from MeshBench Resources. The official image downloaded with
`meshbench-bin firmware -get RAK_4631/repeater` was repeater-v1.14.1-467959c,
SHA-256 `cf3fafb6863e46b23b06eb2a37164903a1f9ae9b9dff008bf7e91d66f7026fe3`.

Build from 0693a0e7 with Zephyr add26c03d61f469481fefca6256da82a3aff831a and SDK 1.0.1 in a seeded workspace.

```sh
source "$HOME/zephyr-seed/env.sh"
python3 zephcore/scripts/board_manifest.py matrix nrf | grep 'rak4631|repeater'
west build -b rak4631 zephcore --pristine -- \
  '-DEXTRA_CONF_FILE=boards/common/repeater.conf;boards/common/zephtacore.conf'
shasum -a 256 build/zephyr/zephyr.uf2
```

Measured 346032 B flash, 107748 B RAM. The 692224-byte UF2 began at 0x26000 and had SHA-256
`d34f0ed3299b88266ad6de1e77e1667b28bf69a2c5d00ad6d4e28fbe0b2ef12c`.
All candidate runs used this image unchanged. No physical board was flashed.

### Emulator findings

* Stock profile reached the Zephyr banner. In the generated zephyr.dts the SX1262 uses legacy SPI1 at
  0x40004000, IRQ 4, NSS P1.10 and DIO1 P1.15. MeshBench attached it to SPIM3 at 0x4002F000 and logged
  the application's SPI accesses as unhandled twi1 operations. For Relay only, unregister twi1 after
  twim.repl, change radiospi in node.repl to 0x40004000 with easyDMA false and route its interrupt to nvic@4.
* With SPI fixed, Renode logged an unhandled SAADC write of 0x23 at offset 0x300 followed by TASKS_START
  and no sample. CPU samples resolved to the Zephyr idle loop. The bundled NRF52840_SAADC.cs implements
  INTENSET/CLR only. In an isolated support directory, implement INTEN at 0x300 as read/write of the same
  interrupt mask with UpdateInterrupt on write. The same image then reached the repeater CLI.
* DWT CYCCNT reads at 0xE0001004 are unmodelled. The stage 4 and 6 timing health checks reported constant
  deltas. The firmware continued with mixed sources. Never reuse simulated identities in production.
* Pin all three imported builds via set_firmware(..., apply=False) before starting. Confirm node.resc and
  the flash image for every node. In an earlier run asynchronous pinning left native processes running
  despite the reported firmware labels. Discard that run. An engine RX event alone does not prove that the
  Zephyr driver consumed a packet.
* Default ZephtaCore was SF7 CR4/6, official peers SF8 CR4/5. This experiment used the local CLI command
  `tempradio 869.618,62.5,8,5,10`; the suite now follows [Radio profile](#radio-profile). The console reports the saved parameters on get radio. The SPI trace
  shows SetModulationParams changing from 8B 07 03 02 00 to 8B 08 03 01 00.

### Isolated relay result

**Phase 0 passed with two emulator adaptations.** Three Renode RAK_4631 nodes, Alice and Bob on the
official UF2 above. Use Workbench.headless with a blank project. Place simple repeaters at latitude 56.19
and longitudes -3.18, -3.17 and -3.16 (Alice, Relay, Bob). Before sim.start use
`wb.call("link.pin", {"a":"Alice","b":"Bob","loss_db":200})` and pin both relay legs at 95 dB.
Send `advert` once through Alice's USB console after provisioning. All times below are engine milliseconds.
The repeated identity and timestamp in separate fresh environments produced the same message ID
4343985557155318990. Correlate within one run only. The relay's own startup advert is a different message.

| Run | Alice TX | Relay RX | Relay TX | Bob RX from Relay |
| --- | ---: | ---: | ---: | ---: |
| Candidate 1 | 38880 | 40044 | 40140 | 41304 |
| Candidate 2 | 43100 | 44264 | 44410 | 45574 |
| Candidate with set repeat off, confirmed by get repeat | 39740 | 40904 | none | none |
| Official peers with Alice to Relay also at 200 dB | 37840 | none | none | none |
| Official repeater with forwarding explicitly enabled | 45370 | 46534 | 53940 | 55104 |

The first run carried 116 bytes in packet 2 and 117 in packet 3. In the second run, packets 3 and 4
carried the same message. Bob later forwarded it as packet 5. There was exactly one delivery to Bob in
each enabled run and none directly from Alice. The second candidate's stats-packets reported flood_rx=1
and flood_tx=1. Bob reported flood_rx=1. With repeat off those three counters were 1, 0 and 0 respectively.
For each of the five checks, compare every 256-byte UF2 payload against each node's flash_00026000.bin
at the UF2 target address minus 0x26000. The comparisons passed for all 15 loads.

An initial all-official run saw Relay RX only. The positive control above used `set repeat on`,
`region allowf *`, `region save` and a longer observation window. Those changes were combined, so the
first miss cannot be attributed to one of them. Version 1.14.1 rejected the automatic flood.max.advert
setting. Do not rely on that setting. The timings are observations, not comparative performance figures.

## Automated CI and extended MeshBench suite

`tests/meshbench/test_relay.py` covers:

* **Forwarding, persistence and collision stress:** `candidate`, `repeat`, `off`, `region_deny`, `persistence` (`set name`, `set repeat`, `password`, and `region denyf *` / `region save` verified across `reboot` CLI before relaying), `collision_recovery` (dual simultaneous senders provoking `collision`/`receiver-busy` followed by a clean forwarded advert), and `isolated`.
* **Baselines:** `official` (v1.14.1), `stable`, and `upstream` (ZephCore) controls for `Candidate vs reference` latency and UF2 size comparisons in `tests/meshbench/report.py`, plus `previous` and `upstream_sync` from `references.txt`, which report.py does not compare yet.
* **Multi-hop and failover:** `chain`, `mixed_chain`, `diamond`, and `route_recovery` (failover when primary relay toggles `set repeat off`).
* **USB companion and remote admin:** `companion`, `interop`, `relayed_interop`, and `remote_admin` (bad password rejected, valid `login`, `req_status`, and remote `cmd ZtcRelay get name`).
* **Extended soak:** `soak` (10 consecutive rounds, enabled via `ZTC_SOAK=true` locally or by the `soak` input of a manual `workflow_dispatch` of `.github/workflows/tests.yml`).

### Firmware memory and release gate

* `.github/workflows/tests.yml` measures `build/zephyr/zephyr.elf` with `arm-zephyr-eabi-size` for both RAK4631 `repeater` and `companion`, publishing `firmware/memory.json`; `tests/meshbench/report.py` renders `### Firmware memory (RAK4631)`.
* No release gate: the `host-tests` job that the MeshBench branch added to `build.yml` was **not** merged, because `ZTC-BBS-037` fails on `dev` too and would block every release. Reconsider it once that test is fixed (roadmap item R1).

### Simulation constraints and spikes observed

Every finding below came from local Renode, QEMU, and MeshBench runs while building out the suite:

1. **Official Arduino v1.14.1 CPU lag and rejected lockstep (`official`, `mixed_chain`):**
   Official MeshCore repeaters busy-loop (~9–12x behind `VirtualSX1262Engine` `simMs`), so fixed `35 s` engine-time windows expired before the Arduino relay's random TX backoff elapsed. Forcing `MESHBENCH_RENODE_LOCKSTEP=1` was **tested and rejected**: it slowed emulation ~14x in wall time and triggered `outbound_expiry` before `TxDone`. Instead, control runs (`clock_node = "Relay"` on `official`, `"Relay2"` on `mixed_chain`) bound observation windows by the official node's `stats-core` `uptime_secs` advancing `>= 6 s` past the sample taken after its RX of the message (`timing.json`).
2. **Zephyr autonomous startup `NodeInfo` and `ZephyrRNG` first-boot retry:**
   Zephyr repeaters and companions broadcast an autonomous 88-byte Meshtastic `NodeInfo` ~30 s after boot (`~34–49 s` engine time). `run_mesh` waits until `52000 ms` (`reboot_ms + 52000 ms` after `persistence`'s `reboot`) and `run_remote_admin` waits until `52000 ms` so startup traffic leaves the air first; `run_companions` awaits RX of the 88-byte `NodeInfo` plus `5 s` settle. Zephyr companions connect as soon as `*** Booting Zephyr` appears: the first-boot RNG report no longer reaches the app port.
3. **Companion flood adverts, official `P0.09` hook, and `tempradio` settle:**
   * `companion.advert(..., flood=True)` emits zero-hop adverts in MeshBench 0.5.0; relayed companion discovery uses `companion.raw` `[7, 1]`.
   * `tests/meshbench/renode` gates the active-low `P0.09` user-button read hook (`value | 512`) on `ZTC_OFFICIAL_COMPANIONS` instead of `Alice` alone, unblocking multi-role `interop` and `relayed_interop`.
   * `tempradio` schedules `set_radio_at = futureMillis(2000)` (`RepeaterMesh`), so provisioning waits `3 s` sim time before originating traffic; `diamond` and `route_recovery` place ZephtaCore on `Bob` too because official MeshCore defaults `rxdelay` differently.
4. **Flash persistence in Renode (`NRF52840_NVMC.cs` vs in-process `reboot`):**
   Inspecting MeshBench's `NRF52840_NVMC.cs` showed `Keep()` only persists `0xED000..0xF4000` (`MESHBENCH_FLASH_KEEP`) when crossing `ConfigMode != ReadOnly -> ReadOnly`, missing ZephtaCore's `NVS` (`0xD0000`) and `LittleFS` (`0xD4000..0xF4000`) across separate Renode launches. Issuing CLI `reboot` within the same running Renode instance preserves sysbus flash cleanly, allowing `persistence` to verify `set name`, `set repeat`, `password`, and `region denyf *` + `region save` (`-> *^`) end to end.
5. **Collision stress and `Alice2` payload sizing (`collision_recovery`):**
   5-char `Alice` emits `116 bytes,` adverts while 6-char `Alice2` emits `117 bytes,` adverts. Round 0 triggers real `VirtualSX1262Engine` `miss` events on `Relay` (`class: "collision"` with 6 of 8 header symbols destroyed beyond CR 4/8, and `class: "receiver-busy"` while locked onto `Bob`), and round 1 verifies clean RX/TX recovery to `Bob`.
6. **Remote admin flow (`remote_admin`):**
   `console.cli` (`login ZtcRelay wrongpw` -> no `login ok`; `login ZtcRelay ztcadmin` -> `login ok from <prefix>`; `req_status ZtcRelay` -> `status from <prefix>, 60 bytes`; `cmd ZtcRelay get name` -> `cli_replies: [{"from": ..., "text": "> ZtcRelay"}]`) verifies repeater authentication, status telemetry, and remote CLI in both directions over USB companion framing.

### ESP32-S3 (`heltec_wifi_lora32_v3`) QEMU spike

* **Build & merge:** Built locally in an isolated workspace against `seed-c2644ba966cf` (Zephyr `add26c03d`) using `west build -b heltec_wifi_lora32_v3/esp32s3/procpu zephcore --pristine --sysbuild -- -DEXTRA_CONF_FILE="boards/common/repeater.conf;boards/common/zephtacore.conf"` and merged via `esptool --chip esp32s3 merge-bin --flash-mode dio --flash-freq 40m --flash-size 8MB` (`mcuboot` @ `0x00000`, `zephcore.signed.bin` @ `0x10000`), producing `0xfac0c` B (`1.0 MiB`).
* **Bundled emulator & exact blocker:** MeshBench 0.5.0 bundles `qemu-system-xtensa` (`v9.2.2-meshbench-sx1262-16`) and `Board.HELTEC_V3` (`Heltec_v3`, UART0 console), backed by `libvirtualsx1262`. However, `firmware.import` refuses ZephCore's merged ESP32-S3 binary before launching QEMU:
  `firmware.import: heltec-v3-repeater-merged.bin has no partition table at 0x8000, so it is the application on its own rather than a whole flash image: it starts at 0x10000 and a board starts from the bootloader.`
  Zephyr `--sysbuild` places MCUboot directly at `0x00000` with fixed devicetree partitions and leaves `0x8000` empty, rather than emitting an ESP-IDF partition table there. Unblocking requires either MeshBench `firmware.import` support for MCUboot/devicetree Zephyr `-merged.bin` images or invoking bundled `qemu-system-xtensa` directly outside `firmware.import`.

### Local verification ledger (before opening PR on `dev`)

* **Candidate RAK4631 images tested locally:** `repeater.uf2` SHA-256 `5f5fd73e423cda07acb9ec2c17c8f4484f034c9e04a40015193e9453b0201cd9`; `companion.uf2` SHA-256 `b0ae1de7f2aa2f1272aad84b9d3f778b34e7db1b78bb061ebd7a78bacf3a0d57`.
* **Observed reference deltas (`task-436`, `report.py`):** `candidate` vs `stable` `-1660 ms` delivery latency / `+48128 B` UF2; `candidate` vs `upstream` `+120 ms` / `+128000 B`.
* **New MeshBench cases (`task-693`, all final `test_relay.py` code):** `persistence` (`2404 ms`, 1 Relay TX), `collision_recovery` (`2444 ms`, 2 Alice TX / 1 Relay TX), `remote_admin` (8 Relay TX) -> `3 passed` (`347.64s`).
* **Extended 10-round soak (`task-627`, `ZTC_SOAK=true`):** `test_relay[soak]` -> `1 passed` (`424.16s`).
* **HIL & host checks:** `test_hil.py` -> `2 skipped in 0.01s` (physical hardware runs pending); `board_manifest.py check` (`47 manifests, 0 errors`), `tests/harness_tests` (`3 OK`), `tests/web/*.test.*` (`133 pass`), `actionlint` OK. *(Note: `python3 tests/run.py run --sanitize` crashes on macOS Apple Silicon inside `zephcore_unit --list` with `SIGABRT`; `--sanitize` runs on Ubuntu CI.)*

### BBS multi-node and ESP32-S3 MCUboot suites (`test_bbs.py`, `test_esp32s3_mcuboot.py`)

`tests/meshbench/test_bbs.py` extends the Renode (`RAK4631`) suite to cover BBS lifecycle, storage isolation, and multi-node LoRa sync without wearing hardware flash:

* `bbs_lifecycle_isolation`: `cfg=0 state=off` default, `mc.bbs.enable on`, post persistence across CLI `reboot`, `mc.bbs.repair`, `mc.bbs.reset confirm`, and continued packet forwarding.
* `bbs_sync_pair`: 2-node bidirectional shared-board sync (`NodeA <-> NodeB`) over virtual SX1262 (`869.618,500,7,5` on firmware and engine), converging in the first round. Every sync case sets `mc.bbs.sync.interval 15`, the shortest, and its limits are counted in those windows. With the radio and limits changed by hand it also passed once on 2026-12-19 at Portugal 868 (SF7/62.5 kHz CR 4/6) and once at EU/UK (Narrow) (SF8 CR 4/8), with no sync frame lost: a round that brings one post took 15 to 18 minutes and 34 to 41 minutes, spaced by the 0.1 % budget.
* `bbs_sync_reset_rejoin`: post-reset `mc.bbs.sync.board.join` recovery and 3rd post convergence without ID collisions (R06; requires multi-sweep sim time `> 512 s`, verified on real hardware `V4.3 <-> M1`).
* `bbs_sync_chain_3nodes`: 3-node chain (`NodeA - NodeB - NodeC`) with `A-C` blocked (`loss_db=200`), pause/resume on `NodeC`, transitive convergence, and withdrawal by the author. The author is a USB companion (`Alice`, in range of `NodeA` only, requires `ZTC_COMPANION`) that posts with `/post` and withdraws with `/del` in a direct message, as a user does: the sysop's `mc.bbs.del` only hides a shared post on one BBS (ztc ADR 0041). Passed once on 2026-12-19: all three nodes converged in the second window of each link and the withdrawal took one round per hop, with no sync frame lost.
* `bbs_sync_route_recovery`: diamond failover when `Relay1` stops repeating and `Relay2` starts (`set repeat`). `link.pin` on a running simulation rebuilds the engine and stops all firmware, so it only sets links before the start.
* `bbs_sync_peer_revoke`: revoking `NodeC` from `NodeB` stops further sync propagation to `NodeC` while `NodeA -> NodeB` continues. In a 2026-12-19 run, before Route waited, NodeC's answer to NodeB's discovery collided at NodeB with NodeA's forward of that flood; the round was lost and the next window delivered. Not repeated with the wait.
* `bbs_sync_window_32`: publishing 34 posts saturates and syncs the 32-post shared window cleanly (`error=-`).
* `bbs_sync_mesh_4bbs`: 4-node ring (`NodeA - NodeB - NodeC - NodeD - NodeA`, diagonals blocked at `loss_db=200`) converges across multiple `SYNC_LINKS`.
* `bbs_private_no_public_leak`: `mc.bbs.access private` emits no `Public` channel traffic on post.
* `bbs_companion_dm` (requires `ZTC_COMPANION`): companion discovery of a BBS repeater.
* `test_bbs_lite_rotation` (requires `ZTC_BBS_LITE_UF2`): `160 KiB` `bbs_lite` lifecycle (`lite /bbs`, `mount-failed` on blank flash, `sync` excluded, `140 -> 134` rotation at the `8,192 B` file budget, `reboot` persistence, and `mc.bbs.repair checked=134 err=0`).

> **Renode nRF52840 RTC overflow:** the bundled `NRF52840_RTC` model has no OVRFLW event, which Zephyr's RTC1 system timer counts to extend its 24-bit counter, so after the first wrap (`2^24 / 32,768 Hz = 512 s` of uptime) a node's uptime jumps by about `2^32` RTC cycles and its timers and console stop. [The wrapper](../../tests/meshbench/renode) gives ZephtaCore nodes the model in [`ZtcNRF52840_RTC.cs`](../../tests/meshbench/ZtcNRF52840_RTC.cs), which adds the event, its interrupt and `TASKS_TRIGOVRFLW`; official MeshCore nodes keep the bundled model and its limit. Evidence and the patch: [upstream report draft](upstream-reports/renode-nrf52840-rtc-overflow.md).

Build the BBS-enabled RAK4631 repeater UF2 in a seeded workspace and run:

```bash
west build -b rak4631 zephcore --pristine -d build-rak4631-bbs -- \
  -DEXTRA_CONF_FILE="boards/common/repeater.conf;boards/common/zephtacore.conf" \
  -DCONFIG_ROM_END_OFFSET=0x28000 \
  -DCONFIG_ZEPHCORE_REPEATER_BBS=y \
  -DCONFIG_FILE_SYSTEM_MKFS=y \
  -DEXTRA_DTC_OVERLAY_FILE="boards/common/bbs_lite.overlay"

export ZTC_BBS_UF2="$PWD/build-rak4631-bbs/zephyr/zephyr.uf2"
python -m pytest -v tests/meshbench/test_bbs.py -k "bbs_lifecycle_isolation or bbs_sync_pair or bbs_private_no_public_leak or bbs_companion_dm"
```

`tests/meshbench/test_esp32s3_mcuboot.py` invokes MeshBench's bundled `qemu-system-xtensa` directly against a 16 MiB Heltec V4.3 `--sysbuild` flash image (`ZTC_ESP32S3_BUILD`) using `-serial null` and deterministic `SLOT1_END - 16` trailer polling (`1 passed in 1.46s`) to verify that MCUboot `OVERWRITE_ONLY_FAST` (`slot1 -> slot0`) leaves `bbs_data` (`[0x310000, 0x7C0000)`), `NVS`, and `LittleFS` byte-identical:

```bash
export ZTC_ESP32S3_BUILD="$PWD/build-v43-rep"
python -m pytest -v tests/meshbench/test_esp32s3_mcuboot.py
```

**Hardware still required:** real WiFi HTTP OTA (`wifi_ota.c`), BLE OTA, real USB/UF2/DFU/GDFU bootloaders, QSPI NOR power-loss recovery (`mc.bbs.repair`/`reset`), and real RF sensitivity/PA/current measurements.

### Further phases

* [Roadmap, decisions and pending work](MESHBENCH_ROADMAP.md).
* [`native_sim` + `virtual-sx1262` integration spec](NATIVE_SIM_VIRTUAL_RADIO.md) (ABI 1.7–1.9 `VsxState`/`VsxCounters`, TCP `0x01..0x0C`, `linux_native_setup.c` `--rt` clock constraint).
* [Official Meshtastic firmware in MeshBench](MESHTASTIC_OFFICIAL_SIM.md) (`tests/meshbench/test_meshtastic_official.py`, opt-in).
* [Hardware-in-the-loop (HIL) bench guide](HIL_BENCH.md) (`tests/meshbench/test_hil.py`, opt-in; **not yet executed on physical hardware**).

The phase 0 scripts used wall-clock observation windows and checked recorded events after the runs.
Phase 1 above supersedes that procedure. Persistence, BLE, real RF and other boards remain untested by this suite.

### Companion confirmations and first contact

In [run 50926560095](https://github.com/xejarque/ZephtaCore/actions/runs/50926560095),
Alice's USB log for relayed_interop contained RESP_CODE_SENT for 7146869b
(5012 ms estimate), then PUSH_CODE_SEND_CONFIRMED for 7146869b (5072 ms).
MeshBench had already reported an app timeout. The firmware interoperability
check requires the destination text and a matching confirmation. When the app
times out, a later matching USB confirmation is reported as **late (app timeout)**
with both firmware times in messages.json. This still represents a missed
deadline for the app. A raw radio RX or contact update alone cannot confirm delivery.

In the same run MtB logged "Heard new node" on ping. It sent pong and a
NodeInfo request, which the relay forwarded in reverse order. MtA processed
the request and sent a NodeInfo response. The engine reported pong RX at
60323 ms, but MtA never logged radio RX for that packet (0x5adba19e).
The relay test now requires the two official nodes to complete that discovery
exchange before sending pong. This isolates bidirectional text delivery from
concurrent discovery. The trace does not establish why the emulated radio
missed the packet.

### Companion Bluetooth and the settings region

`test_companion_ble` (`test_zcommands.py`) boots the companion twice: on an erased flash and with 16 KB of foreign bytes at
0xD0000, as when it replaces another firmware without a clean install. `renode` logs every write to RADIO.FREQUENCY; the
case passes when the main loop runs and the three advertising channels were used. It shows that the controller
advertises, not that a phone can connect. The published 1.19.1-ztc.2 fails `foreign_settings` with no channel used
(2026-12-23, macOS).

### USB CLI startup and session boundaries

In [run 51097756807](https://github.com/xejarque/ZephtaCore/actions/runs/51097756807)
the companion echoed zc.info without replying. Local Renode CPU hooks on a
RAK4631 companion build showed usb_rx_work_fn and usb_link_update running
before zephcore_usb_companion_set_cli_line_cb. The first line had no handler.
The test uses the main loop's startup NodeInfo as its readiness event. It reads
the reboot acknowledgement as text, observes a new boot and NodeInfo, then
opens the binary session with CMD_RUN_CLI_COMMAND. A text session remains
text until disconnect or reboot (ZephyrCompanionUSB.cpp, usb_session_begin).

In round nine of the same dev run Alice sent two 116-byte adverts (390750
and 404910 engine ms). Her counters showed one flood and one direct TX.
Soak requires one flood per round, identifies its unique forwarded message
and checks delivery to Bob. The report uses that packet ID. Background
traffic remains enabled and a lost flood still fails the test.

The same run's bbs_sync_chain_3nodes deletion had USB ACK 316f9ff5 at
1079 ms against an 876 ms estimate. The chain test records such confirmations
in late-acks.json and still verifies post counts on all three nodes.

[Run 51137925331](https://github.com/xejarque/ZephtaCore/actions/runs/51137925331)
showed the reciprocal path TX from Alice at 54010 ms colliding with Bob's pong
at 54110 ms. The ACK embedded in the path return precedes completion of route
discovery (BaseChatMesh::onPeerPathRecv). Both interop cases require a new
PUSH_CODE_PATH_UPDATED (129) on Bob before the return message. For channel
echo the two 37-byte test texts are matched by TX packet ID to Relay RX.
Bob also sent an 88-byte NodeInfo in that window (packets 6 and 7).

[Run 51176026399](https://github.com/xejarque/ZephtaCore/actions/runs/51176026399)
lost the ping when MtB rebroadcast the repeater's startup NodeInfo (radio ID
0x7f775a7c). MtB keyed at 36750 ms and the ping ended at 36753 ms.
The isolated Meshtastic relay scenario configures and reboots the clients after
the repeater's startup NodeInfo finishes, with both 95 dB links fixed from boot. The clients retain their default
roles. Re-pinning links during the run reset the engine clock and trace in run 51251469154. Setting CLIENT_MUTE
during provisioning did not persist across reboot in run 51212510162. The same run's collision recovery probe
overlapped Bob's 127-byte startup advert at 105910 ms. Start the two-sender
test after all three startup adverts finish. Both test rounds still run.

[Run 51286693828](https://github.com/xejarque/ZephtaCore/actions/runs/51286693828)
also recorded Bob's startup transmission overlapping Alice's test flood in
repeat, stable and upstream_sync. The same startup boundary applies to all
mixed Zephyr/official repeater scenarios. It does not serialize competing
forwarders or change their backoff.

### Targeted Actions runs

Run from the repository with GitHub CLI. Use the branch containing the workflow changes. Select one suite and optionally
list exact case IDs separated by commas. Leave cases blank to run the group.
For non-parametrized tests omit the test_ prefix. An unknown case or a case
belonging to another shard fails collection. A requested soak requires soak=true.

```sh
# Pick one command below.
ref=dev
gh workflow run tests.yml -R xejarque/ZephtaCore --ref "$ref" -f suite=relay -f cases=repeat,stable,upstream_sync
gh workflow run tests.yml -R xejarque/ZephtaCore --ref "$ref" -f suite=mt-official -f cases=relay
gh workflow run tests.yml -R xejarque/ZephtaCore --ref "$ref" -f suite=bbs-multi -f cases=bbs_sync_chain_3nodes
gh workflow run tests.yml -R xejarque/ZephtaCore --ref "$ref" -f suite=full -f soak=true
```

Groups are host, relay, mt-official, zcommands, bbs, bbs-multi, bbs-window
and esp32s3. Manual runs default to full for compatibility with the nightly
dispatch. The separate repeats option runs the selected relay inventory ten
times. PR and push triggers retain host coverage. Physical tests stay local.

Relay shards separate controls, references, policy, chains, routes, USB and
optional soak. Each official Meshtastic scenario and each BBS sync scenario
has its own job. Keep the four local BBS checks together. The matrix planner
collects pytest IDs before the shared build and limits concurrency to four
per matrix. Ten-attempt mode keeps one complete inventory per attempt.
Use Actions “Re-run failed jobs” to reuse the successful builds and rerun
only failed shards on that SHA. For a changed commit dispatch the affected
cases. Each shard uploads a separate result bundle.

List available IDs locally with `python -m pytest --collect-only -q tests/meshbench/test_relay.py`.
Use the name inside square brackets, e.g. `interop` selects only the direct
case. For an existing run, `gh run rerun RUN_ID -R xejarque/ZephtaCore --failed`
reuses the original commit. A fresh dispatch builds the selected ref again.

[Run 51319967753](https://github.com/xejarque/ZephtaCore/actions/runs/51319967753)
logged mutual NodeInfo before ping. Discovery is counted from region provisioning,
including messages received before the host reconnects. In dual_protocol Alice's
queued advert went on air at 88660 ms and overlapped MtB at 88920 ms. Start the
Meshtastic send when the shared relay receives Alice's frame, before requiring
delivery to Bob. Both protocols must still reach their destinations.
