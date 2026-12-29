/* Simulated MeshCore mesh for flood.retry: every repeater runs the firmware's own FloodRetry and ExitFinder.
 *
 * Model: SF8/62.5 kHz airtimes; each link has a mean SNR margin and fades over hours, over minutes and a
 * little per packet (a resend seconds later meets much the same link). A
 * packet is lost to another one within 6 dB that overlaps it at the receiver, or while the receiver sends;
 * senders hold off for what they hear. Repeaters forward each flood once, after a random delay, and have 160
 * packets of memory. Every repeater keeps a 10 % duty cycle. Messages start at a client next to a random repeater. */
#include <DirectRetry.h>
#include <FloodRetry.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <queue>
#include <random>
#include <set>
#include <string>
#include <vector>
using namespace mesh;
typedef std::mt19937 Rng;

enum Policy { OFF, ANY, LIST, AUTO, PERFECT };
static const char* POLICY[] = {"off", "any echo", "manual list", "auto", "perfect"};

struct Topo {
    std::string name;
    int n = 0;
    std::vector<int> side;              // 0 = island, 1 = outside
    std::vector<std::vector<float>> m;  // margin [tx][rx] in dB; -99 = never
    std::vector<int> retry;             // repeaters with the feature on
    std::vector<std::set<int>> targets; // for the manual list
    void size(int k) { n = k; side.assign(k, 0); m.assign(k, std::vector<float>(k, -99)); targets.resize(k); }
    void link(int a, int b, float ab, float ba) { m[a][b] = ab; m[b][a] = ba; }
};

struct Result {
    double out_ok = 0, out_all = 0, in_ok = 0, in_all = 0, cover = 0, cover_n = 0, air = 0, resent = 0, tx = 0;
};

static double airtime(int bytes) {      // SF8, 62.5 kHz, CR 4/8, 16-symbol preamble, ms
    double ts = 4.096;
    double sym = 8 + std::max(std::ceil((8.0 * bytes - 32 + 28 + 16) / 32) * 8, 0.0);
    return (16 + 4.25 + sym) * ts;
}

static std::map<std::string, std::map<std::string, int>> labels;
static int shown;
static double dmc[2][3];

struct Sim {
    const Topo& t; Policy pol; Rng rng, fades, traffic; double slow_sd;   // own streams: every policy meets the same links and messages
    double now = 0, hours, warm;
    struct Ev { double at; long seq; std::function<void()> f; bool operator<(const Ev& o) const { return at != o.at ? at > o.at : seq > o.seq; } };
    std::priority_queue<Ev> q; long seq = 0;
    struct Tx { int from; double s, e; Packet p; int msg; };
    struct Out { double due; Packet p; int msg; bool resend; };
    struct Node {
        uint8_t key[4]; NodePrefs prefs; FloodRetry fr; DirectRetry dr; int dm = 0; std::set<int> dseen; bool on = false;
        std::deque<int> seen; std::vector<Out> out; double busy = 0, budget = 360000, filled = 0;
    };
    std::vector<Node> nd; std::deque<Tx> air;
    std::vector<std::vector<float>> slow, mid;
    struct Msg { int side; double at; std::vector<char> got; };
    std::vector<Msg> msgs; Result r;
    /* DM=n (environment): instead of floods, routed messages between the island and outside along the best route, n
     * resends at every island repeater (DMBOTH: at every one), and their ACKs back. */
    struct Dm { std::vector<int> route; double at; bool there = false, acked = false; };
    std::vector<Dm> dms;

    Sim(const Topo& tp, Policy p, unsigned seed, double h, double w, double sd) : t(tp), pol(p), rng(seed), fades(seed + 500), traffic(seed + 900), slow_sd(sd), hours(h), warm(w) {
        nd.resize(t.n);
        for (int i = 0; i < t.n; i++) {
            memset((void*)&nd[i].prefs, 0, sizeof(NodePrefs));
            nd[i].key[0] = (uint8_t)(i * 7 + 1); nd[i].key[1] = (uint8_t)(i * 13 + 5); nd[i].key[2] = (uint8_t)i; nd[i].key[3] = 0;
        }
        for (int i : t.retry) {
            if (pol == OFF) break;
            NodePrefs& f = nd[i].prefs; nd[i].on = true;
            f.flood_retry_count = getenv("COUNT") ? atoi(getenv("COUNT")) : 3; f.flood_retry_path = 63;
            if (pol == PERFECT) nd[i].on = false;
            f.flood_retry_hold = getenv("HOLD") ? atoi(getenv("HOLD")) : 0;
            if (pol == AUTO) strcpy(f.flood_retry_prefixes, "auto");
            if (pol == LIST) {
                int k = 0; char* d = f.flood_retry_prefixes;
                for (int x : t.targets[i]) if (k < 8) d += sprintf(d, k++ ? ",%02X%02X%02X" : "%02X%02X%02X", nd[x].key[0], nd[x].key[1], nd[x].key[2]);
                if (!k) nd[i].on = false;
            }
        }
        slow.assign(t.n, std::vector<float>(t.n, 0));
        mid = slow;
        fade(slow, slow_sd, 20 * 60000); fade(mid, 3, 60000);
    }
    double u() { return std::uniform_real_distribution<double>(0, 1)(rng); }
    double tu() { return std::uniform_real_distribution<double>(0, 1)(traffic); }
    double g(double sd) { return std::normal_distribution<double>(0, sd)(rng); }
    void at(double when, std::function<void()> f) { q.push({when, seq++, std::move(f)}); }
    void fade(std::vector<std::vector<float>>& f, double sd, double every) {
        std::normal_distribution<double> N(0, sd * 0.6);
        for (int a = 0; a < t.n; a++) for (int b = a + 1; b < t.n; b++) f[a][b] = f[b][a] = f[a][b] * 0.8f + (float)N(fades);
        at(now + every, [this, &f, sd, every] { fade(f, sd, every); });
    }
    double level(int a, int b) { return t.m[a][b] <= -90 ? -99 : t.m[a][b] + slow[a][b] + mid[a][b]; }

    std::vector<int> route(int from, int to) {
        std::vector<double> c(t.n, 1e9); std::vector<int> prev(t.n, -1), done(t.n); c[from] = 0;
        for (int k = 0; k < t.n; k++) {
            int b = -1;
            for (int j = 0; j < t.n; j++) if (!done[j] && (b < 0 || c[j] < c[b])) b = j;
            done[b] = 1;
            for (int j = 0; j < t.n; j++) {
                double w = std::min(t.m[b][j], t.m[j][b]), cost = w < -8 ? 1e6 : w < 3 ? 6 - w : 1;
                if (c[b] + cost < c[j]) { c[j] = c[b] + cost; prev[j] = b; }
            }
        }
        std::vector<int> p; for (int x = to; x >= 0; x = prev[x]) p.insert(p.begin(), x);
        return p;
    }
    Packet routed(int id, bool ack, const std::vector<int>& hops) {
        Packet p; memset((void*)&p, 0, sizeof p);
        p.header = ROUTE_TYPE_DIRECT | ((ack ? PAYLOAD_TYPE_ACK : PAYLOAD_TYPE_TXT_MSG) << PH_TYPE_SHIFT);
        p.payload_len = ack ? 4 : 60; memcpy(p.payload, &id, 4);
        p.setPathHashSizeAndCount(2, (int)hops.size());
        for (size_t k = 0; k < hops.size(); k++) memcpy(&p.path[2 * k], nd[hops[k]].key, 2);
        return p;
    }
    void dm(double rate) {
        std::vector<int> isl, ext;
        for (int k = 0; k < t.n; k++) (t.side[k] ? ext : isl).push_back(k);
        int a = isl[(size_t)(tu() * isl.size())], b = ext[(size_t)(tu() * ext.size())];
        if (tu() < 0.5) std::swap(a, b);
        int id = (int)dms.size();
        dms.push_back({route(a, b), now});
        direct(a, routed(id, false, dms[id].route), id);
        at(now - std::log(1 - tu()) * 3600000 / rate, [this, rate] { dm(rate); });
    }
    void direct(int i, const Packet& p, int id) {
        Node& n = nd[i];
        bool ack = p.getPayloadType() == PAYLOAD_TYPE_ACK;
        if (n.dr.noteHeard(&p)) n.out.erase(std::remove_if(n.out.begin(), n.out.end(), [&](Out& o) { return o.resend && DirectRetry::samePacket(&o.p, &p); }), n.out.end());
        int h = p.getPathHashCount();
        if (h == 0 || memcmp(p.path, n.key, 2) || !n.dseen.insert(id * 2 + ack).second) return;
        Packet f = p; f.setPathHashCount(h - 1); memmove(f.path, &p.path[2], 2 * (h - 1));
        queue(i, f, id, u() * 0.9 * airtime(f.getRawLength()), false);   // the last one: to the client
        if (h > 1) return;
        if (ack) { dms[id].acked = true; return; }
        dms[id].there = true;                      // the recipient, next to this repeater, answers
        std::vector<int> back(dms[id].route.rbegin(), dms[id].route.rend());
        at(now + 800, [this, i, back, id] { direct(i, routed(id, true, back), id); });
    }
    void pollDirect(int i) {
        Node& n = nd[i];
        while (const Packet* p = n.dr.nextDue((uint32_t)now, true)) {
            int id; memcpy(&id, p->payload, 4);
            queue(i, *p, id, 1, true);
            n.dr.noteQueued(p, (uint32_t)now);
        }
        uint32_t w = n.dr.msUntilNext((uint32_t)now);
        if (w < 0x7FFFFFFF) at(now + w + 1, [this, i] { pollDirect(i); });
    }

    void queue(int i, const Packet& p, int msg, double delay, bool resend) {
        nd[i].out.push_back({now + delay, p, msg, resend});
        at(now + delay, [this, i] { kick(i); });
    }
    void kick(int i) {
        Node& n = nd[i];
        int k = -1;
        for (int j = 0; j < (int)n.out.size(); j++) if (n.out[j].due <= now && (k < 0 || std::make_pair(n.out[j].resend, n.out[j].due) < std::make_pair(n.out[k].resend, n.out[k].due))) k = j;
        if (k < 0) return;
        double hold = n.busy;                      // own transmission
        for (auto& x : air) if (x.e > now && x.from != i && now - x.s > 10 && level(x.from, i) > -2) hold = std::max(hold, x.e);
        if (hold > now) { at(hold + 1 + 12 * (int)(u() * 16), [this, i] { kick(i); }); return; }
        n.budget = std::min(360000.0, n.budget + (now - n.filled) / 10); n.filled = now;
        double need = airtime(255) / 2;
        if (n.budget < need) { at(now + (need - n.budget) * 10 + 1, [this, i] { kick(i); }); return; }
        Out o = n.out[k]; n.out.erase(n.out.begin() + k);
        double d = airtime(o.p.getRawLength());
        n.busy = now + d; n.budget -= d;
        air.push_back({i, now, now + d, o.p, o.msg});
        if (now > warm) { r.air += d; r.tx++; if (o.resend) r.resent++; }
        double s = now;
        at(now + d, [this, i, s, d] { done(i, s, d); });
        if (!n.out.empty()) at(now + d + 1, [this, i] { kick(i); });
    }
    void done(int i, double s, double d) {
        Tx x;
        for (auto& a : air) if (a.from == i && a.s == s) x = a;
        if (nd[i].dm) { nd[i].dr.noteSent(&x.p, nd[i].dm, (uint32_t)now, (uint32_t)(500 + 3 * d + u() * d)); pollDirect(i); }
        if (nd[i].on) { nd[i].fr.noteSent(&x.p, (uint32_t)now, (uint32_t)(1000 + 8 * d + u() * 2 * d)); poll(i); }
        for (int b = 0; b < t.n; b++) {
            if (b == i) continue;
            double lv = level(i, b) + g(1);
            if (lv < 0) continue;
            bool lost = false;
            for (auto& a : air) {
                if (a.e <= s || a.s >= now || (a.from == i && a.s == s)) continue;
                if (a.from == b || level(a.from, b) + g(1) > lv - 6) lost = true;
            }
            if (!lost) recv(b, x.p, x.msg);
        }
        while (!air.empty() && air.front().e < now - 5000) air.pop_front();
    }
    void poll(int i) {
        Node& n = nd[i];
        double budget = std::min(360000.0, n.budget + (now - n.filled) / 10);
        while (const Packet* p = n.fr.nextDue(n.prefs, (uint32_t)now, budget > 180000)) {
            int msg; memcpy(&msg, p->payload, 4);
            queue(i, *p, msg, 1, true);
            n.fr.noteQueued(p, (uint32_t)now);
        }
        uint32_t w = n.fr.msUntilNext((uint32_t)now);
        if (w < 0x7FFFFFFF) at(now + w + 1, [this, i] { poll(i); });
    }
    void recv(int i, const Packet& p, int msg) {
        if (p.isRouteDirect()) { direct(i, p, msg); return; }
        Node& n = nd[i];
        if (n.on && n.fr.noteHeard(n.prefs, &p, n.key, (uint32_t)now))
            n.out.erase(std::remove_if(n.out.begin(), n.out.end(), [&](Out& o) { return o.resend && o.msg == msg; }), n.out.end());
        if (std::find(n.seen.begin(), n.seen.end(), msg) != n.seen.end()) return;
        n.seen.push_back(msg); if (n.seen.size() > 160) n.seen.pop_front();
        msgs[msg].got[i] = 1;
        if (n.on) n.fr.noteForward(n.prefs, &p, (uint32_t)now);
        Packet f = p; int h = f.getPathHashCount();
        if ((h + 1) * 2 > MAX_PATH_SIZE) return;
        memcpy(&f.path[h * 2], n.key, 2); f.setPathHashCount(h + 1);
        queue(i, f, msg, u() * 2.5 * airtime(f.getRawLength()), false);
        if (pol == PERFECT && !t.targets[i].empty() && !t.side[i]) at(now + 15000, [=, this] { perfect(i, f, msg, now + (getenv("HOLD") ? atoi(getenv("HOLD")) : 0) * 60000. + 30000); });
    }
    /* Knows every link and who has what: sends as soon as a link to an exit is open, until one has it. */
    void perfect(int i, const Packet& f, int msg, double until) {
        bool open = false;
        for (int x : t.targets[i]) { if (msgs[msg].got[x]) return; if (level(i, x) > 1.5) open = true; }
        if (now > until) return;
        if (open) queue(i, f, msg, 1, true);
        at(now + (open ? 20000 : 5000), [=, this] { perfect(i, f, msg, until); });
    }
    void message(double rate) {
        int i = (int)(tu() * t.n), id = (int)msgs.size();
        // Half of the messages start in the island, whatever its size.
        std::vector<int> isl, ext;
        for (int k = 0; k < t.n; k++) (t.side[k] ? ext : isl).push_back(k);
        if (!isl.empty() && !ext.empty()) { auto& v = tu() < 0.5 ? isl : ext; i = v[(size_t)(tu() * v.size())]; }
        msgs.push_back({t.side[i], now, std::vector<char>(t.n, 0)});
        Packet p; memset((void*)&p, 0, sizeof p);
        p.header = ROUTE_TYPE_FLOOD | (PAYLOAD_TYPE_GRP_TXT << PH_TYPE_SHIFT);
        p.setPathHashSizeAndCount(2, 0); p.payload_len = 36 + (int)(tu() * 60); memcpy(p.payload, &id, 4);
        recv(i, p, id);
        at(now - std::log(1 - tu()) * 3600000 / rate, [this, rate] { message(rate); });
    }
    Result run(double rate) {
        if (const char* e = getenv("DM")) {
            for (int i = 0; i < t.n; i++) if (!t.side[i] || getenv("DMBOTH")) nd[i].dm = atoi(e);
            at(1000, [this, rate] { dm(rate); });
        }
        at(1000, [this, rate] { message(rate); });
        double end = hours * 3600000;
        while (!q.empty() && q.top().at < end) {
            Ev e = q.top(); q.pop(); now = e.at; e.f();
        }
        if (pol == AUTO && getenv("NODES")) {      // the labels against the truth
            for (int i : t.retry) for (int k = 0; k < ExitFinder::NEIGHBOURS; k++) {
                ExitFinder::View v; const char* kind = nd[i].fr.exitFinder().describe(k, v);
                if (!kind) continue;
                int who = -1;
                for (int j = 0; j < t.n; j++) if ((nd[j].key[0] << 8 | nd[j].key[1]) == v.key) who = j;
                labels[t.side[who] == t.side[i] ? "inside" : t.m[i][who] < -8 ? "outside, cannot hear us" : t.m[i][who] > 5 ? "outside, good link" : "outside, weak link"][kind]++;
            }
            for (int i : t.retry) if (!t.targets[i].empty() && nd[i].on && !shown++) {
                char b[160];
                for (int from = 0;;) { from = nd[i].fr.exitFinder().formatNodes(from, b, 125); printf("    > %s\n", b); if (!from) break; }
                for (int x : t.targets[i]) if (nd[i].fr.exitFinder().formatNode(nd[x].key[0] << 8 | nd[x].key[1], b, 150)) printf("    > %s\n", b);
            }
        }
        for (auto& m : msgs) {
            if (m.at < warm || m.at > end - 120000) continue;
            int oth = 0, got = 0, all = 0;
            for (int k = 0; k < t.n; k++) { all += m.got[k]; if (t.side[k] != m.side) { oth++; got += m.got[k]; } }
            r.cover += (double)all / t.n; r.cover_n++;
            if (oth) { (m.side ? r.in_all : r.out_all)++; if (got * 2 >= oth) (m.side ? r.in_ok : r.out_ok)++; }
        }
        for (auto& d : dms) if (d.at > warm && d.at < end - 60000) {
            int s = t.side[d.route[0]];
            dmc[s][0]++; dmc[s][1] += d.there; dmc[s][2] += d.acked;
        }
        return r;
    }
};

/* k repeaters placed at random in a square; margin falls 35 dB per decade, with shadowing. */
static void cluster(Topo& t, Rng& rng, int from, int to, double box) {
    std::uniform_real_distribution<double> U(0, 1); std::normal_distribution<double> N(0, 4);
    for (int tries = 0;; tries++) {
        std::vector<double> x(t.n), y(t.n);
        for (int i = from; i < to; i++) { x[i] = U(rng) * box; y[i] = U(rng) * box; }
        for (int i = from; i < to; i++) for (int j = i + 1; j < to; j++) {
            double d = std::max(0.05, std::hypot(x[i] - x[j], y[i] - y[j]));
            double m = -35 * std::log10(d) + N(rng); if (m < -12) m = -99;
            double skew = m <= -90 ? 0 : N(rng) / 4;
            t.link(i, j, (float)(m + skew), (float)(m - skew));
        }
        std::vector<int> seen(t.n), st{from}; seen[from] = 1; int c = 0;   // connected over good links
        while (!st.empty()) { int a = st.back(); st.pop_back(); c++; for (int b = from; b < to; b++) if (!seen[b] && t.m[a][b] > 5 && t.m[b][a] > 5) { seen[b] = 1; st.push_back(b); } }
        if (c == to - from || tries > 5000) return;
    }
}
static Topo make(const std::string& kind, unsigned seed) {
    Rng rng(seed); Topo t; t.name = kind;
    auto R = [&](double a, double b) { return (float)std::uniform_real_distribution<double>(a, b)(rng); };
    auto island = [&](int in, int out) {
        t.size(in + out);
        for (int i = in; i < in + out; i++) t.side[i] = 1;
        cluster(t, rng, 0, in, 1.1); cluster(t, rng, in, in + out, 2.2);
    };
    auto weak = [&](int a, int b, float ab, float ba) { t.link(a, b, ab, ba); t.targets[a].insert(b); };
    if (kind == "one weak exit") { island(6, 16); weak(0, 6, R(-4, 0), R(-4, 0)); }
    else if (kind == "very weak exit") { island(6, 16); weak(0, 6, R(-7, -5), R(-7, -5)); }
    else if (kind == "exit reaches 3 outside") { island(6, 16); for (int k = 6; k < 9; k++) weak(0, k, R(-5, -1), R(-5, -1)); }
    else if (kind == "two exit repeaters") { island(8, 16); weak(0, 8, R(-4, -1), R(-4, -1)); weak(1, 9, R(-4, -1), R(-4, -1)); }
    else if (kind == "deaf outside (hears us badly)") { island(6, 16); weak(0, 6, -12, R(2, 5)); }
    else if (kind == "alone (no local repeaters)") { island(1, 16); weak(0, 1, R(-4, 0), R(-4, 0)); }
    else if (kind == "strong bridge, no island") { island(6, 16); t.link(0, 6, 12, 12); }
    else if (kind == "one dense mesh") { t.size(24); cluster(t, rng, 0, 24, 1.8); }
    else if (kind == "one sparse mesh") { t.size(24); cluster(t, rng, 0, 24, 3.2); }
    else if (kind == "dense mesh, one bad leaf") { t.size(21); cluster(t, rng, 0, 20, 1.7); t.link(0, 20, -2, -2); }
    for (int i = 0; i < t.n; i++) if (!t.side[i]) t.retry.push_back(i);
    return t;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    int seeds = argc > 1 ? atoi(argv[1]) : 6;
    double rate = argc > 2 ? atof(argv[2]) : 40, hours = argc > 3 ? atof(argv[3]) : 72, warm = hours / 3;
    const char* only = argc > 4 ? argv[4] : "";
    bool both = argc > 5;   // the outside ends of the links have it too
    printf("%d meshes each, %g messages/h, %g h (first %g h not counted), 3 resends, on in every island repeater\n", seeds, rate, hours, warm);
    const char* kinds[] = {"one weak exit", "very weak exit", "exit reaches 3 outside", "two exit repeaters", "alone (no local repeaters)",
                           "deaf outside (hears us badly)", "strong bridge, no island", "one dense mesh", "one sparse mesh", "dense mesh, one bad leaf"};
    for (const char* k : kinds) {
        if (*only && !strstr(k, only)) continue;
        printf("\n%s\n", k);
        double base = 0;
        labels.clear(); shown = 0;
        for (int p = OFF; p <= PERFECT; p++) {
            Result s; bool any = false;
            for (int i = 0; i < seeds; i++) {
                Topo t = make(k, 1000 + i);
                for (auto& x : t.targets) any |= !x.empty();
                if (both) for (int a = 0; a < t.n; a++) for (int x : std::set<int>(t.targets[a])) if (t.side[a] < t.side[x]) { t.targets[x].insert(a); t.retry.push_back(x); }
                Sim sim(t, (Policy)p, 77 + i, hours, warm * 3600000, 3);
                Result r = sim.run(rate);
                s.out_ok += r.out_ok; s.out_all += r.out_all; s.in_ok += r.in_ok; s.in_all += r.in_all;
                s.cover += r.cover; s.cover_n += r.cover_n; s.air += r.air; s.resent += r.resent; s.tx += r.tx;
            }
            if ((p == LIST || p == PERFECT) && !any) continue;
            if (p == OFF) base = s.air;
            printf("  %-12s", POLICY[p]);
            if (s.out_all) printf(" out %5.1f%%  in %5.1f%% ", 100 * s.out_ok / s.out_all, 100 * s.in_ok / s.in_all);
            printf(" reach %5.1f%%  airtime %+5.1f%%  resends/msg %.2f", 100 * s.cover / s.cover_n, 100 * (s.air / base - 1), s.resent / s.cover_n);
            printf("\n");
            for (int s = 0; s < 2; s++) if (dmc[s][0]) printf("      DM %s: arrived %.1f%%, ACK back %.1f%% (%.0f)\n", s ? "in " : "out", 100 * dmc[s][1] / dmc[s][0], 100 * dmc[s][2] / dmc[s][0], dmc[s][0]);
            memset(dmc, 0, sizeof dmc);
        }
        for (auto& l : labels) {
            printf("    %-24s", l.first.c_str());
            for (auto& k : l.second) printf(" %s %d", k.first.c_str(), k.second);
            printf("\n");
        }
    }
}
