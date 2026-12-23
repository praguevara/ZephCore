/*
 * SPDX-License-Identifier: MIT
 * Zephtacore: the companion's BBS modem, a second BLE GATT service that carries
 * @B1: direct messages and repeater commands for a BBS client
 * (helpers/bbs/BbsModemFraming.h).
 */

#include "CompanionMesh.h"

#if IS_ENABLED(CONFIG_ZEPHCORE_COMPANION_BBS_BLE)

#include <adapters/ble/ZephyrBLE.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/logging/log.h>
LOG_MODULE_DECLARE(zephcore_companion, CONFIG_ZEPHCORE_MAIN_LOG_LEVEL);

/* How long the modem's commands can still claim a mesh response. */
static constexpr int64_t BBS_ANSWER_WAIT_MS = 60000;

bool CompanionMesh::bbsModemTakeMessage(const ContactInfo &contact, mesh::Packet *pkt,
					uint32_t sender_timestamp, const char *text)
{
	const auto field = bbs::b1Sequence(text);
	if (!bbs::isModemSequence(field)) return false;
	for (const auto& request : _bbs_requests) {
		if (!request.session || !contact.id.matches(request.peer)) continue;
		char wire[10];
		snprintf(wire, sizeof(wire), "M%08x", (unsigned)request.wire_seq);
		if (memcmp(field.start, wire, 9) != 0) continue;
		char reply[MAX_FRAME_SIZE];
		if (!bbs::replaceB1Sequence(reply, sizeof(reply), text, field, request.client_seq)) return true;
		uint8_t frame[MAX_FRAME_SIZE];
		int8_t snr_q4 = pkt ? (int8_t)(pkt->getSNR() * 4.0f) : 0;
		const size_t len = bbs::encodeRxDm(frame, sizeof(frame), contact.id.pub_key,
						  sender_timestamp, snr_q4, reply);
		if (len) zephcore_ble_bbs_send(request.session, frame, len);
		break;
	}
	// Modem responses belong only to the session that sent the request.
	return true;
}

/* The contact's index in the table, as CMD_SEND_TXT_MSG gives addPendingAck(); -1 if gone. */
int CompanionMesh::contactIndexOf(const ContactInfo &contact)
{
	ContactInfo ci;
	for (int k = 0; k < getNumContacts(); k++) {
		if (getContactByIdx(k, ci) && ci.id.matches(contact.id)) {
			return k;
		}
	}
	return -1;
}

bool CompanionMesh::bbsModemSend(uint32_t session, const uint8_t *data, size_t len)
{
	uint8_t frame[MAX_FRAME_SIZE];
	const size_t n = bbs::encodeCompanion(frame, sizeof(frame), data, len);
	return n && zephcore_ble_bbs_send(session, frame, n);
}

/* Until bbsModemLeave(), the pending slots are the modem's and writeFrame()
 * answers the modem, so neither link touches the other's requests. */
void CompanionMesh::bbsModemEnter(uint32_t session)
{
	_bbs_reply = session;
	bbsModemSwapPending();
}

void CompanionMesh::bbsModemLeave()
{
	bbsModemSwapPending();
	_bbs_reply = 0;
}

void CompanionMesh::bbsModemSwapPending()
{
	auto swap = [](uint32_t &a, uint32_t &b) {
		const uint32_t held = a;
		a = b;
		b = held;
	};
	swap(_pending_login, _bbs_pending.login);
	swap(_pending_status, _bbs_pending.status);
	swap(_pending_telemetry, _bbs_pending.telemetry);
	swap(_pending_discovery, _bbs_pending.discovery);
	swap(_pending_req, _bbs_pending.req);
}

bool CompanionMesh::bbsModemAwaiting() const
{
	return _bbs_owner && _bbs_owner == zephcore_ble_bbs_session() &&
	       k_uptime_get() < _bbs_answer_by;
}

void CompanionMesh::bbsModemTrackRoom(const uint8_t pk6[6])
{
	if (bbsModemHasRoom(pk6)) {
		return;
	}
	if (_bbs_room_count < BBS_MAX_ROOM_PEERS) {
		memcpy(_bbs_room_peers[_bbs_room_count++], pk6, 6);
	} else {
		memmove(_bbs_room_peers[0], _bbs_room_peers[1], (BBS_MAX_ROOM_PEERS - 1) * 6);
		memcpy(_bbs_room_peers[BBS_MAX_ROOM_PEERS - 1], pk6, 6);
	}
}

bool CompanionMesh::bbsModemHasRoom(const uint8_t pk6[6]) const
{
	for (uint8_t i = 0; i < _bbs_room_count; i++) {
		if (memcmp(_bbs_room_peers[i], pk6, 6) == 0) {
			return true;
		}
	}
	return false;
}

/* Calls the handlers directly: handleCmdFrame() would also reach the v-contact's
 * local CLI. */
void CompanionMesh::bbsModemCommand(uint32_t session, const uint8_t *data, size_t len)
{
	if (session != _bbs_owner) {
		_bbs_owner = session;
		_bbs_pending = {};
		_bbs_trace_tag = 0;
		_bbs_cli_waiting = false;
		_bbs_room_count = 0;
	}
	bbsModemEnter(session);
	bool room_text = false;
	if (!bbs::isTunnelAllowed(data, len)) {
		if (data && len >= 14 && data[0] == CMD_SEND_TXT_MSG && data[1] == TXT_TYPE_PLAIN) {
			ContactInfo *c = lookupContactByPubKey(&data[7], 6);
			room_text = c && bbs::isRoomTextTunnelAllowed(data, len, c->type);
		}
		if (!room_text) {
			writeErrFrame(ERR_UNSUPPORTED);
			bbsModemLeave();
			return;
		}
	}
	if (data[0] != CMD_SEND_SELF_ADVERT) {
		_bbs_answer_by = k_uptime_get() + BBS_ANSWER_WAIT_MS;
	}
	switch (data[0]) {
	case CMD_SEND_TXT_MSG:
		if (!room_text && len >= 13) {
			memcpy(_bbs_cli_peer, &data[7], sizeof(_bbs_cli_peer));
			_bbs_cli_waiting = true;
		}
		handleCmdSendTxtMsg(data, len);
		break;
	case CMD_SEND_TRACE_PATH:
		if (len >= 5) {
			memcpy(&_bbs_trace_tag, &data[1], sizeof(_bbs_trace_tag));
		}
		handleCmdSendTracePath(data, len);
		break;
	case CMD_SEND_SELF_ADVERT:
		handleCmdSendSelfAdvert(data, len);
		break;
	case CMD_SEND_LOGIN:
		if (len >= 1 + PUB_KEY_SIZE) {
			ContactInfo *c = lookupContactByPubKey(&data[1], PUB_KEY_SIZE);
			if (c && c->type == ADV_TYPE_ROOM) {
				bbsModemTrackRoom(c->id.pub_key);
			}
		}
		handleCmdSendLogin(data, len);
		break;
	case CMD_SEND_STATUS_REQ:
		handleCmdSendStatusReq(data, len);
		break;
	case CMD_SEND_BINARY_REQ:
		handleCmdSendBinaryReq(data, len);
		break;
	}
	bbsModemLeave();
}

bool CompanionMesh::bbsModemTakeResponse(const ContactInfo &contact, const uint8_t *data, uint8_t len)
{
	if (bbsReplying() || !bbsModemAwaiting() ||
	    !bbs::answersModem(_bbs_pending, _pending_req, _pending_telemetry, contact.id.pub_key,
			       data, len)) {
		return false;
	}
	bbsModemEnter(_bbs_owner);
	onContactResponse(contact, data, len);
	bbsModemLeave();
	return true;
}

bool CompanionMesh::bbsModemTakeTrace(uint32_t tag, const uint8_t *frame, size_t len)
{
	if (!_bbs_trace_tag || tag != _bbs_trace_tag || !bbsModemAwaiting()) {
		return false;
	}
	_bbs_trace_tag = 0;
	bbsModemSend(_bbs_owner, frame, len);
	return true;
}

bool CompanionMesh::bbsModemTakeSignedMessage(const ContactInfo &contact, mesh::Packet *pkt,
					      uint32_t sender_timestamp,
					      const uint8_t *sender_prefix, const char *text)
{
	(void)pkt;
	if (!_bbs_owner || _bbs_owner != zephcore_ble_bbs_session() ||
	    !sender_prefix || !text || !bbsModemHasRoom(contact.id.pub_key)) {
		return false;
	}
	uint8_t frame[MAX_FRAME_SIZE - 1];
	const size_t len = bbs::encodeSignedMsg(frame, sizeof(frame), contact.id.pub_key,
						sender_timestamp, sender_prefix, text);
	/* A post the link cannot take stays in the app's queue: its ACK has advanced the room. */
	return len && bbsModemSend(_bbs_owner, frame, len);
}

/* A CLI reply has no tag: the next one from the node the modem commanded is its. */
bool CompanionMesh::bbsModemTakeCliReply(const ContactInfo &contact, uint32_t sender_timestamp,
					 const char *text)
{
	if (!_bbs_cli_waiting || !bbsModemAwaiting() ||
	    memcmp(contact.id.pub_key, _bbs_cli_peer, sizeof(_bbs_cli_peer)) != 0) {
		return false;
	}
	_bbs_cli_waiting = false;
	uint8_t frame[MAX_FRAME_SIZE - 1];
	const size_t len = bbs::encodeCliReply(frame, sizeof(frame), contact.id.pub_key,
					       sender_timestamp, text);
	bbsModemSend(_bbs_owner, frame, len);
	return true;
}

/* The next contact as a full record, or the chunk that ends the listing. */
size_t CompanionMesh::bbsModemContactRecord(uint8_t *out, size_t cap, int &next)
{
	ContactInfo ci;
	while (next < getNumContacts()) {
		if (getContactByIdx(next++, ci) && ci.type != ADV_TYPE_NONE) {
			uint8_t record[CONTACT_FRAME_SIZE];
			const size_t len = serializeContact(record, ci, PACKET_CONTACT);
			return bbs::encodeCompanion(out, cap, record, len);
		}
	}
	return bbs::encodeContactsChunkHeader(out, cap, true);
}

/* Queues contact chunks while the modem's TX queue takes them; the cursor
 * moves only past a chunk the queue accepted. A full queue resumes on the
 * next modem event (TX complete); a lost client ends the listing. */
void CompanionMesh::bbsModemPump()
{
	while (_bbs_contacts_session) {
		if (_bbs_contacts_session != zephcore_ble_bbs_session()) {
			_bbs_contacts_session = 0;
			return;
		}
		uint8_t chunk[MAX_FRAME_SIZE];
		int next = _bbs_contacts_next;
		size_t n = _bbs_contacts_full ? bbsModemContactRecord(chunk, sizeof(chunk), next)
					      : bbs::buildContactsChunk(
			chunk, sizeof(chunk), _bbs_contacts_next, getNumContacts(), 4,
			[this](int i, uint8_t pk6[6], uint8_t &type, char *name) {
				ContactInfo ci;
				if (!getContactByIdx(i, ci) || ci.type == ADV_TYPE_NONE) {
					return false;
				}
				memcpy(pk6, ci.id.pub_key, 6);
				type = ci.type;
				snprintf(name, bbs::CONTACT_NAME_MAX + 1, "%s", ci.name);
				return true;
			},
			next);
		if (n == 0 || !zephcore_ble_bbs_send(_bbs_contacts_session, chunk, n)) {
			return;
		}
		_bbs_contacts_next = next;
		if (chunk[0] == bbs::MODEM_EVT_CONTACTS && chunk[1]) {
			_bbs_contacts_session = 0;
		}
	}
}

void CompanionMesh::handleBbsModemFrame(uint32_t session, const uint8_t *data, size_t len)
{
	if (!data || len == 0 || session != zephcore_ble_bbs_session()) {
		return;
	}

	uint8_t op = data[0];
	if (op == bbs::MODEM_CMD_SELF_INFO) {
		uint8_t rsp[48];
		size_t n = bbs::encodeSelfInfo(rsp, sizeof(rsp), self_id.pub_key, prefs.node_name);
		if (n > 0) {
			zephcore_ble_bbs_send(session, rsp, n);
		}
		return;
	}

	if (op == bbs::MODEM_CMD_LIST_CONTACTS) {
		_bbs_contacts_next = 0;
		_bbs_contacts_full = len > 1 && data[1] == bbs::MODEM_CONTACTS_FULL;
		_bbs_contacts_session = session;
		bbsModemPump();
		return;
	}

	if (op == bbs::MODEM_CMD_COMPANION) {
		bbsModemCommand(session, data + 1, len - 1);
		return;
	}

	if (op == bbs::MODEM_CMD_SEND_DM) {
		uint8_t pk6[6];
		char text[MAX_FRAME_SIZE];
		uint8_t ack_rsp[16];

		if (!bbs::decodeSendDm(data, len, pk6, text, sizeof(text))) {
			size_t n = bbs::encodeSendAck(ack_rsp, sizeof(ack_rsp), 3, 0, 0);
			zephcore_ble_bbs_send(session, ack_rsp, n);
			return;
		}
		ContactInfo *contact = lookupContactByPubKey(pk6, 6);
		if (!contact) {
			size_t n = bbs::encodeSendAck(ack_rsp, sizeof(ack_rsp), 1, 0, 0);
			zephcore_ble_bbs_send(session, ack_rsp, n);
			return;
		}

		const auto field = bbs::b1Sequence(text);
		if (!field.start) {
			size_t n = bbs::encodeSendAck(ack_rsp, sizeof(ack_rsp), 3, 0, 0);
			zephcore_ble_bbs_send(session, ack_rsp, n);
			return;
		}
		uint32_t ts = getRTCClock()->getCurrentTimeUnique();
		if (!_bbs_wire_seq) getRNG()->random((uint8_t *)&_bbs_wire_seq, sizeof(_bbs_wire_seq));
		const uint32_t wire_seq = ++_bbs_wire_seq;
		char wire[10], outbound[MAX_FRAME_SIZE];
		snprintf(wire, sizeof(wire), "M%08x", (unsigned)wire_seq);
		uint32_t expected_ack = 0, est_timeout = 0;
		int result = MSG_SEND_FAILED;
		if (bbs::replaceB1Sequence(outbound, sizeof(outbound), text, field, wire)) {
			result = sendCompanionText(*contact, ts, 0, outbound, expected_ack, est_timeout);
		}
		if (result != MSG_SEND_FAILED) {
			auto& request = _bbs_requests[_bbs_request_next];
			_bbs_request_next = (_bbs_request_next + 1) % (sizeof(_bbs_requests) / sizeof(_bbs_requests[0]));
			request.session = session;
			request.wire_seq = wire_seq;
			memcpy(request.peer, contact->id.pub_key, sizeof(request.peer));
			size_t seq_len = field.end - field.start;
			memcpy(request.client_seq, field.start, seq_len);
			request.client_seq[seq_len] = '\0';
			if (expected_ack) addPendingAck(expected_ack, contactIndexOf(*contact),
							 result == MSG_SEND_SENT_DIRECT ? contact : nullptr, est_timeout);
		}
		uint8_t st = (result != MSG_SEND_FAILED) ? 0 : 2;
		size_t n = bbs::encodeSendAck(ack_rsp, sizeof(ack_rsp), st, expected_ack, est_timeout);
		zephcore_ble_bbs_send(session, ack_rsp, n);
		return;
	}

	LOG_DBG("bbs_modem: unknown op 0x%02x len=%u", op, (unsigned)len);
}

#endif /* CONFIG_ZEPHCORE_COMPANION_BBS_BLE */
