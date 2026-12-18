// SPDX-License-Identifier: MIT
#include <helpers/bbs/BbsStorage.h>
#include <adapters/datastore/ZephyrFsFormat.h>
#include <adapters/datastore/ZephyrFsUtil.h>
#include <zephyr/fs/fs.h>
#include <zephyr/drivers/flash.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/byteorder.h>
#include <errno.h>
#include <string.h>

extern "C" {
#if IS_ENABLED(CONFIG_ZEPHCORE_BBS_QSPI)
FS_FSTAB_DECLARE_ENTRY(DT_NODELABEL(qspi_lfs));
#else
FS_FSTAB_DECLARE_ENTRY(DT_NODELABEL(bbs));
#endif
}

namespace bbs {
namespace volume {

#if IS_ENABLED(CONFIG_ZEPHCORE_BBS_QSPI)


int mount()
{
	auto &ext = FS_FSTAB_ENTRY(DT_NODELABEL(qspi_lfs));
	const auto saved = ext.flags;
	ext.flags |= FS_MOUNT_FLAG_NO_FORMAT;
	bool ready = zephcore_fs_mount_ext();
	ext.flags = saved;
	return ready ? 0 : -ENODEV;
}

int close()
{
	if (zephcore_fs_is_mounted("/ext")) {
		int rc = fs_unmount(&FS_FSTAB_ENTRY(DT_NODELABEL(qspi_lfs)));
		if (rc) return rc;
	}
	zephcore_fs_ext_power_down();
	return 0;
}

bool canReset() { return true; }

// A persisted resetPending blocks activation across power loss.
int resetStep()
{
	char path[112] = "/ext/bbs";
	struct fs_dirent entry;
	int rc = fs_stat(path, &entry);
	if (rc == -ENOENT) return 0;
	if (rc) return rc;
	for (int depth = 0; depth < 6; ++depth) {
		struct fs_dir_t dir;
		fs_dir_t_init(&dir);
		rc = fs_opendir(&dir, path);
		if (rc) return rc;
		rc = fs_readdir(&dir, &entry);
		int closed = fs_closedir(&dir);
		if (rc || closed) return rc ? rc : closed;
		if (!entry.name[0]) {
			rc = fs_unlink(path);
			if (rc || depth == 0) return rc;
			return 1;
		}
		if (strchr(entry.name, '/') || !strcmp(entry.name, ".") || !strcmp(entry.name, ".."))
			return -EINVAL;
		size_t len = strlen(path);
		if (len + 2 + strlen(entry.name) > sizeof(path)) return -ENAMETOOLONG;
		path[len] = '/';
		strcpy(path + len + 1, entry.name);
		if (entry.type == FS_DIR_ENTRY_FILE) {
			rc = fs_unlink(path);
			return rc ? rc : 1;
		}
	}
	return -ELOOP;
}

#else

static auto &internal = FS_FSTAB_ENTRY(DT_NODELABEL(bbs));

#if defined(CONFIG_BOOTLOADER_MCUBOOT)
static constexpr Reservation region = {
	PARTITION_OFFSET(bbs_data), PARTITION_SIZE(bbs_data),
	PARTITION_OFFSET(slot0_partition), PARTITION_SIZE(slot0_partition), 0x10000
};
BUILD_ASSERT(PARTITION_OFFSET(slot1_partition) == region.application + region.slot);
BUILD_ASSERT(PARTITION_SIZE(slot1_partition) == region.slot);
BUILD_ASSERT(region.start > region.application);
BUILD_ASSERT(region.start + region.size + region.tail <= region.application + region.slot);
BUILD_ASSERT(region.slot - (region.start - region.application) - region.size < 0x20000);

// Include both TLV areas. Never infer the occupied size from the payload alone.
static bool imageFits()
{
	const struct flash_area *slot;
	if (flash_area_open(PARTITION_ID(slot0_partition), &slot)) return false;
	uint8_t header[32];
	bool valid = flash_area_get_device(slot) == PARTITION_DEVICE(bbs_data) &&
		     flash_area_read(slot, 0, header, sizeof(header)) == 0 &&
		     sys_get_le32(header) == 0x96f3b83d;
	if (valid) {
		uint32_t prefix = sys_get_le16(header + 8) + sys_get_le16(header + 10);
		uint32_t payload = sys_get_le32(header + 12);
		uint8_t tlv[4];
		valid = sys_get_le16(header + 8) >= sizeof(header) && payload &&
			payload <= region.slot && region.fits(prefix + payload + sizeof(tlv)) &&
			flash_area_read(slot, prefix + payload, tlv, sizeof(tlv)) == 0 &&
			sys_get_le16(tlv) == 0x6907 && sys_get_le16(tlv + 2) >= sizeof(tlv) &&
			region.fits(prefix + payload + sys_get_le16(tlv + 2));
	}
	flash_area_close(slot);
	return valid;
}
#else
static constexpr Reservation region = {
	PARTITION_OFFSET(bbs_data), PARTITION_SIZE(bbs_data),
	PARTITION_OFFSET(code_partition), PARTITION_SIZE(code_partition), 0
};
BUILD_ASSERT(region.application + region.slot == PARTITION_OFFSET(storage_partition));
BUILD_ASSERT(CONFIG_ROM_END_OFFSET == region.size);
BUILD_ASSERT(region.start + region.size == region.application + region.slot);
extern "C" char _flash_used[];
static bool imageFits()
{
	return PARTITION_DEVICE(code_partition) == PARTITION_DEVICE(bbs_data) &&
	       region.fits(reinterpret_cast<uintptr_t>(_flash_used));
}
#endif

bool canReset()
{
	const auto *dev = PARTITION_DEVICE(bbs_data);
	if (!device_is_ready(dev) || !region.fits(1) || !imageFits()) return false;
	struct flash_pages_info page;
	return flash_get_page_info_by_offs(dev, region.start, &page) == 0 &&
	       page.start_offset == region.start &&
	       flash_get_page_info_by_offs(dev, region.start + region.size - 1, &page) == 0 &&
	       page.start_offset + page.size == region.start + region.size;
}

int mount()
{
	if (!canReset()) return -ERANGE;
	internal.flags |= FS_MOUNT_FLAG_NO_FORMAT;
	if (zephcore_fs_is_mounted("/bbs")) return 0;
	int rc = fs_mount(&internal);
	if (rc) return rc;
	return zephcore_fs_is_mounted("/bbs") ? 0 : -ENODEV;
}

int close()
{
	return zephcore_fs_is_mounted("/bbs") ? fs_unmount(&internal) : 0;
}

int resetStep()
{
	if (!canReset()) return -ERANGE;
	int rc = close();
	if (rc) return rc;
	return fs_mkfs(FS_LITTLEFS, PARTITION_ID(bbs_data), internal.fs_data, 0);
}
#endif
}
}
