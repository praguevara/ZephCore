/*
 * SPDX-License-Identifier: MIT
 * BbsStore - persistent binary store implementation.
 */

#include "BbsStore.h"
#include "BbsSync.h"
#include "BbsText.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>

namespace bbs {

namespace {

constexpr uint16_t PACKED_BOARD = 0xb001;
constexpr uint16_t PACKED_MAIL = 0xb002;
constexpr uint16_t PACKED_WALL = 0xb003;

enum class PackedKind : uint8_t { Board, Mail, Wall };

template<class T>
size_t readMessage(Backend* backend, const char* path, uint32_t offset, T& out, char* name, bool* io_error = nullptr)
{
	PackedMessage<T> packed;
	size_t got = 0;
	if (!backend->readFile(path, offset, &packed, sizeof(packed), &got)) {
		if (io_error) *io_error = true;
		return 0;
	}
	return packed.decode(got, out, name) ? packed.size() : 0;
}

/* Keep room for an atomic replacement and two filesystem blocks at 90% usage. */
uint16_t packedRecordLimit(uint32_t total, uint32_t block, size_t max_record, uint16_t hard_cap)
{
	if (!block || block > total / 20) return 0;
	const uint32_t budget = total / 10 - 2 * block;
	if (budget <= sizeof(FileHeader)) return 0;
	const uint32_t count = (budget - sizeof(FileHeader)) / max_record;
	return count < hard_cap ? (uint16_t)count : hard_cap;
}

uint16_t localPostLimit(uint32_t total, uint32_t block)
{
	return packedRecordLimit(total, block, sizeof(BoardPost), UINT16_MAX);
}

int dynamicPackedLimit(Backend* backend, size_t max_record, uint16_t hard_cap)
{
	if (!backend) return hard_cap;
	uint32_t used = 0, total = 0;
	const uint32_t block = backend->getUsage(used, total);
	if (!block || !total) return hard_cap;
	const uint16_t limit = packedRecordLimit(total, block, max_record, hard_cap);
	return limit ? (int)limit : 1;
}

int ciCompare(const char* a, const char* b)
{
	while (*a && *b) {
		int ca = tolower((unsigned char)*a);
		int cb = tolower((unsigned char)*b);
		if (ca != cb) {
			return ca - cb;
		}
		a++;
		b++;
	}
	return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

int hexVal(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
	if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
	return -1;
}

enum class Load { Ok, Migrated, Absent, Bad };

FileHeader emptyHeader(size_t record_size)
{
	FileHeader hdr{};
	hdr.magic = BbsStore::FILE_MAGIC;
	hdr.version = BbsStore::SCHEMA_VERSION;
	hdr.record_size = (uint16_t)record_size;
	hdr.next_id = 1;
	return hdr;
}

bool headerKnown(const FileHeader& hdr)
{
	return hdr.magic == BbsStore::FILE_MAGIC && hdr.version >= BbsStore::MIN_SCHEMA_VERSION &&
	       hdr.version <= BbsStore::SCHEMA_VERSION;
}

bool headerValid(const FileHeader& hdr, size_t record_size)
{
	return headerKnown(hdr) && hdr.record_size == record_size;
}

template <size_t N>
bool terminated(const char (&value)[N])
{
	return memchr(value, 0, N) != nullptr;
}

bool readable(const UserRecord& user)
{
	return terminated(user.handle) && terminated(user.bio) &&
	       (user.lang == LANG_EN || user.lang == LANG_ES);
}

bool readable(const BoardMeta& board)
{
	return board.id && board.id < SHARED_FIRST_ID && terminated(board.name);
}

#ifndef CONFIG_ZEPHCORE_BBS_LITE
bool readable(const BulletinRecord& entry)
{
	return terminated(entry.key) && terminated(entry.title) && terminated(entry.body);
}

bool readable(const PollRecord& poll)
{
	if (!terminated(poll.question) || poll.option_count > POLL_MAX_OPTIONS ||
	    poll.voter_count > POLL_MAX_VOTERS) return false;
	for (unsigned i = 0; i < poll.option_count; ++i) {
		if (!terminated(poll.options[i].label)) return false;
	}
	return true;
}
#endif

#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA
bool readable(const MediaRecord& media)
{
	return media.valid <= 1;
}
#endif

template <typename T>
Load loadArrayFile(Backend* b, const char* path, T* arr, int cap, uint32_t& next_id_out)
{
	const int p = b->probe(path);
	if (p < 0) {
		return Load::Bad;
	}
	if (p == 0) {
		return Load::Absent;
	}
	FileHeader hdr{};
	size_t n = 0;
	if (!b->readFile(path, 0, &hdr, sizeof(hdr), &n) || n != sizeof(hdr) || !headerKnown(hdr) ||
	    hdr.record_size == 0 || hdr.record_size > sizeof(T)) {
		return Load::Bad;
	}
	for (int i = 0; i < cap; i++) {
		arr[i].clear();
	}
	/* Records only grow at the end: an older, shorter record fills the start of
	 * a cleared one, so the fields it lacks keep their clear() values. */
	const size_t old_size = hdr.record_size;
	const int count = (hdr.count < cap) ? (int)hdr.count : cap;
	for (int i = 0; i < count; i++) {
		size_t got = 0;
		if (!b->readFile(path, (uint32_t)(sizeof(hdr) + (size_t)i * old_size), &arr[i], old_size, &got) ||
		    got != old_size || arr[i].valid > 1 || (arr[i].valid && !readable(arr[i]))) {
			for (int k = 0; k < cap; k++) {
				arr[k].clear();
			}
			return Load::Bad;
		}
	}
	next_id_out = hdr.next_id;
	return old_size == sizeof(T) ? Load::Ok : Load::Migrated;
}

bool readGameHeader(Backend* b, const char* path, size_t record_size, FileHeader& hdr)
{
	size_t n = 0;
	return b->readFile(path, 0, &hdr, sizeof(hdr), &n) && n == sizeof(hdr) && headerValid(hdr, record_size);
}

template <typename T>
bool saveArrayFile(Backend* b, const char* path, const T* arr, int cap, uint32_t next_id)
{
	FileHeader hdr = emptyHeader(sizeof(T));
	hdr.count = (uint16_t)cap;
	hdr.next_id = next_id;
	return b->replaceFile(path, &hdr, sizeof(hdr), arr, (size_t)cap * sizeof(T));
}

}  // namespace

BbsStore::BbsStore()
	: _backend(nullptr),
	  _failed_file(nullptr),
	  _failed_path{},
	  _users_dirty(false),
	  _users_touched(false),
	  _next_mail_id(1),
	  _next_wall_id(1),
	  _next_poll_id(1)
{
	for (int i = 0; i < MAX_USERS; i++) _users[i].clear();
	for (int i = 0; i < MAX_BOARDS; i++) _boards[i].clear();
#ifndef CONFIG_ZEPHCORE_BBS_LITE
	for (int i = 0; i < MAX_POLLS; i++) _polls[i].clear();
	for (int i = 0; i < MAX_BULLETINS; i++) _bulletins[i].clear();
#endif
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA
	for (int i = 0; i < MAX_MEDIA_ITEMS; i++) _media[i].clear();
	for (int i = 0; i < MAX_MEDIA_UPLOADS; i++) _uploads[i].clear();
#endif
}

void BbsStore::safeCopy(char* dst, size_t cap, const char* src)
{
	if (!dst || cap == 0) {
		return;
	}
	if (!src) {
		dst[0] = '\0';
		return;
	}
	size_t n = zcmd::utf8Cut(src, cap - 1);
	memcpy(dst, src, n);
	dst[n] = '\0';
}

void BbsStore::sanitizeHandle(const char* in, char* out, size_t cap)
{
	if (!out || cap == 0) {
		return;
	}
	size_t w = 0;
	if (in) {
		for (size_t i = 0; in[i] && w + 1 < cap; i++) {
			unsigned char c = (unsigned char)in[i];
			if (isalnum(c) || c == '_' || c == '-' || c == '.') {
				out[w++] = (char)c;
			}
		}
	}
	out[w] = '\0';
}

uint32_t BbsStore::pubkeyHash32(const uint8_t* pubkey)
{
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < PUBKEY_LEN; i++) {
		h ^= pubkey[i];
		h *= 16777619u;
	}
	return h;
}

void BbsStore::boardPath(uint8_t board_id, char* out, size_t cap)
{
	snprintf(out, cap, "boards/b%u.dat", (unsigned)board_id);
}

template <typename T>
bool BbsStore::loadOrCreate(const char* path, T* arr, int cap, uint32_t& next_id, bool create)
{
	switch (loadArrayFile(_backend, path, arr, cap, next_id)) {
	case Load::Ok:
		return true;
	case Load::Migrated:
		return saveArrayFile(_backend, path, arr, cap, next_id);
	case Load::Absent: {
		char temporary[48];
		snprintf(temporary, sizeof(temporary), "%s.tmp", path);
		if (_backend->probe(temporary) != 0) {
			_failed_file = path;
			return false;
		}
		for (int i = 0; i < cap; i++) {
			arr[i].clear();
		}
		next_id = 1;
		return !create || saveArrayFile(_backend, path, arr, cap, next_id);
	}
	default:
		_failed_file = path;
		return false;
	}
}

static bool migrateLegacyWall(Backend* backend, FileHeader& out_hdr)
{
#ifdef CONFIG_ZEPHCORE_BBS_LITE
	(void)backend;
	(void)out_hdr;
	return false;
#else
	if (!backend || backend->probe("wall.dat") != 1 || backend->probe("wall.dat.tmp") != 0) {
		return false;
	}
	FileHeader old_hdr{};
	size_t n = 0;
	if (!backend->readFile("wall.dat", 0, &old_hdr, sizeof(old_hdr), &n) || n != sizeof(old_hdr) ||
	    !headerKnown(old_hdr) || old_hdr.record_size == 0 || old_hdr.record_size > sizeof(WallEntry)) {
		return false;
	}
	const size_t old_size = old_hdr.record_size;
	const uint32_t expected_size = (uint32_t)(sizeof(FileHeader) + (size_t)old_hdr.count * old_size);
	if (backend->fileSize("wall.dat") != expected_size) {
		return false;
	}

	uint16_t valid_count = 0;
	WallEntry w;
	for (uint16_t i = 0; i < old_hdr.count; ++i) {
		w.clear();
		size_t got = 0;
		const uint32_t ofs = (uint32_t)(sizeof(FileHeader) + (size_t)i * old_size);
		if (!backend->readFile("wall.dat", ofs, &w, old_size, &got) || got != old_size ||
		    w.valid > 1 || (w.valid && (!terminated(w.author_name) || !terminated(w.text)))) {
			return false;
		}
		if (w.valid) ++valid_count;
	}
	if (valid_count > MAX_WALL) {
		return false;
	}

	FileHeader nhdr = emptyHeader(PACKED_WALL);
	nhdr.next_id = old_hdr.next_id ? old_hdr.next_id : 1;
	if (!backend->writeFileAt("wall.dat.tmp", 0, &nhdr, sizeof(nhdr))) {
		backend->removeFile("wall.dat.tmp");
		return false;
	}
	uint32_t cursor = sizeof(nhdr);
	PackedMessage<WallEntry> packed;
	for (uint16_t i = 0; i < old_hdr.count; ++i) {
		w.clear();
		size_t got = 0;
		const uint32_t ofs = (uint32_t)(sizeof(FileHeader) + (size_t)i * old_size);
		if (!backend->readFile("wall.dat", ofs, &w, old_size, &got) || got != old_size) {
			backend->removeFile("wall.dat.tmp");
			return false;
		}
		if (!w.valid) continue;
		if (w.id >= nhdr.next_id && w.id < UINT32_MAX) nhdr.next_id = w.id + 1;
		packed.encode(w, w.author_name);
		if (!backend->writeFileAt("wall.dat.tmp", cursor, &packed, packed.size())) {
			backend->removeFile("wall.dat.tmp");
			return false;
		}
		cursor += (uint32_t)packed.size();
		++nhdr.count;
	}
	if (!backend->writeFileAt("wall.dat.tmp", 0, &nhdr, sizeof(nhdr)) ||
	    !backend->renameFile("wall.dat.tmp", "wall.dat")) {
		backend->removeFile("wall.dat.tmp");
		return false;
	}
	out_hdr = nhdr;
	return true;
#endif
}

// Rebuild counts only when record boundaries are unambiguous.
// Never replace a damaged committed file with a possibly older temporary copy,
// and preserve files whose header or first record cannot be validated.
static bool recoverPacked(Backend* backend, const char* path, PackedKind kind,
			  unsigned& verified, unsigned& repaired)
{
	char temporary[48];
	snprintf(temporary, sizeof(temporary), "%s.tmp", path);
	const int p = backend->probe(path);
	if (p < 0) return false;
	const bool pending = (p == 0);
	if (pending && backend->probe(temporary) <= 0) return false;
	const char* source = pending ? temporary : path;
	const uint16_t tag = kind == PackedKind::Mail ? PACKED_MAIL :
			     kind == PackedKind::Wall ? PACKED_WALL : PACKED_BOARD;
	FileHeader header{};
	size_t got = 0;
	if (!backend->readFile(source, 0, &header, sizeof(header), &got) || got != sizeof(header)) {
		return false;
	}
	if (kind == PackedKind::Wall && !pending && headerKnown(header) &&
	    header.record_size > 0 && header.record_size <= sizeof(WallEntry)) {
		if (!migrateLegacyWall(backend, header)) return false;
		++repaired;
	}
	if (!headerValid(header, tag)) return false;

	uint32_t offset = sizeof(header);
	const uint32_t end = backend->fileSize(source);
	if (end < sizeof(header)) return false;
	uint32_t next = 1;
	unsigned count = 0;
	const unsigned limit = kind == PackedKind::Mail ? MAX_MAIL :
			       kind == PackedKind::Wall ? MAX_WALL : UINT16_MAX;
	auto* seen = backend->scratch().local();
	bool truncated = false;
	uint32_t batch_start = offset;
	auto readId = [&](uint32_t pos, uint32_t& id, bool& flags_ok, bool& io_error) {
		size_t bytes = 0;
		if (kind == PackedKind::Mail) {
			MailRecord item{};
			bytes = readMessage(backend, source, pos, item, item.from_name, &io_error);
			flags_ok = item.unread <= 1 && item.valid <= 1;
			id = item.id;
		} else if (kind == PackedKind::Wall) {
			WallEntry entry{};
			bytes = readMessage(backend, source, pos, entry, entry.author_name, &io_error);
			flags_ok = entry.valid <= 1;
			id = entry.id;
		} else {
			BoardPost post{};
			bytes = readMessage(backend, source, pos, post, post.author_name, &io_error);
			flags_ok = post.pinned <= 1 && post.valid <= 1;
			id = post.seq;
		}
		return bytes;
	};
	auto uniqueAcrossBatches = [&](unsigned entries) {
		uint32_t pos = sizeof(header);
		while (pos < batch_start) {
			uint32_t id = 0;
			bool valid = false, error = false;
			size_t n = readId(pos, id, valid, error);
			if (error || !valid || !n || n > batch_start - pos) return false;
			for (unsigned j = 0; j < entries; ++j)
				if (seen[j].seq == id) return false;
			pos += n;
		}
		return true;
	};
	while (offset < end) {
		if (count >= limit) return false;
		uint32_t id = 0;
		bool flags_ok = false, io_error = false;
		size_t bytes = readId(offset, id, flags_ok, io_error);
		if (io_error) return false;
		bool dup = false;
		if (bytes && flags_ok && bytes <= end - offset && id != UINT32_MAX) {
			for (unsigned i = 0; i < count % MAX_POSTS_PER_BOARD; ++i) {
				if (seen[i].seq == id) {
					dup = true;
					break;
				}
			}
		}
		if (!bytes || !flags_ok || bytes > end - offset || id == UINT32_MAX || dup) {
			if (pending || count == 0) return false;
			truncated = true;
			break;
		}
		seen[count % MAX_POSTS_PER_BOARD].seq = id;
		if ((count + 1) % MAX_POSTS_PER_BOARD == 0) {
			if (!uniqueAcrossBatches(MAX_POSTS_PER_BOARD)) return false;
			batch_start = offset + bytes;
		}
		offset += bytes;
		if (id >= next) next = id + 1;
		++count;
	}
	// Also check a partial window when the following record was truncated.
	if (count % MAX_POSTS_PER_BOARD && !uniqueAcrossBatches(count % MAX_POSTS_PER_BOARD))
		return false;
	if (pending && offset != end) return false;
	verified += count;
	if (pending) {
		if (count != header.count || header.next_id < next ||
		    !backend->renameFile(temporary, path)) return false;
		++repaired;
	} else if (truncated) {
		header.count = count;
		if (header.next_id < next) header.next_id = next;
		if (!backend->replaceRecord(path, &header, sizeof(header), offset,
					    &header, 0, end, end - offset)) return false;
		++repaired;
	} else if (count != header.count || header.next_id < next) {
		header.count = count;
		if (header.next_id < next) header.next_id = next;
		if (!backend->replaceRecord(path, &header, sizeof(header), sizeof(header),
					    &header, 0, end)) return false;
		++repaired;
	}
	return true;
}

template <typename T>
static bool recoverArray(Backend* backend, const char* path, T* records, int capacity,
			 unsigned& repaired)
{
	char temporary[48];
	snprintf(temporary, sizeof(temporary), "%s.tmp", path);
	const int p = backend->probe(path);
	if (p < 0) return false;
	const bool pending = (p == 0);
	if (pending && backend->probe(temporary) <= 0) return false;
	const char* source = pending ? temporary : path;
	uint32_t next = 0;
	FileHeader hdr{};
	size_t hn = 0;
	if (!backend->readFile(source, 0, &hdr, sizeof(hdr), &hn) || hn != sizeof(hdr)) return false;
	if (loadArrayFile(backend, source, records, capacity, next) != Load::Ok ||
	    !hdr.count || hdr.count > (uint16_t)capacity ||
	    backend->fileSize(source) != sizeof(FileHeader) + (size_t)hdr.count * sizeof(T)) return false;
	if (pending) {
		if (!backend->renameFile(temporary, path)) return false;
		++repaired;
	}
	return true;
}

template <typename T>
static bool recoverOptionalArray(Backend* backend, const char* path, T* records, int capacity,
				 unsigned& repaired)
{
	const int p = backend->probe(path);
	if (p < 0) return false;
	if (p == 0) {
		char temporary[48];
		snprintf(temporary, sizeof(temporary), "%s.tmp", path);
		const int tp = backend->probe(temporary);
		if (tp < 0) return false;
		if (tp == 0) return true;
	}
	return recoverArray(backend, path, records, capacity, repaired);
}

bool BbsStore::repair(Backend* backend, uint8_t lang, unsigned& verified, unsigned& repaired)
{
	verified = repaired = 0;
	if (!backend) return false;
	_indexed_board = 0;
	if (!recoverArray(backend, "users.dat", _users, MAX_USERS, repaired)) {
		_failed_file = "users.dat";
		return false;
	}
	if (!recoverArray(backend, "boards.dat", _boards, MAX_BOARDS, repaired)) {
		_failed_file = "boards.dat";
		return false;
	}
#ifndef CONFIG_ZEPHCORE_BBS_LITE
	{
		const int wp = backend->probe("wall.dat");
		const int wt = backend->probe("wall.dat.tmp");
		if (wp < 0 || wt < 0 ||
		    ((wp > 0 || wt > 0) && !recoverPacked(backend, "wall.dat", PackedKind::Wall, verified, repaired))) {
			_failed_file = "wall.dat";
			return false;
		}
	}
	if (!recoverOptionalArray(backend, "polls.dat", _polls, MAX_POLLS, repaired)) {
		_failed_file = "polls.dat";
		return false;
	}
	if (!recoverOptionalArray(backend, "bulletins.dat", _bulletins, MAX_BULLETINS, repaired)) {
		_failed_file = "bulletins.dat";
		return false;
	}
#endif
	for (const auto& board : _boards) {
		if (!board.valid) continue;
		boardPath(board.id, _failed_path, sizeof(_failed_path));
		if (!recoverPacked(backend, _failed_path, PackedKind::Board, verified, repaired)) {
			_failed_file = _failed_path;
			return false;
		}
	}
	if (!recoverPacked(backend, "mail.dat", PackedKind::Mail, verified, repaired)) {
		_failed_file = "mail.dat";
		return false;
	}
	return begin(backend, lang);
}

bool BbsStore::begin(Backend* backend, uint8_t default_lang)
{
	_indexed_board = 0;
	_backend = backend;
	_failed_file = nullptr;
	_users_dirty = false;
	_users_touched = false;
	if (!_backend) {
		return false;
	}
	if (!_backend->ensureDir("boards")) return false;
#ifndef CONFIG_ZEPHCORE_BBS_LITE
	if (!_backend->ensureDir("games")) return false;
#endif
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS
	if (!_backend->ensureDir("feeds")) {
		return false;
	}
#endif

	uint32_t unused = 0;
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA
	const int media_probe = _backend->probe(MEDIA_INDEX_PATH);
	if (media_probe < 0) {
		_failed_file = MEDIA_INDEX_PATH;
		return false;
	}
	const bool new_media_index = (media_probe == 0);
#endif
	if (!loadOrCreate("users.dat", _users, MAX_USERS, unused, true) ||
	    !loadOrCreate("boards.dat", _boards, MAX_BOARDS, unused, false)) return false;
#ifndef CONFIG_ZEPHCORE_BBS_LITE
	{
		FileHeader whdr{};
		if (!ensureWallHeader(whdr)) {
			_failed_file = "wall.dat";
			return false;
		}
		_next_wall_id = whdr.next_id ? whdr.next_id : 1;
	}
	if (!loadOrCreate("polls.dat", _polls, MAX_POLLS, _next_poll_id, true) ||
	    !loadOrCreate("bulletins.dat", _bulletins, MAX_BULLETINS, unused, false)) return false;
#endif
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA
	if (!_backend->ensureDir("media") ||
	    !loadOrCreate(MEDIA_INDEX_PATH, _media, MAX_MEDIA_ITEMS, _next_media_id, true)) {
		return false;
	}
	for (int i = 0; i < MAX_MEDIA_UPLOADS; i++) _uploads[i].clear();
#endif
	FileHeader hdr{};
	for (auto& board : _boards) {
		if (!board.valid) continue;
		char path[24];
		boardPath(board.id, path, sizeof(path));
		if (!readBoardHeader(board.id, hdr) || !indexBoard(board.id, path, hdr)) {
			safeCopy(_failed_path, sizeof(_failed_path), path);
			_failed_file = _failed_path;
			return false;
		}
		board.next_seq = hdr.next_id;
		board.post_count = _indexed_count;
		if (_highest_seq >= board.next_seq && _highest_seq < UINT32_MAX)
			board.next_seq = _highest_seq + 1;
	}
	if (!ensureMailHeader(hdr)) {
		_failed_file = "mail.dat";
		return false;
	}
	uint32_t mail_end = sizeof(hdr);
	for (unsigned i = 0; i < hdr.count; ++i) {
		MailRecord mail;
		size_t len = readMessage(_backend, "mail.dat", mail_end, mail, mail.from_name);
		if (!len) {
			_failed_file = "mail.dat";
			return false;
		}
		mail_end += len;
	}
	if (mail_end != _backend->fileSize("mail.dat")) {
		_failed_file = "mail.dat";
		return false;
	}
	_next_mail_id = hdr.next_id ? hdr.next_id : 1;
#ifndef CONFIG_ZEPHCORE_BBS_LITE
	if (!ensureGameHeader("games/chess.dat", sizeof(ChessMatch), hdr)) {
		_failed_file = "games/chess.dat";
		return false;
	}
	if (!ensureGameHeader("games/checkers.dat", sizeof(CheckersMatch), hdr)) {
		_failed_file = "games/checkers.dat";
		return false;
	}
#endif

#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS
	loadFeeds();
#endif

#ifndef CONFIG_ZEPHCORE_BBS_LITE
	loadSharedBoards();
#else
	memset(_shared_ids, 0, sizeof(_shared_ids));
	_shared_faults = 0;
#endif
	seedDefaults(default_lang);
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA
	if (new_media_index) {
		seedMediaBanner();
	}
#endif
	return true;
}

void BbsStore::seedDefaults(uint8_t default_lang)
{
	if (countBoards() == 0) {
		addBoard("General");
		addBoard(default_lang == LANG_EN ? "Emergency" : "Emergencias");
		if (MAX_BOARDS > 3) {
			addBoard(default_lang == LANG_EN ? "Tech" : "RadioTech");
			addBoard(default_lang == LANG_EN ? "Market" : "Mercadillo");
		}
	}

#ifndef CONFIG_ZEPHCORE_BBS_LITE
	bool has_bulletin = false;
	for (int i = 0; i < MAX_BULLETINS; i++) {
		if (_bulletins[i].valid) {
			has_bulletin = true;
			break;
		}
	}
	if (!has_bulletin) {
		if (default_lang == LANG_EN) {
			setBulletin("rules", "BBS Rules",
				    "Be respectful, keep posts concise, and avoid flooding.", 0);
			setBulletin("emerg", "Emergency Info",
				    "Use #emerg or Board 2 for urgent off-grid traffic.", 0);
		} else {
			setBulletin("normas", "Normas BBS",
				    "Respeto en tablones, mensajes breves y sin spam en la red.", 0);
			setBulletin("emerg", "Emergencias",
				    "Usa #emerg o el Tablon 2 para trafico off-grid prioritario.", 0);
		}
	}
#endif

}

#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA
/* The banner goes only into a new index, so deleting it is kept across boots. */
void BbsStore::seedMediaBanner()
{
	static const char kBanner[] =
		"+------------------+\n"
		"|   ZEPHCORE BBS   |\n"
		"| LoRa  868/915MHz |\n"
		"|  73 de SysOp!    |\n"
		"+------------------+\n";
	const size_t blen = sizeof(kBanner) - 1;
	uint16_t crc = crc16Ccitt((const uint8_t*)kBanner, blen);
	uint8_t sys_pub[PUBKEY_LEN] = {};
	int slot = beginMediaUpload(sys_pub, "SysOp", MEDIA_ANSI, (uint16_t)blen, crc,
				    "ZephBBS Banner", 0, true);
	if (slot >= 0) {
		size_t ofs = 0;
		uint16_t ch = 0;
		while (ofs < blen) {
			size_t chunk_len = (blen - ofs > MEDIA_CHUNK_BYTES)
				? MEDIA_CHUNK_BYTES : (blen - ofs);
			putMediaChunk(slot, sys_pub, ch++,
				      (const uint8_t*)kBanner + ofs, chunk_len, 0);
			ofs += chunk_len;
		}
		int ec = 0;
		commitMediaUpload(slot, sys_pub, 0, ec);
	}
}
#endif

void BbsStore::flushIfDirty()
{
	if (_users_dirty) {
		flush();
	}
}

void BbsStore::flush()
{
	if ((_users_dirty || _users_touched) && _backend && saveUsers()) {
		_users_dirty = false;
		_users_touched = false;
	}
}

bool BbsStore::saveUsers()
{
	return saveArrayFile(_backend, "users.dat", _users, MAX_USERS, 0);
}

bool BbsStore::saveBoards()
{
	BoardMeta local[MAX_BOARDS]{};
	for (int i = 0; i < MAX_BOARDS; ++i) {
		if (_boards[i].id < SHARED_FIRST_ID) local[i] = _boards[i];
	}
	return saveArrayFile(_backend, "boards.dat", local, MAX_BOARDS, 0);
}

#ifndef CONFIG_ZEPHCORE_BBS_LITE
bool BbsStore::savePolls()
{
	return saveArrayFile(_backend, "polls.dat", _polls, MAX_POLLS, _next_poll_id);
}

bool BbsStore::saveBulletins()
{
	return saveArrayFile(_backend, "bulletins.dat", _bulletins, MAX_BULLETINS, 0);
}
#endif

/* ── Users ──────────────────────────────────────────────────────────── */

int BbsStore::findUserByPubKey(const uint8_t* pubkey) const
{
	if (!pubkey) return -1;
	for (int i = 0; i < MAX_USERS; i++) {
		if (_users[i].valid && memcmp(_users[i].pubkey, pubkey, PUBKEY_LEN) == 0) {
			return i;
		}
	}
	return -1;
}

int BbsStore::findUserByHandle(const char* handle) const
{
	if (!handle) return -1;
	if (handle[0] == '@') handle++;
	if (!handle[0]) return -1;
	for (int i = 0; i < MAX_USERS; i++) {
		if (_users[i].valid && ciCompare(_users[i].handle, handle) == 0) {
			return i;
		}
	}
	return -1;
}

int BbsStore::findUserByPrefix(const uint8_t* prefix, size_t prefix_len) const
{
	if (!prefix || prefix_len == 0 || prefix_len > PUBKEY_LEN) return -1;
	int match = -1;
	for (int i = 0; i < MAX_USERS; i++) {
		if (_users[i].valid && memcmp(_users[i].pubkey, prefix, prefix_len) == 0) {
			if (match >= 0) {
				return -1;  // ambiguous
			}
			match = i;
		}
	}
	return match;
}

int BbsStore::findUserByHexPrefix(const char* hex) const
{
	if (!hex) return -1;
	size_t len = strlen(hex);
	if (len < 2 || (len % 2) != 0 || len > PUBKEY_LEN * 2) {
		return -1;
	}
	uint8_t raw[PUBKEY_LEN];
	size_t bytes = len / 2;
	for (size_t i = 0; i < bytes; i++) {
		int hi = hexVal(hex[i * 2]);
		int lo = hexVal(hex[i * 2 + 1]);
		if (hi < 0 || lo < 0) return -1;
		raw[i] = (uint8_t)((hi << 4) | lo);
	}
	return findUserByPrefix(raw, bytes);
}

const UserRecord* BbsStore::getUser(int idx) const
{
	if (idx < 0 || idx >= MAX_USERS || !_users[idx].valid) return nullptr;
	return &_users[idx];
}

UserRecord* BbsStore::getUserMut(int idx)
{
	if (idx < 0 || idx >= MAX_USERS || !_users[idx].valid) return nullptr;
	return &_users[idx];
}

bool BbsStore::isReservedHandle(const char* handle)
{
	return ciCompare(handle, SYSOP_AUTHOR) == 0;
}

int BbsStore::upsertUser(const uint8_t* pubkey, const char* default_name, uint8_t default_lang,
			 uint32_t now, bool* is_new)
{
	if (is_new) *is_new = false;
	if (!pubkey) return -1;

	int idx = findUserByPubKey(pubkey);
	if (idx >= 0) {
		if (now > _users[idx].last_seen) {
			_users[idx].last_seen = now;
			_users_touched = true;
		}
		return idx;
	}

	/* Free slot, or the least recently seen user that is neither SysOp nor banned. */
	int slot = -1;
	int oldest_idx = -1;
	uint32_t oldest_ts = 0xFFFFFFFFu;
	for (int i = 0; i < MAX_USERS; i++) {
		if (!_users[i].valid) {
			slot = i;
			break;
		}
		if (!_users[i].isSysOp() && !_users[i].isBanned() && _users[i].last_seen <= oldest_ts) {
			oldest_ts = _users[i].last_seen;
			oldest_idx = i;
		}
	}
	if (slot < 0) {
		slot = oldest_idx;
	}
	if (slot < 0) {
		return -1;
	}

	UserRecord& u = _users[slot];
	u.clear();
	u.valid = 1;
	u.lang = (default_lang == LANG_EN) ? LANG_EN : LANG_ES;
	memcpy(u.pubkey, pubkey, PUBKEY_LEN);
	u.last_seen = now;

	char cand[HANDLE_MAX + 1];
	sanitizeHandle(default_name, cand, sizeof(cand));
	if (!cand[0] || isReservedHandle(cand) || findUserByHandle(cand) >= 0) {
		snprintf(cand, sizeof(cand), "u%02x%02x%02x",
			 (unsigned)pubkey[0], (unsigned)pubkey[1], (unsigned)pubkey[2]);
	}
	safeCopy(u.handle, sizeof(u.handle), cand);
	_users_dirty = true;
	if (is_new) *is_new = true;
	return slot;
}

bool BbsStore::setHandle(int idx, const char* handle)
{
	UserRecord* u = getUserMut(idx);
	if (!u || !handle) return false;
	if (handle[0] == '@') handle++;

	size_t len = strlen(handle);
	if (len == 0 || len > HANDLE_MAX) return false;
	for (size_t i = 0; i < len; i++) {
		unsigned char c = (unsigned char)handle[i];
		if (!(isalnum(c) || c == '_' || c == '-' || c == '.')) {
			return false;
		}
	}
	if (isReservedHandle(handle)) {
		return false;
	}
	int existing = findUserByHandle(handle);
	if (existing >= 0 && existing != idx) {
		return false;
	}
	safeCopy(u->handle, sizeof(u->handle), handle);
	_users_dirty = true;
	return true;
}

bool BbsStore::setBio(int idx, const char* bio)
{
	UserRecord* u = getUserMut(idx);
	if (!u || !bio) return false;
	safeCopy(u->bio, sizeof(u->bio), bio);
	_users_dirty = true;
	return true;
}

bool BbsStore::setLang(int idx, uint8_t lang)
{
	UserRecord* u = getUserMut(idx);
	if (!u) return false;
	u->lang = (lang == LANG_EN) ? LANG_EN : LANG_ES;
	_users_dirty = true;
	return true;
}

bool BbsStore::setNotify(int idx, bool enabled)
{
	UserRecord* u = getUserMut(idx);
	if (!u) return false;
	if (enabled) u->flags |= USER_FLAG_NOTIFY;
	else u->flags &= (uint8_t)~USER_FLAG_NOTIFY;
	_users_dirty = true;
	return true;
}

bool BbsStore::setSysOp(int idx, bool sysop)
{
	UserRecord* u = getUserMut(idx);
	if (!u) return false;
	if (sysop) u->flags |= USER_FLAG_SYSOP;
	else u->flags &= (uint8_t)~USER_FLAG_SYSOP;
	_users_dirty = true;
	return true;
}

bool BbsStore::setBanned(const uint8_t* prefix, size_t prefix_len, bool banned)
{
	int idx = findUserByPrefix(prefix, prefix_len);
	if (idx < 0) return false;
	if (banned) _users[idx].flags |= USER_FLAG_BANNED;
	else _users[idx].flags &= (uint8_t)~USER_FLAG_BANNED;
	_users_dirty = true;
	flushIfDirty();
	return true;
}

int BbsStore::countUsers() const
{
	int n = 0;
	for (int i = 0; i < MAX_USERS; i++) {
		if (_users[i].valid) n++;
	}
	return n;
}

int BbsStore::listUsersPage(int page, int per_page, int* out_indices, int& total_pages) const
{
	if (per_page <= 0) per_page = 1;
	int all[MAX_USERS];
	int total = 0;
	for (int i = 0; i < MAX_USERS; i++) {
		if (_users[i].valid) all[total++] = i;
	}
	/* Sort most recently seen first (simple insertion sort on small index list). */
	for (int i = 1; i < total; i++) {
		int k = all[i];
		int j = i - 1;
		while (j >= 0 && _users[all[j]].last_seen < _users[k].last_seen) {
			all[j + 1] = all[j];
			j--;
		}
		all[j + 1] = k;
	}
	total_pages = (total == 0) ? 1 : ((total + per_page - 1) / per_page);
	if (page < 1) page = 1;
	if (page > total_pages) page = total_pages;
	int start = (page - 1) * per_page;
	int count = 0;
	for (int i = start; i < total && count < per_page; i++) {
		out_indices[count++] = all[i];
	}
	return count;
}

/* ── Boards & Posts ─────────────────────────────────────────────────── */

int BbsStore::countBoards() const
{
	int n = 0;
	for (int i = 0; i < MAX_BOARDS; i++) {
		if (_boards[i].valid) n++;
	}
	return n;
}

const BoardMeta* BbsStore::getBoard(int idx) const
{
	if (idx < 0 || idx >= MAX_BOARDS || !_boards[idx].valid) return nullptr;
	return &_boards[idx];
}

int BbsStore::findBoardIndex(uint8_t board_id) const
{
	for (int i = 0; i < MAX_BOARDS; i++) {
		if (_boards[i].valid && _boards[i].id == board_id) return i;
	}
	return -1;
}

int BbsStore::addBoard(const char* name)
{
	if (!name || !name[0] || !_backend) return -1;
	uint8_t max_id = 0;
	int free_slot = -1;
	for (int i = 0; i < MAX_BOARDS; i++) {
		if (_boards[i].valid) {
			if (ciCompare(_boards[i].name, name) == 0) return -1;
			if (_boards[i].id < SHARED_FIRST_ID && _boards[i].id > max_id) max_id = _boards[i].id;
		} else if (free_slot < 0) {
			free_slot = i;
		}
	}
	if (free_slot < 0) return -1;

	BoardMeta& b = _boards[free_slot];
	b.clear();
	b.valid = 1;
	b.id = (uint8_t)(max_id + 1);
	b.post_count = 0;
	b.next_seq = 1;
	safeCopy(b.name, sizeof(b.name), name);

	char path[32];
	boardPath(b.id, path, sizeof(path));
	const FileHeader hdr = emptyHeader(PACKED_BOARD);
	if (!_backend->replaceFile(path, &hdr, sizeof(hdr), nullptr, 0)) {
		b.clear();
		return -1;
	}
	if (!saveBoards()) {
		b.clear();
		_backend->removeFile(path);
		return -1;
	}
	return b.id;
}

static constexpr uint32_t SHARED_MAGIC = 0x5a425331;

static void sharedPath(uint8_t board, char (&path)[24])
{
	snprintf(path, sizeof(path), "boards/s%u.dat", (unsigned)board);
}

void BbsStore::loadSharedBoards()
{
	memset(_shared_ids, 0, sizeof(_shared_ids));
	_shared_faults = 0;
	for (unsigned i = 0; i < MAX_BOARDS; ++i) {
		uint8_t board = SHARED_FIRST_ID + i;
		char path[24];
		sharedPath(board, path);
		const int sp = _backend->probe(path);
		if (sp == 0) continue;
		if (sp < 0) {
			_shared_faults |= 1U << i;
			continue;
		}

		BoardMeta* meta = nullptr;
		for (auto& b : _boards) {
			if (!b.valid) { meta = &b; break; }
		}
		if (!meta || !readShared(board) || findSharedBoard(_shared_head.id)) {
			_shared_faults |= 1U << i;
			continue;
		}
		// Discard records older builds kept outside the sync validation rules.
		unsigned valid = 0;
		for (unsigned j = 0; j < _shared_head.count; ++j) {
			const auto& entry = _shared_entries[j];
			if (sync::validPostText(entry.post)) {
				_shared_entries[valid++] = entry;
			}
		}
		if (valid != _shared_head.count) {
			_shared_head.count = valid;
			if (!writeShared(board)) {
				_shared_faults |= 1U << i;
				continue;
			}
		}
		memcpy(_shared_ids[i], _shared_head.id, SHARED_ID_SIZE);
		*meta = {};
		meta->valid = 1;
		meta->id = board;
		memcpy(meta->name, _shared_head.name, sizeof(meta->name));
		for (unsigned j = 0; j < _shared_head.count; ++j) {
			if (!_shared_entries[j].hidden) ++meta->post_count;
		}
	}
}

const uint8_t* BbsStore::sharedBoardId(uint8_t board) const
{
	static constexpr uint8_t empty[SHARED_ID_SIZE]{};
	if (board < SHARED_FIRST_ID || board >= SHARED_FIRST_ID + MAX_BOARDS) return nullptr;
	const auto& id = _shared_ids[board - SHARED_FIRST_ID];
	return memcmp(id, empty, sizeof(empty)) ? id : nullptr;
}

uint8_t BbsStore::findSharedBoard(const uint8_t* id) const
{
	for (uint8_t board = SHARED_FIRST_ID; board < SHARED_FIRST_ID + MAX_BOARDS; ++board) {
		const auto* saved = sharedBoardId(board);
		if (saved && !memcmp(saved, id, SHARED_ID_SIZE)) return board;
	}
	return 0;
}

/* Expand backwards so unread data fits in the same array as the decoded entries. */
bool BbsStore::unpackShared(size_t bytes)
{
	const auto* data = reinterpret_cast<const uint8_t*>(_shared_entries);
	uint16_t offsets[SHARED_POSTS]{};
	size_t pos = 0;
	for (unsigned i = 0; i < _shared_head.count; ++i) {
		if (bytes - pos < 2) return false;
		offsets[i] = pos;
		const unsigned a = data[pos], t = data[pos + 1];
		if (!a || a > HANDLE_MAX + 1 || !t || t > POST_TEXT_MAX + 1) return false;
		pos += 8 + offsetof(SharedPost, author) + a + t;
		if (pos > bytes || data[pos - 1] || data[pos - t - 1]) return false;
	}
	if (pos != bytes) return false;
	for (unsigned i = _shared_head.count; i > 0; --i) {
		const auto* src = data + offsets[i - 1];
		SharedEntry e{};
		memcpy(&e.seq, src + 2, 4);
		e.hidden = src[6];
		e.pinned = src[7] & 1;
		e.owned = src[7] >> 1;
		if (e.hidden > 1 || e.owned > 1) return false;
		memcpy(&e.post, src + 8, offsetof(SharedPost, author));
		const auto* name = src + 8 + offsetof(SharedPost, author);
		memcpy(e.post.author, name, src[0]);
		memcpy(e.post.text, name + src[0], src[1]);
		_shared_entries[i - 1] = e;
	}
	return true;
}

/* Local records store the author in the origin field. Never send that key to peers. */
SharedKey BbsStore::publicKey(const SharedEntry& entry) const
{
	SharedKey key = entry.post.key;
	if (entry.owned) memcpy(key.origin, _shared_head.origin, PUBKEY_LEN);
	return key;
}

bool BbsStore::readShared(uint8_t board)
{
	char path[24];
	sharedPath(board, path);
	size_t got = 0;
	if (!_backend->readFile(path, 0, &_shared_head, sizeof(_shared_head), &got) ||
	    got != sizeof(_shared_head) || _shared_head.magic != SHARED_MAGIC ||
	    _shared_head.version != 3 || _shared_head.count > SHARED_POSTS ||
	    !_shared_head.next_seq || !_shared_head.name[0] || _shared_head.name[HANDLE_MAX]) return false;
	const uint8_t empty[SHARED_ID_SIZE]{};
	const auto* id = sharedBoardId(board);
	if (!memcmp(_shared_head.id, empty, sizeof(empty)) ||
	    (id && memcmp(id, _shared_head.id, sizeof(empty)))) return false;
	const size_t bytes = _backend->fileSize(path) - sizeof(_shared_head);
	if (bytes > SHARED_POSTS * sizeof(SharedEntry)) return false;
	_indexed_board = 0;
	_shared_entries = _backend->scratch().shared();
	if (bytes && (!_backend->readFile(path, sizeof(_shared_head), _shared_entries, bytes, &got) ||
		      got != bytes)) return false;
	if (!unpackShared(bytes)) return false;
	for (unsigned i = 0; i < _shared_head.count; ++i) {
		const auto& e = _shared_entries[i];
		if (!e.seq || e.seq >= _shared_head.next_seq || !e.post.key.number() ||
		    (!e.post.text[0] && (!e.post.key.deleted() || !e.hidden)) ||
		    e.post.text[POST_TEXT_MAX] || e.post.author[HANDLE_MAX] ||
		    (i && compare(publicKey(_shared_entries[i - 1]), publicKey(e)) <= 0)) return false;
	}
	return true;
}

bool BbsStore::writeShared(uint8_t board)
{
	char path[24];
	sharedPath(board, path);
	auto* data = reinterpret_cast<uint8_t*>(_shared_entries);
	size_t bytes = 0;
	for (unsigned j = 0; j < _shared_head.count; ++j) {
		const SharedEntry e = _shared_entries[j];
		auto* dst = data + bytes;
		dst[0] = strlen(e.post.author) + 1;
		dst[1] = strlen(e.post.text) + 1;
		memcpy(dst + 2, &e.seq, 4);
		dst[6] = e.hidden;
		dst[7] = e.pinned | (e.owned << 1);
		memcpy(dst + 8, &e.post, offsetof(SharedPost, author));
		auto* name = dst + 8 + offsetof(SharedPost, author);
		memcpy(name, e.post.author, dst[0]);
		memcpy(name + dst[0], e.post.text, dst[1]);
		bytes += 8 + offsetof(SharedPost, author) + dst[0] + dst[1];
	}
	const bool saved = _backend->replaceFile(path, &_shared_head, sizeof(_shared_head), data, bytes);
	if (!unpackShared(bytes) || !saved) return false;
	const int i = findBoardIndex(board);
	if (i >= 0) {
		_boards[i].post_count = 0;
		for (unsigned j = 0; j < _shared_head.count; ++j) {
			if (!_shared_entries[j].hidden) ++_boards[i].post_count;
		}
	}
	return true;
}

int BbsStore::addSharedBoard(const uint8_t* id, const char* name)
{
	const uint8_t empty[SHARED_ID_SIZE]{};
	if (!_backend || !id || !memcmp(empty, id, sizeof(empty)) ||
	    !name || !*name || strlen(name) > HANDLE_MAX || findSharedBoard(id)) return -1;
	BoardMeta* meta = nullptr;
	for (auto& b : _boards) {
		if (b.valid && ciCompare(b.name, name) == 0) return -1;
		if (!b.valid && !meta) meta = &b;
	}
	if (!meta) return -1;
	for (unsigned i = 0; i < MAX_BOARDS; ++i) {
		uint8_t board = SHARED_FIRST_ID + i;
		if (sharedBoardId(board) || (_shared_faults & (1U << i))) continue;
		_shared_head = {};
		_shared_head.magic = SHARED_MAGIC;
		_shared_head.version = 3;
		memcpy(_shared_head.origin, _shared_origin, PUBKEY_LEN);
		_shared_head.next_seq = 1;
		memcpy(_shared_head.id, id, SHARED_ID_SIZE);
		safeCopy(_shared_head.name, sizeof(_shared_head.name), name);
		_indexed_board = 0;
		_shared_entries = _backend->scratch().shared();
		if (!writeShared(board)) return -1;
		memcpy(_shared_ids[i], id, SHARED_ID_SIZE);
		*meta = {};
		meta->valid = 1;
		meta->id = board;
		memcpy(meta->name, _shared_head.name, sizeof(meta->name));
		return board;
	}
	return -1;
}

int BbsStore::sharedKeys(uint8_t board, SharedKey* keys)
{
	if (!sharedBoardId(board) || !readShared(board)) return -1;
	int count = 0;
	for (unsigned i = 0; i < _shared_head.count; ++i) {
		const auto& post = _shared_entries[i].post;
		if (sync::validPostText(post)) keys[count++] = publicKey(_shared_entries[i]);
	}
	return count;
}

bool BbsStore::sharedForEachKey(uint8_t board, void (*fn)(const SharedKey&, void*), void* ctx)
{
	if (!sharedBoardId(board) || !readShared(board)) return false;
	for (unsigned i = 0; i < _shared_head.count; ++i) {
		const auto& post = _shared_entries[i].post;
		if (sync::validPostText(post)) fn(publicKey(_shared_entries[i]), ctx);
	}
	return true;
}

int BbsStore::sharedPage(uint8_t board, const SharedKey* cursor, SharedKey* out, unsigned max_keys)
{
	if (!sharedBoardId(board) || !readShared(board)) return -1;
	unsigned count = 0;
	for (unsigned i = 0; i < _shared_head.count && count < max_keys; ++i) {
		const auto& post = _shared_entries[i].post;
		if (!sync::validPostText(post)) continue;
		const SharedKey key = publicKey(_shared_entries[i]);
		if (cursor && cursor->counter && compare(key, *cursor) >= 0) continue;
		out[count++] = key;
	}
	return static_cast<int>(count);
}

int BbsStore::sharedWants(uint8_t board, const SharedKey& candidate)
{
	if (!sharedBoardId(board) || !readShared(board)) return -1;
	int count = 0;
	SharedKey last{};
	for (unsigned i = 0; i < _shared_head.count; ++i) {
		const auto& post = _shared_entries[i].post;
		if (!sync::validPostText(post)) continue;
		last = publicKey(_shared_entries[i]);
		++count;
		if (compare(last, candidate) == 0) {
			return (candidate.deleted() && !last.deleted()) ? 1 : 0;
		}
	}
	if (count == SHARED_POSTS && compare(last, candidate) > 0) return 0;
	return 1;
}

bool BbsStore::sharedGet(uint8_t board, const SharedKey& key, SharedPost& post)
{
	if (!sharedBoardId(board) || !readShared(board)) return false;
	for (unsigned i = 0; i < _shared_head.count; ++i) {
		if (compare(publicKey(_shared_entries[i]), key) != 0 || _shared_entries[i].post.key.deleted() != key.deleted()) continue;
		if (!sync::validPostText(_shared_entries[i].post)) return false;
		post = _shared_entries[i].post;
		post.key = publicKey(_shared_entries[i]);
		return true;
	}
	return false;
}

BbsStore::Import BbsStore::sharedImport(uint8_t board, const SharedPost& post, uint32_t* seq)
{
	return storeShared(board, post, seq, nullptr);
}

BbsStore::Import BbsStore::storeShared(uint8_t board, const SharedPost& post, uint32_t* seq, const uint8_t* owner)
{
	if (!sharedBoardId(board) || !post.key.number() ||
	    post.text[POST_TEXT_MAX] || post.author[HANDLE_MAX] || !sync::validPostText(post)) return Import::Invalid;
	if (!readShared(board)) return Import::Io;
	if (owner && memcmp(_shared_origin, _shared_head.origin, PUBKEY_LEN)) return Import::Invalid;
	const uint64_t head = _shared_head.count ? _shared_entries[0].post.key.number() : 0;
	if (post.key.number() > head && post.key.number() - head > SHARED_MAX_ADVANCE) return Import::Invalid;
	unsigned i = 0;
	while (i < _shared_head.count && compare(publicKey(_shared_entries[i]), post.key) > 0) ++i;
	if (i == SHARED_POSTS) return Import::Unchanged;
	if (i < _shared_head.count && compare(publicKey(_shared_entries[i]), post.key) == 0) {
		auto& old = _shared_entries[i];
		if (!post.key.deleted() || old.post.key.deleted() || old.owned) return Import::Unchanged;
		old = {post, old.seq, 1, 0, 0};
		return writeShared(board) ? Import::Stored : Import::Io;
	}
	if (!owner && !memcmp(post.key.origin, _shared_head.origin, PUBKEY_LEN)) return Import::Invalid;
	if (_shared_head.next_seq == UINT32_MAX) return Import::Io;
	if (_shared_head.count < SHARED_POSTS) ++_shared_head.count;
	memmove(&_shared_entries[i + 1], &_shared_entries[i],
		(_shared_head.count - i - 1) * sizeof(SharedEntry));
	_shared_entries[i] = {post, _shared_head.next_seq++, (uint8_t)post.key.deleted(), 0, (uint8_t)(owner != nullptr)};
	if (owner) memcpy(_shared_entries[i].post.key.origin, owner, PUBKEY_LEN);
	if (!writeShared(board)) return Import::Io;
	if (seq) *seq = _shared_entries[i].seq;
	return Import::Stored;
}

void BbsStore::exposeShared(const SharedEntry& e, BoardPost& post)
{
	post.clear();
	post.valid = 1;
	post.seq = e.seq;
	post.pinned = e.pinned;
	post.timestamp = e.post.timestamp;
	memcpy(post.author_name, e.post.author, sizeof(post.author_name));
	memcpy(post.text, e.post.text, sizeof(post.text));
}

int BbsStore::listShared(uint8_t board, int page, int per_page, BoardPost* posts,
			 int& total, int& pages)
{
	total = 0;
	pages = 1;
	if (!readShared(board) || per_page <= 0) return 0;
	unsigned order[SHARED_POSTS]{};
	for (int pin = 1; pin >= 0; --pin) {
		for (unsigned i = 0; i < _shared_head.count; ++i) {
			if (!_shared_entries[i].hidden && _shared_entries[i].pinned == pin) order[total++] = i;
		}
	}
	if (total) pages = 1 + (total - 1) / per_page;
	int start = ((page < 1 ? 1 : page > pages ? pages : page) - 1) * per_page;
	int count = 0;
	while (start < total && count < per_page) exposeShared(_shared_entries[order[start++]], posts[count++]);
	return count;
}

bool BbsStore::accessShared(uint8_t board, uint32_t seq, BoardPost* out, bool* pin)
{
	if (!readShared(board)) return false;
	for (unsigned i = 0; i < _shared_head.count; ++i) {
		auto& e = _shared_entries[i];
		if (e.seq != seq || e.hidden) continue;
		if (out) {
			exposeShared(e, *out);
			return true;
		}
		if (pin) e.pinned = !e.pinned;
		else e.hidden = 1;
		if (!writeShared(board)) return false;
		if (pin) *pin = e.pinned;
		return true;
	}
	return false;
}

bool BbsStore::readBoardHeader(uint8_t board_id, FileHeader& hdr)
{
	if (!_backend) return false;
	char path[32];
	boardPath(board_id, path, sizeof(path));
	const int p = _backend->probe(path);
	if (p < 0) return false;
	if (p == 0) {
		char temporary[48];
		snprintf(temporary, sizeof(temporary), "%s.tmp", path);
		if (_backend->probe(temporary) != 0) return false;
		hdr = emptyHeader(PACKED_BOARD);
		return _backend->replaceFile(path, &hdr, sizeof(hdr), nullptr, 0);
	}
	size_t n = 0;
	return _backend->readFile(path, 0, &hdr, sizeof(hdr), &n) && n == sizeof(hdr) &&
	       headerValid(hdr, PACKED_BOARD);
}

/* One board at a time. Local writes invalidate the index before the next page. */
static bool earlier(const PostKey& a, const PostKey& b)
{
	if (a.pinned != b.pinned) return a.pinned;
	if (a.seq != b.seq) return a.seq > b.seq;
	return a.offset < b.offset;
}

void PostWindow::accept(PostKey key)
{
	if (!victim.offset || (victim.valid && (!key.valid || earlier(victim, key)))) victim = key;
	if (key.seq > highest) highest = key.seq;
	if (!key.valid) return;
	++live;
	if (after.offset && !earlier(after, key)) return;

	// Keep the latest MAX_POSTS_PER_BOARD keys after the cursor, worst at root.
	unsigned i = 0;
	if (size < MAX_POSTS_PER_BOARD) {
		i = size++;
		while (i && earlier(keys[(i - 1) / 2], key)) {
			keys[i] = keys[(i - 1) / 2];
			i = (i - 1) / 2;
		}
	} else {
		if (!earlier(key, keys[0])) return;
		while (2 * i + 1 < size) {
			unsigned child = 2 * i + 1;
			if (child + 1 < size && earlier(keys[child], keys[child + 1])) ++child;
			if (!earlier(key, keys[child])) break;
			keys[i] = keys[child];
			i = child;
		}
	}
	keys[i] = key;
}

void PostWindow::sort()
{
	qsort(keys, size, sizeof(PostKey), [](const void* a, const void* b) {
		const auto& x = *static_cast<const PostKey*>(a);
		const auto& y = *static_cast<const PostKey*>(b);
		return int(earlier(y, x)) - int(earlier(x, y));
	});
}

bool BbsStore::indexBoard(uint8_t board, const char* path, const FileHeader& hdr, unsigned rank)
{
	if (_indexed_board != board || rank < _window_start) {
		_indexed_board = 0;
		_window_start = _window_size = 0;
	}
	while (!_indexed_board || (rank < _indexed_count && rank >= _window_start + _window_size)) {
		PostKey cursor{};
		if (_window_size) cursor = _post_keys[_window_size - 1];
		_indexed_board = 0;
		PostWindow window(_backend->scratch().local());
		window.after = cursor;
		if (!_backend->readPostKeys(path, hdr.count, window) || (!window.size && window.live))
			return false;
		window.sort();
		_window_start += _window_size;
		_window_size = window.size;
		_post_keys = window.keys;
		_indexed_count = window.live;
		_highest_seq = window.highest;
		_victim = window.victim;
		_indexed_board = board;
	}
	return true;
}

uint32_t BbsStore::addPost(uint8_t board_id, const uint8_t* author_pub, const char* author_name,
			   const char* text, uint32_t now, bool* ok)
{
	if (ok) *ok = false;
	if (sharedBoardId(board_id)) {
		if (!author_pub || !text || !text[0] || !readShared(board_id)) return 0;
		SharedPost post{};
		post.key.counter = _shared_head.count ? _shared_entries[0].post.key.number() + 1 : 1;
		// The transport supplies the local BBS identity for shared posts.
		memcpy(post.key.origin, _shared_origin, PUBKEY_LEN);
		post.timestamp = now;
		safeCopy(post.author, sizeof(post.author), author_name ? author_name : "anon");
		safeCopy(post.text, sizeof(post.text), text);
		uint32_t seq;
		if (storeShared(board_id, post, &seq, author_pub) != Import::Stored) return 0;
		if (ok) *ok = true;
		return seq;
	}
	int bidx = findBoardIndex(board_id);
	if (bidx < 0 || !author_pub || !text || !text[0] || !_backend) return 0;

	FileHeader hdr{};
	if (!readBoardHeader(board_id, hdr)) return 0;

	char path[32];
	boardPath(board_id, path, sizeof(path));

	int slots = hdr.count;
	uint32_t used = 0, total = 0;
	const uint32_t block = _backend->getUsage(used, total);
	const uint16_t limit = localPostLimit(total, block);
	if (!limit) return 0;
	uint32_t seq = _boards[bidx].next_seq;
	if (!seq) seq = 1;
	if (seq == UINT32_MAX) return 0;
	hdr.next_id = seq + 1;

	BoardPost post;
	post.clear();
	post.valid = 1;
	post.seq = seq;
	post.timestamp = now;
	memcpy(post.author_pub, author_pub, PUBKEY_LEN);
	safeCopy(post.author_name, sizeof(post.author_name), author_name ? author_name : "anon");
	safeCopy(post.text, sizeof(post.text), text);

	PackedMessage<BoardPost> packed;
	packed.encode(post, post.author_name);
	const uint32_t end = _backend->fileSize(path);
	if (end < sizeof(hdr)) return 0;
	const uint32_t budget = total / 10 - 2 * block;
	uint32_t ofs = end;
	size_t removed = 0;
	bool replacing = false;
	if (_boards[bidx].post_count < slots || slots >= UINT16_MAX ||
	    end + packed.size() > budget || used >= total - total / 10) {
		if (!slots || !indexBoard(board_id, path, hdr)) return 0;
		replacing = _indexed_count == slots;
		const auto& key = _victim;
		if (key.valid && key.pinned) return 0;
		ofs = key.offset;
		BoardPost old;
		removed = readMessage(_backend, path, ofs, old, old.author_name);
		if (!removed || ofs + removed > end || end - removed + packed.size() > budget) return 0;
	} else {
		++hdr.count;
	}
	if (!_backend->replaceRecord(path, &hdr, sizeof(hdr), ofs, &packed, packed.size(),
				     removed ? end : end + packed.size(), removed)) return 0;

	_indexed_board = 0;
	if (!replacing) ++_boards[bidx].post_count;
	_boards[bidx].next_seq = hdr.next_id;
	if (ok) *ok = true;
	return seq;
}

int BbsStore::listPostsPage(uint8_t board_id, int page, int per_page, BoardPost* out_posts,
			    int& total_posts, int& total_pages)
{
	if (sharedBoardId(board_id)) return listShared(board_id, page, per_page, out_posts, total_posts, total_pages);
	total_posts = 0;
	total_pages = 1;
	if (per_page <= 0) per_page = 1;
	if (findBoardIndex(board_id) < 0 || !_backend) return 0;

	FileHeader hdr{};
	if (!readBoardHeader(board_id, hdr)) return 0;

	char path[32];
	boardPath(board_id, path, sizeof(path));

	if (_indexed_board != board_id && !indexBoard(board_id, path, hdr)) return 0;
	const int count = _indexed_count;
	total_posts = count;
	total_pages = (count == 0) ? 1 : ((count + per_page - 1) / per_page);
	if (page < 1) page = 1;
	if (page > total_pages) page = total_pages;

	int start = (page - 1) * per_page;
	int out_n = 0;
	for (int i = start; i < count && out_n < per_page; i++) {
		if (!indexBoard(board_id, path, hdr, i)) return 0;
		if (!readMessage(_backend, path, _post_keys[i - _window_start].offset,
				 out_posts[out_n], out_posts[out_n].author_name)) return 0;
		out_n++;
	}
	return out_n;
}

bool BbsStore::findPost(uint8_t board, uint32_t seq, BoardPost& post, char (&path)[32], uint32_t& offset)
{
	if (findBoardIndex(board) < 0 || !_backend) return false;
	FileHeader hdr{};
	boardPath(board, path, sizeof(path));
	if (!readBoardHeader(board, hdr) || !indexBoard(board, path, hdr)) return false;
	for (unsigned i = 0; i < _indexed_count; ++i) {
		if (!indexBoard(board, path, hdr, i)) return false;
		const auto& key = _post_keys[i - _window_start];
		if (key.seq != seq) continue;
		offset = key.offset;
		return readMessage(_backend, path, offset, post, post.author_name) &&
		       post.valid && post.seq == seq;
	}
	return false;
}

bool BbsStore::getPost(uint8_t board_id, uint32_t seq, BoardPost& out)
{
	if (sharedBoardId(board_id)) return accessShared(board_id, seq, &out, nullptr);
	char path[32];
	uint32_t offset;
	return findPost(board_id, seq, out, path, offset);
}

bool BbsStore::deletePost(uint8_t board_id, uint32_t seq, const uint8_t* author)
{
	if (sharedBoardId(board_id)) {
		if (!author) return accessShared(board_id, seq, nullptr, nullptr);
		if (!readShared(board_id) || memcmp(_shared_head.origin, _shared_origin, PUBKEY_LEN)) return false;
		for (unsigned i = 0; i < _shared_head.count; ++i) {
			auto& e = _shared_entries[i];
			if (e.seq != seq || !e.owned || e.post.key.deleted() ||
			    memcmp(e.post.key.origin, author, PUBKEY_LEN)) continue;
			auto key = publicKey(e);
			key.counter |= SHARED_DELETED;
			e = {};
			e.seq = seq;
			e.hidden = 1;
			e.post.key = key;
			return writeShared(board_id);
		}
		return false;
	}
	char path[32];
	uint32_t offset;
	BoardPost post;
	if (!findPost(board_id, seq, post, path, offset)) return false;
	if (author && memcmp(post.author_pub, author, PUBKEY_LEN) != 0) return false;
	post.clear();
	_indexed_board = 0;
	if (!_backend->writeFileAt(path, offset, &post, 2)) return false;
	auto& count = _boards[findBoardIndex(board_id)].post_count;
	if (count) --count;
	return true;
}

bool BbsStore::togglePin(uint8_t board_id, uint32_t seq, bool& pinned_out)
{
	if (sharedBoardId(board_id)) return accessShared(board_id, seq, nullptr, &pinned_out);
	char path[32];
	uint32_t offset;
	BoardPost post;
	if (!findPost(board_id, seq, post, path, offset)) return false;
	post.pinned = !post.pinned;
	_indexed_board = 0;
	if (!_backend->writeFileAt(path, offset, &post, 2)) return false;
	pinned_out = post.pinned != 0;
	return true;
}

/* ── Private Mail ───────────────────────────────────────────────────── */

bool BbsStore::ensureMailHeader(FileHeader& hdr)
{
	if (!_backend) return false;
	const int p = _backend->probe("mail.dat");
	if (p < 0) return false;
	if (p == 0) {
		if (_backend->probe("mail.dat.tmp") != 0) return false;
		hdr = emptyHeader(PACKED_MAIL);
		return _backend->replaceFile("mail.dat", &hdr, sizeof(hdr), nullptr, 0);
	}
	size_t n = 0;
	return _backend->readFile("mail.dat", 0, &hdr, sizeof(hdr), &n) && n == sizeof(hdr) &&
	       headerValid(hdr, PACKED_MAIL) && hdr.count <= MAX_MAIL;
}

uint32_t BbsStore::sendMail(const uint8_t* from_pub, const char* from_name,
			    const uint8_t* to_pub, const char* text, uint32_t now,
			    MailError* err, bool bypass_quota)
{
	MailError dummy;
	MailError& e = err ? *err : dummy;
	e = MailError::Io;
	if (!from_pub || !to_pub || !text || !text[0] || !_backend) return 0;
	FileHeader hdr{};
	if (!ensureMailHeader(hdr)) return 0;

	const int cap = dynamicPackedLimit(_backend, sizeof(MailRecord), MAX_MAIL);
	const int sender_quota = (cap / 8 > MAIL_UNREAD_PER_SENDER) ? MAIL_UNREAD_PER_SENDER :
				 (cap / 8 > 0 ? cap / 8 : 1);
	int slots = (hdr.count < MAX_MAIL) ? (int)hdr.count : MAX_MAIL;
	int free_slot = -1;
	uint32_t free_ofs = 0, oldest_ofs = 0;
	size_t free_len = 0, oldest_len = 0;
	int oldest_read_slot = -1;
	uint32_t oldest_read_id = 0xFFFFFFFFu;
	int expired_slot = -1;
	uint32_t expired_id = 0xFFFFFFFFu, expired_ofs = 0;
	size_t expired_len = 0;
	int unread_from_sender = 0;

	uint32_t id = hdr.next_id ? hdr.next_id : 1;
	MailRecord tmp;
	uint32_t cursor = sizeof(hdr);
	for (int i = 0; i < slots; i++) {
		uint32_t ofs = cursor;
		size_t len = readMessage(_backend, "mail.dat", ofs, tmp, tmp.from_name);
		if (!len) return 0;
		cursor += len;
		if (!tmp.valid) {
			if (free_slot < 0) { free_slot = i; free_ofs = ofs; free_len = len; }
			continue;
		}
		if (tmp.id >= id && tmp.id < UINT32_MAX) id = tmp.id + 1;
		if (tmp.unread) {
			if (memcmp(tmp.from_pub, from_pub, PUBKEY_LEN) == 0) unread_from_sender++;
			if (now >= tmp.timestamp && now - tmp.timestamp >= MAIL_UNREAD_KEEP_SECS &&
			    tmp.id < expired_id) {
				expired_id = tmp.id;
				expired_slot = i;
				expired_ofs = ofs;
				expired_len = len;
			}
		} else if (tmp.id < oldest_read_id) {
			oldest_read_id = tmp.id;
			oldest_read_slot = i;
			oldest_ofs = ofs;
			oldest_len = len;
		}
	}

	if (!bypass_quota && unread_from_sender >= sender_quota) {
		e = MailError::Quota;
		return 0;
	}
	int target_slot = free_slot;
	if (target_slot < 0 && slots < cap) {
		target_slot = slots;
		hdr.count = (uint16_t)(slots + 1);
	}
	if (target_slot < 0) target_slot = oldest_read_slot;
	if (target_slot < 0 && expired_slot >= 0) {
		target_slot = expired_slot;
		oldest_ofs = expired_ofs;
		oldest_len = expired_len;
	}
	if (target_slot < 0) {
		e = MailError::Full;
		return 0;
	}

	if (id == UINT32_MAX) return 0;
	hdr.next_id = id + 1;

	MailRecord rec;
	rec.clear();
	rec.valid = 1;
	rec.unread = 1;
	rec.id = id;
	rec.timestamp = now;
	memcpy(rec.from_pub, from_pub, PUBKEY_LEN);
	memcpy(rec.to_pub, to_pub, PUBKEY_LEN);
	safeCopy(rec.from_name, sizeof(rec.from_name), from_name ? from_name : "anon");
	safeCopy(rec.text, sizeof(rec.text), text);

	if (cursor != _backend->fileSize("mail.dat")) return 0;
	PackedMessage<MailRecord> packed;
	packed.encode(rec, rec.from_name);
	const bool append = target_slot == slots;
	const uint32_t ofs = append ? cursor : (free_slot >= 0 ? free_ofs : oldest_ofs);
	const size_t removed = append ? 0 : (free_slot >= 0 ? free_len : oldest_len);
	if (!_backend->replaceRecord("mail.dat", &hdr, sizeof(hdr), ofs, &packed, packed.size(),
				     append ? cursor + packed.size() : cursor, removed)) return 0;
	_next_mail_id = hdr.next_id;
	e = MailError::None;
	return id;
}

uint16_t BbsStore::countUnreadMail(const uint8_t* to_pub)
{
	if (!to_pub || !_backend) return 0;
	FileHeader hdr{};
	if (!ensureMailHeader(hdr)) return 0;
	int slots = (hdr.count < MAX_MAIL) ? (int)hdr.count : MAX_MAIL;
	uint16_t cnt = 0;
	MailRecord tmp;
	uint32_t cursor = sizeof(hdr);
	for (int i = 0; i < slots; i++) {
		uint32_t ofs = cursor;
		size_t len = readMessage(_backend, "mail.dat", ofs, tmp, tmp.from_name);
		if (!len) return 0;
		cursor += len;
		if (tmp.valid && tmp.unread &&
		    memcmp(tmp.to_pub, to_pub, PUBKEY_LEN) == 0) {
			cnt++;
		}
	}
	return cnt;
}

int BbsStore::listInboxPage(const uint8_t* to_pub, int page, int per_page, MailRecord* out_mail,
			    int& total_mail, int& total_pages)
{
	total_mail = 0;
	total_pages = 1;
	if (!to_pub || per_page <= 0 || !_backend) return 0;
	FileHeader hdr{};
	if (!ensureMailHeader(hdr)) return 0;

	struct Key {
		uint32_t offset;
		uint32_t id;
	};
	Key keys[MAX_MAIL];
	int count = 0;
	int slots = (hdr.count < MAX_MAIL) ? (int)hdr.count : MAX_MAIL;
	MailRecord tmp;
	uint32_t cursor = sizeof(hdr);
	for (int i = 0; i < slots; i++) {
		uint32_t ofs = cursor;
		size_t len = readMessage(_backend, "mail.dat", ofs, tmp, tmp.from_name);
		if (!len) return 0;
		cursor += len;
		if (tmp.valid &&
		    memcmp(tmp.to_pub, to_pub, PUBKEY_LEN) == 0) {
			keys[count++] = Key{ofs, tmp.id};
		}
	}

	for (int i = 1; i < count; i++) {
		Key k = keys[i];
		int j = i - 1;
		while (j >= 0 && keys[j].id < k.id) {
			keys[j + 1] = keys[j];
			j--;
		}
		keys[j + 1] = k;
	}

	total_mail = count;
	total_pages = (count == 0) ? 1 : ((count + per_page - 1) / per_page);
	if (page < 1) page = 1;
	if (page > total_pages) page = total_pages;

	int start = (page - 1) * per_page;
	int out_n = 0;
	for (int i = start; i < count && out_n < per_page; i++) {
		if (readMessage(_backend, "mail.dat", keys[i].offset, out_mail[out_n], out_mail[out_n].from_name)) {
			out_n++;
		}
	}
	return out_n;
}

bool BbsStore::readMail(const uint8_t* to_pub, uint32_t mail_id, MailRecord& out)
{
	if (!to_pub || !_backend) return false;
	FileHeader hdr{};
	if (!ensureMailHeader(hdr)) return false;
	int slots = (hdr.count < MAX_MAIL) ? (int)hdr.count : MAX_MAIL;
	uint32_t cursor = sizeof(hdr);
	for (int i = 0; i < slots; i++) {
		uint32_t ofs = cursor;
		size_t len = readMessage(_backend, "mail.dat", ofs, out, out.from_name);
		if (!len) return 0;
		cursor += len;
		if (out.valid && out.id == mail_id &&
		    memcmp(out.to_pub, to_pub, PUBKEY_LEN) == 0) {
			if (out.unread) {
				out.unread = 0;
				_backend->writeFileAt("mail.dat", ofs, &out, 2);
			}
			return true;
		}
	}
	return false;
}

bool BbsStore::deleteMail(const uint8_t* to_pub, uint32_t mail_id)
{
	if (!to_pub || !_backend) return false;
	FileHeader hdr{};
	if (!ensureMailHeader(hdr)) return false;
	int slots = (hdr.count < MAX_MAIL) ? (int)hdr.count : MAX_MAIL;
	MailRecord tmp;
	uint32_t cursor = sizeof(hdr);
	for (int i = 0; i < slots; i++) {
		uint32_t ofs = cursor;
		size_t len = readMessage(_backend, "mail.dat", ofs, tmp, tmp.from_name);
		if (!len) return 0;
		cursor += len;
		if (tmp.valid && tmp.id == mail_id &&
		    memcmp(tmp.to_pub, to_pub, PUBKEY_LEN) == 0) {
			tmp.clear();
			return _backend->writeFileAt("mail.dat", ofs, &tmp, 2);
		}
	}
	return false;
}

#ifndef CONFIG_ZEPHCORE_BBS_LITE
/* ── Wall ───────────────────────────────────────────────────────────── */

bool BbsStore::ensureWallHeader(FileHeader& hdr)
{
	if (!_backend) return false;
	const int p = _backend->probe("wall.dat");
	if (p < 0) return false;
	if (p == 0) {
		if (_backend->probe("wall.dat.tmp") != 0) return false;
		hdr = emptyHeader(PACKED_WALL);
		return _backend->replaceFile("wall.dat", &hdr, sizeof(hdr), nullptr, 0);
	}
	size_t n = 0;
	if (!_backend->readFile("wall.dat", 0, &hdr, sizeof(hdr), &n) || n != sizeof(hdr)) {
		return false;
	}
	if (headerValid(hdr, PACKED_WALL) && hdr.count <= MAX_WALL) {
		return true;
	}
	return headerKnown(hdr) && hdr.record_size > 0 && hdr.record_size <= sizeof(WallEntry) &&
	       migrateLegacyWall(_backend, hdr) && hdr.count <= MAX_WALL;
}

uint32_t BbsStore::addWall(const uint8_t* author_pub, const char* author_name,
			   const char* text, uint32_t now)
{
	if (!author_pub || !text || !text[0] || !_backend) return 0;
	FileHeader hdr{};
	if (!ensureWallHeader(hdr)) return 0;

	const int cap = dynamicPackedLimit(_backend, sizeof(WallEntry), MAX_WALL);
	const int slots = (hdr.count < MAX_WALL) ? (int)hdr.count : MAX_WALL;
	int free_slot = -1;
	uint32_t free_ofs = 0, oldest_ofs = 0;
	size_t free_len = 0, oldest_len = 0;
	int oldest_slot = -1;
	uint32_t oldest_id = 0xFFFFFFFFu;
	uint32_t id = hdr.next_id ? hdr.next_id : 1;

	WallEntry tmp;
	uint32_t cursor = sizeof(hdr);
	for (int i = 0; i < slots; i++) {
		uint32_t ofs = cursor;
		size_t len = readMessage(_backend, "wall.dat", ofs, tmp, tmp.author_name);
		if (!len) return 0;
		cursor += len;
		if (!tmp.valid) {
			if (free_slot < 0) { free_slot = i; free_ofs = ofs; free_len = len; }
			continue;
		}
		if (tmp.id >= id && tmp.id < UINT32_MAX) id = tmp.id + 1;
		if (tmp.id < oldest_id) {
			oldest_id = tmp.id;
			oldest_slot = i;
			oldest_ofs = ofs;
			oldest_len = len;
		}
	}

	int target_slot = free_slot;
	if (target_slot < 0 && slots < cap) {
		target_slot = slots;
		hdr.count = (uint16_t)(slots + 1);
	}
	if (target_slot < 0) target_slot = oldest_slot;
	if (target_slot < 0 || id == UINT32_MAX) return 0;
	hdr.next_id = id + 1;

	WallEntry rec;
	rec.clear();
	rec.valid = 1;
	rec.id = id;
	rec.timestamp = now;
	memcpy(rec.author_pub, author_pub, PUBKEY_LEN);
	safeCopy(rec.author_name, sizeof(rec.author_name), author_name ? author_name : "anon");
	safeCopy(rec.text, sizeof(rec.text), text);

	if (cursor != _backend->fileSize("wall.dat")) return 0;
	PackedMessage<WallEntry> packed;
	packed.encode(rec, rec.author_name);
	const bool append = target_slot == slots;
	const uint32_t ofs = append ? cursor : (free_slot >= 0 ? free_ofs : oldest_ofs);
	const size_t removed = append ? 0 : (free_slot >= 0 ? free_len : oldest_len);
	if (!_backend->replaceRecord("wall.dat", &hdr, sizeof(hdr), ofs, &packed, packed.size(),
				     append ? cursor + packed.size() : cursor, removed)) return 0;
	_next_wall_id = hdr.next_id;
	return id;
}

int BbsStore::listWallPage(int page, int per_page, WallEntry* out_entries,
			   int& total_entries, int& total_pages) const
{
	total_entries = 0;
	total_pages = 1;
	if (!_backend) return 0;
	if (per_page <= 0) per_page = 1;

	FileHeader hdr{};
	size_t n = 0;
	if (!_backend->readFile("wall.dat", 0, &hdr, sizeof(hdr), &n) || n != sizeof(hdr) ||
	    !headerValid(hdr, PACKED_WALL)) return 0;

	struct Key { uint32_t ofs; uint32_t id; };
	Key keys[MAX_WALL];
	int count = 0;
	const int slots = (hdr.count < MAX_WALL) ? (int)hdr.count : MAX_WALL;
	WallEntry tmp;
	uint32_t cursor = sizeof(hdr);
	for (int i = 0; i < slots; i++) {
		uint32_t ofs = cursor;
		size_t len = readMessage(_backend, "wall.dat", ofs, tmp, tmp.author_name);
		if (!len) break;
		cursor += len;
		if (tmp.valid) keys[count++] = {ofs, tmp.id};
	}
	for (int i = 1; i < count; i++) {
		Key k = keys[i];
		int j = i - 1;
		while (j >= 0 && keys[j].id < k.id) {
			keys[j + 1] = keys[j];
			j--;
		}
		keys[j + 1] = k;
	}
	total_entries = count;
	total_pages = (count == 0) ? 1 : ((count + per_page - 1) / per_page);
	if (page < 1) page = 1;
	if (page > total_pages) page = total_pages;
	int start = (page - 1) * per_page;
	int out_n = 0;
	for (int i = start; i < count && out_n < per_page; i++) {
		if (readMessage(_backend, "wall.dat", keys[i].ofs, out_entries[out_n],
				out_entries[out_n].author_name)) {
			out_n++;
		}
	}
	return out_n;
}

/* ── Polls ──────────────────────────────────────────────────────────── */

uint32_t BbsStore::createPoll(const char* question, const char* const* options,
			      uint8_t option_count, uint32_t now)
{
	if (!question || !question[0] || !options || option_count < 2 ||
	    option_count > POLL_MAX_OPTIONS || !_backend) {
		return 0;
	}
	int slot = -1;
	uint32_t oldest_id = 0xFFFFFFFFu;
	int oldest_slot = 0;
	for (int i = 0; i < MAX_POLLS; i++) {
		if (!_polls[i].valid) {
			slot = i;
			break;
		}
		if (_polls[i].id < oldest_id) {
			oldest_id = _polls[i].id;
			oldest_slot = i;
		}
	}
	if (slot < 0) slot = oldest_slot;

	uint32_t id = _next_poll_id++;
	PollRecord& p = _polls[slot];
	const PollRecord previous = p;
	p.clear();
	p.valid = 1;
	p.id = id;
	p.timestamp = now;
	p.option_count = option_count;
	safeCopy(p.question, sizeof(p.question), question);
	for (uint8_t i = 0; i < option_count; i++) {
		safeCopy(p.options[i].label, sizeof(p.options[i].label), options[i]);
	}
	if (!savePolls()) {
		p = previous;
		_next_poll_id = id;
		return 0;
	}
	return id;
}

int BbsStore::pollCount() const
{
	int count = 0;
	for (int i = 0; i < MAX_POLLS; i++) {
		if (_polls[i].valid) count++;
	}
	return count;
}

const PollRecord* BbsStore::latestPoll() const
{
	const PollRecord* latest = nullptr;
	for (int i = 0; i < MAX_POLLS; i++) {
		if (_polls[i].valid && (!latest || _polls[i].id > latest->id)) latest = &_polls[i];
	}
	return latest;
}

int BbsStore::votePoll(uint32_t poll_id, uint8_t option_1based, const uint8_t* voter_pub)
{
	if (!voter_pub) return -1;
	for (int i = 0; i < MAX_POLLS; i++) {
		if (!_polls[i].valid || _polls[i].id != poll_id) continue;
		PollRecord& p = _polls[i];
		if (p.closed) return -2;
		if (option_1based < 1 || option_1based > p.option_count) return -1;

		uint32_t h = pubkeyHash32(voter_pub);
		for (uint8_t v = 0; v < p.voter_count; v++) {
			if (p.voter_hashes[v] == h) {
				return -2;
			}
		}
		if (p.voter_count >= POLL_MAX_VOTERS) return -3;
		const PollRecord previous = p;
		p.options[option_1based - 1].votes++;
		p.voter_hashes[p.voter_count++] = h;
		if (!savePolls()) {
			p = previous;
			return -4;
		}
		return 0;
	}
	return -1;
}

/* ── Bulletins ──────────────────────────────────────────────────────── */

bool BbsStore::setBulletin(const char* key, const char* title, const char* body, uint32_t now)
{
	if (!key || !key[0] || !title || !body || !_backend) return false;
	int slot = -1;
	uint8_t max_id = 0;
	for (int i = 0; i < MAX_BULLETINS; i++) {
		if (_bulletins[i].valid) {
			if (ciCompare(_bulletins[i].key, key) == 0) {
				slot = i;
				break;
			}
			if (_bulletins[i].id > max_id) max_id = _bulletins[i].id;
		} else if (slot < 0) {
			slot = i;
		}
	}
	if (slot < 0) return false;

	BulletinRecord& b = _bulletins[slot];
	const BulletinRecord previous = b;
	if (!b.valid) {
		b.clear();
		b.valid = 1;
		b.id = (uint8_t)(max_id + 1);
	}
	b.updated_at = now;
	safeCopy(b.key, sizeof(b.key), key);
	safeCopy(b.title, sizeof(b.title), title);
	safeCopy(b.body, sizeof(b.body), body);
	if (!saveBulletins()) {
		b = previous;
		return false;
	}
	return true;
}

int BbsStore::bulletinCount() const
{
	int count = 0;
	for (int i = 0; i < MAX_BULLETINS; i++) {
		if (_bulletins[i].valid) count++;
	}
	return count;
}

const BulletinRecord* BbsStore::bulletinAt(int index) const
{
	for (int i = 0; i < MAX_BULLETINS; i++) {
		if (_bulletins[i].valid && index-- == 0) return &_bulletins[i];
	}
	return nullptr;
}

const BulletinRecord* BbsStore::getBulletin(uint8_t id_or_1based) const
{
	int ordinal = 0;
	for (int i = 0; i < MAX_BULLETINS; i++) {
		if (_bulletins[i].valid) {
			ordinal++;
			if (_bulletins[i].id == id_or_1based || ordinal == id_or_1based) {
				return &_bulletins[i];
			}
		}
	}
	return nullptr;
}

const BulletinRecord* BbsStore::getBulletinByKey(const char* key) const
{
	if (!key || !key[0]) return nullptr;
	for (int i = 0; i < MAX_BULLETINS; i++) {
		if (_bulletins[i].valid && ciCompare(_bulletins[i].key, key) == 0) {
			return &_bulletins[i];
		}
	}
	return nullptr;
}

#endif
/* ── Stats ──────────────────────────────────────────────────────────── */

void BbsStore::getStats(BbsStats& out) const
{
	memset(&out, 0, sizeof(out));
	out.users = (uint16_t)countUsers();
	for (int i = 0; i < MAX_BOARDS; i++) {
		if (_boards[i].valid) {
			out.boards++;
			out.posts += _boards[i].post_count;
		}
	}
#ifndef CONFIG_ZEPHCORE_BBS_LITE
	for (int i = 0; i < MAX_POLLS; i++) {
		if (_polls[i].valid) out.polls++;
	}
	for (int i = 0; i < MAX_BULLETINS; i++) {
		if (_bulletins[i].valid) out.bulletins++;
	}
#endif
	if (_backend) {
		FileHeader hdr{};
		size_t n = 0;
#ifndef CONFIG_ZEPHCORE_BBS_LITE
		if (_backend->readFile("wall.dat", 0, &hdr, sizeof(hdr), &n) && n == sizeof(hdr) &&
		    headerValid(hdr, PACKED_WALL)) {
			int slots = (hdr.count < MAX_WALL) ? (int)hdr.count : MAX_WALL;
			WallEntry tmp;
			uint32_t cursor = sizeof(hdr);
			for (int i = 0; i < slots; i++) {
				size_t len = readMessage(_backend, "wall.dat", cursor, tmp, tmp.author_name);
				if (!len) break;
				cursor += len;
				if (tmp.valid) out.wall++;
			}
		}
#endif
		if (_backend->readFile("mail.dat", 0, &hdr, sizeof(hdr), &n) && n == sizeof(hdr) &&
		    headerValid(hdr, PACKED_MAIL)) {
			int slots = (hdr.count < MAX_MAIL) ? (int)hdr.count : MAX_MAIL;
			MailRecord tmp;
			uint32_t cursor = sizeof(hdr);
			for (int i = 0; i < slots; i++) {
				size_t len = readMessage(_backend, "mail.dat", cursor, tmp, tmp.from_name);
				if (!len) break;
				cursor += len;
				if (tmp.valid) {
					out.mail++;
				}
			}
		}
		if (readGameHeader(_backend, "games/chess.dat", sizeof(ChessMatch), hdr)) {
			int slots = (hdr.count < MAX_CHESS_MATCHES) ? (int)hdr.count : MAX_CHESS_MATCHES;
			ChessMatch cm;
			for (int i = 0; i < slots; i++) {
				uint32_t ofs = (uint32_t)(sizeof(hdr) + (size_t)i * sizeof(ChessMatch));
				size_t got = 0;
				if (_backend->readFile("games/chess.dat", ofs, &cm, sizeof(cm), &got) &&
				    got == sizeof(cm) && cm.valid && cm.status == GAME_ACTIVE) {
					out.active_games++;
				}
			}
		}
		if (readGameHeader(_backend, "games/checkers.dat", sizeof(CheckersMatch), hdr)) {
			int slots = (hdr.count < MAX_CHECKERS_MATCHES) ? (int)hdr.count : MAX_CHECKERS_MATCHES;
			CheckersMatch km;
			for (int i = 0; i < slots; i++) {
				uint32_t ofs = (uint32_t)(sizeof(hdr) + (size_t)i * sizeof(CheckersMatch));
				size_t got = 0;
				if (_backend->readFile("games/checkers.dat", ofs, &km, sizeof(km), &got) &&
				    got == sizeof(km) && km.valid && km.status == GAME_ACTIVE) {
					out.active_games++;
				}
			}
		}
		const uint32_t block = _backend->getUsage(out.fs_used_bytes, out.fs_total_bytes);
		out.local_post_limit = localPostLimit(out.fs_total_bytes, block);
	}
}

/* ── Games & Hall of Fame (Phase 2) ─────────────────────────────────── */

bool BbsStore::ensureGameHeader(const char* path, size_t record_size, FileHeader& hdr)
{
	if (!_backend) return false;
	const int p = _backend->probe(path);
	if (p < 0) return false;
	if (p == 0) {
		hdr = emptyHeader(record_size);
		return _backend->replaceFile(path, &hdr, sizeof(hdr), nullptr, 0);
	}
	return readGameHeader(_backend, path, record_size, hdr);
}

template <typename MatchT, int MaxSlots>
static uint32_t createMatchFile(Backend* b, const char* path, FileHeader hdr, const uint8_t* white_pub,
				const char* white_name, const uint8_t* black_pub,
				const char* black_name, bool vs_bot, bool bot_white, uint32_t now,
				void (*initFn)(MatchT&, uint32_t, const uint8_t*, const char*,
					       const uint8_t*, const char*, bool, uint32_t))
{
	const bool white_is_key = !(vs_bot && bot_white);
	const bool black_is_key = !(vs_bot && !bot_white);
	int slots = (hdr.count < MaxSlots) ? (int)hdr.count : MaxSlots;
	int free_slot = -1;
	int oldest_done = -1;
	uint32_t oldest_done_ts = 0xFFFFFFFFu;
	int active_white = 0;
	int active_black = 0;

	uint32_t id = hdr.next_id ? hdr.next_id : 1;
	MatchT tmp;
	for (int i = 0; i < slots; i++) {
		uint32_t ofs = (uint32_t)(sizeof(hdr) + (size_t)i * sizeof(MatchT));
		size_t got = 0;
		if (!b->readFile(path, ofs, &tmp, sizeof(tmp), &got) || got != sizeof(tmp)) {
			return 0;
		}
		if (!tmp.valid) {
			if (free_slot < 0) free_slot = i;
			continue;
		}
		if (tmp.id >= id && tmp.id < UINT32_MAX) id = tmp.id + 1;
		if (tmp.status == GAME_ACTIVE) {
			if (white_is_key && matchSideOf(tmp, white_pub) >= 0) active_white++;
			if (black_is_key && matchSideOf(tmp, black_pub) >= 0) active_black++;
		} else if (tmp.updated_at <= oldest_done_ts) {
			oldest_done_ts = tmp.updated_at;
			oldest_done = i;
		}
	}
	if (active_white >= MAX_ACTIVE_MATCHES_PER_KEY || active_black >= MAX_ACTIVE_MATCHES_PER_KEY) {
		return 0;
	}
	int target_slot = free_slot;
	if (target_slot < 0 && slots < MaxSlots) {
		target_slot = slots;
		hdr.count = (uint16_t)(slots + 1);
	}
	if (target_slot < 0) target_slot = oldest_done;
	if (target_slot < 0) return 0;

	if (id == UINT32_MAX) return 0;
	hdr.next_id = id + 1;

	MatchT rec;
	initFn(rec, id, white_pub, white_name, black_pub, black_name, vs_bot, now);
	rec.bot_white = (vs_bot && bot_white) ? 1 : 0;
	uint32_t ofs = (uint32_t)(sizeof(hdr) + (size_t)target_slot * sizeof(MatchT));
	if (!b->replaceRecord(path, &hdr, sizeof(hdr), ofs, &rec, sizeof(rec),
				     sizeof(hdr) + hdr.count * sizeof(rec))) {
		return 0;
	}
	return id;
}

template <typename MatchT, int MaxSlots>
static bool findMatchFile(Backend* b, const char* path, uint32_t id, MatchT& out, uint32_t* ofs_out = nullptr)
{
	FileHeader hdr{};
	if (!readGameHeader(b, path, sizeof(MatchT), hdr)) {
		return false;
	}
	int slots = (hdr.count < MaxSlots) ? (int)hdr.count : MaxSlots;
	for (int i = 0; i < slots; i++) {
		uint32_t ofs = (uint32_t)(sizeof(hdr) + (size_t)i * sizeof(MatchT));
		size_t got = 0;
		if (b->readFile(path, ofs, &out, sizeof(out), &got) && got == sizeof(out) &&
		    out.valid && out.id == id) {
			if (ofs_out) *ofs_out = ofs;
			return true;
		}
	}
	return false;
}

template <typename MatchT, int MaxSlots>
static int listMatchesFile(Backend* b, const char* path, const uint8_t* pubkey, MatchT* out, int max_out)
{
	FileHeader hdr{};
	if (!readGameHeader(b, path, sizeof(MatchT), hdr)) {
		return 0;
	}
	int slots = (hdr.count < MaxSlots) ? (int)hdr.count : MaxSlots;
	int count = 0;
	MatchT tmp;
	for (int i = 0; i < slots && count < max_out; i++) {
		uint32_t ofs = (uint32_t)(sizeof(hdr) + (size_t)i * sizeof(MatchT));
		size_t got = 0;
		if (!b->readFile(path, ofs, &tmp, sizeof(tmp), &got) || got != sizeof(tmp) || !tmp.valid) {
			continue;
		}
		if (!pubkey || matchSideOf(tmp, pubkey) >= 0) {
			out[count++] = tmp;
		}
	}
	/* Active matches first, then most recently updated. */
	for (int i = 1; i < count; i++) {
		MatchT k = out[i];
		int j = i - 1;
		while (j >= 0 &&
		       ((out[j].status != GAME_ACTIVE && k.status == GAME_ACTIVE) ||
			((out[j].status == GAME_ACTIVE) == (k.status == GAME_ACTIVE) &&
			 out[j].updated_at < k.updated_at))) {
			out[j + 1] = out[j];
			j--;
		}
		out[j + 1] = k;
	}
	return count;
}

uint32_t BbsStore::createChessMatch(const uint8_t* white_pub, const char* white_name,
				    const uint8_t* black_pub, const char* black_name,
				    bool vs_bot, bool bot_white, uint32_t now)
{
	FileHeader hdr{};
	if (!ensureGameHeader("games/chess.dat", sizeof(ChessMatch), hdr)) return 0;
	return createMatchFile<ChessMatch, MAX_CHESS_MATCHES>(
		_backend, "games/chess.dat", hdr, white_pub, white_name, black_pub, black_name,
		vs_bot, bot_white, now, chessInit);
}

bool BbsStore::getChessMatch(uint32_t match_id, ChessMatch& out)
{
	if (!_backend) return false;
	return findMatchFile<ChessMatch, MAX_CHESS_MATCHES>(_backend, "games/chess.dat", match_id, out);
}

bool BbsStore::saveChessMatch(const ChessMatch& m)
{
	if (!_backend || !m.valid) return false;
	ChessMatch dummy;
	uint32_t ofs = 0;
	if (!findMatchFile<ChessMatch, MAX_CHESS_MATCHES>(_backend, "games/chess.dat", m.id, dummy, &ofs)) {
		return false;
	}
	return _backend->writeFileAt("games/chess.dat", ofs, &m, sizeof(m));
}

int BbsStore::listChessMatches(const uint8_t* pubkey, ChessMatch* out, int max_out)
{
	if (!_backend || max_out <= 0) return 0;
	return listMatchesFile<ChessMatch, MAX_CHESS_MATCHES>(_backend, "games/chess.dat", pubkey, out, max_out);
}

uint32_t BbsStore::createCheckersMatch(const uint8_t* white_pub, const char* white_name,
				       const uint8_t* black_pub, const char* black_name,
				       bool vs_bot, bool bot_white, uint32_t now)
{
	FileHeader hdr{};
	if (!ensureGameHeader("games/checkers.dat", sizeof(CheckersMatch), hdr)) return 0;
	return createMatchFile<CheckersMatch, MAX_CHECKERS_MATCHES>(
		_backend, "games/checkers.dat", hdr, white_pub, white_name, black_pub, black_name,
		vs_bot, bot_white, now, checkersInit);
}

bool BbsStore::getCheckersMatch(uint32_t match_id, CheckersMatch& out)
{
	if (!_backend) return false;
	return findMatchFile<CheckersMatch, MAX_CHECKERS_MATCHES>(_backend, "games/checkers.dat", match_id, out);
}

bool BbsStore::saveCheckersMatch(const CheckersMatch& m)
{
	if (!_backend || !m.valid) return false;
	CheckersMatch dummy;
	uint32_t ofs = 0;
	if (!findMatchFile<CheckersMatch, MAX_CHECKERS_MATCHES>(_backend, "games/checkers.dat", m.id, dummy, &ofs)) {
		return false;
	}
	return _backend->writeFileAt("games/checkers.dat", ofs, &m, sizeof(m));
}

int BbsStore::listCheckersMatches(const uint8_t* pubkey, CheckersMatch* out, int max_out)
{
	if (!_backend || max_out <= 0) return 0;
	return listMatchesFile<CheckersMatch, MAX_CHECKERS_MATCHES>(_backend, "games/checkers.dat", pubkey, out, max_out);
}

uint16_t BbsStore::countPendingTurns(const uint8_t* pubkey)
{
	if (!pubkey || !_backend) return 0;
	uint16_t turns = 0;
	FileHeader hdr{};
	if (readGameHeader(_backend, "games/chess.dat", sizeof(ChessMatch), hdr)) {
		int slots = (hdr.count < MAX_CHESS_MATCHES) ? (int)hdr.count : MAX_CHESS_MATCHES;
		ChessMatch cm;
		for (int i = 0; i < slots; i++) {
			uint32_t ofs = (uint32_t)(sizeof(hdr) + (size_t)i * sizeof(ChessMatch));
			size_t got = 0;
			if (!_backend->readFile("games/chess.dat", ofs, &cm, sizeof(cm), &got) ||
			    got != sizeof(cm) || !cm.valid || cm.status != GAME_ACTIVE) {
				continue;
			}
			if (matchSideOf(cm, pubkey) == cm.turn) {
				turns++;
			}
		}
	}
	if (readGameHeader(_backend, "games/checkers.dat", sizeof(CheckersMatch), hdr)) {
		int slots = (hdr.count < MAX_CHECKERS_MATCHES) ? (int)hdr.count : MAX_CHECKERS_MATCHES;
		CheckersMatch km;
		for (int i = 0; i < slots; i++) {
			uint32_t ofs = (uint32_t)(sizeof(hdr) + (size_t)i * sizeof(CheckersMatch));
			size_t got = 0;
			if (!_backend->readFile("games/checkers.dat", ofs, &km, sizeof(km), &got) ||
			    got != sizeof(km) || !km.valid || km.status != GAME_ACTIVE) {
				continue;
			}
			if (matchSideOf(km, pubkey) == km.turn) {
				turns++;
			}
		}
	}
	return turns;
}

template <typename MatchT, int MaxSlots>
static bool findBotTurnFile(Backend* b, const char* path, uint8_t kind, PendingBotTask& out)
{
	FileHeader hdr{};
	if (!readGameHeader(b, path, sizeof(MatchT), hdr)) {
		return false;
	}
	const int slots = (hdr.count < MaxSlots) ? (int)hdr.count : MaxSlots;
	MatchT m;
	for (int i = 0; i < slots; i++) {
		uint32_t ofs = (uint32_t)(sizeof(hdr) + (size_t)i * sizeof(MatchT));
		size_t got = 0;
		if (!b->readFile(path, ofs, &m, sizeof(m), &got) || got != sizeof(m) || !botToMove(m)) {
			continue;
		}
		out.clear();
		out.valid = true;
		out.game_kind = kind;
		out.match_id = m.id;
		memcpy(out.reply_to_pub, m.bot_white ? m.black_pub : m.white_pub, PUBKEY_LEN);
		out.client_mode = true;
		out.seq[0] = '0';
		return true;
	}
	return false;
}

bool BbsStore::findBotTurn(PendingBotTask& out)
{
	if (!_backend) return false;
	return findBotTurnFile<ChessMatch, MAX_CHESS_MATCHES>(_backend, "games/chess.dat", GAME_KIND_CHESS, out) ||
	       findBotTurnFile<CheckersMatch, MAX_CHECKERS_MATCHES>(_backend, "games/checkers.dat",
								     GAME_KIND_CHECKERS, out);
}

void BbsStore::updateMatchElo(const uint8_t* white_pub, const uint8_t* black_pub,
			      bool is_chess, uint8_t status)
{
	if (status == GAME_ACTIVE) return;
	int wi = findUserByPubKey(white_pub);
	int bi = findUserByPubKey(black_pub);
	if (wi < 0 && bi < 0) return;

	int rw = (wi >= 0) ? (is_chess ? _users[wi].chess_elo : _users[wi].checkers_elo) : DEFAULT_ELO;
	int rb = (bi >= 0) ? (is_chess ? _users[bi].chess_elo : _users[bi].checkers_elo) : DEFAULT_ELO;

	/* Integer approximation of Elo expected score (K=32, 400-point scale). */
	int diff = rb - rw;
	if (diff > 400) diff = 400;
	if (diff < -400) diff = -400;
	int exp_w_pct = 50 + (diff * -38) / 400;  // 12%..88%
	int actual_w_pct = (status == GAME_WHITE_WIN) ? 100 : (status == GAME_DRAW ? 50 : 0);
	int delta = (32 * (actual_w_pct - exp_w_pct)) / 100;

	int n_rw = rw + delta;
	int n_rb = rb - delta;
	if (n_rw < 400) n_rw = 400;
	if (n_rb < 400) n_rb = 400;

	if (wi >= 0) {
		if (is_chess) _users[wi].chess_elo = (uint16_t)n_rw;
		else _users[wi].checkers_elo = (uint16_t)n_rw;
		_users_dirty = true;
	}
	if (bi >= 0) {
		if (is_chess) _users[bi].chess_elo = (uint16_t)n_rb;
		else _users[bi].checkers_elo = (uint16_t)n_rb;
		_users_dirty = true;
	}
}

uint16_t BbsStore::addDoorsScore(int user_idx, uint16_t pts, uint32_t now)
{
	UserRecord* u = getUserMut(user_idx);
	if (!u || pts == 0) return 0;
	const uint16_t day = (uint16_t)(now / 86400u);
	if (u->doors_day != day) {
		u->doors_day = day;
		u->doors_day_pts = 0;
	}
	const uint16_t room = DOORS_DAILY_POINTS_MAX - u->doors_day_pts;
	const uint16_t award = pts < room ? pts : room;
	if (award == 0) return 0;
	u->doors_day_pts = (uint16_t)(u->doors_day_pts + award);
	u->doors_score = (u->doors_score <= (uint16_t)(65535u - award)) ? (uint16_t)(u->doors_score + award)
									 : 65535u;
	_users_touched = true;
	return award;
}

int BbsStore::listHallOfFame(int* out_indices, int max_out, uint8_t sort_by) const
{
	if (!out_indices || max_out <= 0) return 0;
	int all[MAX_USERS];
	int total = 0;
	for (int i = 0; i < MAX_USERS; i++) {
		if (_users[i].valid) all[total++] = i;
	}
	auto metric = [&](int idx) -> uint16_t {
		if (sort_by == 0) return _users[idx].chess_elo;
		if (sort_by == 1) return _users[idx].checkers_elo;
		return _users[idx].doors_score;
	};
	for (int i = 1; i < total; i++) {
		int k = all[i];
		int j = i - 1;
		while (j >= 0 && metric(all[j]) < metric(k)) {
			all[j + 1] = all[j];
			j--;
		}
		all[j + 1] = k;
	}
	int n = total < max_out ? total : max_out;
	for (int i = 0; i < n; i++) out_indices[i] = all[i];
	return n;
}

#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS
/* The cache is rebuilt by the next poll, so one that cannot be read back is dropped. */
void BbsStore::loadFeeds()
{
	_feeds.clear();
	FileHeader hdr{};
	size_t n = 0;
	if (!_backend->readFile(FEEDS_PATH, 0, &hdr, sizeof(hdr), &n) || n != sizeof(hdr) ||
	    !headerValid(hdr, sizeof(FeedCache)) || hdr.count != 1) {
		return;
	}
	FeedCache tmp;
	if (_backend->readFile(FEEDS_PATH, sizeof(hdr), &tmp, sizeof(tmp), &n) && n == sizeof(tmp)) {
		sanitize(tmp);
		_feeds = tmp;
	}
}

bool BbsStore::saveFeeds()
{
	if (!_backend) return false;
	FileHeader hdr = emptyHeader(sizeof(FeedCache));
	hdr.count = 1;
	return _backend->replaceFile(FEEDS_PATH, &hdr, sizeof(hdr), &_feeds, sizeof(_feeds));
}

bool BbsStore::updateFeeds(const WeatherFeed* w, const SolarFeed* s, const RssFeed* r)
{
	if (w) _feeds.weather = *w;
	if (s) _feeds.solar = *s;
	if (r) _feeds.rss = *r;
	return saveFeeds();
}
#endif

#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA
/* ── Rich media ─────────────────────────────────────────────────────── */

static void mediaPath(uint32_t id, char* out, size_t cap)
{
	snprintf(out, cap, "media/m_%u.bin", (unsigned)id);
}

bool BbsStore::saveMedia()
{
	return saveArrayFile(_backend, MEDIA_INDEX_PATH, _media, MAX_MEDIA_ITEMS, _next_media_id);
}

int BbsStore::countMedia() const
{
	int c = 0;
	for (int i = 0; i < MAX_MEDIA_ITEMS; i++) {
		if (_media[i].valid) c++;
	}
	return c;
}

int BbsStore::listMediaPage(int& page, int per_page, MediaRecord* out,
			    int& total, int& total_pages) const
{
	int idxs[MAX_MEDIA_ITEMS];
	total = 0;
	for (int i = 0; i < MAX_MEDIA_ITEMS; i++) {
		if (_media[i].valid) idxs[total++] = i;
	}
	/* Newest ID first */
	for (int i = 1; i < total; i++) {
		int k = idxs[i];
		int j = i - 1;
		while (j >= 0 && _media[idxs[j]].id < _media[k].id) {
			idxs[j + 1] = idxs[j];
			j--;
		}
		idxs[j + 1] = k;
	}
	total_pages = (total == 0) ? 1 : ((total + per_page - 1) / per_page);
	if (page < 1) page = 1;
	if (page > total_pages) page = total_pages;
	int start = (page - 1) * per_page;
	int got = 0;
	for (int i = start; i < total && got < per_page; i++) {
		out[got++] = _media[idxs[i]];
	}
	return got;
}

bool BbsStore::getMedia(uint32_t id, MediaRecord& out) const
{
	for (int i = 0; i < MAX_MEDIA_ITEMS; i++) {
		if (_media[i].valid && _media[i].id == id) {
			out = _media[i];
			return true;
		}
	}
	return false;
}

bool BbsStore::readMediaChunk(uint32_t id, uint16_t chunk_idx_0based, uint8_t* out, size_t& out_len)
{
	out_len = 0;
	if (!out || !_backend) return false;
	MediaRecord rec{};
	if (!getMedia(id, rec) || chunk_idx_0based >= rec.chunk_count) return false;

	uint32_t ofs = (uint32_t)chunk_idx_0based * (uint32_t)MEDIA_CHUNK_BYTES;
	if (ofs >= rec.size_bytes) return false;
	size_t want = rec.size_bytes - ofs;
	if (want > MEDIA_CHUNK_BYTES) want = MEDIA_CHUNK_BYTES;

	char path[32];
	mediaPath(id, path, sizeof(path));
	size_t got = 0;
	if (!_backend->readFile(path, ofs, out, want, &got) || got != want) {
		return false;
	}
	out_len = got;
	return true;
}

bool BbsStore::deleteMedia(uint32_t id)
{
	if (!_backend) return false;
	for (int i = 0; i < MAX_MEDIA_ITEMS; i++) {
		if (_media[i].valid && _media[i].id == id) {
			const MediaRecord removed = _media[i];
			_media[i].clear();
			if (!saveMedia()) {
				_media[i] = removed;
				return false;
			}
			char path[32];
			mediaPath(id, path, sizeof(path));
			_backend->removeFile(path);
			return true;
		}
	}
	return false;
}

int BbsStore::pickUploadSlot(const uint8_t* author_pub, uint32_t now) const
{
	int free_slot = -1;
	int idle_slot = -1;
	for (int i = 0; i < MAX_MEDIA_UPLOADS; i++) {
		const MediaUploadSlot& u = _uploads[i];
		if (!u.active) {
			if (free_slot < 0) free_slot = i;
		} else if (memcmp(u.author_pub, author_pub, PUBKEY_LEN) == 0) {
			return i;
		} else if (idle_slot < 0 && now >= u.last_at && now - u.last_at >= MEDIA_SLOT_IDLE_SECS) {
			idle_slot = i;
		}
	}
	return free_slot >= 0 ? free_slot : idle_slot;
}

int BbsStore::mediaDestination(const uint8_t* author_pub, bool sysop) const
{
	int own = 0;
	int own_oldest = -1;
	int free_idx = -1;
	for (int i = 0; i < MAX_MEDIA_ITEMS; i++) {
		const MediaRecord& m = _media[i];
		if (!m.valid) {
			if (free_idx < 0) free_idx = i;
		} else if (memcmp(m.author_pub, author_pub, PUBKEY_LEN) == 0) {
			own++;
			if (own_oldest < 0 || m.id < _media[own_oldest].id) own_oldest = i;
		}
	}
	if (!sysop && own >= MEDIA_USER_QUOTA) return own_oldest;
	return free_idx >= 0 ? free_idx : own_oldest;
}

int BbsStore::beginMediaUpload(const uint8_t* author_pub, const char* author_name, uint8_t kind,
			       uint16_t size_bytes, uint16_t expected_crc16, const char* title,
			       uint32_t now, bool sysop)
{
	if (!_backend || !author_pub || size_bytes == 0 || size_bytes > MEDIA_MAX_BYTES) return MEDIA_ERR_IO;
	if (kind != MEDIA_ANSI && kind != MEDIA_IMAGE && kind != MEDIA_AUDIO) return MEDIA_ERR_IO;

	if (mediaDestination(author_pub, sysop) < 0) return MEDIA_ERR_FULL;
	const int slot = pickUploadSlot(author_pub, now);
	if (slot < 0) return MEDIA_ERR_BUSY;

	char tmp[32];
	snprintf(tmp, sizeof(tmp), "media/tmp_%d.bin", slot);
	_backend->removeFile(tmp);

	MediaUploadSlot& u = _uploads[slot];
	u.clear();
	u.active = 1;
	u.kind = kind;
	u.sysop = sysop ? 1 : 0;
	u.expected_size = size_bytes;
	u.chunk_count = (uint16_t)((size_bytes + MEDIA_CHUNK_BYTES - 1) / MEDIA_CHUNK_BYTES);
	u.expected_crc16 = expected_crc16;
	u.started_at = now;
	u.last_at = now;
	memcpy(u.author_pub, author_pub, PUBKEY_LEN);
	sanitizeHandle(author_name, u.author_name, sizeof(u.author_name));
	copyValueField((title && title[0]) ? title : "media", u.title, sizeof(u.title));
	return slot;
}

bool BbsStore::putMediaChunk(int slot, const uint8_t* author_pub, uint16_t chunk_idx_0based,
			     const uint8_t* data, size_t len, uint32_t now)
{
	if (!_backend || !author_pub || !data || slot < 0 || slot >= MAX_MEDIA_UPLOADS) return false;
	MediaUploadSlot& u = _uploads[slot];
	if (!u.active || memcmp(u.author_pub, author_pub, PUBKEY_LEN) != 0) return false;
	if (chunk_idx_0based >= u.chunk_count) return false;

	uint32_t ofs = (uint32_t)chunk_idx_0based * (uint32_t)MEDIA_CHUNK_BYTES;
	size_t remain = u.expected_size - ofs;
	size_t expected_len = (remain > MEDIA_CHUNK_BYTES) ? MEDIA_CHUNK_BYTES : remain;
	if (len != expected_len) return false;

	char tmp[32];
	snprintf(tmp, sizeof(tmp), "media/tmp_%d.bin", slot);
	if (!_backend->writeFileAt(tmp, ofs, data, len)) return false;

	u.received_mask |= (1ULL << chunk_idx_0based);
	u.last_at = now;
	return true;
}

uint32_t BbsStore::commitMediaUpload(int slot, const uint8_t* author_pub, uint32_t now, int& err_code)
{
	err_code = MEDIA_ERR_IO;
	if (!_backend || !author_pub || slot < 0 || slot >= MAX_MEDIA_UPLOADS) return 0;
	MediaUploadSlot& u = _uploads[slot];
	if (!u.active || memcmp(u.author_pub, author_pub, PUBKEY_LEN) != 0) return 0;

	uint64_t need_mask = (u.chunk_count >= 64) ? ~0ULL : ((1ULL << u.chunk_count) - 1ULL);
	if ((u.received_mask & need_mask) != need_mask) {
		err_code = MEDIA_ERR_INCOMPLETE;
		return 0;
	}

	char tmp[32];
	snprintf(tmp, sizeof(tmp), "media/tmp_%d.bin", slot);
	uint8_t chunk[MEDIA_CHUNK_BYTES];
	uint16_t crc = 0xFFFFU;
	for (uint16_t c = 0; c < u.chunk_count; c++) {
		uint32_t ofs = (uint32_t)c * (uint32_t)MEDIA_CHUNK_BYTES;
		size_t remain = u.expected_size - ofs;
		size_t want = (remain > MEDIA_CHUNK_BYTES) ? MEDIA_CHUNK_BYTES : remain;
		size_t got = 0;
		if (!_backend->readFile(tmp, ofs, chunk, want, &got) || got != want) {
			err_code = MEDIA_ERR_IO;
			return 0;
		}
		crc = crc16Ccitt(chunk, want, crc);
	}
	if (crc != u.expected_crc16) {
		err_code = MEDIA_ERR_BAD_CRC;
		return 0;
	}

	const int dst_slot = mediaDestination(u.author_pub, u.sysop != 0);
	if (dst_slot < 0) {
		err_code = MEDIA_ERR_FULL;
		return 0;
	}

	/* The new file and the index are in place before the evicted file goes, so a
	 * failure or a power cut leaves at worst an unlisted file, never a listed one missing. */
	const MediaRecord evicted = _media[dst_slot];
	const uint32_t new_id = _next_media_id;
	char final_path[32];
	mediaPath(new_id, final_path, sizeof(final_path));
	if (!_backend->renameFile(tmp, final_path)) {
		err_code = MEDIA_ERR_IO;
		return 0;
	}

	MediaRecord& rec = _media[dst_slot];
	rec.clear();
	rec.valid = 1;
	rec.kind = u.kind;
	rec.size_bytes = u.expected_size;
	rec.chunk_count = u.chunk_count;
	rec.crc16 = crc;
	rec.id = new_id;
	rec.created_at = now;
	memcpy(rec.author_pub, u.author_pub, PUBKEY_LEN);
	safeCopy(rec.author_name, sizeof(rec.author_name), u.author_name);
	safeCopy(rec.title, sizeof(rec.title), u.title);
	_next_media_id = new_id + 1;
	u.clear();
	if (!saveMedia()) {
		_media[dst_slot] = evicted;
		_next_media_id = new_id;
		_backend->removeFile(final_path);
		err_code = MEDIA_ERR_IO;
		return 0;
	}
	if (evicted.valid) {
		char old_path[32];
		mediaPath(evicted.id, old_path, sizeof(old_path));
		_backend->removeFile(old_path);
	}
	err_code = 0;
	return new_id;
}
#endif

}  // namespace bbs
