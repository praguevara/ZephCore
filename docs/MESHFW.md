# Updating repeaters over LoRa

> **Not yet run on real hardware or on a radio.** Everything here was tested on a PC and in emulators. Try it on a node on your desk, cable at
> hand, before any node that you cannot reach.

You run one program on your PC, with your companion radio attached. It fetches a small patch, signs it with your companion's key and sends it
to your repeater, also through other people's stock repeaters. The repeater rebuilds the new firmware from the one it has, tries it for a day,
and goes back by itself if it does not relay.

    meshfw.py update HILL

What you need: a repeater from [the list](#boards), a companion with any current MeshCore firmware (USB, WiFi or Bluetooth), a PC with Python
3.10 or newer, and once, for each repeater, a cable.

## 1. First time: with a cable

Take the file for your board from the newest `-ota` [release](../../../releases) of this repository.

| Chip | File | How |
|---|---|---|
| nRF52840 | `...-ota.uf2` | Double-press reset, copy it to the USB drive. Or send the `.zip` with a DFU app |
| ESP32, all kinds | `...-ota-merged.bin` | `python3 -m esptool write-flash 0x0 FILE`, or a web flasher at address 0. **Do not erase first** |
| nRF54L, MG24 | `...-ota.hex` | With the debug probe that you use today. **Do not erase the chip** |

Name, identity, settings and regions stay. An ESP32 needs this file even if its firmware is up to date: it holds another bootloader, one that can
go back. WiFi updates cannot replace that.

The same file also rescues a node that does not start, whatever it was doing. If an ESP32 then still shows an older update on trial, restart it once.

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
| `meshfw.py update HILL ROOF` | Newest release. `update HILL 1.19.2`: this one |
| `meshfw.py cmd HILL fw back` | Any repeater command |

It asks for the admin password if needed. The first time it also asks whether the repeater may take updates signed by your companion; that
sets `fw.key1` on the node. So updates come from you, whatever a download site does later: a repeater installs nothing that you did not sign.

**Leave it running until it says that a repeater has everything.** Stopping does no harm: the pieces stay on the node, and the same command goes on.

### How long

| Patch from 1.19.0 to 1.19.1 | Size | Air time | At 5 % duty | through 1 repeater | through 2 |
|---|---|---|---|---|---|
| nRF52, nRF54L, MG24 | 7 to 8 KB | 1 min | 20 min | 40 min | 1 h |
| Original ESP32, C3, C6 | 10 to 12 KB | 1.5 min | 30 min | 1 h | 1.5 h |
| ESP32-S3 | 19 KB | 2.3 min | 45 min | 1.5 h | 2.3 h |

(SF8, 62.5 kHz, computed without losses. A busy channel takes longer.)

`--duty 10` makes it twice as fast. It is the share of any hour that all senders on the way may use together. The law counts everything that a
node sends: 10 % on 869.4 to 869.65 MHz in the EU.

Every repeater on the way sends the patch once more, ahead of its other traffic, and its owner is not asked. So ask before you use somebody
else's for anything large. At most 4 repeaters; more than 20 KB only with `--force`.

### Several repeaters

Name them all in one command. Those with the same board and version listen to each other's transfer, so ten cost little more than one, and each one
that has the patch can pass it on. They install one after the other, so that the network does not lose two neighbours at once. With a trial of a day
each, a network where everybody hears seven others is done after a week or so (simulated, 100 nodes).

## 3. What the repeater does

`fw` says it, in the app or with `status`:

| Answer starts with | |
|---|---|
| `asking`, `getting` | Looking for a sender, then `31/55 pieces` |
| `building` | Rebuilds the firmware and compares it with the signed checksum: 2 to 3 minutes on ESP32 (estimated). It goes on relaying |
| `ready` | Something is in the way, such as a low battery or a neighbour in a trial. It tries again every 30 to 40 minutes |
| `installing` | Up to 6 minutes of tests with the old firmware, then offline: 20 s (nRF52) to a minute (ESP32, estimated) |
| `trial` | Runs the new release and collects proof. `missing` is what it waits for |
| `holding` | Kept. It serves the patch to others |

**The trial** lasts at least 24 hours. The repeater has to hear a packet, get an answer from a neighbour, get a trace through a neighbour back, and
see another repeater pass on something that this one had forwarded. Without all four after 72 hours it goes back.

It also goes back when the new firmware crashes: on nRF52 at the third start without a verdict, on all others **at the first restart**, also after a
loss of power. With a weak battery, install by day. What does not end by itself: a firmware that hangs so hard that it neither runs nor restarts.

| Command | |
|---|---|
| `fw back` | Previous release: ends a trial, or undoes a finished update. Works until the next patch is being built |
| `fw keep 1.19.2` | Ends the trial, if you know better |
| `fw drop` | Forget the download, or an installation that has not begun |
| `fw pause` | Hold everything for a day |

During a trial, `reboot` and radio changes want `force` at the end. A new `fw update` replaces an older one while it downloads; during a trial it is
refused until `fw keep` or `fw back`. All commands: [CLI_commands.md](CLI_commands.md).

## 4. When it says no

| | |
|---|---|
| `patch ... does not exist for the exact build it runs` | Patches fit one exact build. This node runs another one, such as your own build ([own builds](#own-builds)) or one more than three releases old: then go in steps, `update HILL <older version>` |
| `Wrong admin password, or out of reach` | A repeater does not answer a wrong password, so the program cannot tell |
| `signer unknown` | The node does not know the key of your companion: `meshfw.py update` offers to set it |
| `takes updates from two other keys only` | Two other keys are set. The message says how to replace one |
| `does not fit` | The new release is too large for this node: cable |
| `no offer yet` | The node does not hear you. Is the program running? Is the path right in both directions? |
| `a neighbour is installing or in a trial` | It waits by itself |
| `the battery is low` | It waits for sun; `fw install 1.19.2 lowbat` insists |
| `nobody repeated our floods yet` | It wants to see that it relays now, before it changes anything. It waits, 24 hours at most |
| `loader or bootloader here cannot take an update` | Do step 1 again. If it stays on an nRF52840, its bootloader checks the application, and this node cannot take updates |
| `failed its health check here` | This release did not relay on this node. Find out why before you force it |
| `last install went back: ...` | The new release crashed or lost power during its trial |

## Boards

All of these build, and their update logic passed on a PC. **None has been tried on a real board yet.**

| Chip | Boards |
|---|---|
| nRF52840 | all of ZephCore's (ProMicro LR2021 ¹) |
| ESP32-S3 | Heltec V3, V4, V4 R8, V4.3, Wireless Tracker, Tracker V2, LilyGo T3-S3, XIAO ESP32S3, Meshnology W12, Station G2, ThinkNode M9 ¹ |
| ESP32-C3, C6, S31 | XIAO ESP32C3, XIAO ESP32C6, LilyGo T-Lora C6, S31 CoreBoard ¹ |
| ESP32 | T-Beam (SX1262), TTGO LoRa32 ¹ |
| nRF54L, MG24 | XIAO nRF54L15, ME25LS02, LR2021 EVK (nRF54L15, and LM20A ¹), XIAO MG24 |

¹ Not in the releases, as in ZephCore itself: [own builds](#own-builds) only.

* **Not possible: Wio-E5 mini (STM32WL).** The update code needs about 35 KB of flash and 30 KB of RAM; this chip has 33 KB and 4 KB left, and no
  room for a second firmware. It relays updates for others as any repeater does.
* ThinkNode M1, MeshTracker X1 and Wio Tracker L1 are the fullest: a release that grows by more than 4 to 6 KB needs a cable there.
* nRF52840 builds leave the display code out, to have room for patches. Build with `-DCONFIG_ZEPHCORE_UI_DISPLAY=y` to keep it.
* On ESP32, `start ota` over WiFi works as before. It has no trial.

**Back to stock firmware:** install the stock file by cable (ESP32: the `-merged.bin`). The node can then not be updated over LoRa any more.

## Own builds

    west build -b sensecap_solar zephcore --pristine -- -DEXTRA_CONF_FILE="boards/common/repeater.conf;boards/common/meshfw.conf"      # nRF52840
    west build -b heltec_wifi_lora32_v43/esp32s3/procpu zephcore --pristine --sysbuild -- \
      -DEXTRA_CONF_FILE="boards/common/repeater.conf;boards/common/meshfw_mcuboot.conf"                                          # all others

The first install is `build/zephyr/zephcore-seed.uf2` on nRF52840, `west flash` on the others. **Keep the build**: patches are made from
`build/zephyr/zephyr.elf` (nRF52840) or `build/zephcore/zephyr/zephyr.signed.bin`.

    zephcore/tools/meshfw/release.py OLD NEW --out patches
    zephcore/tools/meshfw/meshfw.py update HILL --package patches

A repeater on USB can take a patch by cable and then serve it to its neighbours: `meshfw.py sign FILE`, then `meshfw.py load FILE -c PORT`.

## Releases

`.github/workflows/meshfw-release.yml` looks once a day for a new ZephCore release. It merges it, runs the tests, builds every published repeater,
makes patches from the last three releases and publishes `<version>-ota`. If the merge conflicts or a test fails, it publishes nothing and
the run is red. A board that does not build is left out, and the release says so.

*Run workflow* publishes also without news from ZephCore, as 1.19.2-1, 1.19.2-2 and so on: for a fix of this fork, or to have something to try an
update with. **Never delete an `-ota` release that nodes run**: its builds are what patches are made from.

To switch it on in a fork: make the branch with this workflow the default branch (Settings, General), and enable workflows on the Actions tab. The
first release comes from *Run workflow*. Releases are marked as pre-releases, and the program asks before it installs one, until somebody has
tried them on real boards: then set `prerelease: "false"` in the workflow. GitHub switches scheduled workflows off after 60 days without
activity in the repository.

Decisions and limits: [ADR 0022](adr/0022-firmware-over-lora.md). Frames: [PROTOCOL.md](../zephcore/lib/meshfw/PROTOCOL.md).
