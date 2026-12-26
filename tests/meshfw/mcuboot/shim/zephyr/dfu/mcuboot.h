#pragma once
#include <zephyr/sys/util.h>
#define BOOT_UPGRADE_TEST 0
#define BOOT_UPGRADE_PERMANENT 1
int boot_request_upgrade(int permanent);
bool boot_is_img_confirmed(void);
int boot_write_img_confirmed(void);
ssize_t boot_get_area_trailer_status_offset(uint8_t area_id);
