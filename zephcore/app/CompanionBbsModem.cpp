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

/* False leaves the DM to the app's path: no subscribed client, a full
 * queue, or a text that does not fit one modem frame whole. */
bool CompanionMesh::bbsModemTakeMessage(const ContactInfo &contact, mesh::Packet *pkt,
					uint32_t sender_timestamp, const char *text)
{
	if (!bbs::isBbsClientFrame(text) || !zephcore_ble_bbs_is_active()) {
		return false;
	}
	uint8_t frame[MAX_FRAME_SIZE];
	int8_t snr_q4 = pkt ? (int8_t)(pkt->getSNR() * 4.0f) : 0;
	size_t n = bbs::encodeRxDm(frame, sizeof(frame), contact.id.pub_key,
				   sender_timestamp, snr_q4, text);
	return n > 0 && zephcore_ble_bbs_send(frame, n);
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
	while (_bbs_contacts_active) {
		if (!zephcore_ble_bbs_is_active()) {
			_bbs_contacts_active = false;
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
		if (n == 0 || !zephcore_ble_bbs_send(chunk, n)) {
			return;
		}
		_bbs_contacts_next = next;
		if (chunk[1]) {
			_bbs_contacts_active = false;
		}
	}
}

void CompanionMesh::handleBbsModemFrame(const uint8_t *data, size_t len)
{
	if (!data || len == 0) {
		return;
	}

	uint8_t op = data[0];
	if (op == bbs::MODEM_CMD_SELF_INFO) {
		uint8_t rsp[48];
		size_t n = bbs::encodeSelfInfo(rsp, sizeof(rsp), self_id.pub_key, prefs.node_name);
		if (n > 0) {
			zephcore_ble_bbs_send(rsp, n);
		}
		return;
	}

	if (op == bbs::MODEM_CMD_LIST_CONTACTS) {
		_bbs_contacts_next = 0;
		_bbs_contacts_active = true;
		bbsModemPump();
		return;
	}

	if (op == bbs::MODEM_CMD_SEND_DM) {
		uint8_t pk6[6];
		char text[MAX_FRAME_SIZE];
		uint8_t ack_rsp[16];

		if (!bbs::decodeSendDm(data, len, pk6, text, sizeof(text))) {
			size_t n = bbs::encodeSendAck(ack_rsp, sizeof(ack_rsp), 3, 0, 0);
			zephcore_ble_bbs_send(ack_rsp, n);
			return;
		}
		ContactInfo *contact = lookupContactByPubKey(pk6, 6);
		if (!contact) {
			size_t n = bbs::encodeSendAck(ack_rsp, sizeof(ack_rsp), 1, 0, 0);
			zephcore_ble_bbs_send(ack_rsp, n);
			return;
		}

		uint32_t ts = getRTCClock()->getCurrentTimeUnique();
		uint32_t expected_ack = 0, est_timeout = 0;
		int result = sendMessage(*contact, ts, 0, text, expected_ack, est_timeout);
		if (result != MSG_SEND_FAILED && expected_ack) {
			addPendingAck(expected_ack, contactIndexOf(*contact));
		}
		uint8_t st = (result != MSG_SEND_FAILED) ? 0 : 2;
		size_t n = bbs::encodeSendAck(ack_rsp, sizeof(ack_rsp), st, expected_ack, est_timeout);
		zephcore_ble_bbs_send(ack_rsp, n);
		return;
	}

	LOG_DBG("bbs_modem: unknown op 0x%02x len=%u", op, (unsigned)len);
}

#endif /* CONFIG_ZEPHCORE_COMPANION_BBS_BLE */
