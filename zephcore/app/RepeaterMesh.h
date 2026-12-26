#pragma once

//#include <Arduino.h>
#include <mesh/Mesh.h>
// ZEPHCORE: Zephyr platform headers instead of RTClib, target.h and the
// per-platform file systems; storage goes through RepeaterDataStore.
#include <zephyr/sys/atomic.h>
#include <mesh/StaticPoolPacketManager.h>
#include <mesh/SimpleMeshTables.h>
#include <helpers/MeshTimeSync.h>
#include <helpers/NeighbourList.h>  // ZTC
#include <helpers/NodePrefs.h>
#include "RepeaterDataStore.h"
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_UPLINK)
#include "observer_creds.h"
#endif

#include <helpers/AdvertDataHelpers.h>
#include <helpers/ClientACL.h>
#include <helpers/CommonCLI.h>
#include <helpers/IdentityStore.h>
#include <helpers/StatsFormatHelper.h>
#include <helpers/TxtDataHelpers.h>
#include <helpers/RegionMap.h>
#include <helpers/RoutingPolicy.h>
#include <helpers/TransportKeyStore.h>
#include <helpers/RateLimiter.h>
#include <helpers/ReplyEchoGuard.h>
#include <helpers/FwdFilter.h>
#include <helpers/TwinGuard.h>
// ZTC: Meshtastic relay port and firewall
#if IS_ENABLED(CONFIG_ZEPHTACORE_MESHTASTIC)
#include <helpers/meshtastic/MtBridge.h>
#include "MtRelayPort.h"
#include <helpers/meshtastic/MtFirewall.h>
#endif
// ZTC: repeater-native BBS
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_BBS)
#include <mesh/Maintenance.h>
#include <helpers/bbs/BbsStore.h>
#include <helpers/bbs/BbsEngine.h>
#include <helpers/bbs/BbsAnnouncements.h>  // ZTC
#include <helpers/bbs/BbsPeers.h>  // ZTC
#include "../helpers/bbs/BbsSync.h"
#include <helpers/meshtastic/MtNodeInfo.h>  // mt::ChannelUtil
#endif
#if IS_ENABLED(CONFIG_ZEPHCORE_MESHFW)  // ZEPHCORE: firmware over LoRa (ADR 0022)
#include <adapters/meshfw/ZephyrMeshfw.h>
#endif

struct RepeaterStats {
  uint16_t batt_milli_volts;
  uint16_t curr_tx_queue_len;
  int16_t  noise_floor;
  int16_t  last_rssi;
  uint32_t n_packets_recv;
  uint32_t n_packets_sent;
  uint32_t total_air_time_secs;
  uint32_t total_up_time_secs;
  uint32_t n_sent_flood, n_sent_direct;
  uint32_t n_recv_flood, n_recv_direct;
  uint16_t err_events;                // was 'n_full_events'
  int16_t  last_snr;   // x 4
  uint16_t n_direct_dups, n_flood_dups;
  uint32_t total_rx_air_time_secs;
  uint32_t n_recv_errors;
};

struct NeighbourInfo {
  mesh::Identity id;
  uint32_t advert_timestamp;
  uint32_t heard_timestamp;
  int8_t snr; // multiplied by 4, user should divide to get float value
  uint8_t side; // ZEPHCORE: radio it was heard on (forwarder role; 0 elsewhere)

  // ZEPHCORE: in place of upstream's NeighbourInfo() value-initialisation.
  void clear() {
    id = mesh::Identity();
    advert_timestamp = 0;
    heard_timestamp = 0;
    snr = 0;
    side = 0;
  }
};

// ZEPHCORE: the version is injected by CMakeLists.txt; these fallbacks only
// apply to builds that bypass it.
#ifndef FIRMWARE_BUILD_DATE
  #define FIRMWARE_BUILD_DATE   __DATE__
#endif

#ifndef FIRMWARE_VERSION
  #define FIRMWARE_VERSION   "v0.0.0-dev"
#endif

#define FIRMWARE_ROLE "repeater"

#define PACKET_LOG_FILE  "/packet_log"

// ZEPHCORE: table size from Kconfig.
#ifndef MAX_NEIGHBOURS
  #ifdef CONFIG_ZEPHCORE_MAX_NEIGHBOURS
    #define MAX_NEIGHBOURS  CONFIG_ZEPHCORE_MAX_NEIGHBOURS
  #else
    #define MAX_NEIGHBOURS  50
  #endif
#endif

// ZTC: virtual Room Server post buffer inside Repeater
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
#if !defined(MAX_UNSYNCED_POSTS) && defined(CONFIG_ZEPHCORE_MAX_UNSYNCED_POSTS)
  #define MAX_UNSYNCED_POSTS  CONFIG_ZEPHCORE_MAX_UNSYNCED_POSTS
#endif
#ifndef MAX_UNSYNCED_POSTS
  #define MAX_UNSYNCED_POSTS  32
#endif
#ifndef MAX_POST_TEXT_LEN
  #define MAX_POST_TEXT_LEN   (160 - 9)
#endif
struct RoomPostInfo {
  mesh::Identity author;
  uint32_t post_timestamp;
  char text[MAX_POST_TEXT_LEN + 1];

  void clear() {
    author = mesh::Identity();
    post_timestamp = 0;
    memset(text, 0, sizeof(text));
  }
};
#endif

/* ZEPHCORE: the state one node identity keeps however many radios it drives.
 * A repeater owns one; the forwarder role's two sides share one, so clients,
 * regions, neighbours, filter, twin guard, login limit and time sync are the
 * node's, not a radio's. */
struct RepeaterShared {
  TransportKeyStore key_store;
  RegionMap region_map{key_store};
  ClientACL acl;
  FwdFilter filter;
  TwinGuard twins;                 // damaged copies of forwarded floods (LLD 02 section 30)
  uint32_t twins_refused = 0;      // since boot or `clear stats`
  /* Failed-login rate limit: 4 wrong-password attempts per 180 s, as
   * anon_limiter. Per node, not per sender or radio (MeshCore#2556). */
  RateLimiter login_fail_limiter{4, 180};
  MeshTimeSync timesync{FIRMWARE_BUILD_EPOCH};
#if MAX_NEIGHBOURS
  NeighbourInfo neighbours[MAX_NEIGHBOURS];
#endif
  uint8_t client_side[MAX_CLIENTS];  // side each ACL entry's out_path was learned on

  RepeaterShared() {
#if MAX_NEIGHBOURS
    for (int i = 0; i < MAX_NEIGHBOURS; i++) neighbours[i].clear();
#endif
    memset(client_side, 0, sizeof(client_side));
  }
};

class RepeaterMesh : public mesh::Mesh, public CommonCLICallbacks
#if IS_ENABLED(CONFIG_ZEPHCORE_MESHFW)  // ZEPHCORE
  , public MeshfwHost
#endif
{
  // ZEPHCORE: our board handle and datastore instead of FILESYSTEM* _fs.
  mesh::MainBoard& _board;
  // ZEPHCORE: the node state, before _cli (which is built from it).
  RepeaterShared& _shared;
  ClientACL& acl;
  TransportKeyStore& key_store;
  RegionMap& region_map;
  RepeaterDataStore* _store;
  uint32_t last_millis;
  uint64_t uptime_millis;
  unsigned long next_local_advert, next_flood_advert;
  bool _logging;
  NodePrefs _prefs;
  CommonCLI _cli;
  uint8_t reply_data[MAX_PACKET_PAYLOAD];
  uint8_t reply_path[MAX_PATH_SIZE];
  uint8_t reply_path_len;
  RegionMap temp_map;
  RegionEntry* load_stack[8];
  RegionEntry* recv_pkt_region;
  // ZEPHCORE: a null recv_pkt_region means either a DIRECT request or an
  // un-scoped flood our wildcard denies, and sendFloodReply() treats them
  // differently, so the route type is recorded (UPSTREAM_TRACKER fad11c90).
  bool recv_pkt_unscoped_flood;
  TransportKey default_scope;
  RateLimiter discover_limiter, anon_limiter;
  RateLimiter& login_fail_limiter;  // ZEPHCORE: the node's, in RepeaterShared
  ReplyEchoGuard _reply_echo;      // ZEPHCORE: our last CLI replies, refused as commands
  uint32_t _replay_floor = 0;      // ZEPHCORE: lowest last_timestamp this boot (begin())
  FwdFilter& _filter;              // ZEPHCORE: dead-pair filter, the node's (LLD 07 section 35)
  unsigned long _filter_tick_at = 0;  // ZEPHCORE: next hourly filter tick
  unsigned long _filter_save_at = 0;  // ZEPHCORE: save soon after a pair died or revived, 0 = none
  unsigned long _filter_routine_at = 0;  // ZEPHCORE: earliest routine save of other changes
  int _filter_dump_slot = -1;  // ZEPHCORE: next slot of a paced table dump, -1 = none
  unsigned long _filter_dump_at = 0;  // ZEPHCORE: when the dump's next lines are due
  uint32_t pending_discover_tag;
  unsigned long pending_discover_until;
// ZTC: Meshtastic side, ping bot, firewall, rx stats and virtual room
#if IS_ENABLED(CONFIG_ZEPHTACORE_MESHTASTIC)
  // Zephtacore: the Meshtastic side of the repeater (RepeaterMeshtastic.cpp).
  struct MtSink : mt::Sink {
    explicit MtSink(RepeaterMesh& mesh) : m(mesh) {}
    void onText(uint8_t channel_id, uint32_t from, uint32_t to, uint32_t id, uint32_t reply_id, const char* text,
                size_t len, int8_t snr_x4, uint8_t hops, uint8_t relay) override;
    RepeaterMesh& m;
    void onNodeInfo(uint32_t from, const mt::User& user) override;
    void onPosition(uint32_t, const mt::Position&) override {}
    void onNodeInfoRequest(const mt::NodeInfoAsk& ask) override;
    bool onDirectText(uint32_t from, uint32_t id, uint32_t reply_id, bool want_ack, const char* text, size_t len,
                      int8_t snr_x4, uint8_t hops, uint8_t ack_hops) override;
    void onDirectRepeat(uint32_t from, uint32_t id) override;
    void onAck(uint32_t from, uint32_t request_id, uint32_t error_reason) override;
    void onAckForAck(uint32_t from, uint32_t request_id) override;
    void onNakDue(const mt::Nak& nak) override;
    void onTraceRequest(const mt::TraceAsk& ask) override;
    void onPositionRequest(const mt::PositionAsk& ask) override;
    void onTraceAnswer(const mt::TraceAnswer& answer) override;
    bool peerKey(uint32_t node, uint8_t key[32]) override;
  };
  mt::Bridge _mt{MtRelayPort::aesBlock};
  MtRelayPort _mtport{*this, _mt};
  MtSink _mt_sink{*this};
  struct MtSource : MtRelayPort::Source {
    explicit MtSource(RepeaterMesh& mesh) : m(mesh) {}
    bool position(mt::Position& pos) override;
    bool metrics(mt::DeviceMetrics& d) override;
    RepeaterMesh& m;
    uint32_t at = 0, last_tx = 0, last_rx = 0;  // millis and air times at the last metrics
  };
  MtSource _mt_source{*this};
  bool _mt_ready = false;
  void mtApplyPrefs();
  void mtSetChannels();
  void mtStoreKey(uint32_t node, const uint8_t key[32]);
  void mtSendAck(uint32_t to, uint32_t request_id, uint8_t hop_limit);
  void mtPing(const char* text, size_t len, uint32_t id, int8_t snr_x4, uint8_t hops, uint8_t relay, bool relayed);
  void mtTick();
  void mtFormatStats(char* reply, size_t cap) const;
  void mtStartTrace(const char* target, char* reply, size_t cap);
  void mtFormatTrace(char* reply, size_t cap) const;
  void mtFormatNeighbours(char* reply, size_t cap, size_t page, bool recent) const;
#endif
  mesh::GroupChannel _ping_channel;  // PING_MC_CHANNEL
  ping::MeshCoreNames _mc_names;  // repeater adverts: ping hops and neighbours
  ping::Stats _ping_stats = {};
  RateLimiter _ping_limit_mc{ping::kAnswersPerWindow, ping::kAnswerWindowS};
  RateLimiter _ping_limit_mt{ping::kAnswersPerWindow, ping::kAnswerWindowS};
  fw::Firewall _firewall;
  rxstats::Observer _rx_mc;
#if IS_ENABLED(CONFIG_ZEPHTACORE_MESHTASTIC)
  fw::Firewall _mt_firewall;
  mt::FwScreen _mt_screen{_mt_firewall, _prefs.mtfw};
  rxstats::Observer _rx_mt;
#endif
  bool region_load_active;
  unsigned long dirty_contacts_expiry;
#if MAX_NEIGHBOURS
  NeighbourInfo* neighbours;       // ZEPHCORE: _shared.neighbours
#endif
  CayenneLPP telemetry;
  unsigned long set_radio_at, revert_radio_at;
  float pending_freq;
  float pending_bw;
  uint8_t pending_sf;
  uint8_t pending_cr;
  int  matching_peer_indexes[MAX_CLIENTS];
  // ZEPHCORE: mesh time sync and the MQTT uplink.
  MeshTimeSync& _timesync;
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_UPLINK)
  ObserverCreds _uplink_creds;
  bool _uplink_reboot_required;
  char _uplink_pubkey_hex[PUB_KEY_SIZE * 2 + 1];
  char _uplink_packets_topic[160];
  char _uplink_status_topic[160];
  float _uplink_last_score;
  float _uplink_last_rssi;
  uint8_t _uplink_last_raw[MAX_TRANS_UNIT];
  int _uplink_last_raw_len;
  unsigned long _uplink_next_status_at;
  // Set by the MQTT CONNACK callback (publisher thread), drained on the main
  // thread in maintenanceLoop().
  atomic_t _uplink_connect_pending;
#endif
// ZTC: virtual Room Server state
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
  mesh::LocalIdentity _room_id;
  bool _room_id_loaded;
  ClientACL _room_acl{"/room_acl"};
  int _room_matching_peers[MAX_CLIENTS];
  RoomPostInfo _room_posts[MAX_UNSYNCED_POSTS];
  int _room_next_post_idx;
  int _room_next_client_idx;
  unsigned long _room_next_push;
  unsigned long _room_dirty_acl_expiry;
  unsigned long _room_next_local_advert;
  unsigned long _room_next_flood_advert;
  uint16_t _room_num_posted;
  uint16_t _room_num_post_pushes;
  RateLimiter _room_login_fail_limiter;

  void roomBegin();
  bool roomEnsureIdentity();
  void roomLoadAcl();
  void roomSaveAcl();
  void roomLoop();
  uint32_t roomMsUntilNextMaintenance();
  void roomTimeSyncShift(int64_t delta);
  mesh::Packet* roomCreateSelfAdvert();
  void roomSendSelfAdvert(int delay_millis, bool flood);
  void roomScheduleStaggeredAdvert(bool flood);
  void roomDropMembers();
  void roomOnAccessChanged();
  void roomAddPost(const mesh::Identity& author, const char* postData);
  void roomPushPostToClient(ClientInfo* client, RoomPostInfo& post);
  uint8_t roomGetUnsyncedCount(ClientInfo* client) const;
  bool roomProcessAck(const uint8_t* data);
  int roomHandleRequest(ClientInfo* sender, uint32_t sender_timestamp, uint8_t* payload, size_t payload_len);
  bool roomHandleCommand(uint32_t sender_timestamp, const char* command, char* reply);
#endif
// ZTC: repeater-native BBS state (app/RepeaterBbs.cpp)
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_BBS)
  struct BbsPeer {
    bool valid;
    mesh::Identity id;
    uint8_t shared_secret[PUB_KEY_SIZE];
    uint8_t out_path[MAX_PATH_SIZE];
    uint8_t out_path_len;
    uint32_t last_timestamp;
    uint32_t last_activity;  // clock time of its last message, 0 if it never wrote
    uint32_t last_heard;     // uptime of its last advert, seconds
    char name[bbs::HANDLE_MAX + 1];  // from its advert; the handle a new user starts with
  };
  mesh::LocalIdentity _bbs_id;
  bool _bbs_id_loaded;
  bool _bbs_running;  // identity loaded and store readable
  int _bbs_matching_peers[bbs::MAX_USERS + bbs::SYNC_LINKS];
#ifndef CONFIG_ZEPHCORE_BBS_LITE
  struct BbsSyncLink {
    mesh::Identity id;
    uint8_t secret[PUB_KEY_SIZE];
    uint8_t board;
    uint8_t path[MAX_PATH_SIZE];
    uint8_t path_len;
    bbs::sync::Timing timing;
    uint64_t last_ok;
  };
  struct BbsSyncState {
    BbsSyncLink links[bbs::SYNC_LINKS];
    bbs::sync::Pull pulls[bbs::SYNC_LINKS];
    int active;
    bbs::sync::Replies replies;
    uint64_t radio_due;
    uint64_t last_rx_nonce[bbs::SYNC_LINKS];
    uint32_t airtime;
    uint32_t sent;
    uint32_t deferred;
    mt::ChannelUtil util;
    unsigned next_link;
    bool last_tx_was_reply;
    const char* error;
    mesh::Packet* queued;
    uint8_t queued_hash[MAX_HASH_SIZE];
  };

  bool bbsSyncIsQueued(const mesh::Packet* packet) const;
  bool isAdminPacket(const mesh::Packet* packet) const override;  // ZTC
  void bbsSyncOnTx(const mesh::Packet* packet);
  void bbsSyncReset(bool load);
  void bbsSyncLoop();
  uint32_t bbsSyncDeadline() const;
  bool bbsSyncCommand(bool get, const char* name, const char* value, char* reply, size_t cap);
  void bbsSyncReceive(const mesh::Identity& id, const uint8_t* secret, mesh::Packet* packet,
                      uint8_t type, const uint8_t* data, size_t length);
  bool bbsSyncSend(int link, bbs::sync::Op op, bool response, uint64_t nonce,
                   const uint8_t* data, size_t size);
  void bbsSyncRequest(int link, mesh::Packet* packet, bbs::sync::Op op, uint64_t nonce,
                      const uint8_t* data, size_t length);
  void bbsSyncResponse(int link, bbs::sync::Op op, const uint8_t* data, size_t size);
  void bbsSyncFinish(const char* error);
  void bbsSyncNextPost();
#else
  void bbsSyncOnTx(const mesh::Packet*) {}
  void bbsSyncReset(bool) {}
  void bbsSyncLoop() {}
  uint32_t bbsSyncDeadline() const { return mesh::MAINTENANCE_IDLE; }
  bool bbsSyncCommand(bool, const char*, const char*, char*, size_t) { return false; }
#endif
  struct BbsKnownRoom {
    bool valid;
    uint8_t pubkey[PUB_KEY_SIZE];
    char name[bbs::ROOM_NAME_MAX + 1];
    uint32_t last_heard;
    int8_t snr_x4;
    uint8_t hops;
  };
  struct BbsRam {
    BbsPeer peers[bbs::MAX_USERS];
    BbsKnownRoom rooms[bbs::MAX_KNOWN_ROOMS];
#ifndef CONFIG_ZEPHCORE_BBS_LITE
    BbsSyncState sync{};
#endif
    bbs::BbsStore store;
    bbs::BbsEngine engine;
  };
  static BbsRam _bbs_ram;
  BbsPeer (&_bbs_peers)[bbs::MAX_USERS];
#ifndef CONFIG_ZEPHCORE_BBS_LITE
  BbsSyncState& _bbs_sync;
#endif
  bbs::Announcements _bbs_announcements;  // ZTC
  bbs::BbsStore& _bbs_store;
  bbs::BbsEngine& _bbs_engine;
  uint32_t _bbs_dirty_expiry;
  uint32_t _bbs_next_local_advert;
  uint32_t _bbs_next_flood_advert;

  // ZTC: maintenance is serialized with OTA on the mesh thread.
  const char* _bbs_state = "off";
  int _bbs_error = 0;
  bool _bbs_resetting = false;
  bool _bbs_repairing = false;
  unsigned _bbs_verified = 0;
  unsigned _bbs_repaired = 0;
  bool _bbs_ota = false;
  bool _bbs_resume = false;
  void bbsStop(bool unmount = true);
  bool pauseBbsForFlash() override;
  void resumeBbsAfterOta() override;
  void bbsResetStep();
  bool bbsBegin();
  bool bbsEnsureIdentity();
  void bbsSyncPeersFromStore();
  int bbsUpsertPeer(const mesh::Identity& id);
  int bbsFindPeer(const uint8_t* pubkey) const;
  void bbsLoop();
  void bbsScheduleFlush();
  void bbsSubmitBot(const bbs::PendingBotTask& task, uint8_t path_hash_size);
  void bbsKickBot();
  uint32_t bbsMsUntilNextMaintenance();
  mesh::Packet* bbsCreateSelfAdvert();
  void bbsSendSelfAdvert(int delay_millis, bool flood);
  void bbsScheduleStaggeredAdvert(bool flood);
  void bbsOnChatAdvert(const mesh::Identity& id, const char* name);
  void bbsOnRoomAdvert(const mesh::Identity& id, const char* name, int8_t snr_x4, uint8_t hops);
public:
  int bbsListKnownRooms(int page, int per_page, bbs::RoomDirEntry* out, int& total_out) const;
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
  bool roomGetBridgeInfo(bbs::RoomInfo& out) const;
  bool roomCheckBbsAccess(const uint8_t* pub, bool session_authed, bool is_sysop, bool write);
  bbs::RoomPostResult roomAuthBbs(const uint8_t* pub, const char* pw, uint32_t now_secs);
  int roomCopyPosts(uint32_t since_ts, int page, int per_page, bbs::RoomPostView* out, int& total_out);
  bbs::RoomPostResult roomPostFromBbs(const uint8_t* pub, const char* text, uint32_t& out_ts);
#endif
private:
  int bbsSearchPeersByHash(const uint8_t* hash);
  void bbsGetPeerSharedSecret(uint8_t* dest_secret, int peer_idx);
  void bbsOnPeerDataRecv(mesh::Packet* packet, uint8_t type, int sender_idx, const uint8_t* secret, uint8_t* data, size_t len);
  bool bbsOnPeerPathRecv(mesh::Packet* packet, int sender_idx, const uint8_t* secret, uint8_t* path, uint8_t path_len, uint8_t extra_type, uint8_t* extra, uint8_t extra_len);
  bool bbsHandleCommand(uint32_t sender_timestamp, const char* command, char* reply);
  void bbsSendDirectNotify(const bbs::NotifyEvent& ev);
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS)
  void bbsFeedsBegin();
  void bbsFeedsDrain();
  bool bbsFeedsTriggerSync();
  void bbsFeedsFormatStatus(char* out, size_t cap) const;
  bool bbsFeedsWifiShared() const;
  bool bbsFeedsHandleCommand(bool get, const char* name, const char* val, char* reply, size_t cap);
#endif
#endif

  void putNeighbour(const mesh::Identity& id, uint32_t timestamp, float snr);
  uint8_t handleLoginReq(const mesh::Identity& sender, const uint8_t* secret, uint32_t sender_timestamp, const uint8_t* data, bool is_flood);
  // ZEPHCORE: each takes data_len so the reply path is bounded by the bytes received.
  uint8_t handleAnonRegionsReq(const mesh::Identity& sender, uint32_t sender_timestamp, const uint8_t* data, size_t data_len);
  uint8_t handleAnonOwnerReq(const mesh::Identity& sender, uint32_t sender_timestamp, const uint8_t* data, size_t data_len);
  uint8_t handleAnonClockReq(const mesh::Identity& sender, uint32_t sender_timestamp, const uint8_t* data, size_t data_len);
  int handleRequest(ClientInfo* sender, uint32_t sender_timestamp, uint8_t* payload, size_t payload_len);
  mesh::Packet* createSelfAdvert();

  bool isLooped(const mesh::Packet* packet, const uint8_t max_counters[]);
  bool pathHasSelf(const mesh::Packet* packet);  // ZEPHCORE
  void loadFilter();  // ZEPHCORE
  void saveFilter();  // ZEPHCORE
  void filterTick();  // ZEPHCORE
  void filterLogTable();  // ZEPHCORE: packet-logging builds only
  void filterLogTableStep();  // ZEPHCORE
  void packetLogRequest(const mesh::Packet* packet, bool refused);  // ZEPHCORE
  // ZEPHCORE: the filter's 16-bit minute clock, from uptime.
  static uint16_t filterNow();
  static constexpr uint32_t FILTER_TICK_MS = 60UL * 60UL * 1000UL;
  static constexpr uint32_t FILTER_SAVE_SOON_MS = 60UL * 1000UL;
  static constexpr uint32_t FILTER_SAVE_MS = 6UL * 60UL * 60UL * 1000UL;
  static constexpr int FILTER_DUMP_LINES = 8;
  static constexpr uint32_t FILTER_DUMP_GAP_MS = 100;

#if IS_ENABLED(CONFIG_ZEPHCORE_MESHFW)
  // ZEPHCORE: health evidence for a firmware trial.
  uint32_t _fw_floods[8] = {};      // hashes of the last floods we forwarded
  uint8_t _fw_floods_next = 0;
  uint32_t _fw_trace_tag = 0;       // probe in flight, 0 = none
  uint8_t _fw_probe_next = 0;       // which neighbour the next trace goes over
  void fwNoteFloodSent(const mesh::Packet* pkt);
  void fwNoteFloodHeard(const mesh::Packet* pkt);
  void fwSendTrace();
#endif
  void timeSyncTick();  // ZEPHCORE
  void handleRegionLoadLine(uint32_t sender_timestamp, char* command, char* reply);  // ZEPHCORE

protected:
  // ZEPHCORE: which radio this mesh drives (forwarder role: 0 = a, 1 = b; a
  // repeater is always 0), and whether begin() loads the shared state. The
  // forwarder's second side finds it loaded by the first.
  uint8_t _side = 0;
  bool _loads_shared = true;
  bool _tag_neighbour_side = false;  // `neighbors` lines end in :a / :b
  bool isRegionLoadActive() const { return region_load_active; }
  RepeaterShared& shared() { return _shared; }
  // An admin request arrived on this side: forget an out_path learned on the
  // other one, so the reply is routed from here.
  void noteClientSide(ClientInfo* client);
  RepeaterDataStore* getStore() const { return _store; }

  // ZEPHCORE: our Dispatcher asks for a duty-cycle percentage.
  uint8_t getDutyCyclePercent() const override {
    // Arduino formula: duty% = 100 / (af + 1). af=0 -> 100%, af=9 -> 10%.
    return zcDutyCyclePercent(_prefs.airtime_factor);
  }
  uint32_t getLbtCeilingMs() const override { return (uint32_t)_prefs.cad_ceiling * 1000U; }  // ZEPHCORE

  bool allowPacketForward(const mesh::Packet* packet) override;
  // ZEPHCORE: the role's own refusal, asked by allowPacketForward() after its
  // checks and before it records the packet (dead-pair filter, twin guard).
  virtual bool roleAllowsForward(const mesh::Packet* packet) { (void)packet; return true; }
  bool filterRecvFloodPacket(mesh::Packet* packet) override;  // ZEPHCORE
  bool screenFlood(const mesh::Packet* packet);  // ZTC
  bool addressedToVirtual(const mesh::Packet* packet) const;  // ZTC
  const char* getLogDateTime() override;
  void logRxRaw(float snr, float rssi, const uint8_t raw[], int len) override;

  void logRx(mesh::Packet* pkt, int len, float score) override;
  void logTx(mesh::Packet* pkt, int len) override;
  void logTxFail(mesh::Packet* pkt, int len) override;
  void logTxAttempt(const mesh::Packet* pkt, const char* outcome, uint32_t retry_ms) override;

  uint32_t getRetransmitDelay(const mesh::Packet* packet) override;
  uint32_t getDirectRetransmitDelay(const mesh::Packet* packet) override;

  int getInterferenceThreshold() const override {
    return _prefs.interference_threshold;
  }
  uint8_t getExtraAckTransmitCount() const override {
    return _prefs.multi_acks;
  }

  // ZEPHCORE: adaptive CAD.
  int formatFreqErrorStatus(char* buf, int cap) override {
    return _radio->formatFreqErrorStatus(buf, cap);
  }
  int formatCadStatus(char* buf, int cap) override {
    return _radio->formatCadStatus(buf, cap);
  }
  int formatLbtStats(char* buf, int cap) override {
    return formatLbtStatus(buf, cap);
  }
  int formatTxStallStatus(char* buf, int cap) override {  // ZTC
    return formatTxStalls(buf, cap);
  }
  uint8_t getLbtCadSymbols() override { return _radio->getLbtCadSymbols(); }
  bool setLbtCadSymbols(uint8_t n) override { return _radio->setLbtCadSymbols(n); }
  void applyCadPrefs() override {
    _radio->setCadParams(_prefs.cad_auto != 0, _prefs.cad_offset,
                         _prefs.probe_interval, _prefs.cad_busycap,
                         _prefs.cad_base);
    _prefs.cad_offset = _radio->getCadOffset();
    _prefs.cad_base = _radio->cadBasePeak();
  }
  void resetCadStats() override {
    _radio->resetCadStats();
  }
  void onCadOffsetChanged(int8_t offset) override {
    // Staircase steps are hours apart: persisting at once is fine for wear.
    _prefs.cad_offset = offset;
    savePrefs();
  }

  mesh::DispatcherAction onRecvPacket(mesh::Packet* pkt) override;

  void onAnonDataRecv(mesh::Packet* packet, const uint8_t* secret, const mesh::Identity& sender, uint8_t* data, size_t len) override;
  int searchPeersByHash(const uint8_t* hash) override;
  // ZTC: MeshCore ping bot channel
  int searchChannelsByHash(const uint8_t* hash, mesh::GroupChannel channels[], int max_matches) override;
  void onGroupDataRecv(mesh::Packet* packet, uint8_t type, const mesh::GroupChannel& channel, uint8_t* data, size_t len) override;
  void getPeerSharedSecret(uint8_t* dest_secret, int peer_idx) override;
  void onAdvertRecv(mesh::Packet* packet, const mesh::Identity& id, uint32_t timestamp, const uint8_t* app_data, size_t app_data_len);
  void onPeerDataRecv(mesh::Packet* packet, uint8_t type, int sender_idx, const uint8_t* secret, uint8_t* data, size_t len) override;
  bool onPeerPathRecv(mesh::Packet* packet, int sender_idx, const uint8_t* secret, uint8_t* path, uint8_t path_len, uint8_t extra_type, uint8_t* extra, uint8_t extra_len) override;
  void onControlDataRecv(mesh::Packet* packet) override;
// ZTC: secondary identity (virtual Room Server)
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
  const mesh::LocalIdentity* getSecondaryIdentity() const override {
    return (_prefs.vroom.enabled && _room_id_loaded) ? &_room_id : nullptr;
  }
  int searchSecondaryPeersByHash(const uint8_t* hash) override;
  void getSecondaryPeerSharedSecret(uint8_t* dest_secret, int peer_idx) override;
  void onSecondaryPeerDataRecv(mesh::Packet* packet, uint8_t type, int sender_idx, const uint8_t* secret, uint8_t* data, size_t len) override;
  bool onSecondaryPeerPathRecv(mesh::Packet* packet, int sender_idx, const uint8_t* secret, uint8_t* path, uint8_t path_len, uint8_t extra_type, uint8_t* extra, uint8_t extra_len) override;
  void onSecondaryAnonDataRecv(mesh::Packet* packet, const uint8_t* secret, const mesh::Identity& sender, uint8_t* data, size_t len) override;
  void onAckRecv(mesh::Packet* packet, uint32_t ack_crc) override;
#endif
// ZTC: secondary identity slots (virtual room in slot 0 when built, BBS after it; app/RepeaterBbs.cpp)
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_BBS)
  static constexpr int BBS_SEC_SLOT = IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM) ? 1 : 0;
  int getSecondaryIdentityCount() const override { return BBS_SEC_SLOT + 1; }
  const mesh::LocalIdentity* getSecondaryIdentity(int slot) const override;
  int searchSecondaryPeersByHash(int slot, const uint8_t* hash) override;
  void getSecondaryPeerSharedSecret(int slot, uint8_t* dest_secret, int peer_idx) override;
  void onSecondaryPeerDataRecv(int slot, mesh::Packet* packet, uint8_t type, int sender_idx, const uint8_t* secret, uint8_t* data, size_t len) override;
  bool onSecondaryPeerPathRecv(int slot, mesh::Packet* packet, int sender_idx, const uint8_t* secret, uint8_t* path, uint8_t path_len, uint8_t extra_type, uint8_t* extra, uint8_t extra_len) override;
  void onSecondaryAnonDataRecv(int slot, mesh::Packet* packet, const uint8_t* secret, const mesh::Identity& sender, uint8_t* data, size_t len) override;
#endif
#if IS_ENABLED(CONFIG_ZEPHCORE_MESHFW)  // ZEPHCORE
  void onRawDataHeard(const mesh::Packet* packet) override;
  void onTraceRecv(mesh::Packet* packet, uint32_t tag, uint32_t auth_code, uint8_t flags, const uint8_t* path_snrs,
                   const uint8_t* path_hashes, uint8_t path_len) override;
#endif

  void sendFloodReply(mesh::Packet* packet, unsigned long delay_millis, uint8_t path_hash_size);

#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_UPLINK)
  // ZEPHCORE: MQTT uplink (app/RepeaterUplink.cpp).
  bool handleUplinkCommand(const char *command, char *reply, size_t cap);  // ZTC: cap
  void markUplinkRebootRequired() { _uplink_reboot_required = true; }
  bool isUplinkEnabled() const { return (_uplink_creds._reserved[0] & 0x01) != 0; }
  void setUplinkEnabled(bool en) {
    if (en) {
      _uplink_creds._reserved[0] |= 0x01;
    } else {
      _uplink_creds._reserved[0] &= (uint8_t)~0x01;
    }
  }
  bool saveUplinkCreds();
  void publishUplinkPacket(mesh::Packet *pkt);
  void publishUplinkStatus(const char *status);
#endif

public:
  RepeaterMesh(mesh::MainBoard& board, mesh::Radio& radio, mesh::MillisecondClock& ms, mesh::RNG& rng, mesh::RTCClock& rtc, mesh::MeshTables& tables,
               RepeaterShared& shared, mesh::PacketManager& mgr);  // ZEPHCORE: node state and packet manager from the role

  void begin(RepeaterDataStore* store);  // ZEPHCORE: was begin(FILESYSTEM* fs)
#if IS_ENABLED(CONFIG_ZEPHCORE_MESHFW)  // ZEPHCORE
  bool meshfwSend(const struct meshfw_path* path, const uint8_t* frame, uint32_t len) override;
  uint32_t meshfwAirtime(uint32_t len) override { return _radio->getEstAirtimeFor(len + 2); }  // header, path length
  bool meshfwIdle() override;
  void meshfwProbe(uint32_t what) override;
  const mesh::LocalIdentity& meshfwIdentity() override { return self_id; }
  void meshfwWake() override { notifyWake(); }
#endif
  void sendNodeDiscoverReq();
  const char* getFirmwareVer() override { return FIRMWARE_VERSION; }
  const char* getBuildDate() override { return FIRMWARE_BUILD_DATE; }
  const char* getRole() override { return FIRMWARE_ROLE; }
  const char* getNodeName() { return _prefs.node_name; }
  NodePrefs* getNodePrefs() {
    return &_prefs;
  }
  bool isHiddenNode() const {
    return _prefs.advert_interval == 0 && _prefs.flood_advert_interval == 0;
  }

  bool savePrefs() override;  // ZEPHCORE: through RepeaterDataStore (ZTC: bool)
  void onReadOnlyPasswordChanged() override { acl.revokeSharedLogins(PERM_ACL_READ_ONLY); }  // ZTC: upstream PR #127

  void sendFloodScoped(const TransportKey& scope, mesh::Packet* pkt, uint32_t delay_millis, uint8_t path_hash_size);

  // CommonCLICallbacks
  void applyTempRadioParams(float freq, float bw, uint8_t sf, uint8_t cr, int timeout_mins) override;
  bool formatFileSystem() override;
  void formatRescueReply(char* reply, size_t cap) override { if (_store) _store->formatRescueReply(reply, cap); }  // ZTC
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
  bool handleVRoomCommand(uint32_t sender_timestamp, const char* command, char* reply) override {  // ZTC
    return roomHandleCommand(sender_timestamp, command, reply);
  }
#endif
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_BBS)
  bool handleBbsCommand(uint32_t sender_timestamp, const char* command, char* reply) override {  // ZTC
    return bbsHandleCommand(sender_timestamp, command, reply);
  }
#endif
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM) || IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_BBS)
  void onNodeNameChanged() override {  // ZTC: re-advertise the derived names
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM)
    if (_prefs.vroom.enabled && _room_id_loaded) {
      roomSendSelfAdvert(2000, true);
    }
#endif
#if IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_BBS)
    if (_bbs_running) {
      bbsSendSelfAdvert(4000, true);
    }
#endif
  }
#endif
  void sendSelfAdvertisement(int delay_millis, bool flood) override;
  void updateAdvertTimer() override;
  void updateFloodAdvertTimer() override;

  void setLoggingOn(bool enable) override { _logging = enable; }

  void eraseLogFile() override;  // ZEPHCORE: no log file

  void dumpLogFile() override;
  void setTxPower(int8_t power_dbm) override;
  void formatNeighborsReply(char *reply, size_t cap) override;  // ZTC: cap
  void removeNeighbor(const uint8_t* pubkey, int key_len) override;
  void formatStatsReply(char *reply) override;
  void formatRadioStatsReply(char *reply) override;
  void formatPacketStatsReply(char *reply) override;
  void fillZStats(zinfo::Stats &s) override;  // ZTC
  void startRegionsLoad() override;
  bool saveRegions() override;
  void onDefaultRegionChanged(const RegionEntry* r) override;

  mesh::LocalIdentity& getSelfId() override { return self_id; }

  void saveIdentity(const mesh::LocalIdentity& new_id) override;
  void clearStats() override;

  // ZEPHCORE: virtual, so the forwarder routes per-side keys to a side.
  virtual void handleCommand(uint32_t sender_timestamp, char* command, char* reply);
  void loop();

  // ZEPHCORE: no hasPendingWork(); the event loop never polls for it.

  bool setRxBoostedGain(bool enable) override;

  // ZEPHCORE: every radio family, not only LR2021 (the others report unsupported).
  bool configSideDetectors(const uint8_t* sfs, uint8_t num) override;

  // ZEPHCORE: CommonCLICallbacks additions.
// ZTC: Meshtastic, ping bot, firewall, rx stats and foreign callbacks
#if IS_ENABLED(CONFIG_ZEPHTACORE_MESHTASTIC)
  bool mtStandalone() const override { return true; }
  void onMtPrefsChanged() override { mtApplyPrefs(); }
  const char* sendMtNodeInfo() override;
  void formatMtStatsReply(char* reply, size_t cap) override { mtFormatStats(reply, cap); }
  void formatMtNeighbours(char* reply, size_t cap, size_t page, bool recent) override { mtFormatNeighbours(reply, cap, page, recent); }
  void startMtTrace(const char* target, char* reply, size_t cap) override { mtStartTrace(target, reply, cap); }
  void formatMtTrace(char* reply, size_t cap) override { mtFormatTrace(reply, cap); }
#endif
  void formatMcNeighbours(char* reply, size_t cap, size_t page, bool recent) override;
  ping::Stats* pingStats() override { return &_ping_stats; }
  fw::Firewall* firewall(bool meshtastic) override {
#if IS_ENABLED(CONFIG_ZEPHTACORE_MESHTASTIC)
    if (meshtastic) return &_mt_firewall;
#endif
    return meshtastic ? nullptr : &_firewall;
  }
  rxstats::Observer* rxStats(bool meshtastic) override {
#if IS_ENABLED(CONFIG_ZEPHTACORE_MESHTASTIC)
    if (meshtastic) return &_rx_mt;
#endif
    return meshtastic ? nullptr : &_rx_mc;
  }
#if IS_ENABLED(CONFIG_ZEPHTACORE_MESHTASTIC)
  void onPingPrefsChanged() override { mtSetChannels(); }
#endif
  uint32_t getDefaultGpsIntervalSec() const override { return CONFIG_ZEPHCORE_REPEATER_GPS_INTERVAL_SEC; }
  void freezeRadioParams(float freq, float bw, uint8_t sf, uint8_t cr) override;
  bool setFemRxGain(bool enable) override;
  MeshTimeSync* getMeshTimeSync() override { return &_timesync; }
  void noteGPSTimeSync() { _timesync.noteGPSSync((uint32_t)(k_uptime_get() / 1000)); }
  float getContentionEstimate() const override {
    return getContentionTracker().getContentionEstimate();
  }
  uint32_t getLbtWindowSlots() const override { return lbtWindowSlots(); }
  // Duty-cycle false-preamble re-arms (SX126x only; others return 0).
  uint32_t getDutyCycleTimeoutRestarts() const override;
  void resetDutyCycleTimeoutRestarts() override;
  uint32_t getTwinsRefused() const override { return _shared.twins_refused; }  // ZEPHCORE

  // ZEPHCORE: folds this role's own deadlines (adverts, tempradio, ACL flush,
  // uplink status, time sync) into the base maintenance deadline, so the event
  // loop arms one wake for loop() and maintenanceLoop().
  uint32_t msUntilNextMaintenance() override;
#if IS_ENABLED(CONFIG_ZEPHTACORE_MESHTASTIC)
  bool onRecvForeign(const uint8_t raw[], int len, float snr, float rssi) override;  // ZTC
  uint32_t getForeignContentionDelay(const mesh::Packet* packet) override { return _mtport.contentionDelay(*packet); }  // ZTC
#endif
};
