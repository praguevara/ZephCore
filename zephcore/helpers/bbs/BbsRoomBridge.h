/*
 * SPDX-License-Identifier: MIT
 * BbsRoomBridge - zero-heap interface between BbsEngine and the node's
 * local Virtual Room + heard ADV_TYPE_ROOM directory.
 *
 * Host-tested, zero Zephyr dependencies.
 */

#pragma once

#include "BbsTypes.h"
#include <stddef.h>
#include <stdint.h>

namespace bbs {

static constexpr size_t ROOM_NAME_MAX = 31;
static constexpr size_t ROOM_TEXT_MAX = 151;
static constexpr size_t MAX_KNOWN_ROOMS = 16;

struct RoomInfo {
	bool available;
	uint8_t access; /* 0=open, 1=readonly, 2=private (matches vroom::AccessMode) */
	uint8_t pubkey[PUBKEY_LEN];
	char name[ROOM_NAME_MAX + 1];
	uint16_t post_count;
	uint16_t client_count;
};

struct RoomPostView {
	uint32_t timestamp;
	uint8_t author_prefix[4];
	char author_name[HANDLE_MAX + 1];
	char text[ROOM_TEXT_MAX + 1];
};

struct RoomDirEntry {
	uint8_t pubkey[PUBKEY_LEN];
	char name[ROOM_NAME_MAX + 1];
	uint32_t last_heard;
	int8_t snr_x4;
	uint8_t hops;
};

enum class RoomPostResult : uint8_t {
	Ok = 0,
	RoomOff,
	AuthRequired,
	ReadOnly,
	RateLimited,
	InvalidText,
};

class RoomBridge {
public:
	virtual ~RoomBridge() = default;

	virtual bool getInfo(RoomInfo& out) const = 0;
	virtual bool canRead(const uint8_t* pub, bool session_authed, bool is_sysop) const = 0;
	virtual bool canPost(const uint8_t* pub, bool session_authed, bool is_sysop) const = 0;
	virtual RoomPostResult authenticate(const uint8_t* pub, const char* password,
					    uint32_t now_secs) = 0;
	virtual int listPosts(uint32_t since_ts, int page, int per_page, RoomPostView* out,
			      int& total_out) const = 0;
	virtual RoomPostResult post(const uint8_t* pub, const char* handle, const char* text,
				  uint32_t& out_ts) = 0;
	virtual int listKnownRooms(int page, int per_page, RoomDirEntry* out,
				   int& total_out) const = 0;
};

} /* namespace bbs */
