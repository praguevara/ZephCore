#include "dispatcher_fixture.h"
#include <algorithm>
#include <cstring>
#include <mesh/LbtBackoff.h>
using namespace test_support;

TEST(dispatch_foreign_rx, "ZTC-DISPATCH-001", "A consumed foreign frame never reaches the MeshCore parser") {
    Fixture f; f.begin();
    const std::vector<uint8_t> meshcore = {9, 0, 0xAA}, other = {0xDE, 0xAD, 0xBE, 0xEF, 1, 2, 3};
    f.radio.incoming = {other, meshcore};
    f.dispatcher.consume_foreign = true; f.dispatcher.loop();
    CHECK(f.dispatcher.foreign_rx.size() == 2 && f.dispatcher.received.empty());
    CHECK(f.pool.getFreeCount() == 32);  // nothing was allocated for a consumed frame
    f.radio.incoming = {meshcore};
    f.dispatcher.consume_foreign = false; f.dispatcher.loop();
    CHECK(f.dispatcher.foreign_rx.size() == 3 && f.dispatcher.received.size() == 1);
    CHECK(f.dispatcher.received[0].header == 9 && f.dispatcher.received[0].payload_len == 1);
}

TEST(dispatch_foreign_tx, "ZTC-DISPATCH-002", "A foreign frame goes out as its payload alone, flagged for the radio") {
    Fixture f; f.begin();
    std::vector<uint8_t> frame(40);
    for (size_t i = 0; i < frame.size(); i++) frame[i] = (uint8_t)(i * 3 + 1);
    CHECK(f.dispatcher.sendForeign(frame.data(), (int)frame.size(), 1, 0));
    CHECK(!f.dispatcher.sendForeign(frame.data(), 0, 1, 0));
    std::vector<uint8_t> big(256, 1);
    CHECK(!f.dispatcher.sendForeign(big.data(), (int)big.size(), 1, 0));
    f.dispatcher.loop();
    CHECK(f.radio.sent.size() == 1 && f.radio.sent[0] == frame && f.radio.sent_foreign[0]);
    f.complete();
    CHECK(f.pool.getFreeCount() == 32 && f.dispatcher.successes == 1);
    // A MeshCore packet queued afterwards is not flagged and keeps its framing.
    f.dispatcher.sendPacket(f.packet(), 2, 0); f.dispatcher.loop();
    CHECK(f.radio.sent.size() == 2 && !f.radio.sent_foreign[1] &&
          f.radio.sent[1] == std::vector<uint8_t>({9, 0, 0xAA}));
    f.complete();
}

TEST(dispatch_foreign_airtime, "ZTC-DISPATCH-003", "A foreign TX is charged its own airtime on its payload length and is not a MeshCore flood") {
    Fixture f; f.begin();
    std::vector<uint8_t> frame(40, 7);
    CHECK(f.dispatcher.sendForeign(frame.data(), (int)frame.size(), 1, 0));
    f.dispatcher.loop(); f.complete();
    CHECK(f.radio.foreign_airtime_len == 40 && f.dispatcher.getTotalAirTime() == 60);
    CHECK(f.dispatcher.getNumSentFlood() == 0 && f.dispatcher.getNumSentDirect() == 0);
    f.dispatcher.sendPacket(f.packet(), 2, 0); f.dispatcher.loop(); f.complete();
    CHECK(f.dispatcher.getTotalAirTime() == 160 && f.dispatcher.getNumSentFlood() == 1);
}

TEST(dispatch_foreign_rx_airtime, "ZTC-DISPATCH-004", "A consumed foreign frame counts as receive airtime, with its own preamble; a MeshCore one with the MeshCore estimate") {
    Fixture f; f.begin();
    const std::vector<uint8_t> meshcore = {9, 0, 0xAA}, other(30, 0xDE);
    f.radio.incoming = {other};
    f.dispatcher.consume_foreign = true; f.dispatcher.loop();
    CHECK(f.radio.foreign_airtime_len == 30 && f.dispatcher.getReceiveAirTime() == 60);
    f.radio.incoming = {meshcore};
    f.dispatcher.consume_foreign = false; f.dispatcher.loop();
    CHECK(f.dispatcher.getReceiveAirTime() == 160);
}

TEST(dispatch_foreign_airtime_total, "ZTC-DISPATCH-005", "Foreign airtime counts the foreign frames heard and sent, and no MeshCore one") {
    Fixture f; f.begin();
    std::vector<uint8_t> frame(40, 7);
    CHECK(f.dispatcher.sendForeign(frame.data(), (int)frame.size(), 1, 0));
    f.dispatcher.loop(); f.complete();
    CHECK(f.dispatcher.getForeignAirTime() == 60);
    f.dispatcher.sendPacket(f.packet(), 2, 0); f.dispatcher.loop(); f.complete();
    CHECK(f.dispatcher.getForeignAirTime() == 60 && f.dispatcher.getTotalAirTime() == 160);
    const std::vector<uint8_t> meshcore = {9, 0, 0xAA}, other(30, 0xDE);
    f.radio.incoming = {other};
    f.dispatcher.consume_foreign = true; f.dispatcher.loop();
    CHECK(f.dispatcher.getForeignAirTime() == 120);
    f.radio.incoming = {meshcore};
    f.dispatcher.consume_foreign = false; f.dispatcher.loop();
    CHECK(f.dispatcher.getForeignAirTime() == 120 && f.dispatcher.getReceiveAirTime() == 160);
}

TEST(dispatch_foreign_heard_airtime, "ZTC-DISPATCH-006", "The airtime of a frame offered as foreign is readable while it is handled, and only a consumed one stays counted") {
    Fixture f; f.begin();
    const std::vector<uint8_t> meshcore = {9, 0, 0xAA}, other(30, 0xDE);
    CHECK(f.dispatcher.getHeardForeignAirTime() == 0);
    f.radio.incoming = {other};
    f.dispatcher.consume_foreign = true; f.dispatcher.loop();
    CHECK(f.dispatcher.heard_air.size() == 1 && f.dispatcher.heard_air[0] == 60);
    CHECK(f.dispatcher.getHeardForeignAirTime() == 0 && f.dispatcher.getForeignAirTime() == 60);
    f.radio.incoming = {meshcore};
    f.dispatcher.consume_foreign = false; f.dispatcher.loop();
    CHECK(f.dispatcher.heard_air.size() == 2 && f.dispatcher.heard_air[1] == 60);
    CHECK(f.dispatcher.getHeardForeignAirTime() == 0 && f.dispatcher.getForeignAirTime() == 60);
}

TEST(dispatch_foreign_queue, "ZTC-DISPATCH-007", "Foreign frames in the queue are counted, and the lowest priority leaves after a due MeshCore packet") {
    Fixture f; f.begin();
    CHECK(f.dispatcher.getForeignQueued() == 0);
    std::vector<uint8_t> frame(30, 9);
    for (int i = 0; i < 3; i++) CHECK(f.dispatcher.sendForeign(frame.data(), (int)frame.size(), 0xFE, 0));
    f.dispatcher.sendPacket(f.packet(), 5, 0);
    CHECK(f.dispatcher.getForeignQueued() == 3);
    f.dispatcher.loop();
    CHECK(f.radio.sent.size() == 1 && !f.radio.sent_foreign[0]);   // the MeshCore packet first
    f.complete();
    f.clock.now += 100;                                            // the wait drawn after our own TX
    f.dispatcher.loop();
    CHECK(f.radio.sent.size() == 2 && f.radio.sent_foreign[1]);     // then the foreign ones
    CHECK(f.dispatcher.getForeignQueued() == 2);
}

TEST(dispatch_tx_wake, "ZTC-DISPATCH-008", "A later packet never delays the wake of a sooner one, and the next packet keeps a wake after the first is sent") {
    Fixture f; f.begin();
    f.dispatcher.sendPacket(f.packet(), 2, 100);
    f.dispatcher.sendPacket(f.packet(), 2, 600);
    CHECK(f.dispatcher.wakes == std::vector<uint32_t>({100}));   // the 600 ms packet left the armed wake alone
    f.clock.now = 200; f.dispatcher.loop();
    CHECK(f.radio.sent.size() == 1);
    f.complete();
    f.dispatcher.loop();
    CHECK(f.dispatcher.wakes.back() == 500);                     // armed for the packet still waiting
    f.clock.now = 700; f.dispatcher.loop(); f.complete();
    CHECK(f.radio.sent.size() == 2);
    Fixture g; g.begin();
    g.dispatcher.sendPacket(g.packet(), 2, 600);
    g.dispatcher.sendPacket(g.packet(), 2, 100);
    CHECK(g.dispatcher.wakes == std::vector<uint32_t>({600, 100}));   // a sooner packet moves it forward
    g.clock.now = 200; g.dispatcher.loop(); g.complete(); g.dispatcher.loop();
    CHECK(g.dispatcher.wakes.back() == 500);
    g.clock.now = 700; g.dispatcher.loop(); g.complete();
}

TEST(dispatch_recontend_foreign, "ZTC-DISPATCH-009", "After a frame every waiting foreign frame draws again, due or not; a MeshCore packet still ahead keeps its slot") {
    Fixture f; f.begin();
    std::vector<uint8_t> frame(30, 9);
    CHECK(f.dispatcher.sendForeign(frame.data(), (int)frame.size(), 0xFE, 5000, 2, -8));
    f.dispatcher.sendPacket(f.packet(), 2, 5000);
    CHECK(f.pool.getOutboundByIdx(0)->tx_window == 2 && f.pool.getOutboundByIdx(0)->_snr == -8);
    f.clock.now = 1000; f.radio.incoming = {{9, 0, 0xAA}};
    f.dispatcher.loop();
    CHECK(f.pool.getOutboundSchedule(0) == 1100 && f.pool.getOutboundSchedule(1) == 5100);
    while (f.pool.getOutboundTotal() > 0) f.pool.free(f.pool.removeOutboundByIdx(0));
}

TEST(dispatch_tx_stalls, "ZTC-DISPATCH-010", "TX stalls are counted per cause with age and longest streak") {
    mesh::TxStall lbt, rx;
    char buf[96];
    mesh::formatTxStalls(buf, sizeof(buf), lbt, rx, 5000);
    CHECK(std::string(buf) == "lbt n=0 | rx n=0");
    lbt.record(10000, 4100);
    lbt.record(20000, 8200);
    lbt.record(30000, 4100);
    rx.record(0, 4050);  // uptime 0 still reads as "happened"
    mesh::formatTxStalls(buf, sizeof(buf), lbt, rx, 95000);
    CHECK(std::string(buf) == "lbt n=3 ago=65s max=8200ms | rx n=1 ago=94s max=4050ms");
    CHECK(mesh::formatTxStalls(buf, 8, lbt, rx, 95000) > 8);  // truncated, never overrun
    CHECK(std::strlen(buf) == 7);
}

TEST(dispatch_foreign_needs_radio, "ZTC-DISPATCH-011", "A radio that cannot take a second sync word is never handed a foreign frame") {
    Fixture f; f.begin();
    f.radio.foreign_capable = false;
    std::vector<uint8_t> frame(40, 7);
    CHECK(!f.dispatcher.sendForeign(frame.data(), (int)frame.size(), 1, 0));
    CHECK(f.pool.getFreeCount() == 32 && f.dispatcher.getForeignQueued() == 0);
    f.dispatcher.loop();
    CHECK(f.radio.sent.empty());
}

TEST(dispatch_foreign_not_logged_raw, "ZTC-DISPATCH-012", "A consumed foreign frame is not logged as a raw MeshCore packet; a MeshCore one is") {
    Fixture f; f.begin();
    const std::vector<uint8_t> meshcore = {9, 0, 0xAA}, other = {0xDE, 0xAD, 0xBE, 0xEF, 1, 2, 3};
    f.radio.incoming = {other, other};
    f.dispatcher.consume_foreign = true; f.dispatcher.loop();
    CHECK(f.dispatcher.foreign_rx.size() == 2 && f.dispatcher.raw_logged == 0);
    f.radio.incoming = {meshcore};
    f.dispatcher.consume_foreign = false; f.dispatcher.loop();
    CHECK(f.dispatcher.raw_logged == 1);
}

TEST(dispatch_foreign_long, "ZTC-DISPATCH-013", "A foreign frame up to 255 bytes goes out whole, its tail slot comes back, and when the slots are used the frame is refused") {
    Fixture f; f.begin();
    std::vector<uint8_t> frame(255);
    for (size_t i = 0; i < frame.size(); i++) frame[i] = (uint8_t)(i * 5 + 3);
    CHECK(f.dispatcher.sendForeign(frame.data(), (int)frame.size(), 1, 0));
    CHECK(f.dispatcher.getForeignQueued() == 1 && f.pool.getFreeCount() == 31);
    f.dispatcher.loop();
    CHECK(f.radio.sent.size() == 1 && f.radio.sent[0] == frame && f.radio.sent_foreign[0]);
    f.complete();
    CHECK(f.radio.foreign_airtime_len == 255 && f.pool.getFreeCount() == 32);
    std::vector<uint8_t> edge(184, 7), over(185, 9);                                  // 184 needs no slot, 185 does
    for (int i = 0; i < mesh::ForeignTail::SLOTS; i++) CHECK(f.dispatcher.sendForeign(over.data(), (int)over.size(), 1, 10000));
    CHECK(!f.dispatcher.sendForeign(over.data(), (int)over.size(), 1, 10000));         // no slot left
    CHECK(f.dispatcher.sendForeign(edge.data(), (int)edge.size(), 1, 10000));          // a short frame does not need one
    CHECK(f.pool.getFreeCount() == 32 - mesh::ForeignTail::SLOTS - 1);
    f.clock.now += 10001;
    for (int i = 0; i < mesh::ForeignTail::SLOTS + 1; i++) { f.dispatcher.loop(); f.complete(); f.clock.now += 100; }
    CHECK(f.pool.getFreeCount() == 32 && f.radio.sent.size() == (size_t)mesh::ForeignTail::SLOTS + 2);
    CHECK(f.dispatcher.sendForeign(over.data(), (int)over.size(), 1, 0));              // the slots are free again
}

TEST(dispatch_foreign_expiry, "ZTC-DISPATCH-014", "A foreign TX is given 1.5 x its own airtime before it is abandoned, not the MeshCore one") {
    Fixture f; f.begin();
    f.radio.foreign_airtime = 1000;
    std::vector<uint8_t> frame(40, 7);
    CHECK(f.dispatcher.sendForeign(frame.data(), (int)frame.size(), 1, 0));
    const uint32_t start = f.clock.now;
    f.dispatcher.loop(); CHECK(f.radio.sent.size() == 1);
    f.radio.active = false;
    f.clock.now = start + 1500; f.dispatcher.loop();               // past MeshCore's 300 ms, within its own 1500
    CHECK(f.dispatcher.failures == 0 && f.radio.finished == 0);
    f.clock.now = start + 1501; f.dispatcher.loop();
    CHECK(f.dispatcher.failures == 1 && f.radio.finished == 1 && f.pool.getFreeCount() == 32);
}

TEST(dispatch_foreign_residual, "ZTC-DISPATCH-015", "Releasing a slot that carries another use's transport codes never hands back a foreign tail") {
    Fixture f; f.begin();
    // A received TRANSPORT_FLOOD leaves a region code in the slot, MeshCore's second code zero.
    std::vector<uint8_t> flood(8, 0);
    flood[0] = uint8_t((PAYLOAD_TYPE_TXT_MSG << 2) | ROUTE_TYPE_TRANSPORT_FLOOD);
    flood[1] = 0x34; flood[2] = 0x12;
    flood[6] = 0xAA; flood[7] = 0xBB;
    std::vector<mesh::Packet*> held;
    while (auto q = f.dispatcher.obtainNewPacket()) held.push_back(q);
    CHECK(held.size() == 32);
    auto p = held.front(); held.erase(held.begin());
    CHECK(f.dispatcher.tryParsePacket(p, flood.data(), (int)flood.size()));
    CHECK(p->transport_codes[0] == 0x1234 && p->transport_codes[1] == 0);
    f.dispatcher.releasePacket(p);
    CHECK(f.dispatcher.obtainNewPacket() == p);            // the pool hands the freed slot out again
    for (auto q : held) f.dispatcher.releasePacket(q);
    // A long foreign frame now owns the first tail slot.
    std::vector<uint8_t> over(200, 7);
    CHECK(f.dispatcher.sendForeign(over.data(), (int)over.size(), 1, 10000));
    // The app sends a raw frame with the foreign header byte and it does not parse.
    const uint8_t bad[] = {0xFD, 0x00};
    CHECK(!f.dispatcher.tryParsePacket(p, bad, sizeof(bad)));
    f.dispatcher.releasePacket(p);
    // Only the tail slots nobody holds are takeable.
    int taken = 0;
    for (int i = 0; i < mesh::ForeignTail::SLOTS; i++) {
        if (f.dispatcher.sendForeign(over.data(), (int)over.size(), 1, 10000)) taken++;
    }
    CHECK(taken == mesh::ForeignTail::SLOTS - 1);
}

TEST(dispatch_tx_abandoned, "ZTC-DISPATCH-016", "A transmit the driver gives up on before its expiry arms a wake for it, and a packet queued behind goes out then") {
    Fixture f; f.begin();
    f.dispatcher.sendPacket(f.packet(), 2, 0);
    f.dispatcher.loop(); f.radio.active = false;                       // concluded with an error, no completion
    f.clock.now = 150; f.dispatcher.loop();                            // the TX_DONE wake, expiry at 400
    CHECK(f.radio.sent.size() == 1 && f.dispatcher.failures == 0);     // held: the expiry is still the bound
    CHECK(f.pool.getFreeCount() == 31 && f.pool.getOutboundTotal() == 0);
    CHECK(f.dispatcher.msUntilNextMaintenance() == 251);               // and the loop can sleep until it
    f.dispatcher.sendPacket(f.packet(), 2, 0);                         // one waits behind the abandoned TX
    f.clock.now = 400; f.dispatcher.loop();
    CHECK(f.dispatcher.failures == 0 && f.radio.sent.size() == 1);     // at the expiry itself still held
    f.clock.now = 401;
    CHECK(f.dispatcher.msUntilNextMaintenance() == 0);                 // already past expiry: wake at once
    f.dispatcher.loop();
    CHECK(f.dispatcher.failures == 1 && f.radio.finished == 1 && f.radio.sent.size() == 2);
    f.complete(); CHECK(f.pool.getFreeCount() == 32);
}

TEST(dispatch_foreign_lbt_hold, "ZTC-DISPATCH-017", "A refused foreign frame waits out its own window, and holds a MeshCore packet for one LBT slot only") {
    Fixture f; f.begin();
    f.dispatcher.foreign_delay = 3000;
    std::vector<uint8_t> frame(30, 9);
    CHECK(f.dispatcher.sendForeign(frame.data(), (int)frame.size(), 1, 0));
    f.radio.accept = false; f.dispatcher.loop();                   // busy channel at 100
    CHECK(f.radio.attempts == 1 && f.dispatcher.wakes.back() == 100);
    f.radio.accept = true;
    f.dispatcher.sendPacket(f.packet(), 2, 0);
    f.clock.now = 200; f.dispatcher.loop();                        // one MeshCore slot later
    CHECK(f.radio.sent.size() == 1 && !f.radio.sent_foreign[0]);
    f.complete();                                                  // our TX ended at 200: the frame draws again
    f.clock.now = 3199; f.dispatcher.loop(); CHECK(f.radio.sent.size() == 1);
    f.clock.now = 3200; f.dispatcher.loop();
    CHECK(f.radio.sent.size() == 2 && f.radio.sent_foreign[1]);
    f.complete(); CHECK(f.pool.getFreeCount() == 32);
}

TEST(dispatch_foreign_no_ceiling, "ZTC-DISPATCH-018", "cad.ceiling never sends a foreign frame without LBT; a MeshCore packet still gets it") {
    auto forcedAfter = [](bool foreign) {
        Fixture f; f.begin(); f.dispatcher.ceiling = 500;
        std::vector<uint8_t> frame(30, 9);
        if (foreign) CHECK(f.dispatcher.sendForeign(frame.data(), (int)frame.size(), 1, 0));
        else f.dispatcher.sendPacket(f.packet(), 1, 0);
        f.radio.accept = false;
        for (uint32_t t = 100; t <= 2000; t += 100) { f.clock.now = t; f.dispatcher.loop(); }
        unsigned forced = f.radio.no_lbt;
        if (!f.radio.sent.empty()) f.complete();
        while (f.pool.getOutboundTotal() > 0) f.dispatcher.releasePacket(f.pool.removeOutboundByIdx(0));
        return forced;
    };
    CHECK(forcedAfter(false) == 1);
    CHECK(forcedAfter(true) == 0);
}

TEST(dispatch_driver_error, "ZTC-DISPATCH-019", "A driver error keeps the packet's place and holds one slot, without counting as an LBT refusal") {
    Fixture f; f.begin();
    auto a = f.packet(); a->payload[0] = 0xA1;
    auto b = f.packet(); b->payload[0] = 0xB2;
    f.dispatcher.sendPacket(a, 1, 0); f.dispatcher.sendPacket(b, 1, 0);
    f.radio.refusal = -EIO; f.radio.accept = false;
    f.dispatcher.loop();                                           // refused at 100
    CHECK(f.radio.attempts == 1 && f.dispatcher.wakes.back() == 100);
    CHECK(f.dispatcher.lbtStats() == "streak:0ms max:0ms ref:0 ceil:0");
    f.radio.accept = true;
    f.clock.now = 150; f.dispatcher.loop(); CHECK(f.radio.attempts == 1);   // held
    f.clock.now = 200; f.dispatcher.loop();
    CHECK(f.radio.sent.size() == 1 && f.radio.sent[0].back() == 0xA1);       // the refused one first
    f.complete(); f.dispatcher.loop(); f.complete();
    CHECK(f.radio.sent.size() == 2 && f.pool.getFreeCount() == 32);
}

TEST(lbt_forward_floor, "ZTC-LBT-001", "The LBT slot window is at least 16 slots until 2 * est + 2 passes it") {
    CHECK(LBT_BACKOFF_SLOTS == 16 && LBT_BACKOFF_SLOTS_MAX == 64);
    CHECK(mesh::lbtBackoffSlots(-1.0f) == 16 && mesh::lbtBackoffSlots(0.0f) == 16);
    CHECK(mesh::lbtBackoffSlots(6.9f) == 16 && mesh::lbtBackoffSlots(7.0f) == 16);
    CHECK(mesh::lbtBackoffSlots(7.5f) == 17 && mesh::lbtBackoffSlots(31.0f) == 64);
    const uint32_t slot = 20;  // SF8/62.5 kHz: 4-symbol CAD + 3 ms
    for (uint32_t rnd = 0; rnd < 64; ++rnd) {
        uint32_t d = mesh::lbtBackoffDelayMs(slot * mesh::lbtBackoffSlots(-1.0f), slot, rnd);
        CHECK(d == slot * (1 + rnd % 16));
    }
}

TEST(lbt_forward_ties, "ZTC-LBT-002", "Forwarders released by one reception end tie in at most 1 of 16 draws") {
    const uint32_t slot = 12, w = mesh::lbtBackoffSlots(-1.0f);
    uint32_t pair_ties = 0, first_ties = 0;
    for (uint32_t a = 0; a < w; ++a) {
        for (uint32_t b = 0; b < w; ++b) {
            uint32_t da = mesh::lbtBackoffDelayMs(slot * w, slot, a), db = mesh::lbtBackoffDelayMs(slot * w, slot, b);
            pair_ties += da == db;
            for (uint32_t c = 0; c < w; ++c) {
                uint32_t dc = mesh::lbtBackoffDelayMs(slot * w, slot, c);
                uint32_t first = std::min(da, std::min(db, dc));
                first_ties += (da == first) + (db == first) + (dc == first) > 1;
            }
        }
    }
    CHECK(pair_ties == 16);     // 16 of 256: two forwarders, 6.25 %
    CHECK(first_ties == 376);   // 376 of 4096: three, the first slot shared, 9.2 %
}
