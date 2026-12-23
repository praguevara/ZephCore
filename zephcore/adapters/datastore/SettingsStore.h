/*
 * SPDX-License-Identifier: MIT
 * SettingsStore - opens the settings region, for every role that keeps it in NVS.
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Start the settings backend; a region that does not start is erased once and started again.
 *
 * Another firmware's code in the region makes nvs_mount() fail on every boot, and with it
 * bt_enable(). Idempotent: a backend already running is left alone.
 *
 * @return 0 when settings can be read and written.
 */
int zephcore_settings_open(void);

#ifdef __cplusplus
}
#endif
