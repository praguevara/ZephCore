/*
 * SPDX-License-Identifier: MIT
 * BbsTypes - fixed-size POD records and capacity constants for Repeater BBS.
 *
 * Host-tested, zero Zephyr dependencies, zero heap allocations.
 */

#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "BbsConfig.h"

namespace bbs {

#ifdef CONFIG_ZEPHCORE_BBS_MAX_USERS
static constexpr int MAX_USERS = CONFIG_ZEPHCORE_BBS_MAX_USERS;
#else
static constexpr int MAX_USERS = 64;
#endif

#ifdef CONFIG_ZEPHCORE_BBS_MAX_BOARDS
static constexpr int MAX_BOARDS = CONFIG_ZEPHCORE_BBS_MAX_BOARDS;
#else
static constexpr int MAX_BOARDS = 8;
#endif

#ifdef CONFIG_ZEPHCORE_BBS_MAX_POSTS_PER_BOARD
static constexpr int MAX_POSTS_PER_BOARD = CONFIG_ZEPHCORE_BBS_MAX_POSTS_PER_BOARD;
#else
static constexpr int MAX_POSTS_PER_BOARD = 2048;
#endif

#ifdef CONFIG_ZEPHCORE_BBS_MAX_MAIL
static constexpr int MAX_MAIL = CONFIG_ZEPHCORE_BBS_MAX_MAIL;
#else
static constexpr int MAX_MAIL = 128;
#endif
/* Unread mails one sender may have in the store; read mail is evicted first. */
static constexpr int MAIL_UNREAD_PER_SENDER =
	(MAX_MAIL / 8 > 20) ? 20 : (MAX_MAIL / 8 > 0 ? MAX_MAIL / 8 : 1);
/* A full mailbox with nothing read gives up unread mail this old: else it stays full for good. */
static constexpr uint32_t MAIL_UNREAD_KEEP_SECS = 30u * 86400u;

/* Author name of posts made from the repeater CLI; no user may take it. */
static constexpr const char* SYSOP_AUTHOR = "SysOp";

enum class MailError : uint8_t { None, Full, Quota, Io };

#ifdef CONFIG_ZEPHCORE_BBS_MAX_WALL
static constexpr int MAX_WALL = CONFIG_ZEPHCORE_BBS_MAX_WALL;
#else
static constexpr int MAX_WALL = 32;
#endif

#ifdef CONFIG_ZEPHCORE_BBS_MAX_POLLS
static constexpr int MAX_POLLS = CONFIG_ZEPHCORE_BBS_MAX_POLLS;
#else
static constexpr int MAX_POLLS = 8;
#endif

#ifdef CONFIG_ZEPHCORE_BBS_MAX_BULLETINS
static constexpr int MAX_BULLETINS = CONFIG_ZEPHCORE_BBS_MAX_BULLETINS;
#else
static constexpr int MAX_BULLETINS = 8;
#endif

#ifdef CONFIG_ZEPHCORE_BBS_MAX_SESSIONS
static constexpr int MAX_SESSIONS = CONFIG_ZEPHCORE_BBS_MAX_SESSIONS;
#else
static constexpr int MAX_SESSIONS = 16;
#endif

static constexpr size_t PUBKEY_LEN = 32;
static constexpr size_t HANDLE_MAX = 16;
static constexpr size_t BIO_MAX = 64;
static constexpr size_t POST_TEXT_MAX = 128;
static constexpr size_t WALL_TEXT_MAX = 100;
static constexpr size_t POLL_Q_MAX = 64;
static constexpr size_t POLL_OPT_MAX = 24;
static constexpr int POLL_MAX_OPTIONS = 4;
static constexpr int POLL_MAX_VOTERS = 32;
static constexpr size_t BULLETIN_KEY_MAX = 12;
static constexpr size_t BULLETIN_TITLE_MAX = 24;
static constexpr size_t BULLETIN_BODY_MAX = 256;
static constexpr size_t MAX_REPLY_BYTES = 150;
static constexpr uint32_t NOTIFY_COOLDOWN_SECS = 300;
static constexpr uint16_t DEFAULT_ELO = 1200;
static constexpr int MAX_CHESS_MATCHES = 16;
static constexpr int MAX_CHECKERS_MATCHES = 16;
/* Active matches one key may hold in each game; an active match is never evicted. */
static constexpr int MAX_ACTIVE_MATCHES_PER_KEY = 4;
/* Door points one user can earn per day. */
static constexpr uint16_t DOORS_DAILY_POINTS_MAX = 100;

enum GameKind : uint8_t {
	GAME_KIND_NONE = 0,
	GAME_KIND_CHESS = 1,
	GAME_KIND_CHECKERS = 2,
};

struct PendingBotTask {
	bool valid;
	uint8_t game_kind;
	uint32_t match_id;
	uint8_t reply_to_pub[PUBKEY_LEN];
	bool client_mode;
	char seq[12];

	void clear() { memset(this, 0, sizeof(*this)); }
};

enum UserFlags : uint8_t {
	USER_FLAG_NONE = 0x00,
	USER_FLAG_BANNED = 0x01,
	USER_FLAG_NOTIFY = 0x02,
	USER_FLAG_SYSOP = 0x04,
};

struct UserRecord {
	uint8_t valid;
	uint8_t flags;
	uint8_t lang;
	uint8_t reserved;
	uint8_t pubkey[PUBKEY_LEN];
	char handle[HANDLE_MAX + 1];
	char bio[BIO_MAX + 1];
	uint32_t last_seen;
	uint32_t last_notify;
	uint16_t chess_elo;
	uint16_t checkers_elo;
	uint16_t doors_score;
	uint16_t doors_day;      // day number (UTC secs / 86400) doors_day_pts counts
	uint16_t doors_day_pts;

	void clear()
	{
		memset(this, 0, sizeof(*this));
		chess_elo = DEFAULT_ELO;
		checkers_elo = DEFAULT_ELO;
	}

	bool isBanned() const { return (flags & USER_FLAG_BANNED) != 0; }
	bool notifyEnabled() const { return (flags & USER_FLAG_NOTIFY) != 0; }
	bool isSysOp() const { return (flags & USER_FLAG_SYSOP) != 0; }
};

struct BoardMeta {
	uint8_t valid;
	uint8_t id;
	uint16_t post_count;
	uint32_t next_seq;
	char name[HANDLE_MAX + 1];

	void clear() { memset(this, 0, sizeof(*this)); }
};

struct BoardPost {
	uint8_t valid;
	uint8_t pinned;
	uint16_t reserved;
	uint32_t seq;
	uint32_t timestamp;
	uint32_t media_id;  // 0 in Phase 1; reserved for Phase 4 attachments
	uint8_t author_pub[PUBKEY_LEN];
	char author_name[HANDLE_MAX + 1];
	char text[POST_TEXT_MAX + 1];

	void clear() { memset(this, 0, sizeof(*this)); }
};

constexpr uint8_t SHARED_FIRST_ID = 128;
constexpr size_t SHARED_ID_SIZE = 16;
#ifdef CONFIG_ZEPHCORE_BBS_LITE
constexpr size_t SHARED_POSTS = 1; // No shared boards or sync buffers in Lite.
#else
constexpr size_t SHARED_POSTS = 32;
#endif

/* A rebooted peer may catch up years of activity without accepting arbitrary
 * jumps from a malformed retained record. */
constexpr uint64_t SHARED_MAX_COUNTER = UINT64_MAX >> 1;
constexpr uint64_t SHARED_MAX_ADVANCE = uint64_t{1} << 32;

constexpr uint64_t SHARED_DELETED = uint64_t{1} << 63;

struct SharedKey {
	uint64_t counter;
	uint64_t number() const { return counter & SHARED_MAX_COUNTER; }
	bool deleted() const { return (counter & SHARED_DELETED) != 0; }
	uint8_t origin[PUBKEY_LEN];
};

struct SharedPost {
	SharedKey key;
	uint32_t timestamp;
	char author[HANDLE_MAX + 1];
	char text[POST_TEXT_MAX + 1];
};

inline int compare(const SharedKey& a, const SharedKey& b)
{
	if (a.number() != b.number()) return a.number() < b.number() ? -1 : 1;
	return memcmp(a.origin, b.origin, PUBKEY_LEN);
}

struct MailRecord {
	uint8_t valid;
	uint8_t unread;
	uint16_t reserved;
	uint32_t id;
	uint32_t timestamp;
	uint32_t media_id;  // 0 in Phase 1; reserved for Phase 4 attachments
	uint8_t from_pub[PUBKEY_LEN];
	uint8_t to_pub[PUBKEY_LEN];
	char from_name[HANDLE_MAX + 1];
	char text[POST_TEXT_MAX + 1];

	void clear() { memset(this, 0, sizeof(*this)); }
};

struct WallEntry {
	uint8_t valid;
	uint8_t reserved[3];
	uint32_t id;
	uint32_t timestamp;
	uint8_t author_pub[PUBKEY_LEN];
	char author_name[HANDLE_MAX + 1];
	char text[WALL_TEXT_MAX + 1];

	void clear() { memset(this, 0, sizeof(*this)); }
};

struct PollOption {
	char label[POLL_OPT_MAX + 1];
	uint16_t votes;
};

struct PollRecord {
	uint8_t valid;
	uint8_t closed;
	uint8_t option_count;
	uint8_t voter_count;
	uint32_t id;
	uint32_t timestamp;
	char question[POLL_Q_MAX + 1];
	PollOption options[POLL_MAX_OPTIONS];
	uint32_t voter_hashes[POLL_MAX_VOTERS];

	void clear() { memset(this, 0, sizeof(*this)); }
};

struct BulletinRecord {
	uint8_t valid;
	uint8_t id;
	uint16_t reserved;
	uint32_t updated_at;
	char key[BULLETIN_KEY_MAX + 1];
	char title[BULLETIN_TITLE_MAX + 1];
	char body[BULLETIN_BODY_MAX + 1];

	void clear() { memset(this, 0, sizeof(*this)); }
};

struct NodeSnapshot {
	char node_name[32];
	uint32_t uptime_secs;
	uint16_t batt_mv;
	int16_t mcu_temp_x10;
	bool has_mcu_temp;
	int16_t env_temp_x10;
	bool has_env_temp;
	uint16_t humidity_x10;
	bool has_humidity;
	uint16_t pressure_hpa;
	bool has_pressure;
	double lat;
	double lon;
	bool has_gps;
	uint16_t neighbors_count;
	int8_t caller_snr_x4;
	int16_t caller_rssi;
	uint8_t caller_hops;
	uint32_t rx_pkts;
	uint32_t tx_pkts;

	void clear() { memset(this, 0, sizeof(*this)); }
};

struct NotifyEvent {
	bool new_post;
	bool valid;
	uint8_t to_pub[PUBKEY_LEN];
	char text[128];

	void clear() { memset(this, 0, sizeof(*this)); }
};

struct BbsStats {
	uint16_t users;
	uint16_t boards;
	uint32_t posts;
	uint16_t mail;
	uint16_t wall;
	uint16_t polls;
	uint16_t bulletins;
	uint16_t active_sessions;
	uint16_t active_games;
	uint32_t fs_used_bytes;
	uint32_t fs_total_bytes;
	uint16_t local_post_limit;
};

}  // namespace bbs
