/*
 * SPDX-License-Identifier: MIT
 * ZephyrFsFormat - shared factory-format of every ZephCore storage region.
 *
 * Lives outside ZephyrDataStore because the repeater, room server and observer
 * build RepeaterDataStore instead (see CMakeLists role blocks) and must not
 * each grow their own half-implementation of this.
 */

#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Erase every ZephCore storage region and remount the filesystems.
 *
 * Unmounts /lfs (and /ext), flattens lfs_partition, storage_partition (BLE
 * bonds) and qspi_storage_partition where each exists, then remounts; a blank
 * partition is formatted by fs_mount(). The only path that erases the
 * LittleFS volume itself.
 *
 * @param out_ext_mounted  optional; receives whether /ext came back mounted.
 *                         Set to false on boards with no QSPI.
 * @return true if /lfs is mounted afterwards.
 */
bool zephcore_fs_format_all(bool *out_ext_mounted);
/* ZTC: RescueCopy format helpers (ADR 0021) */
void zephcore_fs_erase_settings(void);

/**
 * @brief Mount /ext (QSPI) on first use, initialising its deferred flash.
 *
 * Idempotent. The flash is zephyr,deferred-init (qspi-ext.dtsi) and /ext is
 * not automounted, so this is the only way /ext comes up.
 *
 * @return true if /ext is mounted; always false on boards with no QSPI.
 */
bool zephcore_fs_mount_ext(void);

/** @brief Mount /lfs if boot could not, on a volume formatted for it if need be. @return true if mounted */
bool zephcore_fs_mount_or_format_lfs(void);

/**
 * @brief Put the /ext flash into deep power-down, for a role that keeps
 * nothing on it (repeater, room server, observer).
 *
 * Unmounts /ext if a format left it mounted, initialises the deferred flash,
 * then suspends it: the part gets its Deep Power-Down command and the bus
 * pads go to their sleep state.  Idempotent; a no-op on boards with no QSPI.
 * zephcore_fs_format_all() and zephcore_fs_mount_ext() resume the part.
 */
void zephcore_fs_ext_power_down(void);

/**
 * @brief For a user of another partition of the /ext flash (meshfw): wake it, and
 * nobody mounts, formats or powers it down until zephcore_fs_ext_end().
 *
 * @return true if the flash is ready. If false (always on boards with no QSPI) do not call _end().
 */
bool zephcore_fs_ext_begin(void);
void zephcore_fs_ext_end(void);

/** @brief That user is done for now: power the flash down, unless /ext is mounted. */
void zephcore_fs_ext_idle(void);

#ifdef __cplusplus
}
#endif
