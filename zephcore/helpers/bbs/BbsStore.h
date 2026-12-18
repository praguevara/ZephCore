/*
 * SPDX-License-Identifier: MIT
 * BbsStore - persistent binary store for Repeater BBS over an abstract Backend.
 *
 * Host-tested, zero Zephyr dependencies, zero heap allocations.
 */

#pragma once

#include "BbsTypes.h"
#include "BbsChess.h"
#include "BbsCheckers.h"
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA
#include "BbsMedia.h"
#endif
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS
#include "BbsFeeds.h"
#endif

namespace bbs {

/* Lengths include both terminators. Only the populated part of each string is stored. */
template<class T> struct PackedMessage {
	static constexpr size_t prefix = offsetof(T, text) - HANDLE_MAX - 1;
	uint8_t metadata[prefix];
	uint8_t name_len;
	uint8_t text_len;
	char strings[HANDLE_MAX + POST_TEXT_MAX + 2];

	void encode(const T& value, const char* name)
	{
		memcpy(metadata, &value, prefix);
		name_len = strlen(name) + 1;
		text_len = strlen(value.text) + 1;
		memcpy(strings, name, name_len);
		memcpy(strings + name_len, value.text, text_len);
	}

	size_t size() const { return prefix + 2 + name_len + text_len; }

	static_assert(sizeof(T::text) <= POST_TEXT_MAX + 1, "text exceeds packed buffer");

	bool lengthsValid() const
	{
		return name_len && name_len <= HANDLE_MAX + 1 && text_len && text_len <= sizeof(T::text);
	}

	template<class Reader> bool read(Reader readBytes, T& value, char* name)
	{
		return readBytes(this, prefix + 2) && lengthsValid() &&
		       readBytes(strings, name_len + text_len) && decode(size(), value, name);
	}

	bool decode(size_t available, T& value, char* name) const
	{
		if (available < prefix + 2 || !lengthsValid() || size() > available ||
		    strings[name_len - 1] || strings[name_len + text_len - 1]) return false;
		value.clear();
		memcpy(&value, metadata, prefix);
		memcpy(name, strings, name_len);
		memcpy(value.text, strings + name_len, text_len);
		return value.valid <= 1;
	}
};

struct PostKey {
	uint32_t offset : 30;
	uint32_t pinned : 1;
	uint32_t valid : 1;
	uint32_t seq;
};

struct SharedEntry {
	SharedPost post;
	uint32_t seq;
	uint8_t hidden;
	uint8_t pinned;
	uint8_t owned;
};

/* Only one board is active on the main thread. Each scan starts a new member lifetime. */
union BoardScratch {
	PostKey keys[MAX_POSTS_PER_BOARD];
	SharedEntry entries[SHARED_POSTS];

	PostKey* local()
	{
		keys[0].seq = 0;
		return keys;
	}

	SharedEntry* shared()
	{
		entries[0].seq = 0;
		return entries;
	}
};

// One sorted page in RAM. The packed file remains the only persistent index.
struct PostWindow {
	PostKey* keys;
	PostKey after{};
	PostKey victim{};
	uint32_t highest = 0;
	uint16_t live = 0;
	uint16_t size = 0;

	explicit PostWindow(PostKey* buffer) : keys(buffer) {}
	void accept(PostKey key);
	void sort();
};

class Backend {
public:
	virtual ~Backend() = default;
	virtual BoardScratch& scratch() = 0;
	virtual bool readPostKeys(const char* path, uint16_t count, PostWindow& window) = 0;
	virtual bool ensureDir(const char* rel_dir) = 0;
	/* Returns 1 if present, 0 if confirmed absent, or < 0 on I/O error. */
	virtual int probe(const char* rel_path) = 0;
	virtual bool readFile(const char* rel_path, uint32_t offset, void* out, size_t len,
			      size_t* actual_read = nullptr) = 0;
	/* Replaces the whole file with head then body in one power-safe write. */
	virtual bool replaceFile(const char* rel_path, const void* head, size_t head_len,
				 const void* body, size_t body_len) = 0;
	/* Keep the existing records around one replacement or append, committing the
	 * new header and record in the same atomic replacement. */
	virtual bool replaceRecord(const char* rel_path, const void* head, size_t head_len,
				   uint32_t offset, const void* record, size_t record_len,
				   uint32_t end, size_t removed = 0) = 0;
	virtual bool writeFileAt(const char* rel_path, uint32_t offset, const void* data, size_t len) = 0;
	virtual bool removeFile(const char* rel_path) = 0;
	/* Moves a file in one step, replacing to when it exists. */
	virtual bool renameFile(const char* from, const char* to) = 0;
	virtual uint32_t fileSize(const char* rel_path) = 0;
	/* Returns the allocation block size, or zero when unavailable. */
	virtual uint32_t getUsage(uint32_t& used_bytes, uint32_t& total_bytes) = 0;
};

/* record_size is sizeof the record type that wrote the file; only an array file
 * with a shorter record from an older version is loaded (and migrated). */
struct FileHeader {
	uint32_t magic;
	uint16_t version;
	uint16_t record_size;
	uint16_t count;
	uint16_t reserved;
	uint32_t next_id;
};

class BbsStore {
public:
	bool repair(Backend* backend, uint8_t lang, unsigned& verified, unsigned& repaired);
	static constexpr uint32_t FILE_MAGIC = 0x5A424253;  // "ZBBS"
	static constexpr uint16_t SCHEMA_VERSION = 3;
	/* Oldest version still loaded; an array file from it with a shorter record is migrated. */
	static constexpr uint16_t MIN_SCHEMA_VERSION = 2;
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS
	static constexpr const char* FEEDS_PATH = "feeds/cache.dat";
#endif
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA
	static constexpr const char* MEDIA_INDEX_PATH = "media/index.dat";
#endif

	BbsStore();

	/* False when the volume is not mounted (failedFile() null) or a file exists but
	 * cannot be read back (failedFile() names it); nothing is written then. */
	bool begin(Backend* backend, uint8_t default_lang);
	const char* failedFile() const { return _failed_file; }
	void seedDefaults(uint8_t default_lang);
	/* Writes users.dat when a user was created or edited. */
	void flushIfDirty();
	/* Writes users.dat when anything changed, last_seen included. */
	void flush();
	bool usersDirty() const { return _users_dirty; }
	bool usersTouched() const { return _users_touched; }

	/* Users */
	int findUserByPubKey(const uint8_t* pubkey) const;
	int findUserByHandle(const char* handle) const;
	int findUserByPrefix(const uint8_t* prefix, size_t prefix_len) const;
	int findUserByHexPrefix(const char* hex) const;
	const UserRecord* getUser(int idx) const;
	UserRecord* getUserMut(int idx);
	/* A known user only has last_seen touched (written by flush()); a new one marks users dirty. */
	int upsertUser(const uint8_t* pubkey, const char* default_name, uint8_t default_lang,
		       uint32_t now, bool* is_new = nullptr);
	/* Fails for an invalid, taken or reserved ("SysOp") handle. */
	bool setHandle(int idx, const char* handle);
	bool setBio(int idx, const char* bio);
	bool setLang(int idx, uint8_t lang);
	bool setNotify(int idx, bool enabled);
	bool setSysOp(int idx, bool sysop);
	bool setBanned(const uint8_t* prefix, size_t prefix_len, bool banned);
	void markUsersDirty() { _users_dirty = true; }
	int countUsers() const;
	int listUsersPage(int page, int per_page, int* out_indices, int& total_pages) const;

	/* Boards & Posts */
	int countBoards() const;
	const BoardMeta* getBoard(int idx) const;
	int findBoardIndex(uint8_t board_id) const;
	int addBoard(const char* name);
	uint32_t addPost(uint8_t board_id, const uint8_t* author_pub, const char* author_name,
			 const char* text, uint32_t now, bool* ok = nullptr);
	int listPostsPage(uint8_t board_id, int page, int per_page, BoardPost* out_posts,
			  int& total_posts, int& total_pages);
	bool getPost(uint8_t board_id, uint32_t seq, BoardPost& out);
	bool deletePost(uint8_t board_id, uint32_t seq, const uint8_t* author = nullptr);
	bool togglePin(uint8_t board_id, uint32_t seq, bool& pinned_out);

	void setSharedOrigin(const uint8_t* key) { memcpy(_shared_origin, key, PUBKEY_LEN); }
	int addSharedBoard(const uint8_t* id, const char* name);
	const uint8_t* sharedBoardId(uint8_t board) const;
	uint8_t findSharedBoard(const uint8_t* id) const;
	unsigned sharedFaults() const { return _shared_faults; }
	int sharedKeys(uint8_t board, SharedKey* keys);
	bool sharedForEachKey(uint8_t board, void (*fn)(const SharedKey&, void*), void* ctx);
	int sharedPage(uint8_t board, const SharedKey* cursor, SharedKey* out, unsigned max_keys);
	int sharedWants(uint8_t board, const SharedKey& candidate);
	bool sharedGet(uint8_t board, const SharedKey& key, SharedPost& post);
	enum class Import { Stored, Unchanged, Io, Invalid };
	Import sharedImport(uint8_t board, const SharedPost& post, uint32_t* seq = nullptr);

	/* Private Mail */
	/* 0 on failure, with the reason in *err when given. */
	uint32_t sendMail(const uint8_t* from_pub, const char* from_name,
			  const uint8_t* to_pub, const char* text, uint32_t now,
			  MailError* err = nullptr, bool bypass_quota = false);
	uint16_t countUnreadMail(const uint8_t* to_pub);
	int listInboxPage(const uint8_t* to_pub, int page, int per_page, MailRecord* out_mail,
			  int& total_mail, int& total_pages);
	bool readMail(const uint8_t* to_pub, uint32_t mail_id, MailRecord& out);
	bool deleteMail(const uint8_t* to_pub, uint32_t mail_id);

	/* Wall */
	uint32_t addWall(const uint8_t* author_pub, const char* author_name,
			 const char* text, uint32_t now);
	int listWallPage(int page, int per_page, WallEntry* out_entries,
			 int& total_entries, int& total_pages) const;

	/* Polls */
	uint32_t createPoll(const char* question, const char* const* options,
			    uint8_t option_count, uint32_t now);
	int pollCount() const;
	/* The poll with the highest id, or null; points into the store. */
	const PollRecord* latestPoll() const;
	/* 0 voted, -1 no such poll or option, -2 closed or already voted, -3 voter list full. */
	int votePoll(uint32_t poll_id, uint8_t option_1based, const uint8_t* voter_pub);

	/* Bulletins */
	bool setBulletin(const char* key, const char* title, const char* body, uint32_t now);
	/* Bulletins are returned as pointers into the store, never copied. */
	int bulletinCount() const;
	const BulletinRecord* bulletinAt(int index) const;
	const BulletinRecord* getBulletin(uint8_t id_or_1based) const;
	const BulletinRecord* getBulletinByKey(const char* key) const;

	/* Games & Hall of Fame (Phase 2) */
	uint32_t createChessMatch(const uint8_t* white_pub, const char* white_name,
				  const uint8_t* black_pub, const char* black_name,
				  bool vs_bot, bool bot_white, uint32_t now);
	bool getChessMatch(uint32_t match_id, ChessMatch& out);
	bool saveChessMatch(const ChessMatch& m);
	int listChessMatches(const uint8_t* pubkey, ChessMatch* out, int max_out);

	uint32_t createCheckersMatch(const uint8_t* white_pub, const char* white_name,
				     const uint8_t* black_pub, const char* black_name,
				     bool vs_bot, bool bot_white, uint32_t now);
	bool getCheckersMatch(uint32_t match_id, CheckersMatch& out);
	bool saveCheckersMatch(const CheckersMatch& m);
	int listCheckersMatches(const uint8_t* pubkey, CheckersMatch* out, int max_out);

	uint16_t countPendingTurns(const uint8_t* pubkey);
	/* The first active match where the bot is to move, as a task for its player. */
	bool findBotTurn(PendingBotTask& out);
	void updateMatchElo(const uint8_t* white_pub, const uint8_t* black_pub, bool is_chess, uint8_t status);
	/* Adds at most what is left of the user's daily door allowance and returns it;
	 * written with the batched last_seen flush, not at once. */
	uint16_t addDoorsScore(int user_idx, uint16_t pts, uint32_t now);
	int listHallOfFame(int* out_indices, int max_out, uint8_t sort_by) const;

#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS
	/* WiFi Feeds Cache (Phase 3) */
	const FeedCache& feeds() const { return _feeds; }
	/* Takes the feeds that are not null and writes the cache once. */
	bool updateFeeds(const WeatherFeed* w, const SolarFeed* s, const RssFeed* r);
#endif

#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA
	/* Rich media (Phase 4) */
	int countMedia() const;
	/* Newest first; page is clamped to 1..total_pages and left as the page served. */
	int listMediaPage(int& page, int per_page, MediaRecord* out,
			  int& total, int& total_pages) const;
	bool getMedia(uint32_t id, MediaRecord& out) const;
	bool readMediaChunk(uint32_t id, uint16_t chunk_idx_0based, uint8_t* out, size_t& out_len);
	bool deleteMedia(uint32_t id);
	/* The upload slot, or a MediaError. An author has one slot: starting again reuses it.
	 * A new item replaces only the author's own oldest one (see mediaDestination). */
	int beginMediaUpload(const uint8_t* author_pub, const char* author_name, uint8_t kind,
			     uint16_t size_bytes, uint16_t expected_crc16, const char* title,
			     uint32_t now, bool sysop);
	bool putMediaChunk(int slot, const uint8_t* author_pub, uint16_t chunk_idx_0based,
			   const uint8_t* data, size_t len, uint32_t now);
	/* The new id, or 0 with a MediaError in err_code. */
	uint32_t commitMediaUpload(int slot, const uint8_t* author_pub, uint32_t now, int& err_code);
#endif

	/* Stats */
	void getStats(BbsStats& out) const;

private:
	struct SharedHeader {
		uint32_t magic;
		uint16_t version;
		uint16_t count;
		uint32_t next_seq;
		uint8_t id[SHARED_ID_SIZE];
		uint8_t origin[PUBKEY_LEN];
		char name[HANDLE_MAX + 1];
	};
	uint8_t _shared_origin[PUBKEY_LEN]{};
	uint8_t _shared_ids[MAX_BOARDS][SHARED_ID_SIZE];
	unsigned _shared_faults;
	SharedHeader _shared_head;
	SharedEntry* _shared_entries = nullptr;

	void loadSharedBoards();
	SharedKey publicKey(const SharedEntry& entry) const;
	Import storeShared(uint8_t board, const SharedPost& post, uint32_t* seq, const uint8_t* owner);
	bool unpackShared(size_t bytes);
	bool readShared(uint8_t board);
	bool writeShared(uint8_t board);
	int listShared(uint8_t board, int page, int per_page, BoardPost* posts,
		       int& total, int& pages);
	bool accessShared(uint8_t board, uint32_t seq, BoardPost* out, bool* pin);
	static void exposeShared(const SharedEntry& entry, BoardPost& post);

	static bool isReservedHandle(const char* handle);

	Backend* _backend;
	const char* _failed_file;
	char _failed_path[24];
	bool _users_dirty;
	bool _users_touched;
	uint32_t _next_mail_id;
	uint32_t _next_wall_id;
	uint32_t _next_poll_id;
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA
	uint32_t _next_media_id = 1;
#endif

	UserRecord _users[MAX_USERS];
	BoardMeta _boards[MAX_BOARDS];
	uint8_t _indexed_board = 0;
	uint16_t _indexed_count = 0;
	uint16_t _window_start = 0;
	uint16_t _window_size = 0;
	uint32_t _highest_seq = 0;
	PostKey _victim{};
	bool indexBoard(uint8_t board, const char* path, const FileHeader& hdr, unsigned rank = 0);
	bool findPost(uint8_t board, uint32_t seq, BoardPost& post, char (&path)[32], uint32_t& offset);
	PostKey* _post_keys = nullptr;
#ifndef CONFIG_ZEPHCORE_BBS_LITE
	PollRecord _polls[MAX_POLLS];
	BulletinRecord _bulletins[MAX_BULLETINS];
#endif
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS
	FeedCache _feeds;
#endif
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA
	MediaRecord _media[MAX_MEDIA_ITEMS];
	MediaUploadSlot _uploads[MAX_MEDIA_UPLOADS];
#endif

	template <typename T>
	bool loadOrCreate(const char* path, T* arr, int cap, uint32_t& next_id, bool create);
	bool saveUsers();
	bool saveBoards();
	bool savePolls();
	bool saveBulletins();
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS
	void loadFeeds();
	bool saveFeeds();
#endif
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA
	bool saveMedia();
	void seedMediaBanner();
	int pickUploadSlot(const uint8_t* author_pub, uint32_t now) const;
	/* A free entry, else the author's own oldest item; a user at MEDIA_USER_QUOTA
	 * always replaces their own oldest. -1 when only other authors' items are left. */
	int mediaDestination(const uint8_t* author_pub, bool sysop) const;
#endif

	static void boardPath(uint8_t board_id, char* out, size_t cap);
	/* Both create an absent file and never rewrite one that exists. */
	bool readBoardHeader(uint8_t board_id, FileHeader& hdr);
	bool ensureMailHeader(FileHeader& hdr);
	bool ensureWallHeader(FileHeader& hdr);
	bool ensureGameHeader(const char* path, size_t record_size, FileHeader& hdr);
	static uint32_t pubkeyHash32(const uint8_t* pubkey);
	static void sanitizeHandle(const char* in, char* out, size_t cap);
	static void safeCopy(char* dst, size_t cap, const char* src);
};

}  // namespace bbs
