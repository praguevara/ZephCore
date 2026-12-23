#include "test.h"
#include "dispatcher_fixture.h"
#include <BaseChatMesh.h>
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>
#include <AdvertDataHelpers.h>
#include <helpers/ListCursor.h>

extern int (*test_mac_then_decrypt)(const uint8_t*, uint8_t*, const uint8_t*, int);

namespace {
struct Rng : mesh::RNG {
    void random(uint8_t *dest, size_t len) override { memset(dest, 0x42, len); }
};
struct Rtc : mesh::RTCClock {
    uint32_t now = 1700000000;
    uint32_t getCurrentTime() override { return now; }
    void setCurrentTime(uint32_t t) override { now = t; }
};
struct Tables : mesh::MeshTables {
    bool wasSeen(const mesh::Packet*) override { return false; }
    void markSeen(const mesh::Packet*) override {}
    void clear(const mesh::Packet*) override {}
};
struct ChatMesh : BaseChatMesh {
    ChatMesh(mesh::Radio& r, mesh::MillisecondClock& ms, mesh::RNG& rng, mesh::RTCClock& rtc,
             mesh::PacketManager& mgr, mesh::MeshTables& t) : BaseChatMesh(r, ms, rng, rtc, mgr, t) {}
    void onDiscoveredContact(ContactInfo&, bool, uint8_t, const uint8_t*) override {}
    ContactInfo* processAck(const uint8_t*) override { return nullptr; }
    void onContactPathUpdated(const ContactInfo&) override {}
    void onMessageRecv(const ContactInfo&, mesh::Packet*, uint32_t, const char*) override {}
    void onCommandDataRecv(const ContactInfo&, mesh::Packet*, uint32_t, const char*) override {}
    void onCLICommandRecv(const ContactInfo&, mesh::Packet*, uint32_t, const char*, char*) override {}
    void onSignedMessageRecv(const ContactInfo&, mesh::Packet*, uint32_t, const uint8_t*, const char*) override {}
    uint32_t calcFloodTimeoutMillisFor(uint32_t) const override { return 1000; }
    uint32_t calcDirectTimeoutMillisFor(uint32_t, uint8_t) const override { return 1000; }
    void onSendTimeout() override {}
    void onChannelMessageRecv(const mesh::GroupChannel&, mesh::Packet*, uint32_t, const char*) override {}
    uint8_t onContactRequest(const ContactInfo&, uint32_t, const uint8_t*, uint8_t, uint8_t*) override { return 0; }
    void onContactResponse(const ContactInfo&, const uint8_t*, uint8_t) override {}
    bool overwrite = true;
    int overwritten = 0;
    bool shouldOverwriteWhenFull() const override { return overwrite; }
    bool isMeshtasticContact(const ContactInfo& c) override { return c.sync_since != 0; }
    void onContactOverwrite(const uint8_t*) override { ++overwritten; }
    bool forward = false;
    bool allowPacketForward(const mesh::Packet*) override { return forward; }
};
struct ChatFixture {
    test_support::Clock clock;
    test_support::Radio radio;
    StaticPoolPacketManager pool;
    Rng rng;
    Rtc rtc;
    Tables tables;
    ChatMesh mesh{radio, clock, rng, rtc, pool, tables};
};
struct DualMesh : mesh::Mesh {
    mesh::LocalIdentity sec_id;
    DualMesh(mesh::Radio& r, mesh::MillisecondClock& ms, mesh::RNG& rng, mesh::RTCClock& rtc,
             mesh::PacketManager& mgr, mesh::MeshTables& t) : mesh::Mesh(r, ms, rng, rtc, mgr, t) {}
    const mesh::LocalIdentity* getSecondaryIdentity() const override { return &sec_id; }
    int searchPeersByHash(const uint8_t*) override { return 1; }
    void getPeerSharedSecret(uint8_t* s, int) override { memset(s, 1, PUB_KEY_SIZE); }
    int searchSecondaryPeersByHash(const uint8_t*) override { return 1; }
    void getSecondaryPeerSharedSecret(uint8_t* s, int) override { memset(s, 2, PUB_KEY_SIZE); }
};
}  // namespace

TEST(flood_full_path, "ZTC-CHAT-002", "A flood that already carries 63 one-byte hops is not forwarded") {
    ChatFixture f; f.mesh.forward = true;
    f.mesh.begin();
    // The hop count is six bits: appending to a full 63-hop path would set the hash-size bits.
    std::vector<uint8_t> raw(1 + 1 + 63 + 4, 0);
    raw[0] = uint8_t((PAYLOAD_TYPE_GRP_TXT << 2) | ROUTE_TYPE_FLOOD);
    raw[1] = 63;
    for (int i = 0; i < 63; ++i) raw[2 + i] = uint8_t(0x10 + i);
    f.radio.incoming.push_back(raw);
    f.mesh.loop();
    CHECK(f.pool.getOutboundTotal() == 0 && f.radio.attempts == 0 && f.pool.getFreeCount() == 32);
}

TEST(import_two_burst, "ZTC-CHAT-003", "A second import before the loop-back ran is refused and leaks no slot") {
    ChatFixture f;
    std::vector<uint8_t> advert(2 + 100, 0);   // an advert frame: key, timestamp, signature
    advert[0] = uint8_t((PAYLOAD_TYPE_ADVERT << 2) | ROUTE_TYPE_FLOOD);
    advert[3] = 0x11;
    CHECK(f.mesh.importContact(advert.data(), (uint8_t)advert.size()));
    CHECK(f.pool.getFreeCount() == 31);
    CHECK(!f.mesh.importContact(advert.data(), (uint8_t)advert.size()));
    CHECK(f.pool.getFreeCount() == 31);        // the pending one is still the only slot out
    f.mesh.loop();
    CHECK(f.pool.getFreeCount() == 32);        // and the loop-back returned it
}

TEST(direct_zero_hops, "ZTC-CHAT-004", "A direct packet with no recorded hops is not forwarded, so no hop is invented in the path it returns") {
    ChatFixture f; f.mesh.forward = true;
    uint8_t seed[SEED_SIZE]; memset(seed, 7, sizeof(seed));
    f.mesh.self_id.fromSeed(seed);
    f.mesh.begin();
    const uint8_t ours = f.mesh.self_id.pub_key[0];
    // Slots that carried a packet routed through us keep our hash as their first path byte,
    // so the hash match below would hold if the forwarding branch were entered at all.
    std::vector<mesh::Packet *> held;
    while (auto p = f.pool.allocNew()) { p->path[0] = ours; held.push_back(p); }
    for (auto p : held) f.pool.free(p);
    f.radio.incoming.push_back({uint8_t((PAYLOAD_TYPE_ACK << 2) | ROUTE_TYPE_DIRECT), 0, 1, 2, 3, 4});
    f.mesh.loop();
    CHECK(f.pool.getOutboundTotal() == 0 && f.radio.attempts == 0 && f.pool.getFreeCount() == 32);
}

TEST(secondary_mac_fail_once, "ZTC-CHAT-005", "A packet both identities fail to decrypt counts one MAC failure, not two") {
    static int calls = 0; calls = 0;
    struct ResetHook { ~ResetHook() { test_mac_then_decrypt = nullptr; } } reset;
    test_mac_then_decrypt = [](const uint8_t*, uint8_t*, const uint8_t*, int) { ++calls; return 0; };
    test_support::Clock clock; test_support::Radio radio; StaticPoolPacketManager pool;
    Rng rng; Rtc rtc; Tables tables;
    DualMesh mesh{radio, clock, rng, rtc, pool, tables};
    mesh.self_id.pub_key[0] = mesh.sec_id.pub_key[0] = 0x33;   // both 1-byte hashes match
    mesh.begin();
    for (int n = 0; n < mesh::MacFailThrottle::BUDGET; ++n) {
        std::vector<uint8_t> raw = {uint8_t((PAYLOAD_TYPE_TXT_MSG << 2) | ROUTE_TYPE_FLOOD), 0, 0x33, 0x44};
        raw.insert(raw.end(), 2 + 16, uint8_t(n));                // MAC + one cipher block
        radio.incoming.push_back(raw);
        mesh.loop();
    }
    CHECK(calls == 2 * mesh::MacFailThrottle::BUDGET);           // each identity tried every packet
    std::vector<uint8_t> raw = {uint8_t((PAYLOAD_TYPE_TXT_MSG << 2) | ROUTE_TYPE_FLOOD), 0, 0x33, 0x44};
    raw.insert(raw.end(), 2 + 16, 0x77);
    radio.incoming.push_back(raw);
    mesh.loop();
    CHECK(calls == 2 * mesh::MacFailThrottle::BUDGET);           // the budget is spent: no more decrypts
}

TEST(bbs_service_retention, "ZTC-CHAT-006", "Rooms and BBS contacts survive replacement until 72 hours after local reception")
{
	ChatFixture f;
	f.mesh.begin();
	ContactInfo c{};
	c.lastmod = f.rtc.now - 3 * 86400u + 1;
	for (unsigned i = 0; i < MAX_CONTACTS; ++i) {
		c.type = i % 4 == 0 ? ADV_TYPE_ROOM : ADV_TYPE_CHAT;
		strcpy(c.name, i % 4 == 1 ? "ZBBS-Hill" : i % 4 == 2 ? "Hill BBS [Priv]" : "Hill BBS [RO]");
		c.id.pub_key[0] = i + 1;
		CHECK(f.mesh.addContact(c));
	}
	c.type = ADV_TYPE_CHAT;
	strcpy(c.name, "new");
	CHECK(!f.mesh.addContact(c));
	f.rtc.now++;
	CHECK(f.mesh.addContact(c));
}

TEST(secret_cache, "ZTC-CHAT-007", "A contact's shared secret comes from the LRU cache: equal to X25519, kept while used, recomputed after eviction or a new own key") {
    uint8_t seed[SEED_SIZE];
    mesh::LocalIdentity self, other_self, peers[CONFIG_ZEPHCORE_SECRET_CACHE_SIZE + 1];
    memset(seed, 1, sizeof(seed)); self.fromSeed(seed);
    memset(seed, 2, sizeof(seed)); other_self.fromSeed(seed);
    for (int i = 0; i <= CONFIG_ZEPHCORE_SECRET_CACHE_SIZE; i++) { memset(seed, 10 + i, sizeof(seed)); peers[i].fromSeed(seed); }
    ContactInfo c{};
    auto secret_of = [&](const mesh::LocalIdentity &us, int i) {
        c.id = mesh::Identity(peers[i].pub_key);
        uint8_t expect[PUB_KEY_SIZE]; us.calcSharedSecret(expect, peers[i].pub_key);
        CHECK(memcmp(c.getSharedSecret(us), expect, PUB_KEY_SIZE) == 0);
    };
    for (int i = 0; i < CONFIG_ZEPHCORE_SECRET_CACHE_SIZE; i++) secret_of(self, i);
    uint32_t n = sharedSecretComputations();
    secret_of(self, 0);                                   // a hit, and now the most recent
    CHECK(sharedSecretComputations() == n);
    secret_of(self, CONFIG_ZEPHCORE_SECRET_CACHE_SIZE);   // replaces peer 1, the least recent
    CHECK(sharedSecretComputations() == n + 1);
    secret_of(self, 0);
    CHECK(sharedSecretComputations() == n + 1);
    secret_of(self, 1);
    CHECK(sharedSecretComputations() == n + 2);
    secret_of(other_self, 0);                             // a new own key empties the cache
    CHECK(sharedSecretComputations() == n + 3);
}

namespace {
ContactInfo numbered(int n, uint32_t heard, uint32_t mt_node = 0, uint8_t flags = 0) {
    ContactInfo c{};
    c.id.pub_key[0] = uint8_t(n);
    c.id.pub_key[1] = uint8_t(n >> 8);
    c.id.pub_key[2] = 0x5C;
    c.type = ADV_TYPE_CHAT;
    c.lastmod = heard;
    c.sync_since = mt_node;
    c.flags = flags;
    return c;
}
bool holds(ChatMesh &mesh, int n) {
    return mesh.lookupContactByPubKey(numbered(n, 0).id.pub_key, PUB_KEY_SIZE) != nullptr;
}
TEST(full_table_foreign_first, "ZTC-CHAT-008", "A full table drops the bridge contact heard longest ago, overwrite off included, and never a favourite") {
    ChatFixture f;
    f.mesh.overwrite = false;
    CHECK(f.mesh.addContact(numbered(1, 10)));              // oldest of all, MeshCore
    CHECK(f.mesh.addContact(numbered(2, 20, 7, 0x01)));     // oldest bridge contact, a favourite
    CHECK(f.mesh.addContact(numbered(3, 40, 8)));
    CHECK(f.mesh.addContact(numbered(4, 30, 9)));
    for (int i = 5; i <= MAX_CONTACTS; ++i) CHECK(f.mesh.addContact(numbered(i, 100)));
    CHECK(f.mesh.addContact(numbered(900, 200)));
    CHECK(!holds(f.mesh, 4) && holds(f.mesh, 900));
    CHECK(!f.mesh.addContact(numbered(901, 200, 11)));
    CHECK(holds(f.mesh, 3) && f.mesh.overwritten == 1);
    f.mesh.overwrite = true;
    CHECK(f.mesh.addContact(numbered(901, 200, 11)));
    CHECK(!holds(f.mesh, 3) && holds(f.mesh, 901));
    CHECK(holds(f.mesh, 1) && holds(f.mesh, 2));
    CHECK(f.mesh.overwritten == 2 && f.mesh.getNumContacts() == MAX_CONTACTS);
}

TEST(full_table_no_foreign, "ZTC-CHAT-009", "With no bridge contact to drop, a full table behaves as upstream: refused, or the oldest with overwrite on") {
    ChatFixture f;
    f.mesh.overwrite = false;
    for (int i = 1; i <= MAX_CONTACTS; ++i) CHECK(f.mesh.addContact(numbered(i, 100 + i)));
    CHECK(!f.mesh.addContact(numbered(900, 500)));
    CHECK(f.mesh.overwritten == 0);
    f.mesh.overwrite = true;
    CHECK(f.mesh.addContact(numbered(900, 500)));
    CHECK(!holds(f.mesh, 1) && holds(f.mesh, 900) && f.mesh.overwritten == 1);
}

TEST(dump_survives_removal, "ZTC-CHAT-010", "Removing a contact while the table is listed neither skips nor repeats another") {
    /* Remove slot `gone` when `sent` items are out; every other contact must go out once. */
    for (int gone = 0; gone < 5; ++gone) {
        for (int sent = 0; sent <= 5; ++sent) {
            ChatFixture f;
            for (int i = 1; i <= 5; ++i) CHECK(f.mesh.addContact(numbered(i, 100 + i)));
            ContactInfo c, removed;
            CHECK(f.mesh.getContactByIdx(gone, removed));
            std::vector<std::string> out;
            int next = 0, end = f.mesh.getNumContacts();
            auto step = [&]() {
                CHECK(f.mesh.getContactByIdx(next++, c));
                out.emplace_back((const char *)c.id.pub_key, PUB_KEY_SIZE);
            };
            while (next < sent) step();
            CHECK(f.mesh.removeContact(removed));
            listItemRemoved(gone, next, end);
            while (next < end) step();
            CHECK(next == end && end == 4);
            CHECK((int)out.size() == (gone < sent ? 5 : 4));
            std::sort(out.begin(), out.end());
            CHECK(std::unique(out.begin(), out.end()) == out.end());
        }
    }
    int next = 3, end = 3;
    listItemRemoved(3, next, end);  /* added after the listing began */
    CHECK(next == 3 && end == 3);
    next = 4;                       /* past the end: only the closing frame is left */
    listItemRemoved(0, next, end);
    CHECK(next == 3 && end == 2);
}
}  // namespace
