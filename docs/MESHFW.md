# Updating a repeater over LoRa

For the owner of nRF52840 and ESP32-S3 repeaters (Heltec V4.3 and others, [see below](#esp32-s3)). Decisions and limits: [ADR 0022](adr/0022-firmware-over-lora.md); all commands:
[CLI_commands.md](CLI_commands.md#firmware-over-lora-zephcore-only-nrf52840-repeaters-built-with-boardscommonmeshfwconf-esp32-s3-with-meshfw_mcubootconf).

> **Not yet run on hardware or on a radio.** Everything below was tested on a PC and in an emulator. Try it on a node on your
> desk, cable at hand, before any node you cannot reach.

In short: you make a signed patch for exactly the build your node runs, put it into a *holder*, and tell the node `fw update`. It
fetches the patch, rebuilds the new release and installs it. A new release has to prove for 24 hours that it still relays; if it
does not, the node returns to the old one. Nothing is installed that you did not order and sign.

## 1. Enrol a node: once, with a cable

    west build -b sensecap_solar zephcore --pristine -- \
      -DEXTRA_CONF_FILE="boards/common/repeater.conf;boards/common/meshfw.conf" \
      -DCONFIG_ZEPHCORE_MESHFW_KEY1='"<your public key>"' -DCONFIG_ZEPHCORE_MESHFW_KEY2='"<your second key>"'

The key can also be set later, over the mesh as admin: `set fw.key1 <64 hex digits>`. Any Ed25519 public key will do, so also that
of your companion. Keep a second key in a safe place and put it into `key2`.

**Display.** Image and package share one half of the flash. These builds leave the display code out, else boards with a display have
room for a patch of 3 to 4 KB, or for none. To keep it, build with `-DCONFIG_ZEPHCORE_UI_DISPLAY=y`; `release.py` says how many pages
a node then has.

Copy `build/zephyr/zephcore-seed.uf2` to the node's USB drive (or send `zephcore-seed.zip` with a DFU app). Name, identity, settings and
regions stay. **Keep `build/zephyr/zephyr.elf`**: later patches are made from it. Then check:

| Command | Good answer |
|---|---|
| `ver` | ends in `-ota`. With `+testkeys` anybody can sign for this node: desk only |
| `fw` | `idle: running 1.19.0`. `off: ... no loader here` or a refusal about the bootloader: this node cannot take updates |

### ESP32-S3

Builds for: Heltec V3, V4, V4.3, V4 R8, Wireless Tracker and Tracker V2, LilyGo T3-S3, XIAO ESP32S3, Meshnology W12, Station G2. Not yet:
ESP32-C3 and C6 (not tried), nRF54L and MG24 (no second slot), the original ESP32 (T-Beam).

These boards use MCUboot, so the build line and the files differ; all `fw` commands are the same.

    west build -b heltec_wifi_lora32_v43/esp32s3/procpu zephcore --pristine --sysbuild -- \
      -DEXTRA_CONF_FILE="boards/common/repeater.conf;boards/common/meshfw_mcuboot.conf" \
      -DCONFIG_ZEPHCORE_MESHFW_KEY1='"<your public key>"' -DCONFIG_ZEPHCORE_MESHFW_KEY2='"<your second key>"'
    python3 -m esptool --chip esp32s3 write-flash 0x0 build/mcuboot/zephyr/zephyr.bin \
      0x10000 build/zephcore/zephyr/zephyr.signed.bin

Use the cable for this first time, and write **both** files: the usual bootloader of these boards only overwrites and cannot go back. With
that one still in place `fw` says `the loader or bootloader here cannot take an update`. Name, identity, settings and regions stay; do not
use `erase-flash`.

- **Keep `build/zephcore/zephyr/zephyr.signed.bin`** instead of the `.elf`; `release.py` takes these files as OLD and NEW.
- Patches are larger. 1.19.0 to 1.19.1 is 52 KB on the V4.3 (8 KB on a P1), because much of the WiFi code changed: 2 hours at 5 % duty
  in direct range, 1 hour at 10 %. Through repeaters it needs `force`; WiFi (`start ota`) is the better way if you can get near.
- A trial has **one** start, not three: a crash, `reboot` or loss of power before the 24 hours are over brings the old release back.
  With a weak battery install by day.
- The node is offline for about a minute while MCUboot swaps the images (estimated, not measured).
- The display stays in the build; there is room for it.
- `start ota` over WiFi still works. It replaces a package that is waiting in the same place, and there is no trial.

### Before the roof

A good first step, before the node goes on a roof: one update and one `fw back` at the desk.

Without the watchdog option (the default) an image that hangs hard has no automatic way back. Install remotely only where somebody
can reach the node.

## 2. Make the package

    zephcore/tools/meshfw/release.py old/zephyr.elf new/zephyr.elf --out out --release

It writes a `.msg` file; sign that with your key (the command is in `release.py --help`) and run it again with `--pub` and `--sig`. The
result, a `.mfw` file, fits only nodes that run exactly the old build. The tool stops if the patch does not fit such a node: then this step
needs a cable or Bluetooth.

## 3. Choose the holder

**A. Another enrolled repeater in direct range.** Load the package over its USB port; this does not install it there:

    zephcore/tools/meshfw/usbload.py /dev/ttyACM0 zephcore-...-1.19.0-1.19.1.mfw

**B. Your companion and a PC, also through stock repeaters.** A normal way to update, and the usual one if you have no second enrolled
repeater within range. The companion needs no special firmware:

    zephcore/tools/meshfw/holder.py /dev/ttyACM0 zephcore-...-1.19.0-1.19.1.mfw       # or <address>:<port> for WiFi

Leave it running until the node says `ready`. The phone app cannot use the same companion meanwhile.

If your companion hears the node directly, no path is needed. Otherwise give the repeaters **from the node to you**, nearest to
the node first: `fw get 1.19.1 via a1b2,77c0`. These are the first 2 or 4 hex digits of their public keys; use 4, two repeaters can share
2. The path must work both ways.

**What it costs the repeaters on the path.** Each of them sends every packet again, and ahead of its other traffic; their owners are not
asked. Air time per repeater for a typical patch at SF8 / 62.5 kHz:

| Patch | Packets | Air time per sender | At 5 % duty, direct | through 1 repeater | through 2 |
|---|---|---|---|---|---|
| 3 KB | 23 | 23 s | 8 min | 16 min | 24 min |
| 8 KB | 55 | 56 s | 20 min | 40 min | 1 h |
| 10 KB | 72 | 74 s | 25 min | 50 min | 1.2 h |

(Computed, without losses; count on more on a busy channel. All repeaters on the way share the one budget.) So: ask before you use
somebody else's repeater. At most 4 repeaters; more than 10 KB only with `force`.

**Duty.** `set fw.duty` on a node and `--duty` of `holder.py`: 0.1 to 100 % of any hour, default 5. A higher duty does not send more, it
sends the same sooner; above 30 % it gains little, and a node that sends does not hear. The law counts everything a node sends (10 % on
869.4 to 869.65 MHz in the EU); `set dutycycle` limits that total. Every packet waits for a free channel (CAD) as all others do.

## 4. Update one node

As admin, over the mesh or USB:

| You type | The node answers | Meaning |
|---|---|---|
| `fw update 1.19.1` | `asking: ...` | It looks for a holder. The rest happens by itself |
| `fw` | `getting: 1.19.1, 31/55 pieces, ...` | Progress. It survives a restart and goes on by itself |
| `fw` | `building: ...` | Rebuilds the release and compares it with the signed checksum |
| `fw` | `ready: ... installs by itself; waiting: ...` | Something is in the way, such as a low battery or a neighbour in a trial. It tries again every 30 to 40 minutes |
| `fw` | `installing: ...` | Up to 6 minutes of tests with the old firmware, then about 20 s offline |
| `fw` | `trial: 1.19.1, 3 h up of 24, missing: relayed. ...` | Running, not yet kept. `missing` is the proof it still waits for |
| `fw` | `holding: running 1.19.1; ...` | Kept. It now serves the package to others |

To decide about the installation yourself, type `fw get 1.19.1`, and `fw install 1.19.1` when it is `ready`.

The four proofs: `heard` a valid packet, `answered` by a neighbour, `trace` through a neighbour and back, `relayed`: another repeater
passed on something this one had forwarded. A quiet place may need longer than 24 hours. After 72 hours without them the node goes back.
`fw keep 1.19.1` ends the trial if you know better.

During a trial, `reboot` and radio changes need `force` at the end: every restart uses one of three trial starts (ESP32-S3: the only one).

**Changing your mind.** `fw drop` cancels until the node is about to restart, `fw back` after that. `fw pause` holds everything for a while.
A new `fw update` replaces the old one while it downloads; in a trial it is refused until `fw keep` or `fw back`.

**When a sender disappears**, the pieces stay. The node asks again, every 30 minutes for three days and then every 6 hours, and takes the
rest from whoever has the package.

## 5. Several nodes

Type `fw update` on all of them. Nodes with the **same build** store what they overhear, also from a transfer to another node, and each one
that has the package serves the next. Neighbours take turns with the installation, so that the network does not lose two at once; a
node in a trial says so every hour. (It can still happen when a packet with that message is lost.) Different boards, and nodes with
another old release, need different packages.

A trial takes a day, so a network in which everybody hears seven others needs eight to ten days until all are done (simulated, 100 nodes);
the packages are everywhere within hours.

## 6. Go back

`fw back`, in a trial or after it. About 20 to 30 s offline. It works until the next package is being built, which needs the space. Identity and
settings are not touched. Back to stock firmware: copy the stock UF2 to the USB drive; over LoRa the node can then no longer be updated until it is enrolled again.

## 7. When it says no

| Reply contains | What to do |
|---|---|
| `made for another build` | The package was made from another old build. Compare `ver`, use the right `zephyr.elf` |
| `signer unknown`, `signature wrong` | Signed with a key this node does not have (`fw keys`) |
| `does not fit` | Patch or image too large for this node: cable or Bluetooth |
| `no offer yet` | No holder in range or on this path. Is `holder.py` running? Is the path right in both directions? |
| `a neighbour is installing or in a trial` | `fw update` waits by itself; `force` insists |
| `the battery is low` | It waits for sun; `lowbat` insists |
| `nobody repeated our floods yet` | After a restart it first wants to see that it relays now. It waits by itself, 24 hours at most |
| `loader or bootloader here cannot take an update` | Enrol again (ESP32-S3: the bootloader too); if it stays on an nRF52840, this bootloader checks the application and cannot be used |
| `failed its health check here` | This release did not relay on this node. Do not force it before you know why |
| `last install went back: restarted without a verdict` | The new release crashed or lost power three times (ESP32-S3: once) |
| `firmware on trial` | A command that would endanger the trial. Add `force`, or wait |
