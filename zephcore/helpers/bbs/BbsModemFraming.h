#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

#include "../../app/CompanionProtocol.h"
#include "../AdvertDataHelpers.h"
#include "../TxtDataHelpers.h"

namespace bbs {

/* Companion BLE #2 BBS modem binary opcodes (transported over GATT RX/TX). */
enum ModemOpcode : uint8_t {
	MODEM_CMD_LIST_CONTACTS = 0x01,
	MODEM_CMD_SEND_DM       = 0x02,
	MODEM_CMD_SELF_INFO     = 0x03,
	MODEM_CMD_COMPANION     = 0x04, /* [0x04][companion command frame] */

	MODEM_EVT_CONTACTS      = 0x81,
	MODEM_EVT_SEND_ACK      = 0x82,
	MODEM_EVT_RX_DM         = 0x83,
	MODEM_EVT_SELF_INFO     = 0x84,
	MODEM_EVT_COMPANION     = 0x85, /* [0x85][companion reply or push frame] */
};

/* Last byte of MODEM_EVT_SELF_INFO: capabilities supported by the modem. */
static constexpr uint8_t MODEM_CAP_COMPANION = 0x01;
static constexpr uint8_t MODEM_CAP_ROOM      = 0x02;
/* Second byte of MODEM_CMD_LIST_CONTACTS: each contact as a full record in MODEM_EVT_COMPANION. */
static constexpr uint8_t MODEM_CONTACTS_FULL = 0x01;

inline bool isBbsClientFrame(const char *text)
{
	return text != nullptr && strncmp(text, "@B1:", 4) == 0;
}

struct B1Sequence {
	const char *start;
	const char *end;
};

inline B1Sequence b1Sequence(const char *text)
{
	if (!isBbsClientFrame(text)) return {};
	const char *command_end = strchr(text + 4, ':');
	if (!command_end) return {};
	const char *start = command_end + 1;
	const char *end = start + strcspn(start, ":");
	if (end == start || end - start >= 12) return {};
	return {start, end};
}

inline bool replaceB1Sequence(char *out, size_t cap, const char *input, B1Sequence field,
			      const char *seq)
{
	if (!field.start) return false;
	const int len = snprintf(out, cap, "%.*s%s%s", (int)(field.start - input), input, seq, field.end);
	return len >= 0 && (size_t)len < cap;
}

inline bool isModemSequence(B1Sequence field)
{
	if (!field.start || field.end - field.start != 9 || field.start[0] != 'M') return false;
	for (const char* c = field.start + 1; c < field.end; ++c) {
		if ((*c < '0' || *c > '9') && (*c < 'a' || *c > 'f')) return false;
	}
	return true;
}

inline void putLe32(uint8_t *dst, uint32_t v)
{
	dst[0] = (uint8_t)(v & 0xffU);
	dst[1] = (uint8_t)((v >> 8) & 0xffU);
	dst[2] = (uint8_t)((v >> 16) & 0xffU);
	dst[3] = (uint8_t)((v >> 24) & 0xffU);
}

inline uint32_t getLe32(const uint8_t *src)
{
	return (uint32_t)src[0] |
	       ((uint32_t)src[1] << 8) |
	       ((uint32_t)src[2] << 16) |
	       ((uint32_t)src[3] << 24);
}

/* [0x84][pubkey6(6)][name_len(1)][name...][capabilities(1)] */
inline size_t encodeSelfInfo(uint8_t *out, size_t cap,
			     const uint8_t pubkey6[6], const char *node_name)
{
	if (!out || !pubkey6 || cap < 9) {
		return 0;
	}
	const char *name = node_name ? node_name : "";
	size_t nlen = strlen(name);
	if (nlen > cap - 9) {
		nlen = cap - 9;
	}
	if (nlen > 255) {
		nlen = 255;
	}
	out[0] = MODEM_EVT_SELF_INFO;
	memcpy(out + 1, pubkey6, 6);
	out[7] = (uint8_t)nlen;
	if (nlen > 0) {
		memcpy(out + 8, name, nlen);
	}
	out[8 + nlen] = MODEM_CAP_COMPANION | MODEM_CAP_ROOM;
	return 9 + nlen;
}

/* [0x82][status(1)][ack_le4][timeout_le4] */
inline size_t encodeSendAck(uint8_t *out, size_t cap,
			    uint8_t status, uint32_t expected_ack,
			    uint32_t est_timeout_ms)
{
	if (!out || cap < 10) {
		return 0;
	}
	out[0] = MODEM_EVT_SEND_ACK;
	out[1] = status;
	putLe32(out + 2, expected_ack);
	putLe32(out + 6, est_timeout_ms);
	return 10;
}

/* [0x83][pubkey6(6)][ts_le4][snr_i8(1)][text_len(1)][text...]; 0 when the text does not fit whole. */
inline size_t encodeRxDm(uint8_t *out, size_t cap,
			 const uint8_t pubkey6[6], uint32_t timestamp,
			 int8_t snr_q4, const char *text)
{
	if (!out || !pubkey6 || cap < 13) {
		return 0;
	}
	const char *t = text ? text : "";
	size_t tlen = strlen(t);
	if (tlen > cap - 13 || tlen > 255) {
		return 0;
	}
	out[0] = MODEM_EVT_RX_DM;
	memcpy(out + 1, pubkey6, 6);
	putLe32(out + 7, timestamp);
	out[11] = (uint8_t)snr_q4;
	out[12] = (uint8_t)tlen;
	if (tlen > 0) {
		memcpy(out + 13, t, tlen);
	}
	return 13 + tlen;
}

/* Parses [0x02][pubkey6(6)][text_len(1)][text...] into out_pubkey6 + NUL-terminated out_text. */
inline bool decodeSendDm(const uint8_t *in, size_t len,
			 uint8_t out_pubkey6[6], char *out_text, size_t out_text_cap)
{
	if (!in || !out_pubkey6 || !out_text || out_text_cap == 0 || len < 8) {
		return false;
	}
	if (in[0] != MODEM_CMD_SEND_DM) {
		return false;
	}
	size_t tlen = in[7];
	if (8 + tlen > len || tlen + 1 > out_text_cap) {
		return false;
	}
	memcpy(out_pubkey6, in + 1, 6);
	if (tlen > 0) {
		memcpy(out_text, in + 8, tlen);
	}
	out_text[tlen] = '\0';
	return true;
}

/* Header for [0x81][done_flag(1)][count(1)]. Caller fills entries via appendContactEntry(). */
inline size_t encodeContactsChunkHeader(uint8_t *out, size_t cap, bool done)
{
	if (!out || cap < 3) {
		return 0;
	}
	out[0] = MODEM_EVT_CONTACTS;
	out[1] = done ? 1 : 0;
	out[2] = 0;
	return 3;
}

/* Appends [pubkey6(6)][type(1)][name_len(1)][name...] and increments header count. */
inline bool appendContactEntry(uint8_t *buf, size_t cap, size_t &used,
			       const uint8_t pubkey6[6], uint8_t type,
			       const char *name)
{
	if (!buf || !pubkey6 || used < 3 || used > cap) {
		return false;
	}
	const char *n = name ? name : "";
	size_t nlen = strlen(n);
	if (nlen > 31) {
		nlen = 31;
	}
	size_t entry_len = 8 + nlen;
	if (used + entry_len > cap || buf[2] == 255) {
		return false;
	}
	memcpy(buf + used, pubkey6, 6);
	buf[used + 6] = type;
	buf[used + 7] = (uint8_t)nlen;
	if (nlen > 0) {
		memcpy(buf + used + 8, n, nlen);
	}
	used += entry_len;
	buf[2]++;
	return true;
}

/* The companion commands a modem client may send: those of a repeater session. */
inline bool isTunnelAllowed(const uint8_t *frame, size_t len)
{
	if (!frame || len == 0) {
		return false;
	}
	switch (frame[0]) {
	case CMD_SEND_TXT_MSG:
		return len > 1 && frame[1] == TXT_TYPE_CLI_DATA;
	case CMD_SEND_SELF_ADVERT:
	case CMD_SEND_LOGIN:
	case CMD_SEND_STATUS_REQ:
	case CMD_SEND_TRACE_PATH:
	case CMD_SEND_BINARY_REQ:
		return true;
	default:
		return false;
	}
}

/* True for plain-text room messages tunneled through MODEM_CMD_COMPANION. */
inline bool isRoomTextTunnelAllowed(const uint8_t *frame, size_t len, uint8_t contact_type)
{
	return frame && len >= 14 && frame[0] == CMD_SEND_TXT_MSG &&
	       frame[1] == TXT_TYPE_PLAIN && contact_type == ADV_TYPE_ROOM;
}

/* Signed room post in V2 message frame:
 * [0x07][pubkey6][path_len=0xFF][TXT_TYPE_SIGNED_PLAIN][ts_le4][sender_prefix(4)][text...] */
inline size_t encodeSignedMsg(uint8_t *out, size_t cap, const uint8_t pubkey6[6],
			      uint32_t timestamp, const uint8_t sender_prefix[4], const char *text)
{
	if (!out || !pubkey6 || !sender_prefix || !text || cap < 17) {
		return 0;
	}
	out[0] = PACKET_CONTACT_MSG_RECV;
	memcpy(out + 1, pubkey6, 6);
	out[7] = 0xff;
	out[8] = TXT_TYPE_SIGNED_PLAIN;
	putLe32(out + 9, timestamp);
	memcpy(out + 13, sender_prefix, 4);
	size_t tlen = strlen(text);
	if (tlen > cap - 17) {
		tlen = cap - 17;
	}
	memcpy(out + 17, text, tlen);
	return 17 + tlen;
}

/* [0x85][companion frame...], the frame clipped to what fits. */
inline size_t encodeCompanion(uint8_t *out, size_t cap, const uint8_t *frame, size_t len)
{
	if (!out || !frame || cap < 2 || len == 0) {
		return 0;
	}
	if (len > cap - 1) {
		len = cap - 1;
	}
	out[0] = MODEM_EVT_COMPANION;
	memcpy(out + 1, frame, len);
	return 1 + len;
}

/* A CLI reply as the app's V2 message frame:
 * [0x07][pubkey6][path_len=0xFF][txt_type][ts_le4][text...] */
inline size_t encodeCliReply(uint8_t *out, size_t cap, const uint8_t pubkey6[6],
			     uint32_t timestamp, const char *text)
{
	if (!out || !pubkey6 || !text || cap < 13) {
		return 0;
	}
	out[0] = PACKET_CONTACT_MSG_RECV;
	memcpy(out + 1, pubkey6, 6);
	out[7] = 0xff;
	out[8] = TXT_TYPE_CLI_DATA;
	putLe32(out + 9, timestamp);
	size_t tlen = strlen(text);
	if (tlen > cap - 13) {
		tlen = cap - 13;
	}
	memcpy(out + 13, text, tlen);
	return 13 + tlen;
}

/* The modem's own copy of CompanionMesh's pending request slots. */
struct ModemPending {
	uint32_t login;
	uint32_t status;
	uint32_t telemetry;
	uint32_t discovery;
	uint32_t req;
};

/* True when a response from sender_key answers a modem request. One tagged for
 * a request of the app is left to the app. */
inline bool answersModem(const ModemPending &modem, uint32_t app_req, uint32_t app_telemetry,
			 const uint8_t *sender_key, const uint8_t *data, size_t len)
{
	if (len < 4) {
		return false;
	}
	uint32_t tag;
	memcpy(&tag, data, 4);
	if ((app_req && tag == app_req) || (app_telemetry && tag == app_telemetry)) {
		return false;
	}
	if (modem.login && memcmp(&modem.login, sender_key, 4) == 0) {
		return true;
	}
	if (len == 4) {
		return false;
	}
	return (modem.req && tag == modem.req) ||
	       (modem.status && memcmp(&modem.status, sender_key, 4) == 0);
}

static constexpr size_t CONTACT_NAME_MAX = 31;
static constexpr size_t CONTACTS_CHUNK_MIN_CAP = 3 + 8 + CONTACT_NAME_MAX;

/* One MODEM_EVT_CONTACTS chunk of at most max_entries contacts, from index
 * first of total; next_out is where the next chunk starts. get(i, pk6, type,
 * name) fills one contact or returns false to skip index i. The chunk that
 * reaches total has done=1, so a list always ends with one, empty if need be. */
template <typename GetContact>
size_t buildContactsChunk(uint8_t *out, size_t cap, int first, int total, uint8_t max_entries,
			  GetContact get, int &next_out)
{
	next_out = first;
	if (cap < CONTACTS_CHUNK_MIN_CAP || max_entries == 0) {
		return 0;
	}
	size_t used = encodeContactsChunkHeader(out, cap, false);
	int i = first;
	for (; i < total && out[2] < max_entries; i++) {
		uint8_t pk6[6];
		uint8_t type = 0;
		char name[CONTACT_NAME_MAX + 1];
		if (!get(i, pk6, type, name)) {
			continue;
		}
		if (!appendContactEntry(out, cap, used, pk6, type, name)) {
			break;
		}
	}
	next_out = i;
	if (i >= total) {
		out[1] = 1;
	}
	return used;
}

} // namespace bbs
