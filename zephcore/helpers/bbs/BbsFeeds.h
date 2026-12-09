/*
 * SPDX-License-Identifier: MIT
 * BbsFeeds - zero-heap HTTP/HTTPS feed parsers (Open-Meteo JSON, HamQSL XML,
 * RSS/Atom XML) and LoRa TEXT / @B1: formatters for ZephCore Repeater BBS.
 *
 * Host-tested, zero Zephyr dependencies, zero heap allocations.
 */

#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace bbs {

static constexpr size_t MAX_RSS_ITEMS = 6;
static constexpr uint32_t FEED_STALE_SECS = 6U * 3600U;

struct WeatherFeed {
	uint8_t valid;
	uint8_t humidity_pct;
	uint8_t weather_code;
	uint8_t precip_prob;
	int16_t temp_c_x10;
	uint16_t wind_kmh_x10;
	uint32_t updated_at;
	char location[24];
};

struct SolarFeed {
	uint8_t valid;
	uint8_t a_index;
	uint8_t k_index;
	uint8_t reserved;
	uint16_t sfi;
	uint16_t sunspots;
	uint32_t updated_at;
	char xray[8];
	char band_80m_40m[10];
	char band_20m_17m[10];
	char band_15m_10m[10];
};

struct RssItem {
	char title[64];
	char pub_date[20];
};

struct RssFeed {
	uint8_t valid;
	uint8_t count;
	uint16_t reserved;
	uint32_t updated_at;
	char source[24];
	RssItem items[MAX_RSS_ITEMS];
};

struct FeedCache {
	WeatherFeed weather;
	SolarFeed solar;
	RssFeed rss;

	void clear() { memset(this, 0, sizeof(*this)); }
};

/* Bounds what a cache read from flash can make the formatters read: valid flags
 * 0/1, the RSS count within MAX_RSS_ITEMS, every string NUL-terminated. */
void sanitize(FeedCache& c);

struct ParsedUrl {
	bool tls;
	uint16_t port;
	char host[64];
	char path[128];
};

/* Who runs the WiFi station for the feeds: nobody yet (Idle), the feeds about to
 * start it with their own network (Start) or already running it (Owned), or the
 * uplink, which started it first (Shared): then the feeds only use it. */
enum class StationUse : uint8_t { Idle, Start, Owned, Shared };

inline StationUse stationUse(bool enabled, bool has_ssid, bool started, bool owned)
{
	if (owned) return StationUse::Owned;
	if (started) return StationUse::Shared;
	return (enabled && has_ssid) ? StationUse::Start : StationUse::Idle;
}

/* Minutes between polls, 10..1440, as digits only. */
bool parseFeedInterval(const char* s, uint16_t& minutes);
bool parseHttpUrl(const char* url, ParsedUrl& out);
/* Where the body of the HTTP response in buf[0, len) starts and how long it is:
 * false unless the status line is HTTP/1.0 or HTTP/1.1 with code 200 and a blank
 * line ends the headers. */
bool httpBody(const char* buf, size_t len, size_t& body_off, size_t& body_len);
bool parseOpenMeteoJson(const char* json, size_t len, uint32_t now, WeatherFeed& out);
bool parseHamQslXml(const char* xml, size_t len, uint32_t now, SolarFeed& out);
bool parseRssXml(const char* xml, size_t len, uint32_t now, RssFeed& out);

const char* wmoCodeText(uint8_t code, uint8_t lang);

void formatFeedsSummaryText(const FeedCache& c, uint8_t lang, uint32_t now,
			    char* out, size_t cap);
void formatWeatherText(const WeatherFeed& w, uint8_t lang, uint32_t now,
		       char* out, size_t cap);
void formatSolarText(const SolarFeed& s, uint8_t lang, uint32_t now,
		     char* out, size_t cap);
/* Both clamp page to 1..total_pages and return the page they wrote. */
int formatNewsText(const RssFeed& r, uint8_t lang, uint32_t now, uint32_t page,
		   char* out, size_t cap, int& total_pages);

void formatFeedsSummaryB1(const FeedCache& c, uint32_t now, char* out, size_t cap);
void formatWeatherB1(const WeatherFeed& w, uint32_t now, char* out, size_t cap);
void formatSolarB1(const SolarFeed& s, uint32_t now, char* out, size_t cap);
int formatNewsB1(const RssFeed& r, uint32_t now, uint32_t page,
		 char* out, size_t cap, int& total_pages);

}  // namespace bbs
