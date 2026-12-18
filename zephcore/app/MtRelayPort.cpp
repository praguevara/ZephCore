/*
 * SPDX-License-Identifier: MIT
 * See MtRelayPort.h.
 */

#include "MtRelayPort.h"

#if IS_ENABLED(CONFIG_ZEPHTACORE_MESHTASTIC)

#include <helpers/meshtastic/MtConfig.h>
#include <helpers/meshtastic/MtDiscriminate.h>
#include <stdio.h>
#include <mesh/ContentionTracker.h>
#include <mesh/Utils.h>
#include <psa/crypto.h>
#include <zephyr/kernel.h>
#include <zephyr/random/random.h>
#include <string.h>

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(zephcore_mt, CONFIG_ZEPHCORE_MAIN_LOG_LEVEL);

/* The counter blocks of a frame share one key: it is imported once and kept until the next key. */
static bool aesEcb(const uint8_t *key, size_t key_len, const uint8_t in[16], uint8_t out[16])
{
	static uint8_t cached[32];
	static size_t cached_len;
	static psa_key_id_t cached_id;
	size_t n = 0;

	if (cached_len != key_len || memcmp(cached, key, key_len) != 0) {
		psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;

		if (cached_len) {
			psa_destroy_key(cached_id);
			cached_len = 0;
		}
		psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
		psa_set_key_bits(&attr, key_len * 8);
		psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_ENCRYPT);
		psa_set_key_algorithm(&attr, PSA_ALG_ECB_NO_PADDING);
		if (psa_import_key(&attr, key, key_len, &cached_id) != PSA_SUCCESS) {
			return false;
		}
		memcpy(cached, key, key_len);
		cached_len = key_len;
	}
	return psa_cipher_encrypt(cached_id, PSA_ALG_ECB_NO_PADDING, in, 16, out, 16, &n) == PSA_SUCCESS;
}

bool MtRelayPort::aesBlock(const uint8_t *key, size_t key_len, const uint8_t in[16],
			   uint8_t out[16])
{
	return aesEcb(key, key_len, in, out);
}

bool MtRelayPort::aesBlock256(const uint8_t key[32], const uint8_t in[16], uint8_t out[16])
{
	return aesEcb(key, 32, in, out);
}

void MtRelayPort::initSelf(mt::Bridge &bridge, const mesh::LocalIdentity &id, const char *name,
			   mesh::RNG &rng)
{
	char short_name[5];
	uint32_t seed = 0;

	rng.random((uint8_t *)&seed, sizeof(seed));
	mt::shortName(name, short_name);
	bridge.setSelf(mt::nodeFromPublicKey(id.pub_key), name, short_name, seed);
}

void MtRelayPort::sha256(const uint8_t *msg, size_t len, uint8_t out[32])
{
	mesh::Utils::sha256(out, 32, msg, (int)len);
}

static uint32_t random32()
{
	uint32_t r = 0;

	sys_csrand_get(&r, sizeof(r));
	return r;
}

static const mt::PkiCrypto kPki = {MtRelayPort::aesBlock256, MtRelayPort::sha256, random32};

void MtRelayPort::initPki(mt::Bridge &bridge, const mesh::LocalIdentity &id)
{
	uint8_t identity[PRV_KEY_SIZE + PUB_KEY_SIZE];

	if (id.writeTo(identity, PRV_KEY_SIZE) == PRV_KEY_SIZE) {
		bridge.setPki(&kPki, identity);
	}
	memset(identity, 0, sizeof(identity));
}

void MtRelayPort::renameSelf(mt::Bridge &bridge, const char *name)
{
	char short_name[5];

	mt::shortName(name, short_name);
	bridge.setNames(name, short_name);
}

static constexpr uint32_t kFirstNodeInfoMs = 30000;
static constexpr uint32_t kFirstTelemetryMs = 60000;

MtRelayPort::Policy MtRelayPort::policyFor(const mt::RepeaterPrefs &p)
{
	return {p.enable != 0, p.relay == mt::RELAY_ALL, mt::relayTxWindow(p.role),
		p.zerohop == mt::ZEROHOP_AUTO, p.zerohop_nodes};
}

bool MtRelayPort::advertPosition(const NodePrefs &p, uint32_t now_s, mt::Position &pos)
{
	if (p.advert_loc_policy == ADVERT_LOC_NONE || (p.node_lat == 0 && p.node_lon == 0)) {
		return false;
	}
	pos.has_lat = pos.has_lon = true;
	pos.lat_i = (int32_t)(p.node_lat * 1e7);
	pos.lon_i = (int32_t)(p.node_lon * 1e7);
	pos.time = now_s > kClockSetAfter ? now_s : 0;
	return true;
}

void MtRelayPort::apply(const mt::RepeaterPrefs &p)
{
	_bridge.setRole(p.role);
	_bridge.setHopLimit(p.hops);
	_bridge.setRelay(p.enable && p.relay != mt::RELAY_OFF && mt::roleRepeats(p.role));
	_bridge.setRelayOpaque(p.relay_opaque != 0);
}

void MtRelayPort::arm(uint32_t now_ms, const mt::RepeaterPrefs &p)
{
	if (p.enable && p.nodeinfo_s) {
		_nodeinfo.arm(now_ms, kFirstNodeInfoMs);
	} else {
		_nodeinfo.stop();
	}
	if (p.enable && p.telemetry_s) {
		_telemetry.arm(now_ms, kFirstTelemetryMs);
	} else {
		_telemetry.stop();
	}
}

bool MtRelayPort::sendNodeInfo(uint8_t channel, uint32_t now_ms, const mt::RepeaterPrefs &p)
{
	if (!nodeInfoClear(now_ms, p, true)) {
		return false;
	}

	uint8_t frame[mt::kMaxTxFrame];
	const size_t n = _bridge.buildNodeInfo(channel, frame, sizeof(frame));

	return n > 0 && sendNodeInfoFrame(frame, n, now_ms, mt::OwnFrame::Message);
}

void MtRelayPort::tick(uint32_t now_ms, const mt::RepeaterPrefs &p, uint8_t channel, Source &src)
{
	uint8_t frame[mt::kMaxTxFrame];

	if (_nodeinfo.due(now_ms)) {
		_nodeinfo.rearm(now_ms, p.enable, p.nodeinfo_s);
		size_t n;

		if (nodeInfoClear(now_ms, p, false) &&
		    (n = _bridge.buildNodeInfo(channel, frame, sizeof(frame))) > 0) {
			sendNodeInfoFrame(frame, n, now_ms, mt::OwnFrame::Message);
		}
		mt::Position pos = {};

		if (src.position(pos) && (n = _bridge.buildPosition(channel, pos, frame, sizeof(frame))) > 0) {
			send(frame, n);
		}
	}
	if (_telemetry.due(now_ms)) {
		_telemetry.rearm(now_ms, p.enable, p.telemetry_s);
		mt::DeviceMetrics m = {};
		size_t n;

		if (src.metrics(m) && (n = _bridge.buildTelemetry(channel, m, frame, sizeof(frame))) > 0) {
			send(frame, n);
		}
	}
}

static uint32_t uptimeS()
{
	return (uint32_t)(k_uptime_get() / 1000);
}

/* Channel utilisation above which no NodeInfo goes out (AirTime::max_channel_util_percent). */
static constexpr uint32_t kNodeInfoMaxUtil = 40;

void MtRelayPort::noteAirtime(uint32_t now_ms, uint32_t heard_ms)
{
	_util.note(now_ms, _mesh.getTotalAirTime() + _mesh.getReceiveAirTime() + heard_ms);
	_mt_util.note(now_ms, _mesh.getForeignAirTime() + heard_ms);
}

bool MtRelayPort::nodeInfoClear(uint32_t now_ms, const mt::RepeaterPrefs &p, bool short_timeout)
{
	const mesh::Radio *radio = _mesh.getRadio();
	const uint32_t timeout = mt::nodeInfoTimeoutMs(p.role, _online.count(uptimeS()),
						       radio->getActiveSpreadingFactor(),
						       radio->getActiveBandwidthKHzX10() / 10.0f);

	return _util.below(now_ms, kNodeInfoMaxUtil) && _nodeinfo_gate.clear(now_ms, timeout, short_timeout);
}

bool MtRelayPort::sendNodeInfoFrame(const uint8_t *frame, size_t len, uint32_t now_ms, mt::OwnFrame kind)
{
	if (!send(frame, len, kind)) {
		return false;
	}
	_nodeinfo_gate.sent(now_ms);
	return true;
}

void MtRelayPort::answerNodeInfo(const mt::NodeInfoAsk &ask, uint32_t now_ms, const mt::RepeaterPrefs &p,
				 uint8_t channel)
{
	uint8_t frame[mt::kMaxTxFrame];
	const bool asked_before = _nodeinfo_gate.askedRecently(ask.from, uptimeS());

	if (!ask.to_us || asked_before || !nodeInfoClear(now_ms, p, false)) {
		return;
	}
	const uint8_t on = ask.channel_id != mt::kNoChannel && _bridge.hasChannel(ask.channel_id) ? ask.channel_id
												      : channel;
	const size_t n = _bridge.buildNodeInfoReply(on, ask, frame, sizeof(frame));

	if (n > 0) {
		sendNodeInfoFrame(frame, n, now_ms, mt::OwnFrame::Answer);
	}
}

void MtRelayPort::sendNodeInfoSoon(uint32_t to, uint8_t channel, uint32_t now_ms, const mt::RepeaterPrefs &p)
{
	uint8_t frame[mt::kMaxTxFrame];
	size_t n;

	if (_bridge.hasPki() && nodeInfoClear(now_ms, p, true) &&
	    (n = _bridge.buildNodeInfoTo(channel, to, false, frame, sizeof(frame))) > 0) {
		sendNodeInfoFrame(frame, n, now_ms, mt::OwnFrame::Message);
	}
}

void MtRelayPort::sendAck(uint32_t to, uint32_t request_id, const uint8_t peer_pub[32], uint8_t hop_limit)
{
	uint8_t frame[mt::kMaxTxFrame];
	const size_t n = _bridge.buildAck(to, request_id, peer_pub, frame, sizeof(frame), hop_limit);

	if (n > 0) {
		send(frame, n, mt::OwnFrame::Ack);
	}
}

void MtRelayPort::answerTrace(const mt::TraceAsk &ask)
{
	uint8_t frame[mt::kMaxTxFrame];
	const size_t n = _bridge.buildTraceReply(ask, frame, sizeof(frame));

	if (n > 0) {
		send(frame, n, mt::OwnFrame::Answer);
	}
}

void MtRelayPort::startTrace(uint32_t node, uint8_t channel, uint32_t now_ms, char *reply, size_t cap)
{
	uint8_t frame[mt::kMaxTxFrame];
	uint32_t id = 0;
	const uint32_t wait_ms = _trace.waitMs(now_ms);

	if (node == mt::kBroadcast || node == _bridge.self()) {
		snprintf(reply, cap, "Error: not a node to trace");
		return;
	}
	if (wait_ms > 0) {
		snprintf(reply, cap, "Error: wait %us", (unsigned)((wait_ms + 999u) / 1000u));
		return;
	}
	const size_t n = _bridge.buildTraceStart(channel, node, frame, sizeof(frame), &id);

	if (n == 0 || !send(frame, n)) {
		snprintf(reply, cap, "Error: not sent");
		return;
	}
	_trace.started(node, id, now_ms);
	snprintf(reply, cap, "OK: trace sent to !%08x", (unsigned)node);
}

bool MtRelayPort::findNode(const char *target, uint32_t &node, char *reply, size_t cap) const
{
	uint32_t found[2];
	uint16_t suffix;

	if (mt::parseNode(target, node)) {
		return true;
	}
	if (!mt::parseNodeSuffix(target, suffix)) {
		snprintf(reply, cap, "Error: a node is 8 or the last 4 hex digits");
		return false;
	}
	const int n = _online.withSuffix(suffix, uptimeS(), found, 2);

	if (n == 1) {
		node = found[0];
		return true;
	}
	if (n == 0) {
		snprintf(reply, cap, "Error: no node ending in %04x heard in 2 h", (unsigned)suffix);
	} else {
		snprintf(reply, cap, "Error: %04x is !%08x, !%08x%s", (unsigned)suffix, (unsigned)found[0],
			 (unsigned)found[1], n > 2 ? "..." : "");
	}
	return false;
}

bool MtRelayPort::traceAnswered(const mt::TraceAnswer &answer, uint32_t now_ms)
{
	const bool ours = _trace.answered(answer.from, answer.request_id, answer.route, now_ms);

	if (answer.ack) {
		const mt::Nak ack = {answer.from, answer.id, mt::ROUTING_NONE, 0};

		sendNak(ack, answer.channel_id);
	}
	return ours;
}

void MtRelayPort::answerPosition(const mt::PositionAsk &ask, uint32_t now_ms, Source &src)
{
	uint8_t frame[mt::kMaxTxFrame];
	mt::Position pos = {};

	if (!_position_gate.clear(now_ms)) {
		return;
	}
	if (!src.position(pos)) {
		const mt::Nak nak = {ask.from, ask.id, mt::ROUTING_NO_RESPONSE, ask.reply_hops};

		sendNak(nak, ask.channel_id);
		return;
	}
	const size_t n = _bridge.buildPositionReply(ask, pos, frame, sizeof(frame));

	if (n > 0) {
		_position_gate.sent(now_ms);
		send(frame, n, mt::OwnFrame::Answer);
	}
}

void MtRelayPort::sendNak(const mt::Nak &nak, uint8_t channel)
{
	uint8_t frame[mt::kMaxTxFrame];
	const size_t n = _bridge.buildNak(channel, nak, frame, sizeof(frame));

	if (n > 0) {
		send(frame, n, mt::OwnFrame::Nak);
	}
}

bool MtRelayPort::isOnline(uint32_t node) const
{
	return _online.has(node, uptimeS());
}

bool MtRelayPort::nextAt(uint32_t &at_ms) const
{
	if (_nodeinfo.armed() && _telemetry.armed()) {
		at_ms = (int32_t)(_telemetry.at() - _nodeinfo.at()) < 0 ? _telemetry.at() : _nodeinfo.at();
		return true;
	}
	if (_nodeinfo.armed() || _telemetry.armed()) {
		at_ms = _nodeinfo.armed() ? _nodeinfo.at() : _telemetry.at();
		return true;
	}
	return false;
}

void MtRelayPort::formatStats(char *out, size_t cap) const
{
	snprintf(out, cap, "> heard=%u relayed=%u opaque=%u dropped=%u shed=%u long=%u kept=%u",
		 (unsigned)_stats.heard, (unsigned)_stats.relayed, (unsigned)_stats.opaque,
		 (unsigned)_stats.dropped, (unsigned)_stats.shed, (unsigned)_stats.too_long,
		 (unsigned)_stats.kept);
}

bool MtRelayPort::send(const uint8_t *frame, size_t len, mt::OwnFrame kind, int8_t snr_x4)
{
	const mt::TxWindow window = mt::ownTxWindow(kind);

	if (!_mesh.sendForeign(frame, (int)len, 1, drawDelay(window, snr_x4), (uint8_t)window, snr_x4)) {
		LOG_WRN("mt: frame not queued (len=%u)", (unsigned)len);
		return false;
	}
	return true;
}

uint32_t MtRelayPort::slotMs() const
{
	const mesh::Radio *radio = _mesh.getRadio();

	return mt::slotTimeMs(radio->getActiveSpreadingFactor(), radio->getActiveBandwidthKHzX10() / 10.0f);
}

uint32_t MtRelayPort::drawDelay(mt::TxWindow window, int8_t snr_x4)
{
	/* Sized as the sender of a frame we answer sizes its wait for our answer: from Meshtastic's
	 * channel utilisation, the frame that just ended included. */
	const uint32_t now_ms = k_uptime_get_32();

	noteAirtime(now_ms, _mesh.getHeardForeignAirTime());
	const uint32_t slots = mt::windowSlots(window, snr_x4, _mt_util.percent(now_ms));
	const uint32_t r = (uint32_t)_mesh.getRNG()->nextInt(0, (int)slots);

	return mt::windowDelayMs(window, snr_x4, slotMs(), r);
}

uint32_t MtRelayPort::contentionDelay(const mesh::Packet &packet)
{
	return drawDelay((mt::TxWindow)packet.tx_window, packet._snr);
}

/* Queues the repeat of a heard frame with the delay of the role. */
void MtRelayPort::queue(const uint8_t *relay, size_t len, const int8_t snr_x4,
			const Policy &policy)
{
	if (len > MAX_PACKET_PAYLOAD && mesh::ForeignTail::SLOTS == 0) {
		LOG_WRN("mt: relay too long (len=%u)", (unsigned)len);
		_stats.too_long++;
		return;
	}
	if (_mesh.foreignWaiting(relay, len)) {
		return;  /* already queued or on the air: not a new repeat */
	}
	if (!_mesh.relayForeign(relay, len, drawDelay(policy.relay_window, snr_x4),
				(uint8_t)policy.relay_window, snr_x4)) {
		LOG_WRN("mt: relay not queued (len=%u)", (unsigned)len);
		_stats.shed++;
		return;
	}
	_stats.relayed++;
}

/* Heard again with nothing to repeat. From a repeater, a late router's copy goes to the end
 * of its window. The originator sending it again changes nothing. */
void MtRelayPort::echoHeard(const uint8_t raw[], int len)
{
	mt::Header h;

	if (!mt::parseHeader(raw, (size_t)len, h) || h.fromOrigin()) {
		return;
	}
	_mesh.moveForeignWindow(raw, len, (uint8_t)mt::TxWindow::Late, (uint8_t)mt::TxWindow::LateHeard);
}

mt::RxResult MtRelayPort::unopened(const uint8_t raw[], int len, uint32_t self)
{
	return mt::looksLikeMeshCore(raw, (size_t)len, self) ? mt::RX_NOT_MESHTASTIC : mt::RX_IGNORED;
}

void MtRelayPort::noteDirect(const uint8_t raw[], int len, int8_t snr_x4)
{
	mt::Header h;

	if (mt::parseHeader(raw, (size_t)len, h) && h.from != _bridge.self() && h.fromOrigin()) {
		_neighbours.note(h.from, snr_x4, (uint32_t)(k_uptime_get() / 1000));
	}
}

/* A node whose frame opened is online (NodeDB::updateFrom). */
void MtRelayPort::noteOnline(const uint8_t raw[], int len)
{
	mt::Header h;

	if (mt::parseHeader(raw, (size_t)len, h)) {
		_online.heard(h.from, uptimeS());
	}
}

/* Zero hop: the repeat goes out with the hop_limit the frame came with. */
void MtRelayPort::keepHop(const uint8_t raw[], int len, uint8_t *relay, const Policy &policy)
{
	mt::Header h;

	if (policy.zerohop && mt::parseHeader(raw, (size_t)len, h) &&
	    _zerohop.keepsHop(h, policy.zerohop_nodes, _neighbours, (uint32_t)(k_uptime_get() / 1000))) {
		relay[12] = raw[12];
		_stats.kept++;
	}
}

mt::RxResult MtRelayPort::onFrame(const uint8_t raw[], int len, float snr, mt::Sink &sink,
				  const Policy &policy)
{
	if (!policy.enabled) {
		/* Off: the receiver hears MeshCore's sync word alone, so every frame is MeshCore's. */
		return mt::RX_NOT_MESHTASTIC;
	}
	uint8_t relay[mt::kMaxFrame];
	size_t relay_len = 0;
	mt::RelayClass cls;
	const int8_t snr_x4 = (int8_t)(snr * 4.0f);
	noteAirtime(k_uptime_get_32());
	mt::RxResult r = _bridge.handleFrame(raw, (size_t)len, snr_x4, sink, relay, &relay_len, &cls);

	if (r == mt::RX_NOT_MESHTASTIC) {
		/* Not opened on our channels: only a MeshCore-shaped frame goes on to the MeshCore stack. */
		r = unopened(raw, len, _bridge.self());
		if (r == mt::RX_IGNORED) {
			_stats.dropped++;
		}
		return r;
	}
	if (r == mt::RX_DROPPED) {
		return r;
	}
	_stats.heard++;
	noteDirect(raw, len, snr_x4);
	if (r == mt::RX_HANDLED) {
		noteOnline(raw, len);
	}
	if (r == mt::RX_OPAQUE) {
		_stats.opaque++;
	}
	if (r == mt::RX_DUPLICATE && relay_len == 0) {
		echoHeard(raw, len);
		return r;
	}
	if (relay_len > 0 && mt::repeatsInMode(policy.relay_all, cls)) {
		keepHop(raw, len, relay, policy);
		queue(relay, relay_len, snr_x4, policy);
	}
	return r;
}

#endif /* CONFIG_ZEPHTACORE_MESHTASTIC */
