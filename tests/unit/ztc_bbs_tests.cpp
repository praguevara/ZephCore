#include "test.h"
#include "dispatcher_fixture.h"
#include "bbs/BbsConfig.h"
#include "bbs/BbsAnnouncements.h"
#include "bbs/BbsStore.h"
#include "bbs/BbsStorage.h"
#include "bbs/OtaCompat.h"
#include "bbs/BbsEngine.h"
#include "bbs/BbsChess.h"
#include "bbs/BbsCheckers.h"
#include "bbs/BbsDoors.h"
#include "bbs/BbsFeeds.h"
#include "bbs/BbsMedia.h"
#include "bbs/BbsModemFraming.h"
#include "bbs/BbsPeers.h"
#include "bbs/BbsLocation.h"
#include "bbs/BbsText.h"
#include "bbs/BbsSync.h"
#include "meshtastic/MtNodeInfo.h"
#include "PrefsJson.h"
#include "ZCommand.h"
#include <mesh/LbtBackoff.h>
#include <mesh/Mesh.h>
#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <vector>

extern int (*test_mac_then_decrypt)(const uint8_t *, uint8_t *, const uint8_t *, int);

namespace {

class MemBackend : public bbs::Backend {
public:
	std::map<std::string, std::vector<uint8_t>> files;

	bool mounted = true;
	uint32_t usage_percent = 0;
	uint32_t capacity = 4 * 1024 * 1024;
	std::string unwritable;
	std::string interrupted_record;
	std::string probe_error_path;
	uint32_t bad_post_offset = UINT32_MAX;
	int probe_error = -5;

	bool ensureDir(const char *) override { return mounted; }

	bool exists(const char *rel_path) const { return files.count(rel_path) > 0; }

	int probe(const char *rel_path) override
	{
		if (!probe_error_path.empty() && probe_error_path == rel_path) {
			return probe_error;
		}
		return files.count(rel_path) > 0 ? 1 : 0;
	}

	bool readFile(const char *rel_path, uint32_t offset, void *out, size_t len,
		      size_t *actual_read) override
	{
		if (actual_read) *actual_read = 0;
		if (offset == bad_post_offset && !strcmp(rel_path, "boards/b1.dat")) return false;
		auto it = files.find(rel_path);
		if (it == files.end() || offset >= it->second.size()) return false;
		size_t avail = it->second.size() - offset;
		size_t n = (len < avail) ? len : avail;
		memcpy(out, it->second.data() + offset, n);
		if (actual_read) *actual_read = n;
		return true;
	}

	unsigned index_reads = 0;
	bbs::BoardScratch workspace;
	bbs::BoardScratch& scratch() override { return workspace; }
	bool readPostKeys(const char* path, uint16_t count, bbs::PostWindow& window) override
	{
		++index_reads;
		uint32_t offset = sizeof(bbs::FileHeader);
		bool ok = true;
		size_t pos = sizeof(bbs::FileHeader);
		auto read = [&](void* data, size_t len) {
			size_t n = 0;
			if (!readFile(path, pos, data, len, &n) || n != len) return false;
			pos += n;
			return true;
		};
		for (uint16_t i = 0; ok && i < count; ++i) {
			bbs::BoardPost post;
			bbs::PackedMessage<bbs::BoardPost> packed;
			ok = packed.read(read, post, post.author_name) && post.pinned <= 1;
			if (ok) window.accept({offset, post.pinned, post.valid, post.seq});
			offset += ok ? packed.size() : 0;
		}
		return ok && offset == fileSize(path);
	}

	std::map<std::string, int> writes;

	std::string fail_path;

	bool replaceFile(const char *rel_path, const void *head, size_t head_len,
			 const void *body, size_t body_len) override
	{
		if (fail_path == rel_path || unwritable == rel_path) return false;
		writes[rel_path]++;
		std::vector<uint8_t> buf((const uint8_t *)head, (const uint8_t *)head + head_len);
		if (body_len > 0) buf.insert(buf.end(), (const uint8_t *)body, (const uint8_t *)body + body_len);
		files[rel_path] = std::move(buf);
		return true;
	}

	bool replaceRecord(const char *path, const void *head, size_t head_len,
			   uint32_t offset, const void *record, size_t record_len, uint32_t end, size_t removed) override
	{
		if (fail_path == path || unwritable == path) return false;
		auto updated = files.at(path);
		if (removed) {
			updated.erase(updated.begin() + offset, updated.begin() + offset + removed);
			updated.insert(updated.begin() + offset, record_len, 0);
		} else updated.resize(end);
		memcpy(updated.data(), head, head_len);
		if (interrupted_record == path) return false;
		memcpy(updated.data() + offset, record, record_len);
		files[path] = std::move(updated);
		writes[path]++;
		return true;
	}

	std::map<std::string, int> writes_at;

	bool writeFileAt(const char *rel_path, uint32_t offset, const void *data, size_t len) override
	{
		if (fail_path == rel_path) return false;
		writes_at[rel_path]++;
		auto &buf = files[rel_path];
		if ((size_t)offset + len > buf.size()) {
			buf.resize((size_t)offset + len, 0);
		}
		if (len > 0) memcpy(buf.data() + offset, data, len);
		return true;
	}

	bool removeFile(const char *rel_path) override
	{
		return files.erase(rel_path) > 0;
	}

	bool renameFile(const char *from, const char *to) override
	{
		auto it = files.find(from);
		if (it == files.end() || fail_path == to) return false;
		renames++;
		files[to] = std::move(it->second);
		files.erase(from);
		return true;
	}

	int renames = 0;

	uint32_t fileSize(const char *rel_path) override
	{
		auto it = files.find(rel_path);
		return it == files.end() ? 0 : (uint32_t)it->second.size();
	}

	uint32_t getUsage(uint32_t &used_bytes, uint32_t &total_bytes) override
	{
		if (usage_percent) {
			used_bytes = (uint32_t)(((uint64_t)capacity * usage_percent + 99) / 100);
			total_bytes = capacity;
			return 4096;
		}
		used_bytes = 0;
		for (const auto &kv : files) used_bytes += (uint32_t)kv.second.size();
		total_bytes = capacity;
		return 4096;
	}
};

class MemStream : public Stream {
public:
	std::string data;
	size_t pos = 0;
	explicit MemStream(std::string s = "") : data(std::move(s)) {}
	size_t write(uint8_t c) override { data.push_back((char)c); return 1; }
	int available() override { return (int)(data.size() - pos); }
	int read() override { return pos < data.size() ? (uint8_t)data[pos++] : -1; }
	int peek() override { return pos < data.size() ? (uint8_t)data[pos] : -1; }
};

struct Rng : mesh::RNG {
	uint8_t seq = 1;
	void random(uint8_t *dest, size_t len) override
	{
		for (size_t i = 0; i < len; i++) dest[i] = seq++;
	}
};

struct Rtc : mesh::RTCClock {
	uint32_t now = 1700000000;
	uint32_t getCurrentTime() override { return now; }
	void setCurrentTime(uint32_t t) override { now = t; }
};

struct Tables : mesh::MeshTables {
	bool wasSeen(const mesh::Packet *) override { return false; }
	void markSeen(const mesh::Packet *) override {}
	void clear(const mesh::Packet *) override {}
};

struct MultiSecondaryMesh : mesh::Mesh {
	mesh::LocalIdentity room_id;
	mesh::LocalIdentity bbs_id;
	mesh::LocalIdentity client_id;
	uint8_t room_secret[PUB_KEY_SIZE] = {};
	uint8_t bbs_secret[PUB_KEY_SIZE] = {};
	int room_peer_calls = 0;
	int bbs_peer_calls = 0;
	int advert_calls = 0;
	std::string last_bbs_payload;

	MultiSecondaryMesh(mesh::Radio &r, mesh::MillisecondClock &ms, mesh::RNG &rng,
			   mesh::RTCClock &rtc, mesh::PacketManager &mgr, mesh::MeshTables &t)
		: mesh::Mesh(r, ms, rng, rtc, mgr, t) {}

	using mesh::Mesh::onRecvPacket;

	bool allowPacketForward(const mesh::Packet *) override { return true; }
	int getSecondaryIdentityCount() const override { return 2; }
	const mesh::LocalIdentity *getSecondaryIdentity(int slot) const override
	{
		if (slot == 0) return &room_id;
		if (slot == 1) return &bbs_id;
		return nullptr;
	}
	int searchSecondaryPeersByHash(int slot, const uint8_t *hash) override
	{
		(void)slot;
		return client_id.isHashMatch(hash) ? 1 : 0;
	}
	void getSecondaryPeerSharedSecret(int slot, uint8_t *dest_secret, int) override
	{
		memcpy(dest_secret, slot == 0 ? room_secret : bbs_secret, PUB_KEY_SIZE);
	}
	void onSecondaryPeerDataRecv(int slot, mesh::Packet *, uint8_t, int,
				     const uint8_t *, uint8_t *data, size_t len) override
	{
		if (slot == 0) room_peer_calls++;
		if (slot == 1) {
			bbs_peer_calls++;
			last_bbs_payload.assign((const char *)data, len);
		}
	}
	void onAdvertRecv(mesh::Packet *, const mesh::Identity &, uint32_t,
			  const uint8_t *, size_t) override
	{
		advert_calls++;
	}
};

struct TwoSlotMesh : mesh::Mesh {
	mesh::LocalIdentity room_id;
	mesh::LocalIdentity bbs_id;

	TwoSlotMesh(mesh::Radio &r, mesh::MillisecondClock &ms, mesh::RNG &rng, mesh::RTCClock &rtc,
		    mesh::PacketManager &mgr, mesh::MeshTables &t)
		: mesh::Mesh(r, ms, rng, rtc, mgr, t) {}

	int searchPeersByHash(const uint8_t *) override { return 1; }
	void getPeerSharedSecret(uint8_t *s, int) override { memset(s, 1, PUB_KEY_SIZE); }
	int getSecondaryIdentityCount() const override { return 2; }
	const mesh::LocalIdentity *getSecondaryIdentity(int slot) const override
	{
		return slot == 0 ? &room_id : slot == 1 ? &bbs_id : nullptr;
	}
	int searchSecondaryPeersByHash(int, const uint8_t *) override { return 1; }
	void getSecondaryPeerSharedSecret(int slot, uint8_t *s, int) override { memset(s, 2 + slot, PUB_KEY_SIZE); }
};

void makePub(uint8_t tag, uint8_t out[32])
{
	memset(out, tag, 32);
	out[0] = tag;
}

bbs::NodeSnapshot sampleNode()
{
	bbs::NodeSnapshot s;
	s.clear();
	strcpy(s.node_name, "V43-Hill");
	s.uptime_secs = 3660;
	s.batt_mv = 4120;
	s.has_env_temp = true;
	s.env_temp_x10 = 215;
	s.has_gps = true;
	s.lat = 41.39;
	s.lon = 2.17;
	s.neighbors_count = 4;
	s.caller_snr_x4 = 34;  // +8.5 dB
	s.caller_rssi = -78;
	s.caller_hops = 1;
	return s;
}

}  // namespace

TEST(bbs_config_and_names, "ZTC-BBS-001", "BbsConfig defaults, sanitization, 31-byte UTF-8 safe advert names, and distinct hash checks")
{
	bbs::Config cfg;
	bbs::init(cfg);
	CHECK(cfg.enabled == 0 && cfg.access == bbs::ACCESS_OPEN && cfg.default_lang == bbs::LANG_ES);
	CHECK(cfg.password[0] == '\0' && cfg.motd[0] == '\0');

	char out[32];
	bbs::formatBbsName("Hilltop", bbs::ACCESS_OPEN, out, sizeof(out));
	CHECK(std::string(out) == "Hilltop BBS");
	bbs::formatBbsName("Hilltop", bbs::ACCESS_READ_ONLY, out, sizeof(out));
	CHECK(std::string(out) == "Hilltop BBS [RO]");
	bbs::formatBbsName("Hilltop", bbs::ACCESS_PRIVATE, out, sizeof(out));
	CHECK(std::string(out) == "Hilltop BBS [Priv]");

	// 31-byte cap: " BBS [Priv]" is 11 bytes -> 20 bytes budget for node name.
	bbs::formatBbsName("1234567890123456789\xC3\xA9", bbs::ACCESS_PRIVATE, out, sizeof(out));
	CHECK(strlen(out) <= 31);
	CHECK(std::string(out) == "1234567890123456789 BBS [Priv]");

	uint8_t p[32] = {0x10}, r[32] = {0x20}, b[32] = {0x10};
	CHECK(!bbs::isValidBbsHash(p, r, b));
	b[0] = 0x20;
	CHECK(!bbs::isValidBbsHash(p, r, b));
	b[0] = 0x00;
	CHECK(!bbs::isValidBbsHash(p, r, b));
	b[0] = 0xFF;
	CHECK(!bbs::isValidBbsHash(p, r, b));
	b[0] = 0x33;
	CHECK(bbs::isValidBbsHash(p, r, b));
	CHECK(bbs::isValidBbsHash(p, nullptr, r));

	cfg.enabled = 4;
	cfg.access = 9;
	cfg.default_lang = 7;
	bbs::sanitize(cfg);
	CHECK(cfg.enabled == 0 && cfg.access == bbs::ACCESS_OPEN && cfg.default_lang == bbs::LANG_ES);
}

TEST(bbs_multi_secondary_mesh, "ZTC-BBS-002", "Multi-secondary Mesh dispatches slot 0 room and slot 1 BBS independently and skips all self adverts")
{
	test_support::Clock clock;
	test_support::Radio radio;
	StaticPoolPacketManager pool;
	Rng rng;
	Rtc rtc;
	Tables tables;
	MultiSecondaryMesh mesh(radio, clock, rng, rtc, pool, tables);

	uint8_t s1[32] = {0x11}, s2[32] = {0x22}, s3[32] = {0x33}, s4[32] = {0x44};
	mesh.self_id.fromSeed(s1);
	mesh.room_id.fromSeed(s2);
	mesh.bbs_id.fromSeed(s3);
	mesh.client_id.fromSeed(s4);
	// Ensure distinct first pubkey bytes if seeds happened to collide.
	mesh.room_id.pub_key[0] = (uint8_t)(mesh.self_id.pub_key[0] + 1);
	if (mesh.bbs_id.pub_key[0] == mesh.self_id.pub_key[0] ||
	    mesh.bbs_id.pub_key[0] == mesh.room_id.pub_key[0]) {
		mesh.bbs_id.pub_key[0] = (uint8_t)(mesh.room_id.pub_key[0] + 1);
	}
	mesh.room_id.calcSharedSecret(mesh.room_secret, mesh.client_id);
	mesh.bbs_id.calcSharedSecret(mesh.bbs_secret, mesh.client_id);

	// Self adverts for room_id and bbs_id are both skipped.
	mesh::Packet *adv_r = mesh.createAdvert(mesh.room_id, (const uint8_t *)"\x03R", 2);
	adv_r->header |= ROUTE_TYPE_FLOOD;
	CHECK(mesh.onRecvPacket(adv_r) == ACTION_RELEASE);
	pool.free(adv_r);

	mesh::Packet *adv_b = mesh.createAdvert(mesh.bbs_id, (const uint8_t *)"\x01B", 2);
	adv_b->header |= ROUTE_TYPE_FLOOD;
	CHECK(mesh.onRecvPacket(adv_b) == ACTION_RELEASE);
	pool.free(adv_b);
	CHECK(mesh.advert_calls == 0);

	// Third-party advert forwards using primary self_id hash, not room_id or bbs_id.
	mesh::Packet *adv_c = mesh.createAdvert(mesh.client_id, (const uint8_t *)"\x01C", 2);
	adv_c->header |= ROUTE_TYPE_FLOOD;
	auto act = mesh.onRecvPacket(adv_c);
	CHECK(mesh.advert_calls == 1 && (act >> 24) >= 1);
	CHECK(adv_c->getPathHashCount() == 1 && adv_c->path[0] == mesh.self_id.pub_key[0]);
	CHECK(adv_c->path[0] != mesh.room_id.pub_key[0]);
	CHECK(adv_c->path[0] != mesh.bbs_id.pub_key[0]);
	pool.free(adv_c);

	// Independent ECDH shared secrets and per-slot peer lookup.
	uint8_t client_bbs_secret[PUB_KEY_SIZE];
	mesh.client_id.calcSharedSecret(client_bbs_secret, mesh.bbs_id);
	CHECK(memcmp(client_bbs_secret, mesh.bbs_secret, PUB_KEY_SIZE) == 0);
	CHECK(memcmp(mesh.room_secret, mesh.bbs_secret, PUB_KEY_SIZE) != 0);

	CHECK(mesh.getSecondaryIdentityCount() == 2);
	CHECK(mesh.getSecondaryIdentity(0) == &mesh.room_id);
	CHECK(mesh.getSecondaryIdentity(1) == &mesh.bbs_id);
	CHECK(mesh.getSecondaryIdentity(2) == nullptr);
	CHECK(mesh.searchSecondaryPeersByHash(1, &mesh.client_id.pub_key[0]) == 1);
	uint8_t fetched_secret[PUB_KEY_SIZE] = {};
	mesh.getSecondaryPeerSharedSecret(1, fetched_secret, 0);
	CHECK(memcmp(fetched_secret, mesh.bbs_secret, PUB_KEY_SIZE) == 0);
}

TEST(bbs_store_persistence, "ZTC-BBS-003", "BbsStore persists users, boards, pinned-preserving ring posts, mail, wall, polls, and bulletins across reboot")
{
	MemBackend backend;
	uint8_t alice[32], bob[32];
	makePub(0xAA, alice);
	makePub(0xBB, bob);

	{
		bbs::BbsStore store;
		CHECK(store.begin(&backend, bbs::LANG_ES));
		CHECK(store.countBoards() == 4);

		int ai = store.upsertUser(alice, "Alice", bbs::LANG_ES, 100);
		int bi = store.upsertUser(bob, "Bob", bbs::LANG_EN, 101);
		CHECK(ai >= 0 && bi >= 0);
		CHECK(store.setHandle(ai, "alice"));
		CHECK(store.setHandle(bi, "bob"));
		store.flushIfDirty();

		// Pin post #1, then fill past MAX_POSTS_PER_BOARD to verify pinned survives eviction.
		bool ok = false;
		uint32_t p1 = store.addPost(1, alice, "alice", "Pinned guide", 105, &ok);
		CHECK(ok && p1 == 1);
		bool pinned = false;
		CHECK(store.togglePin(1, p1, pinned) && pinned);
		for (int i = 0; i < bbs::MAX_POSTS_PER_BOARD + 3; i++) {
			char txt[32];
			snprintf(txt, sizeof(txt), "msg-%d", i);
			CHECK(store.addPost(1, bob, "bob", txt, (uint32_t)(110 + i), &ok) > 0 && ok);
		}
		bbs::BoardPost check_pin;
		CHECK(store.getPost(1, p1, check_pin) && check_pin.pinned == 1);

		uint32_t mid = store.sendMail(alice, "alice", bob, "hola bob", 200);
		CHECK(mid == 1);
		CHECK(store.countUnreadMail(bob) == 1);

		CHECK(store.addWall(alice, "alice", "First on wall", 210) == 1);
		const char *opts[2] = {"Yes", "No"};
		uint32_t pid = store.createPoll("Enable solar?", opts, 2, 220);
		CHECK(pid == 1);
		CHECK(store.votePoll(pid, 1, alice) == 0);
		CHECK(store.votePoll(pid, 2, alice) == -2);  // 1 vote per pubkey
	}

	// Simulated reboot: new BbsStore instance reads from same MemBackend.
	{
		bbs::BbsStore store2;
		CHECK(store2.begin(&backend, bbs::LANG_ES));
		CHECK(store2.countUsers() == 2);
		CHECK(store2.findUserByHandle("@alice") >= 0);
		CHECK(store2.countUnreadMail(bob) == 1);

		bbs::MailRecord mr;
		CHECK(store2.readMail(bob, 1, mr));
		CHECK(std::string(mr.text) == "hola bob");
		CHECK(store2.countUnreadMail(bob) == 0);
		CHECK(store2.deleteMail(bob, 1));
		CHECK(!store2.readMail(bob, 1, mr));

		CHECK(store2.pollCount() == 1);
		CHECK(store2.latestPoll()->options[0].votes == 1);
	}
}

TEST(bbs_engine_text_mode, "ZTC-BBS-004", "BbsEngine TEXT mode keeps replies <=150B, supports ES/EN, access modes, bans, and SysOp")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_ES));
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	strcpy(cfg.motd, "Bienvenidos a V43");
	strcpy(cfg.password, "secret99");

	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);

	uint8_t alice[32], bob[32], sysop[32];
	makePub(0xA1, alice);
	makePub(0xB2, bob);
	makePub(0xF0, sysop);

	char reply[256];
	bbs::NotifyEvent nev;
	auto send = [&](const uint8_t *who, const char *name, uint32_t t, const char *msg, bool admin = false) {
		eng.handleMessage(who, name, t, msg, sampleNode(), admin, reply, sizeof(reply), nev);
		CHECK(strlen(reply) <= bbs::MAX_REPLY_BYTES);
		return std::string(reply);
	};

	std::string r = send(alice, "alice", 1000, "");
	CHECK(r.find("[ZephBBS]") != std::string::npos);
	CHECK(r.find("1.Tablones") != std::string::npos);

	// Switch to English
	r = send(alice, "alice", 1005, "/lang en");
	CHECK(r.find("English") != std::string::npos);
	r = send(alice, "alice", 1010, "");
	CHECK(r.find("1.Boards") != std::string::npos);

	// Games shows [App] Chess/Checkers note in chat
	r = send(alice, "alice", 1015, "5");
	CHECK(r.find("[App]") != std::string::npos);

	// Node status shows battery/temp/SNR
	r = send(alice, "alice", 1020, "/node");
	CHECK(r.find("V43-Hill") != std::string::npos);
	CHECK(r.find("4120mV") != std::string::npos);

	// Post and read back
	r = send(alice, "alice", 1025, "/post 1 Hola mesh!");
	CHECK(r.find("#1") != std::string::npos);
	r = send(alice, "alice", 1030, "/read 1");
	CHECK(r.find("Hola mesh!") != std::string::npos);

	// Readonly blocks write until /pass
	cfg.access = bbs::ACCESS_READ_ONLY;
	r = send(bob, "bob", 1035, "/post 1 Nope");
	CHECK(r.find("/pass") != std::string::npos);

	// Private locks completely until /pass
	cfg.access = bbs::ACCESS_PRIVATE;
	r = send(bob, "bob", 1040, "/boards");
	CHECK(r.find("/pass") != std::string::npos);
	r = send(bob, "bob", 1045, "/pass wrong");
	CHECK(r.find("incorrecta") != std::string::npos || r.find("Invalid") != std::string::npos);
	r = send(bob, "bob", 1050, "/pass secret99");
	CHECK(r.find("concedido") != std::string::npos || r.find("granted") != std::string::npos);
	r = send(bob, "bob", 1055, "/post 1 Inside");
	CHECK(r.find("#2") != std::string::npos);

	// SysOp ban blocks bob
	r = send(sysop, "sysop", 1060, "/sys ban @bob", true);
	CHECK(r.find("SysOp OK") != std::string::npos);
	r = send(bob, "bob", 1065, "/boards");
	CHECK(r.find("baneado") != std::string::npos || r.find("banned") != std::string::npos);
}

TEST(bbs_engine_client_b1_and_notify, "ZTC-BBS-005", "BbsEngine @B1: client protocol handles HELLO/LIST/POST/MAIL/WALL/POLL/NODE and opt-in mail notify")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	cfg.default_lang = bbs::LANG_EN;

	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);

	uint8_t alice[32], bob[32];
	makePub(0xA1, alice);
	makePub(0xB2, bob);

	char reply[256];
	bbs::NotifyEvent nev;

	// Bob enables notify via @B1:PROFILE
	eng.handleMessage(bob, "bob", 1000, "@B1:HELLO:1:chess", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(strncmp(reply, "@B1:OK:1:1/1:", 13) == 0);
	eng.handleMessage(bob, "bob", 1005, "@B1:PROFILE:2:notify:on", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:OK:2:1/1:on");

	// Alice sends mail via @B1 -> triggers opt-in notify for Bob
	eng.handleMessage(alice, "alice", 1010, "@B1:HELLO:10:chess", sampleNode(), false, reply, sizeof(reply), nev);
	eng.handleMessage(alice, "alice", 1015, "@B1:MAIL_SEND:11:@bob:Ping chess?", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:OK:11:1/1:id=1");
	CHECK(nev.valid);
	CHECK(memcmp(nev.to_pub, bob, 32) == 0);
	CHECK(std::string(nev.text).find("@alice") != std::string::npos);

	// Second mail within 300s cooldown suppresses duplicate push
	eng.handleMessage(alice, "alice", 1050, "@B1:MAIL_SEND:12:@bob:Again", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(!nev.valid);

	// NODE + POST + LIST
	eng.handleMessage(alice, "alice", 1060, "@B1:NODE:13", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("n=V43-Hill;mv=4120") != std::string::npos);

	eng.handleMessage(alice, "alice", 1065, "@B1:POST:14:1:Client post", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:OK:14:1/1:seq=1");
	eng.handleMessage(alice, "alice", 1070, "@B1:READ:15:board:1:1", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("Client post") != std::string::npos);

	// Unknown @B1: command cleanly reports UNKNOWN_CMD
	eng.handleMessage(alice, "alice", 1075, "@B1:FUTURE_X:16:1", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:ERR:16:0/0:UNKNOWN_CMD");
}

TEST(bbs_failed_replace, "ZTC-BBS-PERSIST-001", "Failed BBS writes report errors and preserve records and IDs")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	uint8_t alice[32];
	makePub(0xA1, alice);
	const char *opts[] = {"yes", "no"};
	CHECK(store.addWall(alice, "alice", "Existing entry", 100) == 1);
	CHECK(store.createPoll("Existing poll", opts, 2, 100) == 1);
	CHECK(store.setBulletin("local", "Original", "Original body", 100));

	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	cfg.default_lang = bbs::LANG_EN;
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);
	char reply[256];
	bbs::NotifyEvent nev;
	eng.handleMessage(alice, "alice", 1010, "@B1:HELLO:1:chess", sampleNode(), false, reply, sizeof(reply), nev);
	backend.unwritable = "wall.dat";
	eng.handleMessage(alice, "alice", 1015, "@B1:WALL_POST:2:Lost entry", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:ERR:2:0/0:STORE_ERR");
	bbs::WallEntry wall[2];
	int total, pages;
	CHECK(store.listWallPage(1, 2, wall, total, pages) == 1);
	CHECK(total == 1 && std::string(wall[0].text) == "Existing entry");

	backend.unwritable = "polls.dat";
	CHECK(store.createPoll("Lost poll", opts, 2, 1020) == 0);
	CHECK(store.pollCount() == 1 && store.latestPoll()->id == 1);
	CHECK(store.votePoll(1, 1, alice) == -4);
	CHECK(store.latestPoll()->voter_count == 0 && store.latestPoll()->options[0].votes == 0);

	backend.unwritable = "bulletins.dat";
	CHECK(!store.setBulletin("local", "Lost update", "Lost body", 1025));
	CHECK(std::string(store.getBulletinByKey("local")->body) == "Original body");
	backend.unwritable.clear();
	CHECK(store.begin(&backend, bbs::LANG_EN));
	CHECK(store.listWallPage(1, 2, wall, total, pages) == 1);
	CHECK(std::string(wall[0].text) == "Existing entry");
	CHECK(store.pollCount() == 1 && store.latestPoll()->options[0].votes == 0);
	CHECK(std::string(store.getBulletinByKey("local")->body) == "Original body");
	CHECK(store.addWall(alice, "alice", "Next entry", 1030) == 2);
	CHECK(store.votePoll(1, 1, alice) == 0);
	CHECK(store.createPoll("Next poll", opts, 2, 1035) == 2);
}

TEST(bbs_prefs_and_cli_help, "ZTC-BBS-006", "prefs.json round-trips bbs{} and mc.bbs.* keys route to z.bbs.* with help under 158 bytes")
{
	NodePrefs src;
	initNodePrefs(&src);
	src.bbs.enabled = 1;
	CHECK(src.bbs.announce == bbs::ANNOUNCE_OFF);
	src.bbs.announce = bbs::ANNOUNCE_DAILY;
	CHECK(src.bbs.sync_enabled == 0);
	src.bbs.sync_enabled = 1;
	CHECK(src.bbs.sync_interval_min == 180);
	src.bbs.sync_interval_min = 15;
	strcpy(src.bbs.publication, "0123456789abcdef0123456789abcdef");
	memset(src.bbs.sync_links[0], 'b', bbs::SYNC_LINK_HEX);
	src.bbs.access = bbs::ACCESS_PRIVATE;
	src.bbs.default_lang = bbs::LANG_EN;
	strcpy(src.bbs.password, "bbspw");
	strcpy(src.bbs.motd, "Welcome to Solar BBS");

	MemStream ms;
	CHECK(serverPrefsToJson(src, ms));

	NodePrefs dst;
	initNodePrefs(&dst);
	CHECK(serverPrefsFromJson(dst, ms));
	CHECK(dst.bbs.enabled == 1);
	CHECK(dst.bbs.announce == bbs::ANNOUNCE_DAILY);
	CHECK(dst.bbs.sync_enabled == 1);
	CHECK(dst.bbs.sync_interval_min == 15);
	for (uint16_t bad : {0, 14, 1441}) {
		dst.bbs.sync_interval_min = bad;
		bbs::sanitize(dst.bbs);
		CHECK(dst.bbs.sync_interval_min == 180);
	}
	CHECK(strcmp(dst.bbs.publication, "0123456789abcdef0123456789abcdef") == 0);
	CHECK(strlen(dst.bbs.sync_links[0]) == bbs::SYNC_LINK_HEX);
	CHECK(strcmp(dst.bbs.sync_links[0], src.bbs.sync_links[0]) == 0);
	CHECK(dst.bbs.access == bbs::ACCESS_PRIVATE);
	CHECK(dst.bbs.default_lang == bbs::LANG_EN);
	CHECK(std::string(dst.bbs.password) == "bbspw");
	CHECK(std::string(dst.bbs.motd) == "Welcome to Solar BBS");

	char out[161] = "";
	CHECK(zcmd::helpReply("help mc.bbs", true, out, sizeof(out), false));
	CHECK(std::string(out).find("enable") != std::string::npos);

	char routed[64] = "";
	CHECK(zcmd::route("mc.bbs.enable on", true, false, true, routed, sizeof(routed)) == zcmd::Route::Ready);
	CHECK(std::string(routed) == "set z.bbs.on on");
	CHECK(zcmd::route("mc.bbs.announce news", true, false, true, routed, sizeof(routed)) == zcmd::Route::Ready);
	CHECK(std::string(routed) == "set z.bbs.announce news");
	CHECK(zcmd::route("mc.bbs.stats", true, false, true, routed, sizeof(routed)) == zcmd::Route::Ready);
	CHECK(std::string(routed) == "get z.bbs.stats");
	CHECK(zcmd::route("mc.bbs.sync.board 128", true, false, true, routed, sizeof(routed)) == zcmd::Route::Ready);
	CHECK(std::string(routed) == "get z.bbs.sync.board 128");

	for (const zcmd::Help &h : zcmd::kHelp) {
		if (strncmp(h.key, "mc.bbs.", 7) != 0) continue;
		std::string cmd = std::string("help ") + h.key;
		CHECK(zcmd::helpReply(cmd.c_str(), true, out, sizeof(out), false));
		CHECK(strlen(out) < 158);
	}
}

TEST(bbs_secondary_mac_fail_once, "ZTC-BBS-007", "A packet that self, the room and the BBS all fail to open counts one MAC failure")
{
	static int calls = 0;
	calls = 0;
	struct ResetHook {
		~ResetHook() { test_mac_then_decrypt = nullptr; }
	} reset;
	test_mac_then_decrypt = [](const uint8_t *, uint8_t *, const uint8_t *, int) {
		++calls;
		return 0;
	};
	test_support::Clock clock;
	test_support::Radio radio;
	StaticPoolPacketManager pool;
	Rng rng;
	Rtc rtc;
	Tables tables;
	TwoSlotMesh mesh(radio, clock, rng, rtc, pool, tables);
	mesh.self_id.pub_key[0] = mesh.room_id.pub_key[0] = mesh.bbs_id.pub_key[0] = 0x33;
	mesh.begin();
	auto packet = [](uint8_t fill) {
		std::vector<uint8_t> raw = {uint8_t((PAYLOAD_TYPE_TXT_MSG << 2) | ROUTE_TYPE_FLOOD), 0, 0x33, 0x44};
		raw.insert(raw.end(), 2 + 16, fill);
		return raw;
	};
	for (int n = 0; n < mesh::MacFailThrottle::BUDGET; ++n) {
		radio.incoming.push_back(packet((uint8_t)n));
		mesh.loop();
	}
	CHECK(calls == 3 * mesh::MacFailThrottle::BUDGET);
	radio.incoming.push_back(packet(0x77));
	mesh.loop();
	CHECK(calls == 3 * mesh::MacFailThrottle::BUDGET);
}

TEST(bbs_reservation_bounds, "ZTC-BBS-REGION-001", "Only aligned reservations outside code and trailer can mount")
{
	bbs::Reservation esp{0x310000, 0x4b0000, 0x10000, 0x7c6000, 0x10000};
	CHECK(esp.fits(0x300000));
	CHECK(!esp.fits(0x300001));
	CHECK(!esp.fits(0));
	esp.size += 0x7000;
	CHECK(!esp.fits(1));
	esp.size = UINT32_MAX;
	CHECK(!esp.fits(1));
	bbs::Reservation lite{0xa8000, 0x28000, 0x26000, 0xaa000, 0};
	CHECK(lite.fits(520 * 1024));
	CHECK(!lite.fits(520 * 1024 + 1));
	lite.application = 0x27000;
	lite.slot = 0xa9000;
	CHECK(lite.fits(516 * 1024));
	CHECK(!lite.fits(517 * 1024));
	lite.start--;
	CHECK(!lite.fits(1));
}

TEST(bbs_repair_packed, "ZTC-BBS-REPAIR-001", "Repair reconstructs counts, preserves pins and refuses a truncated stream")
{
	MemBackend backend;
	bbs::BbsStore store;
	uint8_t alice[32];
	makePub(0xAA, alice);
	CHECK(store.begin(&backend, bbs::LANG_ES));
	CHECK(store.addPost(1, alice, "Alice", "test", 100) == 1);
	bool pinned = false;
	CHECK(store.togglePin(1, 1, pinned) && pinned);
	const char* path = "boards/b1.dat";
	bbs::FileHeader header{};
	memcpy(&header, backend.files[path].data(), sizeof(header));
	header.count = 0;
	memcpy(backend.files[path].data(), &header, sizeof(header));
	unsigned verified, repaired;
	CHECK(store.repair(&backend, bbs::LANG_ES, verified, repaired));
	CHECK(verified == 1 && repaired == 1);
	bbs::BoardPost post{};
	CHECK(store.getPost(1, 1, post) && post.pinned);
	backend.files[path].pop_back();
	const auto damaged = backend.files[path];
	CHECK(!store.repair(&backend, bbs::LANG_ES, verified, repaired));
	CHECK(backend.files[path] == damaged);
}

TEST(bbs_repair_tmp, "ZTC-BBS-REPAIR-002", "Recover only complete temporary files when committed data is missing")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_ES));
	CHECK(backend.renameFile("mail.dat", "mail.dat.tmp"));
	CHECK(!store.begin(&backend, bbs::LANG_ES));
	unsigned verified, repaired;
	CHECK(store.repair(&backend, bbs::LANG_ES, verified, repaired));
	CHECK(repaired == 1 && backend.exists("mail.dat"));
	CHECK(backend.renameFile("users.dat", "users.dat.tmp"));
	backend.files["users.dat.tmp"].pop_back();
	CHECK(!store.repair(&backend, bbs::LANG_ES, verified, repaired));
	CHECK(!backend.exists("users.dat") && backend.exists("users.dat.tmp"));
}

TEST(bbs_admin_routes, "ZTC-BBS-ADMIN-001", "Route maintenance through the repeater admin command handler")
{
	char out[64];
	CHECK(zcmd::route("mc.bbs.status", true, false, true, out, sizeof(out)) == zcmd::Route::Ready);
	CHECK(!strcmp(out, "get z.bbs.status"));
	CHECK(zcmd::route("mc.bbs.repair", true, false, true, out, sizeof(out)) == zcmd::Route::Ready);
	CHECK(!strcmp(out, "set z.bbs.repair"));
	CHECK(zcmd::route("mc.bbs.reset", true, false, true, out, sizeof(out)) == zcmd::Route::Ready);
	CHECK(!strcmp(out, "get z.bbs.reset"));
	CHECK(zcmd::route("mc.bbs.reset confirm", true, false, true, out, sizeof(out)) == zcmd::Route::Ready);
	CHECK(!strcmp(out, "set z.bbs.reset confirm"));
}

TEST(bbs_store_unreadable_kept, "ZTC-BBS-008", "A truncated or foreign-sized store file stops the store and is never overwritten")
{
	MemBackend backend;
	uint8_t alice[32];
	makePub(0xAA, alice);
	{
		bbs::BbsStore store;
		CHECK(store.begin(&backend, bbs::LANG_ES));
		CHECK(store.upsertUser(alice, "Alice", bbs::LANG_ES, 100) >= 0);
		store.flushIfDirty();
	}
	const size_t full = sizeof(bbs::FileHeader) + bbs::MAX_USERS * sizeof(bbs::UserRecord);
	CHECK(backend.files["users.dat"].size() == full);

	backend.files["users.dat"].resize(full - 7);
	const std::vector<uint8_t> truncated = backend.files["users.dat"];
	{
		bbs::BbsStore store;
		CHECK(!store.begin(&backend, bbs::LANG_ES));
		CHECK(std::string(store.failedFile()) == "users.dat");
		CHECK(backend.files["users.dat"] == truncated);
	}

	backend.files["users.dat"].resize(full);
	bbs::FileHeader hdr;
	memcpy(&hdr, backend.files["users.dat"].data(), sizeof(hdr));
	hdr.record_size++;
	memcpy(backend.files["users.dat"].data(), &hdr, sizeof(hdr));
	const std::vector<uint8_t> resized = backend.files["users.dat"];
	{
		bbs::BbsStore store;
		CHECK(!store.begin(&backend, bbs::LANG_ES));
		CHECK(backend.files["users.dat"] == resized);
	}
}

TEST(bbs_store_unusable_volume, "ZTC-BBS-009", "begin() fails on an unmounted volume and never rewrites a board or mail header it cannot read")
{
	MemBackend backend;
	backend.mounted = false;
	{
		bbs::BbsStore store;
		CHECK(!store.begin(&backend, bbs::LANG_ES));
		CHECK(store.failedFile() == nullptr);
		CHECK(backend.files.empty());
	}
	backend.mounted = true;
	uint8_t alice[32];
	makePub(0xAA, alice);
	{
		bbs::BbsStore store;
		CHECK(store.begin(&backend, bbs::LANG_ES));
		bool ok = false;
		CHECK(store.addPost(1, alice, "alice", "kept", 100, &ok) == 1 && ok);
		CHECK(store.sendMail(alice, "alice", alice, "note", 101) == 1);
	}
	for (const char *name : {"boards/b1.dat", "mail.dat"}) {
		MemBackend copy = backend;
		copy.files[name].resize(sizeof(bbs::FileHeader) - 2);
		const std::vector<uint8_t> broken = copy.files[name];
		bbs::BbsStore store;
		CHECK(!store.begin(&copy, bbs::LANG_ES));
		CHECK(std::string(store.failedFile()) == name);
		CHECK(copy.files[name] == broken);
	}
}

TEST(bbs_users_on_interaction, "ZTC-BBS-010", "A user is created by its first message with the advert name; last_seen alone waits for flush()")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);
	uint8_t alice[32];
	makePub(0xA1, alice);
	char reply[256];
	bbs::NotifyEvent nev;

	CHECK(store.countUsers() == 0);
	eng.handleMessage(alice, "Alice Hill", 1000, "/node", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(store.countUsers() == 1 && store.usersDirty());
	CHECK(std::string(store.getUser(store.findUserByPubKey(alice))->handle) == "AliceHill");
	store.flushIfDirty();
	const std::vector<uint8_t> saved = backend.files["users.dat"];

	eng.handleMessage(alice, "Alice Hill", 1060, "/node", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(!store.usersDirty() && store.usersTouched());
	store.flushIfDirty();
	CHECK(backend.files["users.dat"] == saved);
	store.flush();
	CHECK(backend.files["users.dat"] != saved && !store.usersTouched());
	bbs::BbsStore again;
	CHECK(again.begin(&backend, bbs::LANG_EN));
	CHECK(again.getUser(again.findUserByPubKey(alice))->last_seen == 1060);
}

TEST(bbs_banned_kept, "ZTC-BBS-011", "A banned user is never evicted from a full user table")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	uint8_t key[32] = {};
	for (int i = 0; i < bbs::MAX_USERS; i++) {
		key[0] = 1;
		key[1] = (uint8_t)i;
		CHECK(store.upsertUser(key, nullptr, bbs::LANG_EN, 100 + (uint32_t)i) >= 0);
	}
	uint8_t banned[32] = {};
	banned[0] = 1;
	CHECK(store.setBanned(banned, 2, true));
	for (int i = 0; i < 2 * bbs::MAX_USERS; i++) {
		key[0] = 2;
		key[1] = (uint8_t)i;
		CHECK(store.upsertUser(key, nullptr, bbs::LANG_EN, 1000 + (uint32_t)i) >= 0);
	}
	const bbs::UserRecord *u = store.getUser(store.findUserByPubKey(banned));
	CHECK(u && u->isBanned());
}

TEST(bbs_global_limits, "ZTC-BBS-012", "The reply bucket and the password-failure count are shared by every key")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	cfg.access = bbs::ACCESS_PRIVATE;
	strcpy(cfg.password, "right");
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);

	for (int i = 0; i < bbs::BbsEngine::GLOBAL_REPLY_BURST; i++) {
		CHECK(eng.admitMessage(5000));
	}
	CHECK(!eng.admitMessage(5000));
	CHECK(!eng.admitMessage(5000 + bbs::BbsEngine::GLOBAL_REPLY_REFILL_SECS - 1));
	CHECK(eng.admitMessage(5000 + bbs::BbsEngine::GLOBAL_REPLY_REFILL_SECS));
	CHECK(!eng.admitMessage(5000 + bbs::BbsEngine::GLOBAL_REPLY_REFILL_SECS));

	char reply[256];
	bbs::NotifyEvent nev;
	uint8_t key[32] = {};
	for (int i = 0; i < bbs::BbsEngine::GLOBAL_FAIL_MAX; i++) {
		key[0] = 0x40;
		key[1] = (uint8_t)i;
		eng.handleMessage(key, nullptr, 6000, "/pass wrong", sampleNode(), false, reply, sizeof(reply), nev);
		CHECK(std::string(reply) == bbs::tr(bbs::LANG_ES, bbs::STR_PASS_BAD));
	}
	key[1] = 0xEE;
	eng.handleMessage(key, nullptr, 6001, "@B1:PASS:1:right", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:ERR:1:0/0:RATE_LIMIT");
	eng.handleMessage(key, nullptr, 6000 + bbs::BbsEngine::FAIL_WINDOW_SECS, "@B1:PASS:2:right", sampleNode(), false,
			  reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:OK:2:1/1:authed=1");
}

TEST(bbs_mail_quota, "ZTC-BBS-013", "Recent unread mail is never evicted: a sender hits its quota, a full store refuses, read mail makes room")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	uint8_t rcpt[32];
	makePub(0x77, rcpt);
	uint8_t from[32] = {};
	bbs::MailError err;
	from[0] = 0x50;
	for (int i = 0; i < bbs::MAIL_UNREAD_PER_SENDER; i++) {
		CHECK(store.sendMail(from, "f", rcpt, "x", 100, &err) != 0 && err == bbs::MailError::None);
	}
	CHECK(store.sendMail(from, "f", rcpt, "x", 100, &err) == 0 && err == bbs::MailError::Quota);

	for (int i = bbs::MAIL_UNREAD_PER_SENDER; i < bbs::MAX_MAIL; i++) {
		from[1] = (uint8_t)(1 + i / bbs::MAIL_UNREAD_PER_SENDER);
		CHECK(store.sendMail(from, "f", rcpt, "x", 100, &err) != 0);
	}
	from[1] = 0xFF;
	CHECK(store.sendMail(from, "f", rcpt, "x", 100, &err) == 0 && err == bbs::MailError::Full);
	CHECK(store.countUnreadMail(rcpt) == bbs::MAX_MAIL);

	bbs::MailRecord m;
	CHECK(store.readMail(rcpt, 5, m));
	const uint32_t id = store.sendMail(from, "f", rcpt, "y", 101, &err);
	CHECK(id != 0 && err == bbs::MailError::None);
	CHECK(!store.readMail(rcpt, 5, m));
	CHECK(store.countUnreadMail(rcpt) == bbs::MAX_MAIL);
}

TEST(bbs_mail_expiry, "ZTC-BBS-085", "A mailbox full of unread mail gives up its oldest after 30 days, one per new mail; read mail goes first, and a clock behind expires nothing")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	const uint32_t t0 = 1700000000u, days30 = 30u * 86400u;
	uint8_t rcpt[32], from[32] = {};
	makePub(0x77, rcpt);
	from[0] = 0x50;
	bbs::MailError err;
	bbs::MailRecord m;
	/* Mail 1 is short and the rest long, so a wrong offset would break the file. */
	for (int i = 0; i < bbs::MAX_MAIL; i++) {
		from[1] = (uint8_t)(i / bbs::MAIL_UNREAD_PER_SENDER);
		CHECK(store.sendMail(from, "f", rcpt, i == 0 ? "x" : "a longer text", t0 + (uint32_t)i, &err) == (uint32_t)(i + 1));
	}
	from[1] = 0xFF;
	CHECK(store.sendMail(from, "f", rcpt, "new", t0 + days30 - 1, &err) == 0 && err == bbs::MailError::Full);
	CHECK(store.sendMail(from, "f", rcpt, "new", t0 - 1, &err) == 0 && err == bbs::MailError::Full);

	/* Only mail 1 is old enough: one new mail fits, a second one does not. */
	const uint32_t id = store.sendMail(from, "f", rcpt, "new", t0 + days30, &err);
	CHECK(id == (uint32_t)bbs::MAX_MAIL + 1 && err == bbs::MailError::None);
	CHECK(store.sendMail(from, "f", rcpt, "more", t0 + days30, &err) == 0 && err == bbs::MailError::Full);
	CHECK(!store.readMail(rcpt, 1, m));
	CHECK(store.countUnreadMail(rcpt) == bbs::MAX_MAIL);

	/* With one read, that one goes and the expired ones stay. */
	CHECK(store.readMail(rcpt, 9, m) && std::string(m.text) == "a longer text");
	CHECK(store.sendMail(from, "f", rcpt, "third", t0 + 2 * days30, &err) != 0);
	CHECK(!store.readMail(rcpt, 9, m) && store.readMail(rcpt, 2, m));

	bbs::BbsStore again;
	CHECK(again.begin(&backend, bbs::LANG_EN));
	CHECK(again.readMail(rcpt, id, m) && std::string(m.text) == "new");
}

TEST(bbs_poll_full, "ZTC-BBS-014", "A vote beyond the voter list is refused and changes no count")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	const char *opts[] = {"a", "b"};
	const uint32_t pid = store.createPoll("q?", opts, 2, 100);
	CHECK(pid != 0);
	uint8_t voter[32] = {};
	for (int i = 0; i < bbs::POLL_MAX_VOTERS; i++) {
		voter[0] = (uint8_t)i;
		voter[1] = (uint8_t)(i >> 8);
		CHECK(store.votePoll(pid, 1, voter) == 0);
	}
	voter[2] = 0x99;
	CHECK(store.votePoll(pid, 1, voter) == -3);
	CHECK(store.latestPoll()->options[0].votes == bbs::POLL_MAX_VOTERS);
}

TEST(bbs_snapshot_location, "ZTC-BBS-015", "/node shows the location the adverts carry, following advert_loc_policy")
{
	bbs::NodeSnapshot snap;
	snap.clear();
	bbs::setSnapshotLocation(snap, ADVERT_LOC_NONE, 41.5, 2.1, 40.0, 3.0);
	CHECK(!snap.has_gps && snap.lat == 0.0 && snap.lon == 0.0);
	bbs::setSnapshotLocation(snap, ADVERT_LOC_PREFS, 41.5, 2.1, 40.0, 3.0);
	CHECK(snap.has_gps && snap.lat == 41.5 && snap.lon == 2.1);
	bbs::setSnapshotLocation(snap, ADVERT_LOC_SHARE, 41.5, 2.1, 40.0, 3.0);
	CHECK(snap.has_gps && snap.lat == 40.0 && snap.lon == 3.0);
	bbs::setSnapshotLocation(snap, ADVERT_LOC_SHARE, 41.5, 2.1, 0.0, 0.0);
	CHECK(!snap.has_gps);
}

TEST(bbs_store_views, "ZTC-BBS-016", "Polls and bulletins are read in place: latest poll, bulletin by index, id, ordinal and key")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	CHECK(store.latestPoll() == nullptr && store.pollCount() == 0);
	const char *opts[] = {"a", "b"};
	store.createPoll("first", opts, 2, 100);
	const uint32_t second = store.createPoll("second", opts, 2, 101);
	CHECK(store.pollCount() == 2 && store.latestPoll()->id == second);

	const int before = store.bulletinCount();
	CHECK(store.setBulletin("zrules", "Rules", "be nice", 100));
	CHECK(store.setBulletin("zfreq", "Freq", "869.6", 100));
	CHECK(store.bulletinCount() == before + 2);
	CHECK(store.bulletinAt(before + 2) == nullptr);
	const bbs::BulletinRecord *b = store.bulletinAt(before + 1);
	CHECK(b && std::string(b->key) == "zfreq");
	CHECK(store.getBulletin(b->id) == b);
	CHECK(store.getBulletinByKey("ZRULES") == store.bulletinAt(before));
	CHECK(store.getBulletin(200) == nullptr);
}

namespace {
struct FakeId {
	uint8_t pub_key[32];
};
}

TEST(bbs_identity_kept, "ZTC-BBS-017", "A persisted BBS identity is never replaced; a new one avoids taken first bytes and is saved first")
{
	uint8_t self_pub[32] = {0x10};
	uint8_t room_pub[32] = {0x20};
	FakeId stored = {{0x10}};
	FakeId id = {};
	int made = 0, saved = 0;
	auto load = [&](FakeId &out) {
		if (stored.pub_key[0] == 0) return false;
		out = stored;
		return true;
	};
	auto save = [&](FakeId &) { saved++; return true; };
	auto make = [&]() { made++; return FakeId{}; };

	CHECK(bbs::resolveIdentity(id, load, save, make, self_pub, room_pub) == bbs::IdSource::Loaded);
	CHECK(id.pub_key[0] == 0x10 && made == 0 && saved == 0);

	stored.pub_key[0] = 0;
	FakeId seq[] = {{{0x00}}, {{0xFF}}, {{0x10}}, {{0x20}}, {{0x42}}};
	int k = 0;
	auto make_seq = [&]() { made++; return seq[k++]; };
	made = 0;
	CHECK(bbs::resolveIdentity(id, load, save, make_seq, self_pub, room_pub) == bbs::IdSource::Created);
	CHECK(id.pub_key[0] == 0x42 && made == 5 && saved == 1);

	auto refuse = [&](FakeId &) { return false; };
	k = 4;
	FakeId untouched = {{0x77}};
	CHECK(bbs::resolveIdentity(untouched, load, refuse, make_seq, self_pub, room_pub) == bbs::IdSource::Failed);
	CHECK(untouched.pub_key[0] == 0x77);
}

TEST(bbs_sysop_reserved, "ZTC-BBS-018", "No user can be called SysOp, by /nick or by its advert name")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	uint8_t a[32], b[32];
	makePub(0x31, a);
	makePub(0x32, b);
	const int ia = store.upsertUser(a, "sysop", bbs::LANG_EN, 100);
	CHECK(ia >= 0 && std::string(store.getUser(ia)->handle) == "u313131");
	const int ib = store.upsertUser(b, "Bob", bbs::LANG_EN, 100);
	CHECK(!store.setHandle(ib, "SysOp"));
	CHECK(!store.setHandle(ib, "@SYSOP"));
	CHECK(std::string(store.getUser(ib)->handle) == "Bob");
	CHECK(store.setHandle(ib, "SysOp2"));
}

TEST(bbs_board_id_range, "ZTC-BBS-019", "Board and bulletin ids outside 1..255 name nothing instead of wrapping to another board")
{
	uint8_t id = 0;
	CHECK(bbs::parseId8("1", id) && id == 1);
	CHECK(bbs::parseId8("255", id) && id == 255);
	CHECK(!bbs::parseId8("0", id) && !bbs::parseId8("256", id) && !bbs::parseId8("257", id));
	CHECK(!bbs::parseId8("-1", id) && !bbs::parseId8("1x", id) && !bbs::parseId8("", id));

	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);
	uint8_t alice[32];
	makePub(0xA7, alice);
	char reply[256];
	bbs::NotifyEvent nev;
	eng.handleMessage(alice, "alice", 1000, "/post 1 hello", sampleNode(), false, reply, sizeof(reply), nev);

	eng.handleMessage(alice, "alice", 1001, "/read 257", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("hello") == std::string::npos);
	eng.handleMessage(alice, "alice", 1002, "@B1:READ:1:board:257", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:ERR:1:0/0:BAD_ARG");
	eng.handleMessage(alice, "alice", 1003, "@B1:READ:2:board:1", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("hello") != std::string::npos);
	eng.handleMessage(alice, "alice", 1004, "@B1:POST:3:257:wrapped", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:ERR:3:0/0:BAD_ARG");
}

TEST(bbs_b1_fields, "ZTC-BBS-020", "B1 fields never carry a separator and no text is cut inside a UTF-8 sequence")
{
	char out[8];
	CHECK(bbs::copyField("a:b|c\r\nd", out, sizeof(out)) == 7 && std::string(out) == "a b c  ");
	CHECK(bbs::copyText("abcde\xC3\xB1", out, sizeof(out)) == 7);
	CHECK(bbs::copyText("abcdef\xC3\xB1", out, sizeof(out)) == 6 && std::string(out) == "abcdef");
	CHECK(bbs::copyText("\xE2\x82\xAC\xE2\x82\xAC\xE2\x82\xAC", out, sizeof(out)) == 6);

	char buf[16];
	size_t used = 0;
	char item[6];
	int l = snprintf(item, sizeof(item), "%s", "abcdefgh");
	bbs::appendItem(buf, sizeof(buf), used, item, l, sizeof(item));
	CHECK(used == 0);
	l = snprintf(item, sizeof(item), "%s", "abc");
	bbs::appendItem(buf, sizeof(buf), used, item, l, sizeof(item));
	CHECK(used == 3 && memcmp(buf, "abc", 3) == 0);

	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	CHECK(store.setBulletin("k:ey", "Ti|tle:x", "bo:dy|z", 100));
	const char *opts[] = {"y:es", "n|o"};
	CHECK(store.createPoll("q", opts, 2, 100) != 0);
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);
	uint8_t alice[32];
	makePub(0xA9, alice);
	char reply[256];
	bbs::NotifyEvent nev;
	eng.handleMessage(alice, "alice", 1000, "@B1:LIST:1:polls", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("1=y es(0),2=n o(0)") != std::string::npos);
	eng.handleMessage(alice, "alice", 1001, "@B1:LIST:2:bulletins", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find(":k ey:Ti tle x") != std::string::npos);
	const bbs::BulletinRecord *b = store.getBulletinByKey("k:ey");
	CHECK(b != nullptr);
	char cmd[32];
	snprintf(cmd, sizeof(cmd), "@B1:READ:3:bulletin:%u", (unsigned)b->id);
	eng.handleMessage(alice, "alice", 1002, cmd, sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:OK:3:1/1:Ti tle x:bo dy z");
}

TEST(bbs_chess_rules_and_bot, "ZTC-BBS-021", "Chess legal rules, Fool's Mate, castling/en-passant/promotion, and bounded bot move")
{
	uint8_t w[32], b[32];
	makePub(0x31, w);
	makePub(0x32, b);

	bbs::ChessMatch m;
	bbs::chessInit(m, 1, w, "Alice", b, "Bob", false, 100);
	char fen[100] = "";
	CHECK(bbs::chessToFen(m, fen, sizeof(fen)));
	CHECK(std::string(fen) == "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1");

	bbs::ChessMove legal[256];
	CHECK(bbs::chessGenerateLegalMoves(m, legal, 256) == 20);

	// Reject illegal move
	CHECK(!bbs::chessApplyUciMove(m, "e2e5", 101));

	// Fool's Mate: 1. f3 e5 2. g4 Qh4#
	CHECK(bbs::chessApplyUciMove(m, "f2f3", 102));
	CHECK(bbs::chessApplyUciMove(m, "e7e5", 103));
	CHECK(bbs::chessApplyUciMove(m, "g2g4", 104));
	CHECK(bbs::chessApplyUciMove(m, "d8h4", 105));
	CHECK(m.status == bbs::GAME_BLACK_WIN);
	CHECK(bbs::chessInCheck(m, 0));

	// En passant + Kingside castling + Promotion + Bot AI
	bbs::chessInit(m, 2, w, "Alice", b, "Bot", true, 200);
	CHECK(bbs::chessApplyUciMove(m, "e2e4", 201));
	CHECK(bbs::chessApplyUciMove(m, "a7a6", 202));
	CHECK(bbs::chessApplyUciMove(m, "e4e5", 203));
	CHECK(bbs::chessApplyUciMove(m, "d7d5", 204));
	CHECK(m.ep_sq >= 0);
	CHECK(bbs::chessApplyUciMove(m, "e5d6", 205)); // en passant capture!

	char bot_mv[16] = "";
	CHECK(bbs::chessComputeBotMove(m, bot_mv, sizeof(bot_mv)));
	CHECK(strlen(bot_mv) >= 4);
	CHECK(bbs::chessApplyUciMove(m, bot_mv, 206));

	// Kingside castling & pawn promotion on a clean position
	bbs::chessInit(m, 3, w, "Alice", b, "Bot", false, 300);
	memset(m.board, 0, sizeof(m.board));
	m.board[4] = bbs::CH_WK;    // e1
	m.board[7] = bbs::CH_WR;    // h1
	m.board[60] = bbs::CH_BK;   // e8
	m.board[48] = bbs::CH_WP;   // a7
	m.castling = 0x01;          // WK
	m.turn = 0;
	CHECK(bbs::chessApplyUciMove(m, "e1g1", 301));
	CHECK(m.board[6] == bbs::CH_WK && m.board[5] == bbs::CH_WR);
	m.turn = 0;
	CHECK(bbs::chessApplyUciMove(m, "a7a8q", 302));
	CHECK(m.board[56] == bbs::CH_WQ);
}

TEST(bbs_checkers_rules_and_bot, "ZTC-BBS-022", "Checkers movement, mandatory multi-jump, kinging, and bounded bot move")
{
	uint8_t w[32], b[32];
	makePub(0x41, w);
	makePub(0x42, b);

	bbs::CheckersMatch m;
	bbs::checkersInit(m, 1, w, "Alice", b, "Bot", true, 100);
	char compact[40] = "";
	CHECK(bbs::checkersToCompactBoard(m, compact, sizeof(compact)));
	CHECK(std::string(compact) == "wwwwwwwwwwww........bbbbbbbbbbbb");

	// Opening moves & bot reply
	CHECK(bbs::checkersApplyMove(m, "c3d4", 101));
	char bot_mv[20] = "";
	CHECK(bbs::checkersComputeBotMove(m, bot_mv, sizeof(bot_mv)));
	CHECK(bbs::checkersApplyMove(m, bot_mv, 102));

	// Mandatory double jump & kinging
	bbs::checkersInit(m, 2, w, "Alice", b, "Bob", false, 200);
	memset(m.board, 0, sizeof(m.board));
	// White man at b4 (rank=3, file=1 -> idx 12), black men at c5 (rank=4, file=2 -> idx 17) & c7 (rank=6, file=2 -> idx 25)
	m.board[12] = bbs::CK_WM;
	m.board[17] = bbs::CK_BM;
	m.board[25] = bbs::CK_BM;
	m.turn = 0;
	// Simple move must be rejected when jump exists
	CHECK(!bbs::checkersApplyMove(m, "b4a5", 201));
	// Double jump b4 -> d6 -> b8 (reaches rank 7 -> becomes King!)
	CHECK(bbs::checkersApplyMove(m, "b4d6b8", 202));
	CHECK(m.board[17] == bbs::CK_EMPTY);
	CHECK(m.board[25] == bbs::CK_EMPTY);
	CHECK(m.board[28] == bbs::CK_WK);
}

TEST(bbs_games_persistence_and_hof, "ZTC-BBS-023", "BbsStore persists Chess/Checkers matches, countPendingTurns, ELO updates, and Hall of Fame")
{
	MemBackend backend;
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;

	uint8_t alice[32], bob[32];
	makePub(0x51, alice);
	makePub(0x52, bob);

	uint32_t cid = 0, kid = 0;
	{
		bbs::BbsStore store;
		CHECK(store.begin(&backend, bbs::LANG_ES));
		int aidx = store.upsertUser(alice, "alice", bbs::LANG_ES, 100);
		int bidx = store.upsertUser(bob, "bob", bbs::LANG_ES, 100);
		CHECK(aidx >= 0 && bidx >= 0);
		store.addDoorsScore(bidx, 25, 100);

		cid = store.createChessMatch(alice, "alice", bob, "bob", false, false, 110);
		kid = store.createCheckersMatch(alice, "alice", bob, "bob", false, false, 110);
		CHECK(cid > 0 && kid > 0);
		CHECK(store.countPendingTurns(alice) == 2);
		CHECK(store.countPendingTurns(bob) == 0);

		bbs::ChessMatch cm;
		CHECK(store.getChessMatch(cid, cm));
		CHECK(bbs::chessApplyUciMove(cm, "e2e4", 120));
		store.saveChessMatch(cm);
		CHECK(store.countPendingTurns(alice) == 1);
		CHECK(store.countPendingTurns(bob) == 1);

		store.updateMatchElo(alice, bob, true, bbs::GAME_WHITE_WIN);
		store.flushIfDirty();
	}

	// Reload from backend
	bbs::BbsStore reloaded;
	CHECK(reloaded.begin(&backend, bbs::LANG_ES));
	bbs::ChessMatch cm2;
	CHECK(reloaded.getChessMatch(cid, cm2));
	CHECK(cm2.turn == 1);
	CHECK(std::string(cm2.last_move) == "e2e4");

	bbs::CheckersMatch km2;
	CHECK(reloaded.getCheckersMatch(kid, km2));
	CHECK(km2.turn == 0);

	int hof_chess[4], hof_doors[4];
	int nc = reloaded.listHallOfFame(hof_chess, 4, 0);
	int nd = reloaded.listHallOfFame(hof_doors, 4, 2);
	CHECK(nc == 2 && nd == 2);
	CHECK(memcmp(reloaded.getUser(hof_chess[0])->pubkey, alice, 32) == 0);
	CHECK(reloaded.getUser(hof_chess[0])->chess_elo > 1200);
	CHECK(memcmp(reloaded.getUser(hof_doors[0])->pubkey, bob, 32) == 0);
	CHECK(reloaded.getUser(hof_doors[0])->doors_score == 25);
}

TEST(bbs_doors_games, "ZTC-BBS-024", "BbsDoors plays Wordle, Hangman, Blackjack, and Trivia in ES/EN and awards points")
{
	uint8_t alice[32];
	makePub(0x61, alice);

	bbs::BbsDoors doors;
	char out[140] = "";

	// Wordle
	doors.handleWordle(alice, bbs::LANG_EN, 100, "", out, sizeof(out));
	CHECK(strlen(out) > 0 && strlen(out) <= 130);
	doors.handleWordle(alice, bbs::LANG_ES, 101, "RADIO", out, sizeof(out));
	CHECK(std::string(out).find("RADIO") != std::string::npos || strlen(out) > 0);

	// Hangman
	doors.handleHangman(alice, bbs::LANG_ES, 102, "", out, sizeof(out));
	CHECK(strlen(out) > 0);
	doors.handleHangman(alice, bbs::LANG_ES, 103, "a", out, sizeof(out));
	CHECK(strlen(out) > 0);

	// Blackjack
	doors.handleBlackjack(alice, bbs::LANG_EN, 104, "new", out, sizeof(out));
	CHECK(std::string(out).find("BJ") != std::string::npos);
	uint16_t bj_pts = doors.handleBlackjack(alice, bbs::LANG_EN, 105, "stand", out, sizeof(out));
	CHECK(bj_pts <= 20);

	// Trivia
	doors.handleTrivia(alice, bbs::LANG_EN, 106, "new", out, sizeof(out));
	CHECK(std::string(out).find("?") != std::string::npos);
	doors.handleTrivia(alice, bbs::LANG_EN, 107, "1", out, sizeof(out));
	CHECK(strlen(out) > 0);
}

TEST(bbs_engine_games_and_doors_e2e, "ZTC-BBS-025", "BbsEngine runs @B1: games, bot task, doors, HOF, HELLO turn=, and TEXT door commands")
{
	MemBackend backend;
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_ES));
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);

	uint8_t alice[32];
	makePub(0x71, alice);

	char reply[160] = "";
	bbs::NotifyEvent nev{};
	bbs::PendingBotTask bot{};

	// New chess vs bot as White
	eng.handleMessage(alice, "alice", 1000, "@B1:GAME_NEW:1:chess:bot:w", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	CHECK(std::string(reply) == "@B1:OK:1:1/1:id=1;side=w;turn=w");
	CHECK(!bot.valid);

	// HELLO shows turn=1
	eng.handleMessage(alice, "alice", 1005, "@B1:HELLO:2", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	CHECK(std::string(reply).find("turn=1;") != std::string::npos);

	// Player makes move -> triggers PendingBotTask
	eng.handleMessage(alice, "alice", 1010, "@B1:GAME_MOVE:3:chess:1:e2e4", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	CHECK(std::string(reply).rfind("@B1:OK:3:1/1:c;1;0;b;e2e4;", 0) == 0);
	CHECK(bot.valid && bot.game_kind == bbs::GAME_KIND_CHESS && bot.match_id == 1);

	// Background bot computes reply move
	char bot_reply[160] = "";
	CHECK(eng.runBotTask(bot, 1012, bot_reply, sizeof(bot_reply)));
	CHECK(std::string(bot_reply).rfind("@B1:OK:3:1/1:c;1;0;w;", 0) == 0);

	// LIST:games & GAME_RESIGN
	eng.handleMessage(alice, "alice", 1020, "@B1:LIST:4:games:1", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	CHECK(std::string(reply).find("c1*Bot:0") != std::string::npos);
	eng.handleMessage(alice, "alice", 1025, "@B1:GAME_RESIGN:5:chess:1", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	CHECK(std::string(reply) == "@B1:OK:5:1/1:resigned");

	// Door + HOF + TEXT commands (all <= 150 B)
	eng.handleMessage(alice, "alice", 1030, "@B1:DOOR:6:bj:new", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	CHECK(std::string(reply).rfind("@B1:OK:6:1/1:BJ", 0) == 0);
	eng.handleMessage(alice, "alice", 1035, "@B1:LIST:7:hof:chess", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	CHECK(std::string(reply).find("alice:") != std::string::npos);
	eng.handleMessage(alice, "alice", 1040, "/wordle", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	CHECK(strlen(reply) > 0 && strlen(reply) <= 150);
	eng.handleMessage(alice, "alice", 1045, "/hof", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	CHECK(strlen(reply) > 0 && strlen(reply) <= 150);
}

TEST(bbs_modem_framing, "ZTC-BBS-026", "BbsModemFraming detects @B1: frames and round-trips SelfInfo, SendAck, RxDm, SendDm, and Contacts chunks")
{
	CHECK(bbs::isBbsClientFrame("@B1:HELLO:1"));
	CHECK(!bbs::isBbsClientFrame("/menu"));
	CHECK(!bbs::isBbsClientFrame(nullptr));

	uint8_t pk[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
	uint8_t buf[200];

	size_t n = bbs::encodeSelfInfo(buf, sizeof(buf), pk, "V43-Comp");
	CHECK(n == 9 + 8 && buf[0] == bbs::MODEM_EVT_SELF_INFO && buf[7] == 8);
	CHECK(memcmp(buf + 1, pk, 6) == 0);
	CHECK((buf[16] & bbs::MODEM_CAP_COMPANION) != 0);

	n = bbs::encodeSendAck(buf, sizeof(buf), 0, 0x12345678U, 2500U);
	CHECK(n == 10 && buf[0] == bbs::MODEM_EVT_SEND_ACK && buf[1] == 0);
	CHECK(bbs::getLe32(buf + 2) == 0x12345678U && bbs::getLe32(buf + 6) == 2500U);

	n = bbs::encodeRxDm(buf, sizeof(buf), pk, 1700000123U, -12, "@B1:OK:1:1/1:hi");
	CHECK(n == 13 + 15 && buf[0] == bbs::MODEM_EVT_RX_DM);
	CHECK((int8_t)buf[11] == -12 && buf[12] == 15);

	// Encode CMD_SEND_DM and decode
	uint8_t tx[64];
	const char *cmd = "@B1:GAME_MOVE:1:c:1:e2e4";
	size_t cmd_len = strlen(cmd);
	tx[0] = bbs::MODEM_CMD_SEND_DM;
	memcpy(tx + 1, pk, 6);
	tx[7] = (uint8_t)cmd_len;
	memcpy(tx + 8, cmd, cmd_len);

	uint8_t out_pk[6] = {};
	char out_txt[64] = "";
	CHECK(bbs::decodeSendDm(tx, 8 + cmd_len, out_pk, out_txt, sizeof(out_txt)));
	CHECK(memcmp(out_pk, pk, 6) == 0 && std::string(out_txt) == cmd);
	// Reject truncated packet or tiny output buffer
	CHECK(!bbs::decodeSendDm(tx, 8 + cmd_len - 1, out_pk, out_txt, sizeof(out_txt)));
	CHECK(!bbs::decodeSendDm(tx, 8 + cmd_len, out_pk, out_txt, 8));

	// Contacts chunk
	size_t used = bbs::encodeContactsChunkHeader(buf, sizeof(buf), true);
	CHECK(used == 3 && buf[0] == bbs::MODEM_EVT_CONTACTS && buf[1] == 1 && buf[2] == 0);
	CHECK(bbs::appendContactEntry(buf, sizeof(buf), used, pk, 2, "V43-Repeater"));
	CHECK(buf[2] == 1 && used == 3 + 8 + 12);
}

TEST(bbs_bot_plays_white, "ZTC-BBS-027", "A user who takes Black against the bot moves after the bot, sees the turn and can resign")
{
	MemBackend backend;
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);

	uint8_t alice[32];
	makePub(0x72, alice);
	char reply[160] = "";
	char bot_reply[160] = "";
	bbs::NotifyEvent nev{};
	bbs::PendingBotTask bot{};

	eng.handleMessage(alice, "alice", 1000, "@B1:GAME_NEW:1:chess:bot:b", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	CHECK(std::string(reply) == "@B1:OK:1:1/1:id=1;side=b;turn=w");
	CHECK(bot.valid && bot.match_id == 1);
	CHECK(eng.runBotTask(bot, 1001, bot_reply, sizeof(bot_reply)));
	CHECK(std::string(bot_reply).rfind("@B1:OK:1:1/1:c;1;0;b;", 0) == 0);
	CHECK(store.countPendingTurns(alice) == 1);

	eng.handleMessage(alice, "alice", 1002, "@B1:GAME_STATE:2:chess:1", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	CHECK(std::string(reply).rfind("@B1:OK:2:1/1:c;1;0;b;", 0) == 0);
	eng.handleMessage(alice, "alice", 1003, "@B1:LIST:3:games:1", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	CHECK(std::string(reply).find("c1*Bot:0") != std::string::npos);

	bot.clear();
	eng.handleMessage(alice, "alice", 1004, "@B1:GAME_MOVE:4:chess:1:a7a6", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	CHECK(std::string(reply).rfind("@B1:OK:4:1/1:c;1;0;w;a7a6;", 0) == 0);
	CHECK(bot.valid);
	CHECK(store.countPendingTurns(alice) == 0);
	eng.handleMessage(alice, "alice", 1005, "@B1:GAME_MOVE:5:chess:1:b7b6", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	CHECK(std::string(reply) == "@B1:ERR:5:0/0:NOT_YOUR_TURN");
	eng.handleMessage(alice, "alice", 1006, "@B1:GAME_RESIGN:6:chess:1", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	CHECK(std::string(reply) == "@B1:OK:6:1/1:resigned");

	bot.clear();
	eng.handleMessage(alice, "alice", 1010, "@B1:GAME_NEW:7:checkers:bot:b", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	CHECK(std::string(reply) == "@B1:OK:7:1/1:id=1;side=b;turn=w");
	CHECK(eng.runBotTask(bot, 1011, bot_reply, sizeof(bot_reply)));
	bbs::CheckersMatch km;
	CHECK(store.getCheckersMatch(1, km) && km.turn == 1);
	bbs::CheckersMove legal[48];
	CHECK(bbs::checkersGenerateLegalMoves(km, legal, 48) > 0);
	char mv[20];
	bbs::checkersMoveToStr(legal[0], mv, sizeof(mv));
	char cmd[64];
	snprintf(cmd, sizeof(cmd), "@B1:GAME_MOVE:8:checkers:1:%s", mv);
	bot.clear();
	eng.handleMessage(alice, "alice", 1012, cmd, sampleNode(), false, reply, sizeof(reply), nev, &bot);
	CHECK(std::string(reply).rfind("@B1:OK:8:1/1:k;1;0;w;", 0) == 0);
	CHECK(bot.valid);
}

TEST(bbs_active_matches_kept, "ZTC-BBS-028", "An active match is never evicted: a key holds at most 4 per game and a full file refuses")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));

	uint8_t keys[5][32];
	for (int i = 0; i < 5; i++) makePub((uint8_t)(0x80 + i), keys[i]);
	const uint8_t none[32] = {};

	for (int i = 0; i < bbs::MAX_ACTIVE_MATCHES_PER_KEY; i++) {
		CHECK(store.createChessMatch(keys[0], "k0", none, "Bot", true, false, 100) > 0);
	}
	CHECK(store.createChessMatch(keys[0], "k0", none, "Bot", true, false, 101) == 0);
	CHECK(store.createChessMatch(none, "Bot", keys[0], "k0", true, true, 101) == 0);
	CHECK(store.createChessMatch(keys[1], "k1", keys[0], "k0", false, false, 101) == 0);

	for (int k = 1; k < 4; k++) {
		for (int i = 0; i < bbs::MAX_ACTIVE_MATCHES_PER_KEY; i++) {
			CHECK(store.createChessMatch(keys[k], "k", none, "Bot", true, false, 110) > 0);
		}
	}
	CHECK(store.createChessMatch(keys[4], "k4", none, "Bot", true, false, 120) == 0);
	for (uint32_t id = 1; id <= (uint32_t)bbs::MAX_CHESS_MATCHES; id++) {
		bbs::ChessMatch m;
		CHECK(store.getChessMatch(id, m) && m.status == bbs::GAME_ACTIVE);
	}

	bbs::ChessMatch done;
	CHECK(store.getChessMatch(3, done));
	done.status = bbs::GAME_DRAW;
	CHECK(store.saveChessMatch(done));
	const uint32_t id = store.createChessMatch(keys[4], "k4", none, "Bot", true, false, 130);
	CHECK(id == (uint32_t)bbs::MAX_CHESS_MATCHES + 1);
	CHECK(!store.getChessMatch(3, done));
}

namespace {
/* users.dat record of schema 2 (phase 1), before doors_score. */
struct UserRecordV2 {
	uint8_t valid;
	uint8_t flags;
	uint8_t lang;
	uint8_t reserved;
	uint8_t pubkey[32];
	char handle[bbs::HANDLE_MAX + 1];
	char bio[bbs::BIO_MAX + 1];
	uint32_t last_seen;
	uint32_t last_notify;
	uint16_t chess_elo;
	uint16_t checkers_elo;
};
}  // namespace

TEST(bbs_users_migrated, "ZTC-BBS-029", "A schema-2 users.dat with shorter records is migrated, keeping bans and ratings")
{
	static_assert(sizeof(UserRecordV2) < sizeof(bbs::UserRecord), "UserRecord grew");
	MemBackend backend;
	{
		bbs::BbsStore store;
		CHECK(store.begin(&backend, bbs::LANG_EN));
	}

	UserRecordV2 old[2];
	memset(old, 0, sizeof(old));
	old[0].valid = 1;
	old[0].flags = bbs::USER_FLAG_BANNED;
	makePub(0x91, old[0].pubkey);
	strcpy(old[0].handle, "mallory");
	old[0].chess_elo = 1350;
	old[0].checkers_elo = 1100;
	bbs::FileHeader hdr{};
	hdr.magic = bbs::BbsStore::FILE_MAGIC;
	hdr.version = 2;
	hdr.record_size = sizeof(UserRecordV2);
	hdr.count = 2;
	hdr.next_id = 1;
	CHECK(backend.replaceFile("users.dat", &hdr, sizeof(hdr), old, sizeof(old)));

	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	int idx = store.findUserByPubKey(old[0].pubkey);
	CHECK(idx >= 0);
	const bbs::UserRecord* u = store.getUser(idx);
	CHECK(u && u->isBanned() && std::string(u->handle) == "mallory");
	CHECK(u->chess_elo == 1350 && u->checkers_elo == 1100 && u->doors_score == 0);

	bbs::FileHeader now{};
	CHECK(backend.readFile("users.dat", 0, &now, sizeof(now), nullptr));
	CHECK(now.version == bbs::BbsStore::SCHEMA_VERSION && now.record_size == sizeof(bbs::UserRecord));

	hdr.record_size = sizeof(bbs::UserRecord) + 4;
	backend.files.erase("users.dat");
	CHECK(backend.replaceFile("users.dat", &hdr, sizeof(hdr), nullptr, 0));
	bbs::BbsStore refused;
	CHECK(!refused.begin(&backend, bbs::LANG_EN));
}

TEST(bbs_bot_turn_recovered, "ZTC-BBS-030", "A bot turn lost to a busy bot or a reboot is found in the match file and requeued")
{
	MemBackend backend;
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	uint8_t alice[32];
	makePub(0x73, alice);
	char reply[160] = "";
	bbs::NotifyEvent nev{};
	bbs::PendingBotTask bot{};
	{
		bbs::BbsStore store;
		CHECK(store.begin(&backend, bbs::LANG_EN));
		bbs::BbsEngine eng;
		eng.begin(&store, &cfg);
		eng.handleMessage(alice, "alice", 1000, "@B1:GAME_NEW:1:checkers:bot:w", sampleNode(), false,
				  reply, sizeof(reply), nev, &bot);
		CHECK(!bot.valid);
		CHECK(!store.findBotTurn(bot));
		eng.handleMessage(alice, "alice", 1001, "@B1:GAME_MOVE:2:checkers:1:c3d4", sampleNode(), false,
				  reply, sizeof(reply), nev, &bot);
		CHECK(bot.valid);
	}

	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	bbs::PendingBotTask found{};
	CHECK(store.findBotTurn(found));
	CHECK(found.valid && found.game_kind == bbs::GAME_KIND_CHECKERS && found.match_id == 1);
	CHECK(memcmp(found.reply_to_pub, alice, 32) == 0);

	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);
	bot.clear();
	eng.handleMessage(alice, "alice", 1002, "@B1:GAME_STATE:3:checkers:1", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	CHECK(bot.valid && bot.match_id == 1 && std::string(bot.seq) == "3");
	bot.clear();
	eng.handleMessage(alice, "alice", 1003, "@B1:GAME_MOVE:4:checkers:1:e3f4", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	CHECK(std::string(reply) == "@B1:ERR:4:0/0:NOT_YOUR_TURN");
	CHECK(bot.valid);

	char bot_reply[160];
	CHECK(eng.runBotTask(found, 1004, bot_reply, sizeof(bot_reply)));
	CHECK(!store.findBotTurn(found));
	CHECK(!eng.runBotTask(bot, 1005, bot_reply, sizeof(bot_reply)));
}

TEST(bbs_modem_contacts_chunks, "ZTC-BBS-031", "The modem lists every contact once, chunk by chunk as the queue takes them, and always ends with done=1")
{
	const int total = 130;
	auto get = [](int i, uint8_t pk6[6], uint8_t &type, char *name) {
		if (i % 7 == 3) return false;
		memset(pk6, 0, 6);
		pk6[0] = (uint8_t)i;
		pk6[1] = (uint8_t)(i >> 8);
		type = 1;
		snprintf(name, bbs::CONTACT_NAME_MAX + 1, "%s%d", i % 2 ? "a-very-long-contact-name-over-31-bytes-" : "n", i);
		return true;
	};
	std::vector<int> seen;
	int cursor = 0;
	int chunks = 0;
	bool done = false;
	for (int attempt = 0; attempt < 1000 && !done; attempt++) {
		uint8_t buf[172];
		int next = cursor;
		size_t n = bbs::buildContactsChunk(buf, sizeof(buf), cursor, total, 4, get, next);
		CHECK(n >= 3 && buf[0] == bbs::MODEM_EVT_CONTACTS && buf[2] <= 4);
		if (attempt % 3 == 1) continue;  // queue full: the same chunk is built again
		size_t at = 3;
		for (int e = 0; e < buf[2]; e++) {
			seen.push_back(buf[at] | (buf[at + 1] << 8));
			CHECK(buf[at + 7] <= bbs::CONTACT_NAME_MAX);
			at += 8 + buf[at + 7];
		}
		CHECK(at == n);
		cursor = next;
		chunks++;
		done = buf[1] == 1;
	}
	CHECK(done && cursor == total);
	int expected = 0;
	for (int i = 0; i < total; i++) {
		if (i % 7 == 3) continue;
		CHECK(expected < (int)seen.size() && seen[expected] == i);
		expected++;
	}
	CHECK(expected == (int)seen.size() && chunks >= expected / 4);

	uint8_t buf[172];
	int next = -1;
	size_t n = bbs::buildContactsChunk(buf, sizeof(buf), 0, 0, 4, get, next);
	CHECK(n == 3 && buf[1] == 1 && buf[2] == 0 && next == 0);
	CHECK(bbs::buildContactsChunk(buf, bbs::CONTACTS_CHUNK_MIN_CAP - 1, 0, 5, 4, get, next) == 0);
}

TEST(bbs_game_state_players_only, "ZTC-BBS-032", "GAME_STATE answers only the players of a match")
{
	MemBackend backend;
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);
	uint8_t alice[32], eve[32];
	makePub(0x74, alice);
	makePub(0x75, eve);
	char reply[160] = "";
	bbs::NotifyEvent nev{};
	bbs::PendingBotTask bot{};
	eng.handleMessage(alice, "alice", 1000, "@B1:GAME_NEW:1:chess:bot:w", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	eng.handleMessage(eve, "eve", 1001, "@B1:GAME_STATE:2:chess:1", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	CHECK(std::string(reply) == "@B1:ERR:2:0/0:NOT_PLAYER");
	eng.handleMessage(alice, "alice", 1002, "@B1:GAME_STATE:3:chess:1", sampleNode(), false,
			  reply, sizeof(reply), nev, &bot);
	CHECK(std::string(reply).rfind("@B1:OK:3:1/1:c;1;0;w;", 0) == 0);
}

TEST(bbs_doors_read_only, "ZTC-BBS-033", "Doors are refused to a guest of a read-only BBS and score nothing")
{
	MemBackend backend;
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	cfg.access = bbs::ACCESS_READ_ONLY;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);
	uint8_t guest[32];
	makePub(0x76, guest);
	char reply[160] = "";
	bbs::NotifyEvent nev{};
	eng.handleMessage(guest, "guest", 1000, "@B1:DOOR:1:bj:new", sampleNode(), false,
			  reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:ERR:1:0/0:READ_ONLY");
	eng.handleMessage(guest, "guest", 1001, "/trivia", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == bbs::tr(cfg.default_lang, bbs::STR_READ_ONLY));
	int idx = store.findUserByPubKey(guest);
	CHECK(idx >= 0 && store.getUser(idx)->doors_score == 0);
}

TEST(bbs_doors_bounded, "ZTC-BBS-034", "Door points stop at the daily allowance, are written with the batched flush, and trivia does not repeat a question")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	uint8_t alice[32];
	makePub(0x77, alice);
	int idx = store.upsertUser(alice, "alice", bbs::LANG_EN, 100);
	store.flush();
	uint32_t day0 = 20000u * 86400u;
	uint16_t total = 0;
	for (int i = 0; i < 20; i++) total = (uint16_t)(total + store.addDoorsScore(idx, 15, day0 + (uint32_t)i));
	CHECK(total == bbs::DOORS_DAILY_POINTS_MAX);
	CHECK(store.getUser(idx)->doors_score == bbs::DOORS_DAILY_POINTS_MAX);
	CHECK(!store.usersDirty() && store.usersTouched());
	CHECK(store.addDoorsScore(idx, 15, day0 + 86400u) == 15);

	bbs::BbsDoors doors;
	char out[140];
	std::vector<std::string> asked;
	for (int i = 0; i < 10; i++) {
		doors.handleTrivia(alice, bbs::LANG_EN, 500 + (uint32_t)i, "", out, sizeof(out));
		std::string q(out);
		for (const auto& prev : asked) CHECK(prev != q);
		asked.push_back(q);
		doors.handleTrivia(alice, bbs::LANG_EN, 500 + (uint32_t)i, "a", out, sizeof(out));
	}
}

TEST(bbs_modem_rx_dm_whole, "ZTC-BBS-035", "A DM too long for one modem frame is refused whole, never cut")
{
	uint8_t pk[6] = { 1, 2, 3, 4, 5, 6 };
	uint8_t buf[172];
	std::string fits(sizeof(buf) - 13, 'x');
	CHECK(bbs::encodeRxDm(buf, sizeof(buf), pk, 1, 0, fits.c_str()) == sizeof(buf));
	CHECK(buf[12] == fits.size());
	std::string longer = fits + "y";
	CHECK(bbs::encodeRxDm(buf, sizeof(buf), pk, 1, 0, longer.c_str()) == 0);
	uint8_t big[300];
	std::string over255(256, 'z');
	CHECK(bbs::encodeRxDm(big, sizeof(big), pk, 1, 0, over255.c_str()) == 0);
}

static void loadFenBoard(bbs::ChessMatch& m, const char* fen)
{
	memset(m.board, 0, sizeof(m.board));
	int r = 7, f = 0;
	for (const char* p = fen; *p && *p != ' '; p++) {
		if (*p == '/') { r--; f = 0; continue; }
		if (*p >= '1' && *p <= '8') { f += *p - '0'; continue; }
		const char* kinds = "PNBRQK";
		const char* at = strchr(kinds, toupper((unsigned char)*p));
		int8_t v = (int8_t)(at - kinds + 1);
		m.board[r * 8 + f] = isupper((unsigned char)*p) ? v : (int8_t)-v;
		f++;
	}
}

TEST(bbs_chess_move_bounds, "ZTC-BBS-036", "The richest chess position keeps all 218 legal moves and accepts the last one generated")
{
	bbs::ChessMatch m;
	uint8_t a[32], b[32];
	makePub(0x78, a);
	makePub(0x79, b);
	bbs::chessInit(m, 1, a, "a", b, "b", false, 1);
	loadFenBoard(m, "R6R/3Q4/1Q4Q1/4Q3/2Q4Q/Q4Q2/pp1Q4/kBNN1KB1 w - - 0 1");
	m.castling = 0;
	static bbs::ChessMove legal[bbs::CHESS_MAX_PSEUDO_MOVES];
	int n = bbs::chessGenerateLegalMoves(m, legal, bbs::CHESS_MAX_PSEUDO_MOVES);
	CHECK(n == 218);
	CHECK(bbs::chessHasLegalMove(m));
	const bbs::ChessMove last = legal[n - 1];
	char uci[6] = { (char)('a' + (last.from & 7)), (char)('1' + (last.from >> 3)),
			(char)('a' + (last.to & 7)), (char)('1' + (last.to >> 3)), 0, 0 };
	CHECK(bbs::chessApplyUciMove(m, uci, 2));
	CHECK(m.turn == 1);
}

TEST(bbs_game_draw_rules, "ZTC-BBS-037", "Chess draws on bare material and 50 quiet moves; checkers after 40 quiet moves each")
{
	uint8_t a[32], b[32];
	makePub(0x7A, a);
	makePub(0x7B, b);
	bbs::ChessMatch m;
	bbs::chessInit(m, 1, a, "a", b, "b", false, 1);
	loadFenBoard(m, "8/8/8/8/8/2k5/8/K1n5 w - - 0 1");
	m.castling = 0;
	CHECK(bbs::chessInsufficientMaterial(m));
	loadFenBoard(m, "8/8/8/8/2k5/8/1q6/K7 w - - 0 1");
	CHECK(!bbs::chessInsufficientMaterial(m));
	CHECK(bbs::chessApplyUciMove(m, "a1b2", 2));  // takes the queen: K v K
	CHECK(m.status == bbs::GAME_DRAW);
	loadFenBoard(m, "8/8/8/4b3/8/2k5/8/K1B5 w - - 0 1");
	CHECK(bbs::chessInsufficientMaterial(m));  // both bishops on dark squares
	loadFenBoard(m, "8/8/8/3b4/8/2k5/8/K1B5 w - - 0 1");
	CHECK(!bbs::chessInsufficientMaterial(m));
	bbs::chessInit(m, 2, a, "a", b, "b", false, 1);
	m.halfmove = 99;
	CHECK(bbs::chessApplyUciMove(m, "g1f3", 2));
	CHECK(m.status == bbs::GAME_DRAW);

	bbs::CheckersMatch k;
	bbs::checkersInit(k, 3, a, "a", b, "b", false, 1);
	memset(k.board, 0, sizeof(k.board));
	k.board[0] = bbs::CK_WK;   // a1
	k.board[31] = bbs::CK_BK;  // h8
	const char* white[2] = { "a1b2", "b2a1" };
	const char* black[2] = { "h8g7", "g7h8" };
	int plies = 0;
	while (k.status == bbs::GAME_ACTIVE && plies < 200) {
		const char* const* moves = (plies % 2) ? black : white;
		CHECK(bbs::checkersApplyMove(k, moves[(plies / 2) % 2], 2));
		plies++;
	}
	CHECK(k.status == bbs::GAME_DRAW && plies == bbs::CHECKERS_DRAW_QUIET_PLIES);
}

TEST(bbs_feeds_parsers, "ZTC-BBS-038", "BbsFeeds parses URLs, Open-Meteo JSON, HamQSL XML, and RSS/Atom XML cleanly and safely")
{
	bbs::ParsedUrl pu;
	CHECK(bbs::parseHttpUrl("https://api.open-meteo.com/v1/forecast?lat=41", pu));
	CHECK(pu.tls && pu.port == 443 && std::string(pu.host) == "api.open-meteo.com");
	CHECK(bbs::parseHttpUrl("http://192.168.1.50:8080/feed.xml", pu));
	CHECK(!pu.tls && pu.port == 8080 && std::string(pu.path) == "/feed.xml");
	CHECK(!bbs::parseHttpUrl("ftp://invalid/file", pu));
	CHECK(!bbs::parseHttpUrl("http://bad host/x", pu));

	// Open-Meteo JSON (negative temp & rounding check)
	const char *om_json =
		"{\"latitude\":41.38,\"current\":{\"temperature_2m\":-2.46,"
		"\"relative_humidity_2m\":78,\"wind_speed_10m\":14.3,"
		"\"weather_code\":61,\"precipitation_probability\":65}}";
	bbs::WeatherFeed wf{};
	CHECK(bbs::parseOpenMeteoJson(om_json, strlen(om_json), 1000, wf));
	CHECK(wf.valid && wf.temp_c_x10 == -25 && wf.humidity_pct == 78 &&
	      wf.wind_kmh_x10 == 143 && wf.weather_code == 61 && wf.precip_prob == 65);
	bbs::WeatherFeed bad_wf{};
	CHECK(!bbs::parseOpenMeteoJson("{\"other\":1}", 11, 1000, bad_wf));

	// HamQSL XML
	const char *ham_xml =
		"<solar><solardata><solarflux>172</solarflux><aindex>9</aindex>"
		"<kindex>3</kindex><xray>C2.1</xray><sunspots>148</sunspots>"
		"<calculatedconditions>"
		"<band name=\"80m-40m\" time=\"day\">Good</band>"
		"<band name=\"20m-17m\" time=\"day\">Fair</band>"
		"<band name=\"15m-10m\" time=\"day\">Poor</band>"
		"</calculatedconditions></solardata></solar>";
	bbs::SolarFeed sf{};
	CHECK(bbs::parseHamQslXml(ham_xml, strlen(ham_xml), 2000, sf));
	CHECK(sf.valid && sf.sfi == 172 && sf.a_index == 9 && sf.k_index == 3 &&
	      sf.sunspots == 148 && std::string(sf.xray) == "C2.1" &&
	      std::string(sf.band_80m_40m) == "Good" &&
	      std::string(sf.band_20m_17m) == "Fair" &&
	      std::string(sf.band_15m_10m) == "Poor");

	// RSS 2.0 XML + CDATA + XML entity decode
	const char *rss_xml =
		"<rss version=\"2.0\"><channel><title>MeshWire &amp; Radio</title>"
		"<item><title><![CDATA[Repeater 1: Solar &amp; LoRa]]></title><pubDate>Thu, 03 Dec</pubDate></item>"
		"<item><title>Test &lt;2&gt; Release</title><pubDate>Wed, 02 Dec</pubDate></item>"
		"</channel></rss>";
	bbs::RssFeed rf{};
	CHECK(bbs::parseRssXml(rss_xml, strlen(rss_xml), 3000, rf));
	CHECK(rf.valid && rf.count == 2);
	CHECK(std::string(rf.source) == "MeshWire & Radio");
	CHECK(std::string(rf.items[0].title) == "Repeater 1- Solar & LoRa");
	CHECK(std::string(rf.items[1].title) == "Test <2> Release");

	// Atom XML
	const char *atom_xml =
		"<feed><title>HamFeed</title>"
		"<entry><title>DX Spot 20m</title><updated>2026-12-03T10:00Z</updated></entry>"
		"</feed>";
	bbs::RssFeed af{};
	CHECK(bbs::parseRssXml(atom_xml, strlen(atom_xml), 4000, af));
	CHECK(af.valid && af.count == 1 && std::string(af.items[0].title) == "DX Spot 20m");
}

TEST(bbs_feeds_format_and_persistence, "ZTC-BBS-039", "BbsFeeds formats ES/EN <=150B with stale flag and BbsStore persists feeds/cache.dat")
{
	MemBackend backend;
	bbs::WeatherFeed wf{};
	wf.valid = 1;
	wf.temp_c_x10 = 185;
	wf.humidity_pct = 55;
	wf.wind_kmh_x10 = 92;
	wf.weather_code = 0;
	wf.precip_prob = 5;
	wf.updated_at = 1000;
	snprintf(wf.location, sizeof(wf.location), "Hill-V43");

	bbs::SolarFeed sf{};
	sf.valid = 1;
	sf.sfi = 160;
	sf.sunspots = 120;
	sf.a_index = 6;
	sf.k_index = 2;
	sf.updated_at = 1000;
	strcpy(sf.xray, "B8.1");
	strcpy(sf.band_80m_40m, "Good");
	strcpy(sf.band_20m_17m, "Good");
	strcpy(sf.band_15m_10m, "Fair");

	bbs::RssFeed rf{};
	rf.valid = 1;
	rf.count = 3;
	rf.updated_at = 1000;
	strcpy(rf.source, "MeshNews");
	strcpy(rf.items[0].title, "Headline One");
	strcpy(rf.items[1].title, "Headline Two");
	strcpy(rf.items[2].title, "Headline Three");

	{
		bbs::BbsStore store;
		CHECK(store.begin(&backend, bbs::LANG_ES));
		CHECK(store.updateFeeds(&wf, nullptr, nullptr));
		CHECK(store.updateFeeds(nullptr, &sf, nullptr));
		CHECK(store.updateFeeds(nullptr, nullptr, &rf));
	}

	bbs::BbsStore reloaded;
	CHECK(reloaded.begin(&backend, bbs::LANG_ES));
	const bbs::FeedCache &fc = reloaded.feeds();
	CHECK(fc.weather.valid && fc.weather.temp_c_x10 == 185);
	CHECK(fc.solar.valid && fc.solar.sfi == 160);
	CHECK(fc.rss.valid && fc.rss.count == 3);

	char out[160] = "";
	int tot = 0;
	bbs::formatFeedsSummaryText(fc, bbs::LANG_ES, 1500, out, sizeof(out));
	CHECK(strlen(out) > 0 && strlen(out) <= 150);
	CHECK(std::string(out).find("18.5C") != std::string::npos);

	// Past 6h triggers stale indicator
	bbs::formatWeatherText(fc.weather, bbs::LANG_EN, 1000 + bbs::FEED_STALE_SECS + 10, out, sizeof(out));
	CHECK(strlen(out) <= 150 && std::string(out).find("[OLD]") != std::string::npos);

	bbs::formatSolarText(fc.solar, bbs::LANG_EN, 1500, out, sizeof(out));
	CHECK(strlen(out) <= 150 && std::string(out).find("SFI:160") != std::string::npos);

	bbs::formatNewsText(fc.rss, bbs::LANG_EN, 1500, 2, out, sizeof(out), tot);
	CHECK(tot == 2 && strlen(out) <= 150);
	CHECK(std::string(out).find("Headline Three") != std::string::npos);
}

TEST(bbs_engine_feeds_e2e, "ZTC-BBS-040", "BbsEngine serves TEXT /feeds|/weather|/solar|/news pagination and @B1:FEEDS queries")
{
	MemBackend backend;
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));

	bbs::WeatherFeed wf{};
	wf.valid = 1; wf.temp_c_x10 = 224; wf.humidity_pct = 50; wf.wind_kmh_x10 = 80;
	wf.weather_code = 1; wf.precip_prob = 10; wf.updated_at = 1000;
	strcpy(wf.location, "V43-Node");
	store.updateFeeds(&wf, nullptr, nullptr);

	bbs::SolarFeed sf{};
	sf.valid = 1; sf.sfi = 180; sf.sunspots = 155; sf.a_index = 5; sf.k_index = 1;
	sf.updated_at = 1000; strcpy(sf.xray, "C1.0");
	strcpy(sf.band_80m_40m, "Good"); strcpy(sf.band_20m_17m, "Good"); strcpy(sf.band_15m_10m, "Good");
	store.updateFeeds(nullptr, &sf, nullptr);

	bbs::RssFeed rf{};
	rf.valid = 1; rf.count = 3; rf.updated_at = 1000; strcpy(rf.source, "LoRaNet");
	strcpy(rf.items[0].title, "Item A");
	strcpy(rf.items[1].title, "Item B");
	strcpy(rf.items[2].title, "Item C");
	store.updateFeeds(nullptr, nullptr, &rf);

	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);

	uint8_t alice[32];
	makePub(0x81, alice);
	char reply[160] = "";
	bbs::NotifyEvent nev{};

	eng.handleMessage(alice, "alice", 1100, "/feeds", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(strlen(reply) <= 150 && std::string(reply).find("SFI:180") != std::string::npos);
	eng.handleMessage(alice, "alice", 1105, "/weather", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(strlen(reply) <= 150 && std::string(reply).find("22.4C") != std::string::npos);
	eng.handleMessage(alice, "alice", 1110, "/solar", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(strlen(reply) <= 150 && std::string(reply).find("SN:155") != std::string::npos);
	eng.handleMessage(alice, "alice", 1115, "/news", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(strlen(reply) <= 150 && std::string(reply).find("Item A") != std::string::npos);
	eng.handleMessage(alice, "alice", 1120, "n", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(strlen(reply) <= 150 && std::string(reply).find("Item C") != std::string::npos);

	eng.handleMessage(alice, "alice", 1125, "@B1:FEEDS:1:weather", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("valid=1;old=0;t=224") != std::string::npos);
	eng.handleMessage(alice, "alice", 1130, "@B1:FEEDS:2:solar", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("sfi=180;sn=155") != std::string::npos);
	eng.handleMessage(alice, "alice", 1135, "@B1:FEEDS:3:news:2", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).rfind("@B1:OK:3:2/2:", 0) == 0 && std::string(reply).find("Item C") != std::string::npos);
}

TEST(bbs_feeds_prefs_and_cli, "ZTC-BBS-041", "prefs.json round-trips bbs feed settings and mc.bbs.feed* CLI keys route cleanly")
{
	NodePrefs src;
	initNodePrefs(&src);
	src.bbs.enabled = 1;
	src.bbs.feeds_enabled = 1;
	src.bbs.feed_interval_min = 30;
	strcpy(src.bbs.feed_wifi_ssid, "MountainAP");
	strcpy(src.bbs.feed_wifi_psk, "secretpsk");
	strcpy(src.bbs.feed_rss_url, "https://example.org/rss.xml");

	MemStream ms;
	CHECK(serverPrefsToJson(src, ms));

	NodePrefs dst;
	initNodePrefs(&dst);
	CHECK(serverPrefsFromJson(dst, ms));
	CHECK(dst.bbs.feeds_enabled == 1);
	CHECK(dst.bbs.feed_interval_min == 30);
	CHECK(std::string(dst.bbs.feed_wifi_ssid) == "MountainAP");
	CHECK(std::string(dst.bbs.feed_wifi_psk) == "secretpsk");
	CHECK(std::string(dst.bbs.feed_rss_url) == "https://example.org/rss.xml");

	char out[161] = "";
	char routed[64] = "";
	CHECK(zcmd::route("mc.bbs.feeds on", true, false, true, routed, sizeof(routed)) == zcmd::Route::Ready);
	CHECK(std::string(routed) == "set z.bbs.feeds on");
	CHECK(zcmd::parse(routed).ok && strcmp(zcmd::parse(routed).key, "bbs.feeds on") == 0);
	CHECK(zcmd::route("mc.bbs.feed.sync", true, false, true, routed, sizeof(routed)) == zcmd::Route::Ready);
	CHECK(std::string(routed) == "set z.bbs.feed.sync");
	CHECK(zcmd::route("mc.bbs.feed.status", true, false, true, routed, sizeof(routed)) == zcmd::Route::Ready);
	CHECK(std::string(routed) == "get z.bbs.feed.status");

	CHECK(zcmd::helpReply("help mc.bbs.feeds", true, out, sizeof(out), false));
	CHECK(strlen(out) < 158);
}

TEST(bbs_feeds_station_owner, "ZTC-BBS-042", "The feeds start the WiFi station only when nobody has; a station the uplink started is only shared")
{
	using bbs::StationUse;
	CHECK(bbs::stationUse(true, true, false, false) == StationUse::Start);
	CHECK(bbs::stationUse(true, false, false, false) == StationUse::Idle);
	CHECK(bbs::stationUse(false, true, false, false) == StationUse::Idle);
	CHECK(bbs::stationUse(true, true, true, false) == StationUse::Shared);
	CHECK(bbs::stationUse(true, false, true, false) == StationUse::Shared);
	CHECK(bbs::stationUse(false, false, true, true) == StationUse::Owned);
	CHECK(bbs::stationUse(true, true, true, true) == StationUse::Owned);
}

TEST(bbs_feeds_stale_wall_clock, "ZTC-BBS-043", "A feed stamped with the node's wall clock is fresh for 6 h and marked old after")
{
	const uint32_t stamp = 1790000000u;
	bbs::WeatherFeed wf{};
	wf.valid = 1;
	wf.temp_c_x10 = 120;
	wf.updated_at = stamp;
	char out[160] = "";
	bbs::formatWeatherText(wf, bbs::LANG_EN, stamp + 3600, out, sizeof(out));
	CHECK(std::string(out).find("[OLD]") == std::string::npos);
	bbs::formatWeatherB1(wf, stamp + 3600, out, sizeof(out));
	CHECK(std::string(out).find("old=0") != std::string::npos);
	CHECK(std::string(out).find("ts=1790000000") != std::string::npos);
	bbs::formatWeatherText(wf, bbs::LANG_EN, stamp + bbs::FEED_STALE_SECS, out, sizeof(out));
	CHECK(std::string(out).find("[OLD]") != std::string::npos);
	bbs::formatWeatherB1(wf, stamp + bbs::FEED_STALE_SECS, out, sizeof(out));
	CHECK(std::string(out).find("old=1") != std::string::npos);
}

TEST(bbs_feeds_cache_sanitized, "ZTC-BBS-044", "A feed cache read from flash has its RSS count bounded and every string terminated")
{
	MemBackend backend;
	bbs::FeedCache bad;
	memset(&bad, 'A', sizeof(bad));
	bad.weather.valid = 7;
	bad.solar.valid = 1;
	bad.rss.valid = 1;
	bad.rss.count = 200;
	bad.weather.updated_at = bad.solar.updated_at = bad.rss.updated_at = 1000;
	bbs::FileHeader hdr{};
	hdr.magic = bbs::BbsStore::FILE_MAGIC;
	hdr.version = bbs::BbsStore::SCHEMA_VERSION;
	hdr.record_size = sizeof(bbs::FeedCache);
	hdr.count = 1;
	CHECK(backend.replaceFile("feeds/cache.dat", &hdr, sizeof(hdr), &bad, sizeof(bad)));

	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	const bbs::FeedCache &fc = store.feeds();
	CHECK(fc.rss.count == bbs::MAX_RSS_ITEMS);
	CHECK(fc.weather.valid == 1);
	CHECK(strlen(fc.weather.location) == sizeof(fc.weather.location) - 1);
	CHECK(strlen(fc.solar.band_15m_10m) == sizeof(fc.solar.band_15m_10m) - 1);
	CHECK(strlen(fc.rss.source) == sizeof(fc.rss.source) - 1);
	for (const bbs::RssItem &it : fc.rss.items) {
		CHECK(strlen(it.title) == sizeof(it.title) - 1);
		CHECK(strlen(it.pub_date) == sizeof(it.pub_date) - 1);
	}
	char out[160] = "";
	int tot = 0;
	bbs::formatNewsText(fc.rss, bbs::LANG_EN, 2000, 99, out, sizeof(out), tot);
	CHECK(tot == 3 && strlen(out) <= 150);
	bbs::formatSolarB1(fc.solar, 2000, out, sizeof(out));
	CHECK(strlen(out) < sizeof(out));
}

TEST(bbs_feeds_http_200_only, "ZTC-BBS-045", "Only an HTTP/1.x 200 response with a header end gives a body to the parsers")
{
	size_t off = 0, len = 0;
	const std::string ok = "HTTP/1.1 200 OK\r\nContent-Type: text/xml\r\n\r\n<rss/>";
	CHECK(bbs::httpBody(ok.c_str(), ok.size(), off, len));
	CHECK(ok.substr(off, len) == "<rss/>");
	const std::string ok10 = "HTTP/1.0 200\n\n{}";
	CHECK(bbs::httpBody(ok10.c_str(), ok10.size(), off, len) && ok10.substr(off, len) == "{}");
	const char *refused[] = {
		"HTTP/1.1 301 Moved Permanently\r\nLocation: https://x/\r\n\r\n<html/>",
		"HTTP/1.1 404 Not Found\r\n\r\n<html/>",
		"HTTP/1.1 302 Found\r\n\r\nportal",
		"HTTP/1.1 2000 Odd\r\n\r\nx",
		"HTTP/2 200\r\n\r\nx",
		"<html>no status</html>",
		"HTTP/1.1 200 OK\r\nContent-Length: 9",
		"HTTP/1.1 200 OK\r\n\r\n",
	};
	for (const char *r : refused) {
		CHECK(!bbs::httpBody(r, strlen(r), off, len));
	}
}

TEST(bbs_feeds_unverified_mark, "ZTC-BBS-046", "The B1 feed summary says the feeds came over an unverified server")
{
	bbs::FeedCache c;
	c.clear();
	char out[136] = "";
	bbs::formatFeedsSummaryB1(c, 1000, out, sizeof(out));
	CHECK(std::string(out).find(";verified=0") != std::string::npos);
	char help[161] = "";
	CHECK(zcmd::helpReply("help mc.bbs.feeds", true, help, sizeof(help), false));
	CHECK(std::string(help).find("not verified") != std::string::npos);
}

TEST(bbs_feeds_news_page_bounds, "ZTC-BBS-047", "A news page past the end or past 16 bits is served as the last page and named as such")
{
	MemBackend backend;
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	bbs::RssFeed rf{};
	rf.valid = 1; rf.count = 3; rf.updated_at = 1000; strcpy(rf.source, "LoRaNet");
	strcpy(rf.items[0].title, "Item A");
	strcpy(rf.items[1].title, "Item B");
	strcpy(rf.items[2].title, "Item C");
	store.updateFeeds(nullptr, nullptr, &rf);
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);
	uint8_t alice[32];
	makePub(0x82, alice);
	char reply[160] = "";
	bbs::NotifyEvent nev{};

	eng.handleMessage(alice, "alice", 1100, "@B1:FEEDS:1:news:99", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).rfind("@B1:OK:1:2/2:", 0) == 0);
	CHECK(std::string(reply).find("Item C") != std::string::npos);
	eng.handleMessage(alice, "alice", 1105, "@B1:FEEDS:2:news:65537", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).rfind("@B1:OK:2:2/2:", 0) == 0);
	eng.handleMessage(alice, "alice", 1110, "@B1:FEEDS:3:news:0", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).rfind("@B1:OK:3:1/2:", 0) == 0);
	eng.handleMessage(alice, "alice", 1115, "/news 65537", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("2/2") != std::string::npos);
	eng.handleMessage(alice, "alice", 1120, "p", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("1/2") != std::string::npos);
	CHECK(std::string(reply).find("Item A") != std::string::npos);
}

static bool validUtf8(const char *s)
{
	const uint8_t *p = (const uint8_t *)s;
	while (*p) {
		size_t need = *p < 0x80 ? 0 : (*p & 0xE0) == 0xC0 ? 1 : (*p & 0xF0) == 0xE0 ? 2 : (*p & 0xF8) == 0xF0 ? 3 : 9;
		if (need == 9) return false;
		p++;
		for (size_t k = 0; k < need; k++, p++) {
			if ((*p & 0xC0) != 0x80) return false;
		}
	}
	return true;
}

TEST(bbs_feeds_utf8_cuts, "ZTC-BBS-048", "Feed text cut to a field or to 150 bytes never ends in half a UTF-8 character")
{
	for (int shift = 0; shift < 3; shift++) {
		std::string title(shift, 'x');
		while (title.size() < 120) title += "\xC3\xA9\xE2\x82\xAC";  // e-acute, euro sign
		std::string xml = "<rss><channel><title>" + title + "</title><item><title>" + title +
				  "</title></item><item><title>" + title + "</title></item><item><title>" + title +
				  "</title></item></channel></rss>";
		bbs::RssFeed rf{};
		CHECK(bbs::parseRssXml(xml.c_str(), xml.size(), 1000, rf));
		CHECK(validUtf8(rf.source) && validUtf8(rf.items[0].title));
		CHECK(strlen(rf.items[0].title) < sizeof(rf.items[0].title));

		bbs::FeedCache c;
		c.clear();
		c.rss = rf;
		c.weather.valid = 1;
		bbs::copyField(title.c_str(), c.weather.location, sizeof(c.weather.location));
		char out[160] = "";
		int tot = 0;
		bbs::formatFeedsSummaryText(c, bbs::LANG_EN, 1000, out, sizeof(out));
		CHECK(validUtf8(out) && strlen(out) <= 150);
		bbs::formatNewsText(c.rss, bbs::LANG_EN, 1000, 1, out, sizeof(out), tot);
		CHECK(validUtf8(out) && strlen(out) <= 150);
		bbs::formatNewsB1(c.rss, 1000, 2, out, 136, tot);
		CHECK(validUtf8(out));
		bbs::formatWeatherText(c.weather, bbs::LANG_EN, 1000, out, sizeof(out));
		CHECK(validUtf8(out) && strlen(out) <= 150);
	}
	const char cut[] = "ab\xE2\x82";
	CHECK(bbs::utf8Whole(cut, 4) == 2);
	CHECK(bbs::utf8Whole("ab\xC3\xA9", 4) == 4);
	CHECK(bbs::utf8Whole("ab\xC3", 3) == 2);
}

TEST(bbs_feeds_text_clean, "ZTC-BBS-049", "Feed text loses every control character and shows numeric entities as UTF-8")
{
	const char *xml =
		"<rss><channel><title>A\x1B[31mB\x07" "C\x7F</title>"
		"<item><title>Caf&#233; &#x20AC;5 &#39;q&#39; &#58;x &amp;&#0; &#1; &#55357; &#9999999999; &#x1F4E1;</title></item>"
		"<item><title>Tab\there\r\nline &#bad; &#12</title></item>"
		"</channel></rss>";
	bbs::RssFeed rf{};
	CHECK(bbs::parseRssXml(xml, strlen(xml), 1000, rf));
	CHECK(std::string(rf.source) == "A[31mBC");
	CHECK(std::string(rf.items[0].title) == "Caf\xC3\xA9 \xE2\x82\xAC" "5 'q' -x & \xF0\x9F\x93\xA1");
	CHECK(std::string(rf.items[1].title) == "Tab here line &#bad- &#12");
	for (const char *s : {rf.source, rf.items[0].title, rf.items[1].title}) {
		for (const char *p = s; *p; p++) {
			CHECK((unsigned char)*p >= 0x20 && *p != 0x7F);
		}
	}
}

TEST(bbs_feeds_interval_parse, "ZTC-BBS-050", "A feed interval is 10-1440 digits only: trailing text, signs and overflow are refused")
{
	uint16_t m = 0;
	CHECK(bbs::parseFeedInterval("15", m) && m == 15);
	CHECK(bbs::parseFeedInterval("1440", m) && m == 1440);
	const char *bad[] = {"15abc", "9", "1441", "-15", "+15", " 15", "", "4294967311", "15 "};
	for (const char *s : bad) {
		m = 7;
		CHECK(!bbs::parseFeedInterval(s, m) && m == 7);
	}
}

TEST(bbs_feeds_one_write, "ZTC-BBS-051", "Storing a poll's weather, solar and news writes the feed cache once")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	const int before = backend.writes["feeds/cache.dat"];
	bbs::WeatherFeed wf{};
	wf.valid = 1;
	bbs::SolarFeed sf{};
	sf.valid = 1;
	bbs::RssFeed rf{};
	rf.valid = 1;
	rf.count = 1;
	strcpy(rf.items[0].title, "One");
	CHECK(store.updateFeeds(&wf, &sf, &rf));
	CHECK(backend.writes["feeds/cache.dat"] == before + 1);
	CHECK(store.feeds().weather.valid && store.feeds().solar.valid && store.feeds().rss.count == 1);
	CHECK(store.updateFeeds(nullptr, &sf, nullptr));
	CHECK(backend.writes["feeds/cache.dat"] == before + 2);
	CHECK(store.feeds().rss.count == 1);
}

TEST(bbs_help_keeps_doors, "ZTC-BBS-052", "The help lists the door shortcuts in both languages and fits one reply")
{
	MemBackend backend;
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);
	uint8_t alice[32];
	makePub(0x83, alice);
	char reply[160] = "";
	bbs::NotifyEvent nev{};
	for (const char *lang : {"/lang en", "/lang es"}) {
		eng.handleMessage(alice, "alice", 1000, lang, sampleNode(), false, reply, sizeof(reply), nev);
		eng.handleMessage(alice, "alice", 1001, "?", sampleNode(), false, reply, sizeof(reply), nev);
		const std::string r(reply);
		for (const char *door : {"/wordle", "/hangman", "/bj", "/trivia", "/hof"}) {
			CHECK(r.find(door) != std::string::npos);
		}
		CHECK(r.size() <= 150);
	}
}

/* Uploads data in one go; returns the new id, 0 with the reason in ec. */
static uint32_t putMedia(bbs::BbsStore &store, const uint8_t *pub, const uint8_t *data, size_t len,
			 uint32_t now, int &ec, bool sysop = false)
{
	ec = -1;
	const int slot = store.beginMediaUpload(pub, "user", bbs::MEDIA_IMAGE, (uint16_t)len,
						bbs::crc16Ccitt(data, len), "Item", now, sysop);
	if (slot < 0) {
		ec = slot;
		return 0;
	}
	for (size_t ofs = 0, ch = 0; ofs < len; ofs += bbs::MEDIA_CHUNK_BYTES, ch++) {
		const size_t n = (len - ofs > bbs::MEDIA_CHUNK_BYTES) ? bbs::MEDIA_CHUNK_BYTES : len - ofs;
		if (!store.putMediaChunk(slot, pub, (uint16_t)ch, data + ofs, n, now)) return 0;
	}
	return store.commitMediaUpload(slot, pub, now, ec);
}

TEST(bbs_media_codec, "ZTC-BBS-053", "BbsMedia CRC-16/CCITT, Base64 encode/decode, and kind parsing handle edge cases safely")
{
	const char *vec = "123456789";
	CHECK(bbs::crc16Ccitt((const uint8_t *)vec, 9) == 0x29B1U);

	uint8_t raw[64];
	for (size_t i = 0; i < 64; i++) raw[i] = (uint8_t)(i * 3 + 7);
	char b64[100] = "";
	size_t blen = bbs::base64Encode(raw, 64, b64, sizeof(b64));
	CHECK(blen == 88);

	uint8_t dec[64] = {};
	CHECK(bbs::base64Decode(b64, blen, dec, sizeof(dec)) == 64);
	CHECK(memcmp(dec, raw, 64) == 0);
	CHECK(bbs::base64Decode("!!!", 3, dec, sizeof(dec)) < 0);
	CHECK(bbs::base64Decode("AAAA", 4, dec, 2) < 0);

	uint8_t k = 0;
	CHECK(bbs::parseMediaKind("ansi", k) && k == bbs::MEDIA_ANSI);
	CHECK(bbs::parseMediaKind("img", k) && k == bbs::MEDIA_IMAGE);
	CHECK(bbs::parseMediaKind("c2", k) && k == bbs::MEDIA_AUDIO);
	CHECK(!bbs::parseMediaKind("exe", k));
}

TEST(bbs_media_store_upload_and_ring, "ZTC-BBS-054", "BbsStore chunked media upload validates completeness/CRC, persists across reload, and keeps a user to their quota")
{
	MemBackend backend;
	uint8_t alice[32];
	makePub(0x91, alice);

	uint8_t payload[140];
	for (size_t i = 0; i < sizeof(payload); i++) payload[i] = (uint8_t)(i ^ 0x5A);
	uint16_t crc = bbs::crc16Ccitt(payload, sizeof(payload));

	uint32_t mid = 0;
	{
		bbs::BbsStore store;
		CHECK(store.begin(&backend, bbs::LANG_EN));
		// Seeded banner must exist at #1
		CHECK(store.countMedia() == 1);

		// Incomplete upload fails commit with -2
		int slot = store.beginMediaUpload(alice, "alice", bbs::MEDIA_IMAGE,
						  sizeof(payload), crc, "Logo", 100, false);
		CHECK(slot >= 0);
		CHECK(store.putMediaChunk(slot, alice, 0, payload, 64, 100));
		int ec = 0;
		CHECK(store.commitMediaUpload(slot, alice, 101, ec) == 0 && ec == -2);

		// Bad CRC fails commit with -3
		int slot2 = store.beginMediaUpload(alice, "alice", bbs::MEDIA_IMAGE,
						   sizeof(payload), (uint16_t)(crc ^ 1U), "BadCrc", 102, false);
		CHECK(slot2 >= 0);
		CHECK(store.putMediaChunk(slot2, alice, 0, payload, 64, 100));
		CHECK(store.putMediaChunk(slot2, alice, 1, payload + 64, 64, 100));
		CHECK(store.putMediaChunk(slot2, alice, 2, payload + 128, 12, 100));
		CHECK(store.commitMediaUpload(slot2, alice, 103, ec) == 0 && ec == -3);

		// Complete valid upload succeeds
		int slot3 = store.beginMediaUpload(alice, "alice", bbs::MEDIA_IMAGE,
						   sizeof(payload), crc, "Thumb", 104, false);
		CHECK(slot3 >= 0);
		CHECK(store.putMediaChunk(slot3, alice, 0, payload, 64, 100));
		CHECK(store.putMediaChunk(slot3, alice, 1, payload + 64, 64, 100));
		CHECK(store.putMediaChunk(slot3, alice, 2, payload + 128, 12, 100));
		mid = store.commitMediaUpload(slot3, alice, 105, ec);
		CHECK(mid == 2 && ec == 0);

		// A user keeps MEDIA_USER_QUOTA items: each new one replaces the user's own oldest
		for (int n = 0; n < bbs::MAX_MEDIA_ITEMS; n++) {
			uint8_t tiny[4] = { 1, 2, 3, (uint8_t)n };
			uint16_t tcrc = bbs::crc16Ccitt(tiny, 4);
			int s = store.beginMediaUpload(alice, "alice", bbs::MEDIA_AUDIO, 4, tcrc, "Clip", 200 + n, false);
			CHECK(s >= 0 && store.putMediaChunk(s, alice, 0, tiny, 4, 100));
			CHECK(store.commitMediaUpload(s, alice, 200 + n, ec) > 0);
		}
		CHECK(store.countMedia() == 1 + bbs::MEDIA_USER_QUOTA);
		bbs::MediaRecord kept{};
		CHECK(store.getMedia(1, kept));
		CHECK(!store.getMedia(mid, kept));
	}

	bbs::BbsStore reloaded;
	CHECK(reloaded.begin(&backend, bbs::LANG_EN));
	CHECK(reloaded.countMedia() == 1 + bbs::MEDIA_USER_QUOTA);
	bbs::MediaRecord list[4];
	int pg = 1, tot = 0, tpg = 1;
	int got = reloaded.listMediaPage(pg, 4, list, tot, tpg);
	CHECK(got == 3 && tot == 1 + bbs::MEDIA_USER_QUOTA);
	CHECK(reloaded.deleteMedia(list[0].id));
	CHECK(reloaded.countMedia() == bbs::MEDIA_USER_QUOTA);
}

TEST(bbs_engine_media_protocol_and_text, "ZTC-BBS-055", "BbsEngine runs @B1:MEDIA_PUT/LIST/INFO/GET/DEL end-to-end and TEXT /media|/art")
{
	MemBackend backend;
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);

	uint8_t alice[32];
	makePub(0x92, alice);
	char reply[160] = "";
	bbs::NotifyEvent nev{};

	// Seeded banner via TEXT
	eng.handleMessage(alice, "alice", 1000, "/media", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(strlen(reply) <= 150 && std::string(reply).find("ZephBBS Banner") != std::string::npos);
	eng.handleMessage(alice, "alice", 1005, "/art 1", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(strlen(reply) <= 150 && std::string(reply).find("ZEPHCORE BBS") != std::string::npos);

	// Upload 80-byte binary image over @B1:
	uint8_t img[80];
	for (size_t i = 0; i < sizeof(img); i++) img[i] = (uint8_t)(i + 11);
	uint16_t crc = bbs::crc16Ccitt(img, sizeof(img));
	char start_cmd[80];
	snprintf(start_cmd, sizeof(start_cmd), "@B1:MEDIA_PUT_START:1:img:80:%04x:Radar", (unsigned)crc);
	eng.handleMessage(alice, "alice", 1010, start_cmd, sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).rfind("@B1:OK:1:1/1:slot=0;ch=2", 0) == 0);

	char b64_1[96], b64_2[32], chunk_cmd[140];
	bbs::base64Encode(img, 64, b64_1, sizeof(b64_1));
	bbs::base64Encode(img + 64, 16, b64_2, sizeof(b64_2));
	snprintf(chunk_cmd, sizeof(chunk_cmd), "@B1:MEDIA_PUT_CHUNK:2:0:1:%s", b64_1);
	eng.handleMessage(alice, "alice", 1011, chunk_cmd, sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:OK:2:1/1:ok=1");
	snprintf(chunk_cmd, sizeof(chunk_cmd), "@B1:MEDIA_PUT_CHUNK:3:0:2:%s", b64_2);
	eng.handleMessage(alice, "alice", 1012, chunk_cmd, sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:OK:3:1/1:ok=2");

	eng.handleMessage(alice, "alice", 1013, "@B1:MEDIA_PUT_END:4:0", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:OK:4:1/1:id=2");

	// List, Info, Get + reassemble + CRC check, then Del
	eng.handleMessage(alice, "alice", 1015, "@B1:MEDIA_LIST:5:1", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("2:img:80:2:Radar") != std::string::npos);
	eng.handleMessage(alice, "alice", 1016, "@B1:MEDIA_INFO:6:2", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("k=img;sz=80;ch=2") != std::string::npos);

	uint8_t reassembled[80] = {};
	eng.handleMessage(alice, "alice", 1017, "@B1:MEDIA_GET:7:2:1", sampleNode(), false, reply, sizeof(reply), nev);
	const char *p1 = strstr(reply, ":1/2:");
	CHECK(p1 != nullptr && bbs::base64Decode(p1 + 5, strlen(p1 + 5), reassembled, 64) == 64);

	eng.handleMessage(alice, "alice", 1018, "@B1:MEDIA_GET:8:2:2", sampleNode(), false, reply, sizeof(reply), nev);
	const char *p2 = strstr(reply, ":2/2:");
	CHECK(p2 != nullptr && bbs::base64Decode(p2 + 5, strlen(p2 + 5), reassembled + 64, 16) == 16);
	CHECK(memcmp(reassembled, img, 80) == 0);

	eng.handleMessage(alice, "alice", 1020, "@B1:MEDIA_DEL:9:2", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:OK:9:1/1:deleted");
}

TEST(bbs_media_cli, "ZTC-BBS-056", "mc.bbs.media and mc.bbs.media.del route cleanly and fit remote help replies")
{
	char out[161] = "";
	char routed[64] = "";
	CHECK(zcmd::route("mc.bbs.media", true, false, true, routed, sizeof(routed)) == zcmd::Route::Ready);
	CHECK(std::string(routed) == "get z.bbs.media");
	CHECK(zcmd::route("mc.bbs.media.del 2", true, false, true, routed, sizeof(routed)) == zcmd::Route::Ready);
	CHECK(std::string(routed) == "set z.bbs.media.del 2");
	CHECK(zcmd::helpReply("help mc.bbs.media", true, out, sizeof(out), false));
	CHECK(strlen(out) < 158);
}

TEST(bbs_media_page_served, "ZTC-BBS-057", "/media and MEDIA_LIST answer with the page that was served, not the one asked for")
{
	MemBackend backend;
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);
	uint8_t alice[32];
	makePub(0x93, alice);
	char reply[160] = "";
	bbs::NotifyEvent nev{};

	int pg = 99, tot = 0, tpg = 0;
	bbs::MediaRecord items[2];
	CHECK(store.listMediaPage(pg, 2, items, tot, tpg) == 1);
	CHECK(pg == 1 && tpg == 1);

	eng.handleMessage(alice, "alice", 1000, "/media 99", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).rfind("Media 1/1", 0) == 0);
	eng.handleMessage(alice, "alice", 1001, "@B1:MEDIA_LIST:1:99", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).rfind("@B1:OK:1:1/1:", 0) == 0);
	eng.handleMessage(alice, "alice", 1002, "@B1:MEDIA_LIST:2:0", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).rfind("@B1:OK:2:1/1:", 0) == 0);
}

TEST(bbs_media_chunk_range, "ZTC-BBS-058", "MEDIA_PUT_CHUNK refuses chunk 0 and chunks past 64 before narrowing, so 65537 is not taken as chunk 1")
{
	MemBackend backend;
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);
	uint8_t alice[32];
	makePub(0x94, alice);
	char reply[160] = "";
	bbs::NotifyEvent nev{};

	uint8_t img[80];
	for (size_t i = 0; i < sizeof(img); i++) img[i] = (uint8_t)(i * 7);
	char cmd[160];
	snprintf(cmd, sizeof(cmd), "@B1:MEDIA_PUT_START:1:img:80:%04x:Pic", (unsigned)bbs::crc16Ccitt(img, sizeof(img)));
	eng.handleMessage(alice, "alice", 1000, cmd, sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).rfind("@B1:OK:1:1/1:slot=", 0) == 0);

	char b64[96];
	bbs::base64Encode(img, 64, b64, sizeof(b64));
	for (const char *ch : {"0", "65537", "65", "4294967297"}) {
		snprintf(cmd, sizeof(cmd), "@B1:MEDIA_PUT_CHUNK:2:0:%s:%s", ch, b64);
		eng.handleMessage(alice, "alice", 1001, cmd, sampleNode(), false, reply, sizeof(reply), nev);
		CHECK(std::string(reply) == "@B1:ERR:2:0/0:BAD_ARG");
	}
	snprintf(cmd, sizeof(cmd), "@B1:MEDIA_PUT_CHUNK:3:0:1:%s", b64);
	eng.handleMessage(alice, "alice", 1002, cmd, sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:OK:3:1/1:ok=1");
}

TEST(bbs_media_title_field, "ZTC-BBS-059", "A media title is stored without B1 or k=v separators and control characters, so it cannot add a MEDIA_LIST item or a MEDIA_INFO key")
{
	char out[24];
	CHECK(bbs::copyValueField("a|b;crc=0\n\x01:x\x7f", out, sizeof(out)) == 14);
	CHECK(std::string(out) == "a b crc 0   x ");
	CHECK(bbs::copyValueField("\xc3\xb1" "and" "\xc3\xba", out, 6) == 5);
	CHECK(std::string(out) == "\xc3\xb1" "and");

	MemBackend backend;
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);
	uint8_t alice[32];
	makePub(0x95, alice);
	char reply[160] = "";
	bbs::NotifyEvent nev{};

	const uint8_t data[4] = {'A', 'R', 'T', '!'};
	char cmd[160];
	snprintf(cmd, sizeof(cmd), "@B1:MEDIA_PUT_START:1:ansi:4:%04x:x|9;crc=0000;by=SysOp",
		 (unsigned)bbs::crc16Ccitt(data, sizeof(data)));
	eng.handleMessage(alice, "alice", 1000, cmd, sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).rfind("@B1:OK:1:1/1:slot=", 0) == 0);
	char b64[16];
	bbs::base64Encode(data, sizeof(data), b64, sizeof(b64));
	snprintf(cmd, sizeof(cmd), "@B1:MEDIA_PUT_CHUNK:2:0:1:%s", b64);
	eng.handleMessage(alice, "alice", 1001, cmd, sampleNode(), false, reply, sizeof(reply), nev);
	eng.handleMessage(alice, "alice", 1002, "@B1:MEDIA_PUT_END:3:0", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:OK:3:1/1:id=2");

	eng.handleMessage(alice, "alice", 1003, "@B1:MEDIA_LIST:4:1", sampleNode(), false, reply, sizeof(reply), nev);
	const std::string list(reply);
	CHECK(list.find("2:ansi:4:1:x 9 crc 0000 by SysOp") != std::string::npos);
	CHECK(std::count(list.begin(), list.end(), '|') == 1);
	eng.handleMessage(alice, "alice", 1004, "@B1:MEDIA_INFO:5:2", sampleNode(), false, reply, sizeof(reply), nev);
	const std::string info(reply);
	CHECK(info.find("crc=") == info.rfind("crc="));
	CHECK(info.find("by=") == info.rfind("by="));
}

TEST(bbs_media_banner_once, "ZTC-BBS-060", "The media banner is seeded only into a new index: once deleted it stays deleted across reboots")
{
	MemBackend backend;
	{
		bbs::BbsStore store;
		CHECK(store.begin(&backend, bbs::LANG_EN));
		CHECK(store.countMedia() == 1);
		bbs::MediaRecord banner{};
		CHECK(store.getMedia(1, banner) && banner.kind == bbs::MEDIA_ANSI);
		CHECK(store.deleteMedia(1));
	}
	bbs::BbsStore reloaded;
	CHECK(reloaded.begin(&backend, bbs::LANG_EN));
	CHECK(reloaded.countMedia() == 0);
	CHECK(!backend.exists("media/m_2.bin"));
}

TEST(bbs_media_commit_rename, "ZTC-BBS-061", "A finished upload is moved into place with one rename: no copy of the chunks, no temporary left behind")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	uint8_t alice[32];
	makePub(0x96, alice);

	uint8_t payload[140];
	for (size_t i = 0; i < sizeof(payload); i++) payload[i] = (uint8_t)(i * 5 + 1);
	const int renames = backend.renames;
	int slot = store.beginMediaUpload(alice, "alice", bbs::MEDIA_IMAGE, sizeof(payload),
					  bbs::crc16Ccitt(payload, sizeof(payload)), "Pic", 100, false);
	CHECK(slot >= 0);
	CHECK(store.putMediaChunk(slot, alice, 0, payload, 64, 100));
	CHECK(store.putMediaChunk(slot, alice, 1, payload + 64, 64, 100));
	CHECK(store.putMediaChunk(slot, alice, 2, payload + 128, 12, 100));
	int ec = 0;
	const uint32_t id = store.commitMediaUpload(slot, alice, 101, ec);
	CHECK(id == 2 && ec == 0);
	CHECK(backend.renames == renames + 1);
	CHECK(backend.writes_at["media/m_2.bin"] == 0);
	char tmp[32];
	snprintf(tmp, sizeof(tmp), "media/tmp_%d.bin", slot);
	CHECK(!backend.exists(tmp));
	CHECK(backend.files["media/m_2.bin"] == std::vector<uint8_t>(payload, payload + sizeof(payload)));

	slot = store.beginMediaUpload(alice, "alice", bbs::MEDIA_IMAGE, 4, bbs::crc16Ccitt(payload, 4), "Small", 102, false);
	snprintf(tmp, sizeof(tmp), "media/tmp_%d.bin", slot);
	CHECK(store.putMediaChunk(slot, alice, 0, payload, 4, 100));
	CHECK(backend.fileSize(tmp) == 4);
}

TEST(bbs_media_commit_io_failure, "ZTC-BBS-062", "A media commit or delete whose index write fails changes nothing: every listed item keeps its file and the id is not used up")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	const uint8_t data[8] = {1, 2, 3, 4, 5, 6, 7, 8};
	uint8_t pub[32];
	int ec = 0;
	for (int n = 0; n < bbs::MAX_MEDIA_ITEMS - 1; n++) {
		makePub((uint8_t)(0x10 + n), pub);
		CHECK(putMedia(store, pub, data, sizeof(data), 100 + n, ec) == (uint32_t)(2 + n));
	}
	CHECK(store.countMedia() == bbs::MAX_MEDIA_ITEMS);

	auto allListedHaveFiles = [&]() {
		int pg = 1, tot = 0, tpg = 0;
		bbs::MediaRecord items[bbs::MAX_MEDIA_ITEMS];
		const int got = store.listMediaPage(pg, bbs::MAX_MEDIA_ITEMS, items, tot, tpg);
		for (int i = 0; i < got; i++) {
			char path[32];
			snprintf(path, sizeof(path), "media/m_%u.bin", (unsigned)items[i].id);
			if (!backend.exists(path)) return false;
		}
		return got == tot;
	};

	makePub(0x10, pub);
	backend.fail_path = "media/index.dat";
	CHECK(putMedia(store, pub, data, sizeof(data), 200, ec) == 0 && ec == -1);
	CHECK(store.countMedia() == bbs::MAX_MEDIA_ITEMS);
	CHECK(allListedHaveFiles());
	CHECK(!backend.exists("media/m_17.bin"));
	CHECK(!store.deleteMedia(5));
	bbs::MediaRecord rec{};
	CHECK(store.getMedia(5, rec) && backend.exists("media/m_5.bin"));

	backend.fail_path = "media/m_17.bin";
	CHECK(putMedia(store, pub, data, sizeof(data), 201, ec) == 0 && ec == -1);
	CHECK(store.countMedia() == bbs::MAX_MEDIA_ITEMS && allListedHaveFiles());

	backend.fail_path.clear();
	CHECK(putMedia(store, pub, data, sizeof(data), 202, ec) == 17 && ec == 0);
	CHECK(store.countMedia() == bbs::MAX_MEDIA_ITEMS && allListedHaveFiles());
	int files = 0;
	for (const auto &kv : backend.files) files += kv.first.rfind("media/m_", 0) == 0 ? 1 : 0;
	CHECK(files == bbs::MAX_MEDIA_ITEMS);

	bbs::BbsStore reloaded;
	CHECK(reloaded.begin(&backend, bbs::LANG_EN));
	CHECK(reloaded.getMedia(17, rec));
	CHECK(reloaded.deleteMedia(17) && !backend.exists("media/m_17.bin"));
}

TEST(bbs_media_upload_slots, "ZTC-BBS-063", "An author has one upload slot; another author's slot is taken only after 120 s without a chunk, and BUSY is answered before that")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	uint8_t alice[32], bob[32], carol[32];
	makePub(0xA7, alice);
	makePub(0xB7, bob);
	makePub(0xC7, carol);
	const uint8_t data[128] = {9};
	const uint16_t crc = bbs::crc16Ccitt(data, sizeof(data));

	const int a = store.beginMediaUpload(alice, "alice", bbs::MEDIA_IMAGE, sizeof(data), crc, "A", 1000, false);
	const int b = store.beginMediaUpload(bob, "bob", bbs::MEDIA_IMAGE, sizeof(data), crc, "B", 1000, false);
	CHECK(a >= 0 && b >= 0 && a != b);
	CHECK(store.beginMediaUpload(alice, "alice", bbs::MEDIA_IMAGE, sizeof(data), crc, "A2", 1010, false) == a);
	CHECK(store.putMediaChunk(b, bob, 0, data, 64, 1100));
	CHECK(store.beginMediaUpload(carol, "carol", bbs::MEDIA_IMAGE, sizeof(data), crc, "C", 1129, false) == bbs::MEDIA_ERR_BUSY);
	CHECK(store.beginMediaUpload(carol, "carol", bbs::MEDIA_IMAGE, sizeof(data), crc, "C", 1130, false) == a);
	CHECK(!store.putMediaChunk(a, alice, 0, data, 64, 1131));
	CHECK(store.putMediaChunk(b, bob, 1, data + 64, 64, 1131));
	int ec = 0;
	CHECK(store.commitMediaUpload(b, bob, 1132, ec) == 2 && ec == 0);

	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);
	char reply[160] = "";
	bbs::NotifyEvent nev{};
	CHECK(store.beginMediaUpload(bob, "bob", bbs::MEDIA_IMAGE, sizeof(data), crc, "B2", 1140, false) >= 0);
	eng.handleMessage(alice, "alice", 1141, "@B1:MEDIA_PUT_START:1:img:128:0000:A3", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:ERR:1:0/0:BUSY");
}

TEST(bbs_media_quota, "ZTC-BBS-064", "Uploads evict only the uploader's own items: a user keeps 2, the SysOp has no quota, and with only others' items left the answer is FULL")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	const uint8_t data[8] = {1, 2, 3, 4, 5, 6, 7, 8};
	uint8_t sysop[32], alice[32], carol[32], admin2[32], pub[32];
	makePub(0xE1, sysop);
	makePub(0xE2, alice);
	makePub(0xE3, carol);
	makePub(0xE4, admin2);
	int ec = 0;
	uint32_t t = 1000;

	for (int i = 0; i < 3; i++) CHECK(putMedia(store, sysop, data, sizeof(data), t++, ec, true) > 0);
	for (int i = 0; i < 3; i++) CHECK(putMedia(store, alice, data, sizeof(data), t++, ec) > 0);
	CHECK(store.countMedia() == 1 + 3 + bbs::MEDIA_USER_QUOTA);
	bbs::MediaRecord rec{};
	CHECK(store.getMedia(1, rec) && !store.getMedia(5, rec) && store.getMedia(6, rec) && store.getMedia(7, rec));

	for (int n = 0; store.countMedia() < bbs::MAX_MEDIA_ITEMS; n++) {
		makePub((uint8_t)(0x30 + n / 2), pub);
		CHECK(putMedia(store, pub, data, sizeof(data), t++, ec) > 0);
	}

	auto ids = [&]() {
		int pg = 1, tot = 0, tpg = 0;
		bbs::MediaRecord items[bbs::MAX_MEDIA_ITEMS];
		const int got = store.listMediaPage(pg, bbs::MAX_MEDIA_ITEMS, items, tot, tpg);
		std::vector<uint32_t> v;
		for (int i = 0; i < got; i++) v.push_back(items[i].id);
		return v;
	};
	const std::vector<uint32_t> full = ids();

	CHECK(store.beginMediaUpload(carol, "carol", bbs::MEDIA_IMAGE, sizeof(data), 0, "C", t, false) == bbs::MEDIA_ERR_FULL);
	CHECK(store.beginMediaUpload(admin2, "admin2", bbs::MEDIA_IMAGE, sizeof(data), 0, "S", t, true) == bbs::MEDIA_ERR_FULL);
	CHECK(ids() == full);

	const uint32_t a = putMedia(store, alice, data, sizeof(data), t++, ec);
	CHECK(a > 0 && !store.getMedia(6, rec) && store.getMedia(7, rec));
	const uint32_t s = putMedia(store, sysop, data, sizeof(data), t++, ec, true);
	CHECK(s > 0 && !store.getMedia(2, rec) && store.getMedia(1, rec) && store.getMedia(3, rec));
	CHECK(store.countMedia() == bbs::MAX_MEDIA_ITEMS);
	for (uint32_t id : full) {
		if (id == 2 || id == 6) continue;
		CHECK(store.getMedia(id, rec));
	}

	const int slot = store.beginMediaUpload(alice, "alice", bbs::MEDIA_IMAGE, sizeof(data),
						bbs::crc16Ccitt(data, sizeof(data)), "A", t, false);
	CHECK(slot >= 0 && store.putMediaChunk(slot, alice, 0, data, sizeof(data), t));
	CHECK(store.deleteMedia(7) && store.deleteMedia(a));
	CHECK(putMedia(store, carol, data, sizeof(data), t++, ec) > 0);
	CHECK(putMedia(store, carol, data, sizeof(data), t++, ec) > 0);
	CHECK(store.commitMediaUpload(slot, alice, t, ec) == 0 && ec == bbs::MEDIA_ERR_FULL);

	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);
	char reply[160] = "";
	bbs::NotifyEvent nev{};
	eng.handleMessage(admin2, "admin2", t, "@B1:MEDIA_PUT_START:1:img:8:0000:X", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:ERR:1:0/0:FULL");
}

TEST(bbs_sync_converges, "ZTC-BBS-SYNC-001", "Offline writes converge through two trusted links and discard only old posts")
{
	MemBackend backends[3];
	bbs::BbsStore stores[3];
	const uint8_t id[bbs::SHARED_ID_SIZE] = {19};
	const uint8_t author[bbs::PUBKEY_LEN] = {5};
	uint8_t boards[3]{};
	for (unsigned i = 0; i < 3; ++i) {
		uint8_t origin[bbs::PUBKEY_LEN] = {static_cast<uint8_t>(i + 1)};
		stores[i].setSharedOrigin(origin);
		CHECK(stores[i].begin(&backends[i], bbs::LANG_EN));
		if (i == 1) {
			const uint8_t other[bbs::SHARED_ID_SIZE] = {11};
			CHECK(stores[i].addSharedBoard(other, "Other") >= bbs::SHARED_FIRST_ID);
		}
		boards[i] = stores[i].addSharedBoard(id, "Shared");
		CHECK(boards[i] >= bbs::SHARED_FIRST_ID);
		for (unsigned n = 0; n < 20; ++n) {
			CHECK(stores[i].addPost(boards[i], author, "ana", "hello", i * 40 + n) == n + 1);
		}
	}
	CHECK(boards[0] != boards[1]);
	auto transfer = [&](unsigned from, unsigned to) {
		bbs::SharedKey keys[bbs::SHARED_POSTS];
		bbs::SharedKey local[bbs::SHARED_POSTS];
		int count = stores[from].sharedKeys(boards[from], keys);
		int local_count = stores[to].sharedKeys(boards[to], local);
		CHECK(count > 0 && local_count > 0);
		unsigned applied = 0;
		for (int i = 0; i < count; ++i) {
			if (!bbs::sync::wants(local, local_count, keys[i])) continue;
			bbs::SharedPost post{};
			CHECK(stores[from].sharedGet(boards[from], keys[i], post));
			using I = bbs::BbsStore::Import;
			const auto result = stores[to].sharedImport(boards[to], post);
			CHECK(result == I::Stored || result == I::Unchanged);
			CHECK(stores[to].sharedImport(boards[to], post) == I::Unchanged);
			if (result == I::Stored) ++applied;
		}
		return applied;
	};
	CHECK(transfer(0, 1) > 0);
	CHECK(transfer(1, 2) > 0);
	CHECK(transfer(2, 1) > 0);
	CHECK(transfer(1, 0) > 0);
	CHECK(transfer(0, 2) == 0);
	CHECK(transfer(1, 0) == 0);
	bbs::SharedKey keys[bbs::SHARED_POSTS];
	CHECK(stores[0].sharedKeys(boards[0], keys) == bbs::SHARED_POSTS);
	CHECK(keys[0].counter == 20 && keys[0].origin[0] == 3);
	CHECK(keys[31].counter == 10 && keys[31].origin[0] == 2);
}

TEST(bbs_sync_durable, "ZTC-BBS-SYNC-002", "Shared records and local moderation survive reboot with stable numbers")
{
	MemBackend backend;
	bbs::BbsStore store;
	const uint8_t id[bbs::SHARED_ID_SIZE] = {8};
	const uint8_t origin[bbs::PUBKEY_LEN] = {17};
	store.setSharedOrigin(origin);
	CHECK(store.begin(&backend, bbs::LANG_EN));
	int board = store.addSharedBoard(id, "Shared");
	CHECK(board == bbs::SHARED_FIRST_ID);
	CHECK(store.addPost(board, origin, "ana", "first", 40) == 1);
	CHECK(store.addPost(board, origin, "ana", "second", 50) == 2);
	bool pin = false;
	CHECK(store.togglePin(board, 2, pin) && pin);
	CHECK(store.deletePost(board, 1));
	backend.fail_path = "boards/s128.dat";
	CHECK(store.addPost(board, origin, "ana", "failed", 55) == 0);
	CHECK(!store.deletePost(board, 2));
	CHECK(store.addBoard("A local board") > 0);
	backend.fail_path.clear();

	bbs::BbsStore restored;
	restored.setSharedOrigin(origin);
	CHECK(restored.begin(&backend, bbs::LANG_EN));
	CHECK(restored.findSharedBoard(id) == board);
	bbs::BoardPost visible{};
	CHECK(!restored.getPost(board, 1, visible));
	CHECK(restored.getPost(board, 2, visible) && visible.pinned);
	bbs::SharedKey keys[bbs::SHARED_POSTS];
	CHECK(restored.sharedKeys(board, keys) == 2);
	bbs::SharedPost retained{};
	CHECK(restored.sharedGet(board, keys[1], retained));
	CHECK(strcmp(retained.text, "first") == 0);
	CHECK(restored.addPost(board, origin, "ana", "third", 12) == 3);
	CHECK(restored.sharedKeys(board, keys) == 3 && keys[0].counter == 3);

	backend.files["boards/s128.dat"][0] ^= 0x80;
	CHECK(restored.begin(&backend, bbs::LANG_EN));
	CHECK(restored.sharedFaults() == 1 && !restored.findSharedBoard(id));
	CHECK(restored.findBoardIndex(1) >= 0);
}

TEST(bbs_sync_codec, "ZTC-BBS-SYNC-003", "Bounded wire envelopes and fragments reject partial or malformed records")
{
	using namespace bbs::sync;
	uint8_t frame[FRAME + 16]{};
	const uint8_t board[bbs::SHARED_ID_SIZE] = {8};
	header(frame, Page, KEY, 0x01020304050607ULL, board);
	CHECK(validHeader(frame, HEADER + KEY + TAG));
	CHECK(get(frame + 5, 7) == 0x01020304050607ULL);
	CHECK(!validHeader(frame, HEADER + KEY + TAG - 1));
	CHECK(!validHeader(frame, HEADER + KEY + TAG + 16));
	frame[2] = 2;
	CHECK(!validHeader(frame, HEADER + KEY + TAG));
	frame[2] = 1;
	frame[HEADER + KEY + TAG] = 1;
	CHECK(!validHeader(frame, HEADER + KEY + TAG + 1));

	bbs::SharedPost post{};
	post.timestamp = 0xABCD1234;
	memset(post.author, 'n', bbs::HANDLE_MAX);
	memset(post.text, 't', bbs::POST_TEXT_MAX);
	uint8_t encoded[POST];
	CHECK(encodePost(encoded, post) == POST);
	uint8_t first[MAX_BODY] = {POST};
	uint8_t next[MAX_BODY] = {POST};
	memcpy(first + 1, encoded, MAX_BODY - 1);
	memcpy(next + 1, encoded + MAX_BODY - 1, POST - MAX_BODY + 1);
	Fragments fragments{};
	CHECK(fragments.append(next, POST - MAX_BODY + 2) == Part::Invalid);
	CHECK(fragments.append(first, sizeof(first)) == Part::More);
	CHECK(fragments.append(first, sizeof(first)) == Part::Invalid);
	CHECK(fragments.append(next, POST - MAX_BODY + 1) == Part::Invalid);
	CHECK(fragments.append(next, POST - MAX_BODY + 2) == Part::Complete);
	bbs::SharedPost decoded{};
	CHECK(decodePost(decoded, fragments.post, fragments.total));
	CHECK(decoded.timestamp == post.timestamp);
	CHECK(strcmp(decoded.author, post.author) == 0);
	CHECK(strcmp(decoded.text, post.text) == 0);
	fragments.post[6] = 0;
	CHECK(!decodePost(decoded, fragments.post, fragments.total));
}

TEST(bbs_security_fixes, "ZTC-BBS-SEC-001", "Changing access clears authorization but preserves the session rate limit and sequence")
{
	MemBackend b;
	bbs::BbsStore store;
	bbs::Config cfg; bbs::init(cfg);
	cfg.access = bbs::ACCESS_PRIVATE;
	strcpy(cfg.password, "original");
	CHECK(store.begin(&b, bbs::LANG_EN));
	bbs::BbsEngine engine;
	engine.begin(&store, &cfg);
	const uint8_t user[bbs::PUBKEY_LEN] = {23};
	bbs::NotifyEvent notify;
	char reply[151];
	engine.handleMessage(user, "alice", 1000, "@B1:PASS:1:original", sampleNode(), false, reply, sizeof(reply), notify);
	CHECK(strstr(reply, "authed=1"));
	strcpy(cfg.password, "replacement");
	engine.revokeSessions();
	for (unsigned i = 1; i < bbs::BbsEngine::RATE_MAX_REQS; ++i) {
		engine.handleMessage(user, "alice", 1000, "@B1:LIST:2:boards:1", sampleNode(), false, reply, sizeof(reply), notify);
		CHECK(strcmp(reply, "@B1:ERR:2:0/0:AUTH_REQ") == 0);
	}
	engine.handleMessage(user, "alice", 1000, "@B1:HELLO:42", sampleNode(), false, reply, sizeof(reply), notify);
	CHECK(strcmp(reply, "@B1:ERR:42:0/0:RATE_LIMIT") == 0);
	engine.handleMessage(user, "alice", 1030, "@B1:PASS:43:replacement", sampleNode(), false, reply, sizeof(reply), notify);
	CHECK(strstr(reply, "authed=1"));
}

TEST(bbs_atomic_ring, "ZTC-BBS-PERSIST-002", "A failed board or mail update leaves the original ring intact")
{
	MemBackend b;
	bbs::BbsStore store;
	CHECK(store.begin(&b, bbs::LANG_EN));
	const uint8_t alice[bbs::PUBKEY_LEN] = {23};
	const uint8_t bob[bbs::PUBKEY_LEN] = {24};
	for (unsigned i = 1; i <= bbs::MAX_POSTS_PER_BOARD; ++i) {
		CHECK(store.addPost(1, alice, "alice", "old", 1000 + i) == i);
	}
	const auto board_file = b.files.at("boards/b1.dat");
	b.interrupted_record = "boards/b1.dat";
	CHECK(store.addPost(1, alice, "alice", "interrupted", 2000) == 0);
	CHECK(b.files.at("boards/b1.dat") == board_file);
	b.interrupted_record = "mail.dat";
	CHECK(store.sendMail(alice, "alice", bob, "interrupted", 2000) == 0);
	b.interrupted_record.clear();
	b.fail_path = "boards/b1.dat";
	CHECK(!store.deletePost(1, 1));
	CHECK(store.getBoard(0)->post_count == bbs::MAX_POSTS_PER_BOARD);
	b.fail_path.clear();

	bbs::BbsStore restored;
	CHECK(restored.begin(&b, bbs::LANG_EN));
	bbs::BoardPost kept{};
	CHECK(restored.getPost(1, 1, kept));
	CHECK(restored.addPost(1, alice, "alice", "retry", 2001) == bbs::MAX_POSTS_PER_BOARD + 1);
	CHECK(restored.sendMail(alice, "alice", bob, "retry", 2001) == 1);
}

TEST(bbs_game_failure, "ZTC-BBS-PERSIST-003", "A failed game write keeps the stored position and returns a correlated error")
{
	MemBackend b;
	bbs::BbsStore store;
	bbs::Config cfg; bbs::init(cfg);
	CHECK(store.begin(&b, bbs::LANG_EN));
	const uint8_t alice[bbs::PUBKEY_LEN] = {23};
	const uint8_t bob[bbs::PUBKEY_LEN] = {24};
	CHECK(store.createChessMatch(alice, "alice", bob, "bob", false, false, 1000) == 1);
	bbs::BbsEngine engine;
	engine.begin(&store, &cfg);
	b.fail_path = "games/chess.dat";
	bbs::NotifyEvent notify;
	char reply[151];
	engine.handleMessage(alice, "alice", 1001, "@B1:GAME_MOVE:9:chess:1:e2e4", sampleNode(), false, reply, sizeof(reply), notify);
	CHECK(strcmp(reply, "@B1:ERR:9:0/0:STORE_ERR") == 0);
	engine.handleMessage(alice, "alice", 1002, "@B1:GAME_RESIGN:10:chess:1", sampleNode(), false, reply, sizeof(reply), notify);
	CHECK(strcmp(reply, "@B1:ERR:10:0/0:STORE_ERR") == 0);
	bbs::ChessMatch m{};
	CHECK(store.getChessMatch(1, m) && m.turn == 0 && m.status == bbs::GAME_ACTIVE);
	CHECK(!notify.valid);
}

TEST(bbs_shared_validation, "ZTC-BBS-SYNC-004", "Reject malformed posts or excessive counters and recover retained legacy records")
{
	MemBackend b;
	bbs::BbsStore store;
	CHECK(store.begin(&b, bbs::LANG_EN));
	const uint8_t id[bbs::SHARED_ID_SIZE] = {41};
	const uint8_t user[bbs::PUBKEY_LEN] = {23};
	store.setSharedOrigin(user);
	const int board = store.addSharedBoard(id, "Shared");
	CHECK(board == bbs::SHARED_FIRST_ID);
	const char malformed[] = {static_cast<char>(0xff), 0};
	CHECK(store.addPost(board, user, "alice", malformed, 1000) == 0);
	CHECK(store.addPost(board, user, "alice", "survives", 1001) == 1);
	bbs::SharedPost p{};
	p.key.origin[0] = 62;
	p.key.counter = bbs::SHARED_MAX_ADVANCE + 2;
	strcpy(p.author, "bob");
	strcpy(p.text, "older");
	CHECK(store.sharedImport(board, p) == bbs::BbsStore::Import::Invalid);
	p.key.counter = 9876543;
	CHECK(store.sharedImport(board, p) == bbs::BbsStore::Import::Stored);
	auto& raw = b.files.at("boards/s128.dat");
	uint8_t old_counter[8];
	memcpy(old_counter, &p.key.counter, sizeof(old_counter));
	auto hit = std::search(raw.begin(), raw.end(), std::begin(old_counter), std::end(old_counter));
	CHECK(hit != raw.end());
	uint64_t exhausted = UINT64_MAX - 1;
	memcpy(&*hit, &exhausted, sizeof(exhausted));
	CHECK(store.begin(&b, bbs::LANG_EN));
	bbs::SharedKey keys[bbs::SHARED_POSTS];
	CHECK(store.sharedKeys(board, keys) == 1);
	CHECK(keys[0].counter == 1);
	CHECK(store.addPost(board, user, "alice", "reactivated", 1002) == 3);
}

TEST(bbs_board_catalog_pages, "ZTC-BBS-SYNC-005", "Each registered board can be listed in text and B1 without exceeding one frame")
{
	MemBackend b;
	bbs::BbsStore store;
	bbs::Config cfg; bbs::init(cfg);
	CHECK(store.begin(&b, bbs::LANG_EN));
	for (unsigned i = 0; i < 4; ++i) {
		uint8_t id[bbs::SHARED_ID_SIZE] = {static_cast<uint8_t>(i + 1)};
		char label[] = "Long Board Name0";
		label[15] += i;
		CHECK(store.addSharedBoard(id, label) == bbs::SHARED_FIRST_ID + i);
	}
	bbs::BbsEngine engine;
	engine.begin(&store, &cfg);
	const uint8_t user[bbs::PUBKEY_LEN] = {23};
	bbs::NotifyEvent notify;
	char reply[151];
	engine.handleMessage(user, "alice", 1000, "@B1:LIST:1:boards:1", sampleNode(), false, reply, sizeof(reply), notify);
	CHECK(strstr(reply, "@B1:OK:1:1/2:") && strstr(reply, "General"));
	engine.handleMessage(user, "alice", 1000, "@B1:LIST:2:boards:2", sampleNode(), false, reply, sizeof(reply), notify);
	CHECK(strstr(reply, "@B1:OK:2:2/2:") && strstr(reply, "131:Long Board Name3*"));
	engine.handleMessage(user, "alice", 1000, "/boards", sampleNode(), false, reply, sizeof(reply), notify);
	CHECK(strstr(reply, "1/2"));
	engine.handleMessage(user, "alice", 1000, "n", sampleNode(), false, reply, sizeof(reply), notify);
	CHECK(strstr(reply, "2/2") && strstr(reply, "131.Long Board Name3*"));
}

TEST(bbs_modem_reply_tag, "ZTC-BBS-MODEM-001", "A modem sequence survives the repeater echo and restores the caller's original sequence")
{
	const char* request = "@B1:POST:42:128:Hello";
	char tm[64];
	CHECK(bbs::replaceB1Sequence(tm, sizeof(tm), request, bbs::b1Sequence(request), "M000000a7"));
	CHECK(strcmp(tm, "@B1:POST:M000000a7:128:Hello") == 0);
	CHECK(bbs::isModemSequence(bbs::b1Sequence(tm)));
	const char* response = "@B1:ERR:M000000a7:0/0:RATE_LIMIT";
	CHECK(bbs::replaceB1Sequence(tm, sizeof(tm), response, bbs::b1Sequence(response), "42"));
	CHECK(strcmp(tm, "@B1:ERR:42:0/0:RATE_LIMIT") == 0);
	CHECK(!bbs::isModemSequence(bbs::b1Sequence(tm)));
	CHECK(!bbs::isModemSequence(bbs::b1Sequence("@B1:OK:Mabcabcaz:1/1:X")));
}

TEST(bbs_b1_full_read, "ZTC-BBS-070", "READ ...:full sends whole texts as PART frames paid from the global reply bucket")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_ES));
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);

	uint8_t alice[32];
	makePub(0xA1, alice);
	// Two bytes per letter, so a careless cut would split one.
	std::string accents;
	while (accents.size() + 2 <= bbs::POST_TEXT_MAX) accents += "\xc3\xb1";
	const std::string plain(bbs::POST_TEXT_MAX, 'x');
	bool ok = false;
	store.addPost(1, alice, "alice", accents.c_str(), 900, &ok);
	CHECK(ok);
	store.addPost(1, alice, "alice", plain.c_str(), 901, &ok);
	CHECK(ok);

	char reply[256];
	bbs::NotifyEvent nev;
	std::vector<std::string> frames;
	auto ask = [&](const char *msg) {
		eng.handleMessage(alice, "alice", 1000, msg, sampleNode(), true, reply, sizeof(reply), nev);
		frames.assign(1, reply);
		while (eng.nextPart(reply, sizeof(reply))) frames.push_back(reply);
	};

	ask("@B1:READ:7:board:1:1:full");
	CHECK(frames.size() > 1);
	std::string body;
	for (size_t i = 0; i < frames.size(); i++) {
		char head[32];
		snprintf(head, sizeof(head), "@B1:PART:7:%u/%u:", (unsigned)(i + 1), (unsigned)frames.size());
		CHECK(frames[i].size() <= bbs::MAX_REPLY_BYTES);
		CHECK(frames[i].rfind(head, 0) == 0);
		const std::string chunk = frames[i].substr(strlen(head));
		CHECK(!chunk.empty() && ((uint8_t)chunk[0] & 0xC0) != 0x80);
		body += chunk;
	}
	CHECK(body.rfind("1/", 0) == 0);
	CHECK(body.find(accents) != std::string::npos);
	CHECK(body.find(plain) != std::string::npos);

	// Without "full" the answer is the single short frame older clients expect.
	ask("@B1:READ:8:board:1:1");
	CHECK(frames.size() == 1);
	CHECK(frames[0].rfind("@B1:OK:8:", 0) == 0);
	CHECK(frames[0].find(plain) == std::string::npos);

	// Every part costs a reply, so asking again and again runs the bucket dry.
	bool limited = false;
	for (int i = 0; i < 16 && !limited; i++) {
		ask("@B1:READ:9:board:1:1:full");
		limited = frames.size() == 1 && frames[0].find("RATE_LIMIT") != std::string::npos;
	}
	CHECK(limited);
}

TEST(bbs_modem_tunnel_allow, "ZTC-BBS-071", "The modem tunnel takes only the commands of a repeater session")
{
	const uint8_t allowed[] = { CMD_SEND_SELF_ADVERT, CMD_SEND_LOGIN, CMD_SEND_STATUS_REQ,
				    CMD_SEND_TRACE_PATH, CMD_SEND_BINARY_REQ };
	for (uint8_t cmd : allowed) {
		CHECK(bbs::isTunnelAllowed(&cmd, 1));
	}

	const uint8_t cli[] = { CMD_SEND_TXT_MSG, TXT_TYPE_CLI_DATA };
	CHECK(bbs::isTunnelAllowed(cli, sizeof(cli)));
	CHECK(!bbs::isTunnelAllowed(cli, 1));
	const uint8_t plain[] = { CMD_SEND_TXT_MSG, TXT_TYPE_PLAIN };
	CHECK(!bbs::isTunnelAllowed(plain, sizeof(plain)));

	const uint8_t refused[] = { CMD_EXPORT_PRIVATE_KEY, CMD_IMPORT_PRIVATE_KEY, CMD_FACTORY_RESET,
				    CMD_REBOOT, CMD_SET_DEVICE_PIN, CMD_SYNC_NEXT_MESSAGE };
	for (uint8_t cmd : refused) {
		CHECK(!bbs::isTunnelAllowed(&cmd, 1));
	}
	CHECK(!bbs::isTunnelAllowed(cli, 0));
	CHECK(!bbs::isTunnelAllowed(nullptr, 4));
}

TEST(bbs_modem_tunnel_frames, "ZTC-BBS-072", "The modem tunnel clips frames to one notification and formats CLI replies")
{
	uint8_t out[176];
	uint8_t frame[176];
	memset(frame, 0xAB, sizeof(frame));

	CHECK(bbs::encodeCompanion(out, sizeof(out), frame, 10) == 11);
	CHECK(out[0] == bbs::MODEM_EVT_COMPANION && out[1] == 0xAB);
	CHECK(bbs::encodeCompanion(out, sizeof(out), frame, 175) == 176);
	CHECK(bbs::encodeCompanion(out, sizeof(out), frame, 176) == 176);
	CHECK(bbs::encodeCompanion(out, sizeof(out), frame, 0) == 0);

	const uint8_t pk[6] = { 1, 2, 3, 4, 5, 6 };
	const std::string text(160, 'x');
	const size_t n = bbs::encodeCliReply(frame, 175, pk, 0x12345678U, text.c_str());
	CHECK(n == 13 + 160);
	CHECK(frame[0] == PACKET_CONTACT_MSG_RECV && memcmp(frame + 1, pk, 6) == 0);
	CHECK(frame[7] == 0xff && frame[8] == TXT_TYPE_CLI_DATA);
	CHECK(bbs::getLe32(frame + 9) == 0x12345678U && frame[13] == 'x');
}

TEST(bbs_modem_tunnel_match, "ZTC-BBS-073", "A mesh response goes to the modem only when it answers a modem request")
{
	const uint8_t repeater[4] = { 0xAA, 0xBB, 0xCC, 0xDD };
	const uint8_t other[4] = { 0x01, 0x02, 0x03, 0x04 };
	const uint8_t data[8] = { 0x10, 0x20, 0x30, 0x40, 'd', 'a', 't', 'a' };
	uint32_t tag, key;
	memcpy(&tag, data, 4);
	memcpy(&key, repeater, 4);

	bbs::ModemPending none{};
	CHECK(!bbs::answersModem(none, 0, 0, repeater, data, sizeof(data)));

	bbs::ModemPending login{};
	login.login = key;
	CHECK(bbs::answersModem(login, 0, 0, repeater, data, sizeof(data)));
	CHECK(!bbs::answersModem(login, 0, 0, other, data, sizeof(data)));

	bbs::ModemPending status{};
	status.status = key;
	CHECK(bbs::answersModem(status, 0, 0, repeater, data, sizeof(data)));
	CHECK(!bbs::answersModem(status, 0, 0, repeater, data, 4));
	// The app's own tagged request is left to the app, even from the same node.
	CHECK(!bbs::answersModem(status, tag, 0, repeater, data, sizeof(data)));
	CHECK(!bbs::answersModem(status, 0, tag, repeater, data, sizeof(data)));

	bbs::ModemPending binary{};
	binary.req = tag;
	CHECK(bbs::answersModem(binary, 0, 0, other, data, sizeof(data)));
	CHECK(!bbs::answersModem(binary, 0, 0, other, data, 3));
}


TEST(bbs_pressure, "ZTC-BBS-074", "At 90 percent volume usage the oldest unpinned local post rotates before the board limit")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_ES));
	uint8_t alice[32];
	makePub(0xA1, alice);
	backend.usage_percent = 89;
	CHECK(store.addPost(1, alice, "alice", "one", 1) == 1);
	CHECK(store.addPost(1, alice, "alice", "two", 2) == 2);
	CHECK(store.addPost(1, alice, "alice", "three", 3) == 3);
	bool pinned = false;
	CHECK(store.togglePin(1, 1, pinned) && pinned);
	backend.usage_percent = 90;
	CHECK(store.addPost(1, alice, "alice", "four", 4) == 4);
	bbs::BoardPost post;
	CHECK(store.getPost(1, 1, post) && post.pinned);
	CHECK(!store.getPost(1, 2, post));
	CHECK(store.getPost(1, 3, post));
	CHECK(store.getPost(1, 4, post));
	CHECK(store.deletePost(1, 3));
	CHECK(store.addPost(1, alice, "alice", "five", 5) == 5);
	CHECK(store.getPost(1, 4, post));
	CHECK(store.togglePin(1, 4, pinned) && pinned);
	CHECK(store.togglePin(1, 5, pinned) && pinned);
	CHECK(!store.addPost(1, alice, "alice", "six", 6));
	CHECK(store.getPost(1, 1, post) && post.pinned);
}

TEST(bbs_author_delete, "ZTC-BBS-075", "Local post deletion checks the author key and the write policy")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_ES));
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);
	uint8_t alice[32], bob[32];
	makePub(0xA1, alice);
	makePub(0xB1, bob);
	CHECK(store.addPost(1, alice, "same", "one", 1) == 1);
	CHECK(store.addPost(1, alice, "same", "two", 2) == 2);
	char reply[256];
	bbs::NotifyEvent nev;
	bbs::BoardPost post;
	eng.handleMessage(bob, "same", 1000, "@B1:POST_DEL:1:1:1", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(strstr(reply, "POST_ERR") && store.getPost(1, 1, post));
	cfg.access = bbs::ACCESS_READ_ONLY;
	eng.handleMessage(alice, "same", 1100, "/del 1 1", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(store.getPost(1, 1, post));
	cfg.access = bbs::ACCESS_OPEN;
	eng.handleMessage(alice, "same", 1200, "@B1:POST_DEL:2:1:1", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(strstr(reply, "OK:2:1/1:deleted") && !store.getPost(1, 1, post));
	eng.handleMessage(alice, "same", 1300, "/del 1 2", sampleNode(), false, reply, sizeof(reply), nev);
	CHECK(!strcmp(reply, "OK") && !store.getPost(1, 2, post));
}

TEST(bbs_public_summary, "ZTC-BBS-076", "Public summaries are opt-in, aggregate from the first post and exclude private traffic")
{
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.enabled = 1;
	bbs::Announcements a;
	a.record(cfg, 10);
	CHECK(!a.due && !a.posts);
	cfg.announce = bbs::ANNOUNCE_NEWS;
	a.record(cfg, 10);
	a.record(cfg, 300);
	CHECK(a.due == 300010 && a.take(cfg) == 2);
	CHECK(!a.due && !a.posts);
	cfg.announce = bbs::ANNOUNCE_DAILY;
	a.record(cfg, 50);
	CHECK(a.due == 86400050);
	cfg.access = bbs::ACCESS_PRIVATE;
	CHECK(!a.take(cfg));
	a.record(cfg, 500);
	CHECK(!a.due && !a.posts);
	cfg.access = bbs::ACCESS_OPEN;
	a.record(cfg, 0u - 86400000u);
	CHECK(a.due == 1);
	cfg.enabled = 0;
	CHECK(!a.take(cfg));
}

#include "bbs/BbsRoute.h"

TEST(bbs_route, "ZTC-BBS-077", "Only the pending direct BBS peer and unchanged route trigger one discovery after the ACK deadline")
{
	bbs::DirectRequest sent;
	uint8_t a[32]{}, b[32]{};
	b[31] = 1;
	CHECK(!sent.takeMiss(a, 4, 1000));
	sent.track(a, 4, 123, UINT32_MAX - 9, 20);
	sent.confirmed(124);
	CHECK(!sent.takeMiss(a, 4, 9));
	CHECK(!sent.takeMiss(b, 4, 10));
	CHECK(sent.takeMiss(a, 4, 10));
	CHECK(!sent.takeMiss(a, 4, 11));
	sent.track(a, 4, 123, 0, 100);
	sent.confirmed(123);
	CHECK(!sent.takeMiss(a, 4, 101));
	sent.track(a, 4, 123, 0, 100);
	CHECK(!sent.takeMiss(a, 5, 101));
	CHECK(!sent.takeMiss(a, 4, 102));
}

TEST(bbs_volume_limit, "ZTC-BBS-078", "The local ring grows with the mounted volume, keeps pinned records and refuses unknown capacity")
{
	MemBackend b;
	b.capacity = 160 * 1024;
	bbs::BbsStore store;
	CHECK(store.begin(&b, bbs::LANG_EN));
	bbs::BbsStats stats{};
	store.getStats(stats);
	const unsigned small = stats.local_post_limit;
	CHECK(small == (16384 - 8192 - sizeof(bbs::FileHeader)) / sizeof(bbs::BoardPost));
	const uint8_t alice[32] = {5};
	const std::string full_name(bbs::HANDLE_MAX, 'a'), full_text(bbs::POST_TEXT_MAX, 'x');
	for (unsigned i = 1; i <= small; ++i)
		CHECK(store.addPost(1, alice, full_name.c_str(), full_text.c_str(), i) == i);
	bool pinned = false;
	CHECK(store.togglePin(1, 1, pinned) && pinned);
	CHECK(store.addPost(1, alice, full_name.c_str(), full_text.c_str(), 100) == small + 1);
	bbs::BoardPost page[2];
	CHECK(!store.getPost(1, 2, page[0]));
	b.capacity = 0;
	CHECK(!store.addPost(1, alice, "alice", "unknown", 101));
	b.capacity = 0x40c000;
	store.getStats(stats);
	CHECK(stats.local_post_limit > 64);
	for (unsigned i = small + 2; i <= 130; ++i) CHECK(store.addPost(1, alice, "alice", "large", i) == i);
	bbs::BbsStore restored;
	CHECK(restored.begin(&b, bbs::LANG_EN));
	int total = 0, pages = 0;
	CHECK(restored.listPostsPage(1, 1, 2, page, total, pages) == 2);
	CHECK(total == 129 && pages == 65 && page[0].seq == 1 && page[1].seq == 130);
	const unsigned reads = b.index_reads;
	CHECK(restored.listPostsPage(1, 65, 2, page, total, pages) == 1 && page[0].seq == 3);
	CHECK(b.index_reads == reads);
	CHECK(restored.deletePost(1, 130, alice));
	CHECK(restored.addPost(1, alice, "alice", "reuse", 131) == 131);
	CHECK(restored.getBoard(0)->post_count == 129);
}

TEST(bbs_seed_sync, "ZTC-BBS-079", "A fresh Lite or full installation can add a synchronized board and reopen it alongside local posts")
{
	MemBackend b;
	b.capacity = 160 * 1024;
	const uint8_t id[bbs::SHARED_ID_SIZE] = {23};
	const uint8_t user[bbs::PUBKEY_LEN] = {44};
	bbs::BbsStore store;
	CHECK(store.begin(&b, bbs::LANG_ES));
	CHECK(store.countBoards() == (bbs::MAX_BOARDS == 3 ? 2 : 4));
	CHECK(store.addPost(1, user, "test", "local", 100) == 1);
	const auto shared = store.addSharedBoard(id, "Shared");
	CHECK(shared >= bbs::SHARED_FIRST_ID);
	bbs::BbsStore restored;
	CHECK(restored.begin(&b, bbs::LANG_ES));
	CHECK(restored.findSharedBoard(id) == shared);
	bbs::BoardPost post{};
	CHECK(restored.getPost(1, 1, post) && !strcmp(post.text, "local"));
}

TEST(bbs_index_truncated, "ZTC-BBS-080", "A truncated local board stops loading before a later append could replace it")
{
	MemBackend b;
	const uint8_t user[bbs::PUBKEY_LEN] = {44};
	bbs::BbsStore store;
	CHECK(store.begin(&b, bbs::LANG_EN));
	CHECK(store.addPost(1, user, "test", "local", 100) == 1);
	auto& file = b.files.at("boards/b1.dat");
	file.pop_back();
	const auto truncated = file;
	bbs::BbsStore restored;
	CHECK(!restored.begin(&b, bbs::LANG_EN));
	CHECK(file == truncated);
}

TEST(bbs_packed, "ZTC-BBS-081", "Short posts and mail use actual lengths and retain offsets across replacements")
{
	MemBackend b;
	b.capacity = 160 * 1024;
	bbs::BbsStore store;
	CHECK(store.begin(&b, bbs::LANG_EN));
	const uint8_t user[32] = {5};
	const std::string text(40, 'x');
	for (unsigned i = 1; i <= 81; ++i)
		CHECK(store.addPost(1, user, "12345678", text.c_str(), i) == i);
	CHECK(b.files.at("boards/b1.dat").size() == sizeof(bbs::FileHeader) + 8100);
	bool pinned = false;
	CHECK(store.togglePin(1, 1, pinned) && pinned);
	CHECK(store.addPost(1, user, "12345678", text.c_str(), 82) == 82);
	CHECK(store.deletePost(1, 3, user));
	CHECK(store.addPost(1, user, "a", "tiny", 83) == 83);
	CHECK(store.sendMail(user, "12345678", user, text.c_str(), 100) == 1);
	CHECK(b.files.at("mail.dat").size() == sizeof(bbs::FileHeader) + 132);
	CHECK(store.sendMail(user, "a", user, "next", 101) == 2);
	CHECK(store.deleteMail(user, 1));
	CHECK(store.sendMail(user, "a", user, "replacement", 102) == 3);
	bbs::BbsStore restored;
	CHECK(restored.begin(&b, bbs::LANG_EN));
	bbs::BoardPost post;
	CHECK(restored.getPost(1, 1, post) && post.pinned);
	CHECK(!restored.getPost(1, 2, post) && !restored.getPost(1, 3, post));
	CHECK(restored.getPost(1, 81, post) && text == post.text);
	CHECK(restored.getPost(1, 83, post) && !strcmp(post.text, "tiny"));
	bbs::MailRecord mail;
	CHECK(restored.readMail(user, 2, mail) && !strcmp(mail.text, "next"));
	CHECK(restored.readMail(user, 3, mail) && !strcmp(mail.text, "replacement"));
}

TEST(bbs_bad_lengths, "ZTC-BBS-082", "Malformed packed strings cannot cause a replacement on reopen")
{
	MemBackend b;
	const uint8_t user[32] = {7};
	bbs::BbsStore store;
	CHECK(store.begin(&b, bbs::LANG_EN));
	CHECK(store.sendMail(user, "alice", user, "hola", 10) == 1);
	CHECK(store.addPost(1, user, "bob", "post", 11) == 1);
	for (const char* path : {"boards/b1.dat", "mail.dat"}) {
		MemBackend damaged = b;
		auto& file = damaged.files.at(path);
		const auto prefix = path[0] == 'b' ? bbs::PackedMessage<bbs::BoardPost>::prefix :
						     bbs::PackedMessage<bbs::MailRecord>::prefix;
		file[sizeof(bbs::FileHeader) + prefix] = 255;
		auto before = file;
		bbs::BbsStore restored;
		CHECK(!restored.begin(&damaged, bbs::LANG_EN));
		CHECK(file == before);
	}
}

TEST(bbs_shared_bytes, "ZTC-BBS-083", "Shared boards use byte lengths without reducing the replicated window")
{
	MemBackend b;
	const uint8_t user[32] = {5};
	const uint8_t id[bbs::SHARED_ID_SIZE] = {17};
	bbs::BbsStore store;
	store.setSharedOrigin(user);
	CHECK(store.begin(&b, bbs::LANG_EN));
	int board = store.addSharedBoard(id, "Shared");
	CHECK(board == bbs::SHARED_FIRST_ID);
	auto& file = b.files.at("boards/s128.dat");
	const size_t header = file.size();
	const std::string text(40, 'x');
	for (unsigned i = 1; i <= 32; ++i)
		CHECK(store.addPost(board, user, "12345678", text.c_str(), i) == i);
	CHECK(file.size() == header + 32 * 102);
	CHECK(store.addPost(1, user, "local", "kept", 1) == 1);
	bbs::BoardPost local;
	CHECK(store.getPost(1, 1, local) && !strcmp(local.text, "kept"));
	CHECK(store.addPost(board, user, "a", "tiny", 33) == 33);
	CHECK(file.size() == header + 31 * 102 + 59);
	CHECK(store.getPost(1, 1, local) && !strcmp(local.text, "kept"));
	CHECK(store.getPost(board, 33, local) && !strcmp(local.text, "tiny"));
	CHECK(store.getPost(1, 1, local) && !strcmp(local.text, "kept"));
	bbs::BbsStore restored;
	CHECK(restored.begin(&b, bbs::LANG_EN));
	bbs::SharedKey keys[bbs::SHARED_POSTS];
	CHECK(restored.sharedKeys(board, keys) == 32);
	bbs::BoardPost post;
	CHECK(!restored.getPost(board, 1, post));
	CHECK(restored.getPost(board, 2, post) && text == post.text);
	CHECK(restored.getPost(board, 33, post) && !strcmp(post.text, "tiny"));
}

TEST(bbs_sync_replies, "ZTC-BBS-SYNC-007", "A peer's request waits while another peer's reply is held by the airtime budget")
{
	bbs::sync::Replies replies{};
	CHECK(replies.due() == -1);
	auto request = [&](unsigned link, bbs::sync::Op op, uint64_t nonce) {
		CHECK(!replies.links[link].pending);
		replies.links[link].pending = true;
		replies.links[link].op = op;
		replies.links[link].nonce = nonce;
	};
	request(1, bbs::sync::Route, 11);
	request(0, bbs::sync::Summary, 10);
	CHECK(replies.due() == 0 && replies.links[0].nonce == 10);
	replies.done(0);
	// The peer just served asks again; the other one still goes first.
	request(0, bbs::sync::Page, 12);
	CHECK(replies.due() == 1 && replies.links[1].nonce == 11);
	replies.done(1);
	CHECK(replies.due() == 0 && replies.links[0].nonce == 12);
	replies.done(0);
	CHECK(replies.due() == -1);
}

namespace {

constexpr uint64_t SYNC_INTERVAL = bbs::SYNC_INTERVAL_DEFAULT * 60000ULL;
constexpr uint64_t SYNC_WINDOW_MIN = SYNC_INTERVAL * 9 / 10;
constexpr uint64_t SYNC_WINDOW_MAX = SYNC_INTERVAL * 11 / 10;

class SyncRandom : public mesh::RNG {
public:
	explicit SyncRandom(uint32_t seed) : state(seed) {}
	void random(uint8_t *out, size_t size) override
	{
		for (size_t i = 0; i < size; ++i) {
			state = state * 1664525 + 1013904223;
			out[i] = state >> 24;
		}
	}

private:
	uint32_t state;
};

} // namespace

TEST(bbs_sync_window, "ZTC-BBS-SYNC-008", "Rounds keep the interval and two hidden nodes that start together drift apart")
{
	using namespace bbs::sync;
	SyncRandom a{1}, b{2};
	for (int i = 0; i < 1000; ++i) {
		const uint32_t start = startMs(a);
		const uint32_t window = windowMs(180, a);
		CHECK(start >= 60000 && start < 300000);
		CHECK(window >= SYNC_WINDOW_MIN && window <= SYNC_WINDOW_MAX);
	}
	uint64_t at_a = 0, at_b = 0; // a power cut restarted both
	int together = 0, in_a_row = 0, worst = 0;
	for (int round = 0; round < 1000; ++round) {
		const uint64_t apart = at_a > at_b ? at_a - at_b : at_b - at_a;
		in_a_row = apart < 1000 ? in_a_row + 1 : 0;
		if (in_a_row) ++together;
		if (in_a_row > worst) worst = in_a_row;
		at_a += windowMs(180, a);
		at_b += windowMs(180, b);
	}
	CHECK(together <= 5 && worst <= 1); // the first round, and chance
}

TEST(bbs_sync_defers, "ZTC-BBS-SYNC-009", "A busy channel puts every round off one window and never stops one under way")
{
	using namespace bbs::sync;
	SyncRandom random{3};
	mt::ChannelUtil util;
	Timing timing{startMs(random), 0};
	uint32_t airtime = 0;
	int deferred = 0;
	uint64_t last = 0, quiet = 0, started = 0;
	// One second steps: 12% busy for two days, then 5%.
	for (uint64_t now = 0; !started && now < 4 * 86400000ULL; now += 1000) {
		const bool loaded = now < 2 * 86400000ULL;
		if (!loaded && !quiet) quiet = now;
		airtime += loaded ? 120 : 50;
		util.note(now, airtime);
		const bool busy = !util.below(now, BUSY_PERCENT);
		CHECK(timing.turn(timing.next, true, true, busy) == Turn::Go);
		switch (timing.turn(now, true, false, busy)) {
		case Turn::Wait:
			break;
		case Turn::Defer:
			CHECK(loaded && (!last || now - last >= SYNC_WINDOW_MIN));
			last = now;
			++deferred;
			timing.next = now + windowMs(180, random);
			break;
		case Turn::Go:
			started = now;
		}
	}
	CHECK(deferred >= 14 && deferred <= 18);
	CHECK(started >= quiet && started - quiet <= SYNC_WINDOW_MAX + 1000);
}

TEST(bbs_sync_absent_peer, "ZTC-BBS-SYNC-010", "Two links to an absent peer flood one discovery per window")
{
	using namespace bbs::sync;
	constexpr uint64_t TIMEOUT = 10 * 60000;
	SyncRandom random{4};
	Timing links[2] = {{startMs(random), 0}, {startMs(random), 0}};
	std::vector<uint64_t> floods;
	int active = -1;
	uint64_t deadline = 0;
	for (uint64_t now = 0; now < 7 * 86400000ULL; now += 1000) {
		if (active >= 0) {
			if (now < deadline) continue;
			links[active].next = now + windowMs(180, random);
			active = -1;
		}
		for (int i = 0; i < 2 && active < 0; ++i) {
			if (links[i].turn(now, false, false, false) != Turn::Go) continue;
			const uint64_t again = now + windowMs(180, random);
			for (auto& link : links) link.discover_after = again;
			floods.push_back(now);
			active = i;
			deadline = now + TIMEOUT;
		}
	}
	CHECK(floods.size() >= 48 && floods.size() <= 63);
	for (size_t i = 1; i < floods.size(); ++i) CHECK(floods[i] - floods[i - 1] >= SYNC_WINDOW_MIN);
	// A known route does not wait for the discovery window.
	CHECK(Timing({5, 900}).ready(true) == 5 && Timing({5, 900}).ready(false) == 900);
}

TEST(bbs_sync_route_delay, "ZTC-BBS-SYNC-011", "The answer to a flood starts after any forward of it has ended")
{
	using namespace bbs::sync;
	// Slot and airtime of a 56 byte forward: SF7/500 CR 4/5, SF7/62.5 CR 4/6, SF8/62.5 CR 4/8.
	const struct { uint32_t slot, airtime; bool fits_300; } radios[] = {{5, 33, true}, {12, 300, false}, {20, 673, false}};
	for (const auto& radio : radios) {
		for (float contention : {-1.0f, 12.0f, 64.0f}) {
			const uint32_t window = radio.slot * mesh::lbtBackoffSlots(contention);
			const uint32_t delay = routeDelayMs(window, radio.airtime);
			CHECK(delay >= 300);
			for (uint32_t draw = 0; draw < 64; ++draw) {
				CHECK(mesh::lbtBackoffDelayMs(window, radio.slot, draw) + radio.airtime <= delay);
			}
		}
		// MeshCore's 300 ms alone end before the last forward on both mesh presets.
		CHECK((radio.slot * LBT_BACKOFF_SLOTS + radio.airtime <= ROUTE_DELAY_MS) == radio.fits_300);
	}
	CHECK(routeDelayMs(60000, 60000) == UINT16_MAX);
}

TEST(bbs_sync_discover_restart, "ZTC-BBS-SYNC-012", "Restarting a pull on peer Discover clears stale paging and fragment state")
{
	using namespace bbs::sync;
	for (Op op : {Discover, Summary, Page, Post}) {
		Pull pull{};
		pull.link = 2;
		pull.op = op;
		pull.nonce = 0x123456789abcdefULL;
		pull.deadline = 999999;
		pull.cursor.counter = 42;
		pull.cursor.origin[0] = 0xaa;
		pull.keys[0].counter = 41;
		pull.count = PAGE_KEYS;
		pull.index = 1;
		pull.wanted = 0x3;
		pull.scanned = 8;
		pull.fragments.received = 12;
		pull.fragments.total = 40;
		pull.fragments.post[0] = 0x55;

		pull.restart(2);

		CHECK(pull.link == 2);
		CHECK(pull.op == Summary);
		CHECK(pull.nonce == 0);
		CHECK(pull.deadline == 0);
		CHECK(pull.cursor.counter == 0 && pull.cursor.origin[0] == 0);
		CHECK(pull.keys[0].counter == 0);
		CHECK(pull.count == 0 && pull.index == 0 && pull.wanted == 0 && pull.scanned == 0);
		CHECK(pull.fragments.received == 0 && pull.fragments.total == 0 && pull.fragments.post[0] == 0);
	}
}

TEST(bbs_shared_delete, "ZTC-BBS-SYNC-006", "Only the original author can withdraw a shared post and stale replicas cannot restore it")
{
	MemBackend b[3];
	bbs::BbsStore stores[3];
	const uint8_t id[bbs::SHARED_ID_SIZE] = {23};
	const uint8_t origin[32] = {1}, alice[32] = {4}, other[32] = {4, 1};
	const int board = bbs::SHARED_FIRST_ID;
	for (unsigned i = 0; i < 3; ++i) {
		uint8_t key[32] = {static_cast<uint8_t>(i + 1)};
		stores[i].setSharedOrigin(key);
		CHECK(stores[i].begin(&b[i], bbs::LANG_EN));
		CHECK(stores[i].addSharedBoard(id, "Shared") == board);
	}
	using I = bbs::BbsStore::Import;
	CHECK(stores[0].addPost(board, alice, "ana", "hello", 42) == 1);
	bbs::SharedKey keys[bbs::SHARED_POSTS];
	CHECK(stores[0].sharedKeys(board, keys) == 1 && !memcmp(keys[0].origin, origin, 32));
	bbs::SharedPost stale{};
	CHECK(stores[0].sharedGet(board, keys[0], stale) && !memcmp(stale.key.origin, origin, 32));
	CHECK(stores[1].sharedImport(board, stale) == I::Stored);
	CHECK(!stores[1].deletePost(board, 1, alice));
	CHECK(!stores[0].deletePost(board, 1, other));
	bbs::SharedPost forged{};
	forged.key = stale.key;
	forged.key.counter |= bbs::SHARED_DELETED;
	CHECK(stores[0].sharedImport(board, forged) == I::Unchanged);
	CHECK(stores[0].begin(&b[0], bbs::LANG_EN));
	b[0].fail_path = "boards/s128.dat";
	CHECK(!stores[0].deletePost(board, 1, alice));
	b[0].fail_path.clear();
	CHECK(stores[0].deletePost(board, 1, alice));
	CHECK(stores[0].sharedKeys(board, keys) == 1 && keys[0].deleted());
	CHECK(bbs::sync::wants(&stale.key, 1, keys[0]));
	CHECK(!bbs::sync::wants(keys, 1, stale.key));
	bbs::SharedPost marker{};
	CHECK(stores[0].sharedGet(board, keys[0], marker));
	uint8_t wire[bbs::sync::POST];
	size_t n = bbs::sync::encodePost(wire, marker);
	CHECK(n == 6);
	bbs::SharedPost decoded{};
	decoded.key = keys[0];
	CHECK(bbs::sync::decodePost(decoded, wire, n));
	CHECK(stores[1].sharedImport(board, decoded) == I::Stored);
	CHECK(stores[1].sharedGet(board, keys[0], marker));
	CHECK(stores[2].sharedImport(board, marker) == I::Stored);
	for (int i = 0; i < 3; ++i) {
		CHECK(stores[i].begin(&b[i], bbs::LANG_EN));
		CHECK(stores[i].sharedImport(board, stale) == I::Unchanged);
		bbs::BoardPost post;
		CHECK(!stores[i].getPost(board, 1, post));
		CHECK(stores[i].addPost(board, alice, "ana", "next", 43) == 2);
		CHECK(stores[i].sharedKeys(board, keys) == 2 && keys[0].counter == 2);
	}
}

TEST(bbs_probe_io_error, "ZTC-BBS-PROBE-001", "A probe I/O error fails begin without creating or overwriting files")
{
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_ES));
	const auto orig_users = backend.files["users.dat"];

	backend.probe_error_path = "users.dat";
	CHECK(!store.begin(&backend, bbs::LANG_ES));
	CHECK(std::string(store.failedFile()) == "users.dat");
	CHECK(backend.files["users.dat"] == orig_users);

	backend.probe_error_path = "mail.dat";
	CHECK(!store.begin(&backend, bbs::LANG_ES));
	CHECK(std::string(store.failedFile()) == "mail.dat");

	backend.probe_error_path = "boards/b1.dat";
	CHECK(!store.begin(&backend, bbs::LANG_ES));
	CHECK(std::string(store.failedFile()) == "boards/b1.dat");
}

TEST(bbs_repair_partial_and_aux, "ZTC-BBS-REPAIR-003", "Partial packed repair salvages valid leading posts, drops duplicates, and recovers auxiliary temp files")
{
	MemBackend backend;
	bbs::BbsStore store;
	uint8_t alice[32];
	makePub(0xAA, alice);
	CHECK(store.begin(&backend, bbs::LANG_ES));
	CHECK(store.addPost(1, alice, "Alice", "first", 100) == 1);
	const size_t after_first = backend.files["boards/b1.dat"].size();
	CHECK(store.addPost(1, alice, "Alice", "second", 101) == 2);

	// Truncate inside the second post: repair must salvage post 1 and trim the tail.
	backend.files["boards/b1.dat"].pop_back();
	unsigned verified = 0, repaired = 0;
	CHECK(store.repair(&backend, bbs::LANG_ES, verified, repaired));
	CHECK(verified == 1);
	CHECK(repaired == 1);
	CHECK(backend.files["boards/b1.dat"].size() == after_first);
	bbs::BoardPost post{};
	CHECK(store.getPost(1, 1, post));
	CHECK(std::string(post.text) == "first");
	CHECK(!store.getPost(1, 2, post));

	// Next sequence must advance past the prior high-water mark (3) without colliding.
	CHECK(store.addPost(1, alice, "Alice", "third", 102) == 3);

	// Duplicate seq in second record: keep first record, drop duplicate.
	const size_t first_end = after_first;
	auto &raw = backend.files["boards/b1.dat"];
	uint32_t dup_seq = 1;
	memcpy(raw.data() + first_end + offsetof(bbs::BoardPost, seq), &dup_seq, sizeof(dup_seq));
	CHECK(store.repair(&backend, bbs::LANG_ES, verified, repaired));
	CHECK(verified == 1 && repaired == 1);
	CHECK(raw.size() == first_end);

	// Corrupt header is preserved untouched and rejected.
	raw[0] ^= 0xFF;
	const auto bad_header = raw;
	CHECK(!store.repair(&backend, bbs::LANG_ES, verified, repaired));
	CHECK(backend.files["boards/b1.dat"] == bad_header);

	// Restore valid store and verify full-BBS auxiliary wall.dat.tmp recovery.
	MemBackend aux_backend;
	bbs::BbsStore aux_store;
	CHECK(aux_store.begin(&aux_backend, bbs::LANG_ES));
	CHECK(aux_backend.renameFile("wall.dat", "wall.dat.tmp"));
	CHECK(aux_store.repair(&aux_backend, bbs::LANG_ES, verified, repaired));
	CHECK(aux_backend.exists("wall.dat"));
	CHECK(!aux_backend.exists("wall.dat.tmp"));
}

TEST(bbs_post_reset_rejoin_shared, "ZTC-BBS-PUB-001", "A new publication nonce derives a distinct shared origin so a reset node can rejoin")
{
	MemBackend peer_b, reset_b;
	bbs::BbsStore peer, node;
	const uint8_t board_id[bbs::SHARED_ID_SIZE] = {42};
	const uint8_t peer_key[32] = {0x11};
	const uint8_t bbs_id[32] = {0x22};
	const uint8_t post_origin_v1[32] = {0x33};
	const uint8_t post_origin_v2[32] = {0x44};
	const uint8_t alice[32] = {0xAA};

	peer.setSharedOrigin(peer_key);
	CHECK(peer.begin(&peer_b, bbs::LANG_EN));
	const int b_peer = peer.addSharedBoard(board_id, "Commons");
	CHECK(b_peer == bbs::SHARED_FIRST_ID);

	node.setSharedOrigin(post_origin_v1);
	CHECK(node.begin(&reset_b, bbs::LANG_EN));
	const int b_node = node.addSharedBoard(board_id, "Commons");
	CHECK(b_node == bbs::SHARED_FIRST_ID);

	CHECK(node.addPost(b_node, alice, "ana", "before-reset", 10) == 1);
	bbs::SharedKey keys[bbs::SHARED_POSTS];
	CHECK(node.sharedKeys(b_node, keys) == 1);
	bbs::SharedPost old_post{};
	CHECK(node.sharedGet(b_node, keys[0], old_post));
	CHECK(peer.sharedImport(b_peer, old_post) == bbs::BbsStore::Import::Stored);

	// Simulate reset with fresh publication origin while retaining the board ID.
	MemBackend fresh_b;
	bbs::BbsStore rejoined;
	rejoined.setSharedOrigin(post_origin_v2);
	CHECK(rejoined.begin(&fresh_b, bbs::LANG_EN));
	CHECK(rejoined.addSharedBoard(board_id, "Commons") == bbs::SHARED_FIRST_ID);
	CHECK(rejoined.sharedImport(bbs::SHARED_FIRST_ID, old_post) == bbs::BbsStore::Import::Stored);
	CHECK(rejoined.addPost(bbs::SHARED_FIRST_ID, alice, "ana", "after-reset", 20) == 2);
	CHECK(rejoined.sharedKeys(bbs::SHARED_FIRST_ID, keys) == 2);
	bbs::SharedPost new_post{};
	CHECK(rejoined.sharedGet(bbs::SHARED_FIRST_ID, keys[0], new_post));
	CHECK(memcmp(bbs_id, post_origin_v2, sizeof(bbs_id)) != 0);
	CHECK(memcmp(new_post.key.origin, old_post.key.origin, 32) != 0);
	CHECK(peer.sharedImport(b_peer, new_post) == bbs::BbsStore::Import::Stored);
}

TEST(bbs_storage_guards, "ZTC-BBS-STOR-001", "Flash availability and external write fit helpers enforce bounds")
{
	CHECK(bbs::flashAvailable(false, false, false));
	CHECK(!bbs::flashAvailable(true, false, false));
	CHECK(!bbs::flashAvailable(false, true, false));
	CHECK(!bbs::flashAvailable(false, false, true));

	CHECK(!bbs::fitsExternalWrite(0, 4096 * 10, 16, 100));
	CHECK(!bbs::fitsExternalWrite(4096 * 10, 4096 * 10, 4096, 100));
	CHECK(!bbs::fitsExternalWrite(4096 * 8, 4096 * 10, 4096, 100));
	CHECK(bbs::fitsExternalWrite(4096 * 7, 4096 * 10, 4096, 4000));
	CHECK(!bbs::fitsExternalWrite(4096 * 7, 4096 * 10, 4096, 8192));
}

TEST(bbs_ota_compat_tag, "ZTC-OTA-001", "OTA compatibility scanner validates board and slot0 size across split chunks")
{
	const uint32_t expected_slot0 = 0x7c6000u;
	struct ztc_ota_tag good_tag = {
		{'Z', 'T', 'C', 'O', 'T', 'A', '1', ':'},
		{
			(uint8_t)(expected_slot0 & 0xffu),
			(uint8_t)((expected_slot0 >> 8) & 0xffu),
			(uint8_t)((expected_slot0 >> 16) & 0xffu),
			(uint8_t)((expected_slot0 >> 24) & 0xffu),
		},
		"heltec_wifi_lora32_v43",
	};

	std::vector<uint8_t> image(128, 0xA5);
	// Partial prefix before real tag must not confuse the scanner.
	image[10] = 'Z';
	image[11] = 'T';
	memcpy(image.data() + 30, &good_tag, sizeof(good_tag));

	// Feed 1 byte at a time to test boundary splitting.
	struct ztc_ota_scan_state st;
	ztc_ota_scan_init(&st, expected_slot0, "heltec_wifi_lora32_v43");
	for (uint8_t b : image) {
		ztc_ota_scan_feed(&st, &b, 1);
	}
	CHECK(st.result == ZTC_OTA_TAG_MATCH);

	// Wrong board must be rejected.
	ztc_ota_scan_init(&st, expected_slot0, "heltec_wifi_lora32_v3");
	ztc_ota_scan_feed(&st, image.data(), image.size());
	CHECK(st.result == ZTC_OTA_TAG_MISMATCH);

	// Wrong slot0 size must be rejected.
	ztc_ota_scan_init(&st, 0x3c6000u, "heltec_wifi_lora32_v43");
	ztc_ota_scan_feed(&st, image.data(), image.size());
	CHECK(st.result == ZTC_OTA_TAG_MISMATCH);

	// Legacy image without tag returns NONE (allowed with warning).
	std::vector<uint8_t> legacy(256, 0x5A);
	ztc_ota_scan_init(&st, expected_slot0, "heltec_wifi_lora32_v43");
	ztc_ota_scan_feed(&st, legacy.data(), legacy.size());
	CHECK(st.result == ZTC_OTA_TAG_NONE);
}

TEST(bbs_dynamic_wall_and_mail_limits, "ZTC-BBS-DYN-001", "Disk-backed packed wall rotates oldest; dynamic mail cap scales with volume and SysOp bypasses sender quota")
{
	MemBackend backend;
	// 128 KiB volume with 4 KiB blocks: 10% - 2*4 KiB = 4,915 B budget -> ~20 mail / ~30 wall entries.
	backend.capacity = 128 * 1024;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_ES));

	uint8_t alice[32], bob[32], carol[32];
	makePub(0x51, alice);
	makePub(0x52, bob);
	makePub(0x53, carol);

	// Wall: packed on disk, persists across reload, and rotates oldest when dynamic cap is reached.
	const size_t expected_wall_cap =
		(backend.capacity / 10 - 2 * 4096 - sizeof(bbs::FileHeader)) / sizeof(bbs::WallEntry);
	CHECK(expected_wall_cap > 0 && expected_wall_cap < (size_t)bbs::MAX_WALL);
	for (size_t i = 1; i <= expected_wall_cap + 3; ++i) {
		char msg[32];
		snprintf(msg, sizeof(msg), "w%u", (unsigned)i);
		CHECK(store.addWall(alice, "alice", msg, (uint32_t)(100 + i)) == i);
	}
	bbs::BbsStats st{};
	store.getStats(st);
	CHECK(st.wall == expected_wall_cap);
	// Packed wall.dat must be substantially smaller than fixed-size records.
	CHECK(backend.fileSize("wall.dat") < sizeof(bbs::FileHeader) + expected_wall_cap * sizeof(bbs::WallEntry) / 2);

	bbs::WallEntry page[4];
	int total = 0, pages = 0;
	CHECK(store.listWallPage(1, 2, page, total, pages) == 2);
	CHECK(total == (int)expected_wall_cap);
	CHECK(page[0].id == expected_wall_cap + 3);
	CHECK(page[1].id == expected_wall_cap + 2);

	// Reload from disk and verify wall state survives cleanly.
	bbs::BbsStore reloaded;
	CHECK(reloaded.begin(&backend, bbs::LANG_ES));
	reloaded.getStats(st);
	CHECK(st.wall == expected_wall_cap);

	// Dynamic mail cap + per-sender quota + SysOp bypass.
	const int expected_mail_cap =
		(int)((backend.capacity / 10 - 2 * 4096 - sizeof(bbs::FileHeader)) / sizeof(bbs::MailRecord));
	const int expected_quota = expected_mail_cap / 8 > 0 ? expected_mail_cap / 8 : 1;
	CHECK(expected_mail_cap > expected_quota && expected_mail_cap < bbs::MAX_MAIL);

	bbs::MailError err = bbs::MailError::None;
	for (int i = 0; i < expected_quota; ++i) {
		CHECK(reloaded.sendMail(alice, "alice", bob, "hi", (uint32_t)(200 + i), &err, false) > 0);
	}
	// Non-admin sender hits dynamic per-sender quota.
	CHECK(reloaded.sendMail(alice, "alice", bob, "extra", 250, &err, false) == 0);
	CHECK(err == bbs::MailError::Quota);
	// SysOp bypasses per-sender unread quota while still respecting total store capacity.
	CHECK(reloaded.sendMail(alice, "alice", bob, "sysop", 251, &err, true) > 0);
	CHECK(err == bbs::MailError::None);

	// Read one mail so it becomes eligible for oldest-read rotation once dynamic cap is reached.
	bbs::MailRecord read_rec{};
	CHECK(reloaded.readMail(bob, 1, read_rec));
	while ((int)reloaded.countUnreadMail(bob) + 1 < expected_mail_cap) {
		CHECK(reloaded.sendMail(carol, "carol", bob, "fill", 300, &err, true) > 0);
	}
	// Next mail rotates the oldest read mail (#1) and never evicts unread mail.
	CHECK(reloaded.sendMail(carol, "carol", bob, "rotate", 301, &err, true) > 0);
	CHECK(!reloaded.readMail(bob, 1, read_rec));
	// Now all slots hold unread mail -> store reports Full.
	CHECK(reloaded.sendMail(carol, "carol", bob, "overflow", 302, &err, true) == 0);
	CHECK(err == bbs::MailError::Full);
}

TEST(bbs_legacy_upgrade_migration, "ZTC-BBS-DYN-002", "Legacy fixed wall.dat and smaller users.dat migrate cleanly on begin() and repair()")
{
	MemBackend backend;
	uint8_t alice[32];
	makePub(0x61, alice);
	{
		bbs::BbsStore init;
		CHECK(init.begin(&backend, bbs::LANG_ES));
		CHECK(init.upsertUser(alice, "alice", bbs::LANG_ES, 500) >= 0);
		init.flushIfDirty();
	}

	// Simulate an older firmware with smaller MAX_USERS (e.g. half the current table).
	const uint16_t old_users = (uint16_t)(bbs::MAX_USERS / 2);
	std::vector<uint8_t>& ubuf = backend.files["users.dat"];
	bbs::FileHeader uhdr{};
	memcpy(&uhdr, ubuf.data(), sizeof(uhdr));
	uhdr.count = old_users;
	memcpy(ubuf.data(), &uhdr, sizeof(uhdr));
	ubuf.resize(sizeof(bbs::FileHeader) + (size_t)old_users * sizeof(bbs::UserRecord));

	// Simulate a legacy fixed-record wall.dat with 2 valid posts and 6 empty slots.
	bbs::FileHeader whdr{};
	whdr.magic = bbs::BbsStore::FILE_MAGIC;
	whdr.version = bbs::BbsStore::SCHEMA_VERSION;
	whdr.record_size = sizeof(bbs::WallEntry);
	whdr.count = 8;
	whdr.next_id = 3;
	std::vector<bbs::WallEntry> entries(8);
	for (auto& e : entries) e.clear();
	entries[0].valid = 1;
	entries[0].id = 1;
	entries[0].timestamp = 400;
	memcpy(entries[0].author_pub, alice, bbs::PUBKEY_LEN);
	snprintf(entries[0].author_name, sizeof(entries[0].author_name), "alice");
	snprintf(entries[0].text, sizeof(entries[0].text), "legacy wall one");
	entries[2].valid = 1;
	entries[2].id = 2;
	entries[2].timestamp = 401;
	memcpy(entries[2].author_pub, alice, bbs::PUBKEY_LEN);
	snprintf(entries[2].author_name, sizeof(entries[2].author_name), "alice");
	snprintf(entries[2].text, sizeof(entries[2].text), "legacy wall two");

	std::vector<uint8_t> raw_wall(sizeof(whdr) + entries.size() * sizeof(bbs::WallEntry));
	memcpy(raw_wall.data(), &whdr, sizeof(whdr));
	memcpy(raw_wall.data() + sizeof(whdr), entries.data(), entries.size() * sizeof(bbs::WallEntry));

	// Corrupt legacy wall.dat must be rejected untouched by both begin() and repair().
	MemBackend bad = backend;
	bad.files["wall.dat"] = raw_wall;
	bad.files["wall.dat"].resize(raw_wall.size() - 5);
	const std::vector<uint8_t> broken_copy = bad.files["wall.dat"];
	{
		bbs::BbsStore s;
		CHECK(!s.begin(&bad, bbs::LANG_ES));
		CHECK(bad.files["wall.dat"] == broken_copy);
		unsigned v = 0, r = 0;
		CHECK(!s.repair(&bad, bbs::LANG_ES, v, r));
		CHECK(bad.files["wall.dat"] == broken_copy);
	}

	// Valid legacy wall.dat + smaller users.dat succeed via repair() and begin().
	MemBackend via_repair = backend;
	via_repair.files["wall.dat"] = raw_wall;
	{
		bbs::BbsStore s;
		unsigned v = 0, r = 0;
		CHECK(s.repair(&via_repair, bbs::LANG_ES, v, r));
		CHECK(r >= 1 && v >= 2);
		bbs::WallEntry page[4];
		int tot = 0, pgs = 0;
		CHECK(s.listWallPage(1, 4, page, tot, pgs) == 2);
		CHECK(tot == 2 && std::string(page[0].text) == "legacy wall two");
		CHECK(s.findUserByHandle("alice") >= 0);
	}

	// Seamless upgrade on direct begin() without needing manual repair.
	backend.files["wall.dat"] = raw_wall;
	{
		bbs::BbsStore s;
		CHECK(s.begin(&backend, bbs::LANG_ES));
		bbs::WallEntry page[4];
		int tot = 0, pgs = 0;
		CHECK(s.listWallPage(1, 4, page, tot, pgs) == 2);
		CHECK(tot == 2 && std::string(page[1].text) == "legacy wall one");
		CHECK(s.addWall(alice, "alice", "post-mig", 500) == 3);
	}
}

TEST(ztc_bbs_sync_stack_001, "ZTC-BBS-SYNC-STACK-001",
     "sharedForEachKey/sharedPage/sharedWants match sharedKeys/wants") {
	MemBackend backend;
	bbs::BbsStore s;
	CHECK(s.begin(&backend, bbs::LANG_ES));
	uint8_t sid[bbs::SHARED_ID_SIZE];
	memset(sid, 0x42, sizeof(sid));
	int b = s.addSharedBoard(sid, "SyncStack");
	CHECK(b >= 128);
	const uint8_t board = static_cast<uint8_t>(b);

	uint8_t alice[bbs::PUBKEY_LEN]{}, bob[bbs::PUBKEY_LEN]{};
	memset(alice, 0x11, sizeof(alice));
	memset(bob, 0x22, sizeof(bob));

	for (int i = 1; i <= 5; ++i) {
		char msg[32];
		snprintf(msg, sizeof(msg), "post-%d", i);
		CHECK(s.addPost(board, alice, "alice", msg, 100 + i) > 0);
	}

	bbs::SharedKey all[bbs::SHARED_POSTS];
	int total = s.sharedKeys(board, all);
	CHECK(total == 5);

	std::vector<bbs::SharedKey> visited;
	auto cb = [](const bbs::SharedKey& k, void* ctx) {
		static_cast<std::vector<bbs::SharedKey>*>(ctx)->push_back(k);
	};
	CHECK(s.sharedForEachKey(board, cb, &visited));
	CHECK(visited.size() == 5);
	for (int i = 0; i < 5; ++i) {
		CHECK(bbs::compare(visited[i], all[i]) == 0);
	}

	bbs::SharedKey p1[2]{}, p2[2]{}, p3[2]{};
	CHECK(s.sharedPage(board, nullptr, p1, 2) == 2);
	CHECK(bbs::compare(p1[0], all[0]) == 0 && bbs::compare(p1[1], all[1]) == 0);
	CHECK(s.sharedPage(board, &p1[1], p2, 2) == 2);
	CHECK(bbs::compare(p2[0], all[2]) == 0 && bbs::compare(p2[1], all[3]) == 0);
	CHECK(s.sharedPage(board, &p2[1], p3, 2) == 1);
	CHECK(bbs::compare(p3[0], all[4]) == 0);

	CHECK(s.sharedWants(board, all[0]) == 0);
	bbs::SharedKey del = all[0];
	del.counter |= bbs::SHARED_DELETED;
	CHECK(s.sharedWants(board, del) == 1);

	bbs::SharedKey unseen = all[0];
	memcpy(unseen.origin, bob, bbs::PUBKEY_LEN);
	unseen.counter = all[0].counter + 10;
	CHECK(s.sharedWants(board, unseen) == 1);
}

namespace {

class FakeRoomBridge final : public bbs::RoomBridge {
public:
	bool available = true;
	uint8_t access = bbs::ACCESS_OPEN;
	uint8_t pubkey[bbs::PUBKEY_LEN]{};
	std::string name = "TestNode Room";
	std::string password = "secret";
	int fail_count = 0;
	std::vector<bbs::RoomPostView> posts;
	std::vector<bbs::RoomDirEntry> known_rooms;

	FakeRoomBridge() { memset(pubkey, 0xaa, sizeof(pubkey)); }

	bool getInfo(bbs::RoomInfo& out) const override {
		out = {};
		if (!available) return false;
		out.available = true;
		out.access = access;
		memcpy(out.pubkey, pubkey, bbs::PUBKEY_LEN);
		snprintf(out.name, sizeof(out.name), "%s", name.c_str());
		out.post_count = (uint16_t)posts.size();
		out.client_count = 2;
		return true;
	}

	bool canRead(const uint8_t*, bool session_authed, bool is_sysop) const override {
		if (!available) return false;
		if (is_sysop || access != bbs::ACCESS_PRIVATE) return true;
		return session_authed;
	}

	bool canPost(const uint8_t*, bool session_authed, bool is_sysop) const override {
		if (!available) return false;
		if (is_sysop || access == bbs::ACCESS_OPEN) return true;
		return session_authed;
	}

	bbs::RoomPostResult authenticate(const uint8_t*, const char* pw, uint32_t) override {
		if (!available) return bbs::RoomPostResult::RoomOff;
		if (fail_count >= 4) return bbs::RoomPostResult::RateLimited;
		if (pw && password == pw) {
			fail_count = 0;
			return bbs::RoomPostResult::Ok;
		}
		fail_count++;
		return bbs::RoomPostResult::AuthRequired;
	}

	int listPosts(uint32_t since_ts, int page, int per_page,
		      bbs::RoomPostView* out, int& total_out) const override {
		std::vector<bbs::RoomPostView> filtered;
		for (const auto& p : posts) {
			if (since_ts == 0 || p.timestamp > since_ts) filtered.push_back(p);
		}
		total_out = (int)filtered.size();
		if (filtered.empty() || per_page <= 0) return 0;
		if (since_ts == 0) {
			std::reverse(filtered.begin(), filtered.end());
		}
		int start = 0;
		if (!bbs::pageStart(since_ts > 0 ? 1 : page, per_page, (int)filtered.size(), start)) return 0;
		int got = 0;
		for (int i = start; i < (int)filtered.size() && got < per_page; ++i) {
			out[got++] = filtered[i];
		}
		return got;
	}

	bbs::RoomPostResult post(const uint8_t* pub, const char* handle, const char* text,
				  uint32_t& out_ts) override {
		if (!available) return bbs::RoomPostResult::RoomOff;
		if (!text || !text[0]) return bbs::RoomPostResult::InvalidText;
		bbs::RoomPostView v{};
		v.timestamp = posts.empty() ? 1000 : posts.back().timestamp + 10;
		memcpy(v.author_prefix, pub, 4);
		snprintf(v.author_name, sizeof(v.author_name), "%s", handle ? handle : "user");
		snprintf(v.text, sizeof(v.text), "%s", text);
		posts.push_back(v);
		out_ts = v.timestamp;
		return bbs::RoomPostResult::Ok;
	}

	int listKnownRooms(int page, int per_page, bbs::RoomDirEntry* out,
			   int& total_out) const override {
		total_out = (int)known_rooms.size();
		int start = 0;
		if (!bbs::pageStart(page, per_page, (int)known_rooms.size(), start)) return 0;
		int got = 0;
		for (int i = start; i < (int)known_rooms.size() && got < per_page; ++i) {
			out[got++] = known_rooms[i];
		}
		return got;
	}
};

}  // namespace

TEST(bbs_room_text_mode, "ZTC-BBS-ROOM-001",
     "TEXT mode /room, /say, /room info, /rooms, pagination, and null bridge work within 150B") {
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.default_lang = bbs::LANG_EN;
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);

	uint8_t alice[bbs::PUBKEY_LEN]{};
	memset(alice, 0x31, sizeof(alice));
	bbs::NodeSnapshot snap{};
	snap.clear();
	char reply[bbs::MAX_REPLY_BYTES + 1]{};
	bbs::NotifyEvent nev{};

	// Null bridge reports room off
	eng.handleMessage(alice, "alice", 100, "/room", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("off") != std::string::npos);

	FakeRoomBridge bridge;
	bbs::RoomDirEntry dir{};
	memset(dir.pubkey, 0x55, sizeof(dir.pubkey));
	snprintf(dir.name, sizeof(dir.name), "Ridge Room");
	dir.last_heard = 90;
	dir.hops = 2;
	bridge.known_rooms.push_back(dir);
	eng.setRoomBridge(&bridge);

	eng.handleMessage(alice, "alice", 110, "/say hello room", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "Posted to room.");
	eng.handleMessage(alice, "alice", 115, "/room post second msg", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "Posted to room.");
	eng.handleMessage(alice, "alice", 120, "/say third msg", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "Posted to room.");
	CHECK(bridge.posts.size() == 3);

	eng.handleMessage(alice, "alice", 125, "/room", snap, false, reply, sizeof(reply), nev);
	CHECK(strlen(reply) <= bbs::MAX_REPLY_BYTES);
	CHECK(std::string(reply).find("1/2") != std::string::npos);
	CHECK(std::string(reply).find("third msg") != std::string::npos);

	eng.handleMessage(alice, "alice", 130, "n", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("2/2") != std::string::npos);
	CHECK(std::string(reply).find("hello room") != std::string::npos);

	eng.handleMessage(alice, "alice", 135, "/room info", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("TestNode Room [open]") != std::string::npos);
	CHECK(std::string(reply).find("posts=3") != std::string::npos);

	eng.handleMessage(alice, "alice", 140, "/rooms", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("*TestNode Room") != std::string::npos);
	CHECK(std::string(reply).find("Ridge Room") != std::string::npos);
}

TEST(bbs_room_access_control, "ZTC-BBS-ROOM-002",
     "Virtual room access modes (readonly, private), /room pass, rate limit, and SysOp override") {
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.default_lang = bbs::LANG_EN;
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);

	FakeRoomBridge bridge;
	bridge.access = bbs::ACCESS_READ_ONLY;
	eng.setRoomBridge(&bridge);

	uint8_t bob[bbs::PUBKEY_LEN]{};
	memset(bob, 0x41, sizeof(bob));
	bbs::NodeSnapshot snap{};
	snap.clear();
	char reply[bbs::MAX_REPLY_BYTES + 1]{};
	bbs::NotifyEvent nev{};

	eng.handleMessage(bob, "bob", 100, "/say nope", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("Read-only") != std::string::npos);
	// SysOp bypasses read-only
	eng.handleMessage(bob, "bob", 105, "/say sysop ok", snap, true, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "Posted to room.");

	bridge.access = bbs::ACCESS_PRIVATE;
	eng.handleMessage(bob, "bob", 110, "/room", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("Private") != std::string::npos);

	// 4 bad passwords hit rate limit
	for (int i = 0; i < 4; ++i) {
		eng.handleMessage(bob, "bob", 112 + i, "/room pass wrong", snap, false, reply, sizeof(reply), nev);
		CHECK(std::string(reply) == "Invalid password.");
	}
	eng.handleMessage(bob, "bob", 120, "/room pass wrong", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("rate limit") != std::string::npos);

	bridge.fail_count = 0;
	eng.handleMessage(bob, "bob", 125, "/room pass secret", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "Access granted!");
	eng.handleMessage(bob, "bob", 130, "/say unlocked", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "Posted to room.");
}

TEST(bbs_room_b1_protocol, "ZTC-BBS-ROOM-003",
     "@B1: HELLO rm/rmpk, ROOM_INFO, ROOM_READ paged & since=, ROOM_POST, ROOM_AUTH, LIST:rooms") {
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.default_lang = bbs::LANG_EN;
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);

	FakeRoomBridge bridge;
	bridge.access = bbs::ACCESS_PRIVATE;
	bbs::RoomDirEntry dir{};
	memset(dir.pubkey, 0x77, sizeof(dir.pubkey));
	snprintf(dir.name, sizeof(dir.name), "Peak Room");
	dir.last_heard = 80;
	dir.hops = 1;
	bridge.known_rooms.push_back(dir);
	eng.setRoomBridge(&bridge);

	uint8_t alice[bbs::PUBKEY_LEN]{};
	memset(alice, 0x51, sizeof(alice));
	bbs::NodeSnapshot snap{};
	snap.clear();
	char reply[bbs::MAX_REPLY_BYTES + 1]{};
	bbs::NotifyEvent nev{};

	eng.handleMessage(alice, "alice", 100, "@B1:HELLO:1", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find(";rm=priv;rmpk=aaaaaaaaaaaa") != std::string::npos);

	eng.handleMessage(alice, "alice", 105, "@B1:ROOM_INFO:2", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("on=1;acc=priv;rd=0;wr=0") != std::string::npos);

	eng.handleMessage(alice, "alice", 110, "@B1:ROOM_READ:3:1", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:ERR:3:0/0:ROOM_AUTH");

	eng.handleMessage(alice, "alice", 115, "@B1:ROOM_AUTH:4:secret", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:OK:4:1/1:authed=1");

	eng.handleMessage(alice, "alice", 120, "@B1:ROOM_POST:5:first b1", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:OK:5:1/1:ts=1000");

	eng.handleMessage(alice, "alice", 125, "@B1:ROOM_POST:6:second b1", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:OK:6:1/1:ts=1010");

	eng.handleMessage(alice, "alice", 130, "@B1:ROOM_READ:7:s=1000", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:OK:7:1/1:1010@alice:second b1");

	eng.handleMessage(alice, "alice", 135, "@B1:LIST:8:rooms:1", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("L:aaaaaaaaaaaa:TestNode Room:0:0|R:777777777777:Peak Room:") != std::string::npos);
}

TEST(bbs_room_page_bounds, "ZTC-BBS-ROOM-004",
     "A page number from the network never indexes outside the list, and a page never drops an item") {
	int start = -1;
	CHECK(!bbs::pageStart(INT32_MAX, 2, 3, start));
	CHECK(!bbs::pageStart(1073741825, 4, 3, start));
	CHECK(!bbs::pageStart(3, 2, 3, start));
	CHECK(bbs::pageStart(2, 2, 3, start) && start == 2);
	CHECK(bbs::pageStart(-1, 2, 3, start) && start == 0);

	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.default_lang = bbs::LANG_EN;
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);
	FakeRoomBridge bridge;
	for (int i = 0; i < 2; i++) {
		bbs::RoomPostView v{};
		v.timestamp = 4000000000u + (uint32_t)i;
		memset(v.author_name, 'a' + i, bbs::HANDLE_MAX);
		memset(v.text, 'x', 60);
		bridge.posts.push_back(v);
		bbs::RoomDirEntry dir{};
		memset(dir.pubkey, 0x70 + i, sizeof(dir.pubkey));
		memset(dir.name, 'n', bbs::ROOM_NAME_MAX);
		dir.last_heard = 1;
		dir.hops = 63;
		bridge.known_rooms.push_back(dir);
	}
	bridge.name = std::string(bbs::ROOM_NAME_MAX, 'r');  /* the longest title */
	eng.setRoomBridge(&bridge);

	uint8_t alice[bbs::PUBKEY_LEN]{};
	memset(alice, 0x51, sizeof(alice));
	bbs::NodeSnapshot snap{};
	snap.clear();
	char reply[bbs::MAX_REPLY_BYTES + 1]{};
	bbs::NotifyEvent nev{};

	eng.handleMessage(alice, "alice", 4000000, "@B1:ROOM_READ:1:1", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find(std::string(bbs::HANDLE_MAX, 'a') + ":x") != std::string::npos);
	CHECK(std::string(reply).find(std::string(bbs::HANDLE_MAX, 'b') + ":x") != std::string::npos);

	eng.handleMessage(alice, "alice", 4000010, "/room", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find(std::string(bbs::HANDLE_MAX, 'a') + ": x") != std::string::npos);
	CHECK(std::string(reply).find(std::string(bbs::HANDLE_MAX, 'b') + ": x") != std::string::npos);

	eng.handleMessage(alice, "alice", 4000020, "@B1:LIST:2:rooms:4294967295", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("@B1:OK:2:2/2:R:717171717171:") == 0);

	eng.handleMessage(alice, "alice", 4000030, "@B1:ROOM_READ:3:4294967295", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:OK:3:65535/1:");

	eng.handleMessage(alice, "alice", 4000040, "/rooms", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("[aaaaaaaa]") != std::string::npos);
	CHECK(std::string(reply).find("[70707070]") != std::string::npos);
	CHECK(std::string(reply).find("[71717171]") != std::string::npos);
}

TEST(bbs_room_auth_revoked, "ZTC-BBS-ROOM-005",
     "Revoking the room logins ends /room pass and ROOM_AUTH") {
	MemBackend backend;
	bbs::BbsStore store;
	CHECK(store.begin(&backend, bbs::LANG_EN));
	bbs::Config cfg;
	bbs::init(cfg);
	cfg.default_lang = bbs::LANG_EN;
	bbs::BbsEngine eng;
	eng.begin(&store, &cfg);
	FakeRoomBridge bridge;
	bridge.access = bbs::ACCESS_PRIVATE;
	eng.setRoomBridge(&bridge);
	uint8_t alice[bbs::PUBKEY_LEN]{};
	memset(alice, 0x51, sizeof(alice));
	bbs::NodeSnapshot snap{};
	snap.clear();
	char reply[bbs::MAX_REPLY_BYTES + 1]{};
	bbs::NotifyEvent nev{};

	eng.handleMessage(alice, "alice", 100, "@B1:ROOM_AUTH:1:secret", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:OK:1:1/1:authed=1");
	eng.handleMessage(alice, "alice", 110, "@B1:ROOM_READ:2:1", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply).find("@B1:OK:2:") == 0);
	eng.revokeRoomAuth();
	eng.handleMessage(alice, "alice", 120, "@B1:ROOM_READ:3:1", snap, false, reply, sizeof(reply), nev);
	CHECK(std::string(reply) == "@B1:ERR:3:0/0:ROOM_AUTH");
}

TEST(bbs_modem_room_tunnel, "ZTC-BBS-MODEM-ROOM-001",
     "BbsModemFraming advertises MODEM_CAP_ROOM, permits plain text only for ADV_TYPE_ROOM, and encodes signed room pushes") {
	uint8_t self_buf[48]{};
	uint8_t pk6[6] = {1, 2, 3, 4, 5, 6};
	size_t n = bbs::encodeSelfInfo(self_buf, sizeof(self_buf), pk6, "Comp");
	CHECK(n == 13);
	CHECK(self_buf[12] == (bbs::MODEM_CAP_COMPANION | bbs::MODEM_CAP_ROOM));

	uint8_t tx[20]{};
	tx[0] = CMD_SEND_TXT_MSG;
	tx[1] = TXT_TYPE_PLAIN;
	CHECK(bbs::isRoomTextTunnelAllowed(tx, sizeof(tx), ADV_TYPE_ROOM));
	CHECK(!bbs::isRoomTextTunnelAllowed(tx, sizeof(tx), ADV_TYPE_CHAT));
	tx[1] = TXT_TYPE_CLI_DATA;
	CHECK(!bbs::isRoomTextTunnelAllowed(tx, sizeof(tx), ADV_TYPE_ROOM));

	uint8_t sender4[4] = {0xde, 0xad, 0xbe, 0xef};
	uint8_t msg[64]{};
	size_t mlen = bbs::encodeSignedMsg(msg, sizeof(msg), pk6, 1700000123u, sender4, "hi room");
	CHECK(mlen == 17 + 7);
	CHECK(msg[0] == PACKET_CONTACT_MSG_RECV);
	CHECK(memcmp(msg + 1, pk6, 6) == 0);
	CHECK(msg[7] == 0xff);
	CHECK(msg[8] == TXT_TYPE_SIGNED_PLAIN);
	CHECK(bbs::getLe32(msg + 9) == 1700000123u);
	CHECK(memcmp(msg + 13, sender4, 4) == 0);
	CHECK(memcmp(msg + 17, "hi room", 7) == 0);
}

TEST(bbs_paged_board, "ZTC-BBS-PAGE-001", "Packed posts beyond RAM survive paging, rotation, deletion, reboot and repair")
{
	MemBackend b;
	bbs::BbsStore store;
	CHECK(store.begin(&b, bbs::LANG_EN));
	const uint8_t alice[32] = {23};
	const unsigned n = 2 * bbs::MAX_POSTS_PER_BOARD + 3;
	for (unsigned i = 1; i <= n; ++i)
		CHECK(store.addPost(1, alice, "a", "x", i) == i);
	bool pinned = false;
	CHECK(store.togglePin(1, 1, pinned) && pinned);
	bbs::BoardPost page[2];
	int total = 0, pages = 0;
	CHECK(store.listPostsPage(1, 1, 2, page, total, pages) == 2);
	CHECK(total == (int)n && page[0].seq == 1 && page[1].seq == n);
	CHECK(store.listPostsPage(1, pages, 2, page, total, pages) == 1 && page[0].seq == 2);
	const auto scans = b.index_reads;
	CHECK(store.listPostsPage(1, pages - 1, 2, page, total, pages) == 2);
	CHECK(page[0].seq == 4 && page[1].seq == 3 && scans == b.index_reads);
	CHECK(store.listPostsPage(1, 1, 2, page, total, pages) == 2 && page[0].seq == 1);
	b.usage_percent = 90;
	CHECK(store.addPost(1, alice, "a", "y", n + 1) == n + 1);
	CHECK(!store.getPost(1, 2, page[0]));
	CHECK(store.deletePost(1, 3, alice));
	CHECK(store.addPost(1, alice, "a", "z", n + 2) == n + 2);
	bbs::BbsStore restored;
	unsigned verified, repaired;
	CHECK(restored.repair(&b, bbs::LANG_EN, verified, repaired));
	CHECK(restored.getBoard(0)->post_count == n);
	CHECK(restored.getPost(1, 1, page[0]) && page[0].pinned);
	CHECK(restored.getPost(1, 4, page[0]));
	CHECK(restored.getPost(1, n + 2, page[0]));

	// The last window starts with a duplicate, followed by a truncated tail.
	auto& raw = b.files.at("boards/b1.dat");
	size_t pos = sizeof(bbs::FileHeader);
	for (unsigned i = 0; i < 2 * bbs::MAX_POSTS_PER_BOARD; ++i) {
		bbs::PackedMessage<bbs::BoardPost> packed{};
		const size_t head = packed.prefix + 2;
		CHECK(pos + head <= raw.size());
		memcpy(&packed, raw.data() + pos, head);
		CHECK(packed.lengthsValid());
		pos += packed.size();
	}
	const uint32_t duplicate = 1;
	CHECK(pos + offsetof(bbs::BoardPost, seq) + sizeof(duplicate) < raw.size());
	memcpy(raw.data() + pos + offsetof(bbs::BoardPost, seq), &duplicate, sizeof(duplicate));
	raw.pop_back();
	const auto damaged = raw;
	CHECK(!restored.repair(&b, bbs::LANG_EN, verified, repaired));
	CHECK(raw == damaged);
}

TEST(bbs_repair_io_fault, "ZTC-BBS-PAGE-002", "A read error in a committed board must never truncate its tail")
{
	MemBackend b;
	bbs::BbsStore store;
	const uint8_t author[32] = {23};
	CHECK(store.begin(&b, bbs::LANG_EN));
	CHECK(store.addPost(1, author, "a", "first", 1) == 1);
	b.bad_post_offset = b.fileSize("boards/b1.dat");
	CHECK(store.addPost(1, author, "a", "second", 2) == 2);
	const auto original = b.files.at("boards/b1.dat");
	unsigned verified, repaired;
	CHECK(!store.repair(&b, bbs::LANG_EN, verified, repaired));
	CHECK(b.files.at("boards/b1.dat") == original);
	b.bad_post_offset = UINT32_MAX;
	CHECK(store.repair(&b, bbs::LANG_EN, verified, repaired));
	CHECK(verified == 2 && repaired == 0);
}

TEST(bbs_sync_turn_alternation, "ZTC-BBS-SYNC-013", "Replies and in-progress pulls alternate turns when both are ready")
{
	using bbs::sync::preferReply;
	CHECK(!preferReply(false, false, false));
	CHECK(!preferReply(false, true, false));
	CHECK(!preferReply(false, true, true));
	CHECK(preferReply(true, false, false));
	CHECK(preferReply(true, false, true));
	CHECK(preferReply(true, true, false));
	CHECK(!preferReply(true, true, true));
}

TEST(bbs_peer_slot, "ZTC-BBS-084", "With the peer table full a newcomer outlives the strangers heard before it, and whoever has written is not displaced by adverts")
{
	struct Peer {
		bool valid;
		uint32_t last_activity;
		uint32_t last_heard;
		char who;
	};
	Peer peers[4] = {};
	uint32_t now = 100;
	auto advert = [&](char who) { peers[bbs::peerSlot(peers, 4)] = {true, 0, now++, who}; };
	auto has = [&](char who) {
		for (const Peer& p : peers) {
			if (p.valid && p.who == who) return true;
		}
		return false;
	};
	for (char who : {'a', 'b', 'c', 'd'}) advert(who);
	CHECK(has('a') && has('b') && has('c') && has('d'));
	peers[0].last_activity = 5;
	advert('N');
	CHECK(has('N') && !has('b'));
	advert('x');
	CHECK(has('N') && !has('c'));
	advert('y');
	CHECK(has('N') && !has('d'));
	/* 'a' wrote once: no number of adverts takes its place. */
	for (int i = 0; i < 20; i++) advert('z');
	CHECK(has('a') && !has('N'));
	/* Everyone has written: the oldest message goes. */
	for (int i = 0; i < 4; i++) peers[i].last_activity = (uint32_t)(50 - i);
	CHECK(bbs::peerSlot(peers, 4) == 3);
}
