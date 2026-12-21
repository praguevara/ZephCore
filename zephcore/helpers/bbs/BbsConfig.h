/*
 * SPDX-License-Identifier: MIT
 * BbsConfig - pure configuration types and helpers for Repeater-native BBS.
 *
 * Host-tested, zero Zephyr dependencies so NodePrefs.h stays lightweight.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "../ZCommand.h"

namespace bbs {

enum AccessMode : uint8_t {
	ACCESS_OPEN = 0,
	ACCESS_READ_ONLY = 1,
	ACCESS_PRIVATE = 2,
};

enum Lang : uint8_t {
	LANG_ES = 0,
	LANG_EN = 1,
};

static constexpr size_t ADVERT_NAME_MAX = 31;
static constexpr size_t MOTD_MAX = 95;

constexpr unsigned SYNC_LINKS = 4;
constexpr size_t SYNC_LINK_HEX = 96;
constexpr uint16_t SYNC_INTERVAL_MIN = 15;
constexpr uint16_t SYNC_INTERVAL_MAX = 1440;
constexpr uint16_t SYNC_INTERVAL_DEFAULT = 180;

struct Config {
	uint8_t enabled;
	uint8_t announce;
	uint8_t sync_enabled;
	uint16_t sync_interval_min;
	char publication[33];
	uint8_t reset_pending;
	char sync_links[SYNC_LINKS][SYNC_LINK_HEX + 1];
	uint8_t access;
	uint8_t default_lang;
	char password[16];
	char motd[96];
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS
	uint8_t feeds_enabled;
	uint16_t feed_interval_min;
	char feed_wifi_ssid[33];
	char feed_wifi_psk[65];
	char feed_rss_url[96];
#endif
};

inline void init(Config& c)
{
	c.enabled = 0;
	c.announce = 0;
	c.sync_enabled = 0;
	c.sync_interval_min = SYNC_INTERVAL_DEFAULT;
	memset(c.publication, 0, sizeof(c.publication));
	c.reset_pending = 0;
	memset(c.sync_links, 0, sizeof(c.sync_links));
	c.access = ACCESS_OPEN;
	c.default_lang = LANG_ES;
	memset(c.password, 0, sizeof(c.password));
	memset(c.motd, 0, sizeof(c.motd));
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS
	c.feeds_enabled = 0;
	c.feed_interval_min = 60;
	memset(c.feed_wifi_ssid, 0, sizeof(c.feed_wifi_ssid));
	memset(c.feed_wifi_psk, 0, sizeof(c.feed_wifi_psk));
	memset(c.feed_rss_url, 0, sizeof(c.feed_rss_url));
#endif
}

inline void sanitize(Config& c)
{
	if (c.enabled > 1) {
		c.enabled = 0;
	}
	if (c.announce > 2) c.announce = 0;
	if (c.sync_enabled > 1) c.sync_enabled = 0;
	if (c.sync_interval_min < SYNC_INTERVAL_MIN || c.sync_interval_min > SYNC_INTERVAL_MAX) {
		c.sync_interval_min = SYNC_INTERVAL_DEFAULT;
	}
	for (auto& link : c.sync_links) link[SYNC_LINK_HEX] = 0;
	if (c.access > ACCESS_PRIVATE) {
		c.access = ACCESS_OPEN;
	}
	if (c.default_lang > LANG_EN) {
		c.default_lang = LANG_ES;
	}
	c.password[sizeof(c.password) - 1] = '\0';
	c.motd[sizeof(c.motd) - 1] = '\0';
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS
	if (c.feeds_enabled > 1) {
		c.feeds_enabled = 0;
	}
	if (c.feed_interval_min < 10) {
		c.feed_interval_min = 60;
	} else if (c.feed_interval_min > 1440) {
		c.feed_interval_min = 1440;
	}
	c.feed_wifi_ssid[sizeof(c.feed_wifi_ssid) - 1] = '\0';
	c.feed_wifi_psk[sizeof(c.feed_wifi_psk) - 1] = '\0';
	c.feed_rss_url[sizeof(c.feed_rss_url) - 1] = '\0';
#endif
}

inline bool parseAccess(const char* s, uint8_t& out)
{
	if (!s) {
		return false;
	}
	if (strcmp(s, "open") == 0) {
		out = ACCESS_OPEN;
		return true;
	}
	if (strcmp(s, "readonly") == 0 || strcmp(s, "ro") == 0) {
		out = ACCESS_READ_ONLY;
		return true;
	}
	if (strcmp(s, "private") == 0 || strcmp(s, "priv") == 0) {
		out = ACCESS_PRIVATE;
		return true;
	}
	return false;
}

inline const char* accessName(uint8_t a)
{
	switch (a) {
	case ACCESS_READ_ONLY:
		return "readonly";
	case ACCESS_PRIVATE:
		return "private";
	default:
		return "open";
	}
}

inline bool parseLang(const char* s, uint8_t& out)
{
	if (!s) {
		return false;
	}
	if (strcmp(s, "es") == 0 || strcmp(s, "ES") == 0) {
		out = LANG_ES;
		return true;
	}
	if (strcmp(s, "en") == 0 || strcmp(s, "EN") == 0) {
		out = LANG_EN;
		return true;
	}
	return false;
}

inline const char* langName(uint8_t lang)
{
	return lang == LANG_EN ? "en" : "es";
}

/* Derived advert name "<node_name> BBS" / " BBS [RO]" / " BBS [Priv]",
 * capped to min(cap - 1, ADVERT_NAME_MAX) while preserving the full suffix
 * and never splitting a UTF-8 codepoint inside node_name. */
inline size_t formatBbsName(const char* node_name, uint8_t access, char* out, size_t cap)
{
	if (!out || cap == 0) {
		return 0;
	}
	const char* suffix = " BBS";
	if (access == ACCESS_READ_ONLY) {
		suffix = " BBS [RO]";
	} else if (access == ACCESS_PRIVATE) {
		suffix = " BBS [Priv]";
	}

	const size_t max_total = (cap - 1 < ADVERT_NAME_MAX) ? (cap - 1) : ADVERT_NAME_MAX;
	const size_t suf_len = strlen(suffix);

	if (max_total <= suf_len) {
		const size_t n = zcmd::utf8Cut(suffix, max_total);
		memcpy(out, suffix, n);
		out[n] = '\0';
		return n;
	}

	const char* base = (node_name && node_name[0]) ? node_name : "Node";
	const size_t base_budget = max_total - suf_len;
	const size_t base_len = zcmd::utf8Cut(base, base_budget);

	memcpy(out, base, base_len);
	memcpy(out + base_len, suffix, suf_len);
	out[base_len + suf_len] = '\0';
	return base_len + suf_len;
}

/* Secondary BBS identity needs a first pubkey byte distinct from primary and
 * optional virtual room (and neither 0x00 nor 0xFF reserved hash bytes). */
inline bool isValidBbsHash(const uint8_t* primary_pub, const uint8_t* room_pub_or_null,
			   const uint8_t* bbs_pub)
{
	if (!primary_pub || !bbs_pub) {
		return false;
	}
	if (bbs_pub[0] == 0x00 || bbs_pub[0] == 0xFF) {
		return false;
	}
	if (bbs_pub[0] == primary_pub[0]) {
		return false;
	}
	if (room_pub_or_null && bbs_pub[0] == room_pub_or_null[0]) {
		return false;
	}
	return true;
}

enum class IdSource : uint8_t { Loaded, Created, Failed };

/* A persisted identity is used as it is, so users keep their contact. A new
 * one must pass isValidBbsHash() and be saved before it is used. */
template <typename Id, typename Load, typename Save, typename Make>
IdSource resolveIdentity(Id& id, Load load, Save save, Make make, const uint8_t* primary_pub,
			 const uint8_t* room_pub_or_null, int attempts = 64)
{
	if (load(id)) {
		return IdSource::Loaded;
	}
	for (int i = 0; i < attempts; i++) {
		Id candidate = make();
		if (!isValidBbsHash(primary_pub, room_pub_or_null, candidate.pub_key)) {
			continue;
		}
		if (!save(candidate)) {
			return IdSource::Failed;
		}
		id = candidate;
		return IdSource::Created;
	}
	return IdSource::Failed;
}

}  // namespace bbs
