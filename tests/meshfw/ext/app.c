/* SPDX-License-Identifier: MIT
 * What an image brings along to work with the flash; compiled for the old image (APP 0) and for the new one (APP 1). */
#define GLUE2(a, b) a##b
#define GLUE(a, b) GLUE2(a, b)
#define OWN(x) GLUE(x, GLUE(_, APP))
#define meshfw_flash_init OWN(flash_init)
#define meshfw_flash_read OWN(flash_read)
#define meshfw_flash_write OWN(flash_write)
#define meshfw_flash_erase OWN(flash_erase)
#define meshfw_flash_size OWN(flash_size)
#define meshfw_flash_running_len OWN(flash_running_len)
#define meshfw_flash_boot_state OWN(flash_boot_state)
#define meshfw_flash_preflight OWN(flash_preflight)
#define meshfw_flash_arm OWN(flash_arm)
#define meshfw_flash_confirm OWN(flash_confirm)
#define meshfw_flash_go_back OWN(flash_go_back)
#define meshfw_image_tag OWN(image_tag)
#define meshfw_keep_page OWN(keep_page)
#define meshfw_keep_erase OWN(keep_erase)
#define meshfw_keep_write OWN(keep_write)
#define meshfw_keep_get OWN(keep_get)
#define meshfw_keep_put OWN(keep_put)
#define meshfw_keep_start OWN(keep_start)
#define meshfw_keep_prefs_due OWN(keep_prefs_due)
#define meshfw_keep_clock OWN(keep_clock)
#define meshfw_keep_last_clock OWN(keep_last_clock)
#define meshfw_keep_wipe OWN(keep_wipe)
#define fl_rd OWN(fl_rd)
#define fl_wr OWN(fl_wr)
#define fl_er OWN(fl_er)
#define fl_cp OWN(fl_cp)
#define fl_settle OWN(fl_settle)
#define zc_crc OWN(zc_crc)
#define zc_run OWN(zc_run)
#define zc_request OWN(zc_request)
#define zc_confirm OWN(zc_confirm)
#define zc_state OWN(zc_state)
#define zc_previous OWN(zc_previous)
#define zc_abandon OWN(zc_abandon)
#define zc_back OWN(zc_back)
#define _flash_used OWN(flash_used)
#define ZC_COPY_EXTERN
#include "../../../zephcore/adapters/meshfw/meshfw_flash.c"
#include "../../../zephcore/lib/meshfw/zcboot.c"
#include "../../../zephcore/adapters/meshfw/meshfw_keep.c"
#include "app.h"

static void flash_start(void) { line_at = UINT32_MAX; ext_lock.taken = 0; meshfw_flash_init(); }

const struct app OWN(app) = {
	flash_start, meshfw_flash_read, meshfw_flash_write, meshfw_flash_erase, meshfw_flash_size, meshfw_flash_running_len,
	meshfw_flash_boot_state, meshfw_flash_preflight, meshfw_flash_arm, meshfw_flash_confirm, meshfw_flash_go_back, &meshfw_image_tag,
	meshfw_keep_get, meshfw_keep_put, meshfw_keep_start, meshfw_keep_prefs_due, meshfw_keep_clock,
};
