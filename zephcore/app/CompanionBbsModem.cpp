/*
 * SPDX-License-Identifier: MIT
 * Zephtacore: the companion's BBS modem, a second BLE GATT service that carries
 * @B1: direct messages for a BBS client (helpers/bbs/BbsModemFraming.h).
 */

#include "CompanionMesh.h"

#if IS_ENABLED(CONFIG_ZEPHCORE_COMPANION_BBS_BLE)

#include <adapters/ble/ZephyrBLE.h>
#include <helpers/bbs/BbsModemFraming.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/logging/log.h>
LOG_MODULE_DECLARE(zephcore_companion, CONFIG_ZEPHCORE_MAIN_LOG_LEVEL);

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
		size_t n = bbs::buildContactsChunk(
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
		if (chunk[1]) {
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
		_bbs_contacts_session = session;
		bbsModemPump();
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
			result = sendMessage(*contact, ts, 0, outbound, expected_ack, est_timeout);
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
			if (expected_ack) addPendingAck(expected_ack, contactIndexOf(*contact));
		}
		uint8_t st = (result != MSG_SEND_FAILED) ? 0 : 2;
		size_t n = bbs::encodeSendAck(ack_rsp, sizeof(ack_rsp), st, expected_ack, est_timeout);
		zephcore_ble_bbs_send(session, ack_rsp, n);
		return;
	}

	LOG_DBG("bbs_modem: unknown op 0x%02x len=%u", op, (unsigned)len);
}

#endif /* CONFIG_ZEPHCORE_COMPANION_BBS_BLE */
