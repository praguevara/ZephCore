#include "test.h"
#include "PrefsJson.h"
#include "prefs_layout.h"

#include <cstring>
#include <string>
#include <vector>

using namespace prefs_layout;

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

}  // namespace

TEST(pjson_server_mt, "ZTC-PJSON-001", "The repeater's Meshtastic settings survive prefs.json; a file without mt{} keeps the defaults") {
    NodePrefs p = defaults();
    p.mt.enable = 0;
    p.mt.role = mt::ROLE_ROUTER;
    p.mt.hops = 5;
    p.mt.relay = mt::RELAY_ESSENTIAL;
    p.mt.relay_opaque = 0;
    p.mt.zerohop = mt::ZEROHOP_AUTO;
    p.mt.zerohop_nodes[1] = 0xA1B2C3D4u;
    p.mt.nodeinfo_s = 3600;
    p.mt.telemetry_s = 900;
    strcpy(p.mt.channel, "Mesh");
    p.mt.psk_len = 16;
    for (int i = 0; i < 16; i++) p.mt.psk[i] = (uint8_t)(0x30 + i);
    p.mt.defaults_rev = 2;
    MemStream s;
    CHECK(serverPrefsToJson(p, s));
    NodePrefs q = defaults();
    CHECK(serverPrefsFromJson(q, s));
    CHECK(q.mt.enable == 0 && q.mt.role == mt::ROLE_ROUTER && q.mt.hops == 5);
    CHECK(q.mt.relay == mt::RELAY_ESSENTIAL && q.mt.relay_opaque == 0);
    CHECK(q.mt.zerohop == mt::ZEROHOP_AUTO && q.mt.zerohop_nodes[0] == 0 && q.mt.zerohop_nodes[1] == 0xA1B2C3D4u);
    CHECK(q.mt.nodeinfo_s == 3600 && q.mt.telemetry_s == 900);
    CHECK(std::string(q.mt.channel) == "Mesh" && q.mt.psk_len == 16 && q.mt.psk[15] == 0x3F);
    CHECK(q.mt.defaults_rev == 2);

    MemStream old("{name:\"R\",lat:0,lon:0,radio:{freq:869.6180,bw:62.5000,sf:8,cr:5,tx:20}}");
    NodePrefs d = defaults();
    CHECK(serverPrefsFromJson(d, old));
    CHECK(d.mt.enable == 1 && d.mt.role == mt::ROLE_CLIENT_BASE && d.mt.relay == mt::RELAY_ESSENTIAL);
    CHECK(d.mt.zerohop == mt::ZEROHOP_OFF && d.mt.defaults_rev == 0);
    CHECK(std::string(d.mt.channel) == "SFNarrow" && d.mt.psk_len == 1 && d.mt.psk[0] == 1);
}

TEST(pjson_ping, "ZTC-PJSON-002", "The ping bot's settings survive prefs.json in both roles; an invalid command comes back off") {
    NodePrefs p = defaults();
    CHECK(p.ping.mc.enable == 0 && p.ping.mt.enable == 0 && p.ping.snr == 1 && p.ping.rssi == 0);
    ping::setTrigger(p.ping.mc, "/ping");
    p.ping.mc.enable = 1;
    ping::setTrigger(p.ping.mt, "!eco");
    p.ping.rssi = 1;
    p.ping.snr = 0;
    p.ping.ignore_direct = 1;
    p.ping.ignore_remote = 1;
    MemStream s;
    CHECK(serverPrefsToJson(p, s));
    NodePrefs q = defaults();
    CHECK(serverPrefsFromJson(q, s));
    CHECK(q.ping.mc.enable == 1 && std::string(q.ping.mc.trigger) == "/ping");
    CHECK(q.ping.mt.enable == 0 && std::string(q.ping.mt.trigger) == "!eco");
    CHECK(q.ping.rssi == 1 && q.ping.snr == 0 && q.ping.ignore_direct == 1 && q.ping.ignore_remote == 1);

    MemStream c;
    CHECK(companionPrefsToJson(p, c));
    NodePrefs r = defaults();
    CHECK(companionPrefsFromJson(r, c));
    CHECK(r.ping.mc.enable == 1 && std::string(r.ping.mt.trigger) == "!eco" && r.ping.snr == 0);

    MemStream bad("{zc:{ping_mc_en:1,ping_mc_trig:\"two words\",ping_snr:7}}");
    NodePrefs b = defaults();
    CHECK(serverPrefsFromJson(b, bad));
    sanitizeNodePrefs(&b);
    CHECK(b.ping.mc.enable == 0 && std::string(b.ping.mc.trigger) == "" && b.ping.snr == 1);
}

TEST(pjson_mt_channels, "ZTC-PJSON-003", "A companion's Meshtastic channels survive prefs.json; a file without them has none") {
    NodePrefs p = defaults();
    CHECK(mt::addChannel(p.mt, "SFNarrow", (const uint8_t*)"\x01", 1) == mt::ADD_OK);
    uint8_t key[16];
    for (int i = 0; i < 16; i++) key[i] = (uint8_t)(0x40 + i);
    CHECK(mt::addChannel(p.mt, "Mine", key, 16) == mt::ADD_OK);
    MemStream s;
    CHECK(companionPrefsToJson(p, s));
    NodePrefs q = defaults();
    CHECK(companionPrefsFromJson(q, s));
    CHECK(std::string(q.mt.channels[0].name) == "SFNarrow" && q.mt.channels[0].psk_len == 1 && q.mt.channels[0].psk[0] == 1);
    CHECK(std::string(q.mt.channels[1].name) == "Mine" && q.mt.channels[1].psk_len == 16 && q.mt.channels[1].psk[15] == 0x4F);
    CHECK(q.mt.channels[2].name[0] == '\0');
    CHECK(s.data.find("c0:") != std::string::npos && s.data.find("c1:") != std::string::npos);
    CHECK(s.data.find("c2:") == std::string::npos && s.data.find("c7:") == std::string::npos);   // the empty slots are not written

    MemStream old("{name:\"C\",lat:0,lon:0,mt:{en:1}}");
    NodePrefs d = defaults();
    CHECK(companionPrefsFromJson(d, old));
    CHECK(d.mt.channels[0].name[0] == '\0');
}

TEST(pjson_mt_aes256, "ZTC-PJSON-010", "AES-256 keys survive prefs.json and 16 byte keys keep the form older firmware wrote") {
    uint8_t key[32];
    for (int i = 0; i < 32; i++) key[i] = (uint8_t)(0x40 + i);
    NodePrefs p = defaults();
    CHECK(mt::addChannel(p.mt, "Half", key, 16) == mt::ADD_OK);
    MemStream narrow;
    CHECK(companionPrefsToJson(p, narrow));
    CHECK(narrow.data.find("psk2:") == std::string::npos && narrow.data.find("k2:") == std::string::npos);
    CHECK(narrow.data.find("k:\"404142434445464748494A4B4C4D4E4F\"") != std::string::npos);

    CHECK(mt::addChannel(p.mt, "Full", key, 32) == mt::ADD_OK);
    p.mt.psk_len = 32;
    std::memcpy(p.mt.psk, key, 32);
    MemStream server, companion;
    CHECK(serverPrefsToJson(p, server) && companionPrefsToJson(p, companion));
    NodePrefs s = defaults(), c = defaults();
    CHECK(serverPrefsFromJson(s, server) && companionPrefsFromJson(c, companion));
    CHECK(s.mt.psk_len == 32 && std::memcmp(s.mt.psk, key, 32) == 0);
    CHECK(c.mt.channels[0].psk_len == 16 && std::memcmp(c.mt.channels[0].psk, key, 16) == 0);
    CHECK(c.mt.channels[1].psk_len == 32 && std::memcmp(c.mt.channels[1].psk, key, 32) == 0);

    MemStream old("{mt:{psk_len:16,psk:\"303132333435363738393A3B3C3D3E3F\","
                  "chs:{c0:{n:\"Mine\",l:16,k:\"404142434445464748494A4B4C4D4E4F\"}}}}");
    NodePrefs d = defaults();
    CHECK(companionPrefsFromJson(d, old));
    CHECK(d.mt.psk_len == 16 && d.mt.psk[0] == 0x30 && d.mt.psk[15] == 0x3F);
    CHECK(d.mt.channels[0].psk_len == 16 && d.mt.channels[0].psk[15] == 0x4F);
}

TEST(pjson_fw, "ZTC-PJSON-004", "The MeshCore receive limits survive prefs.json; a file without them leaves no limit") {
    NodePrefs p = defaults();
    CHECK(p.fw.advert_gap_min == 0 && p.fw.hop_rate == 0);
    p.fw.advert_gap_min = 30;
    p.fw.hop_rate = 200;
    p.fw.drop = 0x41;
    p.mtfw.drop = 0x12;
    p.mtfw.advert_gap_min = 5;
    p.mtfw.hop_rate = 9;
    MemStream s;
    CHECK(serverPrefsToJson(p, s));
    NodePrefs q = defaults();
    CHECK(serverPrefsFromJson(q, s));
    CHECK(q.fw.advert_gap_min == 30 && q.fw.hop_rate == 200 && q.fw.drop == 0x41);
    CHECK(q.mtfw.drop == 0x12 && q.mtfw.advert_gap_min == 5 && q.mtfw.hop_rate == 9);

    MemStream empty;
    CHECK(serverPrefsToJson(defaults(), empty));
    NodePrefs r = defaults();
    CHECK(serverPrefsFromJson(r, empty));
    CHECK(r.fw.advert_gap_min == 0 && r.fw.hop_rate == 0 && r.mtfw.drop == 0 && r.mtfw.hop_rate == 0);
}

TEST(pjson_nan_radio, "ZTC-PJSON-005", "A radio preset of nan in prefs.json falls back to the defaults") {
    MemStream s("{name:\"Z\",radio:{freq:nan,bw:nan,sf:9,cr:6,tx:14}}");
    NodePrefs q = defaults();
    CHECK(serverPrefsFromJson(q, s));
    CHECK(q.freq == mesh::LoRaConfig::FREQ_MHZ);
    CHECK(q.bw == mesh::LoRaConfig::BANDWIDTH_KHZ);
    CHECK(q.sf == mesh::LoRaConfig::SPREADING_FACTOR);
    CHECK(q.cr == mesh::LoRaConfig::CODING_RATE);
    CHECK(q.tx_power_dbm == mesh::LoRaConfig::TX_POWER_DBM);
    CHECK(std::strcmp(q.node_name, "Z") == 0);
}

TEST(pjson_server_buzzer, "ZTC-PJSON-006", "A server's buzzer mode survives prefs.json; a file without the key keeps the default") {
    NodePrefs p = defaults();
    p.buzzer_quiet = 1;   // silent, as `set buzzer 0` stores it
    MemStream s;
    CHECK(serverPrefsToJson(p, s));
    NodePrefs q = defaults();
    CHECK(serverPrefsFromJson(q, s));
    CHECK(q.buzzer_quiet == 1);

    // 0 (audible) is a choice too, not a missing key.
    p.buzzer_quiet = 0;
    MemStream t;
    CHECK(serverPrefsToJson(p, t));
    NodePrefs r = defaults();
    r.buzzer_quiet = 1;
    CHECK(serverPrefsFromJson(r, t));
    CHECK(r.buzzer_quiet == 0);
}

TEST(pjson_server_autoshutdown, "ZTC-PJSON-007", "A repeater's auto-shutdown threshold survives prefs.json; a file without it keeps the default") {
    NodePrefs p = defaults();
    p.auto_shutdown_mv = 3400;
    MemStream s;
    CHECK(serverPrefsToJson(p, s));
    NodePrefs q = defaults();
    CHECK(serverPrefsFromJson(q, s));
    CHECK(q.auto_shutdown_mv == 3400);

    // 0 (off) is a choice too, not a missing value.
    p.auto_shutdown_mv = 0;
    MemStream off;
    CHECK(serverPrefsToJson(p, off));
    NodePrefs r = defaults();
    CHECK(serverPrefsFromJson(r, off));
    CHECK(r.auto_shutdown_mv == 0);

    // A file written before the keys existed leaves the default alone.
    MemStream old_file("{name:\"R\"}");
    NodePrefs d = defaults();
    uint16_t def_mv = d.auto_shutdown_mv;
    CHECK(serverPrefsFromJson(d, old_file));
    CHECK(d.auto_shutdown_mv == def_mv);
}

TEST(pjson_damaged, "ZTC-PJSON-008", "A server prefs.json cut at any byte, zeroed or reading as erased flash is refused and changes nothing") {
    MemStream whole;
    CHECK(serverPrefsToJson(sample(), whole));
    const std::string json = whole.data;
    const NodePrefs before = defaults();
    std::vector<std::string> damaged = {std::string(json.size(), '\0'), std::string(json.size(), '\xff')};
    for (size_t length = 1; length < json.size(); length++) damaged.push_back(json.substr(0, length));
    for (const std::string &bytes : damaged) {
        NodePrefs p = before;
        MemStream in(bytes);
        CHECK(!serverPrefsFromJson(p, in));
        CHECK(serverFile(p) == serverFile(before));
        checkServer(p, before);
    }
}

TEST(pjson_vroom, "ZTC-PJSON-009", "Virtual room prefs survive server prefs.json; a file without z_room keeps defaults") {
    NodePrefs p = defaults();
    p.vroom.enabled = 1;
    p.vroom.access = vroom::ACCESS_PRIVATE;
    strcpy(p.vroom.password, "roompass");
    MemStream s;
    CHECK(serverPrefsToJson(p, s));
    NodePrefs q = defaults();
    CHECK(serverPrefsFromJson(q, s));
    CHECK(q.vroom.enabled == 1 && q.vroom.access == vroom::ACCESS_PRIVATE);
    CHECK(std::string(q.vroom.password) == "roompass");

    MemStream legacy("{name:\"R\",lat:0,lon:0}");
    NodePrefs d = defaults();
    CHECK(serverPrefsFromJson(d, legacy));
    CHECK(d.vroom.enabled == 0 && d.vroom.access == vroom::ACCESS_OPEN && d.vroom.password[0] == '\0');
}

TEST(pjson_keep, "ZTC-PJSON-MESHFW", "A repeater's prefs.json with every text at its longest fits the copy that an update over LoRa keeps") {
    NodePrefs p = defaults();
    auto fill = [](auto &text) { std::memset(text, 'W', sizeof(text) - 1); text[sizeof(text) - 1] = 0; };
    fill(p.node_name); fill(p.password); fill(p.guest_password); fill(p.ro_password); fill(p.owner_info);
    fill(p.wifi_ssid); fill(p.wifi_pwd); fill(p.vroom.password); fill(p.ping.mc.trigger); fill(p.ping.mt.trigger);
    fill(p.mt.channel); p.mt.psk_len = mt::kAes256KeyLen;
    for (auto &c : p.mt.channels) { fill(c.name); c.psk_len = mt::kAes256KeyLen; }
    for (auto &n : p.mt.zerohop_nodes) n = 0xffffffffu;
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS
    fill(p.bbs.publication); fill(p.bbs.password); fill(p.bbs.motd);
    for (auto &l : p.bbs.sync_links) fill(l);
#endif
    MemStream s, d;
    CHECK(serverPrefsToJson(p, s) && serverPrefsToJson(defaults(), d));
    printf("prefs.json: %zu bytes by default, %zu at most\n", d.data.size(), s.data.size());
    CHECK(s.data.size() < 3424);  /* MESHFW_KEEP_PREFS_MAX */
}
