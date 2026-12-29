#include "test.h"
#include <helpers/NodePrefs.h>
#include <FloodRetry.h>
#include <DirectRetry.h>
#include <mesh/Maintenance.h>
#include <string.h>
#include <initializer_list>
using namespace mesh;

/* Repeaters by their first key bytes. ME is this one; L1, L2 local; X outside. */
static const uint8_t ME[3] = {0x05, 0xC3, 0x11}, L1[3] = {0xA5, 0x3B, 0x22}, L2[3] = {0x71, 0xCE, 0x82},
                     X[3] = {0xBE, 0xEB, 0xB0};
static const char* LIST_X = "BEEBB0";
static const char* LIST_LOCAL = "A53B22,71CE82";

static NodePrefs prefs(int count, const char* only, const char* ignore) {
    NodePrefs p;
    initNodePrefs(&p);
    p.flood_retry_count = count; p.flood_retry_path = 2;
    strcpy(p.flood_retry_prefixes, only); strcpy(p.flood_retry_ignore, ignore);
    return p;
}
static Packet flood(uint8_t id, std::initializer_list<const uint8_t*> path, uint8_t type = PAYLOAD_TYPE_GRP_TXT, int sz = 2) {
    Packet p;
    p.header = ROUTE_TYPE_FLOOD | (type << PH_TYPE_SHIFT);
    p.payload_len = 20;
    memset(p.payload, id, 20);
    int n = 0;
    for (const uint8_t* h : path) memcpy(&p.path[sz * n++], h, sz);
    p.setPathHashSizeAndCount(sz, n);
    return p;
}
/* Forwards a flood at 0 that is transmitted at 100, with a wait of 1000. */
static void forward(FloodRetry& f, const NodePrefs& p, const Packet& in, const Packet& out) {
    f.noteForward(p, &in, 0);
    f.noteSent(&out, 100, 1000);
}

TEST(retry_off, "UNIT-RETRY-001", "Off by default: nothing is watched or sent again") {
    NodePrefs p; initNodePrefs(&p);
    FloodRetry f;
    forward(f, p, flood(1, {}), flood(1, {ME}));
    CHECK(f.msUntilNext(0) == MAINTENANCE_IDLE);
    CHECK(f.nextDue(p, 100000, true) == nullptr);
    CHECK(f.stats().watched == 0);
}

TEST(retry_silence, "UNIT-RETRY-002", "Unheard: sent again as it was, count times, then given up") {
    NodePrefs p = prefs(2, "", "");
    FloodRetry f;
    Packet out = flood(1, {L1, ME});
    forward(f, p, flood(1, {L1}), out);
    CHECK(f.nextDue(p, 1099, true) == nullptr);
    CHECK(f.msUntilNext(1099) == 1);
    uint32_t t = 1100;
    for (int i = 0; i < 2; i++) {
        const Packet* d = f.nextDue(p, t, true);
        CHECK(d && FloodRetry::samePacket(d, &out) && d->path_len == out.path_len && !memcmp(d->path, out.path, 4));
        f.noteQueued(d, t);
        CHECK(f.nextDue(p, t, true) == nullptr);      /* once per silence */
        f.noteSent(&out, t + 50, 1000);
        t += 1050;
    }
    CHECK(f.nextDue(p, t, true) == nullptr);
    CHECK(f.msUntilNext(t) == MAINTENANCE_IDLE);
    CHECK(f.stats().resent == 2 && f.stats().unanswered == 1 && f.stats().heard == 0);
}

TEST(retry_ignore, "UNIT-RETRY-003", "An island: local repeaters passing it on do not stop the resend, one outside does") {
    for (int mode = 0; mode < 2; mode++) {
        NodePrefs p = mode ? prefs(3, "", LIST_LOCAL) : prefs(3, LIST_X, "");
        FloodRetry f;
        forward(f, p, flood(1, {}), flood(1, {ME}));
        Packet e1 = flood(1, {ME, L1}), e2 = flood(1, {ME, L1, L2}), out = flood(1, {ME, X});
        CHECK(!f.noteHeard(p, &e1, ME, 200));
        CHECK(!f.noteHeard(p, &e2, ME, 300));
        CHECK(f.nextDue(p, 1300, true) != nullptr);
        CHECK(!f.noteHeard(p, &out, ME, 1300));
        CHECK(f.nextDue(p, 100000, true) == nullptr);
        CHECK(f.stats().heard == 1 && f.stats().resent == 0);
    }
}

TEST(retry_relayed, "UNIT-RETRY-004", "The outside repeater counts wherever it is in the path") {
    NodePrefs p = prefs(3, "", LIST_LOCAL);
    FloodRetry f;
    forward(f, p, flood(1, {}), flood(1, {ME}));
    Packet back = flood(1, {ME, X, L1});
    f.noteHeard(p, &back, ME, 200);
    CHECK(f.nextDue(p, 100000, true) == nullptr);
}

TEST(retry_source, "UNIT-RETRY-005", "The repeater a flood came from is no answer; one from outside is not watched") {
    NodePrefs any = prefs(3, "", "");
    FloodRetry f;
    forward(f, any, flood(1, {L1}), flood(1, {L1, ME}));
    Packet again = flood(1, {L1});               /* L1 sends it again itself */
    f.noteHeard(any, &again, ME, 200);
    CHECK(f.nextDue(any, 1200, true) != nullptr);
    NodePrefs p = prefs(3, LIST_X, "");
    FloodRetry g;
    forward(g, p, flood(2, {X}), flood(2, {X, ME}));
    forward(g, p, flood(3, {X, L1}), flood(3, {X, L1, ME}));
    CHECK(g.stats().watched == 0);
}

TEST(retry_queued, "UNIT-RETRY-006", "Heard while the resend is queued: the caller is told to drop it") {
    NodePrefs p = prefs(3, LIST_X, "");
    FloodRetry f;
    Packet out = flood(1, {ME}), x = flood(1, {ME, X}), l = flood(1, {ME, L1});
    forward(f, p, flood(1, {}), out);
    f.noteQueued(f.nextDue(p, 1100, true), 1100);
    CHECK(!f.noteHeard(p, &l, ME, 1150));
    CHECK(f.noteHeard(p, &x, ME, 1200));
    CHECK(!f.noteHeard(p, &x, ME, 1250));
    f.noteSent(&out, 1300, 1000);                /* too late to drop: harmless */
    CHECK(f.nextDue(p, 100000, true) == nullptr);
}

TEST(retry_limits, "UNIT-RETRY-007", "Hop gate, packet types, full table, a forward never sent") {
    NodePrefs p = prefs(3, "", "");
    FloodRetry f;
    Packet far = flood(1, {L1, L2, X});
    f.noteForward(p, &far, 0);
    for (uint8_t t : {PAYLOAD_TYPE_REQ, PAYLOAD_TYPE_ADVERT, PAYLOAD_TYPE_CONTROL, PAYLOAD_TYPE_RAW_CUSTOM}) {
        Packet o = flood(2, {}, t);
        f.noteForward(p, &o, 0);
    }
    Packet direct = flood(3, {});
    direct.header = ROUTE_TYPE_DIRECT | (PAYLOAD_TYPE_TXT_MSG << PH_TYPE_SHIFT);
    f.noteForward(p, &direct, 0);
    CHECK(f.stats().watched == 0);
    for (int i = 0; i < FloodRetry::SLOTS + 2; i++) {
        Packet o = flood(10 + i, {});
        f.noteForward(p, &o, 0);
    }
    CHECK(f.stats().watched == (uint32_t)FloodRetry::SLOTS);
    CHECK(f.nextDue(p, FloodRetry::UNSENT_MS, true) == nullptr);
    CHECK(f.msUntilNext(FloodRetry::UNSENT_MS) == MAINTENANCE_IDLE);
}

TEST(retry_lists, "UNIT-RETRY-008", "Lists: format, and hashes of 1, 2 and 3 bytes") {
    CHECK(floodRetryListValid("") && floodRetryListValid("71CE82") && floodRetryListValid("71ce82,C7618C"));
    CHECK(floodRetryListValid("111111,222222,333333,444444,555555,666666,777777,888888"));
    for (const char* bad : {"71CE8", "71CE82,", ",71CE82", "71CE82 C7618C", "71CE8G", "71CE82,C761", "auto"})
        CHECK(!floodRetryListValid(bad));
    uint8_t near[3] = {0x71, 0xCE, 0x83};
    CHECK(floodRetryListHas(LIST_LOCAL, L2, 3) && !floodRetryListHas(LIST_LOCAL, near, 3));
    CHECK(floodRetryListHas(LIST_LOCAL, near, 2) && floodRetryListHas(LIST_LOCAL, near, 1));
    CHECK(!floodRetryListHas(LIST_LOCAL, X, 1) && !floodRetryListHas("", X, 1));
    NodePrefs p = prefs(3, "zz", "");
    sanitizeNodePrefs(&p);
    CHECK(p.flood_retry_count == 0 && p.flood_retry_prefixes[0] == '\0');
}

TEST(retry_wrap, "UNIT-RETRY-009", "The millisecond clock may wrap while a flood is watched") {
    NodePrefs p = prefs(1, "", "");
    FloodRetry f;
    Packet in = flood(1, {}), out = flood(1, {ME});
    f.noteForward(p, &in, 0xFFFFFF00u);
    f.noteSent(&out, 0xFFFFFFF0u, 1000);
    CHECK(f.nextDue(p, 0xFFFFFFFFu, true) == nullptr);
    CHECK(f.msUntilNext(0) == 1000 - 16);
    CHECK(f.nextDue(p, 1000, true) != nullptr);
}

/* ------------------------------------------------------------------ auto */

/* Far repeaters whose floods X brings. */
static const uint8_t FAR[6][3] = {{0x11, 0x20, 1}, {0x12, 0x31, 1}, {0x13, 0x42, 1}, {0x14, 0x53, 1}, {0x15, 0x64, 1}, {0x16, 0x75, 1}};

/* One flood from here in a mesh where X passes on what it gets from us in round
 * `answers` (-1 = never heard), after getting it by itself when `itself`. Returns the resends. */
static int run(FloodRetry& f, const NodePrefs& p, uint8_t id, uint32_t& t, int answers, bool itself) {
    Packet in = flood(id, {}), out = flood(id, {ME}), viaMe = flood(id, {ME, X}), viaL = flood(id, {L1, X}), l = flood(id, {ME, L1});
    f.noteForward(p, &in, t);
    int n = 0;
    for (;; n++) {
        f.noteSent(&out, t, 1000);
        if (n == 0) f.noteHeard(p, &l, ME, t + 100);
        if (n == answers) f.noteHeard(p, itself ? &viaL : &viaMe, ME, t + 200);
        t += 2000;
        const Packet* d = f.nextDue(p, t, true);
        if (!d) return n;
        f.noteQueued(d, t);
    }
}
static void bringFar(FloodRetry& f, const NodePrefs& p) {
    for (int i = 0; i < 6; i++) {
        Packet c = flood(200 + i, {FAR[i], X});
        f.noteHeard(p, &c, ME, 0);
    }
}

TEST(auto_exit, "UNIT-RETRY-010", "auto: keeps trying for a weak exit that answers resends, and names it") {
    NodePrefs p = prefs(3, "auto", "");
    FloodRetry f;
    bringFar(f, p);
    uint32_t t = 0;
    int sent = 0;
    for (int i = 0; i < 200; i++) {          /* half of the floods are answered, each in another round */
        int r = run(f, p, i, t, i % 2 == 0 ? (i / 2) % 4 : -1, false);
        if (i >= 100) sent += r;
    }
    CHECK(sent > 110);                       /* of at most about 220 */
    char list[40];
    CHECK(f.exitFinder().formatExits(list, sizeof(list)) >= 1);
    CHECK(strstr(list, "BEEB") != nullptr);
}

TEST(auto_mesh, "UNIT-RETRY-011", "auto: hardly resends for a neighbour that gets floods by other ways") {
    NodePrefs p = prefs(3, "auto", "");
    FloodRetry f;
    bringFar(f, p);
    uint32_t t = 0;
    int sent = 0;
    for (int i = 0; i < 300; i++) {
        int r = run(f, p, i, t, i % 3 == 0 ? 0 : -1, true);
        if (i >= 100) sent += r;
    }
    CHECK(sent < 60);
}

TEST(auto_deaf, "UNIT-RETRY-012", "auto: gives up on one that never answers, but still tries now and then") {
    NodePrefs p = prefs(3, "auto", "");
    FloodRetry f;
    bringFar(f, p);
    uint32_t t = 0;
    int sent = 0;
    for (int i = 0; i < 600; i++) {
        int r = run(f, p, i, t, -1, false);
        if (i >= 300) sent += r;
    }
    CHECK(sent < 90);
}

TEST(retry_budget, "UNIT-RETRY-013", "Airtime budget low: no resend, and the watch ends") {
    for (const char* mode : {"", "auto"}) {
        NodePrefs p = prefs(3, mode, "");
        FloodRetry f;
        forward(f, p, flood(1, {}), flood(1, {ME}));
        CHECK(f.nextDue(p, 1100, false) == nullptr);
        CHECK(f.msUntilNext(1100) == MAINTENANCE_IDLE);
    }
}

TEST(retry_stale, "UNIT-RETRY-014", "A resend stuck in the queue is handed back to be dropped, once") {
    NodePrefs p = prefs(3, "", "");
    FloodRetry f;
    Packet out = flood(1, {ME});
    forward(f, p, flood(1, {}), out);
    f.noteQueued(f.nextDue(p, 1100, true), 1100);
    uint32_t late = 1100 + FloodRetry::UNSENT_MS;
    CHECK(f.nextStale(late - 1) == nullptr);
    CHECK(f.nextDue(p, late, true) == nullptr);
    const Packet* s = f.nextStale(late);
    CHECK(s && FloodRetry::samePacket(s, &out));
    CHECK(f.nextStale(late) == nullptr && f.msUntilNext(late) == MAINTENANCE_IDLE);
}

TEST(retry_private, "UNIT-RETRY-015", "Messages, ACKs and paths: 2 resends at most; channels: up to 5") {
    for (uint8_t type : {PAYLOAD_TYPE_ACK, PAYLOAD_TYPE_TXT_MSG, PAYLOAD_TYPE_PATH, PAYLOAD_TYPE_GRP_TXT}) {
        NodePrefs p = prefs(5, LIST_X, "");
        FloodRetry f;
        Packet out = flood(1, {ME}, type);
        forward(f, p, flood(1, {}, type), out);
        uint32_t t = 1100;
        int n = 0;
        while (const Packet* d = f.nextDue(p, t, true)) {
            f.noteQueued(d, t);
            f.noteSent(&out, t, 1000);
            t += 1000;
            n++;
        }
        CHECK(n == (type == PAYLOAD_TYPE_GRP_TXT ? 5 : 2));
    }
}

TEST(auto_five, "UNIT-RETRY-016", "auto with the highest count stays within its tables") {
    NodePrefs p = prefs(5, "auto", "");
    FloodRetry f;
    bringFar(f, p);
    uint32_t t = 0;
    for (int i = 0; i < 250; i++) CHECK(run(f, p, i, t, i % 2 ? i % 6 : -1, false) <= 5);
}

TEST(auto_crowd, "UNIT-RETRY-017", "auto: passing strangers do not push out an exit that has answered") {
    NodePrefs p = prefs(3, "auto", "");
    FloodRetry f;
    bringFar(f, p);
    uint32_t t = 0;
    for (int i = 0; i < 60; i++) run(f, p, i, t, i % 3 == 0 ? (i / 3) % 4 : -1, false);
    for (int i = 0; i < 60; i++) {
        uint8_t who[3] = {(uint8_t)(0x20 + i), 0x77, 0};
        Packet c = flood(100 + i, {who});
        f.noteHeard(p, &c, ME, t);
    }
    Packet c = flood(250, {ME, X});
    CHECK(f.exitFinder().neighboursIn(&c, 1) != 0);
}

TEST(auto_view, "UNIT-RETRY-018", "auto: the views name an exit, a local, a served and a deaf neighbour") {
    NodePrefs p = prefs(3, "auto", "");
    FloodRetry f, g, h;
    bringFar(f, p); bringFar(g, p); bringFar(h, p);
    uint32_t t = 0, u = 0, w = 0;
    char buf[125], line[150];
    for (int i = 0; i < 200; i++) {
        run(f, p, i, t, i % 2 == 0 ? (i / 2) % 4 : -1, false);
        run(g, p, i, u, i % 3 == 0 ? 0 : -1, true);
        run(h, p, i, w, -1, false);
    }
    CHECK(f.exitFinder().formatNodes(0, buf, sizeof(buf)) == 0);
    CHECK(strstr(buf, "BEEB exit 6") != nullptr);
    CHECK(strstr(buf, "A53B good 0") != nullptr);
    CHECK(f.exitFinder().formatNode(0xBEEB, line, sizeof(line)) && strstr(line, "BEEB exit: ") == line);
    CHECK(!f.exitFinder().formatNode(0x1234, line, sizeof(line)));
    g.exitFinder().formatNodes(0, buf, sizeof(buf));
    CHECK(strstr(buf, "BEEB served") != nullptr);
    h.exitFinder().formatNodes(0, buf, sizeof(buf));
    CHECK(strstr(buf, "BEEB exit") == nullptr);
    fprintf(stderr, "%s\n%s\n", buf, line);
}

TEST(auto_pages, "UNIT-RETRY-019", "auto: a long list comes in pages and leaves nobody out") {
    NodePrefs p = prefs(3, "auto", "");
    FloodRetry f;
    for (int i = 0; i < 24; i++) {
        uint8_t who[3] = {(uint8_t)(0x20 + i), 0x77, 0};
        Packet c = flood(i, {who});
        f.noteHeard(p, &c, ME, 0);
    }
    char buf[60];
    int from = 0, n = 0;
    do {
        from = f.exitFinder().formatNodes(from, buf, sizeof(buf));
        for (const char* s = buf; (s = strstr(s, " new ")); s++) n++;
    } while (from);
    CHECK(n == 24);
}

TEST(hold_open, "UNIT-RETRY-020", "Hold: an unanswered channel message goes out when the exit is heard with another flood") {
    NodePrefs p = prefs(1, LIST_X, "");
    p.flood_retry_hold = 10;
    FloodRetry f;
    Packet out = flood(1, {ME});
    forward(f, p, flood(1, {}), out);
    f.noteQueued(f.nextDue(p, 1100, true), 1100);
    f.noteSent(&out, 1200, 1000);
    CHECK(f.nextDue(p, 2200, true) == nullptr);          /* silent: held, no blind resend */
    CHECK(f.stats().held == 1);
    Packet local = flood(2, {L1}), exit = flood(3, {L1, X});
    f.noteHeard(p, &local, ME, 60000);
    CHECK(f.nextDue(p, 70000, true) == nullptr);
    f.noteHeard(p, &exit, ME, 80000);
    CHECK(f.nextDue(p, 80000 + FloodRetry::OPEN_MS - 1, true) == nullptr);
    const Packet* d = f.nextDue(p, 80000 + FloodRetry::OPEN_MS, true);
    CHECK(d && FloodRetry::samePacket(d, &out));
    f.noteQueued(d, 82000);
    f.noteSent(&out, 82100, 1000);
    Packet x = flood(1, {ME, X});
    f.noteHeard(p, &x, ME, 82500);
    CHECK(f.nextDue(p, 900000, true) == nullptr && f.stats().heard == 1 && f.stats().resent == 2);
}

TEST(hold_limits, "UNIT-RETRY-021", "Hold: ends after its minutes, after 60 floods, never for a DM or ACK or without a list") {
    Packet exit = flood(200, {X});
    for (int c = 0; c < 6; c++) {
        NodePrefs p = prefs(0 + 1, c == 5 ? "" : LIST_X, "");
        p.flood_retry_hold = 10;
        uint8_t type = c == 2 ? PAYLOAD_TYPE_TXT_MSG : c == 3 ? PAYLOAD_TYPE_ACK : PAYLOAD_TYPE_GRP_TXT;
        FloodRetry f;
        Packet out = flood(1, {ME}, type);
        forward(f, p, flood(1, {}, type), out);
        f.noteQueued(f.nextDue(p, 1100, true), 1100);
        f.noteSent(&out, 1200, 1000);
        CHECK(f.nextDue(p, 2200, true) == nullptr);
        uint32_t t = 300000;
        if (c == 0) { t = 2200 + 600000; CHECK(f.nextDue(p, t, true) == nullptr); }
        if (c == 1) for (int i = 0; i < 61; i++) { Packet o = flood(10 + i, {L1, L2, L1}); f.noteForward(p, &o, t); }
        f.noteHeard(p, &exit, ME, t);
        CHECK((f.nextDue(p, t + 2000, true) != nullptr) == (c == 4));
    }
}

TEST(hold_full, "UNIT-RETRY-022", "Hold: a held flood gives its place to a new one; two tries at most") {
    NodePrefs p = prefs(0 + 1, LIST_X, "");
    p.flood_retry_hold = 10;
    FloodRetry f;
    for (int i = 0; i < FloodRetry::SLOTS + 3; i++) {
        Packet in = flood(i, {}), out = flood(i, {ME});
        uint32_t t = i * 10000;
        f.noteForward(p, &in, t);
        f.noteSent(&out, t, 1000);
        f.noteQueued(f.nextDue(p, t + 1000, true), t + 1000);
        f.noteSent(&out, t + 1000, 1000);
        CHECK(f.nextDue(p, t + 2000, true) == nullptr);
    }
    CHECK(f.stats().watched == (uint32_t)FloodRetry::SLOTS + 3);
    uint32_t t = 200000;
    int sent = 0;
    for (int k = 0; k < 4; k++, t += 20000) {
        Packet exit = flood(100 + k, {X});
        f.noteHeard(p, &exit, ME, t);
        while (const Packet* d = f.nextDue(p, t + 5000, true)) {
            Packet o = *d;
            f.noteQueued(d, t + 5000);
            f.noteSent(&o, t + 5000, 1000);
            sent++;
        }
        CHECK(f.nextDue(p, t + 10000, true) == nullptr);
    }
    CHECK(sent == 2 * FloodRetry::SLOTS);
}

TEST(hold_auto, "UNIT-RETRY-023", "Hold with auto and 5 resends stays within its tables") {
    NodePrefs p = prefs(5, "auto", "");
    p.flood_retry_hold = 30;
    FloodRetry f;
    bringFar(f, p);
    uint32_t t = 0;
    for (int i = 0; i < 250; i++) {
        run(f, p, i, t, i % 3 ? -1 : i % 7, false);
        Packet exit = flood(i, {FAR[i % 6], X}, PAYLOAD_TYPE_ADVERT);
        f.noteHeard(p, &exit, ME, t);
        t += 5000;
    }
    CHECK(f.stats().held > 0);
}

/* ---------------------------------------------------------------- direct */

static Packet routed(uint8_t id, std::initializer_list<const uint8_t*> left, uint8_t type = PAYLOAD_TYPE_TXT_MSG) {
    Packet p = flood(id, left, type);
    p.header = ROUTE_TYPE_DIRECT | (type << PH_TYPE_SHIFT);
    return p;
}

TEST(direct_basic, "UNIT-RETRY-024", "Direct: sent again until the next repeater is heard, count times at most") {
    DirectRetry d;
    Packet p = routed(1, {X, L1}), echo = routed(1, {L1}), before = routed(1, {ME, X, L1}), same = routed(1, {X, L1});
    d.noteSent(&p, 2, 0, 1000);
    CHECK(d.nextDue(999, true) == nullptr && d.msUntilNext(999) == 1);
    CHECK(!d.noteHeard(&before) && !d.noteHeard(&same));   /* the one before us, once more */
    const Packet* q = d.nextDue(1000, true);
    CHECK(q && q->path_len == p.path_len);
    d.noteQueued(q, 1000);
    CHECK(d.noteHeard(&echo));                             /* the queued one is to be dropped */
    CHECK(d.msUntilNext(1000) == MAINTENANCE_IDLE && d.stats().heard == 1);

    DirectRetry e;
    e.noteSent(&p, 2, 0, 1000);
    uint32_t t = 1000;
    int n = 0;
    while (const Packet* r = e.nextDue(t, true)) { e.noteQueued(r, t); e.noteSent(&p, 2, t, 1000); t += 1000; n++; }
    CHECK(n == 2 && e.stats().unanswered == 1 && e.stats().resent == 2);
}

TEST(direct_limits, "UNIT-RETRY-025", "Direct: off, last hop, floods, traces, no budget, stuck in the queue") {
    DirectRetry d;
    Packet p = routed(1, {X}), last = routed(2, {}), trace = routed(3, {X}, PAYLOAD_TYPE_TRACE),
           raw = routed(4, {X}, PAYLOAD_TYPE_RAW_CUSTOM), fl = flood(5, {ME});
    d.noteSent(&p, 0, 0, 1000);
    for (Packet* q : {&last, &trace, &raw, &fl}) d.noteSent(q, 2, 0, 1000);
    CHECK(d.stats().watched == 0);
    d.noteSent(&p, 2, 0, 1000);
    CHECK(d.nextDue(1000, false) == nullptr && d.msUntilNext(1000) == MAINTENANCE_IDLE);
    d.noteSent(&p, 2, 0, 1000);
    d.noteQueued(d.nextDue(1000, true), 1000);
    CHECK(d.nextStale(1000 + DirectRetry::STALE_MS - 1) == nullptr);
    CHECK(d.nextStale(1000 + DirectRetry::STALE_MS) != nullptr);
    CHECK(d.nextStale(1000 + DirectRetry::STALE_MS) == nullptr);
    for (int i = 0; i < 9; i++) { Packet q = routed(20 + i, {X}); d.noteSent(&q, 1, 0, 1000); }   /* full: not watched */
}
