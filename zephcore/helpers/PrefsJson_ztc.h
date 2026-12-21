/*
 * SPDX-License-Identifier: MIT
 * ZephtaCore prefs.json serializer additions (included by helpers/PrefsJson.cpp).
 */

#pragma once

#define ZTC_COMMON_JSON_FIELDS(def_fn, prefs_ptr) \
	do { \
		def_fn("ping_mc_en", (prefs_ptr)->ping.mc.enable); \
		def_fn("ping_mc_trig", (prefs_ptr)->ping.mc.trigger, sizeof((prefs_ptr)->ping.mc.trigger)); \
		def_fn("ping_mt_en", (prefs_ptr)->ping.mt.enable); \
		def_fn("ping_mt_trig", (prefs_ptr)->ping.mt.trigger, sizeof((prefs_ptr)->ping.mt.trigger)); \
		def_fn("ping_rssi", (prefs_ptr)->ping.rssi); \
		def_fn("ping_snr", (prefs_ptr)->ping.snr); \
		def_fn("ping_nd", (prefs_ptr)->ping.ignore_direct); \
		def_fn("ping_nr", (prefs_ptr)->ping.ignore_remote); \
		def_fn("fw_drop", (prefs_ptr)->fw.drop); \
		def_fn("fw_gap", (prefs_ptr)->fw.advert_gap_min); \
		def_fn("fw_rate", (prefs_ptr)->fw.hop_rate); \
		def_fn("mfw_drop", (prefs_ptr)->mtfw.drop); \
		def_fn("mfw_gap", (prefs_ptr)->mtfw.advert_gap_min); \
		def_fn("mfw_rate", (prefs_ptr)->mtfw.hop_rate); \
	} while (0)

#ifdef CONFIG_ZEPHTACORE_MESHTASTIC
/* A channel key in two values: the first 16 bytes under the name older firmware wrote, the
 * second half only for an AES-256 key. A stored value loads only into a field of its own size. */
class MtKeyJson : public ConfigSerializer {
protected:
	void defKey(const char *low, const char *high, uint8_t (&psk)[mt::kPskMax], uint8_t psk_len)
	{
		def(low, (void *)psk, mt::kAes128KeyLen);
		if (_context->op() != WRITE || psk_len == mt::kAes256KeyLen) {
			def(high, (void *)(psk + mt::kAes128KeyLen), mt::kAes128KeyLen);
		}
	}
};

/* One channel of the companion's table: a value of prefs.json is at most
 * CONFIG_MAX_TOKEN_LEN long, so the table is an object per entry. */
class MtChannelJson : public MtKeyJson {
	mt::ChannelEntry *_e;

protected:
	void structure() override
	{
		def("n", _e->name, sizeof(_e->name));
		def("l", _e->psk_len);
		defKey("k", "k2", _e->psk, _e->psk_len);
	}

public:
	explicit MtChannelJson(mt::ChannelEntry *e) : _e(e) {}
};

class MtChannelsJson : public ConfigSerializer {
	NodePrefs *_p;

protected:
	void structure() override
	{
		for (int i = 0; i < mt::kTableMax; i++) {
			if (_context->op() == WRITE && _p->mt.channels[i].name[0] == '\0') {
				continue;  /* an empty slot is the default: not written */
			}
			char key[3] = {'c', (char)('0' + i), '\0'};
			MtChannelJson e(&_p->mt.channels[i]);

			def(key, e);
		}
	}

public:
	explicit MtChannelsJson(NodePrefs *p) : _p(p) {}
};

/* mt{}: the Meshtastic side of both roles. */
class MtJson : public MtKeyJson {
	NodePrefs *_p;
	MtChannelsJson _chs;

protected:
	void structure() override
	{
		def("en", _p->mt.enable);
		def("role", _p->mt.role);
		def("hops", _p->mt.hops);
		def("relay", _p->mt.relay);
		def("opaque", _p->mt.relay_opaque);
		def("zh", _p->mt.zerohop);
		def("zh_nodes", (void *)_p->mt.zerohop_nodes, sizeof(_p->mt.zerohop_nodes));
		def("ni_s", _p->mt.nodeinfo_s);
		def("tel_s", _p->mt.telemetry_s);
		def("ch", _p->mt.channel, sizeof(_p->mt.channel));
		def("psk_len", _p->mt.psk_len);
		defKey("psk", "psk2", _p->mt.psk, _p->mt.psk_len);
		def("chs", _chs);
		def("dr", _p->mt.defaults_rev);
	}

public:
	explicit MtJson(NodePrefs *p) : _p(p), _chs(p) {}
};
#endif

class VRoomJson : public ConfigSerializer {
	NodePrefs *_p;

protected:
	void structure() override
	{
		def("enabled", _p->vroom.enabled);
		def("access", _p->vroom.access);
		def("pass", _p->vroom.password, sizeof(_p->vroom.password));
	}

public:
	explicit VRoomJson(NodePrefs *p) : _p(p) {}
};

#ifdef CONFIG_ZEPHCORE_REPEATER_BBS
class BbsJson : public ConfigSerializer {
	NodePrefs *_p;

protected:
	void structure() override
	{
		def("enabled", _p->bbs.enabled);
		def("announce", _p->bbs.announce);
		def("sync", _p->bbs.sync_enabled);
		def("sync_min", _p->bbs.sync_interval_min);
		def("publication", _p->bbs.publication, sizeof(_p->bbs.publication));
		def("resetPending", _p->bbs.reset_pending);
		def("sync1", _p->bbs.sync_links[0], sizeof(_p->bbs.sync_links[0]));
		def("sync2", _p->bbs.sync_links[1], sizeof(_p->bbs.sync_links[1]));
		def("sync3", _p->bbs.sync_links[2], sizeof(_p->bbs.sync_links[2]));
		def("sync4", _p->bbs.sync_links[3], sizeof(_p->bbs.sync_links[3]));
		def("access", _p->bbs.access);
		def("lang", _p->bbs.default_lang);
		def("pass", _p->bbs.password, sizeof(_p->bbs.password));
		def("motd", _p->bbs.motd, sizeof(_p->bbs.motd));
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS
		def("feeds", _p->bbs.feeds_enabled);
		def("feed_min", _p->bbs.feed_interval_min);
		def("feed_ssid", _p->bbs.feed_wifi_ssid, sizeof(_p->bbs.feed_wifi_ssid));
		def("feed_psk", _p->bbs.feed_wifi_psk, sizeof(_p->bbs.feed_wifi_psk));
		def("feed_rss", _p->bbs.feed_rss_url, sizeof(_p->bbs.feed_rss_url));
#endif
	}

public:
	explicit BbsJson(NodePrefs *p) : _p(p) {}
};
#endif
