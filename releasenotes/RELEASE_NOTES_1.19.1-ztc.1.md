# ZephtaCore 1.19.1-ztc.1

Everything in [ZephCore 1.19.1](RELEASE_NOTES_1.19.1-zephcore.md), plus what ZephtaCore adds. The changes since the
last ZephtaCore prerelease are also in [1.19.0-ztc.2](RELEASE_NOTES_1.19.0-ztc.2.md).

> [!NOTE]
> A normal upgrade keeps your identity, settings, contacts and phone pairing. Going back to an older firmware
> afterwards starts with an empty contact list.

- **Contacts are kept on the upgrade**, from ZephtaCore 1.19.0 and from 1.18 and before. ZephtaCore now stores them in
  ZephCore's format and converts its own at the first start. Coming from 1.18 or before, a Meshtastic contact needs a
  new NodeInfo from its node before you can send it a direct message. Contacts deleted on 1.19.0 stay deleted, also
  when a power cut interrupted that save.
- **Repeaters hold back requests that never get an answer** (`filter`, on by default): after 8 unanswered over at least
  2 hours, one per hour is relayed until the node answers. If a BBS peer has been off for hours, finding it again through
  other repeaters can take up to an hour.
- **Adverts carry a ZephCore marker**, so node names have 2 bytes less: 29, or 21 with a position. The virtual room and
  the BBS carry it too.
- **Ten fewer contacts** on the Heltec V3 (110) and the Heltec Wireless Tracker (100), as in ZephCore.
- **Less RAM on repeaters:** `twin.guard` needs about 510 bytes instead of 3 KB.
- **The USB console of ESP32-S3 and C-series boards keeps working** when something is typed or sent while the board
  starts. Before, it stopped answering until the board was connected to esptool. The KISS modem on that port no longer
  hangs when the host sends faster than it reads.
- The sensor role and the Radiacode meter are not in the published firmware: build them with `boards/common/sensor.conf`
  or `boards/common/radiacode.conf`.

Known limit: the SenseCAP T1000-E still misses Meshtastic messages from nodes very close to it. MeshCore is not
affected.
