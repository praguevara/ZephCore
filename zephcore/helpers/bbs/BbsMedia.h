/*
 * SPDX-License-Identifier: MIT
 * BbsMedia - zero-heap rich media metadata, CRC-16/CCITT, and Base64 chunk
 * codec for ZephCore Repeater BBS (/bbs/media/, @B1:MEDIA_*).
 *
 * Host-tested, zero Zephyr dependencies, zero heap allocations.
 */

#pragma once

#include "BbsTypes.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace bbs {

static constexpr int MAX_MEDIA_ITEMS = 16;
static constexpr size_t MEDIA_MAX_BYTES = 4096;
static constexpr size_t MEDIA_CHUNK_BYTES = 64;
static constexpr int MEDIA_MAX_CHUNKS = 64;
static constexpr int MAX_MEDIA_UPLOADS = 2;
static constexpr size_t MEDIA_TITLE_MAX = 23;
/* An upload slot with no chunk for this long may be taken by another author. */
static constexpr uint32_t MEDIA_SLOT_IDLE_SECS = 120;
/* Items one user may keep; the SysOp has no quota. */
static constexpr int MEDIA_USER_QUOTA = 2;

/* Why an upload failed; mediaErrorName() gives the B1 error. */
enum MediaError : int {
	MEDIA_ERR_IO = -1,
	MEDIA_ERR_INCOMPLETE = -2,
	MEDIA_ERR_BAD_CRC = -3,
	MEDIA_ERR_BUSY = -4,
	MEDIA_ERR_FULL = -5,
};

enum MediaKind : uint8_t {
	MEDIA_ANSI = 1,
	MEDIA_IMAGE = 2,
	MEDIA_AUDIO = 3,
};

struct MediaRecord {
	uint8_t valid;
	uint8_t kind;
	uint16_t size_bytes;
	uint16_t chunk_count;
	uint16_t crc16;
	uint32_t id;
	uint32_t created_at;
	uint8_t author_pub[PUBKEY_LEN];
	char author_name[HANDLE_MAX + 1];
	char title[MEDIA_TITLE_MAX + 1];

	void clear() { memset(this, 0, sizeof(*this)); }
};

struct MediaUploadSlot {
	uint8_t active;
	uint8_t kind;
	uint8_t sysop;
	uint16_t expected_size;
	uint16_t chunk_count;
	uint16_t expected_crc16;
	uint32_t started_at;
	uint32_t last_at;
	uint64_t received_mask;
	uint8_t author_pub[PUBKEY_LEN];
	char author_name[HANDLE_MAX + 1];
	char title[MEDIA_TITLE_MAX + 1];

	void clear() { memset(this, 0, sizeof(*this)); }
};

uint16_t crc16Ccitt(const uint8_t* data, size_t len, uint16_t init = 0xFFFFU);
size_t base64Encode(const uint8_t* in, size_t in_len, char* out, size_t out_cap);
int base64Decode(const char* in, size_t in_len, uint8_t* out, size_t out_cap);

const char* mediaKindName(uint8_t kind);
const char* mediaErrorName(int err);
bool parseMediaKind(const char* s, uint8_t& out);

}  // namespace bbs
