# ZephtaCore 1.19.1-ztc.3

Still based on [ZephCore 1.19.1](RELEASE_NOTES_1.19.1-zephcore.md). This prerelease fixes what a review of
[1.19.1-ztc.2](RELEASE_NOTES_1.19.1-ztc.2.md) found.

> [!NOTE]
> **After replacing Meshtastic on an nRF52 board, one restart marked `WATCHDOG(hang)` in the first hours is expected.**
> Meshtastic's watchdog timer keeps running after the installation, until it expires once. ZephtaCore does not use it.
> Removing all power after installing (battery included) avoids it. If it happens again without going back to
> Meshtastic, please report it.

> [!NOTE]
> A normal upgrade keeps your identity, settings, contacts and phone pairing.

## Companions

- **Bluetooth starts after installing over another firmware.** On nRF52 boards such as the RAK4631 or the ThinkNode M1,
  what Meshtastic left in flash could stop the companion's Bluetooth from starting. This version erases that area when
  it cannot be opened, so updating is enough, also with "Keep my data". An area that opens is not touched.

## Meshtastic

- **A direct message that was not delivered is no longer confirmed**, for example when its sender is not among your
  contacts. The sender no longer sees it as received.
- **A long message is cut between characters** and ends in "…". Before, it could end in half a character.
- **A contact added from the app** takes the key already heard from that node.
- **Importing a private key** in the app takes effect for Meshtastic without a restart.

## BBS

- **New users keep their place** when the user table is full: adverts from strangers no longer push them out.
- **A full mailbox takes mail again.** With no read mail to remove, each new mail replaces the oldest unread one that is
  30 days old or more. Nothing expires while there is room.

## Tested, and not

- Host tests, web tests and simulated networks (MeshBench) cover this version, and every published board is compiled.
- **The Bluetooth fix** was reproduced and checked in the emulator only: no board that had the problem, and no phone.
- **On a SenseCAP T1000-E**, installed over 1.19.1-ztc.2: it kept its identity, contacts and radio settings, started
  and heard both networks.
- **Not tried on hardware:** the Meshtastic and BBS changes. Please report what you see.

Known limits: on LR boards, a MeshCore sender with old firmware that uses the short preamble at SF7 can be missed while
Meshtastic is on. An app that opens its session stops a contact list being sent to another app.
