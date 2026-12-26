# Updating repeaters over LoRa

> **Hardly run on real hardware.** A P1 has started it (26 Dec 2026); no update has gone over a radio yet. Everything else was tested on a PC and in emulators. Try it on a node on your desk, cable at
> hand, before any node that you cannot reach.

You run one program on your PC, with your companion radio attached. It fetches a small patch, tells your repeater as its admin
which one to take, and sends it, also through other people's stock repeaters. The repeater rebuilds the new firmware from the one it has, tries it for a day,
and goes back by itself if it does not relay.

    meshfw.py update HILL

What you need: a SenseCAP Solar P1 or a Heltec V4.3 ([others](#boards): own builds), a companion with any current MeshCore firmware (USB, WiFi or Bluetooth), a PC with Python
3.10 or newer, and once, for each repeater, a cable.

## 1. First time: with a cable

There are two firmwares, for the same boards:

| | Speaks | Releases | Branch |
|---|---|---|---|
| ZephCore | MeshCore | `1.19.1-2-ota` | `mesh-ota` |
| [ZephtaCore](https://github.com/xejarque/ZephtaCore), a fork of it in public beta | MeshCore and Meshtastic, repeating both | `1.19.1-ztc.3-ota` | `mesh-ota-zephtacore` |

One radio listens to one setting. So ZephtaCore repeats Meshtastic only if both networks use the same frequency, bandwidth and spreading factor.
MeshCore's EU/UK Narrow (869.618 MHz, 62.5 kHz, SF8) and Meshtastic's SFNarrow (the same with SF7) do not fit together. A node that ran ZephCore keeps its radio settings;
a new one starts with SF7 in both firmwares: check `get radio` before it goes on a roof.
Updates go over MeshCore in both. `meshfw.py` sees which one a repeater runs and stays with it; changing from one to the other takes the cable.

ZephtaCore's BBS is off by default, and its storage starts empty after the first install: on the V4.3 `mc.bbs.reset confirm`, then `mc.bbs.enable on`. On the P1 it gets one megabyte, the other one is for updates.
If it does not start there, the volume is still an old one of 2 MB, and only `erase` over the cable, which wipes the whole node, makes a new one.

Take the file for your board from the newest `-ota` [release](../../../releases) of the firmware you want.

| Chip | File | How |
|---|---|---|
| SenseCAP Solar P1 | `sensecap_solar-...repeater-ota.uf2` | Double-press reset, copy it to the USB drive. Without buttons, over USB: `uvx adafruit-nrfutil dfu serial --package FILE.zip -p PORT -b 115200 --singlebank --touch 1200`. Or send the `.zip` with a Bluetooth DFU app |
| Heltec V4.3 | `heltec_wifi_lora32_v43-...-ota-merged.bin` | `python3 -m esptool write-flash 0x0 FILE`, or a web flasher at address 0. **Do not erase first** |

**From stock MeshCore everything is wiped:** name, password, settings and the identity. ZephCore stores them in another way, in the same place. So note them first, over USB: `get prv.key` (keep it
secret), `get name`, `get radio`, `get lat`, `get lon`, `get tx`. Afterwards, also over USB: the same with `set`, then `password NEW` and `reboot`. With the old key it is the same repeater for everybody.

From ZephCore, name, identity, settings and regions stay. On the P1, whatever a companion firmware kept in the external flash is lost. The V4.3 needs this file even if its firmware is up to date: it holds another bootloader, one that can
go back. WiFi updates cannot replace that.

The same file also rescues a node that does not start, whatever it was doing. If a V4.3 then still shows an older update on trial, restart it once.

Then ask the repeater, in the app: `ver` ends in `-ota`, and `fw` answers `idle: running 1.19.1`.

**Desk test.** Do one update and one `fw back` before the node goes on a roof. If there is no newer release yet, publish one
([Releases](#releases): *Run workflow* makes a 1.19.1-1). Without another repeater in range the node waits a day before it installs, so at the desk:

    meshfw.py update --no-install HILL
    meshfw.py cmd HILL fw install 1.19.1-1 force
    meshfw.py cmd HILL fw back

## 2. The program

Take `meshfw.py` from the same release. With [uv](https://docs.astral.sh/uv/): `uv run meshfw.py ...`. Without:

    pip install pyserial bleak
    python3 meshfw.py list

It finds a companion on USB by itself. Else: `-c COM5`, `-c 192.168.1.20:5000`, `-c ble` (pair the companion in the Bluetooth settings of your system first). Close the phone app first, a companion talks to one program
at a time. Messages that arrive meanwhile are printed, because the app will not see them any more.

| | |
|---|---|
| `meshfw.py list` | Repeaters that your companion knows, and the way to them |
| `meshfw.py status HILL ROOF` | What they are doing |
| `meshfw.py update HILL ROOF` | Downloads and sends the newest release of the firmware that they run. `update HILL 1.19.2`: this one |
| `meshfw.py cmd HILL fw back` | Any repeater command |

It asks for the admin password if needed. **Being admin is all it takes**, and all that protects the node: the order names the one package that
the repeater may take, by its fingerprint (128 bits of SHA-256), and it ignores everything else, whoever sends it. So whoever has the admin password can replace the
firmware. The default is `password`; change it. `set fw.lock usb` refuses every update that is not ordered over the cable.

**Leave it running until it says that a repeater has everything.** Stopping does no harm: the pieces stay on the node, and the same command goes on.

### How long

| Patch from 1.19.0 to 1.19.1 | Size | Air time | At 5 % duty | through 1 repeater | through 2 |
|---|---|---|---|---|---|
| P1 and other nRF52 | 7 to 8 KB | 1 min | 20 min | 40 min | 1 h |
| Heltec V4.3 | 19 KB | 2.3 min | 45 min | 1.5 h | 2.3 h |

(SF8, 62.5 kHz, computed without losses. A busy channel takes longer.)

`--duty 10` makes it twice as fast. It is the share of any hour that all senders on the way may use together. The law counts everything that a
node sends: 10 % on 869.4 to 869.65 MHz in the EU.

Every repeater on the way sends the patch once more, ahead of its other traffic, and its owner is not asked. So ask before you use somebody
else's for anything large. At most 4 repeaters; more than 20 KB only with `--force`.

### Several repeaters

Name them all in one command. Those with the same board and version listen to each other's transfer, so ten cost little more than one. They install one after the other, so that the network does not lose two neighbours at once. With a trial of a day
each, a network where everybody hears seven others is done after a week or so (simulated, 100 nodes).

## 3. What the repeater does

`fw` says it, in the app or with `status`:

| Answer starts with | |
|---|---|
| `asking`, `getting` | Looking for a sender, then `31/55 pieces` |
| `building` | Rebuilds the firmware and compares it with the checksum in the order: 2 to 3 minutes on ESP32 (estimated). It goes on relaying |
| `ready` | Something is in the way, such as a low battery or a neighbour in a trial. It tries again every 30 to 40 minutes |
| `installing` | Up to 6 minutes of tests with the old firmware, then offline: about 30 s (P1) to a minute (V4.3), both estimated |
| `trial` | Runs the new release and collects proof. `missing` is what it waits for |
| `holding` | Kept. It serves the patch to others |

**The trial** lasts at least 24 hours. The repeater has to hear a packet, get an answer from a neighbour, get a trace through a neighbour back, and
see another repeater pass on something that this one had forwarded. Without all four after 72 hours it goes back.

It also goes back when the new firmware crashes: on nRF52 at the third start without a verdict, on all others **at the first restart**, also after a
loss of power. With a weak battery, install by day. What does not end by itself: a firmware that hangs so hard that it neither runs nor restarts.

| Command | |
|---|---|
| `fw back` | Previous release: ends a trial, or undoes a finished update. Works until the next patch is being built. If the older release cannot read the settings of the newer one, it says so, and `fw back force` returns to the settings from before the update; in a trial that happens without asking |
| `fw keep 1.19.2` | Ends the trial, if you know better |
| `fw drop` | Forget the download, or an installation that has not begun |
| `fw pause` | Hold everything for a day |

During a trial, `reboot` and radio changes want `force` at the end. A new `fw update` replaces an older one while it downloads; during a trial it is
refused until `fw keep` or `fw back`. All commands: [CLI_commands.md](CLI_commands.md).

## 4. When it says no

| | |
|---|---|
| `there is no patch from the build it runs` | Patches fit one exact build. This node runs another one, such as your own build ([own builds](#own-builds)) or it is so old that not even a release in between has a patch for it (each has patches from the three before it; the program looks for the steps by itself). Then the cable |
| `Wrong admin password, or out of reach` | A repeater does not answer a wrong password, so the program cannot tell |
| `had another fingerprint than the one ordered` | Somebody else sends a package for this board and version. The node goes on looking for yours |
| `fw.lock is usb` | The owner allowed updates over the cable only |
| `the external flash does not answer` | P1: the chip that holds the second firmware is gone or did not wake up. The node works on; restart it, then see |
| `does not fit` | The new release is too large for this node: cable |
| `no offer yet` | The node does not hear you. Is the program running? Is the path right in both directions? |
| `a neighbour is installing or in a trial` | It waits by itself |
| `the battery is low` | It waits for sun; `fw install 1.19.2 lowbat` insists |
| `nobody repeated our floods yet` | It wants to see that it relays now, before it changes anything. It waits, 24 hours at most |
| `loader or bootloader here cannot take an update` | Do step 1 again. If it stays on an nRF52840, its bootloader checks the application, and this node cannot take updates |
| `failed its health check here` | This release did not relay on this node. Find out why before you force it |
| `last install went back: ...` | The new release crashed or lost power during its trial |

## Boards

**Releases have two boards: SenseCAP Solar P1 and Heltec V4.3.** Neither has been tried on real hardware yet. The others below build, and
their update logic passed on a PC: [own builds](#own-builds). One joins the releases when somebody has done an update and a `fw back` with it.

| Chip | Boards |
|---|---|
| nRF52840 | all of ZephCore's |
| ESP32-S3 | Heltec V3, V4, V4 R8, V4.3, Wireless Tracker, Tracker V2, LilyGo T3-S3, XIAO ESP32S3, Meshnology W12, Station G2, ThinkNode M9 |
| ESP32-C3, C6, S31 | XIAO ESP32C3, XIAO ESP32C6, LilyGo T-Lora C6, S31 CoreBoard |
| ESP32 | T-Beam (SX1262), TTGO LoRa32 |
| nRF54L, MG24 | XIAO nRF54L15, ME25LS02, LR2021 EVK (nRF54L15, and LM20A), XIAO MG24 |

* **Not possible: Wio-E5 mini (STM32WL).** The update code needs about 35 KB of flash and 30 KB of RAM; this chip has 33 KB and 4 KB left, and no
  room for a second firmware. It relays updates for others as any repeater does.
* **nRF52840 has 1 MB for two firmwares**, and ZephCore grew by 19 KB from 1.17.6 to 1.19.1. With `meshfw.conf` both are in there, and after another
  12 to 16 KB patches no longer fit on the fullest boards. With `meshfw_ext.conf` the second one is in an external flash of 2 MB, as on the P1, which leaves room for
  a firmware twice as large. Boards that have such a chip on QSPI: P1, ThinkNode M1 and M6, MeshTracker X1, Wio Tracker L1, T-Echo, T-Impulse Plus, XIAO nRF52840.
* **The choice is made at the first install**: the loader and the layout cannot change over the air.
* With `meshfw.conf` the display code is left out, to have room for patches.
* On ESP32, `start ota` over WiFi works as before. It has no trial.

**Back to stock firmware:** install the stock file by cable (ESP32: the `-merged.bin`). The node can then not be updated over LoRa any more.

## Own builds

    west build -b sensecap_solar zephcore --pristine -- -DEXTRA_CONF_FILE="boards/common/repeater.conf;boards/common/meshfw_ext.conf"  # nRF52840 with external flash; without: meshfw.conf
    west build -b heltec_wifi_lora32_v43/esp32s3/procpu zephcore --pristine --sysbuild -- \
      -DEXTRA_CONF_FILE="boards/common/repeater.conf;boards/common/meshfw_mcuboot.conf"                                          # all others

The first install is `build/zephyr/zephcore-seed.uf2` on nRF52840, `west flash` on the others. **Keep the build**: patches are made from
`build/zephyr/zephyr.elf` (nRF52840) or `build/zephcore/zephyr/zephyr.signed.bin`.

    zephcore/tools/meshfw/release.py OLD NEW --out patches
    zephcore/tools/meshfw/meshfw.py update HILL --package patches

A repeater on USB can take a patch by cable and then serve it to its neighbours: `meshfw.py load FILE -c PORT`. Its reply has the command for them.

## Releases

`.github/workflows/meshfw-release.yml` looks once a day for a new release of ZephCore and of ZephtaCore. It merges it into the branch of that firmware, runs the tests, builds the P1 and the V4.3 (`RELEASED` in `zephcore/scripts/meshfw_release.py`),
makes patches from the last three releases and publishes `<version>-ota`.
What we change on `mesh-ota` comes to `mesh-ota-zephtacore` by a merge by hand. If the merge conflicts or a test fails, it publishes nothing and
the run is red. A board that does not build is left out, and the release says so.

**When ZephCore changes its settings:** the release notes say if the code that reads or writes them changed. If an older release would misread what the
new one writes, raise the default of `ZEPHCORE_MESHFW_SETTINGS` in `zephcore/Kconfig` by one. Then `fw back` returns to the settings from before the update.

*Run workflow* publishes also without news from ZephCore, as 1.19.2-1, 1.19.2-2 and so on (1.19.2-ztc.1.1 for ZephtaCore; choose the firmware there): for a fix of this fork, or to have something to try an
update with. **Never delete an `-ota` release that nodes run**: its builds are what patches are made from.

To switch it on in a fork: make the branch with this workflow the default branch (Settings, General), and enable workflows on the Actions tab. The
first release comes from *Run workflow*. Releases are marked as pre-releases, and the program asks before it installs one, until somebody has
tried them on real boards: then set `prerelease: "false"` in the workflow. GitHub switches scheduled workflows off after 60 days without
activity in the repository.

Decisions and limits: [ADR 0022](adr/0022-firmware-over-lora.md). Frames: [PROTOCOL.md](../zephcore/lib/meshfw/PROTOCOL.md).
