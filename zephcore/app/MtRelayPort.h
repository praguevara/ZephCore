/*
 * SPDX-License-Identifier: MIT
 * Zephtacore: what the companion and the repeater share of the Meshtastic
 * side, driven by the same mt. settings: hears a frame through the bridge,
 * repeats it with the timing of the role,
 * and sends what we originate (NodeInfo, and what the role adds).
 */

#pragma once

#include <helpers/NeighbourList.h>
#include <helpers/NodePrefs.h>
#include <helpers/meshtastic/MtBridge.h>
#include <helpers/meshtastic/MtConfig.h>
#include <helpers/meshtastic/MtNodeInfo.h>
#include <helpers/meshtastic/MtPolicy.h>
#include <helpers/meshtastic/MtTrace.h>
#include <helpers/meshtastic/MtZeroHop.h>
#include <mesh/Mesh.h>

class MtRelayPort {
public:
	struct Policy {
		bool enabled;    /* off: nothing is heard or repeated as Meshtastic */
		bool relay_all;  /* false: all but mt::RelayClass::Other */
		mt::TxWindow relay_window;  /* the window of this role's repeats */
		bool zerohop;    /* hops are kept for what a fixed neighbour repeated */
		const uint32_t *zerohop_nodes;  /* mt::kZeroHopNodesMax nodes listed by hand */
	};
	struct Stats {
		uint32_t heard, relayed, opaque, dropped, shed, too_long, kept;
	};
	/* What a role adds to the NodeInfo: its position and its metrics, if it has them. */
	struct Source {
		virtual ~Source() {}
		virtual bool position(mt::Position &) { return false; }
		virtual bool metrics(mt::DeviceMetrics &) { return false; }
	};

	/* Unix time of 2023-11-14: an earlier clock was never set. */
	static constexpr uint32_t kClockSetAfter = 1700000000u;

	MtRelayPort(mesh::Mesh &mesh, mt::Bridge &bridge) : _mesh(mesh), _bridge(bridge) {}

	/* The bridge's block function, AES-128 or AES-256 by the key length. */
	static bool aesBlock(const uint8_t *key, size_t key_len, const uint8_t in[16], uint8_t out[16]);
	/* The same with an AES-256 key, for the PKI code. */
	static bool aesBlock256(const uint8_t key[32], const uint8_t in[16], uint8_t out[16]);
	/* SHA-256 through PSA, like the rest of the crypto. */
	static void sha256(const uint8_t *msg, size_t len, uint8_t out[32]);
	/* Our node number, names and packet id seed. */
	static void initSelf(mt::Bridge &bridge, const mesh::LocalIdentity &id, const char *name,
			     mesh::RNG &rng);

	/* Our PKI key pair, derived from the node identity (ADR 0012); our NodeInfo then carries
	 * the public key. */
	static void initPki(mt::Bridge &bridge, const mesh::LocalIdentity &id);

	/* The node was renamed. */
	static void renameSelf(mt::Bridge &bridge, const char *name);

	static Policy policyFor(const mt::RepeaterPrefs &p);
	/* The position MeshCore adverts carry, false when they carry none; time 0 while the clock
	 * is unset. */
	static bool advertPosition(const NodePrefs &p, uint32_t now_s, mt::Position &pos);

	/* Puts the settings into the bridge. Channels and keys are the role's. */
	void apply(const mt::RepeaterPrefs &p);
	/* First NodeInfo (and telemetry) soon after boot or after a change. */
	void arm(uint32_t now_ms, const mt::RepeaterPrefs &p);
	/* Sends what is due on this channel. */
	void tick(uint32_t now_ms, const mt::RepeaterPrefs &p, uint8_t channel, Source &src);

	/* The radio may have been busy: after each frame heard or sent. heard_ms: the airtime of a
	 * Meshtastic frame being handled, which the Dispatcher counts only once it is. */
	void noteAirtime(uint32_t now_ms, uint32_t heard_ms = 0);
	/* A node asked for a NodeInfo: ours answers it as Meshtastic's NodeInfoModule would,
	 * on the channel it came on, or on channel when it came as PKI. */
	void answerNodeInfo(const mt::NodeInfoAsk &ask, uint32_t now_ms, const mt::RepeaterPrefs &p,
			    uint8_t channel);
	/* Our NodeInfo to a node that is waiting for it (it lacks our key), on the short timeout,
	 * once we have a key. */
	void sendNodeInfoSoon(uint32_t to, uint8_t channel, uint32_t now_ms, const mt::RepeaterPrefs &p);
	/* The ACK of request_id to its sender, sealed with its key peer_pub. */
	void sendAck(uint32_t to, uint32_t request_id, const uint8_t peer_pub[32], uint8_t hop_limit);
	/* Our answer to a traceroute, as TraceRouteModule's. */
	void answerTrace(const mt::TraceAsk &ask);
	/* "set z.mt.trace <node>": our traceroute to node on channel, as TraceRouteModule's, the
	 * next one 30 s after the last; reply says it went out or why not. */
	void startTrace(uint32_t node, uint8_t channel, uint32_t now_ms, char *reply, size_t cap);
	/* The node target names: 8 hex digits, or the last 4 of a node heard in the last 2 h. False
	 * with the reason in reply when it names none, or more than one. */
	bool findNode(const char *target, uint32_t &node, char *reply, size_t cap) const;
	/* An answer to a traceroute of ours, ACKed when owed. True when it answers the last one: the
	 * route is kept. */
	bool traceAnswered(const mt::TraceAnswer &answer, uint32_t now_ms);
	/* "get z.mt.trace": the last traceroute and its route. */
	void formatTrace(char *reply, size_t cap, uint32_t now_ms) const { _trace.format(reply, cap, now_ms); }
	/* Our position to a node that asks, as PositionModule's: nothing within 3 minutes of the
	 * last answer, a NO_RESPONSE NAK when src has no position. */
	void answerPosition(const mt::PositionAsk &ask, uint32_t now_ms, Source &src);
	/* The NAK the bridge asks for, on channel. */
	void sendNak(const mt::Nak &nak, uint8_t channel);
	/* Heard in the last two hours (NodeDB's nodes online). */
	bool isOnline(uint32_t node) const;
	/* The soonest deadline, false when nothing is planned. */
	bool nextAt(uint32_t &at_ms) const;

	/* RX_NOT_MESHTASTIC leaves the frame to MeshCore. */
	mt::RxResult onFrame(const uint8_t raw[], int len, float snr, mt::Sink &sink,
			     const Policy &policy);

	/* A frame the Meshtastic side did not take: RX_NOT_MESHTASTIC when it is shaped like
	 * MeshCore, RX_IGNORED otherwise. Only the first reaches the MeshCore stack. */
	static mt::RxResult unopened(const uint8_t raw[], int len, uint32_t self);

	/* A frame of our own, in the window its kind waits in (mt::ownTxWindow), the
	 * origin window sized by the channel's utilisation. snr_x4: the SNR
	 * of the frame a bot answers. */
	bool send(const uint8_t *frame, size_t len, mt::OwnFrame kind = mt::OwnFrame::Message,
		  int8_t snr_x4 = 0);
	bool sendNodeInfo(uint8_t channel, uint32_t now_ms, const mt::RepeaterPrefs &p);

	/* The next wait of a queued frame, in its window. */
	uint32_t contentionDelay(const mesh::Packet &packet);

	const Stats &stats() const { return _stats; }
	/* The nodes heard directly: hop_start set and equal to hop_limit. */
	neighbours::Table &neighbours() { return _neighbours; }
	const neighbours::Table &neighbours() const { return _neighbours; }
	/* The role a node announces in its NodeInfo. */
	void noteRole(uint32_t node, uint32_t role) { _zerohop.noteRole(node, role, _neighbours); }
	/* "heard=.. relayed=.." for get z.mt.stats. */
	void formatStats(char *out, size_t cap) const;

private:
	mesh::Mesh &_mesh;
	mt::Bridge &_bridge;
	Stats _stats = {};
	neighbours::Table _neighbours;
	mt::ZeroHop _zerohop;
	mt::Timer _nodeinfo, _telemetry;
	mt::ChannelUtil _util;     /* every frame: the radio's share of the channel, for NodeInfo */
	mt::ChannelUtil _mt_util;  /* Meshtastic frames alone, as an official node measures it */
	mt::OnlineNodes _online;
	mt::NodeInfoGate _nodeinfo_gate;
	mt::PositionReplyGate _position_gate;
	mt::TraceRun _trace;

	uint32_t slotMs() const;
	uint32_t drawDelay(mt::TxWindow window, int8_t snr_x4);
	void noteDirect(const uint8_t raw[], int len, int8_t snr_x4);
	void noteOnline(const uint8_t raw[], int len);
	void keepHop(const uint8_t raw[], int len, uint8_t *relay, const Policy &policy);
	void echoHeard(const uint8_t raw[], int len);
	void queue(const uint8_t *relay, size_t len, int8_t snr_x4, const Policy &policy);
	/* NodeInfoModule::allocReply: the channel under 40 % and the timeout since our last NodeInfo. */
	bool nodeInfoClear(uint32_t now_ms, const mt::RepeaterPrefs &p, bool short_timeout);
	bool sendNodeInfoFrame(const uint8_t *frame, size_t len, uint32_t now_ms, mt::OwnFrame kind);
};
