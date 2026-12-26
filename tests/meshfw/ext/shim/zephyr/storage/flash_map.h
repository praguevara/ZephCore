#pragma once
/* The P1: boards/common/meshfw.overlay with MESHFW_EXT, SoftDevice v7 */
#define PARTITION_OFFSET(p) p##_AT
#define PARTITION_SIZE(p) p##_SIZE
#define PARTITION_DEVICE(p) (&dev_external)
#define meshfw_loader_AT 0x27000u
#define meshfw_jobs_AT 0x28000u
#define meshfw_jobs_SIZE 0x2000u
#define meshfw_slot_a_AT 0x2A000u
#define meshfw_slot_a_SIZE 0xA3000u
#define meshfw_state_AT 0xCD000u
#define meshfw_state_SIZE 0x2000u
#define meshfw_keep_AT 0xCF000u
#define meshfw_keep_SIZE 0x1000u
#define meshfw_slot_b_AT 0x100000u
#define meshfw_slot_b_SIZE 0xA5000u
#define meshfw_store_AT 0x1A5000u
#define meshfw_store_SIZE 0x3C000u
