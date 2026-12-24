#include "test.h"
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>
#include <helpers/ContactChange.h>
#include <helpers/meshtastic/MtBridge.h>
#include <helpers/meshtastic/MtPolicy.h>
#include <helpers/meshtastic/MtNodeInfo.h>
#include <helpers/meshtastic/MtDiscriminate.h>
#include <helpers/meshtastic/MtConfig.h>
#include <helpers/meshtastic/MtFirewall.h>
#include <helpers/meshtastic/MtZeroHop.h>
#include <helpers/meshtastic/MtKeyCache.h>
#include <helpers/meshtastic/MtText.h>
#include <helpers/meshtastic/MtTrace.h>
#include <adapters/datastore/MtKeyFile.h>
#include <mesh/ContentionTracker.h>
#include <mesh/Packet.h>

using namespace mt;

namespace {

// Independent AES-128 block encryption (FIPS-197), so the cipher tests do not
// depend on the production PSA wrapper.
const uint8_t kSbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16};

uint8_t xtime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1b : 0)); }

// Key of 16 (AES-128) or 32 (AES-256) bytes.
void refAesKeyed(const uint8_t* key, int key_len, const uint8_t in[16], uint8_t out[16]) {
    const int nk = key_len / 4, rounds = nk + 6, total = 16 * (rounds + 1);
    uint8_t rk[240];
    std::memcpy(rk, key, (size_t)key_len);
    uint8_t rcon = 1;
    for (int i = key_len; i < total; i += 4) {
        uint8_t t[4] = {rk[i - 4], rk[i - 3], rk[i - 2], rk[i - 1]};
        if ((i / 4) % nk == 0) {
            uint8_t a = t[0];
            t[0] = (uint8_t)(kSbox[t[1]] ^ rcon); t[1] = kSbox[t[2]]; t[2] = kSbox[t[3]]; t[3] = kSbox[a];
            rcon = xtime(rcon);
        } else if (nk > 6 && (i / 4) % nk == 4) {
            for (int j = 0; j < 4; j++) t[j] = kSbox[t[j]];
        }
        for (int j = 0; j < 4; j++) rk[i + j] = (uint8_t)(rk[i - key_len + j] ^ t[j]);
    }
    uint8_t s[16];
    for (int i = 0; i < 16; i++) s[i] = (uint8_t)(in[i] ^ rk[i]);
    for (int round = 1; round <= rounds; round++) {
        uint8_t t[16];
        for (int i = 0; i < 16; i++) t[i] = kSbox[s[i]];
        uint8_t u[16];  // ShiftRows
        for (int c = 0; c < 4; c++)
            for (int r = 0; r < 4; r++) u[c * 4 + r] = t[((c + r) % 4) * 4 + r];
        if (round < rounds) {
            for (int c = 0; c < 4; c++) {
                uint8_t* p = &u[c * 4];
                uint8_t a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
                p[0] = (uint8_t)(xtime(a0) ^ (xtime(a1) ^ a1) ^ a2 ^ a3);
                p[1] = (uint8_t)(a0 ^ xtime(a1) ^ (xtime(a2) ^ a2) ^ a3);
                p[2] = (uint8_t)(a0 ^ a1 ^ xtime(a2) ^ (xtime(a3) ^ a3));
                p[3] = (uint8_t)((xtime(a0) ^ a0) ^ a1 ^ a2 ^ xtime(a3));
            }
        }
        for (int i = 0; i < 16; i++) s[i] = (uint8_t)(u[i] ^ rk[round * 16 + i]);
    }
    std::memcpy(out, s, 16);
}

bool refAes(const uint8_t* key, size_t key_len, const uint8_t in[16], uint8_t out[16]) { refAesKeyed(key, (int)key_len, in, out); return true; }
bool refAes256(const uint8_t key[32], const uint8_t in[16], uint8_t out[16]) { refAesKeyed(key, 32, in, out); return true; }

// Independent SHA-256 (FIPS 180-4), one shot.
void refSha256(const uint8_t* msg, size_t len, uint8_t out[32]) {
    static const uint32_t k[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
    uint32_t h[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    std::vector<uint8_t> m(msg, msg + len);
    m.push_back(0x80);
    while (m.size() % 64 != 56) m.push_back(0);
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 7; i >= 0; i--) m.push_back((uint8_t)(bits >> (8 * i)));
    auto rotr = [](uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };
    for (size_t off = 0; off < m.size(); off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; i++)
            w[i] = ((uint32_t)m[off + 4 * i] << 24) | ((uint32_t)m[off + 4 * i + 1] << 16) |
                   ((uint32_t)m[off + 4 * i + 2] << 8) | m[off + 4 * i + 3];
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++) {
            uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < 4; j++) out[4 * i + j] = (uint8_t)(h[i] >> (24 - 8 * j));
}

const uint8_t kDefaultKey[16] = {0xd4, 0xf1, 0xbb, 0x3a, 0x20, 0x29, 0x07, 0x59,
                                 0xf0, 0xbc, 0xff, 0xab, 0xcf, 0x4e, 0x69, 0x01};

const ChannelKey kDefaultChannelKey = {{0xd4, 0xf1, 0xbb, 0x3a, 0x20, 0x29, 0x07, 0x59,
                                        0xf0, 0xbc, 0xff, 0xab, 0xcf, 0x4e, 0x69, 0x01}, 16};

ChannelKey expanded(const uint8_t* psk, size_t len) {
    ChannelKey key;
    CHECK(expandPsk(psk, len, key));
    return key;
}

struct Capture : Sink {
    struct Text { uint8_t ch; uint32_t from, to; std::string text; uint8_t hops; };
    std::vector<Text> texts;
    std::vector<std::pair<uint32_t, uint32_t>> ids;  // (packet id, reply id) per text
    std::vector<std::pair<uint32_t, User>> users;
    std::vector<std::pair<uint32_t, Position>> positions;
    void onText(uint8_t ch, uint32_t from, uint32_t to, uint32_t id, uint32_t reply, const char* t, size_t n, int8_t, uint8_t hops, uint8_t) override {
        ids.push_back({id, reply});
        texts.push_back({ch, from, to, std::string(t, n), hops});
    }
    void onNodeInfo(uint32_t from, const User& u) override { users.push_back({from, u}); }
    void onPosition(uint32_t from, const Position& p) override { positions.push_back({from, p}); }
    struct Direct { uint32_t from, id, reply; bool want_ack; std::string text; uint8_t ack_hops; };
    std::vector<Direct> directs;
    std::vector<std::pair<uint32_t, std::vector<uint8_t>>> keys;  // known peer keys
    bool delivers = true;  // false: no contact can hold the sender
    bool onDirectText(uint32_t from, uint32_t id, uint32_t reply, bool want_ack, const char* t, size_t n, int8_t, uint8_t,
                      uint8_t ack_hops) override {
        if (!delivers) return false;
        directs.push_back({from, id, reply, want_ack, std::string(t, n), ack_hops});
        return true;
    }
    struct Ack { uint32_t from, id, reason; };
    std::vector<Ack> acks;
    std::vector<std::pair<uint32_t, uint32_t>> repeats;  // (from, packet id) of a frame it already took
    std::vector<std::pair<uint32_t, uint32_t>> acks_for_ack;  // (from, request id)
    std::vector<NodeInfoAsk> asks;
    std::vector<Nak> naks;
    void onAck(uint32_t from, uint32_t id, uint32_t reason) override { acks.push_back({from, id, reason}); }
    void onDirectRepeat(uint32_t from, uint32_t id) override { repeats.push_back({from, id}); }
    void onAckForAck(uint32_t from, uint32_t id) override { acks_for_ack.push_back({from, id}); }
    void onNodeInfoRequest(const NodeInfoAsk& ask) override {
        asks.push_back(ask);
    }
    void onNakDue(const Nak& nak) override { naks.push_back(nak); }
    std::vector<TraceAsk> traces;
    void onTraceRequest(const TraceAsk& ask) override { traces.push_back(ask); }
    std::vector<TraceAnswer> trace_answers;
    void onTraceAnswer(const TraceAnswer& a) override { trace_answers.push_back(a); }
    std::vector<PositionAsk> position_asks;
    void onPositionRequest(const PositionAsk& ask) override { position_asks.push_back(ask); }
    bool peerKey(uint32_t node, uint8_t key[32]) override {
        for (auto& k : keys) if (k.first == node) { std::memcpy(key, k.second.data(), 32); return true; }
        return false;
    }
};

}  // namespace

TEST(mt_aes_reference, "UNIT-MT-001", "Reference AES-128 matches the FIPS-197 vector") {
    uint8_t key[16], in[16], out[16];
    for (int i = 0; i < 16; i++) { key[i] = (uint8_t)i; in[i] = (uint8_t)(i * 0x11); }
    refAes(key, 16, in, out);
    const uint8_t expect[16] = {0x69,0xc4,0xe0,0xd8,0x6a,0x7b,0x04,0x30,0xd8,0xcd,0xb7,0x80,0x70,0xb4,0xc5,0x5a};
    CHECK(std::memcmp(out, expect, 16) == 0);
}

TEST(mt_channel_key_hash, "UNIT-MT-002", "Default key variants and the LongFast channel hash") {
    const uint8_t one = 1, two = 2, zero = 0;
    ChannelKey key = expanded(&one, 1);
    CHECK(key.len == 16 && std::memcmp(key.bytes, kDefaultKey, 16) == 0);
    key = expanded(&two, 1);
    CHECK(key.len == 16 && key.bytes[15] == 0x02 && std::memcmp(key.bytes, kDefaultKey, 15) == 0);
    const ChannelKey clear = expanded(&zero, 1);
    CHECK(clear.len == 0);
    uint8_t own[32];
    for (int i = 0; i < 32; i++) own[i] = (uint8_t)(0xA0 + i);
    key = expanded(own, 16);
    CHECK(key.len == 16 && std::memcmp(key.bytes, own, 16) == 0);
    key = expanded(own, 32);
    CHECK(key.len == 32 && std::memcmp(key.bytes, own, 32) == 0);
    CHECK(!expandPsk(own, 7, key) && !expandPsk(own, 31, key) && !expandPsk(own, 0, key));
    // Meshtastic's default channel: "LongFast" with the default key hashes to 8.
    CHECK(channelHash("LongFast", kDefaultChannelKey) == 0x08);
    CHECK(channelHash("SFNarrow", kDefaultChannelKey) == 0x20);  // value in meshtacore keys-core.js
    CHECK(channelHash("AB", clear) == (uint8_t)('A' ^ 'B'));
}

TEST(mt_aes256_channel, "UNIT-MT-100", "A 32 byte key runs the channel cipher and hash on AES-256, and its first 16 bytes do not open the channel") {
    uint8_t psk[32];
    for (int i = 0; i < 32; i++) psk[i] = (uint8_t)i;
    // FIPS-197 C.3.
    uint8_t in[16], out[16];
    for (int i = 0; i < 16; i++) in[i] = (uint8_t)(i * 0x11);
    refAes(psk, 32, in, out);
    const uint8_t fips[16] = {0x8e,0xa2,0xb7,0xca,0x51,0x67,0x45,0xbf,0xea,0xfc,0x49,0x90,0x4b,0x49,0x60,0x89};
    CHECK(std::memcmp(out, fips, 16) == 0);
    // openssl enc -aes-256-ctr with the IV of id 0x01020304 from 0xAABBCCDD.
    const ChannelKey key = expanded(psk, 32);
    std::string text = "Meshtastic AES-256 channel";
    std::vector<uint8_t> data(text.begin(), text.end());
    CHECK(ctrCrypt(refAes, key, 0xAABBCCDDu, 0x01020304u, data.data(), data.size()));
    const uint8_t sealed[26] = {0x7d,0xcf,0x11,0x6c,0xa2,0xe5,0xeb,0x3a,0x8d,0x32,0xa1,0x66,0xd9,
                                0x31,0x25,0xe7,0xed,0xbe,0x7d,0xd9,0x41,0x4b,0x95,0x31,0xf0,0xcd};
    CHECK(data.size() == sizeof(sealed) && std::memcmp(data.data(), sealed, sizeof(sealed)) == 0);
    CHECK(channelHash("Private", key) == 0x4d);

    Bridge a(refAes), b(refAes), half(refAes);
    a.setSelf(0xA1A1A1A1u, "a", "A", 1);
    b.setSelf(0xB2B2B2B2u, "b", "B", 2);
    half.setSelf(0xC3C3C3C3u, "c", "C", 3);
    CHECK(a.setChannel(1, "Private", psk, 32) && b.setChannel(2, "Private", psk, 32));
    CHECK(half.setChannel(2, "Private", psk, 16));
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len = 0;
    const size_t n = a.buildText(1, kBroadcast, "secreto", 7, frame, sizeof(frame));
    Header h;
    CHECK(n > 0 && parseHeader(frame, n, h) && h.channel == 0x4d);
    Capture heard, missed;
    CHECK(b.handleFrame(frame, n, 0, heard, relay, &relay_len) == RX_HANDLED);
    CHECK(heard.texts.size() == 1 && heard.texts[0].text == "secreto" && heard.texts[0].ch == 2);
    CHECK(half.handleFrame(frame, n, 0, missed, relay, &relay_len) == RX_NOT_MESHTASTIC && missed.texts.empty());
}

TEST(mt_header, "UNIT-MT-003", "Header fields, flag bits and bounds") {
    uint8_t raw[16];
    Header h = {0x11223344u, 0xAABBCCDDu, 0x01020304u, (uint8_t)(0x63 | 0x08), 0x08, 0x00, 0x7E};
    writeHeader(h, raw);
    const uint8_t expect[16] = {0x44,0x33,0x22,0x11, 0xDD,0xCC,0xBB,0xAA, 0x04,0x03,0x02,0x01, 0x6B,0x08,0x00,0x7E};
    CHECK(std::memcmp(raw, expect, 16) == 0);
    Header g;
    CHECK(parseHeader(raw, 16, g));
    CHECK(g.to == h.to && g.from == h.from && g.id == h.id && g.channel == 8 && g.relay == 0x7E);
    CHECK(g.hopLimit() == 3 && g.hopStart() == 3 && g.wantAck());
    CHECK(!parseHeader(raw, 15, g));
}

TEST(mt_ctr, "UNIT-MT-004", "CTR keystream layout, counter carry and round trip") {
    uint32_t from = 0xAABBCCDDu, id = 0x01020304u;
    std::vector<uint8_t> z(48, 0);
    ctrCrypt(refAes, kDefaultChannelKey, from, id, z.data(), z.size());
    // Independent keystream: block n of AES(key, id64 LE | from LE | n big endian).
    for (uint32_t n = 0; n < 3; n++) {
        uint8_t ctr[16] = {0x04,0x03,0x02,0x01, 0,0,0,0, 0xDD,0xCC,0xBB,0xAA, 0,0,0,(uint8_t)n}, ks[16];
        refAes(kDefaultKey, 16, ctr, ks);
        CHECK(std::memcmp(&z[n * 16], ks, 16) == 0);
    }
    // A partial last block and an in-place round trip.
    std::vector<uint8_t> m(37);
    for (size_t i = 0; i < m.size(); i++) m[i] = (uint8_t)(i * 7 + 1);
    std::vector<uint8_t> c = m;
    ctrCrypt(refAes, kDefaultChannelKey, from, id, c.data(), c.size());
    CHECK(c != m);
    ctrCrypt(refAes, kDefaultChannelKey, from, id, c.data(), c.size());
    CHECK(c == m);
    // The counter carries across the low byte into the next.
    std::vector<uint8_t> big(16 * 258, 0);
    ctrCrypt(refAes, kDefaultChannelKey, from, id, big.data(), big.size());
    uint8_t ctr[16] = {0x04,0x03,0x02,0x01, 0,0,0,0, 0xDD,0xCC,0xBB,0xAA, 0,0,1,0}, ks[16];
    refAes(kDefaultKey, 16, ctr, ks);
    CHECK(std::memcmp(&big[256 * 16], ks, 16) == 0);
}

TEST(mt_protobuf_data, "UNIT-MT-005", "Data golden bytes, round trip and malformed input") {
    const uint8_t hi[2] = {'h', 'i'};
    Data d = {};
    d.portnum = PORT_TEXT; d.payload = hi; d.payload_len = 2;
    uint8_t buf[32];
    size_t n = encodeData(d, buf, sizeof(buf));
    const uint8_t golden[6] = {0x08, 0x01, 0x12, 0x02, 'h', 'i'};
    CHECK(n == 6 && std::memcmp(buf, golden, 6) == 0);
    Data g;
    CHECK(decodeData(buf, n, g) && g.portnum == 1 && g.payload_len == 2 && std::memcmp(g.payload, "hi", 2) == 0);
    CHECK(encodeData(d, buf, 5) == 0);

    Data full = {};
    full.portnum = 300; full.dest = 0x01020304; full.source = 5; full.request_id = 0xFFFFFFFF; full.want_response = true;
    n = encodeData(full, buf, sizeof(buf));
    CHECK(decodeData(buf, n, g) && g.portnum == 300 && g.dest == 0x01020304 && g.source == 5 &&
          g.request_id == 0xFFFFFFFFu && g.want_response);

    // Reply (field 7) and reaction (field 8) are fixed32, after request_id.
    Data rep = {};
    rep.portnum = PORT_TEXT; rep.payload = hi; rep.payload_len = 2; rep.reply_id = 0xAABBCCDDu; rep.emoji = 1;
    n = encodeData(rep, buf, sizeof(buf));
    const uint8_t golden_rep[] = {0x08, 0x01, 0x12, 0x02, 'h', 'i', 0x3D, 0xDD, 0xCC, 0xBB, 0xAA, 0x45, 0x01, 0, 0, 0};
    CHECK(n == sizeof(golden_rep) && std::memcmp(buf, golden_rep, n) == 0);
    CHECK(decodeData(buf, n, g) && g.reply_id == 0xAABBCCDDu && g.emoji == 1);

    CHECK(!decodeData(golden, 5, g));                       // payload runs past the end
    const uint8_t no_port[4] = {0x12, 0x02, 'h', 'i'};
    CHECK(!decodeData(no_port, 4, g));
    const uint8_t port0[2] = {0x08, 0x00};
    CHECK(!decodeData(port0, 2, g));
    const uint8_t port512[3] = {0x08, 0x80, 0x04};
    CHECK(!decodeData(port512, 3, g));
    const uint8_t group[3] = {0x08, 0x01, 0x0B};            // wire type 3 is never valid
    CHECK(!decodeData(group, 3, g));
    const uint8_t unknown[6] = {0x08, 0x01, 0xA8, 0x06, 0x07, 0x00};  // unknown varint field 101, then junk-free end
    CHECK(decodeData(unknown, 5, g) && g.portnum == 1);
}

TEST(mt_protobuf_pos_user, "UNIT-MT-006", "Position and User encode, decode and truncation") {
    Position p = {};
    p.has_lat = p.has_lon = p.has_altitude = true;
    p.lat_i = 411234567; p.lon_i = -22345678; p.altitude = -12; p.time = 1700000000u;
    uint8_t buf[64];
    size_t n = encodePosition(p, buf, sizeof(buf));
    CHECK(n > 0 && buf[0] == 0x0D);  // field 1, fixed32
    Position q;
    CHECK(decodePosition(buf, n, q) && q.has_lat && q.has_lon && q.lat_i == 411234567 &&
          q.lon_i == -22345678 && q.has_altitude && q.altitude == -12 && q.time == 1700000000u);
    CHECK(!decodePosition(buf, 3, q));
    User u = {};
    std::strcpy(u.id, "!aabbccdd"); std::strcpy(u.long_name, "Zeph Node"); std::strcpy(u.short_name, "ZN01");
    u.hw_model = 255;
    n = encodeUser(u, buf, sizeof(buf));
    User v;
    CHECK(decodeUser(buf, n, v) && std::strcmp(v.id, "!aabbccdd") == 0 && std::strcmp(v.long_name, "Zeph Node") == 0 &&
          std::strcmp(v.short_name, "ZN01") == 0 && v.hw_model == 255);
    // Over-long strings are cut to the buffers, never overrun.
    uint8_t longname[8 + 60] = {0x12, 60};
    std::memset(&longname[2], 'x', 60);
    CHECK(decodeUser(longname, 62, v) && std::strlen(v.long_name) == sizeof(v.long_name) - 1);
}

static Bridge makeNode(uint32_t node, const char* name, uint32_t seed) {
    Bridge b(refAes);
    b.setSelf(node, name, "ZN", seed);
    const uint8_t psk = 1;
    CHECK(b.setChannel(3, "LongFast", &psk, 1));
    return b;
}

TEST(mt_ok_to_mqtt, "UNIT-MT-078", "NodeInfo grants MQTT uplink on the air and a relay preserves the sender's permission") {
	Bridge a = makeNode(0xA1A1A1A1u, "alpha", 7);
	Bridge r = makeNode(0xB2B2B2B2u, "relay", 9);
	r.setRelay(true);
	uint8_t frame[kMaxFrame], relay[kMaxFrame], plain[kMaxFrame];
	Header h;
	size_t n = a.buildNodeInfo(3, frame, sizeof(frame));
	CHECK(parseHeader(frame, n, h) && (h.flags & 0x10) == 0);
	size_t len = n - kHeaderLen;
	CHECK(len >= 2);
	std::memcpy(plain, frame + kHeaderLen, len);
	CHECK(ctrCrypt(refAes, kDefaultChannelKey, h.from, h.id, plain, len));
	CHECK(plain[len - 2] == 0x48 && plain[len - 1] == 0x01);  // Data.bitfield (9), bit 0
	Data d;
	CHECK(decodeData(plain, len, d) && d.portnum == PORT_NODEINFO && d.bitfield == 1);

	Capture cap;
	size_t relay_len;
	CHECK(r.handleFrame(frame, n, 0, cap, relay, &relay_len) == RX_HANDLED && relay_len == n);
	CHECK(std::memcmp(relay + kHeaderLen, frame + kHeaderLen, len) == 0);

	// A sender that declines MQTT keeps its original Data when relayed.
	const uint8_t declined[] = {0x08, 0x01, 0x12, 0x02, 'h', 'i', 0x48, 0x00};
	h.id++;
	writeHeader(h, frame);
	std::memcpy(frame + kHeaderLen, declined, sizeof(declined));
	CHECK(ctrCrypt(refAes, kDefaultChannelKey, h.from, h.id, frame + kHeaderLen, sizeof(declined)));
	n = kHeaderLen + sizeof(declined);
	CHECK(r.handleFrame(frame, n, 0, cap, relay, &relay_len) == RX_HANDLED && relay_len == n);
	CHECK(std::memcmp(relay + kHeaderLen, frame + kHeaderLen, sizeof(declined)) == 0);

	n = a.buildNodeInfoTo(3, 0xB2B2B2B2u, true, frame, sizeof(frame));
	CHECK(parseHeader(frame, n, h) && n > kHeaderLen);
	len = n - kHeaderLen;
	std::memcpy(plain, frame + kHeaderLen, len);
	CHECK(ctrCrypt(refAes, kDefaultChannelKey, h.from, h.id, plain, len));
	CHECK(decodeData(plain, len, d) && d.want_response && d.bitfield == 3);

	const std::string text(160, 'a');
	n = a.buildText(3, kBroadcast, text.data(), text.size(), frame, sizeof(frame));
	CHECK(n > kHeaderLen && n <= kMaxChannelFrame);
}

TEST(mt_bridge_text, "UNIT-MT-007", "Text sent by one node is delivered once on the other") {
    Bridge a = makeNode(0xA1A1A1A1u, "alpha", 7), b = makeNode(0xB2B2B2B2u, "beta", 9);
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len = 99;
    size_t n = a.buildText(3, kBroadcast, "hola mundo", 10, frame, sizeof(frame));
    CHECK(n > kHeaderLen && n <= kMaxTxFrame);
    Header h;
    CHECK(parseHeader(frame, n, h) && h.from == 0xA1A1A1A1u && h.to == kBroadcast && h.channel == 0x08 &&
          h.hopLimit() == 3 && h.hopStart() == 3 && h.relay == 0xA1 && !h.wantAck());
    // The text is not visible in the air frame.
    CHECK(std::string((const char*)frame, n).find("hola") == std::string::npos);

    Capture cap;
    CHECK(b.handleFrame(frame, n, -20, cap, relay, &relay_len) == RX_HANDLED);
    CHECK(relay_len == 0);  // relay is off by default
    CHECK(cap.texts.size() == 1 && cap.texts[0].text == "hola mundo" && cap.texts[0].from == 0xA1A1A1A1u &&
          cap.texts[0].ch == 3 && cap.texts[0].hops == 0);
    CHECK(b.handleFrame(frame, n, -20, cap, relay, &relay_len) == RX_DUPLICATE);
    CHECK(cap.texts.size() == 1);
    // Our own frame heard back is not delivered.
    CHECK(a.handleFrame(frame, n, -20, cap, relay, &relay_len) == RX_DUPLICATE);
    CHECK(cap.texts.size() == 1);
    // Packet ids are unique per frame.
    uint8_t f2[kMaxFrame];
    size_t n2 = a.buildText(3, kBroadcast, "dos", 3, f2, sizeof(f2));
    Header h2;
    CHECK(parseHeader(f2, n2, h2) && h2.id != h.id);
    CHECK(a.buildText(9, kBroadcast, "x", 1, f2, sizeof(f2)) == 0);  // unknown channel
    a.setHopLimit(7);
    size_t n3 = a.buildText(3, kBroadcast, "siete", 5, f2, sizeof(f2));
    Header h3;
    CHECK(parseHeader(f2, n3, h3) && h3.hopLimit() == 7 && h3.hopStart() == 7);
    a.setHopLimit(200);
    n3 = a.buildText(3, kBroadcast, "tope", 4, f2, sizeof(f2));
    CHECK(parseHeader(f2, n3, h3) && h3.hopLimit() == 7);
    CHECK(a.buildText(3, kBroadcast, "", 0, f2, sizeof(f2)) == 0);
    std::string big(200, 'z');
    CHECK(a.buildText(3, kBroadcast, big.data(), big.size(), f2, sizeof(f2)) == 0);

    // A reply carries the id of the text it answers, and the receiver sees both ids.
    Bridge r = makeNode(0xD4D4D4D4u, "delta", 11);
    size_t n4 = a.buildText(3, kBroadcast, "re", 2, f2, sizeof(f2), 0x12345678u);
    Capture cr;
    Header h4;
    CHECK(parseHeader(f2, n4, h4) && r.handleFrame(f2, n4, 0, cr, relay, &relay_len) == RX_HANDLED);
    CHECK(cr.ids.size() == 1 && cr.ids[0].first == h4.id && cr.ids[0].second == 0x12345678u);
    // A plain text has no reply id.
    Bridge r2 = makeNode(0xE5E5E5E5u, "eps", 12);
    Capture cp;
    CHECK(r2.handleFrame(frame, n, 0, cp, relay, &relay_len) == RX_HANDLED);
    CHECK(cp.ids.size() == 1 && cp.ids[0].second == 0);
}

TEST(mt_bridge_direct, "UNIT-MT-008", "Direct text reaches only its addressee") {
    Bridge a = makeNode(0xA1A1A1A1u, "alpha", 1), b = makeNode(0xB2B2B2B2u, "beta", 2), c = makeNode(0xC3C3C3C3u, "gamma", 3);
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    size_t n = a.buildText(3, 0xB2B2B2B2u, "para beta", 9, frame, sizeof(frame));
    Capture cb, cc;
    CHECK(b.handleFrame(frame, n, 0, cb, relay, &relay_len) == RX_HANDLED && cb.texts.size() == 1 && cb.texts[0].to == 0xB2B2B2B2u);
    CHECK(c.handleFrame(frame, n, 0, cc, relay, &relay_len) == RX_HANDLED && cc.texts.empty());
}

TEST(mt_bridge_nodeinfo_position, "UNIT-MT-009", "NodeInfo and Position reach the sink") {
    Bridge a = makeNode(0xA1A1A1A1u, "Alpha Node", 11), b = makeNode(0xB2B2B2B2u, "beta", 12);
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    Capture cap;
    size_t n = a.buildNodeInfo(3, frame, sizeof(frame));
    CHECK(n > 0 && b.handleFrame(frame, n, 0, cap, relay, &relay_len) == RX_HANDLED);
    CHECK(cap.users.size() == 1 && cap.users[0].first == 0xA1A1A1A1u &&
          std::strcmp(cap.users[0].second.long_name, "Alpha Node") == 0 &&
          std::strcmp(cap.users[0].second.id, "!a1a1a1a1") == 0 && std::strcmp(cap.users[0].second.short_name, "ZN") == 0);
    Position p = {};
    p.has_lat = p.has_lon = true; p.lat_i = 401234567; p.lon_i = -34567890; p.time = 1700000123u;
    n = a.buildPosition(3, p, frame, sizeof(frame));
    CHECK(n > 0 && b.handleFrame(frame, n, 0, cap, relay, &relay_len) == RX_HANDLED);
    CHECK(cap.positions.size() == 1 && cap.positions[0].second.lat_i == 401234567 && cap.positions[0].second.lon_i == -34567890);
    // A position without coordinates is dropped.
    p.has_lat = false;
    n = a.buildPosition(3, p, frame, sizeof(frame));
    CHECK(b.handleFrame(frame, n, 0, cap, relay, &relay_len) == RX_HANDLED && cap.positions.size() == 1);
}

TEST(mt_bridge_relay, "UNIT-MT-010", "Relay lowers hop_limit, sets the relay byte and keeps the payload") {
    Bridge a = makeNode(0xA1A1A1A1u, "alpha", 21), r = makeNode(0xD4D4D4D4u, "relay", 22);
    r.setRelay(true);
    uint8_t frame[kMaxFrame], out[kMaxFrame];
    size_t out_len = 0;
    size_t n = a.buildText(3, kBroadcast, "salto", 5, frame, sizeof(frame));
    Capture cap;
    CHECK(r.handleFrame(frame, n, 0, cap, out, &out_len) == RX_HANDLED && out_len == n);
    Header h;
    CHECK(parseHeader(out, out_len, h) && h.hopLimit() == 2 && h.hopStart() == 3 && h.relay == 0xD4 &&
          h.from == 0xA1A1A1A1u && !h.wantAck());
    CHECK(std::memcmp(out + kHeaderLen, frame + kHeaderLen, n - kHeaderLen) == 0);
    // The repeated copy is a duplicate for the relay itself and decodes elsewhere with hops = 1.
    CHECK(r.handleFrame(out, out_len, 0, cap, out, &out_len) == RX_DUPLICATE && out_len == 0);
    Bridge b = makeNode(0xB2B2B2B2u, "beta", 23);
    Capture cb;
    uint8_t scratch[kMaxFrame];
    size_t sl;
    uint8_t copy[kMaxFrame];
    std::memcpy(copy, frame, n);
    copy[12] = (uint8_t)((copy[12] & ~7) | 2);
    CHECK(b.handleFrame(copy, n, 0, cb, scratch, &sl) == RX_HANDLED && cb.texts[0].hops == 1);
    // No hops left: delivered, not repeated.
    Bridge r2 = makeNode(0xE5E5E5E5u, "relay2", 24);
    r2.setRelay(true);
    n = a.buildText(3, kBroadcast, "ultimo", 6, frame, sizeof(frame));
    frame[12] = (uint8_t)(frame[12] & ~7);
    CHECK(r2.handleFrame(frame, n, 0, cap, out, &out_len) == RX_HANDLED && out_len == 0);
    // A frame for the relay alone, or with a next hop set, is not repeated.
    n = a.buildText(3, 0xE5E5E5E5u, "tuyo", 4, frame, sizeof(frame));
    CHECK(r2.handleFrame(frame, n, 0, cap, out, &out_len) == RX_HANDLED && out_len == 0);
    n = a.buildText(3, kBroadcast, "directo", 7, frame, sizeof(frame));
    frame[14] = 0x42;
    CHECK(r2.handleFrame(frame, n, 0, cap, out, &out_len) == RX_HANDLED && out_len == 0);
}

TEST(mt_bridge_foreign_channel, "UNIT-MT-011", "Frames of another channel or key are left to MeshCore") {
    Bridge a(refAes), b(refAes);
    a.setSelf(0xA1A1A1A1u, "a", "A", 1);
    b.setSelf(0xB2B2B2B2u, "b", "B", 2);
    uint8_t ka[16], kb[16];
    for (int i = 0; i < 16; i++) { ka[i] = (uint8_t)i; kb[i] = (uint8_t)(i + 1); }
    CHECK(a.setChannel(0, "secret", ka, 16));
    uint8_t frame[kMaxFrame], out[kMaxFrame];
    size_t out_len, n = a.buildText(0, kBroadcast, "privado", 7, frame, sizeof(frame));
    Capture cap;
    CHECK(b.handleFrame(frame, n, 0, cap, out, &out_len) == RX_NOT_MESHTASTIC);  // no such channel
    CHECK(b.setChannel(1, "secret", kb, 16));  // same name, different key: same hash only by luck
    RxResult r = b.handleFrame(frame, n, 0, cap, out, &out_len);
    CHECK(r == RX_NOT_MESHTASTIC && cap.texts.empty());
    // Table limits and handle reuse.
    Bridge t(refAes);
    t.setSelf(0xA1A1A1A1u, "t", "T", 1);
    const uint8_t psk = 1;
    for (int i = 0; i < kMaxChannels; i++) CHECK(t.setChannel((uint8_t)i, "c", &psk, 1));
    CHECK(!t.setChannel(200, "c", &psk, 1));
    CHECK(t.setChannel(2, "c2", &psk, 1) && t.channelCount() == kMaxChannels);
    t.clearChannels();
    CHECK(t.channelCount() == 0 && !t.hasChannel(2));
}

TEST(mt_bridge_not_meshtastic, "UNIT-MT-012", "MeshCore-like and random frames are not claimed") {
    Bridge b = makeNode(0xB2B2B2B2u, "beta", 5);
    Capture cap;
    uint8_t out[kMaxFrame];
    size_t out_len;
    uint32_t seed = 12345;
    int claimed = 0;
    for (int i = 0; i < 20000; i++) {
        uint8_t raw[kMaxFrame];
        size_t len = 18 + nextRandom(seed) % 100;
        for (size_t j = 0; j < len; j++) raw[j] = (uint8_t)(nextRandom(seed) >> 16);
        raw[13] = 0x08;  // force the hash match so the cipher and decoder are exercised
        if (b.handleFrame(raw, len, 0, cap, out, &out_len) != RX_NOT_MESHTASTIC) claimed++;
    }
    CHECK(claimed <= 20);  // measured and bounded: a random frame passes the whole decoder ~1 in 10^4
    uint8_t tiny[17] = {0};
    CHECK(b.handleFrame(tiny, 17, 0, cap, out, &out_len) == RX_NOT_MESHTASTIC);
    uint8_t oversized[300] = {0};
    CHECK(b.handleFrame(oversized, 300, 0, cap, out, &out_len) == RX_NOT_MESHTASTIC);
    Bridge unset(refAes);
    CHECK(unset.handleFrame(oversized, 40, 0, cap, out, &out_len) == RX_NOT_MESHTASTIC);
}

TEST(mt_rebroadcast_timing, "UNIT-MT-013", "Meshtastic slot, SNR-weighted window and client rebroadcast delay") {
    CHECK(slotTimeMs(11, 250.0f) == 28);  // 2.5 x 8.192 ms + 7.6 ms
    CHECK(slotTimeMs(7, 125.0f) == 10);   // 2.5 x 1.024 ms + 7.6 ms
    CHECK(slotTimeMs(9, 0.0f) == 0);
    CHECK(rebroadcastCw(-20 * 4) == 3);
    CHECK(rebroadcastCw(10 * 4) == 8);
    CHECK(rebroadcastCw(-5 * 4) == 5);
    CHECK(rebroadcastCw(-30 * 4) == 3);  // clamped
    CHECK(rebroadcastCw(20 * 4) == 8);   // clamped
    CHECK(rebroadcastDelayMs(28, 0) == 16 * 28);
    CHECK(rebroadcastDelayMs(28, 255) == 271 * 28);
}

TEST(mt_foreign_hash, "UNIT-MT-014", "Queued Meshtastic relay hashes by sender and id, as the frame heard") {
    uint8_t frame[24];
    for (int i = 0; i < 24; i++) frame[i] = (uint8_t)(i * 7 + 1);
    mesh::Packet pkt;
    pkt.header = mesh::Packet::FOREIGN_HEADER;
    pkt.path_len = 0;
    pkt.payload_len = sizeof(frame);
    std::memcpy(pkt.payload, frame, sizeof(frame));
    const uint32_t h = mesh::ContentionTracker::computeForeignHash32(frame, sizeof(frame));
    CHECK(mesh::ContentionTracker::computePacketHash32(&pkt) == h);
    pkt.payload[12] ^= 0x07;  // hop_limit
    pkt.payload[15] ^= 0xFF;  // relay byte
    pkt.payload[0] ^= 0xFF;   // destination
    CHECK(mesh::ContentionTracker::computePacketHash32(&pkt) == h);
    pkt.payload[8] ^= 0x01;   // packet id
    CHECK(mesh::ContentionTracker::computePacketHash32(&pkt) != h);
}

namespace {

std::vector<uint8_t> hex(const char* s) {
    std::vector<uint8_t> v;
    for (size_t i = 0; s[i] && s[i + 1]; i += 2) v.push_back((uint8_t)std::stoi(std::string(s + i, 2), nullptr, 16));
    return v;
}

uint32_t g_random = 0x2b796a03u;
uint32_t fixedRandom() { return g_random; }

const PkiCrypto kPki = {refAes256, refSha256, fixedRandom};

Bridge makePkiNode(uint32_t node, const char* name, uint32_t seed, uint8_t seed_byte) {
    Bridge b = makeNode(node, name, seed);
    uint8_t identity[32];
    std::memset(identity, seed_byte, sizeof(identity));
    b.setPki(&kPki, identity);
    return b;
}

void ownKey(uint8_t seed_byte, uint8_t priv[32], uint8_t pub[32]) {
    uint8_t identity[32];
    std::memset(identity, seed_byte, sizeof(identity));
    pkiPrivateKey(kPki, identity, priv);
    pkiPublicKey(priv, pub);
}

}  // namespace

TEST(mt_pki_references, "UNIT-MT-015", "Reference AES-256 and SHA-256 match their standard vectors") {
    uint8_t key[32], in[16], out[16], hash[32];
    for (int i = 0; i < 32; i++) key[i] = (uint8_t)i;
    for (int i = 0; i < 16; i++) in[i] = (uint8_t)(i * 0x11);
    refAes256(key, in, out);
    CHECK(std::memcmp(out, hex("8ea2b7ca516745bfeafc49904b496089").data(), 16) == 0);
    refSha256((const uint8_t*)"abc", 3, hash);
    CHECK(std::memcmp(hash, hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad").data(), 32) == 0);
}

TEST(mt_pki_key_agreement, "UNIT-MT-016", "X25519 shared key hashes as Meshtastic does; a weak peer key is refused") {
    uint8_t key[32];
    // Wycheproof vector used by Meshtastic's test_crypto: the key is SHA256 of the shared secret.
    CHECK(pkiSharedKey(kPki, hex("10300724f3bea134eb1575245ef26ff9b8ccd59849cd98ce1a59002fe1d5986c").data(),
                       hex("f7e13a1a067d2f4e1061bf9936fde5be6b0c2494a8f809cbac7f290ef719e91c").data(), key));
    CHECK(std::memcmp(key, hex("24becd5dfed9e9289ba2e15b82b0d54f8e9aacb72f5e4248c58d8d74b451ce76").data(), 32) == 0);
    // A low-order point gives an all-zero secret.
    CHECK(!pkiSharedKey(kPki, hex("18630f93598637c35da623a74559cf944374a559114c7937811041fc8605564a").data(),
                        hex("ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f").data(), key));
    // Both sides derive the same key.
    uint8_t pa[32], qa[32], pb[32], qb[32], ka[32], kb[32];
    ownKey(1, pa, qa);
    ownKey(2, pb, qb);
    CHECK(pkiSharedKey(kPki, pa, qb, ka) && pkiSharedKey(kPki, pb, qa, kb) && std::memcmp(ka, kb, 32) == 0);
}

TEST(mt_pki_vector, "UNIT-MT-017", "A real Meshtastic PKI packet opens, and sealing it again reproduces it") {
    // From meshtastic-firmware test/test_crypto: our private key, the sender's public key, packet 0x13b2d662 from 0x0929.
    uint8_t key[32];
    CHECK(pkiSharedKey(kPki, hex("a00330633e63522f8a4d81ec6d9d1e6617f6c8ffd3a4c698229537d44e522277").data(),
                       hex("db18fc50eea47f00251cb784819a3cf5fc361882597f589f0d7ff820e8064457").data(), key));
    CHECK(std::memcmp(key, hex("777b1545c9d6f9a2").data(), 8) == 0);
    std::vector<uint8_t> payload = hex("40df24abfcc30a17a3d9046726099e796a1c036a792b");
    uint8_t plain[16];
    int n = pkiOpen(kPki, key, 0x0929, 0x13b2d662u, payload.data(), payload.size(), plain, sizeof(plain));
    CHECK(n == 10 && std::memcmp(plain, hex("08011204746573744800").data(), 10) == 0);
    Data d;
    CHECK(decodeData(plain, (size_t)n, d) && d.portnum == PORT_TEXT && d.payload_len == 4 && std::memcmp(d.payload, "test", 4) == 0);
    // The extra nonce is the last four bytes, little endian.
    g_random = 0x2b796a03u;
    uint8_t sealed[32];
    CHECK(pkiSeal(kPki, key, 0x0929, 0x13b2d662u, plain, 10, sealed, sizeof(sealed)) == payload.size());
    CHECK(std::memcmp(sealed, payload.data(), payload.size()) == 0);
}

TEST(mt_pki_seal_open, "UNIT-MT-018", "Seal and open round trip; any altered input is refused") {
    uint8_t key[32];
    for (int i = 0; i < 32; i++) key[i] = (uint8_t)(0x40 + i);
    for (size_t len : {1u, 15u, 16u, 17u, 100u}) {
        std::vector<uint8_t> plain(len), sealed(len + kPkiOverhead), back(len);
        for (size_t i = 0; i < len; i++) plain[i] = (uint8_t)(i * 3 + 1);
        CHECK(pkiSeal(kPki, key, 0xAABBCCDDu, 77, plain.data(), len, sealed.data(), sealed.size()) == sealed.size());
        CHECK(std::memcmp(sealed.data(), plain.data(), len) != 0);
        CHECK(pkiOpen(kPki, key, 0xAABBCCDDu, 77, sealed.data(), sealed.size(), back.data(), back.size()) == (int)len);
        CHECK(back == plain);
        CHECK(pkiOpen(kPki, key, 0xAABBCCDEu, 77, sealed.data(), sealed.size(), back.data(), back.size()) == -1);  // from
        CHECK(pkiOpen(kPki, key, 0xAABBCCDDu, 78, sealed.data(), sealed.size(), back.data(), back.size()) == -1);  // id
        for (size_t i = 0; i < sealed.size(); i++) {  // cipher, tag and extra nonce
            std::vector<uint8_t> bad = sealed;
            bad[i] ^= 0x01;
            CHECK(pkiOpen(kPki, key, 0xAABBCCDDu, 77, bad.data(), bad.size(), back.data(), back.size()) == -1);
        }
        uint8_t other[32];
        std::memcpy(other, key, 32);
        other[5] ^= 0x80;
        CHECK(pkiOpen(kPki, other, 0xAABBCCDDu, 77, sealed.data(), sealed.size(), back.data(), back.size()) == -1);
    }
    uint8_t out[8];
    CHECK(pkiOpen(kPki, key, 1, 1, out, kPkiOverhead, out, sizeof(out)) == -1);  // nothing to open
    CHECK(pkiSeal(kPki, key, 1, 1, out, 4, out, 10) == 0);                         // cap too small
}

TEST(mt_pki_nodeinfo_key, "UNIT-MT-019", "User carries the public key; our NodeInfo publishes it") {
    User u = {};
    std::strcpy(u.id, "!00000001");
    u.has_public_key = true;
    for (int i = 0; i < 32; i++) u.public_key[i] = (uint8_t)(0xC0 + i);
    uint8_t buf[128];
    size_t n = encodeUser(u, buf, sizeof(buf));
    User v;
    CHECK(n > 0 && decodeUser(buf, n, v) && v.has_public_key && std::memcmp(v.public_key, u.public_key, 32) == 0);
    u.has_public_key = false;
    n = encodeUser(u, buf, sizeof(buf));
    CHECK(decodeUser(buf, n, v) && !v.has_public_key);
    // A key of the wrong length is ignored.
    uint8_t odd[] = {0x42, 0x03, 1, 2, 3};
    CHECK(decodeUser(odd, sizeof(odd), v) && !v.has_public_key);

    uint8_t priv[32], pub[32], frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    ownKey(7, priv, pub);
    Bridge a = makePkiNode(0xA1A1A1A1u, "alpha", 1, 7), plain = makeNode(0xB2B2B2B2u, "beta", 2);
    Capture cap;
    CHECK(plain.handleFrame(frame, a.buildNodeInfo(3, frame, sizeof(frame)), 0, cap, relay, &relay_len) == RX_HANDLED);
    CHECK(cap.users.size() == 1 && cap.users[0].second.has_public_key && std::memcmp(cap.users[0].second.public_key, pub, 32) == 0);
    Capture none;
    Bridge b = makeNode(0xC3C3C3C3u, "gamma", 3);
    CHECK(plain.handleFrame(frame, b.buildNodeInfo(3, frame, sizeof(frame)), 0, none, relay, &relay_len) == RX_HANDLED);
    CHECK(none.users.size() == 1 && !none.users[0].second.has_public_key);
    // setSelf after setPki keeps the key.
    a.setSelf(0xA1A1A1A2u, "alpha2", "AL", 5);
    Capture again;
    CHECK(plain.handleFrame(frame, a.buildNodeInfo(3, frame, sizeof(frame)), 0, again, relay, &relay_len) == RX_HANDLED);
    CHECK(again.users.size() == 1 && again.users[0].second.has_public_key && std::memcmp(again.users[0].second.public_key, pub, 32) == 0);
}

TEST(mt_pki_direct, "UNIT-MT-020", "A PKI direct text reaches only its addressee, as channel 0, and is acked") {
    uint8_t pa[32], qa[32], pb[32], qb[32], frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    ownKey(7, pa, qa);
    ownKey(9, pb, qb);
    Bridge a = makePkiNode(0xA1A1A1A1u, "alpha", 1, 7), b = makePkiNode(0xB2B2B2B2u, "beta", 2, 9);
    Bridge c = makePkiNode(0xC3C3C3C3u, "gamma", 3, 11);
    Capture ca, cb, cc;
    ca.keys.push_back({0xB2B2B2B2u, std::vector<uint8_t>(qb, qb + 32)});
    cb.keys.push_back({0xA1A1A1A1u, std::vector<uint8_t>(qa, qa + 32)});
    cc.keys.push_back({0xA1A1A1A1u, std::vector<uint8_t>(qa, qa + 32)});

    size_t n = a.buildDirectText(0xB2B2B2B2u, qb, "hola beta", 9, frame, sizeof(frame), 0x0BADF00Du);
    Header h;
    CHECK(n > kHeaderLen + 9 + kPkiOverhead && n <= kMaxTxFrame && parseHeader(frame, n, h));
    CHECK(h.to == 0xB2B2B2B2u && h.from == 0xA1A1A1A1u && h.channel == 0 && !h.wantAck());
    CHECK(std::string((const char*)frame, n).find("hola") == std::string::npos);

    CHECK(c.handleFrame(frame, n, 0, cc, relay, &relay_len) == RX_NOT_MESHTASTIC);  // not for gamma
    CHECK(cc.directs.empty() && cc.texts.empty());
    CHECK(b.handleFrame(frame, n, 8, cb, relay, &relay_len) == RX_HANDLED && relay_len == 0);
    CHECK(cb.directs.size() == 1 && cb.directs[0].from == 0xA1A1A1A1u && cb.directs[0].id == h.id &&
          cb.directs[0].reply == 0x0BADF00Du && cb.directs[0].text == "hola beta" && !cb.directs[0].want_ack);
    CHECK(cb.texts.empty());
    CHECK(b.handleFrame(frame, n, 8, cb, relay, &relay_len) == RX_DUPLICATE && cb.directs.size() == 1);

    // Without the sender's key the frame is not opened, and stays Meshtastic: it is for our node number.
    Capture nokey;
    Bridge d = makePkiNode(0xB2B2B2B2u, "beta", 2, 9);
    CHECK(d.handleFrame(frame, n, 0, nokey, relay, &relay_len) == RX_OPAQUE && nokey.directs.empty());

    // The ACK is a PKI frame whose Data answers the packet id.
    size_t k = b.buildAck(0xA1A1A1A1u, h.id, qa, frame, sizeof(frame));
    Header ha;
    CHECK(k > kHeaderLen && parseHeader(frame, k, ha) && ha.to == 0xA1A1A1A1u && ha.channel == 0);
    uint8_t key[32], plain[64];
    CHECK(pkiSharedKey(kPki, pa, qb, key));
    int pn = pkiOpen(kPki, key, 0xB2B2B2B2u, ha.id, frame + kHeaderLen, k - kHeaderLen, plain, sizeof(plain));
    Data d2;
    CHECK(pn > 0 && decodeData(plain, (size_t)pn, d2) && d2.portnum == PORT_ROUTING && d2.request_id == h.id &&
          d2.payload_len == 2 && d2.payload[0] == 0x18 && d2.payload[1] == 0x00);
    CHECK(a.handleFrame(frame, k, 0, ca, relay, &relay_len) == RX_HANDLED && ca.directs.empty() && ca.texts.empty());

    // Limits: weak key, empty or too long text, no PKI.
    uint8_t weak[32];
    std::memcpy(weak, hex("ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f").data(), 32);
    CHECK(a.buildDirectText(0xB2B2B2B2u, weak, "x", 1, frame, sizeof(frame)) == 0);
    CHECK(a.buildDirectText(0xB2B2B2B2u, qb, "", 0, frame, sizeof(frame)) == 0);
    std::string big(240, 'z');
    CHECK(a.buildDirectText(0xB2B2B2B2u, qb, big.data(), big.size(), frame, sizeof(frame)) == 0);
    Bridge nopki = makeNode(0xE5E5E5E5u, "eps", 5);
    CHECK(nopki.buildDirectText(0xB2B2B2B2u, qb, "x", 1, frame, sizeof(frame)) == 0);
    CHECK(!nopki.hasPki() && a.hasPki());
}

TEST(mt_pki_not_for_broadcast, "UNIT-MT-021", "Only unicast text on channel 0 is taken for PKI; channel traffic is untouched") {
    uint8_t pa[32], qa[32], frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    ownKey(9, pa, qa);
    Bridge a = makePkiNode(0xA1A1A1A1u, "alpha", 1, 7), b = makePkiNode(0xB2B2B2B2u, "beta", 2, 9);
    Capture cb;
    cb.keys.push_back({0xA1A1A1A1u, std::vector<uint8_t>(qa, qa + 32)});
    size_t n = a.buildText(3, kBroadcast, "para todos", 10, frame, sizeof(frame));
    CHECK(b.handleFrame(frame, n, 0, cb, relay, &relay_len) == RX_HANDLED && cb.texts.size() == 1 && cb.directs.empty());
    n = a.buildText(3, 0xB2B2B2B2u, "unicast por canal", 17, frame, sizeof(frame));
    CHECK(b.handleFrame(frame, n, 0, cb, relay, &relay_len) == RX_HANDLED && cb.texts.size() == 2 && cb.directs.empty());
    // A NodeInfo request is unicast on the channel and asks for an answer.
    n = a.buildNodeInfoTo(3, 0xB2B2B2B2u, true, frame, sizeof(frame));
    Header h;
    CHECK(n > kHeaderLen && parseHeader(frame, n, h) && h.to == 0xB2B2B2B2u && h.channel == 0x08);
    ctrCrypt(refAes, kDefaultChannelKey, h.from, h.id, frame + kHeaderLen, n - kHeaderLen);
    Data d;
    CHECK(decodeData(frame + kHeaderLen, n - kHeaderLen, d) && d.portnum == PORT_NODEINFO && d.want_response);
    CHECK(a.buildNodeInfoTo(9, 0xB2B2B2B2u, true, frame, sizeof(frame)) == 0);  // unknown channel
}

namespace {

// Two PKI nodes that know each other's key, and a Capture per side.
struct PkiPair {
    uint8_t pa[32], qa[32], pb[32], qb[32];
    Bridge a, b;
    Capture ca, cb;
    PkiPair() : a(makePkiNode(0xA1A1A1A1u, "alpha", 1, 7)), b(makePkiNode(0xB2B2B2B2u, "beta", 2, 9)) {
        ownKey(7, pa, qa);
        ownKey(9, pb, qb);
        ca.keys.push_back({0xB2B2B2B2u, std::vector<uint8_t>(qb, qb + 32)});
        cb.keys.push_back({0xA1A1A1A1u, std::vector<uint8_t>(qa, qa + 32)});
    }
};

}  // namespace

TEST(mt_routing_decode, "UNIT-MT-022", "Routing error reason: 0 is an ACK, others a NAK, none is not routing") {
    uint32_t reason = 99;
    const uint8_t ack[] = {0x18, 0x00};
    CHECK(decodeRouting(ack, sizeof(ack), reason) && reason == 0);
    const uint8_t nak[] = {0x18, 35};
    CHECK(decodeRouting(nak, sizeof(nak), reason) && reason == ROUTING_PKI_UNKNOWN_PUBKEY);
    const uint8_t other[] = {0x08, 0x01};  // another field, no error_reason
    CHECK(!decodeRouting(other, sizeof(other), reason));
    CHECK(!decodeRouting(ack, 1, reason));
}

TEST(mt_acks, "UNIT-MT-023", "An ACK or NAK for us reaches the sink, by PKI or on a channel; not one for others") {
    PkiPair t;
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    // PKI ACK.
    size_t n = t.b.buildAck(0xA1A1A1A1u, 0x1234u, t.qa, frame, sizeof(frame));
    CHECK(t.a.handleFrame(frame, n, 0, t.ca, relay, &relay_len) == RX_HANDLED);
    CHECK(t.ca.acks.size() == 1 && t.ca.acks[0].from == 0xB2B2B2B2u && t.ca.acks[0].id == 0x1234u && t.ca.acks[0].reason == 0);
    // The same packet on a channel (Meshtastic acks on the channel when one is shared):
    // hand-built Routing Data from b to a on the default channel.
    uint8_t routing[] = {0x18, 35};  // PKI_UNKNOWN_PUBKEY
    Data d = {};
    d.portnum = PORT_ROUTING; d.payload = routing; d.payload_len = sizeof(routing); d.request_id = 0x5678u;
    uint8_t pb[32];
    size_t dn = encodeData(d, pb, sizeof(pb));
    Header h = {0xA1A1A1A1u, 0xB2B2B2B2u, 0x77u, 0x63, 0x08, 0, 0};
    writeHeader(h, frame);
    std::memcpy(frame + kHeaderLen, pb, dn);
    ctrCrypt(refAes, kDefaultChannelKey, h.from, h.id, frame + kHeaderLen, dn);
    CHECK(t.a.handleFrame(frame, kHeaderLen + dn, 0, t.ca, relay, &relay_len) == RX_HANDLED);
    CHECK(t.ca.acks.size() == 2 && t.ca.acks[1].id == 0x5678u && t.ca.acks[1].reason == ROUTING_PKI_UNKNOWN_PUBKEY);
    // An ACK addressed to another node is not ours.
    h.to = 0xC3C3C3C3u; h.id = 0x78u;
    writeHeader(h, frame);
    std::memcpy(frame + kHeaderLen, pb, dn);
    ctrCrypt(refAes, kDefaultChannelKey, h.from, h.id, frame + kHeaderLen, dn);
    CHECK(t.a.handleFrame(frame, kHeaderLen + dn, 0, t.ca, relay, &relay_len) == RX_HANDLED && t.ca.acks.size() == 2);
}

TEST(mt_want_ack, "UNIT-MT-024", "A PKI direct text can ask for an ACK, and the receiver sees it") {
    PkiPair t;
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    size_t n = t.a.buildDirectText(0xB2B2B2B2u, t.qb, "con ack", 7, frame, sizeof(frame), 0, true);
    Header h;
    CHECK(n > 0 && parseHeader(frame, n, h) && h.wantAck());
    CHECK(t.b.handleFrame(frame, n, 0, t.cb, relay, &relay_len) == RX_HANDLED);
    CHECK(t.cb.directs.size() == 1 && t.cb.directs[0].want_ack && t.cb.directs[0].id == h.id);
    n = t.a.buildDirectText(0xB2B2B2B2u, t.qb, "sin ack", 7, frame, sizeof(frame));
    CHECK(parseHeader(frame, n, h) && !h.wantAck());
}

TEST(mt_nodeinfo_request, "UNIT-MT-025", "A NodeInfo asking for one reaches the sink; only one to us or to everyone is for us to answer") {
    Bridge a = makePkiNode(0xA1A1A1A1u, "alpha", 1, 7), b = makeNode(0xB2B2B2B2u, "beta", 2);
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    Capture cap;
    Header h;
    size_t n = a.buildNodeInfoTo(3, 0xB2B2B2B2u, true, frame, sizeof(frame));
    CHECK(parseHeader(frame, n, h));
    CHECK(b.handleFrame(frame, n, 0, cap, relay, &relay_len) == RX_HANDLED);
    CHECK(cap.users.size() == 1 && cap.asks.size() == 1 && cap.asks[0].channel_id == 3 &&
          cap.asks[0].from == 0xA1A1A1A1u && cap.asks[0].id == h.id && cap.asks[0].to_us && !cap.asks[0].want_ack);
    n = a.buildNodeInfoTo(3, 0xB2B2B2B2u, false, frame, sizeof(frame));
    CHECK(b.handleFrame(frame, n, 0, cap, relay, &relay_len) == RX_HANDLED && cap.asks.size() == 1);
    n = a.buildNodeInfoTo(3, kBroadcast, true, frame, sizeof(frame));
    CHECK(b.handleFrame(frame, n, 0, cap, relay, &relay_len) == RX_HANDLED && cap.asks.size() == 2 &&
          cap.asks[1].to_us);
    n = a.buildNodeInfoTo(3, 0xC3C3C3C3u, true, frame, sizeof(frame));  // for another node
    CHECK(b.handleFrame(frame, n, 0, cap, relay, &relay_len) == RX_HANDLED && cap.asks.size() == 3 &&
          !cap.asks[2].to_us);
}

TEST(mt_nodeinfo_reply, "UNIT-MT-079", "Our NodeInfo answering a request goes to the asker with its id as request_id, its want_ack and the answer's hop limit") {
    Bridge a = makePkiNode(0xA1A1A1A1u, "alpha", 1, 7), b = makeNode(0xB2B2B2B2u, "beta", 2);
    uint8_t frame[kMaxFrame], relay[kMaxFrame], plain[kMaxFrame];
    size_t relay_len;
    const NodeInfoAsk ask = {0xA1A1A1A1u, 0x12345678u, 3, 2, true, true};
    size_t n = b.buildNodeInfoReply(3, ask, frame, sizeof(frame));
    Header h;
    CHECK(n > 0 && parseHeader(frame, n, h) && h.to == 0xA1A1A1A1u && h.from == 0xB2B2B2B2u &&
          h.wantAck() && h.hopLimit() == 2 && h.hopStart() == 2);
    Capture cap;
    CHECK(a.handleFrame(frame, n, 0, cap, relay, &relay_len) == RX_HANDLED && cap.users.size() == 1 &&
          cap.asks.empty() && std::string(cap.users[0].second.long_name) == "beta");
    memcpy(plain, frame + kHeaderLen, n - kHeaderLen);
    CHECK(ctrCrypt(refAes, kDefaultChannelKey, h.from, h.id, plain, n - kHeaderLen));
    Data d;
    CHECK(decodeData(plain, n - kHeaderLen, d) && d.portnum == PORT_NODEINFO && d.request_id == 0x12345678u &&
          !d.want_response);
    CHECK(b.buildNodeInfoReply(9, ask, frame, sizeof(frame)) == 0);  // no such channel
}

TEST(mt_unknown_key_nak, "UNIT-MT-026", "A PKI frame for us asking for an ACK from a node with no key gets one PKI_UNKNOWN_PUBKEY NAK; none without want_ack, for another node, or once the key is known") {
    PkiPair t;
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    size_t n = t.a.buildDirectText(0xB2B2B2B2u, t.qb, "hola", 4, frame, sizeof(frame), 0, true);
    Header h;
    CHECK(n > 0 && parseHeader(frame, n, h));
    Capture strangers;  // knows nobody
    CHECK(t.b.handleFrame(frame, n, 0, strangers, relay, &relay_len) == RX_OPAQUE && relay_len == 0);
    CHECK(strangers.naks.size() == 1 && strangers.naks[0].to == 0xA1A1A1A1u && strangers.naks[0].request_id == h.id &&
          strangers.naks[0].reason == ROUTING_PKI_UNKNOWN_PUBKEY && strangers.naks[0].hops == 2 && strangers.directs.empty());
    CHECK(t.b.handleFrame(frame, n, 0, strangers, relay, &relay_len) == RX_DUPLICATE && strangers.naks.size() == 1);
    // Not for us: no NAK.
    Bridge c = makePkiNode(0xC3C3C3C3u, "gamma", 3, 11);
    Capture cc;
    CHECK(c.handleFrame(frame, n, 0, cc, relay, &relay_len) == RX_NOT_MESHTASTIC && cc.naks.empty());
    // No ACK asked: no NAK.
    n = t.a.buildDirectText(0xB2B2B2B2u, t.qb, "sin", 3, frame, sizeof(frame));
    CHECK(t.b.handleFrame(frame, n, 0, strangers, relay, &relay_len) == RX_OPAQUE && strangers.naks.size() == 1);
    // The key known: it opens.
    n = t.a.buildDirectText(0xB2B2B2B2u, t.qb, "otra", 4, frame, sizeof(frame), 0, true);
    CHECK(t.b.handleFrame(frame, n, 0, t.cb, relay, &relay_len) == RX_HANDLED && t.cb.naks.empty());
}

TEST(mt_nak_frame, "UNIT-MT-084", "A NAK goes on a channel to the sender with the frame's id as request_id and its reason, and reaches the sender as one") {
    PkiPair t;
    uint8_t frame[kMaxFrame], relay[kMaxFrame], plain[kMaxFrame];
    size_t relay_len;
    const Nak nak = {0xA1A1A1A1u, 0x4321u, ROUTING_PKI_UNKNOWN_PUBKEY, 1};
    size_t n = t.b.buildNak(3, nak, frame, sizeof(frame));
    Header h;
    CHECK(n > 0 && parseHeader(frame, n, h) && h.to == 0xA1A1A1A1u && h.from == 0xB2B2B2B2u && h.channel != 0 &&
          !h.wantAck() && h.hopLimit() == 1 && h.hopStart() == 1);
    memcpy(plain, frame + kHeaderLen, n - kHeaderLen);
    CHECK(ctrCrypt(refAes, kDefaultChannelKey, h.from, h.id, plain, n - kHeaderLen));
    Data d;
    uint32_t reason = 0;
    CHECK(decodeData(plain, n - kHeaderLen, d) && d.portnum == PORT_ROUTING && d.request_id == 0x4321u &&
          decodeRouting(d.payload, d.payload_len, reason) && reason == ROUTING_PKI_UNKNOWN_PUBKEY);
    CHECK(t.a.handleFrame(frame, n, 0, t.ca, relay, &relay_len) == RX_HANDLED && t.ca.acks.size() == 1 &&
          t.ca.acks[0].from == 0xB2B2B2B2u && t.ca.acks[0].id == 0x4321u && t.ca.acks[0].reason == ROUTING_PKI_UNKNOWN_PUBKEY);
    CHECK(t.b.buildNak(9, nak, frame, sizeof(frame)) == 0);  // no such channel
}

TEST(mt_no_channel_nak, "UNIT-MT-085", "A channel frame for us asking for an ACK on a channel we do not hold gets one NO_CHANNEL NAK; without want_ack none") {
    Bridge a(refAes), b = makeNode(0xB2B2B2B2u, "beta", 2);
    a.setSelf(0xA1A1A1A1u, "alpha", "AL", 7);
    const uint8_t psk = 2;
    CHECK(a.setChannel(4, "Privado", &psk, 1));
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    size_t n = a.buildText(4, 0xB2B2B2B2u, "hola", 4, frame, sizeof(frame));
    Header h;
    CHECK(n > 0 && parseHeader(frame, n, h));
    Capture cap;
    CHECK(b.handleFrame(frame, n, 0, cap, relay, &relay_len) == RX_OPAQUE && cap.naks.empty() && cap.texts.empty());
    n = a.buildText(4, 0xB2B2B2B2u, "otra", 4, frame, sizeof(frame));
    frame[12] |= 0x08;  // want_ack
    CHECK(parseHeader(frame, n, h));
    CHECK(b.handleFrame(frame, n, 0, cap, relay, &relay_len) == RX_OPAQUE);
    CHECK(cap.naks.size() == 1 && cap.naks[0].to == 0xA1A1A1A1u && cap.naks[0].request_id == h.id &&
          cap.naks[0].reason == ROUTING_NO_CHANNEL && cap.naks[0].hops == 2);
    CHECK(b.handleFrame(frame, n, 0, cap, relay, &relay_len) == RX_DUPLICATE && cap.naks.size() == 1);
}

TEST(mt_direct_ack_hops, "UNIT-MT-086", "The ACK of a PKI direct text takes the hop limit of an answer to it") {
    PkiPair t;
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    size_t n = t.a.buildDirectText(0xB2B2B2B2u, t.qb, "hola", 4, frame, sizeof(frame), 0, true);
    CHECK(t.b.handleFrame(frame, n, 0, t.cb, relay, &relay_len) == RX_HANDLED);
    CHECK(t.cb.directs.size() == 1 && t.cb.directs[0].ack_hops == 2);  // heard directly, own limit 3: hops + 2
    t.a.setHopLimit(7);
    n = t.a.buildDirectText(0xB2B2B2B2u, t.qb, "lejos", 5, frame, sizeof(frame), 0, true);
    frame[12] = (uint8_t)((frame[12] & ~0x07) | 2);  // 5 of 7 hops spent
    CHECK(t.b.handleFrame(frame, n, 0, t.cb, relay, &relay_len) == RX_HANDLED);
    CHECK(t.cb.directs.size() == 2 && t.cb.directs[1].ack_hops == 5);  // more than our 3: the same 5
}

TEST(mt_route_discovery_codec, "UNIT-MT-087", "A RouteDiscovery is written packed as nanopb writes it, read packed or not, and refused past 8 entries or an SNR out of int8") {
    RouteDiscovery r = {};
    r.route_count = 1; r.route[0] = 0x11223344u;
    r.snr_towards_count = 2; r.snr_towards[0] = -20; r.snr_towards[1] = 24;
    uint8_t buf[300];
    size_t n = encodeRouteDiscovery(r, buf, sizeof(buf));
    const std::vector<uint8_t> expect = {0x0A, 0x04, 0x44, 0x33, 0x22, 0x11, 0x12, 0x0B, 0xEC, 0xFF, 0xFF, 0xFF,
                                         0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01, 0x18};
    CHECK(std::vector<uint8_t>(buf, buf + n) == expect);
    CHECK(encodeRouteDiscovery(r, buf, 10) == 0);
    RouteDiscovery back;
    CHECK(decodeRouteDiscovery(expect.data(), expect.size(), back) && back.route_count == 1 &&
          back.route[0] == 0x11223344u && back.snr_towards_count == 2 && back.snr_towards[0] == -20 &&
          back.snr_towards[1] == 24 && back.route_back_count == 0 && back.snr_back_count == 0);
    // Unpacked entries, and an unknown field skipped.
    const uint8_t loose[] = {0x1D, 0x01, 0x00, 0x00, 0x00, 0x20, 0x08, 0x28, 0x05};
    CHECK(decodeRouteDiscovery(loose, sizeof(loose), back) && back.route_back_count == 1 && back.route_back[0] == 1 &&
          back.snr_back_count == 1 && back.snr_back[0] == 8 && back.route_count == 0);
    RouteDiscovery full = {};
    full.route_count = kRouteSize;
    n = encodeRouteDiscovery(full, buf, sizeof(buf));
    buf[1] += 4;                                        // a ninth node
    uint8_t nine[64];
    std::memcpy(nine, buf, n);
    std::memset(nine + n, 0, 4);
    CHECK(!decodeRouteDiscovery(nine, n + 4, back));
    const uint8_t loud[] = {0x10, 0xC8, 0x01};          // SNR 200
    CHECK(!decodeRouteDiscovery(loud, sizeof(loud), back));
    CHECK(!decodeRouteDiscovery(expect.data(), expect.size() - 1, back));
}

TEST(mt_trace_append, "UNIT-MT-088", "A node adds itself and its SNR to a traceroute, towards or back, filling hops nobody added, never past 8") {
    RouteDiscovery r = {};
    traceAppend(r, true, 0, 10, 0xB2u, false);
    CHECK(r.route_count == 1 && r.route[0] == 0xB2u && r.snr_towards_count == 1 && r.snr_towards[0] == 10);
    traceAppend(r, true, 3, -128, 0xC3u, false);        // two hops added nothing
    CHECK(r.route_count == 4 && r.route[1] == kBroadcast && r.route[2] == kBroadcast && r.route[3] == 0xC3u);
    CHECK(r.snr_towards_count == 4 && r.snr_towards[1] == kUnknownSnr && r.snr_towards[2] == kUnknownSnr &&
          r.snr_towards[3] == -127);
    traceAppend(r, false, -1, 5, 0xD4u, true);          // back, to us: the SNR alone; hops unknown
    CHECK(r.route_back_count == 0 && r.snr_back_count == 1 && r.snr_back[0] == 5 && r.route_count == 4);
    RouteDiscovery f = {};
    for (int i = 0; i < 10; i++) traceAppend(f, true, -1, 1, 0x100u + (uint32_t)i, false);
    CHECK(f.route_count == kRouteSize && f.snr_towards_count == kRouteSize && f.route[7] == 0x107u);
}

namespace {
size_t traceFrame(uint32_t to, uint32_t from, uint32_t id, uint8_t flags, const RouteDiscovery& r,
                  uint32_t request_id, bool want_response, uint8_t* frame) {
    uint8_t route[255], pb[255];
    Data d = {};
    d.portnum = PORT_TRACEROUTE;
    d.payload = route;
    d.payload_len = encodeRouteDiscovery(r, route, sizeof(route));
    d.request_id = request_id;
    d.want_response = want_response;
    d.has_bitfield = true;
    size_t n = encodeData(d, pb, sizeof(pb));
    Header h = {to, from, id, flags, 0x08, 0, 0};
    writeHeader(h, frame);
    std::memcpy(frame + kHeaderLen, pb, n);
    ctrCrypt(refAes, kDefaultChannelKey, from, id, frame + kHeaderLen, n);
    return kHeaderLen + n;
}

bool openTrace(const uint8_t* frame, size_t n, Header& h, Data& d, RouteDiscovery& r, uint8_t* plain) {
    if (!parseHeader(frame, n, h)) return false;
    std::memcpy(plain, frame + kHeaderLen, n - kHeaderLen);
    return ctrCrypt(refAes, kDefaultChannelKey, h.from, h.id, plain, n - kHeaderLen) &&
           decodeData(plain, n - kHeaderLen, d) && d.portnum == PORT_TRACEROUTE &&
           decodeRouteDiscovery(d.payload, d.payload_len, r);
}
}  // namespace

TEST(mt_traceroute, "UNIT-MT-089", "A traceroute's repeat carries our hop, one to us is answered with the route and our SNR, and a multi-hop one to everyone is not") {
    Bridge rl = makeNode(0xB2B2B2B2u, "relay", 9), c = makeNode(0xC3C3C3C3u, "gamma", 3);
    rl.setRelay(true);
    uint8_t frame[kMaxFrame], relay[kMaxFrame], plain[kMaxFrame], reply[kMaxFrame];
    size_t relay_len;
    Header h;
    Data d;
    RouteDiscovery r = {};
    // A asks C; the relay repeats it with itself and its SNR added, request intact.
    size_t n = traceFrame(0xC3C3C3C3u, 0xA1A1A1A1u, 0x501u, 0x63, r, 0, true, frame);
    Capture cr;
    CHECK(rl.handleFrame(frame, n, 10, cr, relay, &relay_len) == RX_HANDLED && relay_len > n && cr.traces.empty());
    CHECK(openTrace(relay, relay_len, h, d, r, plain) && h.id == 0x501u && h.hopLimit() == 2 && d.want_response &&
          d.has_bitfield && r.route_count == 1 && r.route[0] == 0xB2B2B2B2u && r.snr_towards_count == 1 &&
          r.snr_towards[0] == 10);
    // C answers: the route, its SNR after it, the request's id, back on the channel.
    Capture cc;
    CHECK(c.handleFrame(relay, relay_len, -6, cc, frame, &n) == RX_HANDLED && cc.traces.size() == 1);
    const TraceAsk& ask = cc.traces[0];
    CHECK(ask.from == 0xA1A1A1A1u && ask.id == 0x501u && ask.channel_id == 3 && ask.reply_hops == 3 &&
          ask.route.route_count == 1 && ask.route.snr_towards_count == 2 && ask.route.snr_towards[1] == -6);
    size_t k = c.buildTraceReply(ask, reply, sizeof(reply));
    CHECK(k > 0 && openTrace(reply, k, h, d, r, plain) && h.to == 0xA1A1A1A1u && h.from == 0xC3C3C3C3u &&
          h.hopLimit() == 3 && d.request_id == 0x501u && !d.want_response && r.route_count == 1 &&
          r.snr_towards_count == 2);
    // The answer through the relay: the relay goes on the way back.
    CHECK(rl.handleFrame(reply, k, 7, cr, relay, &relay_len) == RX_HANDLED && relay_len > 0);
    CHECK(openTrace(relay, relay_len, h, d, r, plain) && d.request_id == 0x501u && r.route_back_count == 1 &&
          r.route_back[0] == 0xB2B2B2B2u && r.snr_back_count == 1 && r.snr_back[0] == 7 && r.route_count == 1);
    // No answer asked, a multi-hop one to everyone: nothing. A zero-hop one to everyone: answered, with us in it.
    RouteDiscovery empty = {};
    Capture quiet;
    n = traceFrame(0xC3C3C3C3u, 0xA1A1A1A1u, 0x502u, 0x63, empty, 0, false, frame);
    CHECK(c.handleFrame(frame, n, 0, quiet, relay, &relay_len) == RX_HANDLED);
    n = traceFrame(kBroadcast, 0xA1A1A1A1u, 0x503u, 0x62, empty, 0, true, frame);
    CHECK(c.handleFrame(frame, n, 0, quiet, relay, &relay_len) == RX_HANDLED && quiet.traces.empty());
    n = traceFrame(kBroadcast, 0xA1A1A1A1u, 0x504u, 0x00, empty, 0, true, frame);
    CHECK(c.handleFrame(frame, n, 4, quiet, relay, &relay_len) == RX_HANDLED && quiet.traces.size() == 1 &&
          quiet.traces[0].route.route_count == 1 && quiet.traces[0].route.route[0] == 0xC3C3C3C3u &&
          quiet.traces[0].reply_hops == 0);
}

namespace {
size_t positionFrame(uint32_t to, uint32_t from, uint32_t id, uint8_t flags, const Position& p, bool want_response,
                     uint8_t* frame) {
    uint8_t pos[64], pb[255];
    Data d = {};
    d.portnum = PORT_POSITION;
    d.payload = pos;
    d.payload_len = encodePosition(p, pos, sizeof(pos));
    d.want_response = want_response;
    d.has_bitfield = true;
    size_t n = encodeData(d, pb, sizeof(pb));
    Header h = {to, from, id, flags, 0x08, 0, 0};
    writeHeader(h, frame);
    std::memcpy(frame + kHeaderLen, pb, n);
    ctrCrypt(refAes, kDefaultChannelKey, from, id, frame + kHeaderLen, n);
    return kHeaderLen + n;
}
}  // namespace

TEST(mt_position_request, "UNIT-MT-091", "A position to us or to everyone asking for ours is reported with its channel, and answered to its sender with its id") {
    Bridge c = makeNode(0xC3C3C3C3u, "gamma", 3);
    uint8_t frame[kMaxFrame], relay[kMaxFrame], plain[kMaxFrame];
    size_t relay_len;
    Position theirs = {};
    theirs.has_lat = theirs.has_lon = true;
    theirs.lat_i = 413870000;
    theirs.lon_i = 21700000;
    // To us, with their position and an ACK asked: both reported.
    Capture cc;
    size_t n = positionFrame(0xC3C3C3C3u, 0xA1A1A1A1u, 0x601u, 0x6B, theirs, true, frame);
    CHECK(c.handleFrame(frame, n, -8, cc, relay, &relay_len) == RX_HANDLED);
    CHECK(cc.positions.size() == 1 && cc.positions[0].first == 0xA1A1A1A1u && cc.position_asks.size() == 1);
    const PositionAsk ask = cc.position_asks[0];
    CHECK(ask.from == 0xA1A1A1A1u && ask.id == 0x601u && ask.channel_id == 3 &&
          ask.reply_hops == 2 && ask.want_ack);
    // The answer: our position to the asker, on its channel, with its id.
    Position ours = {};
    ours.has_lat = ours.has_lon = true;
    ours.lat_i = 415000000;
    ours.lon_i = 20000000;
    ours.time = 1800000000u;
    size_t k = c.buildPositionReply(ask, ours, frame, sizeof(frame));
    Header h;
    Data d;
    Position got;
    CHECK(k > 0 && parseHeader(frame, k, h) && h.to == 0xA1A1A1A1u && h.from == 0xC3C3C3C3u && h.hopLimit() == 2 &&
          h.wantAck());
    std::memcpy(plain, frame + kHeaderLen, k - kHeaderLen);
    CHECK(ctrCrypt(refAes, kDefaultChannelKey, h.from, h.id, plain, k - kHeaderLen) && decodeData(plain, k - kHeaderLen, d) &&
          d.portnum == PORT_POSITION && d.request_id == 0x601u && !d.want_response &&
          decodePosition(d.payload, d.payload_len, got) && got.lat_i == 415000000 && got.lon_i == 20000000 &&
          got.time == 1800000000u);
    // An empty request to everyone is asked too; one to another node or without want_response is not.
    Position none = {};
    Capture quiet;
    n = positionFrame(kBroadcast, 0xA1A1A1A1u, 0x602u, 0x63, none, true, frame);
    CHECK(c.handleFrame(frame, n, 0, quiet, relay, &relay_len) == RX_HANDLED && quiet.position_asks.size() == 1 &&
          quiet.positions.empty() && !quiet.position_asks[0].want_ack);
    n = positionFrame(0xD4D4D4D4u, 0xA1A1A1A1u, 0x603u, 0x63, theirs, true, frame);
    CHECK(c.handleFrame(frame, n, 0, quiet, relay, &relay_len) == RX_HANDLED && quiet.position_asks.size() == 1);
    n = positionFrame(0xC3C3C3C3u, 0xA1A1A1A1u, 0x604u, 0x63, theirs, false, frame);
    CHECK(c.handleFrame(frame, n, 0, quiet, relay, &relay_len) == RX_HANDLED && quiet.position_asks.size() == 1);
}

TEST(mt_trace_start, "UNIT-MT-093", "Our traceroute asks for an answer and an ACK; its answer to us gets our SNR on the way back, and an ACK only when heard from its sender") {
    Bridge a = makeNode(0xA1A1A1A1u, "alpha", 7), rl = makeNode(0xB2B2B2B2u, "relay", 9), c = makeNode(0xC3C3C3C3u, "gamma", 3);
    rl.setRelay(true);
    uint8_t frame[kMaxFrame], relay[kMaxFrame], plain[kMaxFrame], reply[kMaxFrame];
    size_t relay_len, n2;
    uint32_t id = 0;
    Header h;
    Data d;
    RouteDiscovery r;
    size_t n = a.buildTraceStart(3, 0xC3C3C3C3u, frame, sizeof(frame), &id);
    CHECK(n > 0 && id != 0 && a.buildTraceStart(9, 0xC3C3C3C3u, plain, sizeof(plain), &id) == 0);
    CHECK(openTrace(frame, n, h, d, r, plain) && h.to == 0xC3C3C3C3u && h.wantAck() && d.want_response &&
          d.request_id == 0 && r.route_count == 0 && r.snr_towards_count == 0);
    const uint32_t sent_id = h.id;
    // Through the relay to C, which answers; the answer comes back through the relay.
    Capture cr, cc, ca;
    CHECK(rl.handleFrame(frame, n, 10, cr, relay, &relay_len) == RX_HANDLED && relay_len > 0);
    CHECK(c.handleFrame(relay, relay_len, -6, cc, frame, &n2) == RX_HANDLED && cc.traces.size() == 1);
    size_t k = c.buildTraceReply(cc.traces[0], reply, sizeof(reply));
    CHECK(k > 0 && rl.handleFrame(reply, k, 7, cr, relay, &relay_len) == RX_HANDLED && relay_len > 0);
    CHECK(a.handleFrame(relay, relay_len, 5, ca, frame, &n2) == RX_HANDLED && ca.trace_answers.size() == 1 &&
          ca.traces.empty());
    const TraceAnswer& t = ca.trace_answers[0];
    CHECK(t.from == 0xC3C3C3C3u && t.request_id == sent_id && t.channel_id == 3 && !t.ack);
    CHECK(t.route.route_count == 1 && t.route.route[0] == 0xB2B2B2B2u && t.route.snr_towards_count == 2 &&
          t.route.snr_towards[0] == 10 && t.route.snr_towards[1] == -6 && t.route.route_back_count == 1 &&
          t.route.route_back[0] == 0xB2B2B2B2u && t.route.snr_back_count == 2 && t.route.snr_back[0] == 7 &&
          t.route.snr_back[1] == 5);
    // Heard straight from C, the answer that asks for an ACK is owed one.
    Bridge a2 = makeNode(0xA1A1A1A1u, "alpha", 7);
    Capture direct;
    CHECK(a2.handleFrame(reply, k, 4, direct, frame, &n2) == RX_HANDLED && direct.trace_answers.size() == 1 &&
          direct.trace_answers[0].ack && direct.trace_answers[0].id != 0);
    // Relayed by a sender that leaves hop_start unset: not heard from its sender, so no ACK.
    relay[12] = (uint8_t)(relay[12] & ~0xE0);
    Bridge a3 = makeNode(0xA1A1A1A1u, "alpha", 7);
    Capture old;
    CHECK(a3.handleFrame(relay, relay_len, 5, old, frame, &n2) == RX_HANDLED && old.trace_answers.size() == 1 &&
          !old.trace_answers[0].ack);
}

TEST(mt_trace_run, "UNIT-MT-094", "Our traceroute waits 30 s after the last, keeps the answer of the last one only, and shows the route out and back, or no answer") {
    TraceRun t;
    char out[200];
    t.format(out, sizeof(out), 0);
    CHECK(std::string(out) == "> none" && t.waitMs(5) == 0);
    t.started(0xC3C3C3C3u, 0x77u, 1000);
    CHECK(t.waitMs(1000) == TraceRun::kCooldownMs && t.waitMs(1000 + TraceRun::kCooldownMs) == 0);
    t.format(out, sizeof(out), 5500);
    CHECK(std::string(out) == "> !c3c3c3c3 waiting 4s");
    RouteDiscovery r = {};
    r.route_count = 2; r.route[0] = 0xB2B2B2B2u; r.route[1] = kBroadcast;
    r.snr_towards_count = 3; r.snr_towards[0] = 25; r.snr_towards[1] = kUnknownSnr; r.snr_towards[2] = -14;
    r.route_back_count = 1; r.route_back[0] = 0xB2B2B2B2u;
    r.snr_back_count = 2; r.snr_back[0] = 1; r.snr_back[1] = 16;
    CHECK(!t.answered(0xD4D4D4D4u, 0x77u, r, 4000) && !t.answered(0xC3C3C3C3u, 0x78u, r, 4000));
    CHECK(t.answered(0xC3C3C3C3u, 0x77u, r, 4000) && !t.answered(0xC3C3C3C3u, 0x77u, r, 4100));
    t.format(out, sizeof(out), 9000);
    CHECK(std::string(out) == "> !c3c3c3c3 in 3s: me > !b2b2b2b2 6.2dB > ? ?dB > !c3c3c3c3 -3.5dB\n!c3c3c3c3 > !b2b2b2b2 0.2dB > me 4.0dB");
    char small[12];
    t.format(small, sizeof(small), 9000);
    CHECK(std::string(small) == "> !c3c3c...");
    TraceRun w;
    w.started(1, 1, 0xFFFFF000u);
    CHECK(w.waitMs(0x00001000u) == TraceRun::kCooldownMs - 0x2000u);
    w.format(out, sizeof(out), 0x00001000u + TraceRun::kCooldownMs);
    CHECK(std::string(out) == "> !00000001 no answer");
}

TEST(mt_trace_node, "UNIT-MT-095", "A node to trace is 8 hex digits, or the last 4 of exactly one node heard in the last two hours") {
    uint32_t node = 0;
    uint16_t suffix = 0;
    CHECK(parseNode("!c99a6ef5", node) && node == 0xC99A6EF5u && !parseNode("6ef5", node) && !parseNode("00000000", node));
    CHECK(parseNodeSuffix("6ef5", suffix) && suffix == 0x6EF5 && parseNodeSuffix("!6EF5", suffix) && suffix == 0x6EF5);
    CHECK(!parseNodeSuffix("6ef", suffix) && !parseNodeSuffix("6ef5a", suffix) && !parseNodeSuffix("6efg", suffix));
    OnlineNodes o;
    uint32_t found[2];
    o.heard(0xC99A6EF5u, 100);
    o.heard(0x12346EF5u, 200);
    o.heard(0xAAAA0001u, 300);
    CHECK(o.withSuffix(0x0001, 300, found, 2) == 1 && found[0] == 0xAAAA0001u);
    CHECK(o.withSuffix(0x6EF5, 300, found, 2) == 2);
    CHECK(o.withSuffix(0x6EF5, 150 + OnlineNodes::kOnlineS, found, 2) == 1 && found[0] == 0x12346EF5u);
    CHECK(o.withSuffix(0xBEEF, 300, found, 2) == 0);
}

TEST(mt_position_reply_gate, "UNIT-MT-092", "A position request is answered at most once every 3 minutes, wrap-safe") {
    PositionReplyGate g;
    CHECK(g.clear(0) && g.clear(0xFFFFFFFFu));
    g.sent(1000);
    CHECK(!g.clear(1000) && !g.clear(1000 + PositionReplyGate::kGapMs - 1) && g.clear(1000 + PositionReplyGate::kGapMs));
    PositionReplyGate w;
    w.sent(0xFFFFF000u);
    CHECK(!w.clear(0x00001000u) && w.clear(0xFFFFF000u + PositionReplyGate::kGapMs));
}

TEST(mt_channel_util, "UNIT-MT-080", "Channel utilisation is the busy time of the last minute, in ten-second buckets, wrap-safe") {
    ChannelUtil u;
    u.note(0, 5000);                     // the first note only sets the running total
    CHECK(u.below(0, 1));
    u.note(1000, 5000 + 24000);          // 24 s busy in the first bucket: 40 % of a minute
    CHECK(!u.below(1000, 40) && u.below(1000, 41));
    CHECK(!u.below(59999, 40));          // still inside the minute
    CHECK(u.below(60000, 1));            // the bucket of 0..10 s has gone
    u.note(300000, 5000 + 24000 + 3000); // after minutes of silence, it counts now
    CHECK(!u.below(300000, 5) && u.below(300000, 6));
    CHECK(u.below(370000, 1));
    ChannelUtil w;
    w.note(0xFFFFF000u, 0);
    w.note(0x00001000u, 30000);          // the clock wrapped: 8 s later, half a minute busy
    CHECK(!w.below(0x00001000u, 50) && w.below(0x00001000u, 51));
}

TEST(mt_online_nodes, "UNIT-MT-081", "Nodes online are those heard in the last two hours; a full table forgets the one heard longest ago") {
    OnlineNodes o;
    o.heard(1, 100);
    o.heard(2, 200);
    o.heard(1, 300);                     // heard again: one node
    CHECK(o.count(300) == 2);
    CHECK(o.count(100 + OnlineNodes::kOnlineS) == 2);   // node 1 was heard again at 300
    CHECK(o.count(200 + OnlineNodes::kOnlineS) == 1);
    CHECK(o.count(300 + OnlineNodes::kOnlineS) == 0);
    OnlineNodes f;
    for (uint32_t i = 0; i < (uint32_t)OnlineNodes::kSlots; i++) f.heard(1000 + i, 10 + i);
    CHECK(f.count(100) == (uint32_t)OnlineNodes::kSlots);
    f.heard(9999, 200);                  // forgets node 1000, the oldest
    f.heard(1001, 201);                  // still known: no other node is forgotten
    CHECK(f.count(201) == (uint32_t)OnlineNodes::kSlots);
    CHECK(f.count(73 + OnlineNodes::kOnlineS) == 2);  // only 9999 and 1001 heard since
    OnlineNodes w;
    w.heard(5, 0xFFFFFFF0u);
    CHECK(w.count(0x00000100u) == 1);
    CHECK(w.has(5, 0x00000100u) && !w.has(6, 0x00000100u) && !w.has(5, 0xFFFFFFF0u + OnlineNodes::kOnlineS));
}

TEST(mt_nodeinfo_timeout, "UNIT-MT-082", "Our NodeInfo waits 30 minutes, longer above 40 nodes online by 2^sf/(bw*100) per node, never for a router") {
    const uint32_t base = 30u * 60u * 1000u;
    CHECK(nodeInfoTimeoutMs(ROLE_CLIENT, 0, 11, 250.0f) == base);
    CHECK(nodeInfoTimeoutMs(ROLE_CLIENT, 40, 11, 250.0f) == base);
    CHECK(nodeInfoTimeoutMs(ROLE_CLIENT, 45, 11, 250.0f) == 2537280u);  // LongFast: 1 + 5 * 0.08192
    CHECK(nodeInfoTimeoutMs(ROLE_CLIENT_BASE, 60, 9, 250.0f) == 2537280u);  // MediumFast: 1 + 20 * 0.02048
    CHECK(nodeInfoTimeoutMs(ROLE_ROUTER, 64, 11, 250.0f) == base);
    CHECK(nodeInfoTimeoutMs(ROLE_ROUTER_LATE, 64, 11, 250.0f) == base);
    CHECK(nodeInfoTimeoutMs(ROLE_CLIENT, 2000, 12, 7.8f) == 2147483647u);  // saturates
}

TEST(mt_nodeinfo_gate, "UNIT-MT-083", "A node that asked within 12 hours is not answered, every request restarts that, and our NodeInfo keeps its timeout") {
    NodeInfoGate g;
    const uint32_t h12 = NodeInfoGate::kAskedS;
    CHECK(!g.askedRecently(7, 1000));
    CHECK(g.askedRecently(7, 1000 + h12 - 1));       // asked again: held back, and remembered
    CHECK(g.askedRecently(7, 1000 + 2 * h12 - 2));   // the last request counts, not the first
    CHECK(!g.askedRecently(7, 1000 + 3 * h12));
    CHECK(!g.askedRecently(8, 1000));                // another node is independent
    NodeInfoGate f;
    for (uint32_t i = 0; i < (uint32_t)NodeInfoGate::kAskers; i++) CHECK(!f.askedRecently(100 + i, 10 + i));
    CHECK(!f.askedRecently(999, 50));                // forgets node 100, which asked first
    CHECK(!f.askedRecently(100, 60));
    CHECK(f.askedRecently(999, 70));
    NodeInfoGate w;
    CHECK(!w.askedRecently(3, 0xFFFFFF00u));
    CHECK(w.askedRecently(3, 0x00000100u));
    // The timeout since our last NodeInfo, and the short one for a node that waits for it.
    NodeInfoGate t;
    const uint32_t timeout = 30u * 60u * 1000u;
    CHECK(t.clear(5, timeout, false));               // nothing sent yet
    t.sent(1000);
    CHECK(!t.clear(1000 + timeout - 1, timeout, false) && t.clear(1000 + timeout, timeout, false));
    CHECK(!t.clear(1000 + NodeInfoGate::kShortMs - 1, timeout, true));
    CHECK(t.clear(1000 + NodeInfoGate::kShortMs, timeout, true));
    t.sent(0xFFFFFFF0u);
    CHECK(!t.clear(0x00000100u, timeout, false));
}

TEST(mt_favourite_asks, "UNIT-MT-028", "Marking a favourite asks only on the change, and only when a name or key is missing") {
    CHECK(favouriteAsksNodeInfo(false, true, false, false));
    CHECK(favouriteAsksNodeInfo(false, true, true, false));
    CHECK(favouriteAsksNodeInfo(false, true, false, true));
    CHECK(!favouriteAsksNodeInfo(false, true, true, true));
    CHECK(!favouriteAsksNodeInfo(true, true, false, false));   // already a favourite
    CHECK(!favouriteAsksNodeInfo(false, false, false, false)); // not marked
    CHECK(!favouriteAsksNodeInfo(true, false, false, false));  // unmarked
}

TEST(mt_contact_needs_nodeinfo, "UNIT-MT-055", "A NodeInfo makes a contact only with a name and a key") {
    CHECK(!createsContact(false, false));   // no name, no key
    CHECK(!createsContact(false, true));    // key but no name
    CHECK(!createsContact(true, false));    // NodeInfo before Meshtastic 2.5: no key
    CHECK(createsContact(true, true));      // a complete NodeInfo
}

TEST(contact_change, "UNIT-MT-029", "Only a new record or a changed name, type or position is worth writing") {
    ContactInfo c = {};
    c.type = 1; c.gps_lat = 10; c.gps_lon = 20;
    std::strcpy(c.name, "Alpha (MT)");
    ContactSnapshot before = {true, 1, 10, 20, {}};
    std::strcpy(before.name, "Alpha (MT)");
    CHECK(!contactChangedSubstantively(before, c));                     // a bare re-advert
    ContactSnapshot unknown = before;
    unknown.known = false;
    CHECK(contactChangedSubstantively(unknown, c));                     // not stored before
    ContactSnapshot t = before; t.type = 2;
    CHECK(contactChangedSubstantively(t, c));
    ContactSnapshot la = before; la.gps_lat = 11;
    CHECK(contactChangedSubstantively(la, c));
    ContactSnapshot lo = before; lo.gps_lon = 21;
    CHECK(contactChangedSubstantively(lo, c));
    ContactSnapshot nm = before; std::strcpy(nm.name, "Beta (MT)");
    CHECK(contactChangedSubstantively(nm, c));
}

TEST(mt_relay_class, "UNIT-MT-030", "Text, ACK, NodeInfo, traceroute and position are essential; the rest is repeated only in all") {
    CHECK(relayClassOf(PORT_TEXT) == RelayClass::Essential);
    CHECK(relayClassOf(PORT_ROUTING) == RelayClass::Essential);
    CHECK(relayClassOf(PORT_NODEINFO) == RelayClass::Essential);
    CHECK(relayClassOf(PORT_TRACEROUTE) == RelayClass::Essential);
    CHECK(relayClassOf(PORT_POSITION) == RelayClass::Essential);
    CHECK(relayClassOf(67) == RelayClass::Other);  // telemetry
    CHECK(relayClassOf(0) == RelayClass::Other);

    Bridge a = makeNode(0xA1A1A1A1u, "alpha", 1), r = makeNode(0xD4D4D4D4u, "delta", 2);
    r.setRelay(true);
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len = 0;
    RelayClass cls = RelayClass::Other;
    Capture cap;
    size_t n = a.buildText(3, kBroadcast, "hola", 4, frame, sizeof(frame));
    CHECK(r.handleFrame(frame, n, 0, cap, relay, &relay_len, &cls) == RX_HANDLED);
    CHECK(relay_len == n && cls == RelayClass::Essential);
    Position pos = {};
    pos.has_lat = pos.has_lon = true;
    pos.lat_i = 414000000;
    pos.lon_i = 21700000;
    n = a.buildPosition(3, pos, frame, sizeof(frame));
    CHECK(r.handleFrame(frame, n, 0, cap, relay, &relay_len, &cls) == RX_HANDLED);
    CHECK(relay_len == n && cls == RelayClass::Essential);
}

TEST(mt_relay_table, "UNIT-MT-054", "Repeat decision for every port in essential and all, held or opaque channel") {
    struct Row { uint32_t port; bool held; bool essential; bool all; };
    const Row rows[] = {
        {PORT_TEXT, true, true, true},
        {PORT_ROUTING, true, true, true},
        {PORT_NODEINFO, true, true, true},
        {PORT_TRACEROUTE, true, true, true},
        {PORT_POSITION, true, true, true},
        {67, true, false, true},  // telemetry
        {0, false, true, true},   // opaque channel: port unknown
    };
    for (const Row &r : rows) {
        RelayClass cls = r.held ? relayClassOf(r.port) : RelayClass::Essential;
        CHECK(repeatsInMode(false, cls) == r.essential);
        CHECK(repeatsInMode(true, cls) == r.all);
    }

    // relay off and relay.opaque off decide in the bridge, before the class.
    Bridge a(refAes);
    a.setSelf(0xA1A1A1A1u, "alpha", "ZN", 1);
    uint8_t psk[16];
    for (int i = 0; i < 16; i++) psk[i] = (uint8_t)(0x40 + i);
    CHECK(a.setChannel(1, "private", psk, 16));
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t n = a.buildText(1, kBroadcast, "secreto", 7, frame, sizeof(frame));
    CHECK(!looksLikeMeshCore(frame, n, 0));
    Bridge r = makeNode(0xD4D4D4D4u, "delta", 2);
    Capture cap;
    size_t relay_len = 0;
    RelayClass cls = RelayClass::Other;
    r.setRelay(false); r.setRelayOpaque(true);
    CHECK(r.handleFrame(frame, n, 0, cap, relay, &relay_len, &cls) == RX_NOT_MESHTASTIC);
    r.setRelay(true); r.setRelayOpaque(false);
    CHECK(r.handleFrame(frame, n, 0, cap, relay, &relay_len, &cls) == RX_NOT_MESHTASTIC);
    r.setRelayOpaque(true);
    CHECK(r.handleFrame(frame, n, 0, cap, relay, &relay_len, &cls) == RX_OPAQUE && relay_len == n);
    CHECK(cls == RelayClass::Essential && repeatsInMode(false, cls));
}

TEST(mt_opaque_relay, "UNIT-MT-031", "A frame of a channel we hold no key for is repeated only when asked, and never as MeshCore") {
    Bridge a(refAes);
    a.setSelf(0xA1A1A1A1u, "alpha", "ZN", 1);
    uint8_t psk[16];
    for (int i = 0; i < 16; i++) psk[i] = (uint8_t)(0x40 + i);
    CHECK(a.setChannel(1, "private", psk, 16));
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t n = a.buildText(1, kBroadcast, "secreto", 7, frame, sizeof(frame));
    CHECK(!looksLikeMeshCore(frame, n, 0));     // a broadcast starts 0xFF: protocol version 3, never MeshCore

    Bridge r = makeNode(0xD4D4D4D4u, "delta", 2);  // holds LongFast only
    Capture cap;
    size_t relay_len = 0;
    RelayClass cls = RelayClass::Other;
    CHECK(r.handleFrame(frame, n, 0, cap, relay, &relay_len, &cls) == RX_NOT_MESHTASTIC);
    r.setRelay(true);
    CHECK(r.handleFrame(frame, n, 0, cap, relay, &relay_len, &cls) == RX_NOT_MESHTASTIC);
    r.setRelayOpaque(true);
    CHECK(r.handleFrame(frame, n, 0, cap, relay, &relay_len, &cls) == RX_OPAQUE);
    Header h, hr;
    CHECK(parseHeader(frame, n, h) && relay_len == n && parseHeader(relay, relay_len, hr));
    CHECK(hr.hopLimit() == h.hopLimit() - 1 && hr.relay == 0xD4 && hr.id == h.id && hr.from == h.from);
    CHECK(cls == RelayClass::Essential && cap.texts.empty());
    CHECK(r.handleFrame(frame, n, 0, cap, relay, &relay_len, &cls) == RX_DUPLICATE && relay_len == n);  // the originator again
    frame[12] = (uint8_t)((frame[12] & ~0x07) | 1);  // a copy through a repeater
    CHECK(r.handleFrame(frame, n, 0, cap, relay, &relay_len, &cls) == RX_DUPLICATE && relay_len == 0);
}

TEST(mt_discriminate, "UNIT-MT-032", "A well formed MeshCore frame is never taken for Meshtastic") {
    // GRP_TXT flood: header 0x15, no path, channel hash + MAC + one block.
    uint8_t mc[1 + 1 + 3 + 16] = {0x15, 0x00, 0xAA, 0xBB, 0xCC};
    CHECK(looksLikeMeshCore(mc, sizeof(mc), 0xA1A1A1A1u));
    CHECK(!looksLikeMeshCore(mc, sizeof(mc) - 1, 0));       // not whole blocks
    uint8_t v2[sizeof(mc)];
    std::memcpy(v2, mc, sizeof(mc));
    v2[0] |= 0x80;                                         // payload version 2
    CHECK(!looksLikeMeshCore(v2, sizeof(v2), 0));
    std::memcpy(v2, mc, sizeof(mc));
    v2[1] = 0xC0;                                          // reserved path mode
    CHECK(!looksLikeMeshCore(v2, sizeof(v2), 0));
    v2[1] = 63;                                            // path runs past the frame
    CHECK(!looksLikeMeshCore(v2, sizeof(v2), 0));
    CHECK(!looksLikeMeshCore(mc, 1, 0));
    // Our own node number in the Meshtastic to/from fields vetoes it.
    uint8_t own[sizeof(mc)];
    std::memcpy(own, mc, sizeof(mc));
    own[0] = 0x15; own[1] = 0x00; own[2] = 0; own[3] = 0;
    uint32_t self = 0x00000015u;
    CHECK(!looksLikeMeshCore(own, sizeof(own), self) && looksLikeMeshCore(own, sizeof(own), 0));
    // Transport flood carries two 16-bit codes before the path length.
    uint8_t tr[1 + 4 + 1 + 3 + 16] = {0x14, 1, 2, 3, 4, 0, 0xAA, 0xBB, 0xCC};
    tr[0] = (uint8_t)((PAYLOAD_TYPE_GRP_TXT << 2) | ROUTE_TYPE_TRANSPORT_FLOOD);
    CHECK(looksLikeMeshCore(tr, sizeof(tr), 0));
    CHECK(!looksLikeMeshCore(tr, 5, 0));
}

static std::string mtCmd(RepeaterPrefs& p, const char* cmd, bool* changed = nullptr, bool standalone = true) {
    char reply[96] = "";
    CmdResult r = handleCommand(p, cmd, reply, sizeof(reply), standalone);
    if (changed) *changed = r.changed;
    return r.handled ? std::string(reply) : std::string("<not mine>");
}

TEST(mt_config_cli, "UNIT-MT-033", "mt. commands read and change the settings, reject bad values, and leave other commands alone") {
    RepeaterPrefs p;
    setDefaults(p, 3, RELAY_ALL, ROLE_CLIENT);
    bool ch = false;
    CHECK(mtCmd(p, "get z.mt.enable") == "> on" && mtCmd(p, "get z.mt.role") == "> client");
    CHECK(mtCmd(p, "get z.mt.relay") == "> all" && mtCmd(p, "get z.mt.relay.opaque") == "> on");
    CHECK(mtCmd(p, "get z.mt.channel") == "> SFNarrow (default key)");
    CHECK(mtCmd(p, "get dutycycle") == "<not mine>" && mtCmd(p, "set freq 869") == "<not mine>");
    CHECK(mtCmd(p, "get z.mt.nope").find("Error") == 0);

    CHECK(mtCmd(p, "set z.mt.role router_late", &ch) == "OK" && ch && p.role == ROLE_ROUTER_LATE);
    CHECK(mtCmd(p, "set z.mt.role router_late", &ch) == "OK" && !ch);  // same value: nothing to save
    CHECK(mtCmd(p, "set z.mt.role boss", &ch).find("Error") == 0 && !ch && p.role == ROLE_ROUTER_LATE);
    CHECK(mtCmd(p, "set z.mt.relay essential", &ch) == "OK" && p.relay == RELAY_ESSENTIAL);
    CHECK(mtCmd(p, "set z.mt.enable off", &ch) == "OK" && p.enable == 0);
    CHECK(mtCmd(p, "set z.mt.hops 7", &ch) == "OK" && p.hops == 7);
    CHECK(mtCmd(p, "set z.mt.hops 8", &ch).find("Error") == 0 && p.hops == 7);
    CHECK(mtCmd(p, "set z.mt.hops x", &ch).find("Error") == 0);
    CHECK(mtCmd(p, "set z.mt.nodeinfo 100", &ch) == "OK - 600 s" && p.nodeinfo_s == 600);  // raised to the floor
    CHECK(mtCmd(p, "set z.mt.nodeinfo 0", &ch) == "OK - 0 s" && p.nodeinfo_s == 0);
    CHECK(mtCmd(p, "set z.mt.telemetry 30", &ch) == "OK - 60 s");
}

TEST(mt_config_channel, "UNIT-MT-034", "The channel takes a name and an optional 1, 16 or 32 byte base64 key; a bad key changes nothing") {
    RepeaterPrefs p;
    setDefaults(p, 3, RELAY_ALL, ROLE_CLIENT);
    bool ch = false;
    CHECK(mtCmd(p, "set z.mt.channel Mesh AQ==", &ch) == "OK" && ch);
    CHECK(std::string(p.channel) == "Mesh" && p.psk_len == 1 && p.psk[0] == 1);
    CHECK(mtCmd(p, "set z.mt.channel Mesh AAECAwQFBgcICQoLDA0ODw==", &ch) == "OK" && ch);
    CHECK(p.psk_len == 16 && p.psk[0] == 0 && p.psk[15] == 15);
    CHECK(mtCmd(p, "get z.mt.channel") == "> Mesh (custom key)");
    CHECK(mtCmd(p, "set z.mt.channel Other", &ch) == "OK" && ch && p.psk_len == 16);  // key kept
    CHECK(mtCmd(p, "set z.mt.channel Other AAEC", &ch).find("Error") == 0 && !ch && p.psk_len == 16);
    CHECK(mtCmd(p, "set z.mt.channel Other !!!!", &ch).find("Error") == 0);
    CHECK(mtCmd(p, "set z.mt.channel TooLongChannelName", &ch).find("Error") == 0);
    CHECK(mtCmd(p, "set z.mt.channel", &ch).find("Error") == 0);
    CHECK(mtCmd(p, "set z.mt.channel Mesh AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=", &ch) == "OK" && ch);
    CHECK(p.psk_len == 32 && p.psk[0] == 0 && p.psk[31] == 31);
    CHECK(mtCmd(p, "get z.mt.channel") == "> Mesh (custom key)");
    CHECK(mtCmd(p, "set z.mt.channel Mesh AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA==", &ch).find("Error") == 0);
    CHECK(mtCmd(p, "set z.mt.channel Mesh AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", &ch).find("Error") == 0);
    CHECK(!ch && p.psk_len == 32);
    CHECK(mtCmd(p, "set z.mt.channel Mesh default", &ch) == "OK" && ch && p.psk_len == 1 && p.psk[0] == 1);
    CHECK(mtCmd(p, "set z.mt.channel.add Family AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=", &ch, false) == "OK" && ch);
    CHECK(mtCmd(p, "get z.mt.channels", &ch, false) == "> Family=key");
    CHECK(p.channels[0].psk_len == 32 && p.channels[0].psk[31] == 31);
    sanitize(p);
    CHECK(p.channels[0].psk_len == 32);
    uint8_t out[4];
    CHECK(base64Decode("AQ==", out, sizeof(out)) == 1 && out[0] == 1);
    CHECK(base64Decode("AAECAwQ", out, 4) == -1);  // would overflow
}

TEST(mt_config_sanitize, "UNIT-MT-035", "Out of range stored settings are put back in range") {
    RepeaterPrefs p;
    setDefaults(p, 3, RELAY_ALL, ROLE_CLIENT);
    CHECK(p.enable == 1 && p.hops == 3 && p.relay == RELAY_ALL && p.nodeinfo_s == 43200);
    p.enable = 9; p.role = 77; p.hops = 99; p.relay = 9; p.relay_opaque = 3;
    p.psk_len = 7; p.nodeinfo_s = 5; p.telemetry_s = 99999999;
    std::memset(p.channel, 0x01, sizeof(p.channel));  // control characters
    sanitize(p);
    CHECK(p.enable == 1 && p.role == ROLE_CLIENT && p.hops == 7 && p.relay == RELAY_ALL);
    CHECK(p.relay_opaque == 1 && p.psk_len == 1 && p.psk[0] == 1);
    CHECK(p.nodeinfo_s == 600 && p.telemetry_s == 86400);
    CHECK(std::string(p.channel) == "SFNarrow");
    CHECK(roleSendsEarly(ROLE_ROUTER) && !roleSendsEarly(ROLE_ROUTER_LATE));
}

TEST(mt_router_delay, "UNIT-MT-036", "A router waits at most 2 x cw slots, before the first slot a client may use") {
    const uint32_t slot = slotTimeMs(11, 250.0f);
    CHECK(earlyDelayMs(slot, 0) == 0);
    for (int snr = -80; snr <= 40; snr += 4) {
        uint8_t cw = rebroadcastCw((int8_t)snr);
        CHECK(earlyDelayMs(slot, 2u * cw - 1) < rebroadcastDelayMs(slot, 0));  // 2*cw <= 16 slots
    }
    // One window and one delay for both roles: a router draws from 2 x cw slots, a client from 2^cw.
    for (int snr = -80; snr <= 40; snr += 4) {
        uint8_t cw = rebroadcastCw((int8_t)snr);
        CHECK(relayWindow((int8_t)snr, true) == 2u * cw && relayWindow((int8_t)snr, false) == (1u << cw));
    }
    CHECK(windowDelayMs(TxWindow::Router, 0, slot, 3) == earlyDelayMs(slot, 3) && windowDelayMs(TxWindow::Client, 0, slot, 3) == rebroadcastDelayMs(slot, 3));
    Bridge b = makeNode(0xA1A1A1A1u, "alpha", 1);
    b.setRole(ROLE_ROUTER);
    uint8_t frame[kMaxFrame];
    size_t n = b.buildNodeInfo(3, frame, sizeof(frame));
    Bridge c = makeNode(0xB2B2B2B2u, "beta", 2);
    Capture cap;
    uint8_t relay[kMaxFrame];
    size_t relay_len = 0;
    CHECK(c.handleFrame(frame, n, 0, cap, relay, &relay_len) == RX_HANDLED && cap.users.size() == 1);
    CHECK(cap.users[0].second.role == ROLE_ROUTER);
}

// Node numbers whose last byte is the relay id Meshtastic puts in next_hop.
TEST(mt_tx_windows, "UNIT-MT-073", "Each role draws from its window, and a late router that heard a copy goes after the worst case of the client window") {
    CHECK(relayTxWindow(ROLE_ROUTER) == TxWindow::Router);
    CHECK(relayTxWindow(ROLE_ROUTER_LATE) == TxWindow::Late);
    CHECK(relayTxWindow(ROLE_CLIENT) == TxWindow::Client && relayTxWindow(ROLE_REPEATER) == TxWindow::Client);
    CHECK(relayTxWindow(ROLE_CLIENT_BASE) == TxWindow::Client);
    const uint32_t slot = 12;
    CHECK(windowSlots(TxWindow::Origin, 40, 0) == 8 && windowDelayMs(TxWindow::Origin, 40, slot, 7) == 7 * slot);
    for (int snr = -80; snr <= 40; snr += 4) {
        const int8_t s = (int8_t)snr;
        const uint32_t w = 1u << rebroadcastCw(s);
        CHECK(windowSlots(TxWindow::Client, s, 0) == w && windowSlots(TxWindow::Late, s, 0) == w && windowSlots(TxWindow::LateHeard, s, 0) == w);
        CHECK(windowSlots(TxWindow::Router, s, 0) == 2u * rebroadcastCw(s));
        CHECK(windowDelayMs(TxWindow::Late, s, slot, w - 1) == (16 + w - 1) * slot);
        CHECK(windowDelayMs(TxWindow::LateHeard, s, slot, 0) == (32 + w) * slot);      // after the worst case
        CHECK(windowDelayMs(TxWindow::LateHeard, s, slot, w - 1) < 2 * (16 + w) * slot);  // Meshtastic's clamp
    }
}

TEST(mt_next_hop, "UNIT-MT-037", "A frame is repeated when it names no next hop or names us; a fallback flood and an originator retry are repeated again") {
    Bridge a = makeNode(0xA1A1A1A1u, "alpha", 1);
    Bridge r = makeNode(0xD4D4D4D4u, "delta", 2);
    r.setRelay(true);
    uint8_t frame[kMaxFrame], heard[kMaxFrame], relay[kMaxFrame];
    size_t relay_len = 0;
    Capture cap;
    size_t n = a.buildText(3, kBroadcast, "uno", 3, frame, sizeof(frame));
    Header h;

    // Named for another node: not repeated, delivered once.
    std::memcpy(heard, frame, n);
    heard[14] = 0x77;
    heard[12] = (uint8_t)((heard[12] & ~0x07) | 2);  // came through a relay, one hop spent
    CHECK(r.handleFrame(heard, n, 0, cap, relay, &relay_len) == RX_HANDLED && relay_len == 0);
    // The same frame as a flood fallback is repeated, without delivering it twice.
    heard[14] = 0;
    CHECK(r.handleFrame(heard, n, 0, cap, relay, &relay_len) == RX_DUPLICATE && relay_len == n);
    CHECK(parseHeader(relay, relay_len, h) && h.hopLimit() == 1 && h.next_hop == 0 && h.relay == 0xD4);
    CHECK(cap.texts.size() == 1);
    // A third copy from a relay is not repeated again.
    CHECK(r.handleFrame(heard, n, 0, cap, relay, &relay_len) == RX_DUPLICATE && relay_len == 0);

    // Named for us: repeated, and the next hop is cleared (no route is kept).
    Bridge r2 = makeNode(0xE5E5E5E5u, "eps", 3);
    r2.setRelay(true);
    size_t n2 = a.buildText(3, kBroadcast, "dos", 3, frame, sizeof(frame));
    frame[14] = 0xE5;
    CHECK(r2.handleFrame(frame, n2, 0, cap, relay, &relay_len) == RX_HANDLED && relay_len == n2);
    CHECK(parseHeader(relay, relay_len, h) && h.next_hop == 0 && h.relay == 0xE5);
    // The originator sends it again (hop_start == hop_limit): repeated again, once per retry.
    frame[14] = 0;
    CHECK(r2.handleFrame(frame, n2, 0, cap, relay, &relay_len) == RX_DUPLICATE && relay_len == n2);
    // A copy from a relay, not the originator, is not.
    frame[12] = (uint8_t)((frame[12] & ~0x07) | 1);
    CHECK(r2.handleFrame(frame, n2, 0, cap, relay, &relay_len) == RX_DUPLICATE && relay_len == 0);

    // Never repeated: no hops left, our own frame, a frame for us alone.
    Bridge r3 = makeNode(0xF6F6F6F6u, "zeta", 4);
    r3.setRelay(true);
    size_t n3 = a.buildText(3, kBroadcast, "tres", 4, frame, sizeof(frame));
    frame[12] = (uint8_t)(frame[12] & ~0x07);
    CHECK(r3.handleFrame(frame, n3, 0, cap, relay, &relay_len) == RX_HANDLED && relay_len == 0);
    n3 = a.buildText(3, 0xF6F6F6F6u, "solo", 4, frame, sizeof(frame));
    CHECK(r3.handleFrame(frame, n3, 0, cap, relay, &relay_len) == RX_HANDLED && relay_len == 0);
}

TEST(mt_telemetry, "UNIT-MT-038", "Device metrics encode as Meshtastic's Telemetry and travel as a TELEMETRY_APP frame") {
    DeviceMetrics m = {};
    m.battery_level = 50; m.has_voltage = true; m.voltage = 3.7f;
    m.channel_utilization = 10.0f; m.air_util_tx = 1.0f; m.uptime_s = 300;
    uint8_t pb[48];
    size_t n = encodeTelemetry(m, pb, sizeof(pb));
    const uint8_t golden[] = {0x12, 0x14, 0x08, 0x32, 0x15, 0xCD, 0xCC, 0x6C, 0x40, 0x1D, 0x00, 0x00, 0x20, 0x41,
                              0x25, 0x00, 0x00, 0x80, 0x3F, 0x28, 0xAC, 0x02};
    CHECK(n == sizeof(golden) && std::memcmp(pb, golden, n) == 0);
    m.time = 0x01020304u;
    size_t nt = encodeTelemetry(m, pb, sizeof(pb));
    CHECK(nt == n + 5 && pb[0] == 0x0D && pb[1] == 0x04 && pb[4] == 0x01);  // time, fixed32 field 1
    m.has_voltage = false;                                                  // powered, no battery
    m.battery_level = 101;
    CHECK(encodeTelemetry(m, pb, sizeof(pb)) > 0 && encodeTelemetry(m, pb, 5) == 0);

    Bridge a = makeNode(0xA1A1A1A1u, "alpha", 1), b = makeNode(0xB2B2B2B2u, "beta", 2);
    uint8_t frame[kMaxFrame], plain[kMaxFrame];
    size_t fn = a.buildTelemetry(3, m, frame, sizeof(frame));
    Header h;
    CHECK(fn > kHeaderLen && parseHeader(frame, fn, h) && h.to == kBroadcast);
    std::memcpy(plain, frame + kHeaderLen, fn - kHeaderLen);
    ctrCrypt(refAes, kDefaultChannelKey, h.from, h.id, plain, fn - kHeaderLen);
    Data d;
    CHECK(decodeData(plain, fn - kHeaderLen, d) && d.portnum == PORT_TELEMETRY && d.payload_len > 0);
    CHECK(a.buildTelemetry(9, m, frame, sizeof(frame)) == 0);  // unknown channel
}

TEST(mt_config_roles, "UNIT-MT-039", "A companion has no channel or telemetry setting; its relay starts off; timers wrap") {
    RepeaterPrefs p;
    setDefaults(p, 7, RELAY_OFF, ROLE_CLIENT);
    CHECK(p.relay == RELAY_OFF && p.hops == 7 && p.enable == 1);
    bool ch = true;
    CHECK(mtCmd(p, "set z.mt.channel Mesh", &ch, false).find("Error") == 0 && !ch);
    CHECK(mtCmd(p, "get z.mt.telemetry", &ch, false).find("Error") == 0);
    CHECK(mtCmd(p, "set z.mt.relay all", &ch, false) == "OK" && ch && p.relay == RELAY_ALL);
    CHECK(mtCmd(p, "set z.mt.hops 2", &ch, false) == "OK" && p.hops == 2);
    Timer t;
    CHECK(!t.armed() && !t.due(0));
    t.arm(0xFFFFFF00u, 0x200);          // crosses the wrap
    CHECK(t.armed() && !t.due(0xFFFFFF00u) && !t.due(0x000000FFu) && t.due(0x00000100u) && t.due(0x5000u));
    t.stop();
    CHECK(!t.due(0x5000u));
    t.rearm(1000, true, 60);
    CHECK(t.armed() && t.at() == 61000u);
    t.rearm(2000, false, 60);                      // off
    CHECK(!t.armed());
    t.rearm(3000, true, 0);                        // on, but no period set
    CHECK(!t.armed());
}

TEST(mt_discriminate_shapes, "UNIT-MT-040", "Every MeshCore payload type, route and path width passes the shape test; Meshtastic broadcast and version 2/3 first bytes never do") {
    const struct { uint8_t type; size_t fixed; } kTypes[] = {
        {PAYLOAD_TYPE_REQ, 4}, {PAYLOAD_TYPE_RESPONSE, 4}, {PAYLOAD_TYPE_TXT_MSG, 4}, {PAYLOAD_TYPE_PATH, 4},
        {PAYLOAD_TYPE_ANON_REQ, 1 + PUB_KEY_SIZE + 2}, {PAYLOAD_TYPE_GRP_TXT, 3}, {PAYLOAD_TYPE_GRP_DATA, 3},
    };
    const uint8_t kRoutes[] = {ROUTE_TYPE_FLOOD, ROUTE_TYPE_DIRECT, ROUTE_TYPE_TRANSPORT_FLOOD, ROUTE_TYPE_TRANSPORT_DIRECT};
    uint8_t frame[MAX_TRANS_UNIT];

    for (auto t : kTypes) {
        for (uint8_t route : kRoutes) {
            for (uint8_t width = 0; width < 3; width++) {
                for (uint8_t hops = 0; hops < 4; hops++) {
                    for (size_t blocks = 1; blocks < 11; blocks++) {
                        size_t i = 0, payload = t.fixed + 16 * blocks;
                        std::memset(frame, 0x5A, sizeof(frame));
                        frame[i++] = (uint8_t)((t.type << PH_TYPE_SHIFT) | route);
                        if (route == ROUTE_TYPE_TRANSPORT_FLOOD || route == ROUTE_TYPE_TRANSPORT_DIRECT) i += 4;
                        frame[i++] = (uint8_t)((width << 6) | hops);
                        i += (size_t)hops * (width + 1);
                        if (payload > MAX_PACKET_PAYLOAD || i + payload > MAX_TRANS_UNIT) continue;  // not a legal MeshCore frame
                        CHECK(looksLikeMeshCore(frame, i + payload, 0));
                        CHECK(!looksLikeMeshCore(frame, i + payload - 1, 0));
                    }
                }
            }
        }
    }
    // Meshtastic broadcast starts with 0xFF (payload version 3); any "to" whose low byte has a version bit set is not MeshCore.
    Bridge a = makeNode(0xA1A1A1A1u, "alpha", 7);
    uint8_t mt[kMaxFrame];
    size_t n = a.buildText(3, kBroadcast, "hola", 4, mt, sizeof(mt));
    CHECK(n > 0 && !looksLikeMeshCore(mt, n, 0));
    for (uint32_t to : {0x123456C0u, 0x123456FFu, 0x00000080u, 0xDEADBE40u}) {
        n = a.buildText(3, to, "hola", 4, mt, sizeof(mt));
        CHECK(n > 0 && !looksLikeMeshCore(mt, n, 0));
    }
}

TEST(mt_own_window, "UNIT-MT-096", "A frame of our own waits in the origin window, ACKs, NAKs and answers included; only a bot's answer waits like a client's repeat") {
    CHECK(ownTxWindow(OwnFrame::Message) == TxWindow::Origin);
    CHECK(ownTxWindow(OwnFrame::Ack) == TxWindow::Origin);
    CHECK(ownTxWindow(OwnFrame::Nak) == TxWindow::Origin);
    CHECK(ownTxWindow(OwnFrame::Answer) == TxWindow::Origin);
    CHECK(ownTxWindow(OwnFrame::BotReply) == TxWindow::Client);
}

TEST(mt_origin_delay, "UNIT-MT-041", "On a quiet channel a frame of our own waits 0 to 7 slots, never as long as a client repeat") {
    const uint32_t slot = slotTimeMs(11, 250.0f);     // LongFast
    CHECK(slot == 28 && originWindow(0) == 8);
    CHECK(originDelayMs(slot, 0) == 0 && originDelayMs(slot, 7) == 7 * slot);
    for (uint32_t r = 0; r < originWindow(0); r++) {
        CHECK(originDelayMs(slot, r) < rebroadcastDelayMs(slot, 0));  // the first slot a client repeat can take
    }
}

TEST(mt_origin_util, "UNIT-MT-097", "The window of a frame of our own grows from 2^3 to 2^8 slots with the channel's utilisation, in steps of 20 points, as getTxDelayMsec's does") {
    // map(util, 0, 100, 3, 8) on whole percents: 20 points a step.
    CHECK(originWindow(0) == 8 && originWindow(19) == 8);
    CHECK(originWindow(20) == 16 && originWindow(39) == 16);
    CHECK(originWindow(40) == 32 && originWindow(60) == 64 && originWindow(80) == 128 && originWindow(99) == 128);
    CHECK(originWindow(100) == 256 && originWindow(250) == 256);
    // Only the origin window follows the utilisation; the repeat windows follow the SNR.
    for (int snr = -80; snr <= 40; snr += 4) {
        const int8_t s = (int8_t)snr;
        CHECK(windowSlots(TxWindow::Origin, s, 60) == 64);
        CHECK(windowSlots(TxWindow::Client, s, 100) == windowSlots(TxWindow::Client, s, 0));
        CHECK(windowSlots(TxWindow::Router, s, 100) == windowSlots(TxWindow::Router, s, 0));
        CHECK(windowSlots(TxWindow::LateHeard, s, 100) == windowSlots(TxWindow::LateHeard, s, 0));
    }
    // The utilisation is the busy share of the last minute, rounded down, as below() reads it.
    ChannelUtil u;
    CHECK(u.percent(0) == 0);
    u.note(0, 0);
    u.note(1000, 23999);                 // just under 40 %
    CHECK(u.percent(1000) == 39 && u.below(1000, 40));
    u.note(2000, 24000);
    CHECK(u.percent(2000) == 40 && !u.below(2000, 40));
    CHECK(originWindow(u.percent(2000)) == 32);
    CHECK(u.percent(60000) == 0);        // the busy bucket has gone
}

static std::string toHexStr(const uint8_t* b, size_t n) {
    static const char* d = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; i++) { s += d[b[i] >> 4]; s += d[b[i] & 15]; }
    return s;
}

TEST(mt_channel_slot, "UNIT-MT-042", "A channel's slot is #mt-<name> in lower case; its secret is the first 16 bytes of the SHA-256 of that name, as for a # channel") {
    char slot[kSlotNameMax];
    slotName("SFNarrow", slot);
    CHECK(std::string(slot) == "#mt-sfnarrow");
    slotName("Test 2", slot);
    CHECK(std::string(slot) == "#mt-test-2");
    slotName("Catalunya12", slot);  // the longest name still fits
    CHECK(std::string(slot) == "#mt-catalunya12");
    // Secrets of #test and #bot as a MeshCore companion holds them (read from a device).
    uint8_t secret[16];
    slotSecret("#test", refSha256, secret);
    CHECK(toHexStr(secret, 16) == "9cd8fcf22a47333b591d96a2b848b73f");
    slotSecret("#bot", refSha256, secret);
    CHECK(toHexStr(secret, 16) == "eb50a1bcb3e4e5d7bf69a57c9dada211");
    // Two channels that share a Meshtastic key get different secrets.
    uint8_t a[16], b[16];
    slotSecret("#mt-test", refSha256, a);
    slotSecret("#mt-bots", refSha256, b);
    CHECK(std::memcmp(a, b, 16) != 0);
}

TEST(mt_channel_table, "UNIT-MT-043", "z.mt.channel.add and .remove keep a table of channels on a companion; names differing only in case, a bad key and a ninth channel are refused") {
    RepeaterPrefs p;
    setDefaults(p, 3, RELAY_OFF, ROLE_CLIENT);
    bool ch = false;
    CHECK(mtCmd(p, "get z.mt.channels", &ch, false) == "> none" && !ch);
    CHECK(mtCmd(p, "set z.mt.channel.add SFNarrow", &ch, false) == "OK" && ch);
    CHECK(mtCmd(p, "set z.mt.channel.add Bots Ag==", &ch, false) == "OK" && ch);
    CHECK(mtCmd(p, "set z.mt.channel.add Mine AAECAwQFBgcICQoLDA0ODw==", &ch, false) == "OK" && ch);
    CHECK(mtCmd(p, "get z.mt.channels", &ch, false) == "> SFNarrow=1 Bots=2 Mine=key");
    const ChannelEntry* e = findChannel(p, "#mt-bots");
    CHECK(e && std::string(e->name) == "Bots" && e->psk_len == 1 && e->psk[0] == 2);
    e = findChannel(p, "#mt-mine");
    CHECK(e && e->psk_len == 16 && e->psk[15] == 0x0F);
    // Same slot name: refused, nothing changes.
    CHECK(mtCmd(p, "set z.mt.channel.add bots", &ch, false).find("Error") == 0 && !ch);
    CHECK(mtCmd(p, "set z.mt.channel.add Bad AAEC", &ch, false).find("Error") == 0 && !ch);
    CHECK(mtCmd(p, "set z.mt.channel.add", &ch, false).find("Error") == 0 && !ch);
    for (int i = 0; i < kTableMax - 3; i++) {
        char cmd[48];
        snprintf(cmd, sizeof(cmd), "set z.mt.channel.add C%d", i);
        CHECK(mtCmd(p, cmd, &ch, false) == "OK");
    }
    CHECK(mtCmd(p, "set z.mt.channel.add Nine", &ch, false).find("Error") == 0 && !ch);
    // Remove: the slot to free is reported, and an unknown name changes nothing.
    char reply[96];
    CmdResult r = handleCommand(p, "set z.mt.channel.remove BOTS", reply, sizeof(reply), false);
    CHECK(r.handled && r.changed && std::string(reply) == "OK" && std::string(r.removed) == "#mt-bots");
    CHECK(!findChannel(p, "#mt-bots"));
    CHECK(mtCmd(p, "set z.mt.channel.remove Bots", &ch, false).find("Error") == 0 && !ch);
    r = handleCommand(p, "set z.mt.channel.add Nine", reply, sizeof(reply), false);
    CHECK(r.changed && std::string(reply) == "OK" && std::string(r.added) == "#mt-nine");  // the freed entry is reused
    CHECK(mtCmd(p, "set z.mt.channel.add Nine", &ch, false).find("Error") == 0 && !ch);
    // A repeater has one channel of its own and no table; a companion has no primary channel to set.
    CHECK(mtCmd(p, "set z.mt.channel.add X", &ch, true).find("Error") == 0 && !ch);
    CHECK(mtCmd(p, "get z.mt.channels", &ch, true).find("Error") == 0);
    CHECK(mtCmd(p, "set z.mt.channel X", &ch, false).find("Error") == 0 && !ch);
}

TEST(mt_channel_sanitize, "UNIT-MT-044", "An entry with a bad name or key is cleared when the settings are put in range") {
    RepeaterPrefs p;
    setDefaults(p, 3, RELAY_OFF, ROLE_CLIENT);
    std::strcpy(p.channels[0].name, "Good");
    p.channels[0].psk_len = 1;
    p.channels[0].psk[0] = 2;
    std::strcpy(p.channels[1].name, "NoKey");
    p.channels[1].psk_len = 5;
    std::strcpy(p.channels[2].name, "bad\x01name");
    p.channels[2].psk_len = 1;
    sanitize(p);
    CHECK(std::string(p.channels[0].name) == "Good" && p.channels[0].psk[0] == 2);
    CHECK(p.channels[1].name[0] == '\0' && p.channels[2].name[0] == '\0');
}

namespace {
bool slotIn(const char* slot, void* ctx) {
    for (const char* const* n = static_cast<const char* const*>(ctx); *n; n++) {
        if (std::strcmp(*n, slot) == 0) { return true; }
    }
    return false;
}

SlotWrite writeSlot(RepeaterPrefs& p, ChannelEntry* held, const char* next, bool own_secret = true) {
    uint8_t secret[16];
    slotSecret(next, refSha256, secret);
    if (!own_secret) { secret[0] ^= 1; }
    return slotWrite(p, held, next, secret, refSha256);
}
}  // namespace

TEST(mt_slot_write, "UNIT-MT-045", "The app moves a channel of the table to another slot and keeps its key; it cannot create a #mt- channel") {
    RepeaterPrefs p;
    setDefaults(p, 3, RELAY_OFF, ROLE_CLIENT);
    const uint8_t one = 1, two = 2;
    CHECK(addChannel(p, "Test", &two, 1) == ADD_OK && addChannel(p, "Bots", &one, 1) == ADD_OK);
    ChannelEntry* test = findChannel(p, "#mt-test");
    // A swap: slot 0 held Test and now gets Bots, slot 1 held Bots and now gets Test. Both stay.
    CHECK(writeSlot(p, test, "#mt-bots") == SLOT_WRITE_KEPT);
    CHECK(writeSlot(p, findChannel(p, "#mt-bots"), "#mt-test") == SLOT_WRITE_KEPT);
    CHECK(findChannel(p, "#mt-test")->psk[0] == 2 && findChannel(p, "#mt-bots")->psk[0] == 1);
    // The app's own channel, whatever its name, is not ours to judge.
    CHECK(writeSlot(p, test, "#bot") == SLOT_WRITE_OTHER && writeSlot(p, nullptr, "Public") == SLOT_WRITE_OTHER);
    // Not created from the app, with or without a slot behind it; a name without its own secret either.
    CHECK(writeSlot(p, nullptr, "#mt-new") == SLOT_WRITE_REFUSED);
    CHECK(writeSlot(p, test, "#mt-bots", false) == SLOT_WRITE_REFUSED);
    CHECK(writeSlot(p, test, "#mt-New_Name") == SLOT_WRITE_REFUSED);
    CHECK(findChannel(p, "#mt-test") == test && !findChannel(p, "#mt-new"));
}

TEST(mt_slot_rename, "UNIT-MT-046", "Renaming the slot of an entry to another #mt- name renames the entry and keeps its key") {
    RepeaterPrefs p;
    setDefaults(p, 3, RELAY_OFF, ROLE_CLIENT);
    const uint8_t two = 2;
    CHECK(addChannel(p, "Test", &two, 1) == ADD_OK);
    ChannelEntry* test = findChannel(p, "#mt-test");
    CHECK(writeSlot(p, test, "#mt-renamed") == SLOT_WRITE_RENAMED);
    CHECK(!findChannel(p, "#mt-test") && findChannel(p, "#mt-renamed") == test);
    CHECK(std::string(test->name) == "renamed" && test->psk_len == 1 && test->psk[0] == 2);
}

TEST(mt_drop_orphans, "UNIT-MT-047", "An entry no slot holds is dropped when the app's writes stop; one a slot holds stays") {
    RepeaterPrefs p;
    setDefaults(p, 3, RELAY_OFF, ROLE_CLIENT);
    const uint8_t one = 1;
    CHECK(addChannel(p, "Test", &one, 1) == ADD_OK && addChannel(p, "Bots", &one, 1) == ADD_OK);
    const char* const slots[] = {"#mt-bots", nullptr};
    CHECK(dropOrphans(p, slotIn, const_cast<void*>(static_cast<const void*>(slots))));
    CHECK(!findChannel(p, "#mt-test") && findChannel(p, "#mt-bots"));
    CHECK(!dropOrphans(p, slotIn, const_cast<void*>(static_cast<const void*>(slots))));
}

TEST(mt_config_on_off_digits, "UNIT-MT-048", "z.mt.enable and z.mt.relay.opaque take 1 and 0 as on and off") {
    RepeaterPrefs p;
    setDefaults(p, 3, RELAY_ALL, ROLE_CLIENT);
    bool ch = false;
    CHECK(mtCmd(p, "set z.mt.enable 0", &ch) == "OK" && ch && p.enable == 0 && mtCmd(p, "get z.mt.enable") == "> off");
    CHECK(mtCmd(p, "set z.mt.enable 1", &ch) == "OK" && ch && p.enable == 1);
    CHECK(mtCmd(p, "set z.mt.relay.opaque 0", &ch) == "OK" && ch && p.relay_opaque == 0);
    CHECK(mtCmd(p, "set z.mt.relay.opaque maybe", &ch) == "Error: on|off|1|0" && !ch);
}

// A header as a repeater would hand it on: hop_start 3, the given hop_limit and relay byte.
static Header relayedHeader(uint8_t hop_limit, uint8_t relay) {
    Header h = {};
    h.from = 0x11111111u;
    h.to = kBroadcast;
    h.id = 7;
    h.flags = (uint8_t)((3 << 5) | hop_limit);
    h.relay = relay;
    return h;
}

TEST(mt_zerohop_keeps, "UNIT-MT-049", "Hops are kept only past the first hop, for one live neighbour with a fixed role or a listed node") {
    ZeroHop z;
    neighbours::Table heard;
    const uint32_t none[kZeroHopNodesMax] = {};
    const uint32_t router = 0xAABBCC42u, client = 0x00DDEE17u, now = 1000;

    heard.note(router, 20, now);
    heard.note(client, 20, now);
    CHECK(!z.keepsHop(relayedHeader(2, 0x42), none, heard, now));  // role not known yet
    z.noteRole(router, ROLE_ROUTER, heard);
    z.noteRole(client, ROLE_CLIENT, heard);
    CHECK(z.keepsHop(relayedHeader(2, 0x42), none, heard, now));
    CHECK(!z.keepsHop(relayedHeader(2, 0x17), none, heard, now));  // a client counts hops
    CHECK(!z.keepsHop(relayedHeader(3, 0x42), none, heard, now));  // first hop
    CHECK(!z.keepsHop(relayedHeader(2, 0), none, heard, now));     // no relay byte
    Header old = relayedHeader(2, 0x42);
    old.flags &= 0x1F;                                             // hop_start not set
    CHECK(!z.keepsHop(old, none, heard, now));
    CHECK(!z.keepsHop(relayedHeader(2, 0x99), none, heard, now));  // not a neighbour

    CHECK(z.keepsHop(relayedHeader(2, 0x42), none, heard, now + kZeroHopLiveS));
    CHECK(!z.keepsHop(relayedHeader(2, 0x42), none, heard, now + kZeroHopLiveS + 1));  // not heard for too long

    heard.note(0x12345642u, 10, now);                              // a second neighbour with the same byte
    CHECK(!z.keepsHop(relayedHeader(2, 0x42), none, heard, now));

    const uint32_t listed[kZeroHopNodesMax] = {0, client};
    CHECK(z.keepsHop(relayedHeader(2, 0x17), listed, heard, now)); // listed by hand, whatever its role
    CHECK(!z.keepsHop(relayedHeader(3, 0x17), listed, heard, now));
}

TEST(mt_zerohop_roles, "UNIT-MT-050", "router, router_late and client_base are fixed; a node that changes role is forgotten; the table favours neighbours") {
    CHECK(roleIsFixed(ROLE_ROUTER) && roleIsFixed(ROLE_ROUTER_LATE) && roleIsFixed(ROLE_CLIENT_BASE));
    CHECK(!roleIsFixed(ROLE_CLIENT) && !roleIsFixed(ROLE_CLIENT_MUTE) && !roleIsFixed(ROLE_REPEATER));
    CHECK(relayByte(0xAABBCC42u) == 0x42 && relayByte(0xAABBCC00u) == 0xFF);

    ZeroHop z;
    neighbours::Table heard;
    const uint32_t base = 0x0A0B0C21u;
    heard.note(base, 8, 5);
    z.noteRole(base, ROLE_CLIENT_BASE, heard);
    CHECK(z.isFixed(base));
    for (uint32_t i = 0; i < 2 * kZeroHopFixedMax; i++) {
        z.noteRole(0x50000000u + i, ROLE_ROUTER, heard);          // far routers, never heard directly
    }
    CHECK(z.isFixed(base));                                        // the neighbour kept its entry
    z.noteRole(base, ROLE_CLIENT, heard);
    CHECK(!z.isFixed(base) && !z.isFixed(0));
}

TEST(mt_zerohop_loop, "UNIT-MT-051", "Two repeaters that keep each other's hops do not pass a frame back and forth") {
    Bridge a = makeNode(0xA1A1A1A1u, "alpha", 7), b = makeNode(0xB2B2B2B2u, "beta", 9), c = makeNode(0xC3C3C3C3u, "gamma", 5);
    b.setRelay(true);
    c.setRelay(true);
    Capture cap;
    uint8_t frame[kMaxFrame], from_b[kMaxFrame], from_c[kMaxFrame], again[kMaxFrame];
    size_t nb = 0, nc = 0, na = 0;
    size_t n = a.buildText(3, kBroadcast, "hola", 4, frame, sizeof(frame));
    CHECK(b.handleFrame(frame, n, 0, cap, from_b, &nb) == RX_HANDLED && nb == n);
    CHECK(c.handleFrame(from_b, nb, 0, cap, from_c, &nc) == RX_HANDLED && nc == n);
    from_c[12] = from_b[12];                                       // c kept the hop_limit b sent
    CHECK(b.handleFrame(from_c, nc, 0, cap, again, &na) == RX_DUPLICATE && na == 0);
    Header hb, hc;
    CHECK(parseHeader(from_b, nb, hb) && parseHeader(from_c, nc, hc));
    CHECK(hc.hopLimit() == hb.hopLimit() && hc.hopStart() > hc.hopLimit() && hc.relay == 0xC3);
}

TEST(mt_zerohop_cli, "UNIT-MT-052", "z.mt.zerohop starts off, takes off or auto, and keeps a list of up to eight nodes") {
    RepeaterPrefs p;
    setDefaults(p, 3, RELAY_ESSENTIAL, ROLE_CLIENT_BASE);
    bool ch = false;
    CHECK(p.zerohop == ZEROHOP_OFF && mtCmd(p, "get z.mt.zerohop") == "> off");
    CHECK(mtCmd(p, "set z.mt.zerohop auto", &ch) == "OK" && ch && p.zerohop == ZEROHOP_AUTO);
    CHECK(mtCmd(p, "set z.mt.zerohop on", &ch) == "Error: off|auto" && !ch);
    CHECK(mtCmd(p, "set z.mt.zerohop.add !a1b2c3d4", &ch) == "OK" && ch && p.zerohop_nodes[0] == 0xA1B2C3D4u);
    CHECK(mtCmd(p, "set z.mt.zerohop.add a1b2c3d4", &ch) == "OK" && !ch);  // already listed
    CHECK(mtCmd(p, "set z.mt.zerohop.add 0000beef", &ch) == "OK" && ch);
    CHECK(mtCmd(p, "get z.mt.zerohop") == "> auto !a1b2c3d4 !0000beef");
    CHECK(mtCmd(p, "set z.mt.zerohop.add 42", &ch).find("Error") == 0 && !ch);
    CHECK(mtCmd(p, "set z.mt.zerohop.add 00000000", &ch).find("Error") == 0 && !ch);
    CHECK(mtCmd(p, "set z.mt.zerohop.add a1b2c3d4x", &ch).find("Error") == 0 && !ch);
    CHECK(mtCmd(p, "set z.mt.zerohop.remove !a1b2c3d4", &ch) == "OK" && ch && p.zerohop_nodes[0] == 0);
    CHECK(mtCmd(p, "set z.mt.zerohop.remove !a1b2c3d4", &ch) == "Error: no such node" && !ch);
    for (unsigned i = 1; i < kZeroHopNodesMax; i++) {
        char cmd[48];
        snprintf(cmd, sizeof(cmd), "set z.mt.zerohop.add 1000000%u", i);
        CHECK(mtCmd(p, cmd, &ch) == "OK" && ch);
    }
    CHECK(mtCmd(p, "set z.mt.zerohop.add 20000001", &ch) == "Error: 8 nodes at most" && !ch);
    CHECK(mtCmd(p, "set z.mt.zerohop.clear", &ch) == "OK" && ch && mtCmd(p, "get z.mt.zerohop") == "> auto");
    CHECK(mtCmd(p, "set z.mt.zerohop.clear", &ch) == "OK" && !ch);
    p.zerohop = 9;
    sanitize(p);
    CHECK(p.zerohop == ZEROHOP_OFF);
}

TEST(mt_roles_by_firmware, "UNIT-MT-053", "A repeater may be client, client_base, router, router_late or repeater; a companion client_mute or client; a muted client repeats nothing") {
    RepeaterPrefs p;
    setDefaults(p, 3, RELAY_ESSENTIAL, ROLE_CLIENT_BASE);
    bool ch = false;
    CHECK(mtCmd(p, "get z.mt.role") == "> client_base");
    CHECK(mtCmd(p, "set z.mt.role client_mute", &ch) == "Error: client|client_base|router|router_late|repeater" && !ch);
    CHECK(mtCmd(p, "set z.mt.role router", &ch) == "OK" && ch && p.role == ROLE_ROUTER);
    CHECK(mtCmd(p, "set z.mt.role client_base", &ch) == "OK" && ch && p.role == ROLE_CLIENT_BASE);

    setDefaults(p, 3, RELAY_OFF, ROLE_CLIENT_MUTE);
    CHECK(mtCmd(p, "get z.mt.role", nullptr, false) == "> client_mute");
    CHECK(mtCmd(p, "set z.mt.role router", &ch, false) == "Error: client_mute|client" && !ch);
    CHECK(mtCmd(p, "set z.mt.role client_base", &ch, false).find("Error") == 0 && !ch);
    CHECK(mtCmd(p, "set z.mt.role client", &ch, false) == "OK" && ch && p.role == ROLE_CLIENT);
    CHECK(mtCmd(p, "set z.mt.role client_mute", &ch, false) == "OK" && ch && p.role == ROLE_CLIENT_MUTE);

    p.role = ROLE_CLIENT_BASE;
    sanitize(p);
    CHECK(p.role == ROLE_CLIENT_BASE);                             // a stored role is kept
    CHECK(!roleRepeats(ROLE_CLIENT_MUTE) && roleRepeats(ROLE_CLIENT) && roleRepeats(ROLE_CLIENT_BASE));
    CHECK(!roleSendsEarly(ROLE_CLIENT_BASE));
}

static Header fwHeader(uint32_t from, uint8_t relay) {
    static uint32_t next_id = 1;   // each call is a frame of its own
    Header h = {};
    h.from = from;
    h.id = next_id++;
    h.relay = relay;
    return h;
}

TEST(mt_fw_screen, "UNIT-FW-012", "Meshtastic: a rule drops its port, a NodeInfo gap and a relay ceiling follow, routing and unopened frames have no type") {
    fw::Prefs p = {};
    fw::Firewall f;
    FwScreen screen(f, p);
    screen.setNow(0);
    CHECK(!screen.drops(fwHeader(1, 0x11), PORT_TEXT));
    p.drop = (1u << FW_TEXT) | (1u << FW_OTHER);
    CHECK(screen.drops(fwHeader(1, 0x11), PORT_TEXT));
    CHECK(screen.drops(fwHeader(1, 0x11), 7));
    CHECK(!screen.drops(fwHeader(1, 0x11), PORT_ROUTING) && !screen.drops(fwHeader(1, 0x11), 0));
    CHECK(!screen.drops(fwHeader(1, 0x11), PORT_POSITION));
    p = {};
    p.advert_gap_min = 10;
    CHECK(!screen.drops(fwHeader(5, 0x11), PORT_NODEINFO));
    screen.setNow(9 * 60000u);
    CHECK(screen.drops(fwHeader(5, 0x11), PORT_NODEINFO));
    CHECK(!screen.drops(fwHeader(6, 0x11), PORT_NODEINFO) && !screen.drops(fwHeader(5, 0x11), PORT_TEXT));
    screen.setNow(10 * 60000u);
    CHECK(!screen.drops(fwHeader(5, 0x11), PORT_NODEINFO));
    p = {};
    p.hop_rate = 2;
    p.advert_gap_min = 10;
    screen.setNow(20 * 60000u);
    CHECK(!screen.drops(fwHeader(8, 0x22), PORT_TEXT) && !screen.drops(fwHeader(8, 0x22), 0));
    CHECK(screen.drops(fwHeader(9, 0x22), PORT_NODEINFO));
    CHECK(!screen.drops(fwHeader(9, 0x33), PORT_NODEINFO));   // another relay, so the gap was not opened by the dropped one
    CHECK(!screen.drops(fwHeader(8, 0), PORT_TEXT) && !screen.drops(fwHeader(8, 0), PORT_TEXT));  // no relay byte: no ceiling
}

TEST(mt_fw_bridge, "UNIT-FW-013", "A frame the screen drops is not delivered, repeated or remembered; a copy of an accepted one is a duplicate, not screened") {
    Bridge a = makeNode(0xA1A1A1A1u, "alpha", 31), r = makeNode(0xD4D4D4D4u, "relay", 32);
    r.setRelay(true);
    fw::Prefs p = {};
    fw::Firewall f;
    FwScreen screen(f, p);
    r.setScreen(&screen);
    uint8_t one[kMaxFrame], two[kMaxFrame], out[kMaxFrame];
    size_t out_len = 0;
    size_t n1 = a.buildText(3, kBroadcast, "uno", 3, one, sizeof(one));
    size_t n2 = a.buildText(3, kBroadcast, "dos", 3, two, sizeof(two));
    Capture cap;
    p.drop = 1u << FW_TEXT;
    CHECK(r.handleFrame(one, n1, 0, cap, out, &out_len) == RX_DROPPED && out_len == 0 && cap.texts.empty());
    CHECK(r.handleFrame(one, n1, 0, cap, out, &out_len) == RX_DROPPED);
    p.drop = 0;
    p.hop_rate = 1;
    CHECK(r.handleFrame(one, n1, 0, cap, out, &out_len) == RX_DROPPED);   // the verdict of a copy is kept
    uint8_t three[kMaxFrame];
    size_t n3 = a.buildText(3, kBroadcast, "tres", 4, three, sizeof(three));
    CHECK(r.handleFrame(three, n3, 0, cap, out, &out_len) == RX_HANDLED && out_len == n3 && cap.texts.size() == 1);
    CHECK(r.handleFrame(two, n2, 0, cap, out, &out_len) == RX_DROPPED && out_len == 0 && cap.texts.size() == 1);
    CHECK(r.handleFrame(three, n3, 0, cap, out, &out_len) == RX_DUPLICATE);
    CHECK(f.counters().rule[FW_TEXT] == 1 && f.counters().rate == 1);   // copies of a dropped frame are not counted again
}

TEST(mt_fw_commands, "UNIT-FW-014", "z.mt.fw.* use the Meshtastic rule names and refuse the MeshCore ones") {
    fw::Prefs p = {};
    fw::Firewall f;
    char out[100];
    auto run = [&](const char *line, bool *changed = nullptr) {
        fw::CmdResult r = fw::handleCommand(p, f, kFwRules, line, out, sizeof(out));
        if (changed) *changed = r.changed;
        return std::string(out);
    };
    bool changed = false;
    CHECK(fw::isCommand("get z.mt.fw.gap") && fw::isMeshtastic("get z.mt.fw.gap") && !fw::isMeshtastic("get z.mc.fw.gap"));
    CHECK(run("set z.mt.fw.drop nodeinfo on", &changed) == "OK" && p.drop == (1u << FW_NODEINFO) && changed);
    CHECK(run("set z.mt.fw.drop traceroute 1") == "OK" && run("get z.mt.fw.drop") == "> nodeinfo 0 traceroute 0");
    CHECK(run("set z.mt.fw.drop advert on").rfind("Error", 0) == 0 && run("set z.mt.fw.drop group on").rfind("Error", 0) == 0);
    CHECK(run("set z.mt.fw.gap 30", &changed) == "OK" && p.advert_gap_min == 30 && changed);
    CHECK(run("set z.mt.fw.rate 12") == "OK" && p.hop_rate == 12 && run("get z.mt.fw.rate") == "> 12");
    CHECK(run("get z.mt.fw.stats") == "> gap 0, rate 0, drop 0");
    CHECK(run("set z.mt.fw.drop none", &changed) == "OK" && p.drop == 0 && changed);
}

TEST(mt_pki_retry_after_key, "UNIT-MT-056", "A PKI direct text from a node with no key is not lost when its retry arrives with the key known") {
    PkiPair t;
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    t.b.setRelay(true);
    t.b.setRelayOpaque(true);
    size_t n = t.a.buildDirectText(0xB2B2B2B2u, t.qb, "reintento", 9, frame, sizeof(frame));
    Capture strangers;
    CHECK(t.b.handleFrame(frame, n, 0, strangers, relay, &relay_len) == RX_OPAQUE && relay_len == 0);
    CHECK(strangers.directs.empty());
    CHECK(t.b.handleFrame(frame, n, 0, t.cb, relay, &relay_len) == RX_HANDLED);
    CHECK(t.cb.directs.size() == 1 && t.cb.directs[0].text == "reintento");
    CHECK(t.b.handleFrame(frame, n, 0, t.cb, relay, &relay_len) == RX_DUPLICATE && t.cb.directs.size() == 1);
}

namespace {
struct DropEverything : Screen {
    int asked = 0;
    uint32_t last_port = 99;
    bool drops(const Header &, uint32_t port) override { asked++; last_port = port; return true; }
};
}  // namespace

TEST(mt_pki_screen, "UNIT-MT-057", "A PKI direct text goes through the firewall screen like a channel text") {
    PkiPair t;
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    DropEverything screen;
    t.b.setScreen(&screen);
    size_t n = t.a.buildDirectText(0xB2B2B2B2u, t.qb, "filtrado", 8, frame, sizeof(frame));
    CHECK(t.b.handleFrame(frame, n, 0, t.cb, relay, &relay_len) == RX_DROPPED);
    CHECK(screen.asked == 1 && screen.last_port == PORT_TEXT && t.cb.directs.empty());
}

TEST(mt_relay_byte_zero, "UNIT-MT-058", "A node whose number ends in 00 puts 0xFF in the relay byte, and a next hop naming it is repeated") {
    Bridge a = makeNode(0xA1A1A100u, "alpha", 7);
    Bridge c = makeNode(0xC3C3C300u, "gamma", 11);
    c.setRelay(true);
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    size_t n = a.buildText(3, kBroadcast, "hola", 4, frame, sizeof(frame));
    Header h;
    CHECK(parseHeader(frame, n, h) && h.relay == 0xFF);
    Capture cap;
    CHECK(c.handleFrame(frame, n, 0, cap, relay, &relay_len) == RX_HANDLED && relay_len == n);
    CHECK(parseHeader(relay, relay_len, h) && h.relay == 0xFF && h.hopLimit() == 2);
    // A next hop of 0xFF names a node ending in 00; another byte names someone else.
    frame[14] = 0xFF;
    Bridge c2 = makeNode(0xC3C3C300u, "gamma", 11);
    c2.setRelay(true);
    CHECK(c2.handleFrame(frame, n, 0, cap, relay, &relay_len) == RX_HANDLED && relay_len == n);
    frame[14] = 0x41;
    Bridge c3 = makeNode(0xC3C3C300u, "gamma", 11);
    c3.setRelay(true);
    CHECK(c3.handleFrame(frame, n, 0, cap, relay, &relay_len) == RX_HANDLED && relay_len == 0);
}

namespace {
bool failAes(const uint8_t*, size_t, const uint8_t[16], uint8_t[16]) { return false; }
bool failAes256(const uint8_t[32], const uint8_t[16], uint8_t[16]) { return false; }
}  // namespace

TEST(mt_aes_failure, "UNIT-MT-059", "When the AES block fails nothing is sent in clear, and nothing is opened") {
    Bridge good = makeNode(0xA1A1A1A1u, "alpha", 7);
    Bridge bad(failAes);
    bad.setSelf(0xB2B2B2B2u, "beta", "ZN", 9);
    const uint8_t psk = 1;
    CHECK(bad.setChannel(3, "LongFast", &psk, 1));
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    CHECK(bad.buildText(3, kBroadcast, "hola", 4, frame, sizeof(frame)) == 0);
    size_t n = good.buildText(3, kBroadcast, "hola", 4, frame, sizeof(frame));
    CHECK(n > 0);
    Capture cap;
    CHECK(bad.handleFrame(frame, n, 0, cap, relay, &relay_len) == RX_NOT_MESHTASTIC && cap.texts.empty());
    uint8_t buf[kMaxFrame], key[32] = {1};
    const PkiCrypto broken = {failAes256, refSha256, fixedRandom};
    CHECK(pkiSeal(broken, key, 1, 2, (const uint8_t*)"abc", 3, buf, sizeof(buf)) == 0);
    CHECK(pkiSeal(kPki, key, 1, 2, (const uint8_t*)"abc", 3, buf, sizeof(buf)) == 15);
    uint8_t out[16];
    CHECK(pkiOpen(broken, key, 1, 2, buf, 15, out, sizeof(out)) == -1);
    CHECK(pkiOpen(kPki, key, 1, 2, buf, 15, out, sizeof(out)) == 3);
}

TEST(mt_ids_and_own_frames, "UNIT-MT-060", "A packet id is never 0, and our own sends do not use up the duplicate table") {
    // Seed 0xFFFFFC00 gives prefix 0 and a counter at its top: the next id would be 0.
    Bridge z(refAes);
    z.setSelf(0xA1A1A1A1u, "z", "Z", 0xFFFFFC00u);
    const uint8_t psk = 1;
    CHECK(z.setChannel(3, "LongFast", &psk, 1));
    uint8_t frame[kMaxFrame];
    Header h;
    size_t n = z.buildText(3, kBroadcast, "x", 1, frame, sizeof(frame));
    CHECK(n > 0 && parseHeader(frame, n, h) && h.id != 0);

    Bridge a = makeNode(0xA1A1A1A1u, "alpha", 7), b = makeNode(0xB2B2B2B2u, "beta", 9);
    uint8_t first[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    Capture cap;
    size_t first_n = a.buildText(3, kBroadcast, "uno", 3, first, sizeof(first));
    CHECK(b.handleFrame(first, first_n, 0, cap, relay, &relay_len) == RX_HANDLED);
    // More own sends than the table holds must not push the heard frame out.
    for (int i = 0; i < kDedupSize + 8; i++) b.buildText(3, kBroadcast, "yo", 2, frame, sizeof(frame));
    CHECK(b.handleFrame(first, first_n, 0, cap, relay, &relay_len) == RX_DUPLICATE && cap.texts.size() == 1);
}

TEST(mt_input_checks, "UNIT-MT-061", "Node numbers, channel names, keys, ports and positions are checked in full") {
    RepeaterPrefs rp = {};
    bool ch = false;
    CHECK(mtCmd(rp, "set z.mt.zerohop.add !a1b2c3d4", &ch) == "OK" && rp.zerohop_nodes[0] == 0xA1B2C3D4u);
    for (const char *bad : {"0x123456", "-1234567", "!+abcdef1", "a1b2c3d", "a1b2c3d45"}) {
        std::string line = std::string("set z.mt.zerohop.add ") + bad;
        CHECK(mtCmd(rp, line.c_str(), &ch).find("Error") == 0 && !ch);
    }
    // A key is canonical base64: padding only at the end, no stray bits.
    uint8_t key[32];
    CHECK(base64Decode("AAAAAAAAAAAAAAAAAAAAAA==", key, sizeof(key)) == 16);
    CHECK(base64Decode("AAAAAAAAAAAAAAAAAAAAAA", key, sizeof(key)) == 16);
    CHECK(base64Decode("AAAAAAAAAAAAAAAAAAAAAB==", key, sizeof(key)) == -1);   // leftover bits set
    CHECK(base64Decode("AAAA=AAA", key, sizeof(key)) == -1 && base64Decode("AAAA===", key, sizeof(key)) == -1);
    // portnum beyond 32 bits does not wrap into a valid port.
    const uint8_t big[] = {0x08, 0x81, 0x80, 0x80, 0x80, 0x10};   // 2^32 + 1
    Data d;
    CHECK(!decodeData(big, sizeof(big), d));
    // A position out of range is not delivered.
    Bridge a = makeNode(0xA1A1A1A1u, "alpha", 7), b = makeNode(0xB2B2B2B2u, "beta", 9);
    Position p = {};
    p.has_lat = p.has_lon = true;
    p.lat_i = 910000000; p.lon_i = 0;
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    Capture cap;
    size_t n = a.buildPosition(3, p, frame, sizeof(frame));
    CHECK(n > 0 && b.handleFrame(frame, n, 0, cap, relay, &relay_len) == RX_HANDLED && cap.positions.empty());
    p.lat_i = 411234567; p.lon_i = -22345678;
    n = a.buildPosition(3, p, frame, sizeof(frame));
    CHECK(b.handleFrame(frame, n, 0, cap, relay, &relay_len) == RX_HANDLED && cap.positions.size() == 1);
    // The largest User fits the buffer of the NodeInfo.
    User u = {};
    std::memset(u.id, 'i', sizeof(u.id) - 1);
    std::memset(u.long_name, 'l', sizeof(u.long_name) - 1);
    std::memset(u.short_name, 's', sizeof(u.short_name) - 1);
    u.hw_model = 255; u.role = 11; u.has_public_key = true;
    uint8_t pb[104];
    CHECK(encodeUser(u, pb, sizeof(pb)) > 0);
}

TEST(mt_discriminate_minimums, "UNIT-MT-062", "An advert, ACK or trace shorter than its fixed part is not MeshCore") {
    uint8_t frame[MAX_TRANS_UNIT];
    const struct { uint8_t type; size_t min; } kMin[] = {
        {PAYLOAD_TYPE_ADVERT, PUB_KEY_SIZE + 4 + SIGNATURE_SIZE}, {PAYLOAD_TYPE_ACK, 4}, {PAYLOAD_TYPE_TRACE, 9},
    };
    for (auto m : kMin) {
        std::memset(frame, 0x5A, sizeof(frame));
        frame[0] = (uint8_t)((m.type << PH_TYPE_SHIFT) | ROUTE_TYPE_FLOOD);
        frame[1] = 0;
        CHECK(looksLikeMeshCore(frame, 2 + m.min, 0));
        CHECK(!looksLikeMeshCore(frame, 2 + m.min - 1, 0));
    }
}

TEST(mt_pki_failed_nak, "UNIT-MT-063", "A PKI frame for us asking for an ACK that the key we hold does not open gets a NO_CHANNEL NAK") {
    PkiPair t;
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    size_t n = t.a.buildDirectText(0xB2B2B2B2u, t.qb, "hola", 4, frame, sizeof(frame), 0, true);
    Capture stale;
    uint8_t other[32], other_pub[32];
    ownKey(21, other, other_pub);   // the peer's key changed: we hold an old one
    stale.keys.push_back({0xA1A1A1A1u, std::vector<uint8_t>(other_pub, other_pub + 32)});
    CHECK(t.b.handleFrame(frame, n, 0, stale, relay, &relay_len) == RX_OPAQUE);
    CHECK(stale.naks.size() == 1 && stale.naks[0].to == 0xA1A1A1A1u && stale.naks[0].reason == ROUTING_NO_CHANNEL &&
          stale.directs.empty());
}

TEST(mt_direct_retry_id, "UNIT-MT-064", "A direct text sent with the id of the first try carries that id; without one it takes a new id each time") {
    PkiPair t;
    uint8_t first[kMaxFrame], again[kMaxFrame], other[kMaxFrame];
    Header h1, h2, h3;
    size_t n1 = t.a.buildDirectText(0xB2B2B2B2u, t.qb, "hola", 4, first, sizeof(first), 0, true);
    CHECK(n1 > 0 && parseHeader(first, n1, h1));
    size_t n2 = t.a.buildDirectText(0xB2B2B2B2u, t.qb, "hola", 4, again, sizeof(again), 0, true, h1.id);
    CHECK(n2 == n1 && parseHeader(again, n2, h2) && h2.id == h1.id);
    size_t n3 = t.a.buildDirectText(0xB2B2B2B2u, t.qb, "hola", 4, other, sizeof(other), 0, true);
    CHECK(n3 > 0 && parseHeader(other, n3, h3) && h3.id != h1.id);
    uint8_t relay[kMaxFrame];
    size_t relay_len;
    CHECK(t.b.handleFrame(first, n1, 0, t.cb, relay, &relay_len) == RX_HANDLED);
    CHECK(t.b.handleFrame(again, n2, 0, t.cb, relay, &relay_len) == RX_DUPLICATE);
    CHECK(t.cb.directs.size() == 1);
}

TEST(mt_default_channels, "UNIT-MT-065", "The default channel list gives name and key index in order, and stops at an entry that is not one") {
    char name[mt::kChannelNameMax + 1];
    uint8_t psk = 0;
    const char *list = "SFNarrow:1, Test:2,Bots:2,Catalunya:1";
    CHECK(nextDefaultChannel(list, name, sizeof(name), psk) && std::string(name) == "SFNarrow" && psk == 1);
    CHECK(nextDefaultChannel(list, name, sizeof(name), psk) && std::string(name) == "Test" && psk == 2);
    CHECK(nextDefaultChannel(list, name, sizeof(name), psk) && std::string(name) == "Bots" && psk == 2);
    CHECK(nextDefaultChannel(list, name, sizeof(name), psk) && std::string(name) == "Catalunya" && psk == 1);
    CHECK(!nextDefaultChannel(list, name, sizeof(name), psk));
    const char *empty = "";
    CHECK(!nextDefaultChannel(empty, name, sizeof(name), psk));
    for (const char *bad : {"NoKey", ":1", "Name:", "Name:0", "Name:12", "Name:x", "TooLongChannelName:1"}) {
        const char *l = bad;
        CHECK(!nextDefaultChannel(l, name, sizeof(name), psk));
    }
    const char *mixed = "Good:3,bad";
    CHECK(nextDefaultChannel(mixed, name, sizeof(name), psk) && psk == 3);
    CHECK(!nextDefaultChannel(mixed, name, sizeof(name), psk));
}

namespace {
// Deterministic xorshift so a failure repeats.
struct Xs {
    uint32_t s;
    uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    void fill(uint8_t* p, size_t n) { for (size_t i = 0; i < n; i++) p[i] = (uint8_t)next(); }
};
}  // namespace

TEST(mt_decode_fuzz, "UNIT-MT-066", "The decoders read nothing outside their buffer on truncated, flipped or random input, and a sealed payload shorter than its overhead opens to nothing") {
    Xs rng{0x1badf00du};
    Data d0 = {};
    d0.portnum = 1; d0.dest = 0x11223344u; d0.source = 0x55667788u; d0.request_id = 9; d0.reply_id = 7; d0.emoji = 1;
    const uint8_t text[] = "hola mundo";
    d0.payload = text; d0.payload_len = sizeof(text) - 1;
    uint8_t good[128];
    const size_t n = encodeData(d0, good, sizeof(good));
    CHECK(n > 0);
    User u0 = {};
    std::strcpy(u0.id, "!aabbccdd"); std::strcpy(u0.long_name, "A long name"); std::strcpy(u0.short_name, "ABCD");
    u0.hw_model = 43; u0.role = 3; u0.has_public_key = true; std::memset(u0.public_key, 0x5a, 32);
    uint8_t user[128];
    const size_t un = encodeUser(u0, user, sizeof(user));
    CHECK(un > 0);

    auto exercise = [&](const uint8_t* buf, size_t len) {
        std::vector<uint8_t> exact(buf, buf + len);   // heap block of exactly len bytes: ASan sees any read past it
        const uint8_t* b = exact.data();
        Data d = {};
        if (decodeData(b, len, d)) {
            CHECK(d.portnum >= 1 && d.portnum <= 511);
            CHECK(d.payload_len == 0 || (d.payload >= b && d.payload + d.payload_len <= b + len));
        }
        uint32_t reason = 0; decodeRouting(b, len, reason);
        Position p = {}; decodePosition(b, len, p);
        User u = {};
        if (decodeUser(b, len, u)) {
            CHECK(std::memchr(u.id, 0, sizeof(u.id)) && std::memchr(u.long_name, 0, sizeof(u.long_name)) &&
                  std::memchr(u.short_name, 0, sizeof(u.short_name)));
        }
        Header h; parseHeader(b, len, h);
        looksLikeMeshCore(b, len, 0x1234);
    };
    for (size_t len = 0; len <= n; len++) exercise(good, len);
    for (size_t len = 0; len <= un; len++) exercise(user, len);
    for (size_t i = 0; i < n; i++) for (int bit = 0; bit < 8; bit++) { uint8_t m[128]; std::memcpy(m, good, n); m[i] ^= (uint8_t)(1 << bit); exercise(m, n); }
    for (size_t i = 0; i < un; i++) for (int bit = 0; bit < 8; bit++) { uint8_t m[128]; std::memcpy(m, user, un); m[i] ^= (uint8_t)(1 << bit); exercise(m, un); }
    for (int round = 0; round < 3000; round++) {
        uint8_t r[300];
        const size_t len = rng.next() % 300;
        rng.fill(r, len);
        exercise(r, len);
    }
    uint8_t key[32] = {1}, in[16] = {}, out[32];
    for (size_t len = 0; len <= kPkiOverhead; len++) CHECK(pkiOpen(kPki, key, 1, 2, in, len, out, sizeof(out)) <= 0);
}

TEST(mt_looks_like_meshcore_bound, "UNIT-MT-067", "Random Meshtastic-sized frames are taken for MeshCore ones rarely, and the shape of each MeshCore payload type is held") {
    Xs rng{0x600dcafeu};
    int uniform = 0, shaped = 0, broadcast = 0;
    const int rounds = 20000;
    for (int i = 0; i < rounds; i++) {
        uint8_t r[255];
        const size_t len = 16 + rng.next() % 200;
        rng.fill(r, len);
        uniform += looksLikeMeshCore(r, len, 0);
        r[0] = r[1] = r[2] = r[3] = 0xFF;                      // a Meshtastic broadcast
        broadcast += looksLikeMeshCore(r, len, 0);
        rng.fill(r, 4); r[3] = 0;                               // a unicast to a node number with a zero top byte
        shaped += looksLikeMeshCore(r, len, 0);
    }
    CHECK(broadcast == 0);                                      // 0xFF is protocol version 3: never MeshCore
    CHECK(uniform * 100 < rounds * 8);                          // measured 5.8 % on bytes that are not Meshtastic at all
    CHECK(shaped * 100 < rounds * 8);
    uint8_t advert[1 + 1 + 32 + 4 + 64];                      // flood ADVERT, no path
    std::memset(advert, 0, sizeof(advert));
    advert[0] = (PAYLOAD_TYPE_ADVERT << PH_TYPE_SHIFT) | ROUTE_TYPE_FLOOD;
    CHECK(looksLikeMeshCore(advert, sizeof(advert), 0));
    CHECK(!looksLikeMeshCore(advert, sizeof(advert) - 1, 0));  // one byte short of an advert
    uint8_t ack[1 + 1 + 4] = {(uint8_t)((PAYLOAD_TYPE_ACK << PH_TYPE_SHIFT) | ROUTE_TYPE_FLOOD), 0, 1, 2, 3, 4};
    CHECK(looksLikeMeshCore(ack, sizeof(ack), 0) && !looksLikeMeshCore(ack, sizeof(ack) - 1, 0));
}

TEST(mt_header_hops, "UNIT-MT-068", "hopsAway counts the hops spent and is 0 without hop_start; fromOrigin needs hop_start and none spent") {
    Header h = {};
    h.flags = 0;
    CHECK(h.hopsAway() == 0 && !h.fromOrigin());          // the sender set no hop_start
    h.flags = (uint8_t)(3 | (3 << 5));
    CHECK(h.hopsAway() == 0 && h.fromOrigin());
    h.flags = (uint8_t)(1 | (3 << 5));
    CHECK(h.hopsAway() == 2 && !h.fromOrigin());
    h.flags = (uint8_t)(4 | (3 << 5));                    // more left than it started with: a broken header
    CHECK(h.hopsAway() == 0 && !h.fromOrigin());
}

TEST(mt_contact_seed, "UNIT-MT-069", "A node's contact key seed is SHA-256 of the salt, this companion's secret and the node number big endian; another secret gives another seed") {
    uint8_t secret[32], other[32], seed[32], again[32], expect[32];
    for (int i = 0; i < 32; i++) { secret[i] = (uint8_t)i; other[i] = (uint8_t)(i + 1); }
    uint8_t msg[9 + 32 + 4];
    memcpy(msg, "zt-mtnode", 9);
    memcpy(msg + 9, secret, 32);
    msg[41] = 0xa1; msg[42] = 0xb2; msg[43] = 0xc3; msg[44] = 0xd4;
    refSha256(msg, sizeof(msg), expect);
    mt::contactSeed(refSha256, secret, 0xa1b2c3d4u, seed);
    CHECK(memcmp(seed, expect, 32) == 0);
    mt::contactSeed(refSha256, other, 0xa1b2c3d4u, again);
    CHECK(memcmp(seed, again, 32) != 0);
    mt::contactSeed(refSha256, secret, 0xa1b2c3d5u, again);
    CHECK(memcmp(seed, again, 32) != 0);
}

TEST(mt_key_cache, "UNIT-MT-071", "The key cache answers the nodes it holds, a node's new key replaces its old one, a full cache forgets the oldest, and clear empties it") {
    mt::KeyCache<2> c;
    uint8_t k1[32], k2[32], k3[32], out[32];
    memset(k1, 1, 32); memset(k2, 2, 32); memset(k3, 3, 32);
    CHECK(!c.get(10, out));
    c.put(10, k1); c.put(20, k2);
    CHECK(c.get(10, out) && memcmp(out, k1, 32) == 0);
    c.put(10, k3);                                                  // same node: in place, 20 stays
    CHECK(c.get(10, out) && memcmp(out, k3, 32) == 0 && c.get(20, out) && memcmp(out, k2, 32) == 0);
    c.put(30, k1);                                                  // full: the slot written longest ago goes
    CHECK(c.get(30, out) && memcmp(out, k1, 32) == 0 && !c.get(10, out) && c.get(20, out));
    c.clear();
    CHECK(!c.get(20, out) && !c.get(30, out));
}

TEST(mt_key_set_eviction, "UNIT-MT-090", "The stored-node set forgets the oldest; a full key file keeps nodes online and drops only the first others") {
    mt::NodeSet<2> s;
    CHECK(!s.has(0) && !s.has(7));
    s.add(7); s.add(8); s.add(7);                                   // already held: 7 is not added twice
    CHECK(s.has(7) && s.has(8));
    s.add(9);                                                       // full: 7, added longest ago, goes
    CHECK(!s.has(7) && s.has(8) && s.has(9));
    s.clear();
    CHECK(!s.has(9));
    auto online = [](uint32_t n, void*) { return n % 2 == 0; };     // even nodes are online
    mt::KeyEviction e(online, nullptr, 2);
    std::vector<uint32_t> kept;
    for (uint32_t n = 1; n <= 7; n++) if (mt::KeyEviction::keep(n, &e)) kept.push_back(n);
    CHECK(kept == std::vector<uint32_t>({2, 4, 5, 6, 7}));          // 1 and 3, the first offline, go
    mt::KeyEviction none(online, nullptr, 0);
    CHECK(mt::KeyEviction::keep(1, &none));
}

namespace {
// The mtkeys file of the MtKeyFile tests: records in memory.
std::vector<std::pair<uint32_t, std::vector<uint8_t>>> g_mtkeys;
}

bool mtkeys_scan(const char *, uint32_t node, uint8_t key[32], uint32_t *count)
{
    *count = (uint32_t)g_mtkeys.size();
    for (const auto &r : g_mtkeys) {
        if (r.first == node) { memcpy(key, r.second.data(), 32); return true; }
    }
    return false;
}

bool mtkeys_append(const char *, uint32_t node, const uint8_t key[32])
{
    g_mtkeys.push_back({node, std::vector<uint8_t>(key, key + 32)});
    return true;
}

bool mtkeys_rewrite(const char *, MtKeyKeep keep, void *ctx, uint32_t *kept)
{
    decltype(g_mtkeys) out;
    for (const auto &r : g_mtkeys) if (keep(r.first, ctx)) out.push_back(r);
    g_mtkeys = out;
    *kept = (uint32_t)out.size();
    return true;
}

TEST(mt_key_file_epoch, "UNIT-MT-098", "The key file asks its epoch only when it is full, and a full file whose keys are all in use is not rewritten again until the epoch changes") {
    struct Ctx { uint32_t epoch, asked; } ctx = {1, 0};
    auto keep_all = [](uint32_t, void *) { return true; };
    auto epoch = [](void *c) { static_cast<Ctx *>(c)->asked++; return static_cast<Ctx *>(c)->epoch; };
    MtKeyFile<2> f;
    uint8_t k[32];
    memset(k, 7, 32);
    g_mtkeys.clear();
    CHECK(f.put("", 1, k, 2, keep_all, &ctx, epoch) == MTKEY_STORED);
    CHECK(f.put("", 2, k, 2, keep_all, &ctx, epoch) == MTKEY_STORED);
    CHECK(f.put("", 1, k, 2, keep_all, &ctx, epoch) == MTKEY_SAME);
    CHECK(ctx.asked == 0);                                          // not full yet: never asked
    CHECK(f.put("", 3, k, 2, keep_all, &ctx, epoch) == MTKEY_FAILED);
    CHECK(ctx.asked == 1);
    CHECK(f.put("", 4, k, 2, keep_all, &ctx, epoch) == MTKEY_FAILED);  // same epoch: refused unread
    ctx.epoch = 2;
    auto keep_one = [](uint32_t n, void *) { return n == 1; };
    CHECK(f.put("", 4, k, 2, keep_one, &ctx, epoch) == MTKEY_STORED);  // new epoch: rewritten, room made
    CHECK(g_mtkeys.size() == 2 && g_mtkeys[0].first == 1 && g_mtkeys[1].first == 4);
}

TEST(mt_key_file_find, "UNIT-MT-099", "A key file read a block at a time finds a node's first record, counts every whole record and stops at a torn last one") {
    std::vector<uint8_t> file;
    for (uint32_t n = 1; n <= 16; n++) {                            // two whole blocks and two records more
        uint8_t rec[MTKEY_REC_SZ];
        memcpy(rec, &n, 4);
        memset(rec + 4, (int)n, 32);
        file.insert(file.end(), rec, rec + sizeof(rec));
    }
    const uint32_t dup = 9;
    file.insert(file.end(), (const uint8_t *)&dup, (const uint8_t *)&dup + 4);
    file.insert(file.end(), 32, 0xEE);                              // a second record of node 9
    file.insert(file.end(), 10, 0xAA);                              // torn by a power cut mid-append
    auto finds = [&](uint32_t node, uint8_t key[32], uint32_t *count) {
        size_t at = 0;
        auto read = [&](uint8_t *buf, size_t cap) {
            const size_t n = std::min(cap, file.size() - at);
            memcpy(buf, file.data() + at, n);
            at += n;
            return (long)n;
        };
        return mtkeys_find(read, node, key, count);
    };
    uint8_t key[32];
    uint32_t count = 0;
    CHECK(finds(16, key, &count) && key[0] == 16 && count == 17);   // past the first block
    CHECK(finds(9, key, &count) && key[0] == 9);                    // the first record wins
    CHECK(!finds(99, key, &count) && count == 17);
    file.clear();
    CHECK(!finds(1, key, &count) && count == 0);
}

TEST(mt_direct_max_text, "UNIT-MT-074", "A direct text of the app's maximum length is built and arrives whole past MeshCore's payload size, and a text too long for the frame is refused") {
    PkiPair t;
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    // MAX_TEXT_LEN bytes of UTF-8 ('é' is two bytes): what the app sends, and more than a Packet holds.
    std::string text;
    while (text.size() < 160) text += "\xc3\xa9";
    size_t n = t.a.buildDirectText(0xB2B2B2B2u, t.qb, text.data(), text.size(), frame, sizeof(frame), 0, true);
    Header h;
    CHECK(n > (size_t)MAX_PACKET_PAYLOAD && n <= kMaxFrame && parseHeader(frame, n, h));
    CHECK(h.to == 0xB2B2B2B2u && h.from == 0xA1A1A1A1u && h.channel == 0 && h.wantAck());
    CHECK(t.b.handleFrame(frame, n, 0, t.cb, relay, &relay_len) == RX_HANDLED && relay_len == 0);
    CHECK(t.cb.directs.size() == 1 && t.cb.directs[0].text == text && t.cb.directs[0].want_ack);
    // Past what the frame holds nothing is built.
    std::string big(240, 'z');
    CHECK(t.a.buildDirectText(0xB2B2B2B2u, t.qb, big.data(), big.size(), frame, sizeof(frame)) == 0);
}

TEST(mt_direct_repeat, "UNIT-MT-075", "A direct frame sent again by its sender asks for its ACK again and is delivered once; a copy through a repeater or one that does not open asks for nothing") {
    PkiPair t;
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    size_t n = t.a.buildDirectText(0xB2B2B2B2u, t.qb, "hola", 4, frame, sizeof(frame), 0, true);
    Header h;
    CHECK(n > 0 && parseHeader(frame, n, h));
    CHECK(t.b.handleFrame(frame, n, 0, t.cb, relay, &relay_len) == RX_HANDLED);
    CHECK(t.cb.directs.size() == 1 && t.cb.repeats.empty());
    // Sent again with the same id: its ACK is asked for again, the text is not delivered.
    CHECK(t.b.handleFrame(frame, n, 0, t.cb, relay, &relay_len) == RX_DUPLICATE);
    CHECK(t.cb.directs.size() == 1 && t.cb.repeats.size() == 1 && t.cb.repeats[0].first == 0xA1A1A1A1u &&
          t.cb.repeats[0].second == h.id);
    // Heard through a repeater (a hop spent): nothing is confirmed, a forged copy travels that way.
    uint8_t relayed[kMaxFrame];
    std::memcpy(relayed, frame, n);
    relayed[12] = (uint8_t)((h.flags & ~0x07) | (uint8_t)(h.hopLimit() - 1));
    t.cb.repeats.clear();
    CHECK(t.b.handleFrame(relayed, n, 0, t.cb, relay, &relay_len) == RX_DUPLICATE);
    CHECK(t.cb.repeats.empty() && t.cb.directs.size() == 1);
    // A copy that carries the id but does not open is not confirmed either.
    uint8_t forged[kMaxFrame];
    std::memcpy(forged, frame, n);
    forged[n - 1] ^= 0x01;
    CHECK(t.b.handleFrame(forged, n, 0, t.cb, relay, &relay_len) == RX_DUPLICATE);
    CHECK(t.cb.repeats.empty());
    // A frame that asks for no ACK is not answered twice.
    n = t.a.buildDirectText(0xB2B2B2B2u, t.qb, "sin", 3, frame, sizeof(frame), 0, false);
    CHECK(t.b.handleFrame(frame, n, 0, t.cb, relay, &relay_len) == RX_HANDLED);
    CHECK(t.b.handleFrame(frame, n, 0, t.cb, relay, &relay_len) == RX_DUPLICATE);
    CHECK(t.cb.repeats.empty() && t.cb.directs.size() == 2);
}

TEST(mt_ack_wants_ack, "UNIT-MT-076", "An ACK for us that asks for an ACK is answered; one that does not ask, or that came through a repeater and names no next hop, is not") {
    PkiPair t;
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    Header h;
    // A node repeats its ACK until it hears one: a copy heard directly is answered with the ACK's own packet id.
    size_t n = t.b.buildAck(0xA1A1A1A1u, 0x1001u, t.qa, frame, sizeof(frame));
    CHECK(n > 0 && parseHeader(frame, n, h) && !h.wantAck());
    frame[12] |= 0x08;
    CHECK(t.a.handleFrame(frame, n, 0, t.ca, relay, &relay_len) == RX_HANDLED);
    CHECK(t.ca.acks.size() == 1 && t.ca.acks[0].id == 0x1001u);
    CHECK(t.ca.acks_for_ack.size() == 1 && t.ca.acks_for_ack[0].first == 0xB2B2B2B2u &&
          t.ca.acks_for_ack[0].second == h.id);
    // A retried copy of that ACK answers at 0 hops (onAckForAck), not as a 2-hop direct repeat.
    CHECK(t.a.handleFrame(frame, n, 0, t.ca, relay, &relay_len) == RX_DUPLICATE);
    CHECK(t.ca.repeats.empty() && t.ca.acks_for_ack.size() == 2 && t.ca.acks_for_ack[1].second == h.id);
    // Without want_ack there is nothing to answer.
    n = t.b.buildAck(0xA1A1A1A1u, 0x1002u, t.qa, frame, sizeof(frame));
    CHECK(t.a.handleFrame(frame, n, 0, t.ca, relay, &relay_len) == RX_HANDLED);
    CHECK(t.ca.acks.size() == 2 && t.ca.acks_for_ack.size() == 2);
    // A hop spent and no route: a repeat of some other node's ACK.
    n = t.b.buildAck(0xA1A1A1A1u, 0x1003u, t.qa, frame, sizeof(frame));
    CHECK(parseHeader(frame, n, h));
    frame[12] = (uint8_t)((h.flags & ~0x07) | (uint8_t)(h.hopLimit() - 1) | 0x08);
    CHECK(t.a.handleFrame(frame, n, 0, t.ca, relay, &relay_len) == RX_HANDLED);
    CHECK(t.ca.acks.size() == 3 && t.ca.acks_for_ack.size() == 2);
    // The same with our relay byte as next hop is routed to us and is answered.
    n = t.b.buildAck(0xA1A1A1A1u, 0x1004u, t.qa, frame, sizeof(frame));
    CHECK(parseHeader(frame, n, h));
    frame[12] = (uint8_t)((h.flags & ~0x07) | (uint8_t)(h.hopLimit() - 1) | 0x08);
    frame[14] = relayByte(0xA1A1A1A1u);
    CHECK(t.a.handleFrame(frame, n, 0, t.ca, relay, &relay_len) == RX_HANDLED);
    CHECK(t.ca.acks_for_ack.size() == 3 && t.ca.acks_for_ack[2].second == h.id);
    // A NodeInfo request carries the answer's hop limit: the hops it used plus two, within ours.
    n = t.b.buildNodeInfoTo(3, 0xA1A1A1A1u, true, frame, sizeof(frame));
    CHECK(parseHeader(frame, n, h));
    frame[12] = (uint8_t)((h.flags & ~0x07) | (uint8_t)(h.hopLimit() - 1));
    CHECK(t.a.handleFrame(frame, n, 0, t.ca, relay, &relay_len) == RX_HANDLED);
    CHECK(t.ca.asks.size() == 1 && t.ca.asks[0].reply_hops == responseHopLimit(1, t.a.hopLimit()));
}

TEST(mt_response_hop_limit, "UNIT-MT-077", "An answer to a request carries the hops it used plus two, never more than our own hop limit, and a frame we start keeps ours") {
    CHECK(responseHopLimit(0, 7) == 2);
    CHECK(responseHopLimit(1, 7) == 3);
    CHECK(responseHopLimit(5, 7) == 7);
    CHECK(responseHopLimit(6, 7) == 7);
    CHECK(responseHopLimit(0, 1) == 1);
    CHECK(responseHopLimit(5, 3) == 5);  // farther than our limit: as far as it came
    // A received frame: hop_start 0 without the 2.5+ bitfield is unknown, with it a zero-hop frame.
    Header z = {};
    z.flags = 0;
    CHECK(responseHopLimitFor(z, false, 3) == 3);
    CHECK(responseHopLimitFor(z, true, 3) == 0);
    z.flags = (uint8_t)(1 | (3 << 5));  // two hops used
    CHECK(responseHopLimitFor(z, true, 7) == 4 && responseHopLimitFor(z, false, 3) == 3);
    z.flags = (uint8_t)(3 | (1 << 5));  // hop_start below hop_limit: unknown
    CHECK(responseHopLimitFor(z, true, 3) == 3);
    PkiPair t;
    uint8_t frame[kMaxFrame];
    Header h;
    t.b.setHopLimit(7);
    size_t n = t.b.buildAck(0xA1A1A1A1u, 1, t.qa, frame, sizeof(frame), responseHopLimit(1, 7));
    CHECK(n > 0 && parseHeader(frame, n, h) && h.hopLimit() == 3 && h.hopStart() == 3);
    // An ACK to an ACK goes out with hop limit 0: it travels no further.
    n = t.b.buildAck(0xA1A1A1A1u, 2, t.qa, frame, sizeof(frame), 0);
    CHECK(n > 0 && parseHeader(frame, n, h) && h.hopLimit() == 0 && h.hopStart() == 0);
    // No limit given: ours.
    n = t.b.buildAck(0xA1A1A1A1u, 3, t.qa, frame, sizeof(frame));
    CHECK(n > 0 && parseHeader(frame, n, h) && h.hopLimit() == 7 && h.hopStart() == 7);
    n = t.b.buildNodeInfoTo(3, 0xA1A1A1A1u, true, frame, sizeof(frame), responseHopLimit(0, 7));
    CHECK(n > 0 && parseHeader(frame, n, h) && h.to == 0xA1A1A1A1u && h.hopLimit() == 2 && h.hopStart() == 2);
    n = t.b.buildNodeInfoTo(3, 0xA1A1A1A1u, true, frame, sizeof(frame));
    CHECK(n > 0 && parseHeader(frame, n, h) && h.hopLimit() == 7);
}

TEST(mt_direct_not_delivered, "ZTC-MT-001", "A direct text we could not deliver is never confirmed; a copy is delivered once there is room, and only then a repeat asks for its ACK") {
    PkiPair t;
    uint8_t frame[kMaxFrame], relay[kMaxFrame];
    size_t relay_len;
    size_t n = t.a.buildDirectText(0xB2B2B2B2u, t.qb, "hola", 4, frame, sizeof(frame), 0, true);
    CHECK(n > 0);
    t.cb.delivers = false;
    for (int i = 0; i < 3; i++) {
        t.b.handleFrame(frame, n, 0, t.cb, relay, &relay_len);
        CHECK(t.cb.directs.empty() && t.cb.repeats.empty() && relay_len == 0);
    }
    t.cb.delivers = true;
    CHECK(t.b.handleFrame(frame, n, 0, t.cb, relay, &relay_len) == RX_HANDLED);
    CHECK(t.cb.directs.size() == 1 && t.cb.repeats.empty());
    CHECK(t.b.handleFrame(frame, n, 0, t.cb, relay, &relay_len) == RX_DUPLICATE);
    CHECK(t.cb.directs.size() == 1 && t.cb.repeats.size() == 1);
}

TEST(mt_clip_text, "ZTC-MT-002", "A text longer than MeshCore's is cut between characters and marked; one that fits is whole") {
    char out[12];
    CHECK(clipText(out, sizeof(out), "12345678901", 11) == 11 && std::string(out) == "12345678901");
    CHECK(clipText(out, sizeof(out), "123456789012", 12) == 11 && std::string(out) == "12345678\xE2\x80\xA6");
    // The cut falls inside the two bytes of 'ñ' and inside the four of an emoji: neither is left in half.
    CHECK(clipText(out, sizeof(out), "1234567\xC3\xB1zzz", 12) == 10 && std::string(out) == "1234567\xE2\x80\xA6");
    CHECK(clipText(out, sizeof(out), "12345\xF0\x9F\x98\x80zzz", 12) == 8 && std::string(out) == "12345\xE2\x80\xA6");
    CHECK(clipText(out, 3, "abcd", 4) == 0 && out[0] == '\0');
    CHECK(clipText(out, 3, "ab", 2) == 2 && std::string(out) == "ab");
}

TEST(mt_key_cache_find, "ZTC-MT-003", "The node behind a loose key is found by a match, and not once its key is gone") {
    KeyCache<4> keys;
    const uint8_t k[32] = {1};
    uint32_t node = 0;
    keys.put(0x11u, k);
    keys.put(0x22u, k);
    CHECK(keys.findNode([](uint32_t n) { return n == 0x22u; }, node) && node == 0x22u);
    keys.remove(0x22u);
    CHECK(!keys.findNode([](uint32_t n) { return n == 0x22u; }, node));
}
