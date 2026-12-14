/*
 * SPDX-License-Identifier: MIT
 * The Meshtastic settings of a repeater and the "z.mt." CLI commands that read
 * and change them. Pure code, host tested; persistence is prefs.json's mt{}.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "MtWire.h"

namespace mt {

/* Meshtastic's Config.DeviceConfig.Role, the value NodeInfo carries. */
enum Role : uint8_t {
	ROLE_CLIENT = 0,
	ROLE_CLIENT_MUTE = 1,
	ROLE_ROUTER = 2,
	ROLE_REPEATER = 4,
	ROLE_ROUTER_LATE = 11,
	ROLE_CLIENT_BASE = 12,
};

/* Whether hops are kept for frames a fixed neighbour repeated to us. */
enum ZeroHopMode : uint8_t {
	ZEROHOP_OFF = 0,
	ZEROHOP_AUTO = 1,  /* the neighbours that announce a fixed role, and the nodes listed */
};

/* What a repeater repeats. */
enum Relay : uint8_t {
	RELAY_OFF = 0,
	RELAY_ESSENTIAL = 1,  /* text, direct messages, ACKs, NodeInfo, traceroute, position; and frames of channels we cannot open */
	RELAY_ALL = 2,        /* the above, and the rest unless another node repeated it first */
};

/* The channel both roles start on: Meshtastic's default key under this name. */
#define MT_DEFAULT_CHANNEL "SFNarrow"

static constexpr size_t kChannelNameMax = 11;
static constexpr size_t kPskMax = kAes256KeyLen;
/* Channels a companion carries: the bridge's own limit. */
static constexpr int kTableMax = 8;
static constexpr size_t kZeroHopNodesMax = 8;
/* "#mt-" and a channel name, terminator included. */
static constexpr size_t kSlotNameMax = 4 + kChannelNameMax + 1;

/* One Meshtastic channel of a companion; name "" is a free entry. */
struct ChannelEntry {
	char name[kChannelNameMax + 1];
	uint8_t psk_len;  /* 1: a default key variant, whose number is psk[0] */
	uint8_t psk[kPskMax];
};

/* Plain data: NodePrefs holds one and is cleared with memset. setDefaults() fills it. */
struct RepeaterPrefs {
	uint8_t enable;
	uint8_t role;
	uint8_t hops;          /* hop_limit of the frames we originate, 0-7 */
	uint8_t relay;
	uint8_t relay_opaque;  /* also repeat channels we hold no key for */
	uint8_t psk_len;       /* 1: the default key, whose byte is psk[0] */
	uint8_t psk[kPskMax];
	uint32_t nodeinfo_s;
	uint32_t telemetry_s;
	char channel[kChannelNameMax + 1];
	ChannelEntry channels[kTableMax];  /* a companion's channels, see ztc ADR 0015 */
	uint8_t zerohop;
	uint32_t zerohop_nodes[kZeroHopNodesMax];  /* listed by hand; 0: free entry */
	uint8_t defaults_rev;  /* companion: the default channel list this node has been given */
};

/* The next "name:psk_index" of a comma separated list (CONFIG_ZEPHTACORE_DEFAULT_CHANNELS), or
 * false at the end of it or at an entry that is not one. */
inline bool nextDefaultChannel(const char *&list, char *name, size_t cap, uint8_t &psk_index)
{
	while (*list == ',' || *list == ' ') {
		list++;
	}
	const char *colon = strchr(list, ':');
	const char *end = strchr(list, ',');

	if (*list == '\0' || !colon || (end && colon > end)) {
		return false;
	}
	const size_t n = (size_t)(colon - list);

	if (n == 0 || n >= cap || n > kChannelNameMax || colon[1] < '1' || colon[1] > '9' ||
	    (colon[2] != ',' && colon[2] != '\0')) {
		return false;
	}
	memcpy(name, list, n);
	name[n] = '\0';
	psk_index = (uint8_t)(colon[1] - '0');
	list = colon + 2;
	return true;
}

/* 0 (off) or at least min, at most max. */
inline uint32_t clampInterval(uint32_t v, uint32_t min, uint32_t max)
{
	return v == 0 ? 0 : (v < min ? min : (v > max ? max : v));
}

/* "client", "router", ... and "off", "essential", "all"; "?" for a value that is none of them. */
const char *roleName(uint8_t role);
const char *relayName(uint8_t relay);

inline bool validName(const char *s)
{
	size_t n = strlen(s);

	if (n == 0 || n > kChannelNameMax) {
		return false;
	}
	for (size_t i = 0; i < n; i++) {
		if ((uint8_t)s[i] < 0x20 || (uint8_t)s[i] > 0x7E) {
			return false;
		}
	}
	return true;
}

inline bool validRole(uint8_t r)
{
	return r == ROLE_CLIENT || r == ROLE_CLIENT_MUTE || r == ROLE_ROUTER || r == ROLE_REPEATER ||
	       r == ROLE_ROUTER_LATE || r == ROLE_CLIENT_BASE;
}

/* A default key variant (1 byte), an AES-128 key or an AES-256 key. */
inline bool validPskLen(size_t len)
{
	return len == 1 || len == kAes128KeyLen || len == kAes256KeyLen;
}

/* Puts every field back in range. */
inline void sanitize(RepeaterPrefs &p)
{
	p.enable = p.enable > 1 ? 1 : p.enable;
	if (!validRole(p.role)) {
		p.role = ROLE_CLIENT;
	}
	p.hops = p.hops > 7 ? 7 : p.hops;
	p.relay = p.relay > RELAY_ALL ? RELAY_ALL : p.relay;
	p.relay_opaque = p.relay_opaque > 1 ? 1 : p.relay_opaque;
	p.zerohop = p.zerohop > ZEROHOP_AUTO ? ZEROHOP_OFF : p.zerohop;
	if (!validPskLen(p.psk_len)) {
		p.psk_len = 1;
		p.psk[0] = 1;
	}
	p.nodeinfo_s = clampInterval(p.nodeinfo_s, 600, 604800);
	p.telemetry_s = clampInterval(p.telemetry_s, 60, 86400);
	for (auto &e : p.channels) {
		e.name[kChannelNameMax] = '\0';
		if (e.name[0] != '\0' && (!validName(e.name) || !validPskLen(e.psk_len))) {
			e = ChannelEntry{};
		}
	}
	p.channel[kChannelNameMax] = '\0';
	if (!validName(p.channel)) {
		const char kDefault[] = MT_DEFAULT_CHANNEL;

		for (size_t i = 0; i < sizeof(kDefault); i++) {
			p.channel[i] = kDefault[i];
		}
	}
}

/* hops depends on the network joined (Kconfig); a companion starts muted with relay off,
 * a repeater as a fixed client with relay on. */
inline void setDefaults(RepeaterPrefs &p, uint8_t hops, uint8_t relay, uint8_t role)
{
	for (size_t i = 0; i < sizeof(p); i++) {
		((uint8_t *)&p)[i] = 0;
	}
	p.enable = 1;
	p.role = role;
	p.hops = hops;
	p.relay = relay;
	p.relay_opaque = 1;
	p.psk_len = 1;
	p.psk[0] = 1;
	p.nodeinfo_s = 43200;
	sanitize(p);
}

/* Our Meshtastic node number: the last four bytes of the MeshCore public key. */
inline uint32_t nodeFromPublicKey(const uint8_t pub[32])
{
	return ((uint32_t)pub[28] << 24) | ((uint32_t)pub[29] << 16) | ((uint32_t)pub[30] << 8) |
	       (uint32_t)pub[31];
}

/* Four letters or digits of the node name, upper case. */
inline void shortName(const char *name, char out[5])
{
	int n = 0;

	for (const char *c = name; *c && n < 4; c++) {
		if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9')) {
			out[n++] = (*c >= 'a' && *c <= 'z') ? (char)(*c - 'a' + 'A') : *c;
		}
	}
	if (n == 0) {
		out[n++] = 'Z';
	}
	out[n] = '\0';
}

inline bool roleSendsEarly(uint8_t role) { return role == ROLE_ROUTER; }

/* The contention window a frame draws from. Origin is a frame of our own; LateHeard is a
 * late router's repeat once another node was heard sending it. Stored in the queued packet. */
enum class TxWindow : uint8_t { Origin = 0, Client, Router, Late, LateHeard };

/* What a frame of our own is. A bot's answer waits like a client's repeat, as several bots answer
 * the same frame at once; any other, ACKs, NAKs and answers included, waits in the origin window,
 * as Meshtastic sends what a node generates (RadioInterface::getTxDelayMsec). */
enum class OwnFrame : uint8_t { Message, Ack, Nak, Answer, BotReply };

inline TxWindow ownTxWindow(OwnFrame kind)
{
	return kind == OwnFrame::BotReply ? TxWindow::Client : TxWindow::Origin;
}

inline TxWindow relayTxWindow(uint8_t role)
{
	return roleSendsEarly(role) ? TxWindow::Router
				    : role == ROLE_ROUTER_LATE ? TxWindow::Late : TxWindow::Client;
}

/* A muted client repeats nothing, whatever z.mt.relay says. */
inline bool roleRepeats(uint8_t role) { return role != ROLE_CLIENT_MUTE; }

struct CmdResult {
	bool handled;  /* the command was a "z.mt." one */
	bool changed;  /* a setting changed: save it */
	char added[kSlotNameMax];    /* slot of the channel just added, or "" */
	char removed[kSlotNameMax];  /* slot of the channel just removed, or "" */
};

/* "get z.mt.<key>" and "set z.mt.<key> <value>". The reply is always written when
 * handled. standalone: the node has one channel of its own (a repeater) and
 * sends telemetry; a companion's channels are the app's. */
CmdResult handleCommand(RepeaterPrefs &p, const char *command, char *reply, size_t cap,
			bool standalone);

/* "!a1b2c3d4" or "a1b2c3d4": a node number, never 0. */
bool parseNode(const char *s, uint32_t &out);
/* "!c3d4" or "c3d4": the last two bytes of a node number. */
bool parseNodeSuffix(const char *s, uint16_t &out);

/* Standard base64 into out; length, or -1 on bad input or overflow. */
int base64Decode(const char *s, uint8_t *out, size_t cap);

/* The name the app sees for a channel: "#mt-" and the name in lower case, every
 * character outside a-z and 0-9 turned into '-'. */
void slotName(const char *name, char out[kSlotNameMax]);

typedef void (*ShaFn)(const uint8_t *msg, size_t len, uint8_t out[32]);

/* The secret of that slot, as for any '#' channel: the first 16 bytes of the
 * SHA-256 of the slot name, '#' included. */
void slotSecret(const char *slot, ShaFn sha, uint8_t out[16]);

/* The seed of a Meshtastic node's contact key: SHA-256("zt-mtnode" || secret || node, big
 * endian). secret is this companion's own, so no other node can derive the key's private half. */
inline void contactSeed(ShaFn sha, const uint8_t secret[32], uint32_t node, uint8_t seed[32])
{
	static const char kSalt[] = "zt-mtnode";
	uint8_t msg[sizeof(kSalt) - 1 + 32 + 4];

	memcpy(msg, kSalt, sizeof(kSalt) - 1);
	memcpy(msg + sizeof(kSalt) - 1, secret, 32);
	for (int i = 0; i < 4; i++) {
		msg[sizeof(kSalt) - 1 + 32 + i] = (uint8_t)(node >> (24 - 8 * i));
	}
	sha(msg, sizeof(msg), seed);
	memset(msg, 0, sizeof(msg));
}

enum AddResult { ADD_OK, ADD_BAD_NAME, ADD_BAD_KEY, ADD_EXISTS, ADD_FULL };

/* Adds a channel, key 1 byte (default key variant) or 16. The name is taken when no
 * other entry has the same slot name. */
AddResult addChannel(RepeaterPrefs &p, const char *name, const uint8_t *psk, size_t psk_len);

/* The entry of a slot name, or nullptr. */
const ChannelEntry *findChannel(const RepeaterPrefs &p, const char *slot);
ChannelEntry *findChannel(RepeaterPrefs &p, const char *slot);

enum SlotWrite {
	SLOT_WRITE_OTHER,    /* not a #mt- name: the app's own channel */
	SLOT_WRITE_KEPT,     /* a channel of the table, moved or rewritten as it was */
	SLOT_WRITE_RENAMED,  /* the entry the slot held has the new name and keeps its key */
	SLOT_WRITE_REFUSED,  /* a #mt- name the table does not hold and that renames nothing */
};

/* The app writes a slot named next with next_secret; held is the entry of what the slot holds now, or
 * nullptr. An entry the write leaves without a slot stays until dropOrphans(). */
SlotWrite slotWrite(RepeaterPrefs &p, ChannelEntry *held, const char *next, const uint8_t next_secret[16],
		    ShaFn sha);

/* Clears the entries whose slot name has_slot() does not find. True when it cleared any. */
bool dropOrphans(RepeaterPrefs &p, bool (*has_slot)(const char *slot, void *ctx), void *ctx);

} /* namespace mt */
