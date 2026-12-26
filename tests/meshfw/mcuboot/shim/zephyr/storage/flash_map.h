#pragma once
#include <zephyr/sys/util.h>
#include <storage/flash_map.h>
#include <devicetree.h>
#define PARTITION_SIZE(p) SLOT_BYTES
#define PARTITION_OFFSET(p) 0
#define PARTITION_ID(p) PARTITION_ID_##p
#define PARTITION_ID_slot0_partition FLASH_AREA_ID(image_0)
#define PARTITION_ID_slot1_partition FLASH_AREA_ID(image_1)
#define PARTITION_ID_boot_partition 0
