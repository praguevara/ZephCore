/*
 * SPDX-License-Identifier: MIT
 * RepeaterBbs - Native BBS running inside RepeaterMesh on a secondary
 * virtual ADV_TYPE_CHAT identity (_bbs_id).
 */

#include "RepeaterMesh.h"

#include <adapters/datastore/ZephyrFsUtil.h>
#include <adapters/datastore/ZephyrFsFormat.h>
#include <adapters/gps/ZephyrGPSManager.h>
#include <adapters/sensors/ZephyrEnvSensors.h>
#include <adapters/sensors/ZephyrSensorManager.h>
#include <helpers/AdvertDataHelpers.h>
#include <helpers/PublicChannel.h>
#include <helpers/TxtDataHelpers.h>
#include <helpers/bbs/BbsLocation.h>
#include <helpers/bbs/BbsStorage.h>
#include <zephyr/sys/util.h>
#include <helpers/bbs/BbsText.h>
#include <math.h>
#include <mesh/Utils.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zephyr/devicetree.h>
#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

LOG_MODULE_REGISTER(zephcore_bbs, CONFIG_ZEPHCORE_MAIN_LOG_LEVEL);

#define BBS_DIRTY_FLUSH_MS       5000
#define BBS_SEEN_FLUSH_MS        (10 * 60 * 1000)
#define BBS_RESPONSE_DELAY_MS    300
#define BBS_TXT_ACK_DELAY_MS     200
#define BBS_ADVERT_STAGGER_MS    (IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM) ? 60000 : 30000)

#if IS_ENABLED(CONFIG_SOC_FAMILY_ESPRESSIF_SPIRAM) && \
	IS_ENABLED(CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY)
#define ZTC_BBS_EXT_RAM __attribute__((section(".ext_ram.bss.bbs")))
#else
#define ZTC_BBS_EXT_RAM
#endif

static constexpr const char *BBS_MOUNT_POINT = IS_ENABLED(CONFIG_ZEPHCORE_BBS_QSPI) ? "/ext" : "/bbs";
static constexpr const char *BBS_ROOT = IS_ENABLED(CONFIG_ZEPHCORE_BBS_QSPI) ? "/ext/bbs" : "/bbs";

namespace {

class ZephyrBbsBackend : public bbs::Backend {
public:
	bool ensureDir(const char *rel_dir) override
	{
		if (!zephcore_fs_is_mounted(BBS_MOUNT_POINT)) {
			return false;
		}
		if (!ensureDirectory(BBS_ROOT)) {
			return false;
		}
		if (!rel_dir || !rel_dir[0]) {
			return true;
		}
		char full[96];
		snprintf(full, sizeof(full), "%s/%s", BBS_ROOT, rel_dir);
		return ensureDirectory(full);
	}

	bool ensureDirectory(const char *path)
	{
		struct fs_dirent entry;
		int rc = fs_stat(path, &entry);
		if (!rc) return entry.type == FS_DIR_ENTRY_DIR;
		return rc == -ENOENT && canWrite(1) && fs_mkdir(path) == 0;
	}

	int probe(const char *rel_path) override
	{
		char full[96];
		snprintf(full, sizeof(full), "%s/%s", BBS_ROOT, rel_path);
		struct fs_dirent entry;
		int rc = fs_stat(full, &entry);
		return rc == -ENOENT ? 0 : rc ? rc : 1;
	}

	bool readFile(const char *rel_path, uint32_t offset, void *out, size_t len,
		      size_t *actual_read) override
	{
		if (actual_read) *actual_read = 0;
		char full[96];
		snprintf(full, sizeof(full), "%s/%s", BBS_ROOT, rel_path);
		struct fs_file_t f;
		fs_file_t_init(&f);
		if (fs_open(&f, full, FS_O_READ) < 0) {
			return false;
		}
		bool ok = true;
		if (offset > 0 && fs_seek(&f, (off_t)offset, FS_SEEK_SET) < 0) {
			ok = false;
		}
		size_t total = 0;
		while (ok && total < len) {
			ssize_t r;
#if IS_ENABLED(CONFIG_SOC_FAMILY_ESPRESSIF_SPIRAM) && \
	IS_ENABLED(CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY)
			/* Flash I/O must not depend on external RAM while the cache is off. */
			uint8_t buf[256];
			r = fs_read(&f, buf, MIN(sizeof(buf), len - total));
			if (r > 0) memcpy((uint8_t *)out + total, buf, r);
#else
			r = fs_read(&f, (uint8_t *)out + total, len - total);
#endif
			if (r < 0) {
				ok = false;
				break;
			}
			if (r == 0) {
				break;
			}
			total += (size_t)r;
		}
		fs_close(&f);
		if (actual_read) *actual_read = total;
		return ok;
	}

	bbs::BoardScratch &scratch() override
	{
		static bbs::BoardScratch workspace ZTC_BBS_EXT_RAM;
		return workspace;
	}

	bool readPostKeys(const char *rel_path, uint16_t count, bbs::PostWindow& window) override
	{
		char full[96];
		snprintf(full, sizeof(full), "%s/%s", BBS_ROOT, rel_path);
		struct fs_file_t file;
		fs_file_t_init(&file);
		if (fs_open(&file, full, FS_O_READ) < 0) return false;
		bool ok = fs_seek(&file, sizeof(bbs::FileHeader), FS_SEEK_SET) == 0;
		uint32_t offset = sizeof(bbs::FileHeader);
		auto read = [&](void* data, size_t len) {
			while (len) {
				ssize_t n = fs_read(&file, data, len);
				if (n <= 0) return false;
				data = (uint8_t*)data + n;
				len -= n;
			}
			return true;
		};
		for (uint16_t i = 0; ok && i < count; ++i) {
			bbs::BoardPost post;
			bbs::PackedMessage<bbs::BoardPost> packed;
			ok = packed.read(read, post, post.author_name) && post.pinned <= 1;
			if (ok) window.accept({offset, post.pinned, post.valid, post.seq});
			offset += ok ? packed.size() : 0;
		}
		return fs_close(&file) == 0 && ok && offset == fileSize(rel_path);
	}

	bool replaceFile(const char *rel_path, const void *head, size_t head_len,
			 const void *body, size_t body_len) override
	{
		char full[96];
		snprintf(full, sizeof(full), "%s/%s", BBS_ROOT, rel_path);
		if (!canWrite(head_len + body_len)) return false;
		Parts parts = {{head, body}, {head_len, body_len}};
		return zephcore_fs_atomic_write(full, writeParts, &parts, "bbs");
	}

	bool replaceRecord(const char *rel_path, const void *head, size_t head_len,
			   uint32_t offset, const void *record, size_t record_len,
			   uint32_t end, size_t removed) override
	{
		char full[96];
		snprintf(full, sizeof(full), "%s/%s", BBS_ROOT, rel_path);
		if (!canWrite(removed ? end - removed + record_len : end)) return false;
		RecordUpdate update{full, head, head_len, offset, record, record_len, end, removed};
		return zephcore_fs_atomic_write(full, writeRecord, &update, "bbs");
	}

	bool writeFileAt(const char *rel_path, uint32_t offset, const void *data, size_t len) override
	{
		char full[96];
		snprintf(full, sizeof(full), "%s/%s", BBS_ROOT, rel_path);
		struct fs_file_t f;
		fs_file_t_init(&f);
		struct fs_dirent entry;
		int rc = fs_stat(full, &entry);
		if ((rc && rc != -ENOENT) || len > UINT32_MAX - offset ||
		    !canWrite(MAX(rc ? 0U : (uint32_t)entry.size, offset + len))) return false;
		if (fs_open(&f, full, FS_O_CREATE | FS_O_RDWR) < 0) {
			return false;
		}
		bool ok = true;
		if (fs_seek(&f, (off_t)offset, FS_SEEK_SET) < 0) {
			ok = false;
		}
		if (ok && !writeChunked(&f, data, len)) {
			ok = false;
		}
		if (ok && fs_sync(&f) < 0) {
			ok = false;
		}
		fs_close(&f);
		return ok;
	}

	bool removeFile(const char *rel_path) override
	{
		char full[96];
		snprintf(full, sizeof(full), "%s/%s", BBS_ROOT, rel_path);
		return zephcore_fs_remove(full);
	}

	bool renameFile(const char *from, const char *to) override
	{
		char full_from[96];
		char full_to[96];
		snprintf(full_from, sizeof(full_from), "%s/%s", BBS_ROOT, from);
		snprintf(full_to, sizeof(full_to), "%s/%s", BBS_ROOT, to);
		return fs_rename(full_from, full_to) == 0;
	}

	uint32_t fileSize(const char *rel_path) override
	{
		char full[96];
		snprintf(full, sizeof(full), "%s/%s", BBS_ROOT, rel_path);
		struct fs_dirent ent;
		if (fs_stat(full, &ent) != 0) {
			return 0;
		}
		return (uint32_t)ent.size;
	}

	uint32_t getUsage(uint32_t &used_bytes, uint32_t &total_bytes) override
	{
		used_bytes = 0;
		total_bytes = 0;
		if (!zephcore_fs_is_mounted(BBS_MOUNT_POINT)) return 0;
		struct fs_statvfs sbuf;
		if (fs_statvfs(BBS_MOUNT_POINT, &sbuf) == 0) {
			total_bytes = (uint32_t)(sbuf.f_blocks * sbuf.f_frsize);
			uint32_t free_bytes = (uint32_t)(sbuf.f_bfree * sbuf.f_frsize);
			used_bytes = (total_bytes >= free_bytes) ? (total_bytes - free_bytes) : 0;
			if (IS_ENABLED(CONFIG_ZEPHCORE_BBS_QSPI)) {
				const uint32_t reserve = MAX(total_bytes / 20, 2U * (uint32_t)sbuf.f_frsize);
				if (total_bytes <= reserve) {
					used_bytes = total_bytes = 0;
					return 0;
				}
				total_bytes -= reserve;
				used_bytes = MIN(used_bytes, total_bytes);
			}
			return sbuf.f_frsize;
		}
		return 0;
	}

private:
	bool canWrite(size_t bytes)
	{
		if (!IS_ENABLED(CONFIG_ZEPHCORE_BBS_QSPI)) return true;
		uint32_t used, total;
		uint32_t block = getUsage(used, total);
		return bbs::fitsExternalWrite(used, total, block, bytes);
	}

	struct RecordUpdate {
		const char *path;
		const void *head;
		size_t head_len;
		uint32_t offset;
		const void *record;
		size_t record_len;
		uint32_t end;
		size_t removed;
	};

	static bool copyRange(struct fs_file_t *from, struct fs_file_t *to, uint32_t off, size_t length)
	{
		if (!length) return true;
		if (fs_seek(from, off, FS_SEEK_SET) < 0) return false;
		uint8_t buf[256];
		while (length) {
			size_t chunk = length < sizeof(buf) ? length : sizeof(buf);
			ssize_t got = fs_read(from, buf, chunk);
			if (got <= 0 || fs_write(to, buf, got) != got) return false;
			length -= (size_t)got;
		}
		return true;
	}

	static bool writeChunked(struct fs_file_t *file, const void *data, size_t len)
	{
		const uint8_t *src = static_cast<const uint8_t *>(data);
		size_t written = 0;
		while (written < len) {
#if IS_ENABLED(CONFIG_SOC_FAMILY_ESPRESSIF_SPIRAM) && \
	IS_ENABLED(CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY)
			uint8_t buf[256];
			size_t chunk = MIN(sizeof(buf), len - written);
			memcpy(buf, src + written, chunk);
			ssize_t w = fs_write(file, buf, chunk);
#else
			ssize_t w = fs_write(file, src + written, len - written);
#endif
			if (w <= 0) return false;
			written += (size_t)w;
		}
		return true;
	}

	static bool writeRecord(struct fs_file_t *file, void *ctx)
	{
		const auto &u = *static_cast<const RecordUpdate *>(ctx);
		const uint32_t tail = u.offset + (u.removed ? u.removed : u.record_len);
		struct fs_file_t source;
		fs_file_t_init(&source);
		if (fs_open(&source, u.path, FS_O_READ) < 0) return false;
		const bool ok = writeChunked(file, u.head, u.head_len) &&
				copyRange(&source, file, u.head_len, u.offset - u.head_len) &&
				writeChunked(file, u.record, u.record_len) &&
				copyRange(&source, file, tail, u.end - tail);
		return fs_close(&source) == 0 && ok;
	}

	struct Parts {
		const void *data[2];
		size_t len[2];
	};

	static bool writeParts(struct fs_file_t *file, void *ctx)
	{
		const Parts *parts = (const Parts *)ctx;
		for (int i = 0; i < 2; i++) {
			if (!writeChunked(file, parts->data[i], parts->len[i])) {
				return false;
			}
		}
		return true;
	}
};

ZephyrBbsBackend s_bbs_backend;

#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA
void formatMediaList(const bbs::BbsStore &store, char *reply, size_t cap)
{
	bbs::MediaRecord items[4];
	int pg = 1, tot = 0, tot_pg = 1;
	const int got = store.listMediaPage(pg, 4, items, tot, tot_pg);
	if (got == 0) {
		snprintf(reply, cap, "> (none)");
		return;
	}
	size_t used = 0;
	for (int i = 0; i < got; i++) {
		int n = snprintf(reply + used, cap - used, "%s#%u[%s:%uB]", i ? " " : "> ",
				 (unsigned)items[i].id, bbs::mediaKindName(items[i].kind),
				 (unsigned)items[i].size_bytes);
		if (n < 0 || used + (size_t)n >= cap) break;
		used += (size_t)n;
	}
}
#endif

#ifndef CONFIG_ZEPHCORE_BBS_LITE
struct BotJob {
	bbs::PendingBotTask task;
	bbs::ChessMatch chess;
	bbs::CheckersMatch checkers;
	RepeaterMesh *mesh;
	uint8_t reply_path_hash_size;
};

static BotJob s_bot_job ZTC_BBS_EXT_RAM;
static char s_bot_result_move[24];
static bool s_bot_result_ok;
static bool s_ignore_bot_result;
static atomic_t s_bot_busy;
static atomic_t s_bot_result_ready;

static void bbs_bot_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);
	s_bot_result_move[0] = '\0';
	s_bot_result_ok = false;
	if (s_bot_job.task.game_kind == bbs::GAME_KIND_CHESS) {
		s_bot_result_ok = bbs::chessComputeBotMove(
			s_bot_job.chess, s_bot_result_move, sizeof(s_bot_result_move));
	} else if (s_bot_job.task.game_kind == bbs::GAME_KIND_CHECKERS) {
		s_bot_result_ok = bbs::checkersComputeBotMove(
			s_bot_job.checkers, s_bot_result_move, sizeof(s_bot_result_move));
	}
	atomic_set(&s_bot_result_ready, 1);
	if (s_bot_job.mesh) {
		s_bot_job.mesh->notifyWake();
	}
}

K_WORK_DEFINE(s_bbs_bot_work, bbs_bot_work_fn);
#endif

// The storage worker only owns the offline store. All mesh state stays on the main thread.
K_THREAD_STACK_DEFINE(s_bbs_stack, 4096);
static struct k_work_q s_bbs_wq;
static bool s_queue_started;

static void startBbsWorker()
{
	if (s_queue_started) return;
	const struct k_work_queue_config cfg = { .name = "bbs", .no_yield = false };
	k_work_queue_start(&s_bbs_wq, s_bbs_stack, K_THREAD_STACK_SIZEOF(s_bbs_stack),
			   K_LOWEST_APPLICATION_THREAD_PRIO, &cfg);
	s_queue_started = true;
}

struct RepairJob {
	RepeaterMesh *mesh;
	bbs::BbsStore *store;
	uint8_t language;
	unsigned verified;
	unsigned repaired;
	int error;
};
static RepairJob repair;
static atomic_t repairDone;

static void repairStore(struct k_work *)
{
	repair.error = bbs::volume::mount();
	if (!repair.error && !repair.store->repair(&s_bbs_backend, repair.language,
						  repair.verified, repair.repaired)) {
		repair.error = -EIO;
	}
	int rc = bbs::volume::close();
	if (!repair.error) repair.error = rc;
	atomic_set(&repairDone, 1);
	repair.mesh->notifyWake();
}
K_WORK_DEFINE(repairWork, repairStore);

static uint32_t bbsFutureMillis(uint32_t delta_ms)
{
	const uint32_t due = (uint32_t)k_uptime_get() + delta_ms;
	return due ? due : 1;
}

static bool bbsMillisPassed(uint32_t target)
{
	return mesh::maintenanceUntil((uint32_t)k_uptime_get(), target) == 0;
}

}  // namespace

RepeaterMesh::BbsRam RepeaterMesh::_bbs_ram ZTC_BBS_EXT_RAM;

namespace {

class ZephyrBbsRoomBridge final : public bbs::RoomBridge {
public:
	RepeaterMesh *mesh = nullptr;

	bool getInfo(bbs::RoomInfo &out) const override
	{
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
		return mesh && mesh->roomGetBridgeInfo(out);
#else
		out = {};
		return false;
#endif
	}

	bool canRead(const uint8_t *pub, bool session_authed, bool is_sysop) const override
	{
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
		return mesh && mesh->roomCheckBbsAccess(pub, session_authed, is_sysop, false);
#else
		(void)pub; (void)session_authed; (void)is_sysop;
		return false;
#endif
	}

	bool canPost(const uint8_t *pub, bool session_authed, bool is_sysop) const override
	{
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
		return mesh && mesh->roomCheckBbsAccess(pub, session_authed, is_sysop, true);
#else
		(void)pub; (void)session_authed; (void)is_sysop;
		return false;
#endif
	}

	bbs::RoomPostResult authenticate(const uint8_t *pub, const char *password,
					   uint32_t now_secs) override
	{
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
		return mesh ? mesh->roomAuthBbs(pub, password, now_secs)
			    : bbs::RoomPostResult::RoomOff;
#else
		(void)pub; (void)password; (void)now_secs;
		return bbs::RoomPostResult::RoomOff;
#endif
	}

	int listPosts(uint32_t since_ts, int page, int per_page,
		      bbs::RoomPostView *out, int &total_out) const override
	{
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
		return mesh ? mesh->roomCopyPosts(since_ts, page, per_page, out, total_out) : 0;
#else
		(void)since_ts; (void)page; (void)per_page; (void)out;
		total_out = 0;
		return 0;
#endif
	}

	bbs::RoomPostResult post(const uint8_t *pub, const char *handle, const char *text,
				 uint32_t &out_ts) override
	{
		(void)handle;
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
		return mesh ? mesh->roomPostFromBbs(pub, text, out_ts)
			    : bbs::RoomPostResult::RoomOff;
#else
		(void)pub; (void)text;
		out_ts = 0;
		return bbs::RoomPostResult::RoomOff;
#endif
	}

	int listKnownRooms(int page, int per_page, bbs::RoomDirEntry *out,
			   int &total_out) const override
	{
		return mesh ? mesh->bbsListKnownRooms(page, per_page, out, total_out) : 0;
	}
};

ZephyrBbsRoomBridge s_room_bridge;

}  // namespace

const mesh::LocalIdentity *RepeaterMesh::getSecondaryIdentity(int slot) const
{
	if (slot == BBS_SEC_SLOT) {
		return _bbs_running ? &_bbs_id : nullptr;
	}
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
	if (slot == 0) {
		return getSecondaryIdentity();
	}
#endif
	return nullptr;
}

int RepeaterMesh::searchSecondaryPeersByHash(int slot, const uint8_t *hash)
{
	if (slot == BBS_SEC_SLOT) {
		return bbsSearchPeersByHash(hash);
	}
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
	if (slot == 0) {
		return searchSecondaryPeersByHash(hash);
	}
#endif
	return 0;
}

void RepeaterMesh::getSecondaryPeerSharedSecret(int slot, uint8_t *dest_secret, int peer_idx)
{
	if (slot == BBS_SEC_SLOT) {
		bbsGetPeerSharedSecret(dest_secret, peer_idx);
		return;
	}
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
	if (slot == 0) {
		getSecondaryPeerSharedSecret(dest_secret, peer_idx);
	}
#endif
}

void RepeaterMesh::onSecondaryPeerDataRecv(int slot, mesh::Packet *packet, uint8_t type, int sender_idx,
					   const uint8_t *secret, uint8_t *data, size_t len)
{
	if (slot == BBS_SEC_SLOT) {
		bbsOnPeerDataRecv(packet, type, sender_idx, secret, data, len);
		return;
	}
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
	if (slot == 0) {
		onSecondaryPeerDataRecv(packet, type, sender_idx, secret, data, len);
	}
#endif
}

bool RepeaterMesh::onSecondaryPeerPathRecv(int slot, mesh::Packet *packet, int sender_idx, const uint8_t *secret,
					   uint8_t *path, uint8_t path_len, uint8_t extra_type, uint8_t *extra,
					   uint8_t extra_len)
{
	if (slot == BBS_SEC_SLOT) {
		return bbsOnPeerPathRecv(packet, sender_idx, secret, path, path_len, extra_type, extra, extra_len);
	}
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
	if (slot == 0) {
		return onSecondaryPeerPathRecv(packet, sender_idx, secret, path, path_len, extra_type, extra, extra_len);
	}
#endif
	return false;
}

void RepeaterMesh::onSecondaryAnonDataRecv(int slot, mesh::Packet *packet, const uint8_t *secret,
					   const mesh::Identity &sender, uint8_t *data, size_t len)
{
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
	if (slot == 0) {
		onSecondaryAnonDataRecv(packet, secret, sender, data, len);
	}
#else
	(void)slot; (void)packet; (void)secret; (void)sender; (void)data; (void)len;
#endif
}

void RepeaterMesh::bbsStop(bool unmount)
{
#ifndef CONFIG_ZEPHCORE_BBS_LITE
	if (atomic_get(&s_bot_busy)) s_ignore_bot_result = true;
#endif
	if (_bbs_running) _bbs_store.flush();
	_bbs_running = false;
	_bbs_state = "off";
	_bbs_announcements = {};
	_bbs_dirty_expiry = 0;
	_bbs_next_local_advert = 0;
	_bbs_next_flood_advert = 0;
	bbsSyncReset(false);
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS)
	bbsFeedsBegin();
#endif
	if (unmount) _bbs_error = bbs::volume::close();
}

bool RepeaterMesh::pauseBbsForFlash()
{
	if (!bbs::flashAvailable(_bbs_resetting, _bbs_repairing, _bbs_ota)) return false;
	_bbs_resume = _bbs_running;
	_bbs_ota = true;
	bbsStop();
	if (_bbs_error) {
		resumeBbsAfterOta();
		return false;
	}
	_bbs_state = "ota";
	return true;
}

void RepeaterMesh::resumeBbsAfterOta()
{
	if (!_bbs_ota) return;
	_bbs_ota = false;
	_bbs_state = "off";
	if (_bbs_resume) bbsBegin();
	_bbs_resume = false;
}

void RepeaterMesh::bbsResetStep()
{
	int rc = bbs::volume::resetStep();
	if (rc > 0) return;
	_bbs_resetting = false;
	int closed = bbs::volume::close();
	_bbs_error = rc ? rc : closed;
	if (!_bbs_error) {
		_prefs.bbs.reset_pending = 0;
		if (!savePrefs()) {
			_prefs.bbs.reset_pending = 1;
			_bbs_error = -EIO;
		}
	}
	_bbs_state = _bbs_error ? "reset-failed" : "reset-ok";
}

bool RepeaterMesh::bbsBegin()
{
	_bbs_announcements = {};
	_bbs_running = false;
	bbsSyncReset(false);
	_bbs_id_loaded = false;
	_bbs_dirty_expiry = 0;
	_bbs_next_local_advert = 0;
	_bbs_next_flood_advert = 0;
	for (int i = 0; i < bbs::MAX_USERS; i++) {
		_bbs_peers[i].valid = false;
		_bbs_peers[i].out_path_len = OUT_PATH_UNKNOWN;
		_bbs_peers[i].last_timestamp = 0;
		_bbs_peers[i].last_activity = 0;
	}
	memset(_bbs_ram.rooms, 0, sizeof(_bbs_ram.rooms));

	if (_prefs.bbs.reset_pending) {
		_bbs_state = "repeat-reset";
		return false;
	}
	if (!_prefs.bbs.enabled || !_store || _bbs_resetting || _bbs_repairing || _bbs_ota) {
		return false;
	}
	_bbs_error = 0;
	if (!bbsEnsureIdentity()) {
		_bbs_state = "identity";
		LOG_ERR("BBS: failed to initialize secondary identity");
		return false;
	}
	_bbs_error = bbs::volume::mount();
	if (_bbs_error) {
		_bbs_state = _bbs_error == -ERANGE ? "unsafe" : "mount-failed";
		bbs::volume::close();
		return false;
	}
	if (!_bbs_store.begin(&s_bbs_backend, _prefs.bbs.default_lang)) {
		_bbs_state = "store-failed";
		bbs::volume::close();
		const char *bad = _bbs_store.failedFile();
		if (bad) {
			LOG_ERR("BBS: not started, %s/%s cannot be read back and is left as it is", BBS_ROOT, bad);
		} else {
			LOG_ERR("BBS: not started, %s is not mounted", BBS_ROOT);
		}
		return false;
	}
	_bbs_engine.begin(&_bbs_store, &_prefs.bbs);
	s_room_bridge.mesh = this;
	_bbs_engine.setRoomBridge(&s_room_bridge);
	bbsSyncPeersFromStore();
	_bbs_running = true;
	_bbs_state = "online";
	uint8_t origin[sizeof(_bbs_id.pub_key)];
	memcpy(origin, _bbs_id.pub_key, sizeof(origin));
	if (_prefs.bbs.publication[0]) {
		uint8_t seed[sizeof(origin) + 32];
		memcpy(seed, origin, sizeof(origin));
		memcpy(seed + sizeof(origin), _prefs.bbs.publication, 32);
		mesh::Utils::sha256(origin, sizeof(origin), seed, sizeof(seed));
	}
	_bbs_store.setSharedOrigin(origin);
	bbsSyncReset(true);
#ifndef CONFIG_ZEPHCORE_BBS_LITE
	bbsKickBot();
#endif
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS)
	bbsFeedsBegin();
#endif
	LOG_INF("Repeater BBS active on %s (%s, lang=%s)",
		BBS_ROOT, bbs::accessName(_prefs.bbs.access),
		bbs::langName(_prefs.bbs.default_lang));
	return true;
}

bool RepeaterMesh::bbsEnsureIdentity()
{
	if (_bbs_id_loaded) {
		return true;
	}
	const uint8_t *room_pub = nullptr;
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
	if (_room_id_loaded) {
		room_pub = _room_id.pub_key;
	}
#endif
	const bbs::IdSource src = bbs::resolveIdentity(
		_bbs_id, [this](mesh::LocalIdentity &id) { return _store->loadBbsIdentity(id); },
		[this](mesh::LocalIdentity &id) { return _store->saveBbsIdentity(id); },
		[this]() { return mesh::LocalIdentity(getRNG()); }, self_id.pub_key, room_pub);
	if (src == bbs::IdSource::Failed) {
		LOG_ERR("BBS: no usable bbs.id (none could be saved)");
		return false;
	}
	_bbs_id_loaded = true;
	return true;
}

int RepeaterMesh::bbsFindPeer(const uint8_t *pubkey) const
{
	if (!pubkey) return -1;
	for (int i = 0; i < bbs::MAX_USERS; i++) {
		if (_bbs_peers[i].valid &&
		    memcmp(_bbs_peers[i].id.pub_key, pubkey, PUB_KEY_SIZE) == 0) {
			return i;
		}
	}
	return -1;
}

int RepeaterMesh::bbsUpsertPeer(const mesh::Identity &id)
{
	if (!_bbs_id_loaded) return -1;
	int idx = bbsFindPeer(id.pub_key);
	if (idx >= 0) {
		return idx;
	}
	const int slot = bbs::peerSlot(_bbs_peers, bbs::MAX_USERS);

	BbsPeer &p = _bbs_peers[slot];
	p.valid = true;
	p.id = id;
	_bbs_id.calcSharedSecret(p.shared_secret, id);
	p.out_path_len = OUT_PATH_UNKNOWN;
	p.last_timestamp = _replay_floor;
	p.last_activity = 0;
	p.last_heard = 0;
	p.name[0] = '\0';
	return slot;
}

void RepeaterMesh::bbsSyncPeersFromStore()
{
	if (!_bbs_id_loaded) return;
	for (int i = 0; i < bbs::MAX_USERS; i++) {
		const bbs::UserRecord *u = _bbs_store.getUser(i);
		if (u) {
			mesh::Identity id(u->pubkey);
			const int idx = bbsUpsertPeer(id);
			if (idx >= 0) {
				/* A user has written: a stranger's advert does not take its place. */
				_bbs_peers[idx].last_activity = u->last_seen > 0 ? u->last_seen : 1;
			}
		}
	}
}

void RepeaterMesh::bbsOnChatAdvert(const mesh::Identity &id, const char *name)
{
	if (!_bbs_running) {
		return;
	}
	if (id.matches(self_id) || id.matches(_bbs_id)) {
		return;
	}
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
	if (_room_id_loaded && id.matches(_room_id)) {
		return;
	}
#endif
	const int idx = bbsUpsertPeer(id);
	if (idx >= 0) {
		_bbs_peers[idx].last_heard = (uint32_t)(k_uptime_get() / 1000);
	}
	if (idx >= 0 && name) {
		const size_t n = zcmd::utf8Cut(name, bbs::HANDLE_MAX);
		memcpy(_bbs_peers[idx].name, name, n);
		_bbs_peers[idx].name[n] = '\0';
	}
}

void RepeaterMesh::bbsOnRoomAdvert(const mesh::Identity &id, const char *name,
				   int8_t snr_x4, uint8_t hops)
{
	if (!_bbs_running) {
		return;
	}
	if (id.matches(self_id) || id.matches(_bbs_id)) {
		return;
	}
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
	if (_room_id_loaded && id.matches(_room_id)) {
		return;
	}
#endif
	uint32_t now = getRTCClock()->getCurrentTime();
	int free_idx = -1;
	int oldest_idx = 0;
	for (size_t i = 0; i < bbs::MAX_KNOWN_ROOMS; i++) {
		BbsKnownRoom &r = _bbs_ram.rooms[i];
		if (r.valid && memcmp(r.pubkey, id.pub_key, PUB_KEY_SIZE) == 0) {
			r.last_heard = now;
			r.snr_x4 = snr_x4;
			r.hops = hops;
			if (name && name[0]) {
				const size_t n = zcmd::utf8Cut(name, bbs::ROOM_NAME_MAX);
				memcpy(r.name, name, n);
				r.name[n] = '\0';
			}
			return;
		}
		if (!r.valid && free_idx < 0) {
			free_idx = (int)i;
		} else if (r.valid && r.last_heard < _bbs_ram.rooms[oldest_idx].last_heard) {
			oldest_idx = (int)i;
		}
	}
	int slot = free_idx >= 0 ? free_idx : oldest_idx;
	BbsKnownRoom &dst = _bbs_ram.rooms[slot];
	dst.valid = true;
	memcpy(dst.pubkey, id.pub_key, PUB_KEY_SIZE);
	dst.last_heard = now;
	dst.snr_x4 = snr_x4;
	dst.hops = hops;
	if (name && name[0]) {
		const size_t n = zcmd::utf8Cut(name, bbs::ROOM_NAME_MAX);
		memcpy(dst.name, name, n);
		dst.name[n] = '\0';
	} else {
		snprintf(dst.name, sizeof(dst.name), "Room %02x%02x",
			 id.pub_key[0], id.pub_key[1]);
	}
}

int RepeaterMesh::bbsListKnownRooms(int page, int per_page, bbs::RoomDirEntry *out,
				    int &total_out) const
{
	total_out = 0;
	if (!out || per_page <= 0) {
		return 0;
	}
	int idxs[bbs::MAX_KNOWN_ROOMS];
	int count = 0;
	for (size_t i = 0; i < bbs::MAX_KNOWN_ROOMS; i++) {
		if (_bbs_ram.rooms[i].valid) {
			idxs[count++] = (int)i;
		}
	}
	total_out = count;
	if (count == 0) {
		return 0;
	}
	for (int i = 0; i < count - 1; i++) {
		for (int j = i + 1; j < count; j++) {
			if (_bbs_ram.rooms[idxs[j]].last_heard > _bbs_ram.rooms[idxs[i]].last_heard) {
				int tmp = idxs[i];
				idxs[i] = idxs[j];
				idxs[j] = tmp;
			}
		}
	}
	int start = 0;
	if (!bbs::pageStart(page, per_page, count, start)) {
		return 0;
	}
	int got = 0;
	for (int i = start; i < count && got < per_page; i++) {
		const BbsKnownRoom &src = _bbs_ram.rooms[idxs[i]];
		bbs::RoomDirEntry &dst = out[got++];
		memcpy(dst.pubkey, src.pubkey, PUB_KEY_SIZE);
		snprintf(dst.name, sizeof(dst.name), "%s", src.name);
		dst.last_heard = src.last_heard;
		dst.snr_x4 = src.snr_x4;
		dst.hops = src.hops;
	}
	return got;
}

mesh::Packet *RepeaterMesh::bbsCreateSelfAdvert()
{
	char bbs_name[32];
	bbs::formatBbsName(_prefs.node_name, _prefs.bbs.access, bbs_name, sizeof(bbs_name));

	uint8_t app_data[MAX_ADVERT_DATA_SIZE];
	uint8_t app_data_len;
	if (_prefs.advert_loc_policy == ADVERT_LOC_NONE) {
		AdvertDataBuilder builder(ADV_TYPE_CHAT, bbs_name);
		ZC_TAG_ADVERT(builder);
		app_data_len = builder.encodeTo(app_data);
	} else if (_prefs.advert_loc_policy == ADVERT_LOC_SHARE) {
		AdvertDataBuilder builder(ADV_TYPE_CHAT, bbs_name, sensors.node_lat, sensors.node_lon);
		ZC_TAG_ADVERT(builder);
		app_data_len = builder.encodeTo(app_data);
	} else {
		AdvertDataBuilder builder(ADV_TYPE_CHAT, bbs_name, _prefs.node_lat, _prefs.node_lon);
		ZC_TAG_ADVERT(builder);
		app_data_len = builder.encodeTo(app_data);
	}
	return createAdvert(_bbs_id, app_data, app_data_len);
}

void RepeaterMesh::bbsSendSelfAdvert(int delay_millis, bool flood)
{
	if (!_bbs_running) {
		return;
	}
	mesh::Packet *pkt = bbsCreateSelfAdvert();
	if (pkt) {
		if (flood) {
			sendFloodScoped(default_scope, pkt, delay_millis, _prefs.path_hash_mode + 1);
		} else {
			sendZeroHop(pkt, delay_millis);
		}
	}
}

void RepeaterMesh::bbsScheduleStaggeredAdvert(bool flood)
{
	if (!_bbs_running) {
		return;
	}
	if (flood) {
		_bbs_next_flood_advert = bbsFutureMillis(BBS_ADVERT_STAGGER_MS);
	} else {
		_bbs_next_local_advert = bbsFutureMillis(BBS_ADVERT_STAGGER_MS);
	}
}

int RepeaterMesh::bbsSearchPeersByHash(const uint8_t *hash)
{
	int n = 0;
	for (int i = 0; i < bbs::MAX_USERS; i++) {
		if (_bbs_peers[i].valid && _bbs_peers[i].id.isHashMatch(hash)) {
			_bbs_matching_peers[n++] = i;
		}
	}
#ifndef CONFIG_ZEPHCORE_BBS_LITE
	if (_prefs.bbs.sync_enabled) {
		for (unsigned i = 0; i < bbs::SYNC_LINKS; ++i) {
			const auto& link = _bbs_sync.links[i];
			if (!link.board || !link.id.isHashMatch(hash) || bbsFindPeer(link.id.pub_key) >= 0) continue;
			bool duplicate = false;
			for (unsigned j = 0; j < i; ++j) {
				if (_bbs_sync.links[j].board && _bbs_sync.links[j].id.matches(link.id)) duplicate = true;
			}
			if (!duplicate) _bbs_matching_peers[n++] = bbs::MAX_USERS + i;
		}
	}
#endif
	return n;
}

void RepeaterMesh::bbsGetPeerSharedSecret(uint8_t *dest_secret, int peer_idx)
{
	int i = _bbs_matching_peers[peer_idx];
#ifndef CONFIG_ZEPHCORE_BBS_LITE
	if (i >= bbs::MAX_USERS) {
		memcpy(dest_secret, _bbs_sync.links[i - bbs::MAX_USERS].secret, PUB_KEY_SIZE);
		return;
	}
#endif
	if (i >= 0 && i < bbs::MAX_USERS && _bbs_peers[i].valid) {
		memcpy(dest_secret, _bbs_peers[i].shared_secret, PUB_KEY_SIZE);
	}
}

void RepeaterMesh::bbsSendDirectNotify(const bbs::NotifyEvent &ev)
{
	if (!ev.valid || !_bbs_running) {
		return;
	}
	int pidx = bbsFindPeer(ev.to_pub);
	if (pidx < 0 || _bbs_peers[pidx].out_path_len == OUT_PATH_UNKNOWN) {
		/* Pull-by-default & airtime etiquette: push notifications only over known direct routes. */
		return;
	}
	BbsPeer &peer = _bbs_peers[pidx];
	uint8_t buf[5 + 128];
	uint32_t ts = getRTCClock()->getCurrentTimeUnique();
	memcpy(buf, &ts, 4);
	buf[4] = (TXT_TYPE_PLAIN << 2);
	size_t n = strnlen(ev.text, sizeof(buf) - 6);
	memcpy(&buf[5], ev.text, n);
	mesh::Packet *pkt = createDatagramFrom(_bbs_id, PAYLOAD_TYPE_TXT_MSG,
					       peer.id, peer.shared_secret, buf, 5 + n);
	if (pkt) {
		sendDirect(pkt, peer.out_path, peer.out_path_len, BBS_RESPONSE_DELAY_MS + 400);
	}
}

void RepeaterMesh::bbsOnPeerDataRecv(mesh::Packet *packet, uint8_t type, int sender_idx,
				     const uint8_t *secret, uint8_t *data, size_t len)
{
	if (!_bbs_running) {
		return;
	}
	int i = _bbs_matching_peers[sender_idx];
	if (type == PAYLOAD_TYPE_REQ || type == PAYLOAD_TYPE_RESPONSE) {
#ifndef CONFIG_ZEPHCORE_BBS_LITE
		if (_prefs.bbs.sync_enabled && i >= 0) {
			const mesh::Identity& id = i < bbs::MAX_USERS ? _bbs_peers[i].id :
				_bbs_sync.links[i - bbs::MAX_USERS].id;
			bbsSyncReceive(id, secret, packet, type, data, len);
		}
#endif
		return;
	}

	if (i < 0 || i >= bbs::MAX_USERS || !_bbs_peers[i].valid) {
		return;
	}
	BbsPeer &peer = _bbs_peers[i];

	if (type != PAYLOAD_TYPE_TXT_MSG || len <= 5) {
		return;
	}

	uint32_t sender_timestamp;
	memcpy(&sender_timestamp, data, 4);
	uint8_t flags = (data[4] >> 2);
	if (flags != TXT_TYPE_PLAIN) {
		return;
	}
	if (sender_timestamp < peer.last_timestamp) {
		LOG_DBG("BBS: possible replay attack");
		return;
	}

	ClientInfo *admin_ci = acl.getClient(peer.id.pub_key, PUB_KEY_SIZE);
	const bool is_admin = admin_ci && admin_ci->isAdmin();
	uint32_t rtc_now = getRTCClock()->getCurrentTime();
	if (!is_admin && !_bbs_engine.admitMessage(rtc_now)) {
		LOG_DBG("BBS: global reply budget spent, message left unanswered");
		return;
	}

	bool is_retry = (sender_timestamp == peer.last_timestamp);
	peer.last_timestamp = sender_timestamp;
	peer.last_activity = rtc_now;

	data[len] = 0;

	/* ACK every admitted message so the sender app stops retrying. */
	uint32_t ack_hash;
	mesh::Utils::sha256((uint8_t *)&ack_hash, 4, data, 5 + strlen((char *)&data[5]),
			    peer.id.pub_key, PUB_KEY_SIZE);

	uint32_t reply_delay = BBS_TXT_ACK_DELAY_MS + BBS_RESPONSE_DELAY_MS;
	if (packet->isRouteFlood()) {
		/* Return the discovered path with the ACK and await the reciprocal path. */
		peer.out_path_len = OUT_PATH_UNKNOWN;
		mesh::Packet *path = createPathReturnFrom(_bbs_id, peer.id, secret, packet->path,
							  packet->path_len, PAYLOAD_TYPE_ACK,
							  (const uint8_t *)&ack_hash, sizeof(ack_hash));
		if (path) sendFloodReply(path, BBS_TXT_ACK_DELAY_MS, packet->getPathHashSize());
	} else if (is_retry || peer.out_path_len == OUT_PATH_UNKNOWN) {
		mesh::Packet *ack = createAck(ack_hash);
		if (ack) {
			sendFloodReply(ack, BBS_TXT_ACK_DELAY_MS, packet->getPathHashSize());
		}
	} else {
		uint32_t d = BBS_TXT_ACK_DELAY_MS;
		if (getExtraAckTransmitCount() > 0) {
			mesh::Packet *a1 = createMultiAck(ack_hash, 1);
			if (a1) {
				sendDirect(a1, peer.out_path, peer.out_path_len, d);
			}
			d += 300;
		}
		mesh::Packet *a2 = createAck(ack_hash);
		if (a2) {
			sendDirect(a2, peer.out_path, peer.out_path_len, d);
		}
		reply_delay = d + BBS_RESPONSE_DELAY_MS;
	}

	if (is_retry) {
		return;
	}

	bbs::NodeSnapshot snap;
	snap.clear();
	strncpy(snap.node_name, _prefs.node_name, sizeof(snap.node_name) - 1);
	snap.uptime_secs = (uint32_t)(uptime_millis / 1000);
	snap.batt_mv = _board.getBattMilliVolts();
	float mcu_t = _board.getMCUTemperature();
	if (!isnan(mcu_t)) {
		snap.has_mcu_temp = true;
		snap.mcu_temp_x10 = (int16_t)(mcu_t * 10.0f);
	}
	struct env_data env{};
	if (env_sensors_available() && env_sensors_read(&env) == 0) {
		if (env.has_temperature) {
			snap.has_env_temp = true;
			snap.env_temp_x10 = (int16_t)(env.temperature_c * 10.0f);
		}
		if (env.has_humidity) {
			snap.has_humidity = true;
			snap.humidity_x10 = (uint16_t)(env.humidity_pct * 10.0f);
		}
		if (env.has_pressure) {
			snap.has_pressure = true;
			snap.pressure_hpa = (uint16_t)env.pressure_hpa;
		}
	}
	bbs::setSnapshotLocation(snap, _prefs.advert_loc_policy, _prefs.node_lat, _prefs.node_lon,
				 sensors.node_lat, sensors.node_lon);
	int nb = 0;
	for (int k = 0; k < MAX_NEIGHBOURS; k++) {
		if (neighbours[k].heard_timestamp != 0) nb++;
	}
	snap.neighbors_count = (uint16_t)nb;
	snap.caller_snr_x4 = packet->_snr;
	snap.caller_rssi = (int16_t)_radio->getLastRSSI();
	snap.caller_hops = packet->getPathHashCount();

	uint8_t temp[5 + bbs::MAX_REPLY_BYTES + 1];
	char *reply_text = (char *)&temp[5];
	bbs::NotifyEvent notify_ev;
	bbs::PendingBotTask bot_task;
	_bbs_engine.handleMessage(peer.id.pub_key, peer.name, rtc_now,
				  (const char *)&data[5], snap, is_admin,
				  reply_text, bbs::MAX_REPLY_BYTES + 1, notify_ev, &bot_task);
	bbsScheduleFlush();

	/* A long answer comes as several messages, each one given time to be sent and
	 * acknowledged before the next. */
	for (uint32_t delay = reply_delay; reply_text[0] != '\0';) {
		uint32_t ts = getRTCClock()->getCurrentTimeUnique();
		if (ts == sender_timestamp) ts++;
		memcpy(temp, &ts, 4);
		temp[4] = (TXT_TYPE_PLAIN << 2);
		mesh::Packet *reply = createDatagramFrom(_bbs_id, PAYLOAD_TYPE_TXT_MSG,
							 peer.id, secret, temp, 5 + strlen(reply_text));
		if (!reply) {
			break;
		}
		const uint32_t airtime = _radio->getEstAirtimeFor(reply->getRawLength());
		if (peer.out_path_len == OUT_PATH_UNKNOWN) {
			sendFloodReply(reply, delay, packet->getPathHashSize());
		} else {
			sendDirect(reply, peer.out_path, peer.out_path_len, delay);
		}
		delay += 2 * airtime + BBS_RESPONSE_DELAY_MS;
		if (!_bbs_engine.nextPart(reply_text, bbs::MAX_REPLY_BYTES + 1)) {
			break;
		}
	}

	if (notify_ev.new_post) _bbs_announcements.record(_prefs.bbs, (uint32_t)k_uptime_get());
	if (notify_ev.valid) {
		bbsSendDirectNotify(notify_ev);
	}

#ifndef CONFIG_ZEPHCORE_BBS_LITE
	if (bot_task.valid) {
		bbsSubmitBot(bot_task, packet->getPathHashSize());
	}
#endif
}

#ifndef CONFIG_ZEPHCORE_BBS_LITE
/* A task met while the bot is busy is dropped: the bot's turn stays in the
 * match file, and bbsKickBot() or the player's next GAME_STATE/GAME_MOVE
 * brings it back. */
void RepeaterMesh::bbsSubmitBot(const bbs::PendingBotTask &task, uint8_t path_hash_size)
{
	if (!atomic_cas(&s_bot_busy, 0, 1)) {
		return;
	}
	bool loaded = false;
	if (task.game_kind == bbs::GAME_KIND_CHESS) {
		loaded = _bbs_store.getChessMatch(task.match_id, s_bot_job.chess) &&
			 bbs::botToMove(s_bot_job.chess);
	} else if (task.game_kind == bbs::GAME_KIND_CHECKERS) {
		loaded = _bbs_store.getCheckersMatch(task.match_id, s_bot_job.checkers) &&
			 bbs::botToMove(s_bot_job.checkers);
	}
	if (!loaded) {
		atomic_set(&s_bot_busy, 0);
		return;
	}
	s_bot_job.task = task;
	s_bot_job.mesh = this;
	s_bot_job.reply_path_hash_size = path_hash_size;
	startBbsWorker();
	k_work_submit_to_queue(&s_bbs_wq, &s_bbs_bot_work);
}

void RepeaterMesh::bbsKickBot()
{
	bbs::PendingBotTask task;
	if (_bbs_store.findBotTurn(task)) {
		bbsSubmitBot(task, 1);
	}
}
#endif

bool RepeaterMesh::bbsOnPeerPathRecv(mesh::Packet *packet, int sender_idx, const uint8_t *secret,
				     uint8_t *path, uint8_t path_len, uint8_t extra_type,
				     uint8_t *extra, uint8_t extra_len)
{
	(void)secret;
	(void)extra_type;
	(void)extra;
	(void)extra_len;
	int i = _bbs_matching_peers[sender_idx];
	if (i >= 0 && i < bbs::MAX_USERS && _bbs_peers[i].valid) {
		_bbs_peers[i].out_path_len = mesh::Packet::copyPath(_bbs_peers[i].out_path, path, path_len);
		_bbs_peers[i].last_activity = getRTCClock()->getCurrentTime();
	}
	return packet->isRouteFlood();
}

void RepeaterMesh::bbsLoop()
{
	if (_bbs_repairing) {
		if (!atomic_cas(&repairDone, 1, 0)) return;
		_bbs_repairing = false;
		_bbs_error = repair.error;
		_bbs_state = _bbs_error ? "repair-failed" : "repaired";
		_bbs_verified = repair.verified;
		_bbs_repaired = repair.repaired;
	}
	if (_bbs_resetting) {
		bbsResetStep();
		return;
	}
	if (!_bbs_running) {
		return;
	}
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS)
	bbsFeedsDrain();
#endif
#ifndef CONFIG_ZEPHCORE_BBS_LITE
	if (atomic_cas(&s_bot_result_ready, 1, 0)) {
		bool moved = false;
		if (s_bot_result_ok && !s_ignore_bot_result) {
			uint8_t temp[5 + bbs::MAX_REPLY_BYTES + 1];
			char *reply_text = (char *)&temp[5];
			uint32_t rtc_now = getRTCClock()->getCurrentTime();
			moved = _bbs_engine.applyBotMove(s_bot_job.task, s_bot_result_move, rtc_now,
							 reply_text, bbs::MAX_REPLY_BYTES + 1);
			if (moved) {
				int pidx = bbsFindPeer(s_bot_job.task.reply_to_pub);
				size_t tlen = strlen(reply_text);
				if (pidx >= 0 && tlen > 0) {
					BbsPeer &peer = _bbs_peers[pidx];
					uint32_t ts = getRTCClock()->getCurrentTimeUnique();
					memcpy(temp, &ts, 4);
					temp[4] = (TXT_TYPE_PLAIN << 2);
					mesh::Packet *pkt = createDatagramFrom(
						_bbs_id, PAYLOAD_TYPE_TXT_MSG, peer.id,
						peer.shared_secret, temp, 5 + tlen);
					if (pkt) {
						if (peer.out_path_len != OUT_PATH_UNKNOWN) {
							sendDirect(pkt, peer.out_path, peer.out_path_len,
								   BBS_RESPONSE_DELAY_MS + 300);
						} else {
							sendFloodReply(pkt, BBS_RESPONSE_DELAY_MS + 300,
								       s_bot_job.reply_path_hash_size);
						}
					}
				}
			}
		}
		atomic_set(&s_bot_busy, 0);
		if (moved || s_ignore_bot_result) {
			s_ignore_bot_result = false;
			bbsKickBot();
		}
	}
#endif
	if (_bbs_next_flood_advert && bbsMillisPassed(_bbs_next_flood_advert)) {
		_bbs_next_flood_advert = 0;
		bbsSendSelfAdvert(0, true);
	} else if (_bbs_next_local_advert && bbsMillisPassed(_bbs_next_local_advert)) {
		_bbs_next_local_advert = 0;
		bbsSendSelfAdvert(0, false);
	}
	if (_bbs_dirty_expiry && bbsMillisPassed(_bbs_dirty_expiry)) {
		_bbs_dirty_expiry = 0;
		_bbs_store.flush();
	}
	if (_bbs_announcements.due && bbsMillisPassed(_bbs_announcements.due)) {
		const uint32_t posts = _bbs_announcements.take(_prefs.bbs);
		if (posts) {
			mesh::GroupChannel channel{};
			memcpy(channel.secret, ztc::public_psk, sizeof(ztc::public_psk));
			mesh::Utils::sha256(channel.hash, sizeof(channel.hash), channel.secret, sizeof(ztc::public_psk));
			uint8_t data[5 + 96];
			uint32_t timestamp = getRTCClock()->getCurrentTimeUnique();
			memcpy(data, &timestamp, 4);
			data[4] = TXT_TYPE_PLAIN << 2;
			const char *fmt = _prefs.bbs.default_lang == bbs::LANG_ES
				? "%s BBS: publicaciones nuevas: %u" : "%s BBS: new posts: %u";
			int n = snprintf((char *)&data[5], sizeof(data) - 5, fmt, _prefs.node_name, (unsigned)posts);
			if (n > 0 && n < (int)sizeof(data) - 5) {
				auto *pkt = createGroupDatagram(PAYLOAD_TYPE_GRP_TXT, channel, data, 5 + n);
				if (pkt) sendFloodScoped(default_scope, pkt, 0, _prefs.path_hash_mode + 1);
			}
		}
	}
	bbsSyncLoop();
}

void RepeaterMesh::bbsScheduleFlush()
{
	const uint32_t dirty_by = bbsFutureMillis(BBS_DIRTY_FLUSH_MS);

	if (_bbs_store.usersDirty()) {
		if (!_bbs_dirty_expiry || (int32_t)(_bbs_dirty_expiry - dirty_by) > 0) {
			_bbs_dirty_expiry = dirty_by;
		}
	} else if (_bbs_store.usersTouched() && !_bbs_dirty_expiry) {
		_bbs_dirty_expiry = bbsFutureMillis(BBS_SEEN_FLUSH_MS);
	}
}

uint32_t RepeaterMesh::bbsMsUntilNextMaintenance()
{
	if (_bbs_resetting) return 1;
	if (!_bbs_running) {
		return mesh::MAINTENANCE_IDLE;
	}
	uint32_t now = (uint32_t)k_uptime_get();
	uint32_t next = bbsSyncDeadline();
	if (_bbs_announcements.due) {
		next = mesh::maintenanceSooner(next, mesh::maintenanceUntil(now, _bbs_announcements.due));
	}
	if (_bbs_next_flood_advert) {
		next = mesh::maintenanceSooner(next, mesh::maintenanceUntil(now, _bbs_next_flood_advert));
	}
	if (_bbs_next_local_advert) {
		next = mesh::maintenanceSooner(next, mesh::maintenanceUntil(now, _bbs_next_local_advert));
	}
	if (_bbs_dirty_expiry) {
		next = mesh::maintenanceSooner(next, mesh::maintenanceUntil(now, _bbs_dirty_expiry));
	}
	return next;
}

bool RepeaterMesh::bbsHandleCommand(uint32_t sender_timestamp, const char *command, char *reply)
{
	const zcmd::Parsed p = zcmd::parse(command);
	if (!p.ok || p.proto != 0 || strncmp(p.key, "bbs.", 4) != 0) {
		return false;
	}
	const size_t cap = _cli.replyCap(sender_timestamp);
	const char *sub = p.key + 4;
	char name[24];
	const char *val = zcmd::splitValue(sub, name, sizeof(name));
	if (p.get && !strcmp(name, "status") && !*val) {
		if (!strcmp(_bbs_state, "repaired") || !strcmp(_bbs_state, "repair-failed")) {
			snprintf(reply, cap, "%s err=%d checked=%u fixed=%u %s", _bbs_state,
				 _bbs_error, _bbs_verified, _bbs_repaired,
				 _bbs_error ? "mc.bbs.reset" : "mc.bbs.enable on");
			return true;
		}
		uint32_t used = 0, total = 0;
		if (_bbs_running && !s_bbs_backend.getUsage(used, total)) used = total = 0;
		const char *action = "";
		if (!strcmp(_bbs_state, "store-failed")) action = " mc.bbs.repair";
		if (!strcmp(_bbs_state, "repeat-reset") || !strcmp(_bbs_state, "reset-failed")) action = " mc.bbs.reset";
		if (!strcmp(_bbs_state, "mount-failed"))
			action = IS_ENABLED(CONFIG_ZEPHCORE_BBS_QSPI) ? " check /ext" : " mc.bbs.reset";
		snprintf(reply, cap, "%s %s cfg=%u state=%s err=%d used=%u/%uKiB free=%uKiB rot=90%%%s",
			 IS_ENABLED(CONFIG_ZEPHCORE_BBS_LITE) ? "lite" : "full", BBS_ROOT,
			 (unsigned)_prefs.bbs.enabled, _bbs_state, _bbs_error, used / 1024,
			 total / 1024, (total - used) / 1024, action);
		return true;
	}
	if (_bbs_resetting || _bbs_repairing || _bbs_ota) {
		snprintf(reply, cap, "Error: busy (%s)", _bbs_state);
		return true;
	}
	if (!strcmp(name, "reset")) {
		if (p.get || strcmp(val, "confirm")) {
			snprintf(reply, cap, "Erase all BBS data and disable sync: mc.bbs.reset confirm");
			return true;
		}
		if (!bbs::volume::canReset()) {
			snprintf(reply, cap, "Error: unsafe storage layout");
			return true;
		}
		if (IS_ENABLED(CONFIG_ZEPHCORE_BBS_QSPI)) {
			struct fs_dirent entry;
			int rc = bbs::volume::mount();
			if (!rc) {
				rc = fs_stat(BBS_ROOT, &entry);
				if (!rc && entry.type != FS_DIR_ENTRY_DIR) rc = -ENOTDIR;
				if (rc == -ENOENT) rc = 0;
			}
			if (rc) {
				if (!_bbs_running) bbs::volume::close();
				snprintf(reply, cap, "Error: check external volume (%d)", rc);
				return true;
			}
		}
		const auto previous = _prefs.bbs;
		_prefs.bbs.enabled = 0;
		_prefs.bbs.sync_enabled = 0;
		uint8_t nonce[16];
		getRNG()->random(nonce, sizeof(nonce));
		bin2hex(nonce, sizeof(nonce), _prefs.bbs.publication, sizeof(_prefs.bbs.publication));
		_prefs.bbs.reset_pending = 1;
		memset(_prefs.bbs.sync_links, 0, sizeof(_prefs.bbs.sync_links));
		if (!savePrefs()) {
			_prefs.bbs = previous;
			if (!_bbs_running) bbs::volume::close();
			snprintf(reply, cap, "Error: cannot persist BBS off");
			return true;
		}
		bbsStop(false);
		_bbs_error = 0;
		_bbs_state = "resetting";
		_bbs_resetting = true;
		bbsResetStep();
		snprintf(reply, cap, "%s; BBS off. mc.bbs.status", _bbs_state);
		return true;
	}
	if (_prefs.bbs.reset_pending) {
		snprintf(reply, cap, "Reset incomplete; mc.bbs.reset confirm");
		return true;
	}
	if (!strcmp(name, "repair") && !p.get && !*val) {
		if (_bbs_running) {
			snprintf(reply, cap, "Disable BBS first: mc.bbs.enable off");
			return true;
		}
		startBbsWorker();
		repair = {this, &_bbs_store, _prefs.bbs.default_lang, 0, 0, 0};
		_bbs_repairing = k_work_submit_to_queue(&s_bbs_wq, &repairWork) > 0;
		_bbs_state = _bbs_repairing ? "repairing" : "repair-failed";
		_bbs_error = _bbs_repairing ? 0 : -EBUSY;
		snprintf(reply, cap, "%s; mc.bbs.status", _bbs_state);
		return true;
	}
	if (!_bbs_running && (!strcmp(name, "boards") || !strcmp(name, "stats") ||
			      !strncmp(name, "media", 5))) {
		snprintf(reply, cap, "Error: BBS off; mc.bbs.status");
		return true;
	}
	if (bbsSyncCommand(p.get, name, val, reply, cap)) return true;
	if (strcmp(name, "announce") == 0) {
		static const char *const modes[] = {"off", "daily", "news"};
		if (!p.get) {
			uint8_t mode = 0;
			while (mode < ARRAY_SIZE(modes) && strcmp(val, modes[mode])) ++mode;
			if (mode == ARRAY_SIZE(modes)) {
				snprintf(reply, cap, "Error: expected off|daily|news");
				return true;
			}
			const auto previous = _prefs.bbs.announce;
			_prefs.bbs.announce = mode;
			if (!savePrefs()) {
				_prefs.bbs.announce = previous;
				snprintf(reply, cap, "Error: failed to save prefs");
				return true;
			}
			if (mode != previous) _bbs_announcements = {};
		}
		snprintf(reply, cap, "%s%s", p.get ? "> " : "OK - bbs announce=", modes[_prefs.bbs.announce]);
		return true;
	}

#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS)
	if (bbsFeedsHandleCommand(p.get, name, val, reply, cap)) {
		return true;
	}
#endif
	if (p.get) {
		if (strcmp(name, "on") == 0 && *val == '\0') {
			snprintf(reply, cap, "> %s", _prefs.bbs.enabled ? "on" : "off");
		} else if (strcmp(name, "access") == 0 && *val == '\0') {
			snprintf(reply, cap, "> %s", bbs::accessName(_prefs.bbs.access));
		} else if (strcmp(name, "password") == 0 && *val == '\0') {
			snprintf(reply, cap, "> %s",
				 _prefs.bbs.password[0] ? _prefs.bbs.password : "(none)");
		} else if (strcmp(name, "motd") == 0 && *val == '\0') {
			snprintf(reply, cap, "> %s", _prefs.bbs.motd[0] ? _prefs.bbs.motd : "(none)");
		} else if (strcmp(name, "lang") == 0 && *val == '\0') {
			snprintf(reply, cap, "> %s", bbs::langName(_prefs.bbs.default_lang));
		} else if (strcmp(name, "boards") == 0 && *val == '\0') {
			size_t used = 0;
			int cnt = 0;
			for (int i = 0; i < bbs::MAX_BOARDS; i++) {
				const bbs::BoardMeta *b = _bbs_store.getBoard(i);
				if (!b) continue;
				int n = snprintf(reply + used, cap - used, "%s%u:%s(%u)",
						 cnt ? " " : "> ", (unsigned)b->id, b->name,
						 (unsigned)b->post_count);
				if (n < 0 || used + (size_t)n >= cap) break;
				used += (size_t)n;
				cnt++;
			}
			if (cnt == 0) snprintf(reply, cap, "> (none)");
		} else if (strcmp(name, "stats") == 0 && *val == '\0') {
			bbs::BbsStats st;
			_bbs_store.getStats(st);
			snprintf(reply, cap, "> u=%u b=%u p=%u m=%u w=%u sess=%u fs=%u/%uK full=%u idx=%u",
				 (unsigned)st.users, (unsigned)st.boards, (unsigned)st.posts,
				 (unsigned)st.mail, (unsigned)st.wall,
				 (unsigned)_bbs_engine.activeSessionCount(),
				 (unsigned)(st.fs_used_bytes / 1024),
				 (unsigned)(st.fs_total_bytes / 1024), (unsigned)st.local_post_limit,
				 (unsigned)bbs::MAX_POSTS_PER_BOARD);
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA
		} else if (strcmp(name, "media") == 0 && *val == '\0') {
			formatMediaList(_bbs_store, reply, cap);
#endif
		} else {
			snprintf(reply, cap, "Error: unknown command %s", command);
		}
		return true;
	}

	if (strcmp(name, "on") == 0) {
		uint8_t en = 0;
		if (!zcmd::parseOnOff(val, en)) {
			snprintf(reply, cap, "Error: expected on|off|1|0");
			return true;
		}
		if (en) {
			if (_bbs_running) {
				snprintf(reply, cap, "OK - bbs ON");
				return true;
			}
			const auto previous = _prefs.bbs.enabled;
			_prefs.bbs.enabled = 1;
			if (!bbsBegin()) {
				_prefs.bbs.enabled = previous;
				snprintf(reply, cap, "Error: %s; mc.bbs.status", _bbs_state);
				return true;
			}
			if (!savePrefs()) {
				_prefs.bbs.enabled = previous;
				bbsStop();
				snprintf(reply, cap, "Error: failed to save prefs");
				return true;
			}
			bbsSendSelfAdvert(2000, true);
			snprintf(reply, cap, "OK - bbs ON (%s, %s)",
				 bbs::accessName(_prefs.bbs.access),
				 bbs::langName(_prefs.bbs.default_lang));
		} else {
			const auto previous = _prefs.bbs.enabled;
			_prefs.bbs.enabled = 0;
			if (!savePrefs()) {
				_prefs.bbs.enabled = previous;
				snprintf(reply, cap, "Error: failed to save prefs");
				return true;
			}
			bbsStop();
			snprintf(reply, cap, "OK - bbs OFF");
		}
		return true;
	}

	if (strcmp(name, "access") == 0) {
		uint8_t mode = 0;
		if (!bbs::parseAccess(val, mode)) {
			snprintf(reply, cap, "Error: expected open|readonly|private");
			return true;
		}
		const auto previous = _prefs.bbs.access;
		_prefs.bbs.access = mode;
		if (!savePrefs()) {
			_prefs.bbs.access = previous;
			snprintf(reply, cap, "Error: failed to save prefs");
			return true;
		}
		if (previous != mode) {
			_bbs_announcements = {};
			_bbs_engine.revokeSessions();
		}
		if (_bbs_running) {
			bbsSendSelfAdvert(2000, true);
		}
		snprintf(reply, cap, "OK - bbs access=%s", bbs::accessName(_prefs.bbs.access));
		return true;
	}

	if (strcmp(name, "password") == 0) {
		if (*val == '\0') {
			snprintf(reply, cap, "Error: expected password or clear");
			return true;
		}
		char previous[sizeof(_prefs.bbs.password)];
		memcpy(previous, _prefs.bbs.password, sizeof(previous));
		if (strcmp(val, "clear") == 0) {
			_prefs.bbs.password[0] = '\0';
		} else if (strlen(val) >= sizeof(_prefs.bbs.password)) {
			snprintf(reply, cap, "Error: password max %u chars",
				 (unsigned)(sizeof(_prefs.bbs.password) - 1));
			return true;
		} else {
			StrHelper::strncpy(_prefs.bbs.password, val, sizeof(_prefs.bbs.password));
		}
		if (!savePrefs()) {
			memcpy(_prefs.bbs.password, previous, sizeof(previous));
			snprintf(reply, cap, "Error: failed to save prefs");
			return true;
		}
		if (strcmp(previous, _prefs.bbs.password) != 0) _bbs_engine.revokeSessions();
		snprintf(reply, cap, _prefs.bbs.password[0] ? "OK - bbs password set"
							    : "OK - bbs password cleared");
		return true;
	}

	if (strcmp(name, "motd") == 0) {
		if (strcmp(val, "clear") == 0) {
			_prefs.bbs.motd[0] = '\0';
		} else {
			StrHelper::strncpy(_prefs.bbs.motd, val, sizeof(_prefs.bbs.motd));
		}
		if (!savePrefs()) {
			snprintf(reply, cap, "Error: failed to save prefs");
			return true;
		}
		snprintf(reply, cap, "OK - bbs motd updated");
		return true;
	}

	if (strcmp(name, "lang") == 0) {
		uint8_t lang = bbs::LANG_ES;
		if (!bbs::parseLang(val, lang)) {
			snprintf(reply, cap, "Error: expected es|en");
			return true;
		}
		_prefs.bbs.default_lang = lang;
		if (!savePrefs()) {
			snprintf(reply, cap, "Error: failed to save prefs");
			return true;
		}
		snprintf(reply, cap, "OK - bbs lang=%s", bbs::langName(lang));
		return true;
	}

	if (strcmp(name, "board.add") == 0) {
		if (!_bbs_running) {
			snprintf(reply, cap, "Error: bbs is off");
			return true;
		}
		int bid = _bbs_store.addBoard(val);
		snprintf(reply, cap, bid > 0 ? "OK - board #%d" : "Error: cannot add board", bid);
		return true;
	}

	if (strcmp(name, "post") == 0) {
		if (!_bbs_running) {
			snprintf(reply, cap, "Error: bbs is off");
			return true;
		}
		char btok[12];
		const char *txt = zcmd::splitValue(val, btok, sizeof(btok));
		uint8_t bid = 0;
		if (!bbs::parseId8(btok, bid)) {
			snprintf(reply, cap, "Error: board id is 1-255");
			return true;
		}
		bool ok = false;
		uint32_t seq = _bbs_store.addPost(bid, _bbs_id.pub_key, bbs::SYSOP_AUTHOR,
						  txt, getRTCClock()->getCurrentTime(), &ok);
		snprintf(reply, cap, ok ? "OK - post #%u" : "Error: cannot post", (unsigned)seq);
		return true;
	}

	if (strcmp(name, "ban") == 0 || strcmp(name, "unban") == 0) {
		if (!_bbs_running) {
			snprintf(reply, cap, "Error: bbs is off");
			return true;
		}
		int idx = _bbs_store.findUserByHandle(val);
		if (idx < 0) idx = _bbs_store.findUserByHexPrefix(val);
		const bbs::UserRecord *u = _bbs_store.getUser(idx);
		if (!u) {
			snprintf(reply, cap, "Error: user not found");
			return true;
		}
		_bbs_store.setBanned(u->pubkey, bbs::PUBKEY_LEN, strcmp(name, "ban") == 0);
		snprintf(reply, cap, "OK - %s @%s", name, u->handle);
		return true;
	}

	if (strcmp(name, "del") == 0) {
		if (!_bbs_running) {
			snprintf(reply, cap, "Error: bbs is off");
			return true;
		}
		char btok[12];
		const char *stok = zcmd::splitValue(val, btok, sizeof(btok));
		uint8_t bid = 0;
		uint32_t seq = 0;
		if (!bbs::parseId8(btok, bid) || !bbs::parseU32(stok, seq)) {
			snprintf(reply, cap, "Error: usage <board 1-255> <seq>");
			return true;
		}
		bool ok = _bbs_store.deletePost(bid, seq);
		snprintf(reply, cap, ok ? "OK - deleted" : "Error: post could not be deleted");
		return true;
	}

	if (strcmp(name, "advert") == 0) {
		if (!_bbs_running) {
			snprintf(reply, cap, "Error: bbs is off");
		} else if (*val == '\0') {
			bbsSendSelfAdvert(500, false);
			snprintf(reply, cap, "OK - bbs advert sent");
		} else if (strcmp(val, "flood") == 0) {
			bbsSendSelfAdvert(500, true);
			snprintf(reply, cap, "OK - bbs flood advert sent");
		} else {
			snprintf(reply, cap, "Error: expected flood or empty");
		}
		return true;
	}

#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA
	if (strcmp(name, "media.del") == 0) {
		uint32_t id = 0;
		bbs::MediaRecord rec;
		if (!_bbs_running) {
			snprintf(reply, cap, "Error: bbs is off");
		} else if (!bbs::parseU32(val, id)) {
			snprintf(reply, cap, "Error: expected <id>");
		} else if (!_bbs_store.getMedia(id, rec)) {
			snprintf(reply, cap, "Error: media not found");
		} else if (!_bbs_store.deleteMedia(id)) {
			snprintf(reply, cap, "Error: failed to save media index");
		} else {
			snprintf(reply, cap, "OK - media deleted");
		}
		return true;
	}
#endif

	snprintf(reply, cap, "Error: unknown command %s", command);
	return true;
}
