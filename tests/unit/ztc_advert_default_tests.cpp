// The repeater's own defaults: initNodePrefs() is static inline, so this file alone sees the role.
#define CONFIG_ZEPHCORE_ROLE_REPEATER 1
#include "test.h"
#include "PrefsJson.h"
#include <AdvertJitter.h>
#include <CliDefault.h>

#include <algorithm>
#include <cstring>
#include <string>

namespace {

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

// Returns one fixed 32-bit word.
class FixedRng : public mesh::RNG {
public:
    uint32_t word = 0;
    void random(uint8_t* dest, size_t sz) override { memcpy(dest, &word, std::min(sz, sizeof(word))); }
};

NodePrefs repeaterDefaults() { NodePrefs p; initNodePrefs(&p); return p; }

}  // namespace

TEST(advert_defaults_repeater, "ZTC-ADVERT-001", "A new repeater adverts zero-hop every 180 min and floods every 24 h") {
    const NodePrefs p = repeaterDefaults();
    CHECK(p.advert_interval * 2 == 180);
    CHECK(p.flood_advert_interval == 24);
}

TEST(advert_defaults_upgrade, "ZTC-ADVERT-002", "An installed repeater keeps its stored intervals, off included; only absent keys take the new defaults") {
    // What every firmware before this one wrote, whether or not the operator chose it.
    MemStream stored("{name:\"R\",adv_int:0,f_adv_int:47,lat:0,lon:0,radio:{freq:869.6180,bw:62.5000,sf:8,cr:5,tx:20}}");
    NodePrefs p = repeaterDefaults();
    CHECK(serverPrefsFromJson(p, stored));
    CHECK(p.advert_interval == 0 && p.flood_advert_interval == 47);

    MemStream hidden("{name:\"R\",adv_int:0,f_adv_int:0,radio:{freq:869.6180,bw:62.5000,sf:8,cr:5,tx:20}}");
    NodePrefs h = repeaterDefaults();
    CHECK(serverPrefsFromJson(h, hidden));
    CHECK(h.advert_interval == 0 && h.flood_advert_interval == 0);

    MemStream absent("{name:\"R\",radio:{freq:869.6180,bw:62.5000,sf:8,cr:5,tx:20}}");
    NodePrefs a = repeaterDefaults();
    CHECK(serverPrefsFromJson(a, absent));
    CHECK(a.advert_interval == 90 && a.flood_advert_interval == 24);
}

TEST(advert_defaults_written, "ZTC-ADVERT-003", "prefs.json always holds both intervals, default or not") {
    const NodePrefs p = repeaterDefaults();
    MemStream s;
    CHECK(serverPrefsToJson(p, s));
    CHECK(s.data.find(",adv_int:90,") != std::string::npos);
    CHECK(s.data.find(",f_adv_int:24,") != std::string::npos);
}

TEST(advert_jitter, "ZTC-ADVERT-004", "The next advert falls within 10 % of the interval, both ends reachable") {
    FixedRng rng;
    const uint32_t three_hours = 180u * 60000u, a_week = 168u * 3600000u;
    const uint32_t three_hours_min = 162u * 60000u, three_hours_max = 198u * 60000u;

    rng.word = 0;
    CHECK(ztc::advertDelayMs(three_hours, rng) == three_hours_min);
    rng.word = three_hours_max - three_hours_min;
    CHECK(ztc::advertDelayMs(three_hours, rng) == three_hours_max);
    rng.word = three_hours_max - three_hours_min + 1;  // one past the range wraps to its start
    CHECK(ztc::advertDelayMs(three_hours, rng) == three_hours_min);

    // The longest interval still fits futureMillis(int).
    rng.word = 2u * (a_week / 10u);
    CHECK(ztc::advertDelayMs(a_week, rng) == 665280000u);
}

TEST(cli_factory_fields, "ZTC-CLI-001", "Individual CLI resets use the same signed, numeric and role defaults as boot")
{
	const NodePrefs p = repeaterDefaults();
	CHECK(cliDefault(&NodePrefs::tx_power_dbm) == p.tx_power_dbm);
	CHECK(cliDefault(&NodePrefs::freq) == p.freq);
	CHECK(cliDefault(&NodePrefs::node_lat) == p.node_lat);
	CHECK(cliDefault(&NodePrefs::advert_interval) == p.advert_interval);
	CHECK(cliDefault(&NodePrefs::flood_advert_interval) == p.flood_advert_interval);
}
