// RAW_CUSTOM through a repeater, with and without the firmware hook (ADR 0022).
//
// This file is compiled twice: into zephcore_unit (stock Mesh.cpp) and into zephcore_meshfw_unit
// (CONFIG_ZEPHCORE_MESHFW, with onRawDataHeard). Both must produce the same pinned transcript: every
// byte sent, every packet delivered and every look at or change of the duplicate table, in order.
#include "dispatcher_fixture.h"
#include <mesh/Mesh.h>
#include "hash_capture.h"
#include <cstring>
#include <iostream>
#include <set>

using namespace test_support;

namespace {
struct Rng : mesh::RNG {
    uint32_t state = 7;
    void random(uint8_t *d, size_t n) override { while (n--) *d++ = uint8_t(nextRandom(state) >> 24); }
};
struct Rtc : mesh::RTCClock {
    uint32_t getCurrentTime() override { return 1800000000; }
    void setCurrentTime(uint32_t) override {}
};
// Keyed by what the packet hash is computed over: the host build's sha256 returns a constant
// (hash_capture.cpp), with which every packet after the first would count as seen.
struct Tables : mesh::MeshTables {
    std::string *log;
    std::set<std::vector<uint8_t>> seen;
    static std::vector<uint8_t> key(const mesh::Packet *p) {
        uint8_t h[MAX_HASH_SIZE];
        p->calculatePacketHash(h);
        return hash_input;
    }
    bool wasSeen(const mesh::Packet *p) override {
        bool r = seen.count(key(p)) != 0; *log += r ? "S1 " : "S0 "; return r;
    }
    void markSeen(const mesh::Packet *p) override { seen.insert(key(p)); *log += "M "; }
    void clear(const mesh::Packet *p) override { seen.erase(key(p)); *log += "C "; }
};
struct Node : mesh::Mesh {
    std::string *log;
    bool forward = true;
    std::vector<std::vector<uint8_t>> heard;
    Node(mesh::Radio& r, mesh::MillisecondClock& ms, mesh::RNG& rng, mesh::RTCClock& rtc, mesh::PacketManager& mgr,
         mesh::MeshTables& t) : mesh::Mesh(r, ms, rng, rtc, mgr, t) {}
    bool allowPacketForward(const mesh::Packet *) override { *log += "A "; return forward; }
    void onRawDataRecv(mesh::Packet *p) override { *log += "R" + std::to_string(p->payload_len) + " "; }
#ifdef CONFIG_ZEPHCORE_MESHFW
    void onRawDataHeard(const mesh::Packet *p) override {
        heard.emplace_back(p->payload, p->payload + p->payload_len);
    }
#endif
};
struct Rig {
    std::string log;
    Clock clock;
    Radio radio;
    Rng rng;
    Rtc rtc;
    StaticPoolPacketManager pool;
    Tables tables;
    Node node{radio, clock, rng, rtc, pool, tables};
    Rig() {
        auto p = pool.allocNew(); CHECK(p != nullptr); pool.free(p);
        tables.log = node.log = &log;
        for (int i = 0; i < PUB_KEY_SIZE; i++) node.self_id.pub_key[i] = uint8_t(0x40 + i);
        node.begin();
    }
    void hear(uint8_t header, uint8_t path_len, std::vector<uint8_t> path, std::vector<uint8_t> payload) {
        std::vector<uint8_t> raw{header};
        if ((header & 3) == ROUTE_TYPE_TRANSPORT_DIRECT || (header & 3) == ROUTE_TYPE_TRANSPORT_FLOOD) {
            raw.insert(raw.end(), {1, 2, 3, 4});
        }
        raw.push_back(path_len);
        raw.insert(raw.end(), path.begin(), path.end());
        raw.insert(raw.end(), payload.begin(), payload.end());
        radio.incoming.push_back(raw);
        size_t before = radio.sent.size();
        node.loop();
        for (int i = 0; i < 20; i++) {
            clock.now += 500;
            if (radio.active) radio.completion = true;
            node.loop();
        }
        static const char hex[] = "0123456789abcdef";
        for (; before < radio.sent.size(); before++) {
            log += "T";
            for (uint8_t b : radio.sent[before]) { log += hex[b >> 4]; log += hex[b & 15]; }
            log += " ";
        }
        log += "| ";
    }
};
const uint8_t RAW_D = (PAYLOAD_TYPE_RAW_CUSTOM << 2) | ROUTE_TYPE_DIRECT;
const uint8_t RAW_TD = (PAYLOAD_TYPE_RAW_CUSTOM << 2) | ROUTE_TYPE_TRANSPORT_DIRECT;
const uint8_t RAW_F = (PAYLOAD_TYPE_RAW_CUSTOM << 2) | ROUTE_TYPE_FLOOD;
const uint8_t TXT_D = (PAYLOAD_TYPE_TXT_MSG << 2) | ROUTE_TYPE_DIRECT;

void script(Rig &r) {
    r.hear(RAW_D, 0, {}, {0xD4, 1, 9});                                // zero hop
    r.hear(RAW_D, 0, {}, {0xD4, 1, 9});                                // the same again
    r.hear(RAW_D, 2, {0x40, 0x99}, {0xD4, 2, 9, 9});                   // I am the next hop
    r.hear(RAW_D, 2, {0x40, 0x99}, {0xD4, 2, 9, 9});                   // heard twice
    r.hear(RAW_D, 1, {0x40}, {0xD4, 3});                               // I am the last hop
    r.hear(RAW_D, 2, {0x77, 0x40}, {0xD4, 4});                         // for another next hop
    r.hear(RAW_D, 0x42, {0x40, 0x41, 0x50, 0x51}, {0xD4, 5});          // two-byte hashes, me next
    r.hear(RAW_D, 0x41, {0x40, 0x42}, {0xD4, 6});                      // two-byte hash of somebody else
    r.hear(RAW_TD, 1, {0x40}, {0xD4, 7});                              // with transport codes
    r.hear(RAW_F, 0, {}, {0xD4, 8});                                   // flooded raw data goes nowhere
    r.hear(TXT_D, 1, {0x40}, {0x11, 0x22, 1, 2, 3, 4});                // another type, relayed
    r.node.forward = false;
    r.hear(RAW_D, 1, {0x40}, {0xD4, 9});                               // relaying switched off
}
const char EXPECT[] =
    "S0 M R3 | "
    "S1 | "
    "A S0 M T3e0199d4020909 | "
    "A S1 | "
    "A S0 M T3e00d403 | "
    "| "
    "A S0 M T3e415051d405 | "
    "| "
    "A S0 M T3f0102030400d407 | "
    "| "
    "A S0 M T0a00112201020304 | "
    "A | ";
}

#ifdef CONFIG_ZEPHCORE_MESHFW
#define ID(n) "UNIT-RAWFWD-HOOK-" n
#else
#define ID(n) "UNIT-RAWFWD-" n
#endif

TEST(raw_forward_transcript, ID("001"), "RAW_CUSTOM is relayed, dropped and recorded the same with and without the firmware hook") {
    Rig r;
    script(r);
    if (r.log != EXPECT) std::cerr << r.log << "\n";
    CHECK(r.log == EXPECT);
}

#ifdef CONFIG_ZEPHCORE_MESHFW
TEST(raw_heard_before_routing, ID("002"), "Every Direct RAW_CUSTOM reaches the hook unchanged, whoever the next hop is; other packets do not") {
    Rig r;
    script(r);
    std::vector<std::vector<uint8_t>> want = {{0xD4, 1, 9}, {0xD4, 1, 9}, {0xD4, 2, 9, 9}, {0xD4, 2, 9, 9}, {0xD4, 3},
                                              {0xD4, 4}, {0xD4, 5}, {0xD4, 6}, {0xD4, 7}, {0xD4, 9}};
    CHECK(r.node.heard == want);
}
#endif
