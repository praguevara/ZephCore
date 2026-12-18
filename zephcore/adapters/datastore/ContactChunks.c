/*
 * SPDX-License-Identifier: MIT
 * ZTC: what the fork adds around ZephyrFsChunks for the companion's contacts (ztc ADR 0032).
 */

#include "ContactChunks.h"
#include "ZephyrFsChunks.h"
#include "ZephyrFsUtil.h"

#include <stdio.h>
#include <zephyr/fs/fs.h>
#include <zephyr/logging/log.h>

LOG_MODULE_DECLARE(zephcore_fs, CONFIG_ZEPHCORE_DATASTORE_LOG_LEVEL);

#define CHUNK_PATH_MAX 48
/* A full chunk of 1.19.0: 26 records of 152 B. */
#define OLD_CHUNK_BYTES (26 * 152)

typedef bool (*path_fn)(char *buf, size_t cap, const char *base, uint32_t idx);

static bool old_path(char *buf, size_t cap, const char *base, uint32_t idx)
{
	int n = snprintf(buf, cap, "%s.%u", base, (unsigned)idx);

	return n > 0 && (size_t)n < cap;
}

static uint32_t count_files(path_fn path_of, const char *base)
{
	char path[CHUNK_PATH_MAX];
	uint32_t n = 0;

	while (path_of(path, sizeof(path), base, n) && zephcore_fs_exists(path)) {
		n++;
	}
	return n;
}

/* Chunks from..total-1, the last first: a removal that is cut leaves the first, and is done again. */
static bool remove_files(path_fn path_of, const char *base, uint32_t from, uint32_t total)
{
	char path[CHUNK_PATH_MAX];

	while (total-- > from) {
		if (!path_of(path, sizeof(path), base, total) || !zephcore_fs_remove(path)) {
			return false;
		}
	}
	return true;
}

/* The chunks 1.19.0 loaded: in order, up to and with the first one not full. False when a size
 * cannot be read. */
static bool count_listed(const char *base, uint32_t total, uint32_t *listed)
{
	char path[CHUNK_PATH_MAX];
	struct fs_dirent ent;

	for (*listed = 0; *listed < total;) {
		if (!old_path(path, sizeof(path), base, *listed) || fs_stat(path, &ent) < 0) {
			return false;
		}
		(*listed)++;
		if (ent.size < OLD_CHUNK_BYTES) {
			break;
		}
	}
	return true;
}

bool contact_chunks_adopt(const char *base)
{
	char from[CHUNK_PATH_MAX];
	char to[CHUNK_PATH_MAX];
	uint32_t total = count_files(old_path, base);
	uint32_t n;

	if (total == 0) {
		return true;
	}
	if (zephcore_fs_exists(base)) {
		return remove_files(old_path, base, 0, total);
	}
	/* Chunks past the first one not full were left by a cut save, and 1.19.0 did not load them. */
	if (!count_listed(base, total, &n) || !remove_files(old_path, base, n, total)) {
		return false;
	}
	/* Chunk 0 is renamed last: with both names there, the new ones are a complete older list. */
	if (!remove_files(zephcore_chunks_path, base, 0, count_files(zephcore_chunks_path, base))) {
		return false;
	}
	for (uint32_t i = n; i-- > 0;) {
		if (!old_path(from, sizeof(from), base, i) ||
		    !zephcore_chunks_path(to, sizeof(to), base, i) || fs_rename(from, to) < 0) {
			LOG_ERR("contacts: renaming chunk %u of %s failed", (unsigned)i, base);
			return false;
		}
	}
	LOG_INF("contacts: %u chunks of %s renamed", (unsigned)n, base);
	return true;
}

bool contact_chunks_count(const char *base, size_t rec_size, uint32_t *count)
{
	char path[CHUNK_PATH_MAX];
	struct fs_dirent ent;
	uint32_t n = count_files(zephcore_chunks_path, base);

	*count = 0;
	for (uint32_t i = 0; i < n; i++) {
		if (!zephcore_chunks_path(path, sizeof(path), base, i) || fs_stat(path, &ent) < 0) {
			return false;
		}
		*count += (uint32_t)(ent.size / rec_size);
	}
	return true;
}
