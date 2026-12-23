/*
 * SPDX-License-Identifier: MIT
 * BbsEngine - stateful dual-mode (TEXT + @B1:) BBS protocol & router.
 */

#include "BbsEngine.h"
#include "BbsText.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>

namespace bbs {

namespace {

size_t clampCap(size_t cap)
{
	if (cap == 0) return 0;
	return cap > (MAX_REPLY_BYTES + 1) ? (MAX_REPLY_BYTES + 1) : cap;
}

void finishReply(char* out, size_t cap, size_t len)
{
	if (!out || cap == 0) return;
	size_t max_chars = cap - 1;
	if (len > max_chars) len = max_chars;
	size_t safe = zcmd::utf8Cut(out, len);
	out[safe] = '\0';
}

const char* nextToken(const char* s, char* tok, size_t cap)
{
	while (*s == ' ') s++;
	size_t w = 0;
	while (*s && *s != ' ') {
		if (w + 1 < cap) {
			tok[w++] = *s;
		}
		s++;
	}
	if (cap > 0) tok[w] = '\0';
	while (*s == ' ') s++;
	return s;
}

/* Split colon-delimited field in @B1: frames without heap allocations. */
const char* nextColonField(const char* s, char* field, size_t cap, bool* has_more = nullptr)
{
	if (!s) {
		if (cap > 0) field[0] = '\0';
		if (has_more) *has_more = false;
		return "";
	}
	size_t w = 0;
	while (*s && *s != ':') {
		if (w + 1 < cap) {
			field[w++] = *s;
		}
		s++;
	}
	if (cap > 0) field[w] = '\0';
	if (*s == ':') {
		if (has_more) *has_more = true;
		return s + 1;
	}
	if (has_more) *has_more = false;
	return s;
}

void formatB1Reply(char* reply, size_t cap, const char* status, const char* seq,
		   int page, int total, const char* payload)
{
	size_t c = clampCap(cap);
	if (c == 0) return;
	int n = snprintf(reply, c, "@B1:%s:%s:%d/%d:%s",
			 status, (seq && seq[0]) ? seq : "0", page, total,
			 payload ? payload : "");
	finishReply(reply, c, n < 0 ? 0 : (size_t)n);
}

}  // namespace

BbsEngine::BbsEngine()
	: _store(nullptr), _cfg(nullptr), _room_bridge(nullptr), _reply_tokens(GLOBAL_REPLY_BURST),
	  _reply_refill_at(0), _global_fails(0), _global_fail_start(0)
{
	for (int i = 0; i < MAX_SESSIONS; i++) {
		_sessions[i].clear();
	}
}

void BbsEngine::begin(BbsStore* store, const Config* cfg)
{
	_store = store;
	_cfg = cfg;
#ifndef CONFIG_ZEPHCORE_BBS_LITE
	_doors.reset();
#endif
	for (int i = 0; i < MAX_SESSIONS; i++) {
		_sessions[i].clear();
	}
	_reply_tokens = GLOBAL_REPLY_BURST;
	_reply_refill_at = 0;
	_global_fails = 0;
	_global_fail_start = 0;
}

void BbsEngine::revokeSessions()
{
	for (auto& session : _sessions) {
		session.authed_private = 0;
		session.room_authed = 0;
	}
}

void BbsEngine::revokeRoomAuth()
{
	for (auto& session : _sessions) {
		session.room_authed = 0;
	}
}

bool BbsEngine::admitMessage(uint32_t now_secs)
{
	if (now_secs < _reply_refill_at) {
		_reply_refill_at = now_secs;
	}
	const uint32_t refills = (now_secs - _reply_refill_at) / GLOBAL_REPLY_REFILL_SECS;
	if (refills > 0) {
		const uint32_t tokens = _reply_tokens + refills;
		_reply_tokens = tokens > GLOBAL_REPLY_BURST ? GLOBAL_REPLY_BURST : (uint8_t)tokens;
		_reply_refill_at = now_secs;
	}
	if (_reply_tokens == 0) {
		return false;
	}
	_reply_tokens--;
	return true;
}

bool BbsEngine::nextPart(char* reply_out, size_t reply_cap)
{
	const size_t cap = clampCap(reply_cap);
	return reply_out && cap > 0 && _burst.next(reply_out, cap);
}

void BbsEngine::sendInParts(const char* seq, uint32_t now_secs, char* reply, size_t cap)
{
	const unsigned parts = _burst.start(seq);
	/* The first one was paid for when the request was admitted. */
	for (unsigned i = 1; i < parts; i++) {
		if (!admitMessage(now_secs)) {
			_burst.clear();
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "RATE_LIMIT");
			return;
		}
	}
	_burst.next(reply, cap);
}

void BbsEngine::sendBoardPage(const char* seq, uint8_t board, int page, uint32_t now_secs,
			      char* reply, size_t cap)
{
	/* One post at a time, so only one record sits on the stack. */
	BoardPost post;
	int total = 0, unused = 0;
	_store->listPostsPage(board, 1, 1, &post, total, unused);
	const int total_pages = total > 0 ? (total + FULL_POSTS_PER_PAGE - 1) / FULL_POSTS_PER_PAGE : 1;
	if (page < 1) page = 1;
	if (page > total_pages) page = total_pages;

	char* body = _burst.body();
	const size_t head = (size_t)snprintf(body, ReplyBurst::BODY_CAP, "%d/%d:", page, total_pages);
	size_t used = head;
	const int first = (page - 1) * FULL_POSTS_PER_PAGE;
	for (int i = first; i < total && i < first + FULL_POSTS_PER_PAGE; i++) {
		int count = 0;
		if (_store->listPostsPage(board, i + 1, 1, &post, count, unused) != 1) break;
		char txt[POST_TEXT_MAX + 1];
		copyField(post.text, txt, sizeof(txt));
		char item[sizeof(txt) + HANDLE_MAX + 16];
		const int l = snprintf(item, sizeof(item), "%s%u%s@%s:%s", used > head ? "|" : "",
				       (unsigned)post.seq, post.pinned ? "*" : "", post.author_name, txt);
		appendItem(body, ReplyBurst::BODY_CAP, used, item, l, sizeof(item));
	}
	body[used] = '\0';
	sendInParts(seq, now_secs, reply, cap);
}

BbsEngine::Pass BbsEngine::tryPassword(Session& s, const char* pw, uint32_t now_secs)
{
	if (now_secs < s.fail_window_start || (now_secs - s.fail_window_start) >= FAIL_WINDOW_SECS) {
		s.fail_window_start = now_secs;
		s.fail_count = 0;
	}
	if (now_secs < _global_fail_start || (now_secs - _global_fail_start) >= FAIL_WINDOW_SECS) {
		_global_fail_start = now_secs;
		_global_fails = 0;
	}
	if (s.fail_count >= FAIL_MAX_ATTEMPTS || _global_fails >= GLOBAL_FAIL_MAX) {
		return Pass::Limited;
	}
	if (checkPassword(pw)) {
		s.authed_private = 1;
		s.fail_count = 0;
		return Pass::Ok;
	}
	s.fail_count++;
	_global_fails++;
	return Pass::Bad;
}

const char* BbsEngine::skipSpaces(const char* s)
{
	while (s && (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')) s++;
	return s ? s : "";
}

bool BbsEngine::startsWithCi(const char* s, const char* prefix)
{
	if (!s || !prefix) return false;
	while (*prefix) {
		if (tolower((unsigned char)*s) != tolower((unsigned char)*prefix)) return false;
		s++;
		prefix++;
	}
	return true;
}

void BbsEngine::safeFormat(char* out, size_t cap, const char* text)
{
	size_t c = clampCap(cap);
	if (c == 0) return;
	int n = snprintf(out, c, "%s", text ? text : "");
	finishReply(out, c, n < 0 ? 0 : (size_t)n);
}

uint16_t BbsEngine::activeSessionCount() const
{
	uint16_t n = 0;
	for (int i = 0; i < MAX_SESSIONS; i++) {
		if (_sessions[i].valid) n++;
	}
	return n;
}

Session* BbsEngine::getOrCreateSession(const uint8_t* pubkey, uint32_t now_secs)
{
	int free_slot = -1;
	int lru_slot = 0;
	uint32_t lru_ts = 0xFFFFFFFFu;
	for (int i = 0; i < MAX_SESSIONS; i++) {
		if (_sessions[i].valid) {
			if (memcmp(_sessions[i].pubkey, pubkey, PUBKEY_LEN) == 0) {
				_sessions[i].last_activity = now_secs;
				return &_sessions[i];
			}
			if (_sessions[i].last_activity <= lru_ts) {
				lru_ts = _sessions[i].last_activity;
				lru_slot = i;
			}
		} else if (free_slot < 0) {
			free_slot = i;
		}
	}
	int slot = (free_slot >= 0) ? free_slot : lru_slot;
	Session& s = _sessions[slot];
	s.clear();
	s.valid = 1;
	memcpy(s.pubkey, pubkey, PUBKEY_LEN);
	s.last_activity = now_secs;
	s.req_window_start = now_secs;
	return &s;
}

bool BbsEngine::checkRateLimit(Session& s, uint32_t now_secs)
{
	if (now_secs < s.req_window_start || (now_secs - s.req_window_start) >= RATE_WINDOW_SECS) {
		s.req_window_start = now_secs;
		s.req_count = 1;
		return true;
	}
	if (s.req_count >= RATE_MAX_REQS) {
		return false;
	}
	s.req_count++;
	return true;
}

bool BbsEngine::checkPassword(const char* pw) const
{
	if (!_cfg || !_cfg->password[0] || !pw) return false;
	size_t expected = strlen(_cfg->password);
	size_t got = strlen(pw);
	uint8_t diff = (uint8_t)(expected ^ got);
	size_t n = expected < sizeof(_cfg->password) ? expected : sizeof(_cfg->password);
	for (size_t i = 0; i < n; i++) {
		uint8_t b = (i < got) ? (uint8_t)pw[i] : 0;
		diff |= (uint8_t)((uint8_t)_cfg->password[i] ^ b);
	}
	return diff == 0;
}

bool BbsEngine::canWrite(const Session& s, const UserRecord& u, bool is_sysop) const
{
	if (u.isBanned()) return false;
	if (is_sysop || s.authed_private) return true;
	if (!_cfg) return true;
	return _cfg->access == ACCESS_OPEN;
}

void BbsEngine::maybeQueueMailNotify(const UserRecord& sender, int recipient_idx, uint32_t now_secs,
				     NotifyEvent& notify_out)
{
	UserRecord* rcpt = _store->getUserMut(recipient_idx);
	if (!rcpt || !rcpt->notifyEnabled() || rcpt->isBanned()) return;
	if (rcpt->last_notify != 0 && now_secs >= rcpt->last_notify &&
	    (now_secs - rcpt->last_notify) < NOTIFY_COOLDOWN_SECS) {
		return;
	}
	rcpt->last_notify = now_secs ? now_secs : 1;
	_store->markUsersDirty();
	notify_out.valid = true;
	memcpy(notify_out.to_pub, rcpt->pubkey, PUBKEY_LEN);
	if (rcpt->lang == LANG_EN) {
		snprintf(notify_out.text, sizeof(notify_out.text),
			 "[BBS] New mail from @%s. Send /mail", sender.handle);
	} else {
		snprintf(notify_out.text, sizeof(notify_out.text),
			 "[BBS] Nuevo correo de @%s. Envia /mail", sender.handle);
	}
}

void BbsEngine::maybeQueueGameNotify(const UserRecord& mover, const uint8_t* opponent_pub,
				     bool is_chess, uint32_t match_id, const char* move_str,
				     uint32_t now_secs, NotifyEvent& notify_out)
{
	if (!opponent_pub) return;
	int ridx = _store->findUserByPubKey(opponent_pub);
	UserRecord* rcpt = _store->getUserMut(ridx);
	if (!rcpt || !rcpt->notifyEnabled() || rcpt->isBanned()) return;
	if (rcpt->last_notify != 0 && now_secs >= rcpt->last_notify &&
	    (now_secs - rcpt->last_notify) < NOTIFY_COOLDOWN_SECS) {
		return;
	}
	rcpt->last_notify = now_secs ? now_secs : 1;
	_store->markUsersDirty();
	notify_out.valid = true;
	memcpy(notify_out.to_pub, rcpt->pubkey, PUBKEY_LEN);
	snprintf(notify_out.text, sizeof(notify_out.text),
		 rcpt->lang == LANG_EN ? "[BBS] %s #%u: @%s played %s"
				       : "[BBS] %s #%u: @%s jugo %s",
		 is_chess ? "Chess" : "Checkers", (unsigned)match_id,
		 mover.handle, move_str ? move_str : "");
}

void BbsEngine::handleMessage(const uint8_t* sender_pub, const char* sender_name_hint,
			      uint32_t now_secs, const char* input, const NodeSnapshot& node,
			      bool is_admin_override, char* reply_out, size_t reply_cap,
			      NotifyEvent& notify_out, PendingBotTask* bot_task_out)
{
	notify_out.clear();
	if (bot_task_out) bot_task_out->clear();
	size_t cap = clampCap(reply_cap);
	if (!reply_out || cap == 0) return;
	reply_out[0] = '\0';
	_burst.clear();
	if (!_store || !_cfg || !sender_pub) return;

	int user_idx = _store->upsertUser(sender_pub, sender_name_hint, _cfg->default_lang, now_secs);
	if (user_idx < 0) return;
	UserRecord* u = _store->getUserMut(user_idx);
	if (!u) return;

	bool is_sysop = is_admin_override || u->isSysOp();
	Session* s = getOrCreateSession(sender_pub, now_secs);
	if (!s) return;

	const char* trimmed = skipSpaces(input);
	bool is_b1 = (strncmp(trimmed, "@B1:", 4) == 0);

	if (u->isBanned()) {
		if (is_b1) {
			char seq[12] = "0";
			const char* p = trimmed + 4;
			char cmd[16];
			p = nextColonField(p, cmd, sizeof(cmd));
			nextColonField(p, seq, sizeof(seq));
			formatB1Reply(reply_out, cap, "ERR", seq, 0, 0, "BANNED");
		} else {
			safeFormat(reply_out, cap, tr(u->lang, STR_BANNED));
		}
		return;
	}

	if (!is_sysop && !checkRateLimit(*s, now_secs)) {
		if (is_b1) {
			char cmd[20], seq[12];
			const char* fields = nextColonField(trimmed + 4, cmd, sizeof(cmd));
			nextColonField(fields, seq, sizeof(seq));
			formatB1Reply(reply_out, cap, "ERR", seq, 0, 0, "RATE_LIMIT");
		} else {
			safeFormat(reply_out, cap, tr(u->lang, STR_RATE_LIMIT));
		}
		return;
	}

	if (is_b1) {
		handleClientB1(*s, *u, user_idx, now_secs, trimmed, node, is_sysop,
			       reply_out, cap, notify_out, bot_task_out);
	} else {
		handleText(*s, *u, user_idx, now_secs, trimmed, node, is_sysop,
			   reply_out, cap, notify_out);
	}
}

/* ── TEXT Mode Renderers ────────────────────────────────────────────── */

void BbsEngine::renderMainMenu(Session& s, const UserRecord& u, char* reply, size_t cap)
{
	s.menu_state = MENU_ROOT;
	uint16_t unread = _store->countUnreadMail(u.pubkey);
#ifndef CONFIG_ZEPHCORE_BBS_LITE
	uint16_t turns = _store->countPendingTurns(u.pubkey);
	char hdr[64];
	snprintf(hdr, sizeof(hdr), tr(u.lang, STR_MENU_HDR), (unsigned)unread, (unsigned)turns);

	int n = 0;
	if (_cfg->motd[0]) {
		n = snprintf(reply, cap, "%s\n%s\n%s\n%s\n%s",
			     hdr, _cfg->motd,
			     tr(u.lang, STR_MENU_L1),
			     tr(u.lang, STR_MENU_L2),
			     tr(u.lang, STR_MENU_L3));
		/* If MOTD makes the menu overflow 150B, fall back to compact header. */
		if (n < 0 || (size_t)n >= cap) {
			n = snprintf(reply, cap, "%s\n%s\n%s\n%s",
				     hdr, tr(u.lang, STR_MENU_L1),
				     tr(u.lang, STR_MENU_L2), tr(u.lang, STR_MENU_L3));
		}
	} else {
		n = snprintf(reply, cap, "%s\n%s\n%s\n%s",
			     hdr, tr(u.lang, STR_MENU_L1),
			     tr(u.lang, STR_MENU_L2), tr(u.lang, STR_MENU_L3));
	}
#else
	int n = snprintf(reply, cap, "BBS Lite (%u)\n%s\n%s", (unsigned)unread,
			 u.lang == LANG_EN ? "1 Boards 2 Mail 0 Users" : "1 Tablones 2 Correo 0 Usuarios",
			 _cfg->motd);
#endif
	finishReply(reply, cap, n < 0 ? 0 : (size_t)n);
}

namespace {

constexpr unsigned BOARDS_PER_PAGE = 4;

unsigned boardPage(const BbsStore& store, unsigned requested, unsigned& pages)
{
	const unsigned count = store.countBoards();
	pages = count ? 1 + (count - 1) / BOARDS_PER_PAGE : 1;
	return requested == 0 ? 1 : (requested > pages ? pages : requested);
}

} // namespace

void BbsEngine::renderBoards(Session& s, const UserRecord& u, unsigned requested, char* reply, size_t cap)
{
	s.menu_state = MENU_BOARDS;
	unsigned pages;
	s.page = boardPage(*_store, requested, pages);
	if (!_store->countBoards()) {
		safeFormat(reply, cap, tr(u.lang, STR_EMPTY));
		return;
	}
	int n = snprintf(reply, cap, "%s %u/%u (n/p)\n",
			 u.lang == LANG_EN ? "Boards" : "Tablones", (unsigned)s.page, pages);
	size_t used = n < 0 ? 0 : (size_t)n;
	const unsigned first = (s.page - 1) * BOARDS_PER_PAGE;
	unsigned pos = 0;
	for (int i = 0; i < MAX_BOARDS; ++i) {
		const auto* b = _store->getBoard(i);
		if (!b || pos++ < first) continue;
		if (pos > first + BOARDS_PER_PAGE) break;
		char line[32];
		int l = snprintf(line, sizeof(line), "%u.%s%s(%u) ",
				 (unsigned)b->id, b->name, _store->sharedBoardId(b->id) ? "*" : "",
				 (unsigned)b->post_count);
		appendItem(reply, cap, used, line, l, sizeof(line));
	}
	finishReply(reply, cap, used);
}

void BbsEngine::renderBoardPosts(Session& s, const UserRecord& u, uint8_t board_id, uint16_t page,
				 char* reply, size_t cap)
{
	int bidx = _store->findBoardIndex(board_id);
	if (bidx < 0) {
		safeFormat(reply, cap, tr(u.lang, STR_POST_ERR));
		return;
	}
	const BoardMeta* b = _store->getBoard(bidx);
	BoardPost posts[2];
	int total_posts = 0;
	int total_pages = 1;
	int got = _store->listPostsPage(board_id, page, 2, posts, total_posts, total_pages);
	if (page < 1) page = 1;
	if (page > total_pages) page = (uint16_t)total_pages;

	s.menu_state = MENU_BOARD_POSTS;
	s.active_board = board_id;
	s.page = page;

	if (got == 0) {
		int n = snprintf(reply, cap, "[%s%s] %s", b->name, _store->sharedBoardId(board_id) ? " *" : "", tr(u.lang, STR_EMPTY));
		finishReply(reply, cap, n < 0 ? 0 : (size_t)n);
		return;
	}

	size_t used = 0;
	int n = snprintf(reply, cap, "[%s%s %d/%d]\n", b->name, _store->sharedBoardId(board_id) ? " *" : "", (int)page, total_pages);
	used = n < 0 ? 0 : (size_t)n;

	for (int i = 0; i < got; i++) {
		char text[41];
		copyText(posts[i].text, text, sizeof(text));
		char line[80];
		int l = snprintf(line, sizeof(line), "%s#%u @%s: %s\n",
				 posts[i].pinned ? "*" : "",
				 (unsigned)posts[i].seq,
				 posts[i].author_name,
				 text);
		appendItem(reply, cap, used, line, l, sizeof(line));
	}
	finishReply(reply, cap, used);
}

void BbsEngine::renderInbox(Session& s, const UserRecord& u, uint16_t page, char* reply, size_t cap)
{
	MailRecord mail[2];
	int total_mail = 0;
	int total_pages = 1;
	int got = _store->listInboxPage(u.pubkey, page, 2, mail, total_mail, total_pages);
	if (page < 1) page = 1;
	if (page > total_pages) page = (uint16_t)total_pages;
	s.menu_state = MENU_MAIL;
	s.page = page;

	if (got == 0) {
		safeFormat(reply, cap, tr(u.lang, STR_EMPTY));
		return;
	}

	int n = snprintf(reply, cap, "Mail %d/%d (/mread #):\n", (int)page, total_pages);
	size_t used = n < 0 ? 0 : (size_t)n;
	for (int i = 0; i < got; i++) {
		char text[37];
		copyText(mail[i].text, text, sizeof(text));
		char line[76];
		int l = snprintf(line, sizeof(line), "#%u%s @%s: %s\n",
				 (unsigned)mail[i].id,
				 mail[i].unread ? "*" : "",
				 mail[i].from_name,
				 text);
		appendItem(reply, cap, used, line, l, sizeof(line));
	}
	finishReply(reply, cap, used);
}

void BbsEngine::renderNode(const UserRecord& u, const NodeSnapshot& node, char* reply, size_t cap)
{
	int snr_t = zcmd::snrTenths(node.caller_snr_x4);
	int snr_whole = snr_t / 10;
	int snr_frac = snr_t < 0 ? (-snr_t % 10) : (snr_t % 10);

	char env[48] = "";
	if (node.has_env_temp) {
		int t = node.env_temp_x10;
		snprintf(env, sizeof(env), " T:%d.%dC", t / 10, t < 0 ? (-t % 10) : (t % 10));
	} else if (node.has_mcu_temp) {
		int t = node.mcu_temp_x10;
		snprintf(env, sizeof(env), " MCU:%d.%dC", t / 10, t < 0 ? (-t % 10) : (t % 10));
	}

	char gps_buf[32] = "";
	if (node.has_gps) {
		snprintf(gps_buf, sizeof(gps_buf), " GPS:%.2f,%.2f", node.lat, node.lon);
	}

	int n = snprintf(reply, cap,
			 "%s\nBat:%umV%s%s\nNb:%u Up:%us\n%s:%s%d.%ddB %ddBm h:%u",
			 node.node_name[0] ? node.node_name : "Repeater",
			 (unsigned)node.batt_mv, env, gps_buf,
			 (unsigned)node.neighbors_count, (unsigned)node.uptime_secs,
			 u.lang == LANG_EN ? "Link" : "Senal",
			 (snr_t < 0 && snr_whole == 0) ? "-" : "",
			 snr_whole, snr_frac, (int)node.caller_rssi, (unsigned)node.caller_hops);
	finishReply(reply, cap, n < 0 ? 0 : (size_t)n);
}

#ifndef CONFIG_ZEPHCORE_BBS_LITE
void BbsEngine::renderWall(Session& s, const UserRecord& u, uint16_t page, char* reply, size_t cap)
{
	WallEntry entries[2];
	int total = 0;
	int total_pages = 1;
	int got = _store->listWallPage(page, 2, entries, total, total_pages);
	if (page < 1) page = 1;
	if (page > total_pages) page = (uint16_t)total_pages;
	s.menu_state = MENU_WALL;
	s.page = page;

	if (got == 0) {
		int n = snprintf(reply, cap, "%s (/wall <txt>, /polls)", tr(u.lang, STR_EMPTY));
		finishReply(reply, cap, n < 0 ? 0 : (size_t)n);
		return;
	}
	int n = snprintf(reply, cap, "Wall %d/%d (/wall txt, /polls):\n", (int)page, total_pages);
	size_t used = n < 0 ? 0 : (size_t)n;
	for (int i = 0; i < got; i++) {
		char text[41];
		copyText(entries[i].text, text, sizeof(text));
		char line[64];
		int l = snprintf(line, sizeof(line), "@%s: %s\n", entries[i].author_name, text);
		appendItem(reply, cap, used, line, l, sizeof(line));
	}
	finishReply(reply, cap, used);
}

void BbsEngine::renderPolls(Session& s, const UserRecord& u, char* reply, size_t cap)
{
	s.menu_state = MENU_POLLS;
	const PollRecord* latest = _store->latestPoll();
	if (!latest) {
		safeFormat(reply, cap, tr(u.lang, STR_EMPTY));
		return;
	}
	/* Show latest poll concisely in 1 packet. */
	const PollRecord& p = *latest;
	char question[57];
	copyText(p.question, question, sizeof(question));
	int n = snprintf(reply, cap, "Poll #%u: %s\n", (unsigned)p.id, question);
	size_t used = n < 0 ? 0 : (size_t)n;
	for (uint8_t i = 0; i < p.option_count; i++) {
		char opt[36];
		int l = snprintf(opt, sizeof(opt), "%u)%s(%u) ",
				 (unsigned)(i + 1), p.options[i].label, (unsigned)p.options[i].votes);
		appendItem(reply, cap, used, opt, l, sizeof(opt));
	}
	finishReply(reply, cap, used);
}

void BbsEngine::renderBulletins(Session& s, const UserRecord& u, char* reply, size_t cap)
{
	s.menu_state = MENU_INFO;
	const int cnt = _store->bulletinCount();
	if (cnt == 0) {
		safeFormat(reply, cap, tr(u.lang, STR_EMPTY));
		return;
	}
	int n = snprintf(reply, cap, "%s\n",
			 u.lang == LANG_EN ? "Info (/info #):" : "Info (/info #):");
	size_t used = n < 0 ? 0 : (size_t)n;
	for (int i = 0; i < cnt; i++) {
		char line[36];
		const BulletinRecord* b = _store->bulletinAt(i);
		int l = snprintf(line, sizeof(line), "%u.%s ", (unsigned)b->id, b->title);
		appendItem(reply, cap, used, line, l, sizeof(line));
	}
	finishReply(reply, cap, used);
}

#endif
void BbsEngine::renderWho(Session& s, const UserRecord& u, uint16_t page, char* reply, size_t cap)
{
	int idxs[4];
	int total_pages = 1;
	int got = _store->listUsersPage(page, 4, idxs, total_pages);
	if (page < 1) page = 1;
	if (page > total_pages) page = (uint16_t)total_pages;
	s.menu_state = MENU_WHO;
	s.page = page;

	if (got == 0) {
		safeFormat(reply, cap, tr(u.lang, STR_EMPTY));
		return;
	}
	int n = snprintf(reply, cap, "Who %d/%d (%d tot):\n",
			 (int)page, total_pages, _store->countUsers());
	size_t used = n < 0 ? 0 : (size_t)n;
	for (int i = 0; i < got; i++) {
		const UserRecord* rec = _store->getUser(idxs[i]);
		if (!rec) continue;
		char line[40];
		int l = snprintf(line, sizeof(line), "@%s%s ",
				 rec->handle, rec->isSysOp() ? "*" : "");
		appendItem(reply, cap, used, line, l, sizeof(line));
	}
	finishReply(reply, cap, used);
}

static void formatHexPrefix(const uint8_t* pub, size_t bytes, char* out, size_t cap)
{
	static constexpr char kHex[] = "0123456789abcdef";
	size_t w = 0;
	for (size_t i = 0; i < bytes && w + 2 < cap; i++) {
		out[w++] = kHex[pub[i] >> 4];
		out[w++] = kHex[pub[i] & 0x0f];
	}
	if (cap > 0) out[w] = '\0';
}

static const char* roomAccessShort(uint8_t access)
{
	if (access == ACCESS_READ_ONLY) return "ro";
	if (access == ACCESS_PRIVATE) return "priv";
	return "open";
}

void BbsEngine::renderRoom(Session& s, const UserRecord& u, bool is_sysop, uint16_t page,
			   char* reply, size_t cap)
{
	RoomInfo info{};
	if (!_room_bridge || !_room_bridge->getInfo(info) || !info.available) {
		safeFormat(reply, cap, tr(u.lang, STR_ROOM_OFF));
		return;
	}
	if (!_room_bridge->canRead(u.pubkey, s.room_authed != 0, is_sysop)) {
		safeFormat(reply, cap, tr(u.lang, STR_ROOM_AUTH));
		return;
	}
	if (page < 1) page = 1;
	RoomPostView posts[2];
	int total = 0;
	int got = _room_bridge->listPosts(0, page, 2, posts, total);
	int total_pages = total > 0 ? (total + 1) / 2 : 1;
	if (page > total_pages) {
		page = (uint16_t)total_pages;
		got = _room_bridge->listPosts(0, page, 2, posts, total);
	}
	s.menu_state = MENU_ROOM;
	s.page = page;

	if (got <= 0) {
		int n = snprintf(reply, cap, "[%s] %s", info.name, tr(u.lang, STR_ROOM_EMPTY));
		finishReply(reply, cap, n < 0 ? 0 : (size_t)n);
		return;
	}
	int n = snprintf(reply, cap, "[%s %d/%d]\n", info.name, (int)page, total_pages);
	size_t used = n < 0 ? 0 : (size_t)n;
	/* The posts of a page share what the title leaves of the reply: cut, never drop. */
	for (int i = 0; i < got && cap > used; i++) {
		char txt[44];
		char line[76];
		const size_t share = (cap - used - 1) / (size_t)(got - i);
		const size_t meta = strlen(posts[i].author_name) + 4;  /* "@", ": " and "\n" */
		const size_t fits = share > meta ? share - meta + 1 : 1;
		copyText(posts[i].text, txt, fits < sizeof(txt) ? fits : sizeof(txt));
		int l = snprintf(line, sizeof(line), "@%s: %s\n", posts[i].author_name, txt);
		appendItem(reply, cap, used, line, l, sizeof(line));
	}
	finishReply(reply, cap, used);
}

void BbsEngine::renderRooms(const UserRecord& u, uint32_t now_secs, char* reply, size_t cap)
{
	RoomInfo local{};
	const bool has_local = _room_bridge && _room_bridge->getInfo(local) && local.available;
	RoomDirEntry entries[3];
	int remote_tot = 0;
	int got = _room_bridge ? _room_bridge->listKnownRooms(1, 3, entries, remote_tot) : 0;

	if (!has_local && got <= 0) {
		safeFormat(reply, cap, tr(u.lang, STR_ROOMS_EMPTY));
		return;
	}
	int n = snprintf(reply, cap, "Rooms (%d):\n", (has_local ? 1 : 0) + remote_tot);
	size_t used = n < 0 ? 0 : (size_t)n;
	/* The rooms share what the title leaves of the reply: a long name is cut, never its room. */
	auto addRoom = [&](const char* mark, const char* name, const char* tail, int left) {
		const size_t share = cap > used ? (cap - used - 1) / (size_t)left : 0;
		const size_t meta = strlen(mark) + strlen(tail);
		const size_t fits = share > meta ? share - meta + 1 : 1;
		char cut[ROOM_NAME_MAX + 1];
		copyText(name, cut, fits < sizeof(cut) ? fits : sizeof(cut));
		char line[80];
		int l = snprintf(line, sizeof(line), "%s%s%s", mark, cut, tail);
		appendItem(reply, cap, used, line, l, sizeof(line));
	};
	if (has_local) {
		char pk[9], tail[16];
		formatHexPrefix(local.pubkey, 4, pk, sizeof(pk));
		snprintf(tail, sizeof(tail), " [%s]\n", pk);
		addRoom("*", local.name, tail, got + 1);
	}
	for (int i = 0; i < got; i++) {
		char pk[9];
		formatHexPrefix(entries[i].pubkey, 4, pk, sizeof(pk));
		uint32_t age_m = (now_secs >= entries[i].last_heard)
				 ? (now_secs - entries[i].last_heard) / 60 : 0;
		char tail[40];
		snprintf(tail, sizeof(tail), " [%s] %uh %um\n", pk, (unsigned)entries[i].hops, (unsigned)age_m);
		addRoom("", entries[i].name, tail, got - i);
	}
	finishReply(reply, cap, used);
}

/* ── SysOp DM Commands ──────────────────────────────────────────────── */

bool BbsEngine::handleSysOpText(UserRecord& u, uint32_t now_secs, const char* args,
				char* reply, size_t cap)
{
	char sub[16];
	const char* rest = nextToken(args, sub, sizeof(sub));

	if (strcmp(sub, "ban") == 0 || strcmp(sub, "unban") == 0) {
		char target[32];
		nextToken(rest, target, sizeof(target));
		int tidx = _store->findUserByHandle(target);
		if (tidx < 0) tidx = _store->findUserByHexPrefix(target);
		if (tidx < 0) {
			safeFormat(reply, cap, tr(u.lang, STR_USER_NOT_FOUND));
			return true;
		}
		const UserRecord* tu = _store->getUser(tidx);
		_store->setBanned(tu->pubkey, PUBKEY_LEN, strcmp(sub, "ban") == 0);
		safeFormat(reply, cap, tr(u.lang, STR_SYSOP_OK));
		return true;
	}
	if (strcmp(sub, "del") == 0 || strcmp(sub, "pin") == 0) {
		char btok[12], stok[12];
		const char* r2 = nextToken(rest, btok, sizeof(btok));
		nextToken(r2, stok, sizeof(stok));
		uint8_t bid = 0;
		uint32_t seq = 0;
		if (!parseId8(btok, bid) || !parseU32(stok, seq)) {
			safeFormat(reply, cap, tr(u.lang, STR_BAD_CMD));
			return true;
		}
		if (strcmp(sub, "del") == 0) {
			safeFormat(reply, cap,
				   _store->deletePost(bid, seq) ? tr(u.lang, STR_SYSOP_OK)
									 : tr(u.lang, STR_POST_ERR));
		} else {
			bool pinned = false;
			if (_store->togglePin(bid, seq, pinned)) {
				int n = snprintf(reply, cap, "Pin #%u: %s", (unsigned)seq, pinned ? "ON" : "OFF");
				finishReply(reply, cap, n < 0 ? 0 : (size_t)n);
			} else {
				safeFormat(reply, cap, tr(u.lang, STR_POST_ERR));
			}
		}
		return true;
	}
	if (strcmp(sub, "board") == 0) {
		int id = _store->addBoard(skipSpaces(rest));
		if (id > 0) {
			int n = snprintf(reply, cap, "Board #%d OK", id);
			finishReply(reply, cap, n < 0 ? 0 : (size_t)n);
		} else {
			safeFormat(reply, cap, tr(u.lang, STR_POST_ERR));
		}
		return true;
	}
#ifndef CONFIG_ZEPHCORE_BBS_LITE
	if (strcmp(sub, "poll") == 0) {
		/* Format: question|opt1|opt2[|opt3|opt4] */
		char buf[140];
		snprintf(buf, sizeof(buf), "%s", skipSpaces(rest));
		char* parts[1 + POLL_MAX_OPTIONS] = {};
		int count = 0;
		char* cur = buf;
		while (cur && count < (1 + POLL_MAX_OPTIONS)) {
			parts[count++] = cur;
			char* bar = strchr(cur, '|');
			if (!bar) break;
			*bar = '\0';
			cur = bar + 1;
		}
		if (count < 3) {
			safeFormat(reply, cap, tr(u.lang, STR_POLL_ERR));
			return true;
		}
		const char* opts[POLL_MAX_OPTIONS];
		for (int i = 1; i < count; i++) opts[i - 1] = parts[i];
		uint32_t pid = _store->createPoll(parts[0], opts, (uint8_t)(count - 1), now_secs);
		if (pid > 0) {
			int n = snprintf(reply, cap, "Poll #%u OK", (unsigned)pid);
			finishReply(reply, cap, n < 0 ? 0 : (size_t)n);
		} else {
			safeFormat(reply, cap, tr(u.lang, STR_POLL_ERR));
		}
		return true;
	}
	if (strcmp(sub, "bul") == 0) {
		/* Format: key|title|body */
		char buf[140];
		snprintf(buf, sizeof(buf), "%s", skipSpaces(rest));
		char* k = buf;
		char* t = strchr(k, '|');
		if (!t) { safeFormat(reply, cap, tr(u.lang, STR_BAD_CMD)); return true; }
		*t++ = '\0';
		char* b = strchr(t, '|');
		if (!b) { safeFormat(reply, cap, tr(u.lang, STR_BAD_CMD)); return true; }
		*b++ = '\0';
		safeFormat(reply, cap,
			   _store->setBulletin(k, t, b, now_secs) ? tr(u.lang, STR_SYSOP_OK)
								  : tr(u.lang, STR_BAD_CMD));
		return true;
	}
#endif
	safeFormat(reply, cap, tr(u.lang, STR_BAD_CMD));
	return true;
}

/* ── TEXT Mode Command Router ───────────────────────────────────────── */

void BbsEngine::handleText(Session& s, UserRecord& u, int user_idx, uint32_t now_secs,
			   const char* input, const NodeSnapshot& node, bool is_sysop,
			   char* reply, size_t cap, NotifyEvent& notify_out)
{
	s.mode = MODE_TEXT;

	/* /pass <pw> is allowed even when private-locked. */
	if (startsWithCi(input, "/pass ")) {
		switch (tryPassword(s, skipSpaces(input + 6), now_secs)) {
		case Pass::Ok:
			safeFormat(reply, cap, tr(u.lang, STR_PASS_OK));
			break;
		case Pass::Bad:
			safeFormat(reply, cap, tr(u.lang, STR_PASS_BAD));
			break;
		default:
			safeFormat(reply, cap, tr(u.lang, STR_RATE_LIMIT));
			break;
		}
		return;
	}

	if (_cfg->access == ACCESS_PRIVATE && !s.authed_private && !is_sysop) {
		safeFormat(reply, cap, tr(u.lang, STR_PRIVATE_LOCK));
		return;
	}

	/* Empty or explicit main menu */
	if (!input[0] || strcmp(input, "/menu") == 0 || strcmp(input, "menu") == 0 ||
	    strcmp(input, "m") == 0 || strcmp(input, "M") == 0 ||
	    strcmp(input, "b") == 0 || strcmp(input, "B") == 0) {
		renderMainMenu(s, u, reply, cap);
		return;
	}

	if (strcmp(input, "?") == 0 || strcmp(input, "help") == 0 ||
	    strcmp(input, "/help") == 0 || strcmp(input, "h") == 0) {
#ifndef CONFIG_ZEPHCORE_BBS_LITE
		int n = snprintf(reply, cap, "%s\n%s", tr(u.lang, STR_HELP_1), tr(u.lang, STR_HELP_2));
#else
		int n = snprintf(reply, cap, "/boards /readpost /post /mail /who /nick /lang");
#endif
		finishReply(reply, cap, n < 0 ? 0 : (size_t)n);
		return;
	}

	/* Paging inside current menu */
	if (strcmp(input, "n") == 0 || strcmp(input, "N") == 0 ||
	    strcmp(input, "p") == 0 || strcmp(input, "P") == 0) {
		bool next = (input[0] == 'n' || input[0] == 'N');
		uint16_t pg = next ? (uint16_t)(s.page + 1) : (s.page > 1 ? (uint16_t)(s.page - 1) : 1);
		switch (s.menu_state) {
		case MENU_BOARDS:
			renderBoards(s, u, pg, reply, cap);
			return;
		case MENU_BOARD_POSTS:
			renderBoardPosts(s, u, s.active_board, pg, reply, cap);
			return;
		case MENU_MAIL:
			renderInbox(s, u, pg, reply, cap);
			return;
#ifndef CONFIG_ZEPHCORE_BBS_LITE
		case MENU_WALL:
			renderWall(s, u, pg, reply, cap);
			return;
#endif
		case MENU_WHO:
			renderWho(s, u, pg, reply, cap);
			return;
		case MENU_ROOM:
			renderRoom(s, u, is_sysop, pg, reply, cap);
			return;
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS
		case MENU_NEWS: {
			int tot = 1;
			s.page = (uint16_t)formatNewsText(_store->feeds().rss, u.lang, now_secs, pg, reply, cap, tot);
			return;
		}
#endif
		default:
			renderMainMenu(s, u, reply, cap);
			return;
		}
	}

	/* Numeric choice inside root or board list */
	uint32_t num = 0;
	if (parseU32(input, num)) {
		uint8_t id8 = 0;
		const bool is_id = toId8(num, id8);
		if (s.menu_state == MENU_BOARDS) {
			if (is_id) {
				renderBoardPosts(s, u, id8, 1, reply, cap);
			} else {
				safeFormat(reply, cap, tr(u.lang, STR_BAD_CMD));
			}
			return;
		}
#ifndef CONFIG_ZEPHCORE_BBS_LITE
		if (s.menu_state == MENU_INFO) {
			const BulletinRecord* bul = is_id ? _store->getBulletin(id8) : nullptr;
			if (bul) {
				int n = snprintf(reply, cap, "[%s] %s", bul->title, bul->body);
				finishReply(reply, cap, n < 0 ? 0 : (size_t)n);
			} else {
				safeFormat(reply, cap, tr(u.lang, STR_EMPTY));
			}
			return;
		}
#endif
		switch (num) {
		case 1: renderBoards(s, u, 1, reply, cap); return;
		case 2: renderInbox(s, u, 1, reply, cap); return;
		case 3: renderNode(u, node, reply, cap); return;
#ifndef CONFIG_ZEPHCORE_BBS_LITE
		case 4: renderWall(s, u, 1, reply, cap); return;
		case 5: renderGamesSummary(u, reply, cap); return;
		case 6: renderBulletins(s, u, reply, cap); return;
		case 7:
			s.menu_state = MENU_ROOT;
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS
			formatFeedsSummaryText(_store->feeds(), u.lang, now_secs, reply, cap);
#else
			safeFormat(reply, cap, tr(u.lang, STR_FEEDS_MSG));
#endif
			return;
#endif
		case 0: renderWho(s, u, 1, reply, cap); return;
		default: break;
		}
	}

	if (startsWithCi(input, "/boards")) {
		renderBoards(s, u, 1, reply, cap);
		return;
	}
	if (startsWithCi(input, "/readpost ") || startsWithCi(input, "/r ")) {
		const char* args = strchr(input, ' ');
		char btok[12], stok[12];
		const char* r2 = nextToken(args ? args + 1 : "", btok, sizeof(btok));
		nextToken(r2, stok, sizeof(stok));
		uint8_t bid = 0;
		uint32_t seq = 0;
		if (!parseId8(btok, bid) || !parseU32(stok, seq)) {
			safeFormat(reply, cap, tr(u.lang, STR_BAD_CMD));
			return;
		}
		BoardPost p;
		if (_store->getPost(bid, seq, p)) {
			int n = snprintf(reply, cap, "#%u @%s: %s", (unsigned)p.seq, p.author_name, p.text);
			finishReply(reply, cap, n < 0 ? 0 : (size_t)n);
		} else {
			safeFormat(reply, cap, tr(u.lang, STR_POST_ERR));
		}
		return;
	}
	if (startsWithCi(input, "/read")) {
		const char* args = skipSpaces(input + 5);
		char btok[12], ptok[12];
		const char* r2 = nextToken(args, btok, sizeof(btok));
		nextToken(r2, ptok, sizeof(ptok));
		uint8_t bid = 1;
		uint32_t pg = 1;
		if (btok[0] && !parseId8(btok, bid)) {
			safeFormat(reply, cap, tr(u.lang, STR_BAD_CMD));
			return;
		}
		if (ptok[0]) parseU32(ptok, pg);
		renderBoardPosts(s, u, bid, (uint16_t)pg, reply, cap);
		return;
	}
	if (startsWithCi(input, "/del ")) {
		char board[12], post[12];
		const char* rest = nextToken(input + 5, board, sizeof(board));
		const char* tail = nextToken(rest, post, sizeof(post));
		uint8_t bid = 0;
		uint32_t seq = 0;
		if (!canWrite(s, u, is_sysop)) {
			safeFormat(reply, cap, tr(u.lang, STR_READ_ONLY));
		} else if (*tail || !parseId8(board, bid) || !parseU32(post, seq)) {
			safeFormat(reply, cap, tr(u.lang, STR_BAD_CMD));
		} else if (_store->deletePost(bid, seq, u.pubkey)) {
			safeFormat(reply, cap, "OK");
		} else {
			safeFormat(reply, cap, tr(u.lang, STR_POST_ERR));
		}
		return;
	}
	if (startsWithCi(input, "/post ")) {
		if (!canWrite(s, u, is_sysop)) {
			safeFormat(reply, cap, tr(u.lang, STR_READ_ONLY));
			return;
		}
		char btok[12];
		const char* text = nextToken(input + 6, btok, sizeof(btok));
		uint8_t bid = 0;
		if (!parseId8(btok, bid) || !text[0]) {
			safeFormat(reply, cap, tr(u.lang, STR_POST_ERR));
			return;
		}
		bool ok = false;
		uint32_t seq = _store->addPost(bid, u.pubkey, u.handle, text, now_secs, &ok);
		if (ok) {
			notify_out.new_post = true;
			int n = snprintf(reply, cap, tr(u.lang, STR_POST_OK), (unsigned)seq);
			finishReply(reply, cap, n < 0 ? 0 : (size_t)n);
		} else {
			safeFormat(reply, cap, tr(u.lang, STR_POST_ERR));
		}
		return;
	}
	if (startsWithCi(input, "/mail")) {
		const char* args = skipSpaces(input + 5);
		uint32_t pg = 1;
		if (args[0]) parseU32(args, pg);
		renderInbox(s, u, (uint16_t)pg, reply, cap);
		return;
	}
	if (startsWithCi(input, "/mread ")) {
		uint32_t id = 0;
		if (!parseU32(skipSpaces(input + 7), id)) {
			safeFormat(reply, cap, tr(u.lang, STR_MAIL_NOT_FOUND));
			return;
		}
		MailRecord m;
		if (_store->readMail(u.pubkey, id, m)) {
			int n = snprintf(reply, cap, "#%u @%s: %s", (unsigned)m.id, m.from_name, m.text);
			finishReply(reply, cap, n < 0 ? 0 : (size_t)n);
		} else {
			safeFormat(reply, cap, tr(u.lang, STR_MAIL_NOT_FOUND));
		}
		return;
	}
	if (startsWithCi(input, "/delmail ")) {
		uint32_t id = 0;
		if (!parseU32(skipSpaces(input + 9), id) || !_store->deleteMail(u.pubkey, id)) {
			safeFormat(reply, cap, tr(u.lang, STR_MAIL_NOT_FOUND));
			return;
		}
		int n = snprintf(reply, cap, tr(u.lang, STR_MAIL_DEL_OK), (unsigned)id);
		finishReply(reply, cap, n < 0 ? 0 : (size_t)n);
		return;
	}
	if (startsWithCi(input, "/send ")) {
		if (!canWrite(s, u, is_sysop)) {
			safeFormat(reply, cap, tr(u.lang, STR_READ_ONLY));
			return;
		}
		char target[32];
		const char* body = nextToken(input + 6, target, sizeof(target));
		if (!target[0] || !body[0]) {
			safeFormat(reply, cap, tr(u.lang, STR_BAD_CMD));
			return;
		}
		int ridx = _store->findUserByHandle(target);
		if (ridx < 0) ridx = _store->findUserByHexPrefix(target);
		const UserRecord* rcpt = _store->getUser(ridx);
		if (!rcpt) {
			safeFormat(reply, cap, tr(u.lang, STR_USER_NOT_FOUND));
			return;
		}
		MailError err;
		uint32_t id = _store->sendMail(u.pubkey, u.handle, rcpt->pubkey, body, now_secs,
					       &err, is_sysop);
		if (id == 0) {
			safeFormat(reply, cap, tr(u.lang, err == MailError::Quota ? STR_MAIL_QUOTA :
					       err == MailError::Full ? STR_MAIL_FULL : STR_POST_ERR));
			return;
		}
		maybeQueueMailNotify(u, ridx, now_secs, notify_out);
		int n = snprintf(reply, cap, tr(u.lang, STR_MAIL_SENT), rcpt->handle);
		finishReply(reply, cap, n < 0 ? 0 : (size_t)n);
		return;
	}
	if (startsWithCi(input, "/node")) {
		renderNode(u, node, reply, cap);
		return;
	}
#ifndef CONFIG_ZEPHCORE_BBS_LITE
	if (startsWithCi(input, "/wall")) {
		const char* txt = skipSpaces(input + 5);
		if (!txt[0]) {
			renderWall(s, u, 1, reply, cap);
			return;
		}
		if (!canWrite(s, u, is_sysop)) {
			safeFormat(reply, cap, tr(u.lang, STR_READ_ONLY));
			return;
		}
		const uint32_t id = _store->addWall(u.pubkey, u.handle, txt, now_secs);
		safeFormat(reply, cap, tr(u.lang, id ? STR_WALL_OK : STR_STORE_ERR));
		return;
	}
	if (startsWithCi(input, "/polls")) {
		renderPolls(s, u, reply, cap);
		return;
	}
	if (startsWithCi(input, "/vote ")) {
		if (!canWrite(s, u, is_sysop)) {
			safeFormat(reply, cap, tr(u.lang, STR_READ_ONLY));
			return;
		}
		char ptok[12], otok[12];
		const char* r2 = nextToken(input + 6, ptok, sizeof(ptok));
		nextToken(r2, otok, sizeof(otok));
		uint32_t pid = 0, opt = 0;
		if (!parseU32(ptok, pid) || !parseU32(otok, opt) || opt > 255) {
			safeFormat(reply, cap, tr(u.lang, STR_POLL_ERR));
			return;
		}
		int rc = _store->votePoll(pid, (uint8_t)opt, u.pubkey);
		if (rc == 0) safeFormat(reply, cap, tr(u.lang, STR_POLL_VOTED));
		else if (rc == -2) safeFormat(reply, cap, tr(u.lang, STR_POLL_DUP));
		else if (rc == -3) safeFormat(reply, cap, tr(u.lang, STR_POLL_FULL));
		else if (rc == -4) safeFormat(reply, cap, tr(u.lang, STR_STORE_ERR));
		else safeFormat(reply, cap, tr(u.lang, STR_POLL_ERR));
		return;
	}
	if (startsWithCi(input, "/info")) {
		const char* arg = skipSpaces(input + 5);
		if (!arg[0]) {
			renderBulletins(s, u, reply, cap);
			return;
		}
		uint32_t num = 0;
		uint8_t bid = 0;
		const BulletinRecord* bul = !parseU32(arg, num)  ? _store->getBulletinByKey(arg)
					    : toId8(num, bid)    ? _store->getBulletin(bid)
								 : nullptr;
		if (bul) {
			int n = snprintf(reply, cap, "[%s] %s", bul->title, bul->body);
			finishReply(reply, cap, n < 0 ? 0 : (size_t)n);
		} else {
			safeFormat(reply, cap, tr(u.lang, STR_EMPTY));
		}
		return;
	}
#endif
	if (startsWithCi(input, "/who")) {
		uint32_t pg = 1;
		const char* arg = skipSpaces(input + 4);
		if (arg[0]) parseU32(arg, pg);
		renderWho(s, u, (uint16_t)pg, reply, cap);
		return;
	}
	if (startsWithCi(input, "/rooms")) {
		renderRooms(u, now_secs, reply, cap);
		return;
	}
	if (startsWithCi(input, "/say ")) {
		const char* text = skipSpaces(input + 5);
		RoomInfo info{};
		if (!_room_bridge || !_room_bridge->getInfo(info) || !info.available) {
			safeFormat(reply, cap, tr(u.lang, STR_ROOM_OFF));
			return;
		}
		if (!_room_bridge->canPost(u.pubkey, s.room_authed != 0, is_sysop)) {
			safeFormat(reply, cap, tr(u.lang, info.access == ACCESS_PRIVATE ? STR_ROOM_AUTH : STR_ROOM_RO));
			return;
		}
		uint32_t out_ts = 0;
		switch (_room_bridge->post(u.pubkey, u.handle, text, out_ts)) {
		case RoomPostResult::Ok:
			safeFormat(reply, cap, tr(u.lang, STR_ROOM_POST_OK));
			break;
		case RoomPostResult::RateLimited:
			safeFormat(reply, cap, tr(u.lang, STR_RATE_LIMIT));
			break;
		case RoomPostResult::ReadOnly:
			safeFormat(reply, cap, tr(u.lang, STR_ROOM_RO));
			break;
		case RoomPostResult::AuthRequired:
			safeFormat(reply, cap, tr(u.lang, STR_ROOM_AUTH));
			break;
		default:
			safeFormat(reply, cap, tr(u.lang, STR_BAD_CMD));
			break;
		}
		return;
	}
	if (strcmp(input, "/room") == 0 || startsWithCi(input, "/room ")) {
		const char* arg = startsWithCi(input, "/room ") ? skipSpaces(input + 6) : "";
		if (startsWithCi(arg, "pass ")) {
			if (!_room_bridge) {
				safeFormat(reply, cap, tr(u.lang, STR_ROOM_OFF));
				return;
			}
			const RoomPostResult res = _room_bridge->authenticate(u.pubkey, skipSpaces(arg + 5), now_secs);
			if (res == RoomPostResult::Ok) {
				s.room_authed = 1;
				safeFormat(reply, cap, tr(u.lang, STR_PASS_OK));
			} else if (res == RoomPostResult::RoomOff) {
				safeFormat(reply, cap, tr(u.lang, STR_ROOM_OFF));
			} else if (res == RoomPostResult::RateLimited) {
				safeFormat(reply, cap, tr(u.lang, STR_RATE_LIMIT));
			} else {
				safeFormat(reply, cap, tr(u.lang, STR_PASS_BAD));
			}
			return;
		}
		if (strcmp(arg, "info") == 0) {
			RoomInfo info{};
			if (!_room_bridge || !_room_bridge->getInfo(info) || !info.available) {
				safeFormat(reply, cap, tr(u.lang, STR_ROOM_OFF));
				return;
			}
			char pk[13];
			formatHexPrefix(info.pubkey, 6, pk, sizeof(pk));
			int n = snprintf(reply, cap, "%s [%s] pk=%s posts=%u cli=%u",
					 info.name, roomAccessShort(info.access), pk,
					 (unsigned)info.post_count, (unsigned)info.client_count);
			finishReply(reply, cap, n < 0 ? 0 : (size_t)n);
			return;
		}
		if (startsWithCi(arg, "post ")) {
			const char* text = skipSpaces(arg + 5);
			RoomInfo info{};
			if (!_room_bridge || !_room_bridge->getInfo(info) || !info.available) {
				safeFormat(reply, cap, tr(u.lang, STR_ROOM_OFF));
				return;
			}
			if (!_room_bridge->canPost(u.pubkey, s.room_authed != 0, is_sysop)) {
				safeFormat(reply, cap, tr(u.lang, info.access == ACCESS_PRIVATE ? STR_ROOM_AUTH : STR_ROOM_RO));
				return;
			}
			uint32_t out_ts = 0;
			safeFormat(reply, cap, _room_bridge->post(u.pubkey, u.handle, text, out_ts) == RoomPostResult::Ok
					       ? tr(u.lang, STR_ROOM_POST_OK) : tr(u.lang, STR_BAD_CMD));
			return;
		}
		uint32_t pg = 1;
		if (arg[0]) parseU32(arg, pg);
		renderRoom(s, u, is_sysop, (uint16_t)pg, reply, cap);
		return;
	}
	if (startsWithCi(input, "/nick ")) {
		char nick[HANDLE_MAX + 4];
		nextToken(input + 6, nick, sizeof(nick));
		if (_store->setHandle(user_idx, nick)) {
			int n = snprintf(reply, cap, tr(u.lang, STR_NICK_OK), _store->getUser(user_idx)->handle);
			finishReply(reply, cap, n < 0 ? 0 : (size_t)n);
		} else {
			safeFormat(reply, cap, tr(u.lang, STR_NICK_BAD));
		}
		return;
	}
	if (startsWithCi(input, "/bio ")) {
		_store->setBio(user_idx, skipSpaces(input + 5));
		safeFormat(reply, cap, tr(u.lang, STR_BIO_OK));
		return;
	}
	if (startsWithCi(input, "/lang ")) {
		uint8_t lang = LANG_ES;
		if (!parseLang(skipSpaces(input + 6), lang)) {
			safeFormat(reply, cap, tr(u.lang, STR_BAD_CMD));
			return;
		}
		_store->setLang(user_idx, lang);
		safeFormat(reply, cap, tr(lang, STR_LANG_OK));
		return;
	}
	if (startsWithCi(input, "/notify ")) {
		uint8_t on = 0;
		if (!zcmd::parseOnOff(skipSpaces(input + 8), on)) {
			safeFormat(reply, cap, tr(u.lang, STR_BAD_CMD));
			return;
		}
		_store->setNotify(user_idx, on != 0);
		safeFormat(reply, cap, tr(u.lang, on ? STR_NOTIFY_ON : STR_NOTIFY_OFF));
		return;
	}
	if (startsWithCi(input, "/whoami")) {
		int n = snprintf(reply, cap, "@%s lang=%s notify=%s bio=%s",
				 u.handle, langName(u.lang), u.notifyEnabled() ? "on" : "off",
				 u.bio[0] ? u.bio : "-");
		finishReply(reply, cap, n < 0 ? 0 : (size_t)n);
		return;
	}
#ifndef CONFIG_ZEPHCORE_BBS_LITE
	if (startsWithCi(input, "/games")) {
		renderGamesSummary(u, reply, cap);
		return;
	}
	static const char* const kTextDoors[] = { "/wordle", "/hangman", "/bj", "/trivia" };
	for (const char* cmd : kTextDoors) {
		if (!startsWithCi(input, cmd)) {
			continue;
		}
		if (!canWrite(s, u, is_sysop)) {
			safeFormat(reply, cap, tr(u.lang, STR_READ_ONLY));
			return;
		}
		playDoor(cmd + 1, u, user_idx, now_secs, skipSpaces(input + strlen(cmd)), reply, cap);
		finishReply(reply, cap, strlen(reply));
		return;
	}
	if (startsWithCi(input, "/hof")) {
		const char* arg = skipSpaces(input + 4);
		uint8_t kind = 2;
		if (startsWithCi(arg, "ch")) kind = 0;
		else if (startsWithCi(arg, "ck") || startsWithCi(arg, "da")) kind = 1;
		renderHallOfFame(u, kind, reply, cap);
		return;
	}
#endif
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS
	if (startsWithCi(input, "/feeds")) {
		s.menu_state = MENU_ROOT;
		formatFeedsSummaryText(_store->feeds(), u.lang, now_secs, reply, cap);
		return;
	}
	if (startsWithCi(input, "/weather") || startsWithCi(input, "/meteo") ||
	    startsWithCi(input, "/wx")) {
		s.menu_state = MENU_ROOT;
		formatWeatherText(_store->feeds().weather, u.lang, now_secs, reply, cap);
		return;
	}
	if (startsWithCi(input, "/solar") || startsWithCi(input, "/prop")) {
		s.menu_state = MENU_ROOT;
		formatSolarText(_store->feeds().solar, u.lang, now_secs, reply, cap);
		return;
	}
	if (startsWithCi(input, "/news") || startsWithCi(input, "/rss")) {
		const char* arg = strchr(input, ' ');
		uint32_t pg = 1;
		if (arg && !parseU32(skipSpaces(arg + 1), pg)) pg = 1;
		int tot = 1;
		s.menu_state = MENU_NEWS;
		s.page = (uint16_t)formatNewsText(_store->feeds().rss, u.lang, now_secs, pg, reply, cap, tot);
		return;
	}
#else
	if (startsWithCi(input, "/feeds") || startsWithCi(input, "/weather") || startsWithCi(input, "/meteo") ||
	    startsWithCi(input, "/wx") || startsWithCi(input, "/solar") || startsWithCi(input, "/prop") ||
	    startsWithCi(input, "/news") || startsWithCi(input, "/rss")) {
		safeFormat(reply, cap, tr(u.lang, STR_FEEDS_MSG));
		return;
	}
#endif
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA
	if (startsWithCi(input, "/media")) {
		const char* arg = strchr(input, ' ');
		uint32_t req = 1;
		if (arg && !parseU32(skipSpaces(arg + 1), req)) req = 1;
		int pg = req > MAX_MEDIA_ITEMS ? MAX_MEDIA_ITEMS : (int)req;
		MediaRecord items[2];
		int tot = 0, tot_pg = 1;
		int got = _store->listMediaPage(pg, 2, items, tot, tot_pg);
		if (got == 0) {
			safeFormat(reply, cap, tr(u.lang, STR_EMPTY));
			return;
		}
		int n = snprintf(reply, cap, "Media %d/%d (/art N):\n", pg, tot_pg);
		size_t used = n > 0 ? (size_t)n : 0;
		for (int i = 0; i < got; i++) {
			char line[60];
			int l = snprintf(line, sizeof(line), "#%u[%s] %s (%uB)\n",
					 (unsigned)items[i].id, mediaKindName(items[i].kind),
					 items[i].title, (unsigned)items[i].size_bytes);
			if (l > 0 && used + (size_t)l < cap) {
				memcpy(reply + used, line, (size_t)l);
				used += (size_t)l;
			}
		}
		finishReply(reply, cap, used);
		return;
	}
	if (startsWithCi(input, "/art ")) {
		uint32_t id = 0;
		if (!parseU32(skipSpaces(input + 5), id)) {
			safeFormat(reply, cap, tr(u.lang, STR_BAD_CMD));
			return;
		}
		MediaRecord rec{};
		if (!_store->getMedia(id, rec)) {
			safeFormat(reply, cap, tr(u.lang, STR_EMPTY));
			return;
		}
		if (rec.kind != MEDIA_ANSI) {
			int n = snprintf(reply, cap, "#%u[%s] %uB - use Retro App",
					 (unsigned)rec.id, mediaKindName(rec.kind), (unsigned)rec.size_bytes);
			finishReply(reply, cap, n > 0 ? (size_t)n : 0);
			return;
		}
		char art[144];
		size_t used = 0;
		for (uint16_t c = 0; c < rec.chunk_count && used + 1 < sizeof(art); c++) {
			uint8_t raw[MEDIA_CHUNK_BYTES];
			size_t rlen = 0;
			if (!_store->readMediaChunk(id, c, raw, rlen)) break;
			size_t cp = sizeof(art) - 1 - used;
			if (rlen < cp) cp = rlen;
			memcpy(art + used, raw, cp);
			used += cp;
		}
		art[used] = '\0';
		finishReply(reply, cap, snprintf(reply, cap, "%s", art));
		return;
	}
#endif
	if (startsWithCi(input, "/sys ")) {
		if (!is_sysop) {
			safeFormat(reply, cap, tr(u.lang, STR_SYSOP_ONLY));
			return;
		}
		handleSysOpText(u, now_secs, input + 5, reply, cap);
		return;
	}

	safeFormat(reply, cap, tr(u.lang, STR_BAD_CMD));
}

#ifndef CONFIG_ZEPHCORE_BBS_LITE
bool BbsEngine::playDoor(const char* game, const UserRecord& u, int user_idx, uint32_t now_secs,
			 const char* arg, char* out, size_t cap)
{
	uint16_t pts = 0;
	if (strcmp(game, "wordle") == 0) {
		pts = _doors.handleWordle(u.pubkey, u.lang, now_secs, arg, out, cap);
	} else if (strcmp(game, "hangman") == 0) {
		pts = _doors.handleHangman(u.pubkey, u.lang, now_secs, arg, out, cap);
	} else if (strcmp(game, "bj") == 0) {
		pts = _doors.handleBlackjack(u.pubkey, u.lang, now_secs, arg, out, cap);
	} else if (strcmp(game, "trivia") == 0) {
		pts = _doors.handleTrivia(u.pubkey, u.lang, now_secs, arg, out, cap);
	} else {
		return false;
	}
	_store->addDoorsScore(user_idx, pts, now_secs);
	return true;
}

void BbsEngine::renderGamesSummary(const UserRecord& u, char* reply, size_t cap)
{
	uint16_t turns = _store->countPendingTurns(u.pubkey);
	if (turns > 0) {
		int n = snprintf(reply, cap, "%s (%u %s)",
				 tr(u.lang, STR_GAMES_MSG), (unsigned)turns,
				 u.lang == LANG_EN ? "turn(s)" : "turno(s)");
		finishReply(reply, cap, n < 0 ? 0 : (size_t)n);
	} else {
		safeFormat(reply, cap, tr(u.lang, STR_GAMES_MSG));
	}
}

void BbsEngine::renderHallOfFame(const UserRecord& u, uint8_t kind, char* reply, size_t cap)
{
	(void)u;
	int idxs[4];
	int n = _store->listHallOfFame(idxs, 4, kind);
	const char* label = (kind == 0) ? "HOF Chess" : (kind == 1 ? "HOF Checkers" : "HOF Doors");
	int hdr = snprintf(reply, cap, "%s:\n", label);
	size_t used = hdr > 0 ? (size_t)hdr : 0;
	for (int i = 0; i < n; i++) {
		const UserRecord* rec = _store->getUser(idxs[i]);
		if (!rec) continue;
		uint16_t val = (kind == 0) ? rec->chess_elo : (kind == 1 ? rec->checkers_elo : rec->doors_score);
		char item[32];
		int l = snprintf(item, sizeof(item), "%d.@%s(%u) ", i + 1, rec->handle, (unsigned)val);
		if (l > 0 && used + (size_t)l < cap) {
			memcpy(reply + used, item, (size_t)l);
			used += (size_t)l;
		}
	}
	finishReply(reply, cap, used);
}

bool BbsEngine::runBotTask(const PendingBotTask& task, uint32_t now_secs,
			   char* reply_msg_out, size_t cap)
{
	if (!task.valid || !_store || !reply_msg_out || cap == 0) return false;
	reply_msg_out[0] = '\0';

	if (task.game_kind == GAME_KIND_CHESS) {
		ChessMatch m;
		if (!_store->getChessMatch(task.match_id, m) || !m.valid ||
		    !botToMove(m)) {
			return false;
		}
		char move_uci[8] = {};
		if (!chessComputeBotMove(m, move_uci, sizeof(move_uci))) {
			return false;
		}
		return applyBotMove(task, move_uci, now_secs, reply_msg_out, cap);
	}

	if (task.game_kind == GAME_KIND_CHECKERS) {
		CheckersMatch m;
		if (!_store->getCheckersMatch(task.match_id, m) || !m.valid ||
		    !botToMove(m)) {
			return false;
		}
		char move_str[20] = {};
		if (!checkersComputeBotMove(m, move_str, sizeof(move_str))) {
			return false;
		}
		return applyBotMove(task, move_str, now_secs, reply_msg_out, cap);
	}
	return false;
}

bool BbsEngine::applyBotMove(const PendingBotTask& task, const char* move_str,
			     uint32_t now_secs, char* reply_msg_out, size_t cap)
{
	if (!task.valid || !_store || !move_str || !move_str[0] || !reply_msg_out || cap == 0) {
		return false;
	}
	reply_msg_out[0] = '\0';

	if (task.game_kind == GAME_KIND_CHESS) {
		ChessMatch m;
		if (!_store->getChessMatch(task.match_id, m) || !m.valid ||
		    !botToMove(m)) {
			return false;
		}
		if (!chessApplyUciMove(m, move_str, now_secs)) {
			return false;
		}
		if (!_store->saveChessMatch(m)) return false;
		if (m.status != GAME_ACTIVE) {
			_store->updateMatchElo(m.white_pub, m.black_pub, true, m.status);
		}
		if (task.client_mode) {
			char fen[96];
			chessToFen(m, fen, sizeof(fen));
			char payload[136];
			snprintf(payload, sizeof(payload), "c;%u;%u;%c;%s;%s",
				 (unsigned)m.id, (unsigned)m.status, m.turn ? 'b' : 'w',
				 move_str, fen);
			formatB1Reply(reply_msg_out, cap, "OK", task.seq, 1, 1, payload);
		} else {
			int n = snprintf(reply_msg_out, cap, "[BBS] Chess #%u: Bot %s",
					 (unsigned)m.id, move_str);
			finishReply(reply_msg_out, cap, n < 0 ? 0 : (size_t)n);
		}
		return true;
	}

	if (task.game_kind == GAME_KIND_CHECKERS) {
		CheckersMatch m;
		if (!_store->getCheckersMatch(task.match_id, m) || !m.valid ||
		    !botToMove(m)) {
			return false;
		}
		if (!checkersApplyMove(m, move_str, now_secs)) {
			return false;
		}
		if (!_store->saveCheckersMatch(m)) return false;
		if (m.status != GAME_ACTIVE) {
			_store->updateMatchElo(m.white_pub, m.black_pub, false, m.status);
		}
		if (task.client_mode) {
			char board[36];
			checkersToCompactBoard(m, board, sizeof(board));
			char payload[136];
			snprintf(payload, sizeof(payload), "k;%u;%u;%c;%s;%s",
				 (unsigned)m.id, (unsigned)m.status, m.turn ? 'b' : 'w',
				 move_str, board);
			formatB1Reply(reply_msg_out, cap, "OK", task.seq, 1, 1, payload);
		} else {
			int n = snprintf(reply_msg_out, cap, "[BBS] Checkers #%u: Bot %s",
					 (unsigned)m.id, move_str);
			finishReply(reply_msg_out, cap, n < 0 ? 0 : (size_t)n);
		}
		return true;
	}
	return false;
}

void BbsEngine::queueBotTurn(PendingBotTask* out, uint8_t kind, uint32_t match_id,
			     const uint8_t* player_pub, const char* seq)
{
	if (!out) return;
	out->clear();
	out->valid = true;
	out->game_kind = kind;
	out->match_id = match_id;
	memcpy(out->reply_to_pub, player_pub, PUBKEY_LEN);
	out->client_mode = true;
	snprintf(out->seq, sizeof(out->seq), "%s", seq);
}

#endif
/* ── @B1: Structured Client Protocol ────────────────────────────────── */

void BbsEngine::handleClientB1(Session& s, UserRecord& u, int user_idx, uint32_t now_secs,
			       const char* input, const NodeSnapshot& node, bool is_sysop,
			       char* reply, size_t cap, NotifyEvent& notify_out,
			       PendingBotTask* bot_task_out)
{
	char cmd[20];
	char seq[12];
	const char* p = input + 4;
	p = nextColonField(p, cmd, sizeof(cmd));
	p = nextColonField(p, seq, sizeof(seq));

	if (strcmp(cmd, "PASS") == 0) {
		char pw[20];
		nextColonField(p, pw, sizeof(pw));
		switch (tryPassword(s, pw, now_secs)) {
		case Pass::Ok:
			formatB1Reply(reply, cap, "OK", seq, 1, 1, "authed=1");
			break;
		case Pass::Bad:
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_PASS");
			break;
		default:
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "RATE_LIMIT");
			break;
		}
		return;
	}

	if (_cfg->access == ACCESS_PRIVATE && !s.authed_private && !is_sysop) {
		formatB1Reply(reply, cap, "ERR", seq, 0, 0, "AUTH_REQ");
		return;
	}

	if (strcmp(cmd, "HELLO") == 0) {
		s.mode = MODE_CLIENT_B1;
		uint16_t unread = _store->countUnreadMail(u.pubkey);
#ifndef CONFIG_ZEPHCORE_BBS_LITE
		uint16_t turns = _store->countPendingTurns(u.pubkey);
#else
		uint16_t turns = 0;
#endif
		char motd_clean[44];
		copyField(_cfg->motd, motd_clean, sizeof(motd_clean));
		RoomInfo rinfo{};
		const bool has_rm = _room_bridge && _room_bridge->getInfo(rinfo) && rinfo.available;
		char rm_extra[36] = "";
		if (has_rm) {
			char rpk[13];
			formatHexPrefix(rinfo.pubkey, 6, rpk, sizeof(rpk));
			snprintf(rm_extra, sizeof(rm_extra), ";rm=%s;rmpk=%s",
				 roomAccessShort(rinfo.access), rpk);
		} else {
			snprintf(rm_extra, sizeof(rm_extra), ";rm=0");
		}
		char payload[168];
		snprintf(payload, sizeof(payload),
			 "v=1;lang=%s;acc=%s;mail=%u;turn=%u;b=%d%s;n=%s;m=%s",
			 langName(u.lang), accessName(_cfg->access), (unsigned)unread,
			 (unsigned)turns, _store->countBoards(), rm_extra, u.handle, motd_clean);
		formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
		return;
	}

	if (strcmp(cmd, "NODE") == 0) {
		int snr_t = zcmd::snrTenths(node.caller_snr_x4);
		char payload[128];
		snprintf(payload, sizeof(payload),
			 "n=%s;mv=%u;up=%u;nb=%u;snr=%d.%d;rssi=%d;h=%u",
			 node.node_name, (unsigned)node.batt_mv, (unsigned)node.uptime_secs,
			 (unsigned)node.neighbors_count, snr_t / 10,
			 snr_t < 0 ? (-snr_t % 10) : (snr_t % 10),
			 (int)node.caller_rssi, (unsigned)node.caller_hops);
		formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
		return;
	}

	if (strcmp(cmd, "LIST") == 0) {
		char what[16], pg_tok[12];
		p = nextColonField(p, what, sizeof(what));
		nextColonField(p, pg_tok, sizeof(pg_tok));
		uint32_t pg = 1;
		if (pg_tok[0]) parseU32(pg_tok, pg);

		char payload[136] = "";
		size_t used = 0;
		if (strcmp(what, "boards") == 0) {
			unsigned pages;
			const unsigned page = boardPage(*_store, pg, pages);
			const unsigned first = (page - 1) * BOARDS_PER_PAGE;
			unsigned pos = 0;
			for (int i = 0; i < MAX_BOARDS; ++i) {
				const BoardMeta* b = _store->getBoard(i);
				if (!b || pos++ < first) continue;
				if (pos > first + BOARDS_PER_PAGE) break;
				char name[HANDLE_MAX + 1];
				copyField(b->name, name, sizeof(name));
				char item[32];
				int l = snprintf(item, sizeof(item), "%s%u:%s%s:%u",
						 used ? "|" : "", (unsigned)b->id, name,
						 _store->sharedBoardId(b->id) ? "*" : "",
						 (unsigned)b->post_count);
				appendItem(payload, sizeof(payload), used, item, l, sizeof(item));
			}
			payload[used] = '\0';
			formatB1Reply(reply, cap, "OK", seq, page, pages, payload);
			return;
		}
		if (strcmp(what, "mail") == 0) {
			MailRecord mail[2];
			int total = 0, total_pages = 1;
			int got = _store->listInboxPage(u.pubkey, (int)pg, 2, mail, total, total_pages);
			for (int i = 0; i < got; i++) {
				char txt[32];
				copyField(mail[i].text, txt, sizeof(txt));
				char item[64];
				int l = snprintf(item, sizeof(item), "%s%u%s%s:%s",
						 used ? "|" : "", (unsigned)mail[i].id,
						 mail[i].unread ? "*" : "_",
						 mail[i].from_name, txt);
				appendItem(payload, sizeof(payload), used, item, l, sizeof(item));
			}
			payload[used] = '\0';
			formatB1Reply(reply, cap, "OK", seq, (int)pg, total_pages, payload);
			return;
		}
		if (strcmp(what, "users") == 0) {
			int idxs[4], total_pages = 1;
			int got = _store->listUsersPage((int)pg, 4, idxs, total_pages);
			for (int i = 0; i < got; i++) {
				const UserRecord* rec = _store->getUser(idxs[i]);
				if (!rec) continue;
				char item[28];
				int l = snprintf(item, sizeof(item), "%s%s:%c",
						 used ? "|" : "", rec->handle,
						 rec->isSysOp() ? 's' : '-');
				appendItem(payload, sizeof(payload), used, item, l, sizeof(item));
			}
			payload[used] = '\0';
			formatB1Reply(reply, cap, "OK", seq, (int)pg, total_pages, payload);
			return;
		}
#ifndef CONFIG_ZEPHCORE_BBS_LITE
		if (strcmp(what, "wall") == 0) {
			WallEntry entries[2];
			int total = 0, total_pages = 1;
			int got = _store->listWallPage((int)pg, 2, entries, total, total_pages);
			for (int i = 0; i < got; i++) {
				char txt[36];
				copyField(entries[i].text, txt, sizeof(txt));
				char item[72];
				int l = snprintf(item, sizeof(item), "%s%u@%s:%s",
						 used ? "|" : "", (unsigned)entries[i].id,
						 entries[i].author_name, txt);
				appendItem(payload, sizeof(payload), used, item, l, sizeof(item));
			}
			payload[used] = '\0';
			formatB1Reply(reply, cap, "OK", seq, (int)pg, total_pages, payload);
			return;
		}
		if (strcmp(what, "polls") == 0) {
			const PollRecord* latest = _store->latestPoll();
			if (!latest) {
				formatB1Reply(reply, cap, "OK", seq, 1, 1, "");
				return;
			}
			const int cnt = _store->pollCount();
			const PollRecord& pr = *latest;
			char q[44];
			copyField(pr.question, q, sizeof(q));
			int l = snprintf(payload, sizeof(payload), "%u:%s:", (unsigned)pr.id, q);
			used = l > 0 ? (size_t)l : 0;
			for (uint8_t i = 0; i < pr.option_count; i++) {
				char label[POLL_OPT_MAX + 1];
				copyField(pr.options[i].label, label, sizeof(label));
				char opt[40];
				int ol = snprintf(opt, sizeof(opt), "%s%u=%s(%u)",
						  i ? "," : "", (unsigned)(i + 1),
						  label, (unsigned)pr.options[i].votes);
				appendItem(payload, sizeof(payload), used, opt, ol, sizeof(opt));
			}
			payload[used] = '\0';
			formatB1Reply(reply, cap, "OK", seq, 1, cnt, payload);
			return;
		}
		if (strcmp(what, "bulletins") == 0) {
			const int cnt = _store->bulletinCount();
			for (int i = 0; i < cnt; i++) {
				const BulletinRecord* b = _store->bulletinAt(i);
				char key[BULLETIN_KEY_MAX + 1], title[BULLETIN_TITLE_MAX + 1];
				copyField(b->key, key, sizeof(key));
				copyField(b->title, title, sizeof(title));
				char item[48];
				int l = snprintf(item, sizeof(item), "%s%u:%s:%s",
						 used ? "|" : "", (unsigned)b->id, key, title);
				appendItem(payload, sizeof(payload), used, item, l, sizeof(item));
			}
			payload[used] = '\0';
			formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
			return;
		}
		if (strcmp(what, "games") == 0) {
			ChessMatch cm[4];
			int cn = _store->listChessMatches(u.pubkey, cm, 4);
			for (int i = 0; i < cn; i++) {
				const int side = matchSideOf(cm[i], u.pubkey);
				const bool is_w = (side == 0);
				bool my_turn = (cm[i].status == GAME_ACTIVE) && side == cm[i].turn;
				const char* opp = is_w ? cm[i].black_name : cm[i].white_name;
				char item[36];
				int l = snprintf(item, sizeof(item), "%sc%u%s%s:%u",
						 used ? "|" : "", (unsigned)cm[i].id,
						 my_turn ? "*" : "_", opp, (unsigned)cm[i].status);
				if (l > 0 && used + (size_t)l < sizeof(payload)) {
					memcpy(payload + used, item, (size_t)l);
					used += (size_t)l;
				}
			}
			CheckersMatch km[4];
			int kn = _store->listCheckersMatches(u.pubkey, km, 4);
			for (int i = 0; i < kn; i++) {
				const int side = matchSideOf(km[i], u.pubkey);
				const bool is_w = (side == 0);
				bool my_turn = (km[i].status == GAME_ACTIVE) && side == km[i].turn;
				const char* opp = is_w ? km[i].black_name : km[i].white_name;
				char item[36];
				int l = snprintf(item, sizeof(item), "%sk%u%s%s:%u",
						 used ? "|" : "", (unsigned)km[i].id,
						 my_turn ? "*" : "_", opp, (unsigned)km[i].status);
				if (l > 0 && used + (size_t)l < sizeof(payload)) {
					memcpy(payload + used, item, (size_t)l);
					used += (size_t)l;
				}
			}
			payload[used] = '\0';
			formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
			return;
		}
		if (strcmp(what, "hof") == 0) {
			uint8_t kind = 2;
			if (strcmp(pg_tok, "chess") == 0) kind = 0;
			else if (strcmp(pg_tok, "ck") == 0 || strcmp(pg_tok, "checkers") == 0) kind = 1;
			int idxs[4];
			int n = _store->listHallOfFame(idxs, 4, kind);
			for (int i = 0; i < n; i++) {
				const UserRecord* rec = _store->getUser(idxs[i]);
				if (!rec) continue;
				uint16_t val = (kind == 0) ? rec->chess_elo
							   : (kind == 1 ? rec->checkers_elo : rec->doors_score);
				char item[32];
				int l = snprintf(item, sizeof(item), "%s%s:%u",
						 used ? "|" : "", rec->handle, (unsigned)val);
				if (l > 0 && used + (size_t)l < sizeof(payload)) {
					memcpy(payload + used, item, (size_t)l);
					used += (size_t)l;
				}
			}
			payload[used] = '\0';
			formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
			return;
		}
#endif
		if (strcmp(what, "rooms") == 0) {
			RoomInfo local{};
			const bool has_local = _room_bridge && _room_bridge->getInfo(local) && local.available;
			RoomDirEntry entries[MAX_KNOWN_ROOMS];
			int remote_tot = 0;
			int remote_got = _room_bridge ? _room_bridge->listKnownRooms(1, MAX_KNOWN_ROOMS, entries, remote_tot) : 0;
			int total = (has_local ? 1 : 0) + remote_got;
			/* Two per page: three full names do not fit one reply. */
			int total_pages = total > 0 ? (total + 1) / 2 : 1;
			if (pg < 1) pg = 1;
			if (pg > (uint32_t)total_pages) pg = (uint32_t)total_pages;
			int start = (int)(pg - 1) * 2;
			int end = start + 2;
			for (int idx = start; idx < end && idx < total; idx++) {
				char pk[13];
				char name_clean[ROOM_NAME_MAX + 1];
				char kind = 'R';
				uint32_t age_s = 0;
				uint8_t hops = 0;
				if (has_local && idx == 0) {
					kind = 'L';
					formatHexPrefix(local.pubkey, 6, pk, sizeof(pk));
					copyField(local.name, name_clean, sizeof(name_clean));
				} else {
					const RoomDirEntry& e = entries[idx - (has_local ? 1 : 0)];
					formatHexPrefix(e.pubkey, 6, pk, sizeof(pk));
					copyField(e.name, name_clean, sizeof(name_clean));
					age_s = (now_secs >= e.last_heard) ? (now_secs - e.last_heard) : 0;
					hops = e.hops;
				}
				char item[64];
				int l = snprintf(item, sizeof(item), "%s%c:%s:%s:%u:%u",
						 used ? "|" : "", kind, pk, name_clean,
						 (unsigned)age_s, (unsigned)hops);
				appendItem(payload, sizeof(payload), used, item, l, sizeof(item));
			}
			payload[used] = '\0';
			formatB1Reply(reply, cap, "OK", seq, (int)pg, total_pages, payload);
			return;
		}
		formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_LIST");
		return;
	}

	if (strcmp(cmd, "READ") == 0) {
		char what[16], id_tok[16], sub_tok[12], size_tok[8];
		p = nextColonField(p, what, sizeof(what));
		p = nextColonField(p, id_tok, sizeof(id_tok));
		p = nextColonField(p, sub_tok, sizeof(sub_tok));
		nextColonField(p, size_tok, sizeof(size_tok));
		/* "full": whole texts, in as many PART messages as they need. */
		const bool full = strcmp(size_tok, "full") == 0;
		uint32_t id = 0, sub = 1;
		if (!parseU32(id_tok, id)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_ARG");
			return;
		}
		if (sub_tok[0]) parseU32(sub_tok, sub);

		if (strcmp(what, "board") == 0) {
			BoardPost posts[2];
			int total = 0, total_pages = 1;
			uint8_t board = 0;
			if (!toId8(id, board)) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_ARG");
				return;
			}
			if (full) {
				sendBoardPage(seq, board, (int)sub, now_secs, reply, cap);
				return;
			}
			int got = _store->listPostsPage(board, (int)sub, 2, posts, total, total_pages);
			char payload[136] = "";
			size_t used = 0;
			for (int i = 0; i < got; i++) {
				char txt[40];
				copyField(posts[i].text, txt, sizeof(txt));
				char item[80];
				int l = snprintf(item, sizeof(item), "%s%u%s@%s:%s",
						 used ? "|" : "", (unsigned)posts[i].seq,
						 posts[i].pinned ? "*" : "",
						 posts[i].author_name, txt);
				appendItem(payload, sizeof(payload), used, item, l, sizeof(item));
			}
			payload[used] = '\0';
			formatB1Reply(reply, cap, "OK", seq, (int)sub, total_pages, payload);
			return;
		}
		if (strcmp(what, "mail") == 0) {
			MailRecord m;
			if (!_store->readMail(u.pubkey, id, m)) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_FOUND");
				return;
			}
			char txt[POST_TEXT_MAX + 1];
			copyField(m.text, txt, full ? sizeof(txt) : 108);
			if (full) {
				snprintf(_burst.body(), ReplyBurst::BODY_CAP, "1/1:%u@%s:%s",
					 (unsigned)m.id, m.from_name, txt);
				sendInParts(seq, now_secs, reply, cap);
				return;
			}
			char payload[136];
			snprintf(payload, sizeof(payload), "%u@%s:%.107s", (unsigned)m.id, m.from_name, txt);
			formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
			return;
		}
#ifndef CONFIG_ZEPHCORE_BBS_LITE
		if (strcmp(what, "bulletin") == 0) {
			uint8_t bid = 0;
			const BulletinRecord* bul = toId8(id, bid) ? _store->getBulletin(bid) : nullptr;
			if (!bul) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_FOUND");
				return;
			}
			char title[BULLETIN_TITLE_MAX + 1], body[BULLETIN_BODY_MAX + 1];
			copyField(bul->title, title, sizeof(title));
			copyField(bul->body, body, full ? sizeof(body) : 108);
			if (full) {
				snprintf(_burst.body(), ReplyBurst::BODY_CAP, "1/1:%s:%s", title, body);
				sendInParts(seq, now_secs, reply, cap);
				return;
			}
			char payload[136];
			snprintf(payload, sizeof(payload), "%s:%.107s", title, body);
			formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
			return;
		}
#endif
		formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_ARG");
		return;
	}

	if (strcmp(cmd, "POST_DEL") == 0) {
		char board[12];
		const char* id = nextColonField(p, board, sizeof(board));
		uint8_t bid = 0;
		uint32_t post = 0;
		if (!canWrite(s, u, is_sysop)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "READ_ONLY");
		} else if (!parseId8(board, bid) || !parseU32(id, post)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_ARG");
		} else if (!_store->deletePost(bid, post, u.pubkey)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "POST_ERR");
		} else {
			formatB1Reply(reply, cap, "OK", seq, 1, 1, "deleted");
		}
		return;
	}

	if (strcmp(cmd, "POST") == 0) {
		if (!canWrite(s, u, is_sysop)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "READ_ONLY");
			return;
		}
		char bid_tok[12];
		const char* text = nextColonField(p, bid_tok, sizeof(bid_tok));
		uint8_t bid = 0;
		if (!parseId8(bid_tok, bid) || !text[0]) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_ARG");
			return;
		}
		bool ok = false;
		uint32_t pseq = _store->addPost(bid, u.pubkey, u.handle, text, now_secs, &ok);
		if (!ok) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "POST_ERR");
			return;
		}
		char payload[24];
		notify_out.new_post = true;
		snprintf(payload, sizeof(payload), "seq=%u", (unsigned)pseq);
		formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
		return;
	}

	if (strcmp(cmd, "MAIL_SEND") == 0) {
		if (!canWrite(s, u, is_sysop)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "READ_ONLY");
			return;
		}
		char target[32];
		const char* text = nextColonField(p, target, sizeof(target));
		int ridx = _store->findUserByHandle(target);
		if (ridx < 0) ridx = _store->findUserByHexPrefix(target);
		const UserRecord* rcpt = _store->getUser(ridx);
		if (!rcpt || !text[0]) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_FOUND");
			return;
		}
		MailError err;
		uint32_t mid = _store->sendMail(u.pubkey, u.handle, rcpt->pubkey, text, now_secs,
						&err, is_sysop);
		if (mid == 0) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0,
				      err == MailError::Quota ? "MAIL_QUOTA" :
				      err == MailError::Full ? "MAIL_FULL" : "MAIL_ERR");
			return;
		}
		maybeQueueMailNotify(u, ridx, now_secs, notify_out);
		char payload[24];
		snprintf(payload, sizeof(payload), "id=%u", (unsigned)mid);
		formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
		return;
	}

	if (strcmp(cmd, "MAIL_DEL") == 0) {
		char id_tok[12];
		nextColonField(p, id_tok, sizeof(id_tok));
		uint32_t id = 0;
		if (!parseU32(id_tok, id) || !_store->deleteMail(u.pubkey, id)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_FOUND");
			return;
		}
		formatB1Reply(reply, cap, "OK", seq, 1, 1, "deleted");
		return;
	}

#ifndef CONFIG_ZEPHCORE_BBS_LITE
	if (strcmp(cmd, "WALL_POST") == 0) {
		if (!canWrite(s, u, is_sysop)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "READ_ONLY");
			return;
		}
		if (!p[0]) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_ARG");
			return;
		}
		uint32_t wid = _store->addWall(u.pubkey, u.handle, p, now_secs);
		if (!wid) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "STORE_ERR");
			return;
		}
		char payload[24];
		snprintf(payload, sizeof(payload), "id=%u", (unsigned)wid);
		formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
		return;
	}

	if (strcmp(cmd, "POLL_VOTE") == 0) {
		if (!canWrite(s, u, is_sysop)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "READ_ONLY");
			return;
		}
		char ptok[12], otok[12];
		p = nextColonField(p, ptok, sizeof(ptok));
		nextColonField(p, otok, sizeof(otok));
		uint32_t pid = 0, opt = 0;
		if (!parseU32(ptok, pid) || !parseU32(otok, opt) || opt > 255) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_ARG");
			return;
		}
		int rc = _store->votePoll(pid, (uint8_t)opt, u.pubkey);
		if (rc == 0) formatB1Reply(reply, cap, "OK", seq, 1, 1, "voted");
		else if (rc == -2) formatB1Reply(reply, cap, "ERR", seq, 0, 0, "DUP_OR_CLOSED");
		else if (rc == -3) formatB1Reply(reply, cap, "ERR", seq, 0, 0, "POLL_FULL");
		else if (rc == -4) formatB1Reply(reply, cap, "ERR", seq, 0, 0, "STORE_ERR");
		else formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_FOUND");
		return;
	}

#endif
	if (strcmp(cmd, "PROFILE") == 0) {
		char key[12];
		const char* val = nextColonField(p, key, sizeof(key));
		if (strcmp(key, "nick") == 0) {
			formatB1Reply(reply, cap,
				      _store->setHandle(user_idx, val) ? "OK" : "ERR",
				      seq, 1, 1, _store->getUser(user_idx)->handle);
			return;
		}
		if (strcmp(key, "bio") == 0) {
			_store->setBio(user_idx, val);
			formatB1Reply(reply, cap, "OK", seq, 1, 1, "bio");
			return;
		}
		if (strcmp(key, "lang") == 0) {
			uint8_t lang = LANG_ES;
			if (!parseLang(val, lang)) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_LANG");
				return;
			}
			_store->setLang(user_idx, lang);
			formatB1Reply(reply, cap, "OK", seq, 1, 1, langName(lang));
			return;
		}
		if (strcmp(key, "notify") == 0) {
			uint8_t on = 0;
			if (!zcmd::parseOnOff(val, on)) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_ARG");
				return;
			}
			_store->setNotify(user_idx, on != 0);
			formatB1Reply(reply, cap, "OK", seq, 1, 1, on ? "on" : "off");
			return;
		}
		formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_ARG");
		return;
	}

#ifndef CONFIG_ZEPHCORE_BBS_LITE
	if (strcmp(cmd, "GAME_NEW") == 0) {
		if (!canWrite(s, u, is_sysop)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "READ_ONLY");
			return;
		}
		char kind_tok[12], opp_tok[24], side_tok[8];
		p = nextColonField(p, kind_tok, sizeof(kind_tok));
		p = nextColonField(p, opp_tok, sizeof(opp_tok));
		nextColonField(p, side_tok, sizeof(side_tok));

		bool is_chess = (strcmp(kind_tok, "chess") == 0 || strcmp(kind_tok, "c") == 0);
		bool is_ck = (strcmp(kind_tok, "checkers") == 0 || strcmp(kind_tok, "ck") == 0 || strcmp(kind_tok, "k") == 0);
		if (!is_chess && !is_ck) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_GAME");
			return;
		}

		bool vs_bot = (strcmp(opp_tok, "bot") == 0 || strcmp(opp_tok, "@bot") == 0);
		bool user_white = (side_tok[0] != 'b' && side_tok[0] != 'B');
		uint8_t bot_pub[PUBKEY_LEN] = {};
		const uint8_t* opp_pub = bot_pub;
		const char* opp_name = "Bot";
		if (!vs_bot) {
			int ridx = _store->findUserByHandle(opp_tok);
			if (ridx < 0) ridx = _store->findUserByHexPrefix(opp_tok);
			const UserRecord* opp = _store->getUser(ridx);
			if (!opp || memcmp(opp->pubkey, u.pubkey, PUBKEY_LEN) == 0) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_OPP");
				return;
			}
			opp_pub = opp->pubkey;
			opp_name = opp->handle;
		}

		const uint8_t* w_pub = user_white ? u.pubkey : opp_pub;
		const char* w_name = user_white ? u.handle : opp_name;
		const uint8_t* b_pub = user_white ? opp_pub : u.pubkey;
		const char* b_name = user_white ? opp_name : u.handle;

		uint32_t mid = is_chess
			? _store->createChessMatch(w_pub, w_name, b_pub, b_name, vs_bot, !user_white, now_secs)
			: _store->createCheckersMatch(w_pub, w_name, b_pub, b_name, vs_bot, !user_white, now_secs);
		if (mid == 0) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "CREATE_ERR");
			return;
		}
		if (vs_bot && !user_white) {
			queueBotTurn(bot_task_out, is_chess ? GAME_KIND_CHESS : GAME_KIND_CHECKERS, mid, u.pubkey, seq);
		}
		if (!vs_bot) {
			maybeQueueGameNotify(u, opp_pub, is_chess, mid, "NEW", now_secs, notify_out);
		}
		char payload[48];
		snprintf(payload, sizeof(payload), "id=%u;side=%c;turn=w",
			 (unsigned)mid, user_white ? 'w' : 'b');
		formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
		return;
	}

	if (strcmp(cmd, "GAME_STATE") == 0) {
		char kind_tok[12], id_tok[12];
		p = nextColonField(p, kind_tok, sizeof(kind_tok));
		nextColonField(p, id_tok, sizeof(id_tok));
		uint32_t mid = 0;
		if (!parseU32(id_tok, mid)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_ARG");
			return;
		}
		if (strcmp(kind_tok, "chess") == 0 || strcmp(kind_tok, "c") == 0) {
			ChessMatch m;
			if (!_store->getChessMatch(mid, m)) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_FOUND");
				return;
			}
			const int side = matchSideOf(m, u.pubkey);
			if (side < 0) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_PLAYER");
				return;
			}
			if (botToMove(m)) {
				queueBotTurn(bot_task_out, GAME_KIND_CHESS, m.id, u.pubkey, seq);
			}
			const bool is_w = (side == 0);
			char fen[96];
			chessToFen(m, fen, sizeof(fen));
			char payload[136];
			snprintf(payload, sizeof(payload), "c;%u;%u;%c;%s;%s",
				 (unsigned)m.id, (unsigned)m.status,
				 is_w ? 'w' : 'b', m.last_move[0] ? m.last_move : "-", fen);
			formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
			return;
		}
		if (strcmp(kind_tok, "checkers") == 0 || strcmp(kind_tok, "ck") == 0 || strcmp(kind_tok, "k") == 0) {
			CheckersMatch m;
			if (!_store->getCheckersMatch(mid, m)) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_FOUND");
				return;
			}
			const int side = matchSideOf(m, u.pubkey);
			if (side < 0) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_PLAYER");
				return;
			}
			if (botToMove(m)) {
				queueBotTurn(bot_task_out, GAME_KIND_CHECKERS, m.id, u.pubkey, seq);
			}
			const bool is_w = (side == 0);
			char board[36];
			checkersToCompactBoard(m, board, sizeof(board));
			char payload[136];
			snprintf(payload, sizeof(payload), "k;%u;%u;%c;%c;%s;%s",
				 (unsigned)m.id, (unsigned)m.status,
				 m.turn ? 'b' : 'w', is_w ? 'w' : 'b',
				 m.last_move[0] ? m.last_move : "-", board);
			formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
			return;
		}
		formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_GAME");
		return;
	}

	if (strcmp(cmd, "GAME_MOVE") == 0) {
		if (!canWrite(s, u, is_sysop)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "READ_ONLY");
			return;
		}
		char kind_tok[12], id_tok[12], mv_tok[20];
		p = nextColonField(p, kind_tok, sizeof(kind_tok));
		p = nextColonField(p, id_tok, sizeof(id_tok));
		nextColonField(p, mv_tok, sizeof(mv_tok));
		uint32_t mid = 0;
		if (!parseU32(id_tok, mid) || !mv_tok[0]) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_ARG");
			return;
		}
		if (strcmp(kind_tok, "chess") == 0 || strcmp(kind_tok, "c") == 0) {
			ChessMatch m;
			if (!_store->getChessMatch(mid, m)) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_FOUND");
				return;
			}
			const int side = matchSideOf(m, u.pubkey);
			const bool is_w = (side == 0);
			if (side != m.turn) {
				if (side >= 0 && botToMove(m)) {
					queueBotTurn(bot_task_out, GAME_KIND_CHESS, m.id, u.pubkey, seq);
				}
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_YOUR_TURN");
				return;
			}
			if (!chessApplyUciMove(m, mv_tok, now_secs)) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "ILLEGAL_MOVE");
				return;
			}
			if (!_store->saveChessMatch(m)) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "STORE_ERR");
				return;
			}
			if (m.status != GAME_ACTIVE) {
				_store->updateMatchElo(m.white_pub, m.black_pub, true, m.status);
			} else if (m.vs_bot) {
				queueBotTurn(bot_task_out, GAME_KIND_CHESS, m.id, u.pubkey, seq);
			} else if (!m.vs_bot) {
				const uint8_t* opp = is_w ? m.black_pub : m.white_pub;
				maybeQueueGameNotify(u, opp, true, m.id, mv_tok, now_secs, notify_out);
			}
			char fen[96];
			chessToFen(m, fen, sizeof(fen));
			char payload[136];
			snprintf(payload, sizeof(payload), "c;%u;%u;%c;%s;%s",
				 (unsigned)m.id, (unsigned)m.status,
				 m.turn ? 'b' : 'w', mv_tok, fen);
			formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
			return;
		}
		if (strcmp(kind_tok, "checkers") == 0 || strcmp(kind_tok, "ck") == 0 || strcmp(kind_tok, "k") == 0) {
			CheckersMatch m;
			if (!_store->getCheckersMatch(mid, m)) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_FOUND");
				return;
			}
			const int side = matchSideOf(m, u.pubkey);
			const bool is_w = (side == 0);
			if (side != m.turn) {
				if (side >= 0 && botToMove(m)) {
					queueBotTurn(bot_task_out, GAME_KIND_CHECKERS, m.id, u.pubkey, seq);
				}
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_YOUR_TURN");
				return;
			}
			if (!checkersApplyMove(m, mv_tok, now_secs)) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "ILLEGAL_MOVE");
				return;
			}
			if (!_store->saveCheckersMatch(m)) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "STORE_ERR");
				return;
			}
			if (m.status != GAME_ACTIVE) {
				_store->updateMatchElo(m.white_pub, m.black_pub, false, m.status);
			} else if (m.vs_bot) {
				queueBotTurn(bot_task_out, GAME_KIND_CHECKERS, m.id, u.pubkey, seq);
			} else if (!m.vs_bot) {
				const uint8_t* opp = is_w ? m.black_pub : m.white_pub;
				maybeQueueGameNotify(u, opp, false, m.id, mv_tok, now_secs, notify_out);
			}
			char board[36];
			checkersToCompactBoard(m, board, sizeof(board));
			char payload[136];
			snprintf(payload, sizeof(payload), "k;%u;%u;%c;%s;%s",
				 (unsigned)m.id, (unsigned)m.status,
				 m.turn ? 'b' : 'w', mv_tok, board);
			formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
			return;
		}
		formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_GAME");
		return;
	}

	if (strcmp(cmd, "GAME_RESIGN") == 0) {
		char kind_tok[12], id_tok[12];
		p = nextColonField(p, kind_tok, sizeof(kind_tok));
		nextColonField(p, id_tok, sizeof(id_tok));
		uint32_t mid = 0;
		if (!parseU32(id_tok, mid)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_ARG");
			return;
		}
		if (strcmp(kind_tok, "chess") == 0 || strcmp(kind_tok, "c") == 0) {
			ChessMatch m;
			if (!_store->getChessMatch(mid, m) || m.status != GAME_ACTIVE) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_FOUND");
				return;
			}
			const int side = matchSideOf(m, u.pubkey);
			const bool is_w = (side == 0);
			if (side < 0) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_PLAYER");
				return;
			}
			m.status = is_w ? GAME_BLACK_WIN : GAME_WHITE_WIN;
			m.updated_at = now_secs;
			if (!_store->saveChessMatch(m)) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "STORE_ERR");
				return;
			}
			_store->updateMatchElo(m.white_pub, m.black_pub, true, m.status);
			formatB1Reply(reply, cap, "OK", seq, 1, 1, "resigned");
			return;
		}
		if (strcmp(kind_tok, "checkers") == 0 || strcmp(kind_tok, "ck") == 0 || strcmp(kind_tok, "k") == 0) {
			CheckersMatch m;
			if (!_store->getCheckersMatch(mid, m) || m.status != GAME_ACTIVE) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_FOUND");
				return;
			}
			const int side = matchSideOf(m, u.pubkey);
			const bool is_w = (side == 0);
			if (side < 0) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_PLAYER");
				return;
			}
			m.status = is_w ? GAME_BLACK_WIN : GAME_WHITE_WIN;
			m.updated_at = now_secs;
			if (!_store->saveCheckersMatch(m)) {
				formatB1Reply(reply, cap, "ERR", seq, 0, 0, "STORE_ERR");
				return;
			}
			_store->updateMatchElo(m.white_pub, m.black_pub, false, m.status);
			formatB1Reply(reply, cap, "OK", seq, 1, 1, "resigned");
			return;
		}
		formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_GAME");
		return;
	}

	if (strcmp(cmd, "DOOR") == 0) {
		if (!canWrite(s, u, is_sysop)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "READ_ONLY");
			return;
		}
		char game[12], arg[24];
		p = nextColonField(p, game, sizeof(game));
		nextColonField(p, arg, sizeof(arg));
		char out[128] = "";
		if (!playDoor(game, u, user_idx, now_secs, arg, out, sizeof(out))) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_DOOR");
			return;
		}
		formatB1Reply(reply, cap, "OK", seq, 1, 1, out);
		return;
	}

#endif
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS
	if (strcmp(cmd, "FEEDS") == 0) {
		char what[16], pg_tok[12];
		p = nextColonField(p, what, sizeof(what));
		nextColonField(p, pg_tok, sizeof(pg_tok));
		char payload[136] = "";
		if (!what[0] || strcmp(what, "summary") == 0) {
			formatFeedsSummaryB1(_store->feeds(), now_secs, payload, sizeof(payload));
			formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
			return;
		}
		if (strcmp(what, "weather") == 0 || strcmp(what, "wx") == 0 ||
		    strcmp(what, "meteo") == 0) {
			formatWeatherB1(_store->feeds().weather, now_secs, payload, sizeof(payload));
			formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
			return;
		}
		if (strcmp(what, "solar") == 0 || strcmp(what, "prop") == 0) {
			formatSolarB1(_store->feeds().solar, now_secs, payload, sizeof(payload));
			formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
			return;
		}
		if (strcmp(what, "news") == 0 || strcmp(what, "rss") == 0) {
			uint32_t req = 1;
			if (pg_tok[0] && !parseU32(pg_tok, req)) req = 1;
			int tot = 1;
			const int pg = formatNewsB1(_store->feeds().rss, now_secs, req, payload, sizeof(payload), tot);
			formatB1Reply(reply, cap, "OK", seq, pg, tot, payload);
			return;
		}
		formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_FEED");
		return;
	}
#endif

	if (strcmp(cmd, "FEEDS") == 0) {
		formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_READY");
		return;
	}

#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA
	if (strcmp(cmd, "MEDIA_LIST") == 0) {
		char pg_tok[12];
		nextColonField(p, pg_tok, sizeof(pg_tok));
		uint32_t req = 1;
		if (pg_tok[0] && !parseU32(pg_tok, req)) req = 1;
		int pg = req > MAX_MEDIA_ITEMS ? MAX_MEDIA_ITEMS : (int)req;
		MediaRecord items[3];
		int total = 0, total_pages = 1;
		int got = _store->listMediaPage(pg, 3, items, total, total_pages);
		char payload[136] = "";
		size_t used = 0;
		for (int i = 0; i < got; i++) {
			char item[52];
			int l = snprintf(item, sizeof(item), "%s%u:%s:%u:%u:%s",
					 used ? "|" : "", (unsigned)items[i].id,
					 mediaKindName(items[i].kind),
					 (unsigned)items[i].size_bytes,
					 (unsigned)items[i].chunk_count, items[i].title);
			if (l > 0 && used + (size_t)l < sizeof(payload)) {
				memcpy(payload + used, item, (size_t)l);
				used += (size_t)l;
			}
		}
		payload[used] = '\0';
		formatB1Reply(reply, cap, "OK", seq, pg, total_pages, payload);
		return;
	}

	if (strcmp(cmd, "MEDIA_INFO") == 0) {
		char id_tok[12];
		nextColonField(p, id_tok, sizeof(id_tok));
		uint32_t id = 0;
		MediaRecord rec{};
		if (!parseU32(id_tok, id) || !_store->getMedia(id, rec)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_FOUND");
			return;
		}
		char payload[128];
		snprintf(payload, sizeof(payload), "id=%u;k=%s;sz=%u;ch=%u;crc=%04x;by=%s;t=%s",
			 (unsigned)rec.id, mediaKindName(rec.kind), (unsigned)rec.size_bytes,
			 (unsigned)rec.chunk_count, (unsigned)rec.crc16, rec.author_name, rec.title);
		formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
		return;
	}

	if (strcmp(cmd, "MEDIA_GET") == 0) {
		char id_tok[12], ch_tok[12];
		p = nextColonField(p, id_tok, sizeof(id_tok));
		nextColonField(p, ch_tok, sizeof(ch_tok));
		uint32_t id = 0, ch = 1;
		if (!parseU32(id_tok, id) || !parseU32(ch_tok, ch) || ch == 0) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_ARG");
			return;
		}
		MediaRecord rec{};
		if (!_store->getMedia(id, rec) || ch > rec.chunk_count) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_FOUND");
			return;
		}
		uint8_t raw[MEDIA_CHUNK_BYTES];
		size_t rlen = 0;
		if (!_store->readMediaChunk(id, (uint16_t)(ch - 1), raw, rlen)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "IO_ERR");
			return;
		}
		char b64[96];
		base64Encode(raw, rlen, b64, sizeof(b64));
		formatB1Reply(reply, cap, "OK", seq, (int)ch, (int)rec.chunk_count, b64);
		return;
	}

	if (strcmp(cmd, "MEDIA_PUT_START") == 0) {
		if (!canWrite(s, u, is_sysop)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "READ_ONLY");
			return;
		}
		char kind_tok[12], sz_tok[12], crc_tok[12], title_tok[32];
		p = nextColonField(p, kind_tok, sizeof(kind_tok));
		p = nextColonField(p, sz_tok, sizeof(sz_tok));
		p = nextColonField(p, crc_tok, sizeof(crc_tok));
		nextColonField(p, title_tok, sizeof(title_tok));

		uint8_t kind = 0;
		uint32_t sz = 0;
		if (!parseMediaKind(kind_tok, kind) || !parseU32(sz_tok, sz) ||
		    sz == 0 || sz > MEDIA_MAX_BYTES || !crc_tok[0]) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_ARG");
			return;
		}
		char* endp = nullptr;
		unsigned long crc = strtoul(crc_tok, &endp, 16);
		if (!endp || *endp != '\0' || crc > 0xFFFFUL) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_CRC");
			return;
		}
		int slot = _store->beginMediaUpload(u.pubkey, u.handle, kind, (uint16_t)sz,
						    (uint16_t)crc, title_tok, now_secs, is_sysop);
		if (slot < 0) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, mediaErrorName(slot));
			return;
		}
		uint16_t ch = (uint16_t)((sz + MEDIA_CHUNK_BYTES - 1) / MEDIA_CHUNK_BYTES);
		char payload[40];
		snprintf(payload, sizeof(payload), "slot=%d;ch=%u;csz=%u",
			 slot, (unsigned)ch, (unsigned)MEDIA_CHUNK_BYTES);
		formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
		return;
	}

	if (strcmp(cmd, "MEDIA_PUT_CHUNK") == 0) {
		if (!canWrite(s, u, is_sysop)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "READ_ONLY");
			return;
		}
		char slot_tok[12], ch_tok[12], b64_tok[104];
		p = nextColonField(p, slot_tok, sizeof(slot_tok));
		p = nextColonField(p, ch_tok, sizeof(ch_tok));
		nextColonField(p, b64_tok, sizeof(b64_tok));

		uint32_t slot = 0, ch = 0;
		if (!parseU32(slot_tok, slot) || !parseU32(ch_tok, ch) || ch == 0 || ch > MEDIA_MAX_CHUNKS ||
		    !b64_tok[0]) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_ARG");
			return;
		}
		uint8_t raw[MEDIA_CHUNK_BYTES + 4];
		int dec = base64Decode(b64_tok, strlen(b64_tok), raw, sizeof(raw));
		if (dec <= 0 || dec > (int)MEDIA_CHUNK_BYTES ||
		    !_store->putMediaChunk((int)slot, u.pubkey, (uint16_t)(ch - 1), raw, (size_t)dec, now_secs)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "CHUNK_ERR");
			return;
		}
		char payload[24];
		snprintf(payload, sizeof(payload), "ok=%u", (unsigned)ch);
		formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
		return;
	}

	if (strcmp(cmd, "MEDIA_PUT_END") == 0) {
		if (!canWrite(s, u, is_sysop)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "READ_ONLY");
			return;
		}
		char slot_tok[12];
		nextColonField(p, slot_tok, sizeof(slot_tok));
		uint32_t slot = 0;
		if (!parseU32(slot_tok, slot)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_ARG");
			return;
		}
		int ec = 0;
		uint32_t new_id = _store->commitMediaUpload((int)slot, u.pubkey, now_secs, ec);
		if (new_id == 0) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, mediaErrorName(ec));
			return;
		}
		char payload[24];
		snprintf(payload, sizeof(payload), "id=%u", (unsigned)new_id);
		formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
		return;
	}

	if (strcmp(cmd, "MEDIA_DEL") == 0) {
		char id_tok[12];
		nextColonField(p, id_tok, sizeof(id_tok));
		uint32_t id = 0;
		MediaRecord rec{};
		if (!parseU32(id_tok, id) || !_store->getMedia(id, rec)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "NOT_FOUND");
			return;
		}
		if (!is_sysop && memcmp(rec.author_pub, u.pubkey, PUBKEY_LEN) != 0) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "FORBIDDEN");
			return;
		}
		if (!_store->deleteMedia(id)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "IO_ERR");
			return;
		}
		formatB1Reply(reply, cap, "OK", seq, 1, 1, "deleted");
		return;
	}
#endif

	if (strcmp(cmd, "ROOM_INFO") == 0) {
		RoomInfo info{};
		if (!_room_bridge || !_room_bridge->getInfo(info) || !info.available) {
			formatB1Reply(reply, cap, "OK", seq, 1, 1, "on=0");
			return;
		}
		char pk[13], name_clean[ROOM_NAME_MAX + 1];
		formatHexPrefix(info.pubkey, 6, pk, sizeof(pk));
		copyField(info.name, name_clean, sizeof(name_clean));
		const bool rd = _room_bridge->canRead(u.pubkey, s.room_authed != 0, is_sysop);
		const bool wr = _room_bridge->canPost(u.pubkey, s.room_authed != 0, is_sysop);
		char payload[136];
		snprintf(payload, sizeof(payload),
			 "on=1;acc=%s;rd=%d;wr=%d;n=%s;pk=%s;cnt=%u;cl=%u",
			 roomAccessShort(info.access), rd ? 1 : 0, wr ? 1 : 0, name_clean, pk,
			 (unsigned)info.post_count, (unsigned)info.client_count);
		formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
		return;
	}

	if (strcmp(cmd, "ROOM_AUTH") == 0) {
		if (!_room_bridge) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "ROOM_OFF");
			return;
		}
		char pw[20];
		nextColonField(p, pw, sizeof(pw));
		const RoomPostResult res = _room_bridge->authenticate(u.pubkey, pw, now_secs);
		if (res == RoomPostResult::Ok) {
			s.room_authed = 1;
			formatB1Reply(reply, cap, "OK", seq, 1, 1, "authed=1");
		} else if (res == RoomPostResult::RoomOff) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "ROOM_OFF");
		} else if (res == RoomPostResult::RateLimited) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "RATE_LIMIT");
		} else {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_PASS");
		}
		return;
	}

	if (strcmp(cmd, "ROOM_READ") == 0) {
		RoomInfo info{};
		if (!_room_bridge || !_room_bridge->getInfo(info) || !info.available) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "ROOM_OFF");
			return;
		}
		if (!_room_bridge->canRead(u.pubkey, s.room_authed != 0, is_sysop)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "ROOM_AUTH");
			return;
		}
		char arg[20];
		nextColonField(p, arg, sizeof(arg));
		uint32_t since_ts = 0, pg = 1;
		if (strncmp(arg, "s=", 2) == 0) {
			parseU32(arg + 2, since_ts);
		} else if (arg[0]) {
			parseU32(arg, pg);
			if (pg < 1) pg = 1;
			if (pg > UINT16_MAX) pg = UINT16_MAX;
		}
		RoomPostView posts[2];
		int total = 0;
		int got = _room_bridge->listPosts(since_ts, (int)pg, 2, posts, total);
		int total_pages = total > 0 ? (total + 1) / 2 : 1;
		char payload[136] = "";
		size_t used = 0;
		/* The posts of a page share what the header leaves of the reply: cut, never drop. */
		const size_t head = (size_t)snprintf(nullptr, 0, "@B1:OK:%s:%d/%d:", seq, (int)pg, total_pages);
		const size_t room = clampCap(cap) <= head ? 0
				  : clampCap(cap) - head < sizeof(payload) ? clampCap(cap) - head : sizeof(payload);
		for (int i = 0; i < got && room > used; i++) {
			char txt[44], auth[HANDLE_MAX + 1], item[80];
			copyField(posts[i].author_name, auth, sizeof(auth));
			const int meta = snprintf(item, sizeof(item), "%s%u@%s:", used ? "|" : "",
						  (unsigned)posts[i].timestamp, auth);
			const size_t share = (room - used) / (size_t)(got - i);
			const size_t fits = share > (size_t)meta ? share - (size_t)meta : 1;
			copyField(posts[i].text, txt, fits < sizeof(txt) ? fits : sizeof(txt));
			const int l = meta + snprintf(item + meta, sizeof(item) - (size_t)meta, "%s", txt);
			appendItem(payload, room, used, item, l, sizeof(item));
		}
		payload[used] = '\0';
		formatB1Reply(reply, cap, "OK", seq, (int)pg, total_pages, payload);
		return;
	}

	if (strcmp(cmd, "ROOM_POST") == 0) {
		RoomInfo info{};
		if (!_room_bridge || !_room_bridge->getInfo(info) || !info.available) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "ROOM_OFF");
			return;
		}
		if (!_room_bridge->canPost(u.pubkey, s.room_authed != 0, is_sysop)) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0,
				       info.access == ACCESS_PRIVATE ? "ROOM_AUTH" : "ROOM_RO");
			return;
		}
		uint32_t out_ts = 0;
		const RoomPostResult res = _room_bridge->post(u.pubkey, u.handle, p, out_ts);
		if (res == RoomPostResult::Ok) {
			char payload[24];
			snprintf(payload, sizeof(payload), "ts=%u", (unsigned)out_ts);
			formatB1Reply(reply, cap, "OK", seq, 1, 1, payload);
		} else if (res == RoomPostResult::RateLimited) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "RATE_LIMIT");
		} else if (res == RoomPostResult::ReadOnly) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "ROOM_RO");
		} else if (res == RoomPostResult::AuthRequired) {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "ROOM_AUTH");
		} else {
			formatB1Reply(reply, cap, "ERR", seq, 0, 0, "BAD_TEXT");
		}
		return;
	}

	formatB1Reply(reply, cap, "ERR", seq, 0, 0, "UNKNOWN_CMD");
}

}  // namespace bbs
