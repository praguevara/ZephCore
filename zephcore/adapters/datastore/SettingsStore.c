/*
 * SPDX-License-Identifier: MIT
 * See SettingsStore.h.
 */

#include "SettingsStore.h"
#include "ZephyrFsFormat.h"

#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

LOG_MODULE_REGISTER(zephcore_settings, CONFIG_ZEPHCORE_DATASTORE_LOG_LEVEL);

int zephcore_settings_open(void)
{
	int rc = settings_subsys_init();

	if (rc != 0) {
		LOG_WRN("settings backend failed (%d) - erasing its region", rc);
		zephcore_fs_erase_settings();
		rc = settings_subsys_init();
	}
	if (rc != 0) {
		LOG_ERR("settings backend unavailable (%d)", rc);
	}
	return rc;
}
