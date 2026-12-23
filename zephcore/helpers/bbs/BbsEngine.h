/*
 * SPDX-License-Identifier: MIT
 * BbsEngine - stateful dual-mode (TEXT + @B1:) BBS protocol & router.
 *
 * Host-tested, zero Zephyr dependencies, zero heap allocations.
 */

#pragma once

#include "BbsStore.h"
#include "BbsRoomBridge.h"
#include "BbsBurst.h"
#include "BbsI18n.h"
#include "BbsDoors.h"

namespace bbs {

enum SessionMode : uint8_t {
	MODE_TEXT = 0,
	MODE_CLIENT_B1 = 1,
};

enum MenuState : uint8_t {
	MENU_ROOT = 0,
	MENU_BOARDS,
	MENU_BOARD_POSTS,
	MENU_MAIL,
	MENU_WALL,
	MENU_POLLS,
	MENU_INFO,
	MENU_WHO,
	MENU_NEWS,
	MENU_ROOM,
};

struct Session {
	uint8_t valid;
	uint8_t mode;
	uint8_t menu_state;
	uint8_t active_board;
	uint16_t page;
	uint8_t authed_private;
	uint8_t room_authed;
	uint8_t req_count;
	uint8_t fail_count;
	uint8_t pubkey[PUBKEY_LEN];
	uint32_t last_activity;
	uint32_t req_window_start;
	uint32_t fail_window_start;

	void clear() { memset(this, 0, sizeof(*this)); }
};

class BbsEngine {
public:
	static constexpr uint32_t RATE_WINDOW_SECS = 30;
	static constexpr uint8_t RATE_MAX_REQS = 12;
	static constexpr uint32_t FAIL_WINDOW_SECS = 180;
	static constexpr uint8_t FAIL_MAX_ATTEMPTS = 4;
	/* Shared by every key, so new identities buy no extra airtime or guesses. */
	static constexpr uint8_t GLOBAL_REPLY_BURST = 16;
	static constexpr uint32_t GLOBAL_REPLY_REFILL_SECS = 4;
	static constexpr uint8_t GLOBAL_FAIL_MAX = 16;
	static constexpr int FULL_POSTS_PER_PAGE = 4;

	BbsEngine();

	void begin(BbsStore* store, const Config* cfg);
	void setRoomBridge(RoomBridge* bridge) { _room_bridge = bridge; }
	void revokeSessions();
	/* Forgets every /room pass and ROOM_AUTH: the room's password or access changed. */
	void revokeRoomAuth();

	void handleMessage(const uint8_t* sender_pub, const char* sender_name_hint,
			   uint32_t now_secs, const char* input, const NodeSnapshot& node,
			   bool is_admin_override, char* reply_out, size_t reply_cap,
			   NotifyEvent& notify_out, PendingBotTask* bot_task_out = nullptr);

	/* Execute a scheduled bot turn (called from low-priority k_work or tests). */
	bool runBotTask(const PendingBotTask& task, uint32_t now_secs,
			char* reply_msg_out, size_t cap);
	bool applyBotMove(const PendingBotTask& task, const char* move_str,
			  uint32_t now_secs, char* reply_msg_out, size_t cap);

	uint16_t activeSessionCount() const;

	/* Takes one token of the global reply bucket; false when the BBS must not answer (not even an ACK). */
	bool admitMessage(uint32_t now_secs);

	/* Further messages of an answer that did not fit in the one handleMessage() wrote; false when
	 * there are none left. */
	bool nextPart(char* reply_out, size_t reply_cap);

private:
	BbsStore* _store;
	const Config* _cfg;
	RoomBridge* _room_bridge;
	Session _sessions[MAX_SESSIONS];
	uint8_t _reply_tokens;
	uint32_t _reply_refill_at;
	uint8_t _global_fails;
	uint32_t _global_fail_start;

	enum class Pass : uint8_t { Ok, Bad, Limited };
	Pass tryPassword(Session& s, const char* pw, uint32_t now_secs);

#ifndef CONFIG_ZEPHCORE_BBS_LITE
	BbsDoors _doors;
#endif
	ReplyBurst _burst;

	void sendBoardPage(const char* seq, uint8_t board, int page, uint32_t now_secs,
			   char* reply, size_t cap);
	/* Sends _burst.body() in parts, each one taken from the global reply bucket. */
	void sendInParts(const char* seq, uint32_t now_secs, char* reply, size_t cap);

	Session* getOrCreateSession(const uint8_t* pubkey, uint32_t now_secs);
	bool checkRateLimit(Session& s, uint32_t now_secs);
	bool canWrite(const Session& s, const UserRecord& u, bool is_sysop) const;
	bool checkPassword(const char* pw) const;

	void handleText(Session& s, UserRecord& u, int user_idx, uint32_t now_secs,
			const char* input, const NodeSnapshot& node, bool is_sysop,
			char* reply, size_t cap, NotifyEvent& notify_out);

	void handleClientB1(Session& s, UserRecord& u, int user_idx, uint32_t now_secs,
			    const char* input, const NodeSnapshot& node, bool is_sysop,
			    char* reply, size_t cap, NotifyEvent& notify_out,
			    PendingBotTask* bot_task_out);

	bool handleSysOpText(UserRecord& u, uint32_t now_secs, const char* args,
			     char* reply, size_t cap);

	void renderMainMenu(Session& s, const UserRecord& u, char* reply, size_t cap);
	/* Plays one turn of a door ("wordle", "hangman", "bj", "trivia"); false for another name. */
	bool playDoor(const char* game, const UserRecord& u, int user_idx, uint32_t now_secs,
		      const char* arg, char* out, size_t cap);
	void renderGamesSummary(const UserRecord& u, char* reply, size_t cap);
	void renderHallOfFame(const UserRecord& u, uint8_t kind, char* reply, size_t cap);
	void renderBoards(Session& s, const UserRecord& u, unsigned requested, char* reply, size_t cap);
	void renderBoardPosts(Session& s, const UserRecord& u, uint8_t board_id, uint16_t page,
			      char* reply, size_t cap);
	void renderInbox(Session& s, const UserRecord& u, uint16_t page, char* reply, size_t cap);
	void renderNode(const UserRecord& u, const NodeSnapshot& node, char* reply, size_t cap);
	void renderWall(Session& s, const UserRecord& u, uint16_t page, char* reply, size_t cap);
	void renderPolls(Session& s, const UserRecord& u, char* reply, size_t cap);
	void renderBulletins(Session& s, const UserRecord& u, char* reply, size_t cap);
	void renderWho(Session& s, const UserRecord& u, uint16_t page, char* reply, size_t cap);
	void renderRoom(Session& s, const UserRecord& u, bool is_sysop, uint16_t page,
			char* reply, size_t cap);
	void renderRooms(const UserRecord& u, uint32_t now_secs, char* reply, size_t cap);

	void maybeQueueMailNotify(const UserRecord& sender, int recipient_idx, uint32_t now_secs,
				  NotifyEvent& notify_out);
	void maybeQueueGameNotify(const UserRecord& mover, const uint8_t* opponent_pub,
				    bool is_chess, uint32_t match_id, const char* move_str,
				    uint32_t now_secs, NotifyEvent& notify_out);
	static void queueBotTurn(PendingBotTask* out, uint8_t kind, uint32_t match_id,
				 const uint8_t* player_pub, const char* seq);
	static void safeFormat(char* out, size_t cap, const char* text);
	static const char* skipSpaces(const char* s);
	static bool startsWithCi(const char* s, const char* prefix);
};

}  // namespace bbs
