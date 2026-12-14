# ztc ADR 0040 — External LittleFS for repeater BBS

## Decision

A repeater with an enabled `qspi_lfs` mount stores the full BBS in `/ext/bbs`.
A dedicated `bbs` mount takes precedence. The devicetree capability covers
both QSPI and SPI NOR users of `qspi-ext.dtsi`. The external profile keeps
the normal application partition and starts with BBS disabled.

On enable, resume and mount the existing external volume with formatting
disabled. Keep its other directories and preserve it on first repeater boot.
On disable, flush the store and return the flash to deep power-down. Use the
usage of the whole volume when admitting local posts. Keep the BBS identity
under the repeater's normal internal storage.

## Consequences

The volume needs an existing LittleFS filesystem, initialized by Companion
or an explicit factory erase on a new unit. A mount failure leaves BBS off.
The physical pilot must confirm cold boot, disable and re-enable, storage
persistence, and current draw. The internal Lite layout remains available
as a separate test profile.
