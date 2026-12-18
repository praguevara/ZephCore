/*
 * SPDX-License-Identifier: MIT
 * ZTC: what the fork adds around ZephyrFsChunks for the companion's contacts (ztc ADR 0032).
 *
 * ZephtaCore 1.19.0 kept them in "<base>.0", "<base>.1", ...: the same records and chunk size as
 * ZephyrFsChunks, other names. contact_chunks_adopt() renames them.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Renames "<base>.N" to the names of ZephyrFsChunks, the last first, so "<base>.0" stands until all
 * the others are done and a cut conversion resumes. Only the chunks 1.19.0 loaded are kept: up to
 * the first one not full; those after it are removed. The ".N" chunks win over complete new ones (they
 * were written by a downgrade) and lose to a single file at base (an older downgrade). True when no
 * "<base>.N" is left. */
bool contact_chunks_adopt(const char *base);

/* Whole records in the chunks of base; false when a chunk's size cannot be read. */
bool contact_chunks_count(const char *base, size_t rec_size, uint32_t *count);

#ifdef __cplusplus
}
#endif
