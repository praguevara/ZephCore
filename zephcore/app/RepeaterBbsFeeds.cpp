/*
 * SPDX-License-Identifier: MIT
 * RepeaterBbsFeeds - autonomous low-priority WiFi HTTP/HTTPS feeds worker
 * (Open-Meteo weather, HamQSL solar, RSS/Atom) for Repeater-native BBS.
 */

#include "RepeaterMesh.h"

#include <ZephyrWiFiStation.h>
#include <helpers/bbs/BbsFeeds.h>
#include <helpers/bbs/BbsText.h>
#include <helpers/TxtDataHelpers.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/net_ip.h>
#include <zephyr/net/net_mgmt.h>
#include <zephyr/net/wifi_mgmt.h>
#include <zephyr/net/socket.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/timeutil.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

LOG_MODULE_REGISTER(zephcore_bbs_feeds, CONFIG_ZEPHCORE_MAIN_LOG_LEVEL);

/* The TLS handshake runs on this thread (zsock_connect). */
#define FEEDS_STACK_SIZE 8192
/* Status line, headers and body share it; the body is cut where it fills up. */
#define FEEDS_HTTP_BUF_SIZE 4096
#define FEEDS_SOCK_TIMEOUT_SEC 10

namespace {

K_THREAD_STACK_DEFINE(s_feeds_stack, FEEDS_STACK_SIZE);
static struct k_thread s_feeds_thread;
static K_SEM_DEFINE(s_feeds_sync_sem, 0, 1);
static K_MUTEX_DEFINE(s_feeds_lock);

static bool s_worker_started;
static bool s_station_pending;
static bool s_own_station;
static bool s_creds_changed;
static RepeaterMesh *s_feeds_mesh;
static bool s_feeds_enabled;
static uint16_t s_interval_min = 60;
static double s_lat;
static double s_lon;
/* The station reads s_ssid/s_psk on the system work queue; they change only
 * there or before the station starts. s_next_* are staged under s_feeds_lock. */
static char s_ssid[33];
static char s_psk[65];
static char s_next_ssid[33];
static char s_next_psk[65];
static char s_rss_url[96];

static bool s_pending_wx_valid;
static bbs::WeatherFeed s_pending_wx;
static bool s_pending_sol_valid;
static bbs::SolarFeed s_pending_sol;
static bool s_pending_rss_valid;
static bbs::RssFeed s_pending_rss;
static atomic_t s_sntp_ts;
static uint32_t s_last_sync_ts;  /* main thread */
static int s_last_err;

/* Single static HTTP response buffer in BSS — zero heap allocation. */
static char s_http_buf[FEEDS_HTTP_BUF_SIZE];

/* Runs on the WiFi thread; the clock and the time-sync module are set on the
 * main thread, as for the uplink's SNTP. */
static void feeds_sntp_cb(uint32_t unix_ts)
{
	atomic_set(&s_sntp_ts, (atomic_val_t)unix_ts);
	if (s_feeds_mesh) {
		s_feeds_mesh->notifyWake();
	}
}

static bool httpGetBody(const char *url, char *body_out, size_t body_cap, size_t &body_len)
{
	body_len = 0;
	if (!url || !url[0] || !body_out || body_cap < 2) {
		return false;
	}

	bbs::ParsedUrl pu;
	if (!bbs::parseHttpUrl(url, pu)) {
		return false;
	}

	char port_str[8];
	snprintf(port_str, sizeof(port_str), "%u", (unsigned)pu.port);

	struct zsock_addrinfo hints{};
	hints.ai_family = NET_AF_INET;
	hints.ai_socktype = NET_SOCK_STREAM;
	struct zsock_addrinfo *res = nullptr;
	int rc = zsock_getaddrinfo(pu.host, port_str, &hints, &res);
	if (rc != 0 || !res) {
		LOG_WRN("feeds: DNS failed for %s (%d)", pu.host, rc);
		return false;
	}

	int proto = (pu.tls && IS_ENABLED(CONFIG_NET_SOCKETS_SOCKOPT_TLS))
		? NET_IPPROTO_TLS_1_2 : NET_IPPROTO_TCP;
	int sock = zsock_socket(res->ai_family, res->ai_socktype, proto);
	if (sock < 0) {
		zsock_freeaddrinfo(res);
		return false;
	}

	struct timeval tv{};
	tv.tv_sec = FEEDS_SOCK_TIMEOUT_SEC;
	zsock_setsockopt(sock, ZSOCK_SOL_SOCKET, ZSOCK_SO_RCVTIMEO, &tv, sizeof(tv));
	zsock_setsockopt(sock, ZSOCK_SOL_SOCKET, ZSOCK_SO_SNDTIMEO, &tv, sizeof(tv));

	if (proto == NET_IPPROTO_TLS_1_2) {
		/* No CA store on the node: encrypted, server not authenticated (ztc ADR 0032). */
		int verify = ZSOCK_TLS_PEER_VERIFY_NONE;
		zsock_setsockopt(sock, ZSOCK_SOL_TLS, ZSOCK_TLS_PEER_VERIFY, &verify, sizeof(verify));
		zsock_setsockopt(sock, ZSOCK_SOL_TLS, ZSOCK_TLS_HOSTNAME, pu.host, strlen(pu.host));
	}

	rc = zsock_connect(sock, res->ai_addr, res->ai_addrlen);
	zsock_freeaddrinfo(res);
	if (rc < 0) {
		LOG_WRN("feeds: connect %s failed (%d)", pu.host, rc);
		zsock_close(sock);
		return false;
	}

	char req[256];
	int rlen = snprintf(req, sizeof(req),
			    "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: ZephCore-BBS/1.0\r\nConnection: close\r\n\r\n",
			    pu.path, pu.host);
	if (rlen <= 0 || (size_t)rlen >= sizeof(req)) {
		zsock_close(sock);
		return false;
	}

	size_t sent = 0;
	while (sent < (size_t)rlen) {
		ssize_t w = zsock_send(sock, req + sent, (size_t)rlen - sent, 0);
		if (w <= 0) {
			zsock_close(sock);
			return false;
		}
		sent += (size_t)w;
	}

	size_t total = 0;
	while (total + 1 < body_cap) {
		ssize_t n = zsock_recv(sock, body_out + total, body_cap - 1 - total, 0);
		if (n <= 0) {
			break;
		}
		total += (size_t)n;
	}
	zsock_close(sock);
	body_out[total] = '\0';

	size_t off = 0;
	size_t blen = 0;
	if (!bbs::httpBody(body_out, total, off, blen)) {
		LOG_WRN("feeds: no HTTP 200 body from %s", pu.host);
		return false;
	}
	memmove(body_out, body_out + off, blen);
	body_out[blen] = '\0';
	body_len = blen;
	return true;
}

static void pollOnce()
{
	k_mutex_lock(&s_feeds_lock, K_FOREVER);
	bool enabled = s_feeds_enabled;
	double lat = s_lat;
	double lon = s_lon;
	char rss_url[96];
	snprintf(rss_url, sizeof(rss_url), "%s", s_rss_url);
	k_mutex_unlock(&s_feeds_lock);

	if (!enabled || !zc_wifi_station_is_connected()) {
		return;
	}

	int errs = 0;
	bool got_wx = false, got_sol = false, got_rss = false;
	bbs::WeatherFeed wf{};
	bbs::SolarFeed sf{};
	bbs::RssFeed rf{};

	if (lat != 0.0 || lon != 0.0) {
		char wx_url[192];
		snprintf(wx_url, sizeof(wx_url),
			 "%s://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
			 "&current=temperature_2m,relative_humidity_2m,wind_speed_10m,weather_code,precipitation_probability",
			 IS_ENABLED(CONFIG_NET_SOCKETS_SOCKOPT_TLS) ? "https" : "http",
			 lat, lon);
		size_t blen = 0;
		got_wx = httpGetBody(wx_url, s_http_buf, sizeof(s_http_buf), blen) &&
			 bbs::parseOpenMeteoJson(s_http_buf, blen, 0, wf);
		errs += got_wx ? 0 : 1;
	}

	{
		const char *sol_url = IS_ENABLED(CONFIG_NET_SOCKETS_SOCKOPT_TLS)
			? "https://www.hamqsl.com/solarxml.php"
			: "http://www.hamqsl.com/solarxml.php";
		size_t blen = 0;
		got_sol = httpGetBody(sol_url, s_http_buf, sizeof(s_http_buf), blen) &&
			  bbs::parseHamQslXml(s_http_buf, blen, 0, sf);
		errs += got_sol ? 0 : 1;
	}

	if (rss_url[0]) {
		size_t blen = 0;
		got_rss = httpGetBody(rss_url, s_http_buf, sizeof(s_http_buf), blen) &&
			  bbs::parseRssXml(s_http_buf, blen, 0, rf);
		errs += got_rss ? 0 : 1;
	}

	/* One hand-over per poll, so the main thread writes the cache once. */
	k_mutex_lock(&s_feeds_lock, K_FOREVER);
	if (got_wx) {
		s_pending_wx = wf;
		s_pending_wx_valid = true;
	}
	if (got_sol) {
		s_pending_sol = sf;
		s_pending_sol_valid = true;
	}
	if (got_rss) {
		s_pending_rss = rf;
		s_pending_rss_valid = true;
	}
	s_last_err = errs;
	k_mutex_unlock(&s_feeds_lock);

	if ((got_wx || got_sol || got_rss) && s_feeds_mesh) {
		s_feeds_mesh->notifyWake();
	}
}

static struct net_mgmt_event_callback s_link_cb;

/* A (re)connected link ends the worker's interval wait. */
static void linkEventFn(struct net_mgmt_event_callback *cb, uint64_t event, struct net_if *iface)
{
	ARG_UNUSED(cb);
	ARG_UNUSED(event);
	ARG_UNUSED(iface);
	k_sem_give(&s_feeds_sync_sem);
}

static void feedsWorkerFn(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);

	/* Polls once the link is ready (DHCP and SNTP done), then every interval, on
	 * mc.bbs.feed.sync, and as soon as the link is ready again after a reconnect. */
	for (;;) {
		k_event_wait(&g_wifi_events, WIFI_READY_BIT, false, K_FOREVER);
		k_sem_reset(&s_feeds_sync_sem);
		pollOnce();
		k_mutex_lock(&s_feeds_lock, K_FOREVER);
		uint32_t wait_min = s_interval_min ? s_interval_min : 60;
		k_mutex_unlock(&s_feeds_lock);
		k_sem_take(&s_feeds_sync_sem, K_SECONDS(wait_min * 60U));
	}
}

static void takeStagedCreds()
{
	k_mutex_lock(&s_feeds_lock, K_FOREVER);
	memcpy(s_ssid, s_next_ssid, sizeof(s_ssid));
	memcpy(s_psk, s_next_psk, sizeof(s_psk));
	k_mutex_unlock(&s_feeds_lock);
}

/* On the system work queue, where the station reads the credentials. */
static void credsWorkFn(struct k_work *work)
{
	ARG_UNUSED(work);
	takeStagedCreds();
	zc_wifi_station_reconnect();
}

static K_WORK_DEFINE(s_creds_work, credsWorkFn);

/* Runs on the main thread from the loop, after begin() has started the uplink,
 * so a station the uplink uses is already started and is only shared. */
void applyStation()
{
	const bbs::StationUse use = bbs::stationUse(s_feeds_enabled, s_next_ssid[0] != '\0',
						     zc_wifi_station_is_started(), s_own_station);

	if (use == bbs::StationUse::Start) {
		takeStagedCreds();
		zc_wifi_station_start(s_ssid, s_psk, feeds_sntp_cb, true);
		/* The feeds keep no session open: the link alone gates light sleep. */
		zc_wifi_station_session_up(true);
		s_own_station = true;
	} else if (use == bbs::StationUse::Owned && s_creds_changed) {
		k_work_submit(&s_creds_work);
	}
	s_creds_changed = false;

	if (!s_feeds_enabled || use == bbs::StationUse::Idle) {
		return;
	}
	if (!s_worker_started) {
		s_worker_started = true;
		net_mgmt_init_event_callback(&s_link_cb, linkEventFn, NET_EVENT_WIFI_CONNECT_RESULT);
		net_mgmt_add_event_callback(&s_link_cb);
		k_thread_create(&s_feeds_thread, s_feeds_stack,
				K_THREAD_STACK_SIZEOF(s_feeds_stack),
				feedsWorkerFn, NULL, NULL, NULL,
				K_LOWEST_APPLICATION_THREAD_PRIO, 0, K_NO_WAIT);
		k_thread_name_set(&s_feeds_thread, "bbs_feeds");
	} else {
		k_sem_give(&s_feeds_sync_sem);
	}
}

}  // namespace

void RepeaterMesh::bbsFeedsBegin()
{
	k_mutex_lock(&s_feeds_lock, K_FOREVER);
	s_feeds_mesh = this;
	s_feeds_enabled = (_bbs_running && _prefs.bbs.enabled != 0 && _prefs.bbs.feeds_enabled != 0);
	s_interval_min = _prefs.bbs.feed_interval_min;
	s_lat = _prefs.node_lat;
	s_lon = _prefs.node_lon;
	if (strcmp(s_next_ssid, _prefs.bbs.feed_wifi_ssid) != 0 ||
	    strcmp(s_next_psk, _prefs.bbs.feed_wifi_psk) != 0) {
		s_creds_changed = true;
	}
	snprintf(s_next_ssid, sizeof(s_next_ssid), "%s", _prefs.bbs.feed_wifi_ssid);
	snprintf(s_next_psk, sizeof(s_next_psk), "%s", _prefs.bbs.feed_wifi_psk);
	snprintf(s_rss_url, sizeof(s_rss_url), "%s", _prefs.bbs.feed_rss_url);
	k_mutex_unlock(&s_feeds_lock);

	s_station_pending = true;
	notifyWake();
}

bool RepeaterMesh::bbsFeedsWifiShared() const
{
	return zc_wifi_station_is_started() && !s_own_station;
}

void RepeaterMesh::bbsFeedsDrain()
{
	if (s_station_pending) {
		s_station_pending = false;
		applyStation();
	}

	bool do_wx = false, do_sol = false, do_rss = false;
	bbs::WeatherFeed wf{};
	bbs::SolarFeed sf{};
	bbs::RssFeed rf{};

	k_mutex_lock(&s_feeds_lock, K_FOREVER);
	if (s_pending_wx_valid) {
		wf = s_pending_wx;
		s_pending_wx_valid = false;
		do_wx = true;
	}
	if (s_pending_sol_valid) {
		sf = s_pending_sol;
		s_pending_sol_valid = false;
		do_sol = true;
	}
	if (s_pending_rss_valid) {
		rf = s_pending_rss;
		s_pending_rss_valid = false;
		do_rss = true;
	}
	k_mutex_unlock(&s_feeds_lock);

	const uint32_t sntp_ts = (uint32_t)atomic_set(&s_sntp_ts, 0);
	if (sntp_ts) {
		getRTCClock()->setCurrentTime(sntp_ts);
		_timesync.noteManualSync((uint32_t)(k_uptime_get() / 1000));
	}
	const uint32_t now = getRTCClock()->getCurrentTime();
	if (do_wx || do_sol || do_rss) {
		s_last_sync_ts = now;
	}
	wf.updated_at = now;
	sf.updated_at = now;
	rf.updated_at = now;
	if (do_wx) {
		bbs::copyValueField(_prefs.node_name, wf.location, sizeof(wf.location));
	}
	if (do_wx || do_sol || do_rss) {
		_bbs_store.updateFeeds(do_wx ? &wf : nullptr, do_sol ? &sf : nullptr, do_rss ? &rf : nullptr);
	}
}

bool RepeaterMesh::bbsFeedsTriggerSync()
{
	if (!s_worker_started || !_prefs.bbs.feeds_enabled) {
		return false;
	}
	k_sem_give(&s_feeds_sync_sem);
	return true;
}

void RepeaterMesh::bbsFeedsFormatStatus(char *out, size_t cap) const
{
	const bbs::FeedCache &fc = _bbs_store.feeds();
	k_mutex_lock(&s_feeds_lock, K_FOREVER);
	const int last_err = s_last_err;
	k_mutex_unlock(&s_feeds_lock);
	snprintf(out, cap, "> feeds=%s wifi=%s%s wx=%u sol=%u rss=%u last=%u err=%d tls=unverified",
		 _prefs.bbs.feeds_enabled ? "on" : "off",
		 zc_wifi_station_is_connected() ? "up" : "down",
		 bbsFeedsWifiShared() ? "(uplink)" : "",
		 (unsigned)fc.weather.valid,
		 (unsigned)fc.solar.valid,
		 (unsigned)fc.rss.count,
		 (unsigned)s_last_sync_ts,
		 last_err);
}

bool RepeaterMesh::bbsFeedsHandleCommand(bool get, const char *name, const char *val, char *reply,
					 size_t cap)
{
	if (strcmp(name, "feeds") != 0 && strncmp(name, "feed.", 5) != 0) {
		return false;
	}
	if (get) {
		if (strcmp(name, "feeds") == 0 && *val == '\0') {
			snprintf(reply, cap, "> %s", _prefs.bbs.feeds_enabled ? "on" : "off");
		} else if (strcmp(name, "feed.interval") == 0 && *val == '\0') {
			snprintf(reply, cap, "> %u min", (unsigned)_prefs.bbs.feed_interval_min);
		} else if (strcmp(name, "feed.ssid") == 0 && *val == '\0') {
			snprintf(reply, cap, "> %s",
				 _prefs.bbs.feed_wifi_ssid[0] ? _prefs.bbs.feed_wifi_ssid : "(none)");
		} else if (strcmp(name, "feed.psk") == 0 && *val == '\0') {
			snprintf(reply, cap, "> %s",
				 _prefs.bbs.feed_wifi_psk[0] ? "(set)" : "(none)");
		} else if (strcmp(name, "feed.rss") == 0 && *val == '\0') {
			snprintf(reply, cap, "> %s",
				 _prefs.bbs.feed_rss_url[0] ? _prefs.bbs.feed_rss_url : "(none)");
		} else if (strcmp(name, "feed.status") == 0 && *val == '\0') {
			bbsFeedsFormatStatus(reply, cap);
		} else {
			snprintf(reply, cap, "Error: unknown command %s", name);
		}
		return true;
	}

	if ((strcmp(name, "feed.ssid") == 0 || strcmp(name, "feed.psk") == 0) && bbsFeedsWifiShared()) {
		snprintf(reply, cap, "Error: WiFi is run by the uplink, set uplink.wifi.*");
		return true;
	}

	if (strcmp(name, "feeds") == 0) {
		uint8_t en = 0;
		if (!zcmd::parseOnOff(val, en)) {
			snprintf(reply, cap, "Error: expected on|off|1|0");
			return true;
		}
		_prefs.bbs.feeds_enabled = en;
		if (!savePrefs()) {
			snprintf(reply, cap, "Error: failed to save prefs");
			return true;
		}
		bbsFeedsBegin();
		snprintf(reply, cap, "OK - bbs feeds %s", en ? "ON" : "OFF");
		return true;
	}

	if (strcmp(name, "feed.interval") == 0) {
		uint16_t mins = 0;
		if (!bbs::parseFeedInterval(val, mins)) {
			snprintf(reply, cap, "Error: interval range 10-1440 min");
			return true;
		}
		_prefs.bbs.feed_interval_min = mins;
		if (!savePrefs()) {
			snprintf(reply, cap, "Error: failed to save prefs");
			return true;
		}
		bbsFeedsBegin();
		snprintf(reply, cap, "OK - interval=%u min", (unsigned)mins);
		return true;
	}

	if (strcmp(name, "feed.ssid") == 0) {
		if (strcmp(val, "clear") == 0) {
			_prefs.bbs.feed_wifi_ssid[0] = '\0';
		} else if (strlen(val) >= sizeof(_prefs.bbs.feed_wifi_ssid)) {
			snprintf(reply, cap, "Error: ssid max %u chars",
				 (unsigned)(sizeof(_prefs.bbs.feed_wifi_ssid) - 1));
			return true;
		} else {
			StrHelper::strncpy(_prefs.bbs.feed_wifi_ssid, val, sizeof(_prefs.bbs.feed_wifi_ssid));
		}
		if (!savePrefs()) {
			snprintf(reply, cap, "Error: failed to save prefs");
			return true;
		}
		bbsFeedsBegin();
		snprintf(reply, cap, "OK - feed ssid updated");
		return true;
	}

	if (strcmp(name, "feed.psk") == 0) {
		if (strcmp(val, "clear") == 0) {
			_prefs.bbs.feed_wifi_psk[0] = '\0';
		} else if (strlen(val) >= sizeof(_prefs.bbs.feed_wifi_psk)) {
			snprintf(reply, cap, "Error: psk max %u chars",
				 (unsigned)(sizeof(_prefs.bbs.feed_wifi_psk) - 1));
			return true;
		} else {
			StrHelper::strncpy(_prefs.bbs.feed_wifi_psk, val, sizeof(_prefs.bbs.feed_wifi_psk));
		}
		if (!savePrefs()) {
			snprintf(reply, cap, "Error: failed to save prefs");
			return true;
		}
		bbsFeedsBegin();
		snprintf(reply, cap, "OK - feed psk updated");
		return true;
	}

	if (strcmp(name, "feed.rss") == 0) {
		if (strcmp(val, "clear") == 0) {
			_prefs.bbs.feed_rss_url[0] = '\0';
		} else if (strlen(val) >= sizeof(_prefs.bbs.feed_rss_url)) {
			snprintf(reply, cap, "Error: url max %u chars",
				 (unsigned)(sizeof(_prefs.bbs.feed_rss_url) - 1));
			return true;
		} else {
			bbs::ParsedUrl pu;
			if (!bbs::parseHttpUrl(val, pu)) {
				snprintf(reply, cap, "Error: invalid http(s) URL");
				return true;
			}
			StrHelper::strncpy(_prefs.bbs.feed_rss_url, val, sizeof(_prefs.bbs.feed_rss_url));
		}
		if (!savePrefs()) {
			snprintf(reply, cap, "Error: failed to save prefs");
			return true;
		}
		bbsFeedsBegin();
		snprintf(reply, cap, "OK - feed rss updated");
		return true;
	}

	if (strcmp(name, "feed.sync") == 0) {
		if (bbsFeedsTriggerSync()) {
			snprintf(reply, cap, "OK - feed sync queued");
		} else {
			snprintf(reply, cap, "Error: feeds disabled or not built");
		}
		return true;
	}
	snprintf(reply, cap, "Error: unknown command %s", name);
	return true;
}
