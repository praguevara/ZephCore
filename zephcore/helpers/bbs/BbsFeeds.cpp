/*
 * SPDX-License-Identifier: MIT
 * BbsFeeds - zero-heap HTTP/HTTPS feed parsers and LoRa TEXT / @B1: formatters.
 */

#include "BbsFeeds.h"
#include "BbsConfig.h"
#include "BbsText.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>

namespace bbs {

namespace {

bool isStale(uint32_t updated_at, uint32_t now)
{
	return updated_at > 0 && now > updated_at && (now - updated_at) >= FEED_STALE_SECS;
}

const char* findSubstrRange(const char* hay, size_t hay_len, const char* needle)
{
	size_t nlen = strlen(needle);
	if (!hay || !needle || nlen == 0 || hay_len < nlen) {
		return nullptr;
	}
	for (size_t i = 0; i + nlen <= hay_len; i++) {
		if (hay[i] == needle[0] && memcmp(hay + i, needle, nlen) == 0) {
			return hay + i;
		}
	}
	return nullptr;
}

/* Parse decimal float (e.g. "-3.45", "18.7") scaled by 10 with rounding, no sscanf/strtod. */
bool parseScaled10(const char* p, const char* end, int32_t& out_x10)
{
	while (p < end && (*p == ' ' || *p == '\t' || *p == ':' || *p == '"')) p++;
	if (p >= end) return false;
	bool neg = false;
	if (*p == '-') {
		neg = true;
		p++;
	} else if (*p == '+') {
		p++;
	}
	if (p >= end || !isdigit((unsigned char)*p)) return false;

	int32_t whole = 0;
	while (p < end && isdigit((unsigned char)*p)) {
		whole = whole * 10 + (*p - '0');
		if (whole > 100000) whole = 100000;
		p++;
	}
	int32_t frac = 0;
	if (p < end && *p == '.') {
		p++;
		if (p < end && isdigit((unsigned char)*p)) {
			frac = *p - '0';
			p++;
			if (p < end && isdigit((unsigned char)*p) && *p >= '5' && frac < 9) {
				frac++;
			}
		}
	}
	int32_t val = whole * 10 + frac;
	out_x10 = neg ? -val : val;
	return true;
}

bool findJsonNumberX10(const char* obj, size_t obj_len, const char* key, int32_t& out_x10)
{
	char pat[48];
	snprintf(pat, sizeof(pat), "\"%s\"", key);
	const char* hit = findSubstrRange(obj, obj_len, pat);
	if (!hit) return false;
	const char* p = hit + strlen(pat);
	const char* end = obj + obj_len;
	while (p < end && (*p == ' ' || *p == '\t')) p++;
	if (p >= end || *p != ':') return false;
	p++;
	return parseScaled10(p, end, out_x10);
}

/* UTF-8 bytes of a code point a feed may show: none for a control character,
 * a surrogate or one out of range. */
size_t encodeUtf8(uint32_t cp, char* out)
{
	if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0) || (cp >= 0xD800 && cp < 0xE000) || cp > 0x10FFFF) {
		return 0;
	}
	if (cp < 0x80) {
		out[0] = (char)cp;
		return 1;
	}
	if (cp < 0x800) {
		out[0] = (char)(0xC0 | (cp >> 6));
		out[1] = (char)(0x80 | (cp & 0x3F));
		return 2;
	}
	if (cp < 0x10000) {
		out[0] = (char)(0xE0 | (cp >> 12));
		out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
		out[2] = (char)(0x80 | (cp & 0x3F));
		return 3;
	}
	out[0] = (char)(0xF0 | (cp >> 18));
	out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
	out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
	out[3] = (char)(0x80 | (cp & 0x3F));
	return 4;
}

/* The XML entity at p (named, &#NNN; or &#xHH;) as bytes in out[0, out_len);
 * returns the characters it takes, 0 when p holds none. */
size_t decodeEntity(const char* p, size_t rem, char* out, size_t& out_len)
{
	static constexpr struct {
		const char* name;
		char ch;
	} kNamed[] = {{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
	for (const auto& e : kNamed) {
		const size_t n = strlen(e.name);
		if (rem >= n && memcmp(p, e.name, n) == 0) {
			out[0] = e.ch;
			out_len = 1;
			return n;
		}
	}
	if (rem < 4 || p[1] != '#') return 0;
	const bool hex = (p[2] == 'x' || p[2] == 'X');
	size_t i = hex ? 3 : 2;
	uint32_t cp = 0;
	size_t digits = 0;
	for (; i < rem; i++, digits++) {
		const char c = p[i];
		int d = -1;
		if (c >= '0' && c <= '9') d = c - '0';
		else if (hex && c >= 'a' && c <= 'f') d = 10 + (c - 'a');
		else if (hex && c >= 'A' && c <= 'F') d = 10 + (c - 'A');
		if (d < 0) break;
		cp = cp > 0x10FFFF ? cp : cp * (hex ? 16u : 10u) + (uint32_t)d;
	}
	if (digits == 0 || i >= rem || p[i] != ';') return 0;
	out_len = encodeUtf8(cp, out);
	return i + 1;
}

void copyTrimmedClean(const char* src, size_t src_len, char* dst, size_t cap)
{
	if (!dst || cap == 0) return;
	dst[0] = '\0';
	if (!src || src_len == 0) return;

	size_t s = 0;
	size_t e = src_len;
	while (s < e && (unsigned char)src[s] <= ' ') s++;
	while (e > s && (unsigned char)src[e - 1] <= ' ') e--;

	/* Strip <![CDATA[ ... ]]> if present. */
	if (e - s >= 12 && memcmp(src + s, "<![CDATA[", 9) == 0 &&
	    memcmp(src + e - 3, "]]>", 3) == 0) {
		s += 9;
		e -= 3;
		while (s < e && (unsigned char)src[s] <= ' ') s++;
		while (e > s && (unsigned char)src[e - 1] <= ' ') e--;
	}

	size_t w = 0;
	bool prev_sp = false;
	for (size_t i = s; i < e; i++) {
		char ch[4] = {src[i]};
		size_t n = 1;
		if (src[i] == '&') {
			const size_t used = decodeEntity(src + i, e - i, ch, n);
			if (used > 0) i += used - 1;
		}
		if (n == 0) continue;
		if (n == 1) {
			const unsigned char c = (unsigned char)ch[0];
			if (c == '\r' || c == '\n' || c == '\t') {
				ch[0] = ' ';
			} else if (c < 0x20 || c == 0x7F) {
				continue;
			} else if (c == ':' || c == '|' || c == ';') {
				ch[0] = '-';
			}
			if (ch[0] == ' ') {
				if (prev_sp || w == 0) continue;
				prev_sp = true;
			} else {
				prev_sp = false;
			}
		} else {
			prev_sp = false;
		}
		if (w + n >= cap) break;
		memcpy(dst + w, ch, n);
		w += n;
	}
	w = utf8Whole(dst, w);
	while (w > 0 && dst[w - 1] == ' ') w--;
	dst[w] = '\0';
}

bool extractXmlTag(const char* xml, size_t len, const char* tag,
		   char* out, size_t cap, const char** next_pos = nullptr)
{
	char open1[32], open2[32], close_tag[32];
	snprintf(open1, sizeof(open1), "<%s>", tag);
	snprintf(open2, sizeof(open2), "<%s ", tag);
	snprintf(close_tag, sizeof(close_tag), "</%s>", tag);

	const char* start = findSubstrRange(xml, len, open1);
	size_t open_off = strlen(open1);
	const char* start2 = findSubstrRange(xml, len, open2);
	if (start2 && (!start || start2 < start)) {
		const char* gt = findSubstrRange(start2, (size_t)((xml + len) - start2), ">");
		if (gt) {
			start = start2;
			open_off = (size_t)(gt - start2) + 1;
		}
	}
	if (!start) return false;

	const char* val = start + open_off;
	const char* close = findSubstrRange(val, (size_t)((xml + len) - val), close_tag);
	if (!close) return false;

	copyTrimmedClean(val, (size_t)(close - val), out, cap);
	if (next_pos) *next_pos = close + strlen(close_tag);
	return true;
}

void stripTextBbs(char* out, size_t cap, int n)
{
	if (n < 0) n = 0;
	size_t len = ((size_t)n >= cap) ? (cap - 1) : (size_t)n;
	if (len > 150) len = 150;
	out[utf8Whole(out, len)] = '\0';
}

template <size_t N>
void terminate(char (&s)[N])
{
	s[N - 1] = '\0';
}

}  // namespace

void sanitize(FeedCache& c)
{
	c.weather.valid = c.weather.valid ? 1 : 0;
	terminate(c.weather.location);
	c.solar.valid = c.solar.valid ? 1 : 0;
	terminate(c.solar.xray);
	terminate(c.solar.band_80m_40m);
	terminate(c.solar.band_20m_17m);
	terminate(c.solar.band_15m_10m);
	c.rss.valid = c.rss.valid ? 1 : 0;
	if (c.rss.count > MAX_RSS_ITEMS) c.rss.count = MAX_RSS_ITEMS;
	terminate(c.rss.source);
	for (RssItem& it : c.rss.items) {
		terminate(it.title);
		terminate(it.pub_date);
	}
}

bool parseFeedInterval(const char* s, uint16_t& minutes)
{
	uint32_t v = 0;
	if (!parseU32(s, v) || v < 10 || v > 1440) return false;
	minutes = (uint16_t)v;
	return true;
}

bool parseHttpUrl(const char* url, ParsedUrl& out)
{
	memset(&out, 0, sizeof(out));
	if (!url) return false;

	const char* rest = nullptr;
	if (strncmp(url, "https://", 8) == 0) {
		out.tls = true;
		out.port = 443;
		rest = url + 8;
	} else if (strncmp(url, "http://", 7) == 0) {
		out.tls = false;
		out.port = 80;
		rest = url + 7;
	} else {
		return false;
	}

	if (!rest[0]) return false;
	for (const char* q = rest; *q; q++) {
		if ((unsigned char)*q <= ' ') return false;
	}

	const char* slash = strchr(rest, '/');
	const char* host_end = slash ? slash : (rest + strlen(rest));
	const char* colon = nullptr;
	for (const char* p = rest; p < host_end; p++) {
		if (*p == ':') {
			colon = p;
			break;
		}
	}

	const char* name_end = colon ? colon : host_end;
	size_t hlen = (size_t)(name_end - rest);
	if (hlen == 0 || hlen >= sizeof(out.host)) return false;
	memcpy(out.host, rest, hlen);
	out.host[hlen] = '\0';

	if (colon) {
		if (colon + 1 >= host_end) return false;
		uint32_t port = 0;
		for (const char* p = colon + 1; p < host_end; p++) {
			if (!isdigit((unsigned char)*p)) return false;
			port = port * 10 + (uint32_t)(*p - '0');
			if (port > 65535) return false;
		}
		if (port == 0) return false;
		out.port = (uint16_t)port;
	}

	if (slash) {
		if (strlen(slash) >= sizeof(out.path)) return false;
		snprintf(out.path, sizeof(out.path), "%s", slash);
	} else {
		snprintf(out.path, sizeof(out.path), "/");
	}
	return true;
}

bool httpBody(const char* buf, size_t len, size_t& body_off, size_t& body_len)
{
	static constexpr char kStatus[] = "HTTP/1.x 200";
	const size_t n = sizeof(kStatus) - 1;
	if (!buf || len <= n || memcmp(buf, "HTTP/1.", 7) != 0 || (buf[7] != '0' && buf[7] != '1') ||
	    memcmp(buf + 8, " 200", 4) != 0 || (buf[n] != ' ' && buf[n] != '\r' && buf[n] != '\n')) {
		return false;
	}
	const char* sep = findSubstrRange(buf, len, "\r\n\r\n");
	size_t skip = 4;
	if (!sep) {
		sep = findSubstrRange(buf, len, "\n\n");
		skip = 2;
	}
	if (!sep) return false;
	body_off = (size_t)(sep - buf) + skip;
	body_len = len - body_off;
	return body_len > 0;
}

bool parseOpenMeteoJson(const char* json, size_t len, uint32_t now, WeatherFeed& out)
{
	if (!json || len == 0) return false;

	const char* scope = json;
	size_t scope_len = len;
	const char* cur = findSubstrRange(json, len, "\"current\"");
	if (cur) {
		const char* brace = findSubstrRange(cur, (size_t)((json + len) - cur), "{");
		if (brace) {
			const char* close = findSubstrRange(brace, (size_t)((json + len) - brace), "}");
			scope = brace;
			scope_len = close ? (size_t)(close - brace + 1) : (size_t)((json + len) - brace);
		}
	}

	int32_t temp_x10 = 0;
	if (!findJsonNumberX10(scope, scope_len, "temperature_2m", temp_x10)) {
		return false;
	}

	int32_t hum_x10 = 0;
	int32_t wind_x10 = 0;
	int32_t code_x10 = 0;
	int32_t prec_x10 = 0;
	findJsonNumberX10(scope, scope_len, "relative_humidity_2m", hum_x10);
	findJsonNumberX10(scope, scope_len, "wind_speed_10m", wind_x10);
	findJsonNumberX10(scope, scope_len, "weather_code", code_x10);
	findJsonNumberX10(scope, scope_len, "precipitation_probability", prec_x10);

	if (temp_x10 < -900) temp_x10 = -900;
	if (temp_x10 > 800) temp_x10 = 800;
	int32_t hum = hum_x10 / 10;
	if (hum < 0) hum = 0;
	if (hum > 100) hum = 100;
	if (wind_x10 < 0) wind_x10 = 0;
	if (wind_x10 > 5000) wind_x10 = 5000;
	int32_t wmo = code_x10 / 10;
	if (wmo < 0 || wmo > 99) wmo = 0;
	int32_t prec = prec_x10 / 10;
	if (prec < 0) prec = 0;
	if (prec > 100) prec = 100;

	out.valid = 1;
	out.temp_c_x10 = (int16_t)temp_x10;
	out.humidity_pct = (uint8_t)hum;
	out.wind_kmh_x10 = (uint16_t)wind_x10;
	out.weather_code = (uint8_t)wmo;
	out.precip_prob = (uint8_t)prec;
	out.updated_at = now;
	return true;
}

bool parseHamQslXml(const char* xml, size_t len, uint32_t now, SolarFeed& out)
{
	if (!xml || len == 0) return false;

	char buf[16];
	SolarFeed tmp{};
	if (!extractXmlTag(xml, len, "solarflux", buf, sizeof(buf))) {
		return false;
	}
	tmp.sfi = (uint16_t)strtoul(buf, nullptr, 10);

	if (extractXmlTag(xml, len, "aindex", buf, sizeof(buf))) {
		uint32_t v = (uint32_t)strtoul(buf, nullptr, 10);
		tmp.a_index = (uint8_t)(v > 255 ? 255 : v);
	}
	if (extractXmlTag(xml, len, "kindex", buf, sizeof(buf))) {
		uint32_t v = (uint32_t)strtoul(buf, nullptr, 10);
		tmp.k_index = (uint8_t)(v > 9 ? 9 : v);
	}
	if (extractXmlTag(xml, len, "sunspots", buf, sizeof(buf))) {
		tmp.sunspots = (uint16_t)strtoul(buf, nullptr, 10);
	}
	extractXmlTag(xml, len, "xray", tmp.xray, sizeof(tmp.xray));

	struct BandTarget {
		const char* pat;
		char* dst;
		size_t cap;
	} targets[] = {
		{"name=\"80m-40m\" time=\"day\"", tmp.band_80m_40m, sizeof(tmp.band_80m_40m)},
		{"name=\"20m-17m\" time=\"day\"", tmp.band_20m_17m, sizeof(tmp.band_20m_17m)},
		{"name=\"15m-10m\" time=\"day\"", tmp.band_15m_10m, sizeof(tmp.band_15m_10m)},
	};
	for (const auto& t : targets) {
		const char* hit = findSubstrRange(xml, len, t.pat);
		if (!hit) continue;
		const char* gt = findSubstrRange(hit, (size_t)((xml + len) - hit), ">");
		if (!gt) continue;
		const char* close = findSubstrRange(gt + 1, (size_t)((xml + len) - (gt + 1)), "</band>");
		if (!close) continue;
		copyTrimmedClean(gt + 1, (size_t)(close - (gt + 1)), t.dst, t.cap);
	}

	tmp.valid = 1;
	tmp.updated_at = now;
	out = tmp;
	return true;
}

bool parseRssXml(const char* xml, size_t len, uint32_t now, RssFeed& out)
{
	if (!xml || len == 0) return false;

	RssFeed tmp{};
	const char* first_item = findSubstrRange(xml, len, "<item");
	const char* first_entry = findSubstrRange(xml, len, "<entry");
	bool is_atom = (!first_item && first_entry != nullptr);
	const char* item_open = is_atom ? "<entry" : "<item";
	const char* item_close = is_atom ? "</entry>" : "</item>";
	const char* first_block = is_atom ? first_entry : first_item;

	if (first_block) {
		extractXmlTag(xml, (size_t)(first_block - xml), "title",
			      tmp.source, sizeof(tmp.source));
	}
	if (!tmp.source[0]) {
		snprintf(tmp.source, sizeof(tmp.source), "RSS");
	}

	const char* cur = first_block;
	const char* end = xml + len;
	while (cur && cur < end && tmp.count < MAX_RSS_ITEMS) {
		const char* close = findSubstrRange(cur, (size_t)(end - cur), item_close);
		if (!close) break;
		size_t ilen = (size_t)(close - cur);
		RssItem& it = tmp.items[tmp.count];
		if (extractXmlTag(cur, ilen, "title", it.title, sizeof(it.title)) && it.title[0]) {
			if (!extractXmlTag(cur, ilen, is_atom ? "updated" : "pubDate",
					   it.pub_date, sizeof(it.pub_date))) {
				it.pub_date[0] = '\0';
			}
			tmp.count++;
		}
		const char* after = close + strlen(item_close);
		cur = findSubstrRange(after, (size_t)(end - after), item_open);
	}

	if (tmp.count == 0) return false;
	tmp.valid = 1;
	tmp.updated_at = now;
	out = tmp;
	return true;
}

const char* wmoCodeText(uint8_t code, uint8_t lang)
{
	bool en = (lang == LANG_EN);
	if (code == 0) return en ? "Clear" : "Despejado";
	if (code <= 3) return en ? "Cloudy" : "Nublado";
	if (code == 45 || code == 48) return en ? "Fog" : "Niebla";
	if (code <= 67 || (code >= 80 && code <= 82)) return en ? "Rain" : "Lluvia";
	if ((code >= 71 && code <= 77) || code == 85 || code == 86) return en ? "Snow" : "Nieve";
	if (code >= 95) return en ? "Storm" : "Tormenta";
	return en ? "Mixed" : "Variable";
}

void formatFeedsSummaryText(const FeedCache& c, uint8_t lang, uint32_t now,
			    char* out, size_t cap)
{
	if (!out || cap == 0) return;
	bool en = (lang == LANG_EN);
	char wx[48], sol[48], rss[48];

	if (c.weather.valid) {
		int t = c.weather.temp_c_x10;
		snprintf(wx, sizeof(wx), "%s%d.%dC %s%s",
			 (t < 0 && t > -10) ? "-" : "", t / 10, (t < 0 ? -t : t) % 10,
			 wmoCodeText(c.weather.weather_code, lang),
			 isStale(c.weather.updated_at, now) ? "*" : "");
	} else {
		snprintf(wx, sizeof(wx), en ? "none" : "n/d");
	}

	if (c.solar.valid) {
		snprintf(sol, sizeof(sol), "SFI:%u A:%u K:%u%s",
			 (unsigned)c.solar.sfi, (unsigned)c.solar.a_index,
			 (unsigned)c.solar.k_index,
			 isStale(c.solar.updated_at, now) ? "*" : "");
	} else {
		snprintf(sol, sizeof(sol), en ? "none" : "n/d");
	}

	if (c.rss.valid && c.rss.count > 0) {
		char title[29];
		copyText(c.rss.items[0].title, title, sizeof(title));
		snprintf(rss, sizeof(rss), "%s%s", title, isStale(c.rss.updated_at, now) ? "*" : "");
	} else {
		snprintf(rss, sizeof(rss), en ? "none" : "n/d");
	}

	int n = snprintf(out, cap,
			 "[Feeds]\nWx: %s\nSol: %s\nNews: %s\n(/weather /solar /news)",
			 wx, sol, rss);
	stripTextBbs(out, cap, n);
}

void formatWeatherText(const WeatherFeed& w, uint8_t lang, uint32_t now,
		       char* out, size_t cap)
{
	if (!out || cap == 0) return;
	bool en = (lang == LANG_EN);
	if (!w.valid) {
		int n = snprintf(out, cap, en ? "No weather cached yet." : "Sin datos de clima aun.");
		stripTextBbs(out, cap, n);
		return;
	}
	int t = w.temp_c_x10;
	int wd = w.wind_kmh_x10;
	int n = snprintf(out, cap,
			 "[%s%s]\n%s%d.%dC %s\n%s:%u%% %s:%d.%dkm/h\nRain:%u%%",
			 w.location[0] ? w.location : (en ? "Weather" : "Clima"),
			 isStale(w.updated_at, now) ? " [OLD]" : "",
			 (t < 0 && t > -10) ? "-" : "", t / 10, (t < 0 ? -t : t) % 10,
			 wmoCodeText(w.weather_code, lang),
			 en ? "Hum" : "Hum", (unsigned)w.humidity_pct,
			 en ? "Wind" : "Viento", wd / 10, wd % 10,
			 (unsigned)w.precip_prob);
	stripTextBbs(out, cap, n);
}

void formatSolarText(const SolarFeed& s, uint8_t lang, uint32_t now,
		     char* out, size_t cap)
{
	if (!out || cap == 0) return;
	bool en = (lang == LANG_EN);
	if (!s.valid) {
		int n = snprintf(out, cap, en ? "No solar data cached yet." : "Sin datos solares aun.");
		stripTextBbs(out, cap, n);
		return;
	}
	int n = snprintf(out, cap,
			 "[Solar%s] SFI:%u SN:%u\nA:%u K:%u X:%s\n80-40:%s 20-17:%s\n15-10:%s",
			 isStale(s.updated_at, now) ? "*" : "",
			 (unsigned)s.sfi, (unsigned)s.sunspots,
			 (unsigned)s.a_index, (unsigned)s.k_index,
			 s.xray[0] ? s.xray : "-",
			 s.band_80m_40m[0] ? s.band_80m_40m : "-",
			 s.band_20m_17m[0] ? s.band_20m_17m : "-",
			 s.band_15m_10m[0] ? s.band_15m_10m : "-");
	stripTextBbs(out, cap, n);
}

static int newsPage(const RssFeed& r, uint32_t page, int& total_pages)
{
	total_pages = (r.count + 1) / 2;
	if (total_pages < 1) total_pages = 1;
	if (page < 1) return 1;
	return page > (uint32_t)total_pages ? total_pages : (int)page;
}

int formatNewsText(const RssFeed& r, uint8_t lang, uint32_t now, uint32_t req_page,
		   char* out, size_t cap, int& total_pages)
{
	total_pages = 1;
	if (!out || cap == 0) return 1;
	bool en = (lang == LANG_EN);
	if (!r.valid || r.count == 0) {
		int n = snprintf(out, cap, en ? "No RSS news cached yet." : "Sin noticias RSS aun.");
		stripTextBbs(out, cap, n);
		return 1;
	}
	const int page = newsPage(r, req_page, total_pages);

	int start = (page - 1) * 2;
	char l1[52] = "", l2[52] = "", title[45];
	copyText(r.items[start].title, title, sizeof(title));
	snprintf(l1, sizeof(l1), "%d. %s", start + 1, title);
	if (start + 1 < r.count) {
		copyText(r.items[start + 1].title, title, sizeof(title));
		snprintf(l2, sizeof(l2), "\n%d. %s", start + 2, title);
	}
	int n = snprintf(out, cap, "[%s %d/%d%s]\n%s%s",
			 r.source[0] ? r.source : "News",
			 page, total_pages,
			 isStale(r.updated_at, now) ? "*" : "",
			 l1, l2);
	stripTextBbs(out, cap, n);
	return page;
}

void formatFeedsSummaryB1(const FeedCache& c, uint32_t now, char* out, size_t cap)
{
	if (!out || cap == 0) return;
	snprintf(out, cap,
		 "wx=%u;wx_old=%u;sol=%u;sol_old=%u;rss=%u;rss_n=%u;rss_old=%u;verified=0",
		 (unsigned)c.weather.valid,
		 (unsigned)isStale(c.weather.updated_at, now),
		 (unsigned)c.solar.valid,
		 (unsigned)isStale(c.solar.updated_at, now),
		 (unsigned)c.rss.valid,
		 (unsigned)c.rss.count,
		 (unsigned)isStale(c.rss.updated_at, now));
}

void formatWeatherB1(const WeatherFeed& w, uint32_t now, char* out, size_t cap)
{
	if (!out || cap == 0) return;
	if (!w.valid) {
		snprintf(out, cap, "valid=0");
		return;
	}
	snprintf(out, cap,
		 "valid=1;old=%u;t=%d;hum=%u;wind=%u;wmo=%u;prec=%u;ts=%u;loc=%s",
		 (unsigned)isStale(w.updated_at, now),
		 (int)w.temp_c_x10, (unsigned)w.humidity_pct,
		 (unsigned)w.wind_kmh_x10, (unsigned)w.weather_code,
		 (unsigned)w.precip_prob, (unsigned)w.updated_at,
		 w.location[0] ? w.location : "Node");
}

void formatSolarB1(const SolarFeed& s, uint32_t now, char* out, size_t cap)
{
	if (!out || cap == 0) return;
	if (!s.valid) {
		snprintf(out, cap, "valid=0");
		return;
	}
	snprintf(out, cap,
		 "valid=1;old=%u;sfi=%u;sn=%u;a=%u;k=%u;x=%s;b80=%s;b20=%s;b15=%s;ts=%u",
		 (unsigned)isStale(s.updated_at, now),
		 (unsigned)s.sfi, (unsigned)s.sunspots,
		 (unsigned)s.a_index, (unsigned)s.k_index,
		 s.xray[0] ? s.xray : "-",
		 s.band_80m_40m[0] ? s.band_80m_40m : "-",
		 s.band_20m_17m[0] ? s.band_20m_17m : "-",
		 s.band_15m_10m[0] ? s.band_15m_10m : "-",
		 (unsigned)s.updated_at);
}

int formatNewsB1(const RssFeed& r, uint32_t now, uint32_t req_page,
		 char* out, size_t cap, int& total_pages)
{
	total_pages = 1;
	if (!out || cap == 0) return 1;
	if (!r.valid || r.count == 0) {
		snprintf(out, cap, "empty");
		return 1;
	}
	const int page = newsPage(r, req_page, total_pages);

	int start = (page - 1) * 2;
	size_t used = 0;
	int n = snprintf(out, cap, "src=%s;old=%u;",
			 r.source[0] ? r.source : "RSS",
			 (unsigned)isStale(r.updated_at, now));
	if (n > 0) used = (size_t)n;
	for (int i = 0; i < 2 && (start + i) < r.count; i++) {
		char item[64], title[41];
		copyText(r.items[start + i].title, title, sizeof(title));
		int l = snprintf(item, sizeof(item), "%s%d:%s", i ? "|" : "", start + i + 1, title);
		if (l > 0 && used + (size_t)l < cap) {
			memcpy(out + used, item, (size_t)l);
			used += (size_t)l;
		}
	}
	out[used < cap ? used : (cap - 1)] = '\0';
	return page;
}

}  // namespace bbs
