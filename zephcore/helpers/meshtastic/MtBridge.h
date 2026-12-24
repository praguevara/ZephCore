/*
 * SPDX-License-Identifier: MIT
 * Meshtastic side of Zephtacore: tells a received frame apart from a MeshCore
 * one by decrypting it on our channels, delivers text, node names and
 * positions to a sink, decides what to repeat, and builds the frames we send.
 * Pure code (the AES block function is injected), host tested.
 */

#pragma once

#include "MtConfig.h"
#include "MtPki.h"
#include "MtPolicy.h"
#include "MtWire.h"

namespace mt {

static constexpr int kMaxChannels = 8;
static constexpr int kDedupSize = 64;
/* Largest frame we build: a frame on the air can be MAX_TRANS_UNIT (255) bytes. What does not
 * fit MeshCore's 184-byte payload waits in a foreign tail slot until its frame is sent. */
static constexpr size_t kMaxTxFrame = 255;
/* Largest frame on a channel: it stays within MeshCore's payload, MAX_PACKET_PAYLOAD, so
 * only a direct text needs the foreign tail. */
static constexpr size_t kMaxChannelFrame = 184;
static constexpr uint8_t kNoChannel = 0xFF;
/* hop_limit of a frame we start on our own account: the configured one. */
static constexpr uint8_t kOwnHopLimit = 0xFF;

/* Meshtastic's contention slot on sub-GHz LoRa (RadioInterface::computeSlotTimeMsec):
 * a 2-symbol CAD plus half a symbol, plus 7.6 ms of propagation, TX/RX
 * turnaround and processing. */
uint32_t slotTimeMs(uint8_t sf, float bw_khz);

/* Contention window exponent of a rebroadcast (RadioInterface::getCWsize): the
 * SNR it was heard at, -20..+10 dB, maps to 3..8, clamped. A faint frame gets a
 * small window, so the node farthest from the sender repeats first. */
uint8_t rebroadcastCw(int8_t snr_x4);

/* Rebroadcast delay of a client node (RadioInterface::getTxDelayMsecWeighted):
 * 2 x 8 slots left to routers, then slot r of the window, r < 2^cw. */
uint32_t rebroadcastDelayMs(uint32_t slot_ms, uint32_t r);

/* Rebroadcast delay of a router, which goes before every client: slot r of
 * 2 x cw (RadioInterface::getTxDelayMsecWeighted, router branch), r < 2 * cw. */
uint32_t earlyDelayMs(uint32_t slot_ms, uint32_t r);

/* A frame of our own waits slot r of 2^cw, cw going from 3 to 8 as the channel's utilisation
 * goes from 0 to 100 %, in steps of 20 points (RadioInterface::getTxDelayMsec). */
uint32_t originWindow(uint32_t util_pct);
uint32_t originDelayMs(uint32_t slot_ms, uint32_t r);

/* Hop limit of the frame that answers one which crossed hops_away hops: two more than it
 * used, never more than our own, and as many as it used when that is more than our own
 * (RoutingModule::getHopLimitForResponse). */
uint8_t responseHopLimit(uint8_t hops_away, uint8_t own);
/* The same for a received frame. hop_start 0 is a frame from before Meshtastic 2.3, whose
 * hops are unknown (our own limit), unless the Data carries the bitfield of 2.5+ (getHopsAway):
 * then it was sent with no hops and the answer gets none either. */
uint8_t responseHopLimitFor(const Header &h, bool has_bitfield, uint8_t own);

/* A NodeInfo that asks for ours (want_response). */
struct NodeInfoAsk {
	uint32_t from;
	uint32_t id;          /* the answer's request_id */
	uint8_t channel_id;   /* the channel it came on, kNoChannel when it came as PKI */
	uint8_t reply_hops;   /* hop limit of the answer */
	bool want_ack;        /* the answer asks for an ACK as the request did */
	bool to_us;           /* to us or to everyone; a request to another node is only heard */
};

/* Hops a frame took (getHopsAway), -1 when not known. */
int hopsTaken(const Header &h, bool has_bitfield);

/* What a node adds to a traceroute it hears (TraceRouteModule::insertUnknownHops and
 * appendMyIDandSNR): towards the destination for a request, back for its answer. Hops taken
 * that no node added are filled with kBroadcast; snr_only adds the SNR and not the node, for a
 * frame to it. */
void traceAppend(RouteDiscovery &r, bool towards, int hops_taken, int8_t snr_x4, uint32_t self,
		 bool snr_only);

/* A traceroute to us, or a 0-hop one to everyone, asking for an answer. */
struct TraceAsk {
	uint32_t from;
	uint32_t id;          /* the answer's request_id */
	uint8_t channel_id;   /* the answer goes on the channel it came on */
	uint8_t reply_hops;
	bool want_ack;
	RouteDiscovery route; /* with our part added */
};

/* A Position to us or to everyone asking for ours (want_response), on a channel. */
struct PositionAsk {
	uint32_t from;
	uint32_t id;          /* the answer's request_id */
	uint8_t channel_id;   /* the answer goes on the channel it came on */
	uint8_t reply_hops;
	bool want_ack;
};

/* The answer to a traceroute of ours, with our SNR added. */
struct TraceAnswer {
	uint32_t from;
	uint32_t id;          /* its own packet id, which an ACK names */
	uint32_t request_id;  /* the id of our traceroute */
	uint8_t channel_id;
	bool ack;             /* asks for an ACK we owe at hop limit 0: heard from its sender, or sent through us */
	RouteDiscovery route;
};

/* A Routing frame on a channel answering one for us: the NAK a frame gets when it asks for an
 * ACK and does not open (ReliableRouter), or an ACK (reason ROUTING_NONE). */
struct Nak {
	uint32_t to;
	uint32_t request_id;
	uint32_t reason;      /* ROUTING_PKI_UNKNOWN_PUBKEY: we hold no key for to; else ROUTING_NO_CHANNEL */
	uint8_t hops;         /* hop limit of the NAK */
};

/* Slots to draw r from: 2 x cw for a router (early), 2^cw for a client. */
uint32_t relayWindow(int8_t snr_x4, bool early);

/* Slots window w draws from, and the delay of slot r of them. Only Origin depends on
 * util_pct. LateHeard goes after the worst case of the client window, by another draw of it
 * (clampToLateRebroadcastWindow). */
uint32_t windowSlots(TxWindow w, int8_t snr_x4, uint32_t util_pct);
uint32_t windowDelayMs(TxWindow w, int8_t snr_x4, uint32_t slot_ms, uint32_t r);

class Sink {
public:
	virtual ~Sink() {}
	/* text is not NUL terminated. hops is 0 when the sender did not set hop_start.
	 * relay: last byte of the node number that sent us the frame (the sender itself when hops is 0). */
	virtual void onText(uint8_t channel_id, uint32_t from, uint32_t to, uint32_t id,
			    uint32_t reply_id, const char *text, size_t len, int8_t snr_x4,
			    uint8_t hops, uint8_t relay) = 0;
	virtual void onNodeInfo(uint32_t from, const User &user) = 0;
	virtual void onPosition(uint32_t from, const Position &pos) = 0;
	/* A PKI direct message for us. want_ack: the sender asks for an ACK, sent with hop limit
	 * ack_hops. False: not delivered, so nothing confirms it and a copy is offered again. */
	virtual bool onDirectText(uint32_t from, uint32_t id, uint32_t reply_id, bool want_ack,
				  const char *text, size_t len, int8_t snr_x4, uint8_t hops,
				  uint8_t ack_hops)
	{
		(void)from; (void)id; (void)reply_id; (void)want_ack;
		(void)text; (void)len; (void)snr_x4; (void)hops; (void)ack_hops;
		return true;
	}
	/* A frame for us that we already took came again, heard straight from its sender and
	 * asking for an ACK: answer its ACK again at hop limit 0. Nothing is delivered twice. */
	virtual void onDirectRepeat(uint32_t from, uint32_t id)
	{
		(void)from; (void)id;
	}
	/* An ACK (error_reason 0) or NAK for a packet of ours, from a node. */
	virtual void onAck(uint32_t from, uint32_t request_id, uint32_t error_reason)
	{
		(void)from; (void)request_id; (void)error_reason;
	}
	/* An ACK for one of our packets that asks for an ACK of its own: the node repeats it
	 * until it hears one, so a hop limit 0 ACK ends that (ReliableRouter). */
	virtual void onAckForAck(uint32_t from, uint32_t request_id)
	{
		(void)from; (void)request_id;
	}
	/* A node sent its NodeInfo asking for one back, to us, to everyone or to another node. */
	virtual void onNodeInfoRequest(const NodeInfoAsk &ask) { (void)ask; }
	/* A traceroute asks for our answer. */
	virtual void onTraceRequest(const TraceAsk &ask) { (void)ask; }
	/* A node answered our traceroute. */
	virtual void onTraceAnswer(const TraceAnswer &answer) { (void)answer; }
	/* A node asks for our position. */
	virtual void onPositionRequest(const PositionAsk &ask) { (void)ask; }
	/* A frame for us asking for an ACK did not open: send nak. */
	virtual void onNakDue(const Nak &nak) { (void)nak; }
	/* X25519 public key of a node, false when unknown. */
	virtual bool peerKey(uint32_t node, uint8_t key[32])
	{
		(void)node; (void)key;
		return false;
	}
};

enum RxResult {
	RX_NOT_MESHTASTIC,  /* leave the frame to MeshCore */
	RX_HANDLED,         /* decrypted on one of our channels */
	RX_DUPLICATE,       /* seen before; nothing to deliver */
	RX_OPAQUE,          /* Meshtastic on a channel we hold no key for; only relayed */
	RX_IGNORED,         /* not for MeshCore either, and Meshtastic is off */
	RX_DROPPED,         /* Meshtastic, new, and the screen drops it: nothing is delivered or repeated */
};

/* Decides, for a frame the bridge accepted as new, whether it is dropped. portnum is 0 for a
 * frame no channel of ours opens. */
class Screen {
public:
	virtual ~Screen() {}
	virtual bool drops(const Header &h, uint32_t portnum) = 0;
};

class Bridge {
public:
	explicit Bridge(AesBlockFn aes) : _aes(aes) {}

	/* Our node number (never 0, below 4 or broadcast), names and the seed of
	 * the packet id sequence. */
	void setSelf(uint32_t node, const char *long_name, const char *short_name, uint32_t seed);
	uint32_t self() const { return _self; }
	/* The names in our NodeInfo; the node number and the rest stay. */
	void setNames(const char *long_name, const char *short_name);
	/* Our role in the NodeInfo we send (Config.DeviceConfig.Role). */
	void setRole(uint8_t role) { _user.role = role; }

	/* channel_id is the caller's own handle (the companion channel index).
	 * False when the table is full or the PSK length is not 1, 16 or 32. */
	bool setChannel(uint8_t channel_id, const char *name, const uint8_t *psk, size_t psk_len);
	void clearChannels();
	int channelCount() const;
	bool hasChannel(uint8_t channel_id) const;

	/* Enables PKI direct messages. seed: 32 bytes of the node identity. crypto
	 * must outlive the bridge. Our public key then goes out in our NodeInfo. */
	void setPki(const PkiCrypto *crypto, const uint8_t seed[32]);
	bool hasPki() const { return _pki != nullptr; }

	void setScreen(Screen *screen) { _screen = screen; }
	void setRelay(bool on) { _relay = on; }
	/* Also repeat frames no channel of ours opens (needs setRelay). */
	void setRelayOpaque(bool on) { _relay_opaque = on; }
	/* hop_limit and hop_start of the frames we originate, 0 to 7. */
	void setHopLimit(uint8_t hops) { _hops = hops > 7 ? 7 : hops; }
	uint8_t hopLimit() const { return _hops; }

	/* relay_out (kMaxFrame bytes) receives the frame to repeat; *relay_len is
	 * its length, 0 when nothing is to be repeated. *relay_class, when given,
	 * says how that repeat is treated once another node repeats it first. */
	RxResult handleFrame(const uint8_t *raw, size_t len, int8_t snr_x4, Sink &sink,
			     uint8_t *relay_out, size_t *relay_len,
			     RelayClass *relay_class = nullptr);

	/* Frame builders: bytes written to out, 0 on failure (unknown channel,
	 * text too long for kMaxTxFrame, cap too small). to is a node number or
	 * kBroadcast. */
	size_t buildText(uint8_t channel_id, uint32_t to, const char *text, size_t len,
			 uint8_t *out, size_t cap, uint32_t reply_id = 0);
	size_t buildNodeInfo(uint8_t channel_id, uint8_t *out, size_t cap);
	size_t buildPosition(uint8_t channel_id, const Position &pos, uint8_t *out, size_t cap);
	size_t buildTelemetry(uint8_t channel_id, const DeviceMetrics &m, uint8_t *out, size_t cap);
	/* Our NodeInfo to one node, asking for theirs when want_response. hop_limit is the
	 * header's; kOwnHopLimit (the default) keeps the configured one. */
	size_t buildNodeInfoTo(uint8_t channel_id, uint32_t to, bool want_response, uint8_t *out,
			       size_t cap, uint8_t hop_limit = kOwnHopLimit);
	/* Our NodeInfo answering ask (MeshModule::setReplyTo). */
	size_t buildNodeInfoReply(uint8_t channel_id, const NodeInfoAsk &ask, uint8_t *out, size_t cap);
	/* PKI frames to a node whose public key is peer_pub. 0 without PKI or on a weak key.
	 * packet_id 0 takes a new id; a retry passes the id of the first try, which the node's
	 * ACK answers and which a node that already has the frame drops as a duplicate. */
	size_t buildDirectText(uint32_t to, const uint8_t peer_pub[32], const char *text, size_t len,
			       uint8_t *out, size_t cap, uint32_t reply_id = 0, bool want_ack = false,
			       uint32_t packet_id = 0);
	size_t buildAck(uint32_t to, uint32_t request_id, const uint8_t peer_pub[32], uint8_t *out,
			size_t cap, uint8_t hop_limit = kOwnHopLimit);
	/* The traceroute answering ask (TraceRouteModule::allocReply, setReplyTo). */
	size_t buildTraceReply(const TraceAsk &ask, uint8_t *out, size_t cap);
	/* Our traceroute to a node (TraceRouteModule::startTraceRoute): want_response and want_ack,
	 * an empty route. *id is its packet id, which the answer names. */
	size_t buildTraceStart(uint8_t channel_id, uint32_t to, uint8_t *out, size_t cap, uint32_t *id);
	/* Our position answering ask (PositionModule::allocReply, setReplyTo). */
	size_t buildPositionReply(const PositionAsk &ask, const Position &pos, uint8_t *out, size_t cap);
	/* nak on a channel: the node may not hold our key, and no Routing goes as PKI. */
	size_t buildNak(uint8_t channel_id, const Nak &nak, uint8_t *out, size_t cap);

private:
	struct Channel {
		bool used;
		uint8_t id;
		uint8_t hash;
		ChannelKey key;
	};
	/* Packed: 9 bytes, not 12, for each of the kDedupSize frames. */
	struct __attribute__((packed)) Seen {
		uint32_t from;
		uint32_t id;
		bool relayed : 1;
		bool sealed : 1;  /* for us, not opened or not delivered: a copy is still delivered */
	};

	AesBlockFn _aes;
	Channel _ch[kMaxChannels] = {};
	Seen _seen[kDedupSize] = {};
	uint8_t _seen_next = 0;
	uint32_t _self = 0;
	uint32_t _id_prefix = 0;
	uint32_t _id_counter = 0;
	bool _relay = false;
	bool _relay_opaque = false;
	Screen *_screen = nullptr;
	uint8_t _hops = 3;  /* Meshtastic's own default */
	User _user = {};
	const PkiCrypto *_pki = nullptr;
	uint8_t _pki_priv[32] = {};

	const Channel *find(uint8_t channel_id) const;
	Seen *findSeen(uint32_t from, uint32_t id);
	Seen *remember(uint32_t from, uint32_t id);
	/* True when the frame was heard before (or is ours). Its repeat is then
	 * still filled in when we were not asked to the first time, or when the
	 * originator sends it again. */
	bool heardBefore(const Header &h, const uint8_t *raw, size_t len, uint8_t *relay_out,
			 size_t *relay_len);
	/* We repeat a flood when it has hops left, is not ours or for us alone, and
	 * names no next hop or names us. */
	bool eligible(const Header &h) const;
	uint32_t nextId();
	/* Floods repeat once: next_hop 0, hops left, not for us alone. */
	bool fillRelay(const Header &h, const uint8_t *raw, size_t len, uint8_t *relay_out,
		       size_t *relay_len) const;
	/* What a frame carries and how it goes out. ch carries it on a channel; pki_key (32
	 * bytes) instead seals it for one node and sets channel 0. packet_id 0 takes a new id. */
	struct TxSpec {
		const Channel *ch = nullptr;
		const uint8_t *pki_key = nullptr;
		uint32_t to = kBroadcast;
		uint32_t port = 0;
		const uint8_t *payload = nullptr;
		size_t payload_len = 0;
		uint32_t reply_id = 0;
		uint32_t request_id = 0;
		uint32_t packet_id = 0;
		bool want_response = false;
		bool want_ack = false;
		uint8_t hops = kOwnHopLimit;  /* hop_limit and hop_start of this frame */
	};
	size_t buildFrame(const TxSpec &t, uint8_t *out, size_t cap);
	size_t buildUserFrame(TxSpec &t, uint8_t *out, size_t cap);
	void deliverData(const Header &h, const Data &d, uint8_t channel_id, int8_t snr_x4, Sink &sink);
	bool openPki(const Header &h, const uint8_t *raw, size_t plen, Sink &sink, uint8_t *buf,
		     Data &d);
	bool deliverPki(const Header &h, const Data &d, int8_t snr_x4, Sink &sink);
	/* A traceroute we hear is answered when it asks us, and its repeat carries our hop. */
	void traceRequest(const Header &h, const Data &d, uint8_t channel_id, int8_t snr_x4, Sink &sink);
	void traceAnswer(const Header &h, const Data &d, uint8_t channel_id, int8_t snr_x4, Sink &sink);
	void traceRelay(const Header &h, const Data &d, const Channel &c, int8_t snr_x4, uint8_t *relay_out,
			size_t *relay_len);
	/* A frame for us that no key opens: a NAK when it asks for an ACK, the first time. */
	RxResult refuse(const Header &h, Sink &sink);
	/* A copy of a frame we already took, heard straight from its sender and asking for an
	 * ACK: ask the sink to answer it again. Only a copy that opens counts. */
	void repeatAck(const Header &h, const uint8_t *raw, size_t plen, Sink &sink,
		       uint8_t *buf, Data &d);
};

} /* namespace mt */
