/*
 * SPDX-License-Identifier: MIT
 * Dispatch and help for the mt., mc. and zc. command tree.
 * Pure code, host tested.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace zcmd {

/* on / 1 -> 1, off / 0 -> 0. */
inline bool parseOnOff(const char *v, uint8_t &b)
{
	if (strcmp(v, "on") == 0 || strcmp(v, "1") == 0) { b = 1; return true; }
	if (strcmp(v, "off") == 0 || strcmp(v, "0") == 0) { b = 0; return true; }
	return false;
}

/* Tenths of a dB from an SNR in quarters of a dB, rounded half away from zero: 13 -> 33, -13 -> -33. */
inline int snrTenths(int8_t snr_x4)
{
	const int t = snr_x4 * 5;

	return (t + (t >= 0 ? 1 : -1)) / 2;
}

/* Bytes of s to keep when it is cut to max without splitting a UTF-8 character. */
inline size_t utf8Cut(const char *s, size_t max)
{
	size_t n = strlen(s);

	if (n > max) {
		n = max;
		while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80) {
			n--;
		}
	}
	return n;
}

/* "<get|set> z.<key> [value]" taken apart: the key after "z." and, when it starts with "mc." or
 * "mt.", which protocol and the key after that. */
struct Parsed {
	bool ok = false;      /* the line starts with "get z." or "set z." */
	bool get = false;
	char proto = 0;       /* 'c' MeshCore, 't' Meshtastic, 0 for a key of neither */
	const char *key = ""; /* what follows, up to the end of the line */
};

inline Parsed parse(const char *command)
{
	Parsed p;

	if (strncmp(command, "get z.", 6) == 0) {
		p.get = true;
	} else if (strncmp(command, "set z.", 6) != 0) {
		return p;
	}
	p.ok = true;
	p.key = command + 6;
	if (p.key[0] == 'm' && (p.key[1] == 'c' || p.key[1] == 't') && p.key[2] == '.') {
		p.proto = p.key[1];
		p.key += 3;
	}
	return p;
}

/* "<name> <value>": name takes the first word of key (at most cap - 1 bytes), the value is what follows
 * its space, "" when there is none. */
inline const char *splitValue(const char *key, char *name, size_t cap)
{
	size_t n = 0;

	while (key[n] && key[n] != ' ' && n < cap - 1) {
		name[n] = key[n];
		n++;
	}
	name[n] = '\0';
	return key[n] == ' ' ? key + n + 1 : "";
}

enum class Mode { Setting, Report, Paged, Action, Required, Direct };

struct Help {
	const char *key;
	const char *text;
	Mode mode;
	const char *route = nullptr;
	const char *fixed_arg = nullptr;
};

inline constexpr Help kHelp[] = {
#ifdef CONFIG_ZEPHTACORE_MESHTASTIC
	{"mt.enable", "on|off. Enable Meshtastic (default on).", Mode::Setting},
	{"mt.role", "role. Repeater: client|client_base|router|router_late|repeater. Companion: client_mute|client.", Mode::Setting},
	{"mt.relay", "off|essential|all. Relay mode.", Mode::Setting},
	{"mt.relay.opaque", "on|off. Relay channels with unknown keys (default on).", Mode::Setting},
	{"mt.hops", "0-7. Outgoing hop limit (default 3, Zephtacore 7).", Mode::Setting},
	{"mt.zerohop", "off|auto. Keep hops from fixed relays.", Mode::Setting},
	{"mt.zerohop.add", "Add <node> to the fixed list (8 hex digits, max 8 nodes).", Mode::Required},
	{"mt.zerohop.remove", "Remove <node> from the fixed list (8 hex digits).", Mode::Required},
	{"mt.zerohop.clear", "Clear the fixed node list.", Mode::Action},
	{"mt.nodeinfo", "Queue NodeInfo now (60 s cooldown).", Mode::Direct},
	{"mt.nodeinfo.interval", "[seconds] Broadcast interval (0 off, 600-604800).", Mode::Setting, "mt.nodeinfo"},
	{"mt.telemetry", "the metrics interval in seconds (0 off, 60-86400). Repeater.", Mode::Setting},
	{"mt.channel", "[<name> [default|<base64 key>]] Primary channel (repeater). Lists channels on a companion.", Mode::Setting},
	{"mt.channel.add", "Add <name> [default|<base64 key>] (companion, max 8).", Mode::Required},
	{"mt.channel.remove", "Remove <name> (companion).", Mode::Required},
	{"mt.stats", "Meshtastic receive and relay counters.", Mode::Report},
	{"mt.neighbors", "[page] [recent] Meshtastic nodes heard directly.", Mode::Paged},
	{"mt.trace", "[<node>] Trace a node (8 or last 4 hex digits; @[contact] on a companion), one per 30 s. Alone: the last route.", Mode::Setting},
	{"mt.ping.enable", "on [<command>]|off. Enabling requires a trigger.", Mode::Setting},
	{"mt.ping.trigger", "<command> (1-15 chars, no spaces).", Mode::Setting},
	{"mt.ping", "bot state, trigger and counters.", Mode::Report, "mt.ping.status"},
	{"mt.hopstats", "received frames by hops crossed (repeater).", Mode::Report},
	{"mt.relays", "last relay bytes ranked by frames heard (repeater).", Mode::Report},
	{"mt.fw.drop", "<rule> on|off, or set none. Rules: text position nodeinfo telemetry traceroute other. Repeater.", Mode::Setting},
	{"mt.fw.gap", "0-255 minutes between NodeInfo per node (0 off). Repeater.", Mode::Setting},
	{"mt.fw.rate", "0-255 frames/min per relay (0 off). Repeater.", Mode::Setting},
	{"mt.fw.stats", "drops per limit since boot (repeater).", Mode::Report},
#endif
	{"mc.neighbors", "[page] [recent] MeshCore repeaters heard directly.", Mode::Paged},
	{"mc.ping.enable", "on [<command>]|off. Enabling requires a trigger.", Mode::Setting},
	{"mc.ping.trigger", "<command> (1-15 chars, no spaces).", Mode::Setting},
	{"mc.ping", "bot state, trigger and counters.", Mode::Report, "mc.ping.status"},
	{"mc.regions", "[page] region map (repeater or room server).", Mode::Paged},
	{"mc.hopstats", "received floods by hops crossed (repeater).", Mode::Report},
	{"mc.relays", "last-hop repeaters ranked by floods heard (repeater).", Mode::Report},
	{"mc.fw.drop", "<rule> on|off, or set none. Rules: advert request text group ack path trace. Repeater.", Mode::Setting},
	{"mc.fw.gap", "0-255 minutes between adverts per key (0 off). Repeater.", Mode::Setting},
	{"mc.fw.rate", "0-255 floods/min per relay (0 off). Repeater.", Mode::Setting},
	{"mc.fw.stats", "drops per limit since boot (repeater).", Mode::Report},
	{"zc.ping.snr", "on|off. Show SNR in replies (default on).", Mode::Setting},
	{"zc.ping.rssi", "on|off. Show RSSI in replies (default off).", Mode::Setting},
	{"zc.ping.ignore.direct", "on|off. Ignore direct pings.", Mode::Setting},
	{"zc.ping.ignore.remote", "on|off. Ignore pings heard via a relay.", Mode::Setting},
	{"zc.autoshutdown", "battery shutdown threshold in mV (0 off, board limits apply).", Mode::Setting},
	{"zc.info", "version, uptime, battery, flash, heap and contacts.", Mode::Report},
	{"zc.stats", "MeshCore and Meshtastic counters.", Mode::Report},
	{"zc.rescue", "status of rescue and restored files (repeater or room server).", Mode::Report},
	{"zc.tx.stalls", "TX stalls of at least 4 s by cause.", Mode::Report},
#ifdef CONFIG_ZEPHCORE_REPEATER_ROOM
	{"mc.room.enable", "on|off. Enable the virtual room.", Mode::Setting, "room.on"},
	{"mc.room.access", "open|readonly|private.", Mode::Setting},
	{"mc.room.password", "<pass>|clear (1-15 chars).", Mode::Setting},
	{"mc.room.post", "Post <text> as a system message.", Mode::Required},
	{"mc.room.advert", "Send a flood advert for the virtual room.", Mode::Action, "room.advert", "flood"},
	{"mc.room.advert.zerohop", "Send a direct advert for the virtual room.", Mode::Action, "room.advert"},
	{"mc.room.acl", "virtual room access list.", Mode::Report},
#endif
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS
	{"mc.bbs.status", "BBS availability, capacity and last storage error.", Mode::Report},
	{"mc.bbs.repair", "Verify storage and rebuild BBS indexes.", Mode::Action},
	{"mc.bbs.reset", "Erase BBS data with confirm. Leaves service off.", Mode::Setting},
	{"mc.bbs.enable", "on|off. Enable the native repeater BBS.", Mode::Setting, "bbs.on"},
	{"mc.bbs.announce", "off|daily|news. New post counts on Public.", Mode::Setting},
	{"mc.bbs.access", "open|readonly|private.", Mode::Setting},
	{"mc.bbs.password", "<pass>|clear (1-15 chars).", Mode::Setting},
	{"mc.bbs.motd", "<text>|clear. Welcome message.", Mode::Setting},
	{"mc.bbs.lang", "es|en. Default BBS language.", Mode::Setting},
	{"mc.bbs.boards", "List BBS forum boards.", Mode::Report},
	{"mc.bbs.board.add", "Add board <name>.", Mode::Required},
	{"mc.bbs.post", "Post <board_id> <text> as SysOp.", Mode::Required},
	{"mc.bbs.ban", "Ban <pubkey_prefix|@nick>.", Mode::Required},
	{"mc.bbs.unban", "Unban <pubkey_prefix|@nick>.", Mode::Required},
	{"mc.bbs.del", "Delete <board_id> <seq>.", Mode::Required},
	{"mc.bbs.advert", "Send a flood advert for the BBS.", Mode::Action, "bbs.advert", "flood"},
	{"mc.bbs.advert.zerohop", "Send a direct advert for the BBS.", Mode::Action, "bbs.advert"},
#ifndef CONFIG_ZEPHCORE_BBS_LITE
	{"mc.bbs.sync.enable", "on|off. Exchange shared boards (default off).", Mode::Setting},
	{"mc.bbs.sync.interval", "15-1440. Minutes between sync rounds per link (default 180).", Mode::Setting},
	{"mc.bbs.sync.key", "Show the full BBS public key.", Mode::Report},
	{"mc.bbs.sync.status", "Show shared-board sync status.", Mode::Report},
	{"mc.bbs.sync.board", "Show the shared ID for <local board>.", Mode::Paged},
	{"mc.bbs.sync.board.add", "Create a shared board <name>.", Mode::Required},
	{"mc.bbs.sync.board.join", "Join <32 hex ID> <name>.", Mode::Required},
	{"mc.bbs.sync.peer", "Show the peer in <slot 1-4>.", Mode::Paged},
	{"mc.bbs.sync.peer.add", "Authorize <local board> <64 hex key>.", Mode::Required},
	{"mc.bbs.sync.peer.remove", "Revoke <local board> <64 hex key>.", Mode::Required},
#endif
	{"mc.bbs.stats", "BBS storage and usage statistics.", Mode::Report},
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_FEEDS
	{"mc.bbs.feeds", "on|off. WiFi feeds; HTTPS server not verified.", Mode::Setting},
	{"mc.bbs.feed.interval", "<10-1440> min. Feed poll interval.", Mode::Setting},
	{"mc.bbs.feed.ssid", "<ssid>|clear. WiFi SSID for BBS feeds.", Mode::Setting},
	{"mc.bbs.feed.psk", "<psk>|clear. WiFi PSK for BBS feeds.", Mode::Setting},
	{"mc.bbs.feed.rss", "<url>|clear. RSS/Atom feed URL.", Mode::Setting},
	{"mc.bbs.feed.sync", "Trigger WiFi feed refresh.", Mode::Action},
	{"mc.bbs.feed.status", "Show WiFi feed cache status.", Mode::Report},
#endif
#ifdef CONFIG_ZEPHCORE_REPEATER_BBS_MEDIA
	{"mc.bbs.media", "List BBS media items.", Mode::Report},
	{"mc.bbs.media.del", "Delete media item <id>.", Mode::Required},
#endif
#endif
};

inline constexpr size_t kHelpCount = sizeof(kHelp) / sizeof(kHelp[0]);

/* The Meshtastic and virtual-room keys exist only in builds that enable them. */
inline bool helpListed(const Help &h, bool meshtastic, bool vroom = false)
{
	if (!meshtastic && strncmp(h.key, "mt.", 3) == 0) {
		return false;
	}
	if (!vroom && strncmp(h.key, "mc.room.", 8) == 0) {
		return false;
	}
	return true;
}

/* Whether h is listed under the group key[0..n), n 0 for the root (every listed key). */
inline bool underGroup(const Help &h, bool meshtastic, const char *key, size_t n, bool vroom = false)
{
	if (!helpListed(h, meshtastic, vroom)) {
		return false;
	}
	return n == 0 || (strncmp(h.key, key, n) == 0 && h.key[n] == '.');
}

/* What h.key is after the group key[0..n) and its dot, n 0 for the root. */
inline const char *childOf(const Help &h, size_t n)
{
	return h.key + (n ? n + 1 : 0);
}

/* Length of the first dot-separated word of s. */
inline size_t wordLen(const char *s)
{
	size_t n = 0;

	while (s[n] && s[n] != '.') {
		n++;
	}
	return n;
}

inline bool hasKeysUnder(const char *key, size_t n, bool meshtastic, bool vroom = false)
{
	for (const Help &h : kHelp) {
		if (underGroup(h, meshtastic, key, n, vroom)) {
			return true;
		}
	}
	return false;
}

/* What snprintf left in a buffer of cap bytes, not the length it would have had. */
inline size_t written(int n, size_t cap)
{
	return (size_t)n < cap ? (size_t)n : cap - 1;
}

/* Appends the children of the group key[0..n) (n 0: the root) to reply, which holds used bytes: each
 * word once, in table order, with "/" after one that has children. lead goes before the first word.
 * Stops before a word that does not fit; returns the bytes used. */
inline size_t appendChildren(char *reply, size_t cap, size_t used, const char *key, size_t n,
			     bool meshtastic, const char *lead, bool vroom = false)
{
	bool first = true;

	for (size_t i = 0; i < kHelpCount; i++) {
		if (!underGroup(kHelp[i], meshtastic, key, n, vroom)) {
			continue;
		}
		const char *child = childOf(kHelp[i], n);
		const size_t len = wordLen(child);
		bool seen = false;
		bool more = false;

		for (size_t j = 0; j < kHelpCount; j++) {
			if (!underGroup(kHelp[j], meshtastic, key, n, vroom)) {
				continue;
			}
			const char *other = childOf(kHelp[j], n);

			if (wordLen(other) != len || strncmp(other, child, len) != 0) {
				continue;
			}
			seen = seen || j < i;
			more = more || other[len] == '.';
		}
		if (seen) {
			continue;
		}
		const char *pre = first ? lead : "";
		const size_t add = strlen(pre) + 1 + len + (more ? 1 : 0);

		if (used + add >= cap) {
			break;
		}
		used += (size_t)snprintf(reply + used, cap - used, "%s %.*s%s", pre, (int)len, child,
					 more ? "/" : "");
		first = false;
	}
	return used;
}

/* The public command tree is shared by dispatch and help. */
inline const Help *lookup(const char *key, size_t n, bool meshtastic, bool vroom)
{
	for (const Help &h : kHelp) {
		if (helpListed(h, meshtastic, vroom) && strlen(h.key) == n && memcmp(h.key, key, n) == 0) {
			return &h;
		}
	}
	return nullptr;
}

inline bool isExtension(const char *command)
{
	return strncmp(command, "mt.", 3) == 0 || strncmp(command, "mc.", 3) == 0 ||
	       strncmp(command, "zc.", 3) == 0;
}

enum class Route { Ready, Unknown, Arguments, TooLong };

/* Reuse the existing handlers and their reply formats. */
inline Route route(const char *command, bool meshtastic, bool vroom, bool standalone,
		   char *out, size_t cap)
{
	const size_t n = strcspn(command, " ");
	const Help *h = lookup(command, n, meshtastic, vroom);

	if (!h) {
		return Route::Unknown;
	}
	const char *arg = command + n;

	while (*arg == ' ') {
		arg++;
	}
	const bool has_arg = *arg != '\0';

	if ((has_arg && (h->mode == Mode::Report || h->mode == Mode::Action || h->mode == Mode::Direct)) ||
	    (!has_arg && h->mode == Mode::Required)) {
		return Route::Arguments;
	}
	const bool action = h->mode == Mode::Action || h->mode == Mode::Required;
	const char *verb = action || (h->mode == Mode::Setting && has_arg) ? "set " : "get ";
	const char *key = h->route ? h->route : h->key;

	if (!h->route && (strncmp(key, "zc.", 3) == 0 || strncmp(key, "mc.room.", 8) == 0 ||
			  strncmp(key, "mc.bbs.", 7) == 0)) {
		key += 3;
	}
	if (!standalone && !has_arg && strcmp(key, "mt.channel") == 0) {
		key = "mt.channels";
	}
	if (h->fixed_arg) {
		arg = h->fixed_arg;
	}
	const int len = h->mode == Mode::Direct ? snprintf(out, cap, "%s", key)
					       : snprintf(out, cap, "%sz.%s%s%s", verb, key, *arg ? " " : "", arg);

	return len >= 0 && (size_t)len < cap ? Route::Ready : Route::TooLong;
}

inline size_t appendGroups(char *reply, size_t cap, size_t used, const char *lead, bool meshtastic,
			   bool vroom = false)
{
	used += written(snprintf(reply + used, cap - used, "%sCommands:", lead), cap - used);
	used = appendChildren(reply, cap, used, "", 0, meshtastic, "", vroom);
	return used + written(snprintf(reply + used, cap - used, "\nhelp <key> (/ has more)"), cap - used);
}

inline bool helpReply(const char *command, bool meshtastic, char *reply, size_t cap, bool vroom = false)
{
	if (strncmp(command, "help ", 5) != 0) {
		return false;
	}
	const char *key = command + 5;
	size_t n = strlen(key);

	while (n > 0 && key[n - 1] == ' ') {
		n--;
	}
	const Help *h = lookup(key, n, meshtastic, vroom);
	const bool more = n > 0 && hasKeysUnder(key, n, meshtastic, vroom);

	if (h) {
		const size_t used = written(snprintf(reply, cap, "> %s: %s", h->key, h->text), cap);

		if (more) {
			appendChildren(reply, cap, used, h->key, n, meshtastic, " | more:", vroom);
		}
		return true;
	}
	if (!more) {
		return false;
	}
	const size_t used = written(snprintf(reply, cap, "> %.*s:", (int)n, key), cap);

	appendChildren(reply, cap, used, key, n, meshtastic, "", vroom);
	return true;
}

} /* namespace zcmd */
