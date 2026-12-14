/*
 * SPDX-License-Identifier: MIT
 * See MtConfig.h.
 */

#include "MtConfig.h"

#include "ZCommand.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace mt {

namespace {

struct Name {
	const char *name;
	uint8_t value;
};

const Name kRoles[] = {{"client", ROLE_CLIENT},
		       {"client_mute", ROLE_CLIENT_MUTE},
		       {"client_base", ROLE_CLIENT_BASE},
		       {"router", ROLE_ROUTER},
		       {"router_late", ROLE_ROUTER_LATE},
		       {"repeater", ROLE_REPEATER}};
/* What each firmware may be set to: a repeater is fixed, a companion is carried. */
const Name kRepeaterRoles[] = {{"client", ROLE_CLIENT},
			       {"client_base", ROLE_CLIENT_BASE},
			       {"router", ROLE_ROUTER},
			       {"router_late", ROLE_ROUTER_LATE},
			       {"repeater", ROLE_REPEATER}};
const Name kCompanionRoles[] = {{"client_mute", ROLE_CLIENT_MUTE}, {"client", ROLE_CLIENT}};
const Name kZeroHops[] = {{"off", ZEROHOP_OFF}, {"auto", ZEROHOP_AUTO}};
const Name kRelays[] = {{"off", RELAY_OFF}, {"essential", RELAY_ESSENTIAL}, {"all", RELAY_ALL}};
const Name kBools[] = {{"off", 0}, {"on", 1}};

template <size_t N> const char *nameOf(const Name (&t)[N], uint8_t v)
{
	for (const Name &n : t) {
		if (n.value == v) {
			return n.name;
		}
	}
	return "?";
}

template <size_t N> bool valueOf(const Name (&t)[N], const char *s, uint8_t &out)
{
	for (const Name &n : t) {
		if (strcmp(n.name, s) == 0) {
			out = n.value;
			return true;
		}
	}
	return false;
}

template <size_t N> void choices(const Name (&t)[N], char *reply, size_t cap)
{
	size_t n = (size_t)snprintf(reply, cap, "Error: ");

	for (size_t i = 0; i < N && n < cap; i++) {
		n += (size_t)snprintf(reply + n, cap - n, "%s%s", i ? "|" : "", t[i].name);
	}
}

bool parseUint(const char *s, uint32_t max, uint32_t &out)
{
	char *end;
	unsigned long v = strtoul(s, &end, 10);

	if (end == s || *end != '\0' || v > max) {
		return false;
	}
	out = (uint32_t)v;
	return true;
}

uint32_t *findZeroHopNode(RepeaterPrefs &p, uint32_t node)
{
	for (uint32_t &n : p.zerohop_nodes) {
		if (n == node) {
			return &n;
		}
	}
	return nullptr;
}

void zeroHopAdd(RepeaterPrefs &p, const char *val, char *reply, size_t cap, bool &changed)
{
	uint32_t node;

	if (!parseNode(val, node)) {
		snprintf(reply, cap, "Error: mt.zerohop.add <node, 8 hex digits>");
		return;
	}
	if (!findZeroHopNode(p, node)) {
		uint32_t *free_entry = findZeroHopNode(p, 0);

		if (!free_entry) {
			snprintf(reply, cap, "Error: %u nodes at most", (unsigned)kZeroHopNodesMax);
			return;
		}
		*free_entry = node;
		changed = true;
	}
	snprintf(reply, cap, "OK");
}

void zeroHopRemove(RepeaterPrefs &p, const char *val, char *reply, size_t cap, bool &changed)
{
	uint32_t node;
	uint32_t *entry = parseNode(val, node) ? findZeroHopNode(p, node) : nullptr;

	if (!entry) {
		snprintf(reply, cap, "Error: no such node");
		return;
	}
	*entry = 0;
	changed = true;
	snprintf(reply, cap, "OK");
}

void zeroHopClear(RepeaterPrefs &p, char *reply, size_t cap, bool &changed)
{
	for (uint32_t &n : p.zerohop_nodes) {
		changed = changed || n != 0;
		n = 0;
	}
	snprintf(reply, cap, "OK");
}

void zeroHopShow(const RepeaterPrefs &p, char *reply, size_t cap)
{
	size_t n = (size_t)snprintf(reply, cap, "> %s", nameOf(kZeroHops, p.zerohop));

	for (uint32_t node : p.zerohop_nodes) {
		if (node != 0 && n < cap) {
			n += (size_t)snprintf(reply + n, cap - n, " !%08x", (unsigned)node);
		}
	}
}

} /* namespace */

namespace {

/* digits hex digits, after an optional '!', and nothing more. */
bool parseHex(const char *s, int digits, uint32_t &out)
{
	char *end;

	if (*s == '!') {
		s++;
	}
	for (int i = 0; i < digits; i++) {
		if (!isxdigit((unsigned char)s[i])) {
			return false;
		}
	}
	const unsigned long v = strtoul(s, &end, 16);

	if (end - s != digits || *end != '\0') {
		return false;
	}
	out = (uint32_t)v;
	return true;
}

} /* namespace */

bool parseNode(const char *s, uint32_t &out)
{
	return parseHex(s, 8, out) && out != 0;
}

bool parseNodeSuffix(const char *s, uint16_t &out)
{
	uint32_t v;

	if (!parseHex(s, 4, v)) {
		return false;
	}
	out = (uint16_t)v;
	return true;
}

const char *roleName(uint8_t role) { return nameOf(kRoles, role); }

const char *relayName(uint8_t relay) { return nameOf(kRelays, relay); }

int base64Decode(const char *s, uint8_t *out, size_t cap)
{
	uint32_t acc = 0;
	int bits = 0;
	size_t n = 0;

	for (; *s && *s != '='; s++) {
		char c = *s;
		int v = (c >= 'A' && c <= 'Z') ? c - 'A'
		      : (c >= 'a' && c <= 'z') ? c - 'a' + 26
		      : (c >= '0' && c <= '9') ? c - '0' + 52
		      : (c == '+' || c == '-') ? 62
		      : (c == '/' || c == '_') ? 63 : -1;

		if (v < 0) {
			return -1;
		}
		acc = (acc << 6) | (uint32_t)v;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			if (n >= cap) {
				return -1;
			}
			out[n++] = (uint8_t)(acc >> bits);
		}
	}
	/* Only padding may follow, and the bits left over carry no data. */
	for (int pad = 0; *s; s++, pad++) {
		if (*s != '=' || pad >= 2) {
			return -1;
		}
	}
	return (acc & ((1u << bits) - 1)) == 0 ? (int)n : -1;
}

void slotName(const char *name, char out[kSlotNameMax])
{
	size_t n = 0;

	memcpy(out, "#mt-", 4);
	n = 4;
	for (const char *c = name; *c && n < kSlotNameMax - 1; c++) {
		char l = (*c >= 'A' && *c <= 'Z') ? (char)(*c - 'A' + 'a') : *c;

		out[n++] = ((l >= 'a' && l <= 'z') || (l >= '0' && l <= '9')) ? l : '-';
	}
	out[n] = '\0';
}

void slotSecret(const char *slot, ShaFn sha, uint8_t out[16])
{
	uint8_t digest[32];

	sha((const uint8_t *)slot, strlen(slot), digest);
	memcpy(out, digest, 16);
}

const ChannelEntry *findChannel(const RepeaterPrefs &p, const char *slot)
{
	char other[kSlotNameMax];

	for (const auto &e : p.channels) {
		if (e.name[0] == '\0') {
			continue;
		}
		slotName(e.name, other);
		if (strcmp(other, slot) == 0) {
			return &e;
		}
	}
	return nullptr;
}

ChannelEntry *findChannel(RepeaterPrefs &p, const char *slot)
{
	return const_cast<ChannelEntry *>(findChannel(static_cast<const RepeaterPrefs &>(p), slot));
}

SlotWrite slotWrite(RepeaterPrefs &p, ChannelEntry *held, const char *next, const uint8_t next_secret[16],
		    ShaFn sha)
{
	uint8_t secret[16];
	char slot[kSlotNameMax];

	if (strncmp(next, "#mt-", 4) != 0) {
		return SLOT_WRITE_OTHER;
	}
	slotSecret(next, sha, secret);
	if (memcmp(next_secret, secret, sizeof(secret)) != 0) {
		return SLOT_WRITE_REFUSED;
	}
	if (findChannel(p, next)) {
		return SLOT_WRITE_KEPT;
	}
	if (!held || !validName(next + 4)) {
		return SLOT_WRITE_REFUSED;
	}
	slotName(next + 4, slot);
	if (strcmp(slot, next) != 0) {
		return SLOT_WRITE_REFUSED;
	}
	memset(held->name, 0, sizeof(held->name));
	memcpy(held->name, next + 4, strlen(next + 4));
	return SLOT_WRITE_RENAMED;
}

bool dropOrphans(RepeaterPrefs &p, bool (*has_slot)(const char *slot, void *ctx), void *ctx)
{
	bool dropped = false;

	for (auto &e : p.channels) {
		char slot[kSlotNameMax];

		if (e.name[0] == '\0') {
			continue;
		}
		slotName(e.name, slot);
		if (!has_slot(slot, ctx)) {
			e = ChannelEntry{};
			dropped = true;
		}
	}
	return dropped;
}

AddResult addChannel(RepeaterPrefs &p, const char *name, const uint8_t *psk, size_t psk_len)
{
	char slot[kSlotNameMax];
	ChannelEntry *free_entry = nullptr;

	if (!validName(name)) {
		return ADD_BAD_NAME;
	}
	if (!validPskLen(psk_len)) {
		return ADD_BAD_KEY;
	}
	slotName(name, slot);
	if (findChannel(p, slot)) {
		return ADD_EXISTS;
	}
	for (auto &e : p.channels) {
		if (e.name[0] == '\0') {
			free_entry = &e;
			break;
		}
	}
	if (!free_entry) {
		return ADD_FULL;
	}
	*free_entry = ChannelEntry{};
	memcpy(free_entry->name, name, strlen(name));
	free_entry->psk_len = (uint8_t)psk_len;
	memcpy(free_entry->psk, psk, psk_len);
	return ADD_OK;
}

/* "<name> [default|<base64 key>]" of a channel command; psk and len are the default key when none is given.
 * False, with the error in reply, when it is not that. */
static bool parseNameAndKey(const char *args, const char *command, char name[kChannelNameMax + 2],
			    uint8_t psk[kPskMax], int &len, bool &has_key, char *reply, size_t cap)
{
	char key[48] = "";  /* 32 bytes are 44 characters of base64 */
	const int n = sscanf(args, "%12s %47s", name, key);

	psk[0] = 1;
	len = 1;
	has_key = n == 2;
	if (n < 1 || !validName(name)) {
		snprintf(reply, cap, "Error: %s <name up to %u chars> [default|<base64 key>]", command,
			 (unsigned)kChannelNameMax);
		return false;
	}
	if (has_key && strcmp(key, "default") != 0) {
		len = base64Decode(key, psk, kPskMax);
		if (len < 0 || !validPskLen((size_t)len)) {
			snprintf(reply, cap, "Error: key is 1, 16 or 32 bytes in base64");
			return false;
		}
	}
	return true;
}

static void channelAdd(RepeaterPrefs &p, const char *args, char *reply, size_t cap, CmdResult &r)
{
	char name[kChannelNameMax + 2];
	uint8_t psk[kPskMax];
	int len;
	bool has_key;

	if (!parseNameAndKey(args, "mt.channel.add", name, psk, len, has_key, reply, cap)) {
		return;
	}
	switch (addChannel(p, name, psk, (size_t)len)) {
	case ADD_OK:
		r.changed = true;
		slotName(name, r.added);
		snprintf(reply, cap, "OK");
		break;
	case ADD_EXISTS:
		snprintf(reply, cap, "Error: a channel with that name already exists");
		break;
	case ADD_FULL:
		snprintf(reply, cap, "Error: %d channels at most", kTableMax);
		break;
	default:
		snprintf(reply, cap, "Error: bad name or key");
		break;
	}
}

static void channelRemove(RepeaterPrefs &p, const char *args, char *reply, size_t cap,
			  CmdResult &r)
{
	char name[kChannelNameMax + 2];
	char slot[kSlotNameMax];

	if (sscanf(args, "%12s", name) != 1) {
		snprintf(reply, cap, "Error: mt.channel.remove <name>");
		return;
	}
	slotName(name, slot);
	ChannelEntry *e = strlen(name) > kChannelNameMax ? nullptr : findChannel(p, slot);

	if (!e) {
		snprintf(reply, cap, "Error: no such channel");
		return;
	}
	*e = ChannelEntry{};
	memcpy(r.removed, slot, sizeof(slot));
	r.changed = true;
	snprintf(reply, cap, "OK");
}

static void channelList(const RepeaterPrefs &p, char *reply, size_t cap)
{
	size_t n = (size_t)snprintf(reply, cap, ">");

	for (const auto &e : p.channels) {
		if (e.name[0] == '\0' || n >= cap) {
			continue;
		}
		if (e.psk_len == 1) {
			n += (size_t)snprintf(reply + n, cap - n, " %s=%u", e.name, e.psk[0]);
		} else {
			n += (size_t)snprintf(reply + n, cap - n, " %s=key", e.name);
		}
	}
	if (n == 1) {
		snprintf(reply, cap, "> none");
	}
}

static void setChannel(RepeaterPrefs &p, const char *args, char *reply, size_t cap, bool &changed)
{
	char name[kChannelNameMax + 2];
	uint8_t psk[kPskMax];
	int len;
	bool has_key;

	if (!parseNameAndKey(args, "mt.channel", name, psk, len, has_key, reply, cap)) {
		return;
	}
	/* One name alone keeps the key. */
	changed = strcmp(p.channel, name) != 0;
	strcpy(p.channel, name);
	if (has_key) {
		changed = changed || p.psk_len != len || memcmp(p.psk, psk, (size_t)len) != 0;
		p.psk_len = (uint8_t)len;
		memset(p.psk, 0, sizeof(p.psk));
		memcpy(p.psk, psk, (size_t)len);
	}
	snprintf(reply, cap, "OK");
}

static void getSetting(const RepeaterPrefs &p, const char *name, char *reply, size_t cap)
{
	if (strcmp(name, "enable") == 0) {
		snprintf(reply, cap, "> %s", nameOf(kBools, p.enable));
	} else if (strcmp(name, "role") == 0) {
		snprintf(reply, cap, "> %s", nameOf(kRoles, p.role));
	} else if (strcmp(name, "hops") == 0) {
		snprintf(reply, cap, "> %u", p.hops);
	} else if (strcmp(name, "relay") == 0) {
		snprintf(reply, cap, "> %s", nameOf(kRelays, p.relay));
	} else if (strcmp(name, "relay.opaque") == 0) {
		snprintf(reply, cap, "> %s", nameOf(kBools, p.relay_opaque));
	} else if (strcmp(name, "zerohop") == 0) {
		zeroHopShow(p, reply, cap);
	} else if (strcmp(name, "nodeinfo") == 0) {
		snprintf(reply, cap, "> %u", (unsigned)p.nodeinfo_s);
	} else if (strcmp(name, "telemetry") == 0) {
		snprintf(reply, cap, "> %u", (unsigned)p.telemetry_s);
	} else if (strcmp(name, "channel") == 0) {
		snprintf(reply, cap, "> %s (%s key)", p.channel,
			 p.psk_len == 1 && p.psk[0] == 1 ? "default" : "custom");
	} else if (strcmp(name, "channels") == 0) {
		channelList(p, reply, cap);
	} else {
		snprintf(reply, cap, "Error: unknown Meshtastic setting");
	}
}

/* res.changed says whether a setting moved. */
static void setSetting(RepeaterPrefs &p, const char *name, const char *val, char *reply, size_t cap,
		       bool standalone, CmdResult &res)
{
	uint32_t u;
	uint8_t b;
	bool changed = false;

	if (strcmp(name, "enable") == 0) {
		if (zcmd::parseOnOff(val, b)) { changed = p.enable != b; p.enable = b; snprintf(reply, cap, "OK"); }
		else { snprintf(reply, cap, "Error: on|off|1|0"); }
	} else if (strcmp(name, "role") == 0) {
		const bool known = standalone ? valueOf(kRepeaterRoles, val, b) : valueOf(kCompanionRoles, val, b);

		if (known) { changed = p.role != b; p.role = b; snprintf(reply, cap, "OK"); }
		else if (standalone) { choices(kRepeaterRoles, reply, cap); }
		else { choices(kCompanionRoles, reply, cap); }
	} else if (strcmp(name, "relay") == 0) {
		if (valueOf(kRelays, val, b)) { changed = p.relay != b; p.relay = b; snprintf(reply, cap, "OK"); }
		else { choices(kRelays, reply, cap); }
	} else if (strcmp(name, "relay.opaque") == 0) {
		if (zcmd::parseOnOff(val, b)) { changed = p.relay_opaque != b; p.relay_opaque = b; snprintf(reply, cap, "OK"); }
		else { snprintf(reply, cap, "Error: on|off|1|0"); }
	} else if (strcmp(name, "zerohop") == 0) {
		if (valueOf(kZeroHops, val, b)) { changed = p.zerohop != b; p.zerohop = b; snprintf(reply, cap, "OK"); }
		else { choices(kZeroHops, reply, cap); }
	} else if (strcmp(name, "zerohop.add") == 0) {
		zeroHopAdd(p, val, reply, cap, changed);
	} else if (strcmp(name, "zerohop.remove") == 0) {
		zeroHopRemove(p, val, reply, cap, changed);
	} else if (strcmp(name, "zerohop.clear") == 0) {
		zeroHopClear(p, reply, cap, changed);
	} else if (strcmp(name, "hops") == 0) {
		if (parseUint(val, 7, u)) { changed = p.hops != u; p.hops = (uint8_t)u; snprintf(reply, cap, "OK"); }
		else { snprintf(reply, cap, "Error: 0-7"); }
	} else if (strcmp(name, "nodeinfo") == 0) {
		if (parseUint(val, 604800, u)) {
			u = clampInterval(u, 600, 604800);
			changed = p.nodeinfo_s != u; p.nodeinfo_s = u;
			snprintf(reply, cap, "OK - %u s", (unsigned)u);
		} else { snprintf(reply, cap, "Error: seconds, 0 (never) or 600-604800"); }
	} else if (strcmp(name, "telemetry") == 0) {
		if (parseUint(val, 86400, u)) {
			u = clampInterval(u, 60, 86400);
			changed = p.telemetry_s != u; p.telemetry_s = u;
			snprintf(reply, cap, "OK - %u s", (unsigned)u);
		} else { snprintf(reply, cap, "Error: seconds, 0 (never) or 60-86400"); }
	} else if (strcmp(name, "channel") == 0) {
		setChannel(p, val, reply, cap, changed);
	} else if (strcmp(name, "channel.add") == 0) {
		channelAdd(p, val, reply, cap, res);
		changed = res.changed;
	} else if (strcmp(name, "channel.remove") == 0) {
		channelRemove(p, val, reply, cap, res);
		changed = res.changed;
	} else {
		snprintf(reply, cap, "Error: unknown Meshtastic setting");
	}
	res.changed = changed;
}

CmdResult handleCommand(RepeaterPrefs &p, const char *command, char *reply, size_t cap,
			bool standalone)
{
	const zcmd::Parsed line = zcmd::parse(command);

	if (!line.ok || line.proto != 't') {
		return {};
	}
	char name[24];
	const char *val = zcmd::splitValue(line.key, name, sizeof(name));
	CmdResult res = {};

	res.handled = true;
	if (!standalone && (strcmp(name, "channel") == 0 || strcmp(name, "telemetry") == 0)) {
		snprintf(reply, cap, "Error: not available here, use mt.channel.add and mt.channel.remove");
		return res;
	}
	if (standalone && (strncmp(name, "channel.", 8) == 0 || strcmp(name, "channels") == 0)) {
		snprintf(reply, cap, "Error: not available here, the node has one channel: mt.channel");
		return res;
	}
	if (line.get) {
		getSetting(p, name, reply, cap);
	} else {
		setSetting(p, name, val, reply, cap, standalone, res);
	}
	return res;
}

} /* namespace mt */
