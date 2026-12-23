/* SPDX-License-Identifier: MIT */

#include "RepeaterMesh.h"
#include "../helpers/bbs/BbsText.h"
#include "../helpers/compat/SHA256.h"

#include <stdio.h>
#include <zephyr/kernel.h>

namespace {

using namespace bbs::sync;

constexpr uint64_t TRANSIT_MS = 30000;
constexpr uint64_t AIRTIME_SCALE = 1000; // 0.1% of elapsed time

bool tag(const uint8_t* secret, uint8_t type, const uint8_t* from, const uint8_t* to,
	 const uint8_t* frame, size_t size, uint8_t* out)
{
	constexpr char domain[] = "ZephtaCore/BBS-sync/v1";
	uint8_t input[sizeof(domain) + 1 + 2 * PUB_KEY_SIZE + HEADER + MAX_BODY];
	memcpy(input, domain, sizeof(domain));
	size_t pos = sizeof(domain);
	input[pos++] = type;
	memcpy(input + pos, from, PUB_KEY_SIZE);
	pos += PUB_KEY_SIZE;
	memcpy(input + pos, to, PUB_KEY_SIZE);
	pos += PUB_KEY_SIZE;
	memcpy(input + pos, frame, size);
	return mesh::Utils::hmacSha256(secret, PUB_KEY_SIZE, input, pos + size, out, TAG);
}

bool digest(bbs::BbsStore& store, uint8_t board, uint8_t* out)
{
	// Hash the canonical descending key list incrementally to keep main stack small.
	SHA256 sha;
	sha.reset();
	auto step = [](const bbs::SharedKey& key, void* ctx) {
		uint8_t wire[KEY];
		putKey(wire, key);
		static_cast<SHA256*>(ctx)->update(wire, sizeof(wire));
	};
	if (!store.sharedForEachKey(board, step, &sha)) return false;
	sha.finalize(out, TAG);
	return true;
}

bool parseHex(const char* text, size_t bytes, uint8_t* out)
{
	if (strlen(text) != bytes * 2) return false;
	for (size_t i = 0; i < bytes * 2; ++i) {
		char c = text[i];
		unsigned n = c >= '0' && c <= '9' ? c - '0' :
			c >= 'a' && c <= 'f' ? c - 'a' + 10 :
			c >= 'A' && c <= 'F' ? c - 'A' + 10 : 16;
		if (n > 15) return false;
		if (i & 1) out[i / 2] |= n;
		else out[i / 2] = n << 4;
	}
	return true;
}

void hex(char* out, const uint8_t* data, size_t bytes)
{
	constexpr char alphabet[] = "0123456789abcdef";
	for (size_t i = 0; i < bytes; ++i) {
		out[2 * i] = alphabet[data[i] >> 4];
		out[2 * i + 1] = alphabet[data[i] & 15];
	}
	out[2 * bytes] = 0;
}

} // namespace

bool RepeaterMesh::bbsSyncIsQueued(const mesh::Packet* packet) const
{
	if (!packet || packet != _bbs_sync.queued) return false;
	uint8_t hash[MAX_HASH_SIZE];
	packet->calculatePacketHash(hash);
	return !memcmp(hash, _bbs_sync.queued_hash, sizeof(hash));
}

bool RepeaterMesh::isAdminPacket(const mesh::Packet* packet) const
{
	return !bbsSyncIsQueued(packet) && mesh::Dispatcher::isAdminPacket(packet);
}

void RepeaterMesh::bbsSyncOnTx(const mesh::Packet* packet)
{
	if (!bbsSyncIsQueued(packet)) return;
	const uint32_t airtime = _radio->getEstAirtimeFor(packet->getRawLength());
	_bbs_sync.airtime += airtime;
	++_bbs_sync.sent;
	_bbs_sync.radio_due = k_uptime_get() + airtime * AIRTIME_SCALE;
	_bbs_sync.queued = nullptr;
}

void RepeaterMesh::bbsSyncReset(bool load)
{
	if (_bbs_sync.queued) {
		for (int i = 0; i < _mgr->getOutboundTotal(); ++i) {
			if (!bbsSyncIsQueued(_mgr->getOutboundByIdx(i))) continue;
			releasePacket(_mgr->removeOutboundByIdx(i));
			break;
		}
	}
	_bbs_sync.queued = nullptr;
	_bbs_sync.active = -1;
	for (auto& pull : _bbs_sync.pulls) {
		pull = {};
		pull.link = -1;
	}
	_bbs_sync.replies.next = 0;
	_bbs_sync.next_link = 0;
	_bbs_sync.last_tx_was_reply = false;
	_bbs_sync.util = {};
	for (unsigned i = 0; i < bbs::SYNC_LINKS; ++i) {
		auto& link = _bbs_sync.links[i];
		_bbs_sync.replies.links[i].pending = false;
		link.board = 0;
		link.path_len = OUT_PATH_UNKNOWN;
		link.timing = {};
		link.last_ok = 0;
		_bbs_sync.last_rx_nonce[i] = 0;
		mesh::Utils::secureZeroize(link.secret, sizeof(link.secret));
		uint8_t raw[bbs::SHARED_ID_SIZE + PUB_KEY_SIZE];
		if (!load || !_prefs.bbs.sync_enabled ||
		    !parseHex(_prefs.bbs.sync_links[i], sizeof(raw), raw)) continue;
		const auto* key = raw + bbs::SHARED_ID_SIZE;
		uint8_t board = _bbs_store.findSharedBoard(raw);
		if (!board || _bbs_id.matches(key) || mesh::Identity::isSmallOrder(key)) continue;
		link.id = mesh::Identity(key);
		_bbs_id.calcSharedSecret(link.secret, key);
		link.board = board;
		link.timing.next = k_uptime_get() + startMs(*getRNG());
	}
}

bool RepeaterMesh::bbsSyncSend(int index, Op op, bool response, uint64_t nonce,
			       const uint8_t* body, size_t size)
{
	auto& link = _bbs_sync.links[index];
	const auto* board = _bbs_store.sharedBoardId(link.board);
	if (!board || size > MAX_BODY) return false;
	const uint8_t type = response ? PAYLOAD_TYPE_RESPONSE : PAYLOAD_TYPE_REQ;
	const bool flood = op == Discover;
	if (!flood && link.path_len == OUT_PATH_UNKNOWN) return false;
	uint8_t frame[FRAME];
	header(frame, op, size, nonce, board);
	if (size) memcpy(frame + HEADER, body, size);
	if (!tag(link.secret, type, _bbs_id.pub_key, link.id.pub_key,
		 frame, HEADER + size, frame + HEADER + size)) return false;
	auto* packet = createDatagramFrom(_bbs_id, type, link.id, link.secret, frame, HEADER + size + TAG);
	if (!packet) return false;
	if (flood) {
		packet->header |= default_scope.isNull() ? ROUTE_TYPE_FLOOD : ROUTE_TYPE_TRANSPORT_FLOOD;
		packet->setPathHashSizeAndCount(_prefs.path_hash_mode + 1, 0);
		if (!default_scope.isNull()) {
			packet->transport_codes[0] = default_scope.calcTransportCode(packet);
			packet->transport_codes[1] = 0;
		}
	} else {
		packet->header |= ROUTE_TYPE_DIRECT;
		packet->path_len = mesh::Packet::copyPath(packet->path, link.path, link.path_len);
	}
	const int length = packet->getRawLength();
	if (length <= 0 || length > MAX_TRANS_UNIT) {
		releasePacket(packet);
		return false;
	}
	const uint32_t airtime = _radio->getEstAirtimeFor(length);
	_bbs_sync.radio_due = k_uptime_get() + airtime * AIRTIME_SCALE;
	getTables()->markSeen(packet);
	packet->calculatePacketHash(_bbs_sync.queued_hash);
	_bbs_sync.queued = packet;
	sendPacket(packet, 5, flood ? originFloodDelay(packet) : response ? _bbs_sync.replies.links[index].delay_ms : 0);
	return true;
}

void RepeaterMesh::bbsSyncFinish(const char* error)
{
	auto& pull = _bbs_sync.pulls[_bbs_sync.active];
	auto& link = _bbs_sync.links[pull.link];
	const uint64_t now = k_uptime_get();
	_bbs_sync.error = error;
	link.timing.next = now + windowMs(_prefs.bbs.sync_interval_min, *getRNG());
	if (!error) link.last_ok = now;
	pull.link = -1;
	_bbs_sync.active = -1;
}

void RepeaterMesh::bbsSyncNextPost()
{
	auto& pull = _bbs_sync.pulls[_bbs_sync.active];
	pull.fragments.received = 0;
	pull.fragments.total = 0;
	while (pull.index < pull.count && !(pull.wanted & (1U << pull.index))) ++pull.index;
	if (pull.index < pull.count) {
		pull.op = Post;
	} else if (pull.count == PAGE_KEYS && pull.scanned < bbs::SHARED_POSTS) {
		pull.cursor = pull.keys[pull.count - 1];
		pull.op = Page;
	} else {
		bbsSyncFinish(nullptr);
	}
}

void RepeaterMesh::bbsSyncLoop()
{
	if (!_prefs.bbs.sync_enabled) return;
	const uint64_t now = k_uptime_get();
	_bbs_sync.util.note(now, getTotalAirTime() + getReceiveAirTime());
	if (_bbs_sync.active >= 0 && now >= _bbs_sync.pulls[_bbs_sync.active].deadline) {
		const auto& peer = _bbs_sync.links[_bbs_sync.active].id;
		for (auto& link : _bbs_sync.links) {
			if (link.board && link.id.matches(peer)) link.path_len = OUT_PATH_UNKNOWN;
		}
		bbsSyncFinish("peer timeout");
	}
	if (now < _bbs_sync.radio_due || _mgr->getOutboundTotal() || _radio->isTxActive()) return;
	const int due = _bbs_sync.replies.due();
	bool has_active_round = false;
	if (due >= 0 && _bbs_sync.active < 0) {
		for (unsigned i = 0; i < bbs::SYNC_LINKS; ++i) {
			const auto& link = _bbs_sync.links[i];
			const auto& pull = _bbs_sync.pulls[i];
			if (link.board && pull.link >= 0 && link.path_len != OUT_PATH_UNKNOWN &&
			    link.timing.turn(now, true, true, false) == Turn::Go) {
				has_active_round = true;
				break;
			}
		}
	}
	if (preferReply(due >= 0, has_active_round, _bbs_sync.last_tx_was_reply)) {
		const auto& reply = _bbs_sync.replies.links[due];
		const auto& target = _bbs_sync.links[due];
		_bbs_sync.replies.done(due);
		if (!target.board || (reply.op != Discover && target.path_len == OUT_PATH_UNKNOWN)) return;
		if (!bbsSyncSend(due, reply.op, true, reply.nonce, reply.data, reply.size)) {
			_bbs_sync.error = "send";
		} else {
			_bbs_sync.last_tx_was_reply = true;
			if (_bbs_sync.error && strcmp(_bbs_sync.error, "send") == 0) _bbs_sync.error = nullptr;
		}
		return;
	}
	if (_bbs_sync.active >= 0) return;

	for (unsigned i = 0; i < bbs::SYNC_LINKS; ++i) {
		unsigned index = (_bbs_sync.next_link + i) % bbs::SYNC_LINKS;
		auto& link = _bbs_sync.links[index];
		auto& pull = _bbs_sync.pulls[index];
		if (!link.board) continue;
		const bool routed = link.path_len != OUT_PATH_UNKNOWN;
		const bool in_round = pull.link >= 0 && routed;
		const auto turn = link.timing.turn(now, routed, in_round,
						   !_bbs_sync.util.below(now, BUSY_PERCENT));
		if (turn == Turn::Wait) continue;
		if (turn == Turn::Defer) {
			pull.link = -1;
			link.timing.next = now + windowMs(_prefs.bbs.sync_interval_min, *getRNG());
			_bbs_sync.error = "channel busy";
			++_bbs_sync.deferred;
			continue;
		}
		_bbs_sync.next_link = (index + 1) % bbs::SYNC_LINKS;
		_bbs_sync.active = index;
		if (!in_round) {
			pull = {};
			pull.link = index;
			pull.op = routed ? Summary : Discover;
		}
		break;
	}
	if (_bbs_sync.active < 0) return;

	auto& pull = _bbs_sync.pulls[_bbs_sync.active];
	uint8_t body[KEY + 1];
	size_t size = 0;
	if (pull.op == Page && pull.cursor.counter) {
		putKey(body, pull.cursor);
		size = KEY;
	} else if (pull.op == Post) {
		putKey(body, pull.keys[pull.index]);
		body[KEY] = pull.fragments.received ? 1 : 0;
		size = KEY + 1;
	}
	uint8_t random[7];
	getRNG()->random(random, sizeof(random));
	const uint64_t nonce = get(random, sizeof(random));
	if (!nonce) {
		bbsSyncFinish("nonce");
		return;
	}
	if (pull.op == Discover) {
		const auto& peer = _bbs_sync.links[pull.link].id;
		const uint64_t again = now + windowMs(_prefs.bbs.sync_interval_min, *getRNG());
		for (auto& link : _bbs_sync.links) {
			if (link.board && link.id.matches(peer)) link.timing.discover_after = again;
		}
	}
	if (!bbsSyncSend(pull.link, pull.op, false, nonce, body, size)) {
		bbsSyncFinish("send");
		return;
	}
	_bbs_sync.last_tx_was_reply = false;
	pull.nonce = nonce;
	pull.deadline = now + TRANSIT_MS + 2 * AIRTIME_SCALE * _radio->getEstAirtimeFor(MAX_TRANS_UNIT);
}

uint32_t RepeaterMesh::bbsSyncDeadline() const
{
	if (!_prefs.bbs.sync_enabled) return mesh::MAINTENANCE_IDLE;
	const uint64_t now = k_uptime_get();
	uint64_t due = UINT64_MAX;
	if (_bbs_sync.active >= 0) due = _bbs_sync.pulls[_bbs_sync.active].deadline;
	if (_bbs_sync.replies.due() >= 0) {
		if (_bbs_sync.radio_due < due) due = _bbs_sync.radio_due;
	} else if (_bbs_sync.active < 0) {
		for (const auto& link : _bbs_sync.links) {
			if (!link.board) continue;
			uint64_t ready = link.timing.ready(link.path_len != OUT_PATH_UNKNOWN);
			if (ready < _bbs_sync.radio_due) ready = _bbs_sync.radio_due;
			if (ready < due) due = ready;
		}
	}
	if (due == UINT64_MAX) return mesh::MAINTENANCE_IDLE;
	if (due <= now) {
		// The dispatcher already owns the wake for queued traffic.
		return (_mgr->getOutboundTotal() || _radio->isTxActive()) ? mesh::MAINTENANCE_IDLE : 0;
	}
	return static_cast<uint32_t>(due - now);
}

void RepeaterMesh::bbsSyncReceive(const mesh::Identity& id, const uint8_t* secret, mesh::Packet* packet,
				  uint8_t type, const uint8_t* data, size_t length)
{
	if (!validHeader(data, length)) return;
	int link = -1;
	for (unsigned i = 0; i < bbs::SYNC_LINKS; ++i) {
		const auto& l = _bbs_sync.links[i];
		const auto* board = _bbs_store.sharedBoardId(l.board);
		if (board && l.id.matches(id) && !memcmp(board, data + 12, bbs::SHARED_ID_SIZE)) {
			link = i;
			break;
		}
	}
	if (link < 0) return;
	const auto op = static_cast<Op>(data[3]);
	const auto nonce = get(data + 5, 7);
	const size_t size = data[4];
	uint8_t expected[TAG];
	if (!tag(secret, type, id.pub_key, _bbs_id.pub_key, data, HEADER + size, expected) ||
	    !mesh::Utils::constantTimeEqual(expected, data + HEADER + size, TAG)) return;
	if (type == PAYLOAD_TYPE_REQ) {
		if (packet->isRouteFlood() != (op == Discover)) return;
		bbsSyncRequest(link, packet, op, nonce, data + HEADER, size);
	} else if (!packet->isRouteFlood() && link == _bbs_sync.active) {
		const auto& pull = _bbs_sync.pulls[link];
		if (link != pull.link || nonce != pull.nonce ||
		    op != (pull.op == Discover ? Route : pull.op)) return;
		bbsSyncResponse(link, op, data + HEADER, size);
		_bbs_sync.active = -1;
	}
}

void RepeaterMesh::bbsSyncRequest(int index, mesh::Packet* packet, Op op, uint64_t nonce,
				  const uint8_t* data, size_t size)
{
	auto& reply = _bbs_sync.replies.links[index];
	auto& link = _bbs_sync.links[index];
	if (reply.pending || _bbs_sync.last_rx_nonce[index] == nonce) return;
	if (op != Discover && link.path_len == OUT_PATH_UNKNOWN) return;

	size_t bytes = 0;
	uint16_t delay_ms = 0;
	switch (op) {
	case Discover: {
		if (size) return;
		unsigned count = packet->getPathHashCount();
		unsigned hash = packet->getPathHashSize();
		memcpy(reply.data + 1, packet->path, count * hash);
		reply.data[0] = packet->path_len;
		bytes = 1 + count * hash;
		// Use the just-traversed hop list in reverse for the directed reply.
		for (unsigned i = 0; i < count; ++i) {
			memcpy(link.path + i * hash, packet->path + (count - i - 1) * hash, hash);
		}
		link.path_len = packet->path_len;
		for (auto& other : _bbs_sync.links) {
			if (other.board && &other != &link && other.id.matches(link.id)) {
				other.path_len = mesh::Packet::copyPath(other.path, link.path, link.path_len);
			}
		}
		if (_bbs_sync.active >= 0) {
			const int active = _bbs_sync.active;
			if (_bbs_sync.links[active].id.matches(link.id)) {
				_bbs_sync.pulls[active].restart(active);
				_bbs_sync.active = -1;
			}
		}
		delay_ms = routeDelayMs(_radio->getLbtSlotMs() * lbtWindowSlots(),
					_radio->getEstAirtimeFor(packet->getRawLength() + hash));
		op = Route;
		break;
	}
	case Summary:
		if (size || !digest(_bbs_store, link.board, reply.data)) return;
		bytes = TAG;
		break;
	case Page: {
		if (size && size != KEY) return;
		const auto cursor = size ? getKey(data) : bbs::SharedKey{};
		bbs::SharedKey page[PAGE_KEYS];
		int count = _bbs_store.sharedPage(link.board, size ? &cursor : nullptr, page, PAGE_KEYS);
		if (count < 0) return;
		for (int i = 0; i < count; ++i) {
			putKey(reply.data + bytes, page[i]);
			bytes += KEY;
		}
		break;
	}
	case Post: {
		if (size != KEY + 1 || data[KEY] > 1) return;
		bbs::SharedPost post{};
		if (_bbs_store.sharedGet(link.board, getKey(data), post)) {
			uint8_t encoded[POST];
			const size_t total = encodePost(encoded, post);
			const size_t offset = data[KEY] * (MAX_BODY - 1);
			if (offset >= total) return;
			reply.data[0] = total;
			const size_t left = total - offset;
			const size_t part = left < MAX_BODY - 1 ? left : MAX_BODY - 1;
			memcpy(reply.data + 1, encoded + offset, part);
			bytes = part + 1;
		}
		break;
	}
	default:
		return;
	}
	reply.pending = true;
	reply.op = op;
	reply.delay_ms = delay_ms;
	reply.size = bytes;
	reply.nonce = nonce;
	_bbs_sync.last_rx_nonce[index] = nonce;
}

void RepeaterMesh::bbsSyncResponse(int index, Op op, const uint8_t* data, size_t size)
{
	auto& pull = _bbs_sync.pulls[_bbs_sync.active];
	auto& link = _bbs_sync.links[index];
	pull.nonce = 0;

	switch (op) {
	case Route:
		if (!size || !mesh::Packet::isValidPathLen(data[0]) ||
		    size != 1U + ((data[0] >> 6) + 1) * (data[0] & 63)) {
			bbsSyncFinish("path");
			return;
		}
		link.path_len = mesh::Packet::copyPath(link.path, data + 1, data[0]);
		for (auto& other : _bbs_sync.links) {
			if (other.board && &other != &link && other.id.matches(link.id)) {
				other.path_len = mesh::Packet::copyPath(other.path, link.path, link.path_len);
			}
		}
		pull.op = Summary;
		break;
	case Summary: {
		uint8_t local[TAG];
		if (size != TAG || !digest(_bbs_store, link.board, local)) {
			bbsSyncFinish("summary");
			return;
		}
		if (!memcmp(local, data, TAG)) {
			bbsSyncFinish(nullptr);
		} else {
			pull.op = Page;
		}
		break;
	}
	case Page: {
		if (size % KEY || size > PAGE_KEYS * KEY) {
			bbsSyncFinish("page");
			return;
		}
		pull.count = size / KEY;
		pull.scanned += pull.count;
		pull.index = 0;
		pull.wanted = 0;
		for (unsigned i = 0; i < pull.count; ++i) {
			pull.keys[i] = getKey(data + i * KEY);
			const auto& key = pull.keys[i];
			const auto& previous = i ? pull.keys[i - 1] : pull.cursor;
			if (previous.counter && bbs::compare(previous, key) <= 0) {
				bbsSyncFinish("order");
				return;
			}
			if (key.number()) {
				int w = _bbs_store.sharedWants(link.board, key);
				if (w < 0) {
					bbsSyncFinish("read");
					return;
				}
				if (w > 0) pull.wanted |= 1U << i;
			}
		}
		bbsSyncNextPost();
		break;
	}
	case Post: {
		if (size) {
			const auto result = pull.fragments.append(data, size);
			if (result == Part::Invalid) {
				bbsSyncFinish("fragment");
				return;
			}
			if (result == Part::More) return;
			bbs::SharedPost post{};
			post.key = pull.keys[pull.index];
			if (decodePost(post, pull.fragments.post, pull.fragments.total) &&
			    _bbs_store.sharedImport(link.board, post) == bbs::BbsStore::Import::Io) {
				bbsSyncFinish("write");
				return;
			}
		}
		++pull.index;
		bbsSyncNextPost();
		break;
	}
	default:
		bbsSyncFinish("response");
	}
}

bool RepeaterMesh::bbsSyncCommand(bool get_command, const char* name, const char* value,
				  char* reply, size_t cap)
{
	if (strncmp(name, "sync.", 5) != 0) return false;
	name += 5;
	if (get_command && strcmp(name, "status") == 0) {
		uint64_t last = 0;
		unsigned links = 0;
		for (const auto& link : _bbs_sync.links) if (link.last_ok > last) last = link.last_ok;
		for (const auto& entry : _prefs.bbs.sync_links) if (entry[0]) ++links;
		char age[24] = "never";
		if (last) snprintf(age, sizeof(age), "%lus ago", (unsigned long)((k_uptime_get() - last) / 1000));
		snprintf(reply, cap, "sync=%s peers=%u ok=%s error=%s tx=%lu air=%lums disk=%x deferred=%lu",
			 _prefs.bbs.sync_enabled && _bbs_running ? "on" : "off", links, age,
			 _bbs_sync.error ? _bbs_sync.error : "-", (unsigned long)_bbs_sync.sent,
			 (unsigned long)_bbs_sync.airtime, _bbs_running ? _bbs_store.sharedFaults() : 0U,
			 (unsigned long)_bbs_sync.deferred);
		return true;
	}
	if (get_command && strcmp(name, "enable") == 0) {
		snprintf(reply, cap, "> %s", _prefs.bbs.sync_enabled ? "on" : "off");
		return true;
	}
	if (!get_command && strcmp(name, "enable") == 0) {
		uint8_t enabled;
		if (!zcmd::parseOnOff(value, enabled)) {
			snprintf(reply, cap, "Error: expected on|off");
			return true;
		}
		const uint8_t previous = _prefs.bbs.sync_enabled;
		_prefs.bbs.sync_enabled = enabled;
		if (!savePrefs()) {
			_prefs.bbs.sync_enabled = previous;
			snprintf(reply, cap, "Error: failed to save prefs");
		} else {
			if (previous != enabled) bbsSyncReset(_bbs_running);
			snprintf(reply, cap, "OK - sync %s", enabled ? "on" : "off");
		}
		return true;
	}
	if (strcmp(name, "interval") == 0) {
		if (get_command) {
			snprintf(reply, cap, "> %u min", _prefs.bbs.sync_interval_min);
			return true;
		}
		uint32_t minutes;
		if (!bbs::parseU32(value, minutes) || minutes < bbs::SYNC_INTERVAL_MIN ||
		    minutes > bbs::SYNC_INTERVAL_MAX) {
			snprintf(reply, cap, "Error: interval range %u-%u min", bbs::SYNC_INTERVAL_MIN,
				 bbs::SYNC_INTERVAL_MAX);
			return true;
		}
		const uint16_t previous = _prefs.bbs.sync_interval_min;
		_prefs.bbs.sync_interval_min = minutes;
		if (!savePrefs()) {
			_prefs.bbs.sync_interval_min = previous;
			snprintf(reply, cap, "Error: failed to save prefs");
		} else {
			if (previous != minutes) bbsSyncReset(_bbs_running);
			snprintf(reply, cap, "OK - interval=%u min", _prefs.bbs.sync_interval_min);
		}
		return true;
	}
	if (!_bbs_running) {
		snprintf(reply, cap, "Error: BBS is off");
		return true;
	}
	if (get_command && strcmp(name, "key") == 0) {
		char key[2 * PUB_KEY_SIZE + 1];
		hex(key, _bbs_id.pub_key, PUB_KEY_SIZE);
		snprintf(reply, cap, "%s", key);
		return true;
	}
	if (get_command && strcmp(name, "board") == 0) {
		uint8_t number;
		const auto* id = bbs::parseId8(value, number) ? _bbs_store.sharedBoardId(number) : nullptr;
		if (id) {
			char board[2 * bbs::SHARED_ID_SIZE + 1];
			hex(board, id, bbs::SHARED_ID_SIZE);
			snprintf(reply, cap, "%s", board);
		} else {
			snprintf(reply, cap, "Error: expected a shared board number");
		}
		return true;
	}
	if (get_command && strcmp(name, "peer") == 0) {
		uint8_t slot;
		if (bbs::parseId8(value, slot) && slot <= bbs::SYNC_LINKS &&
		    _prefs.bbs.sync_links[slot - 1][0]) {
			snprintf(reply, cap, "%u %.32s %s", slot, _prefs.bbs.sync_links[slot - 1],
				 _prefs.bbs.sync_links[slot - 1] + 32);
		} else {
			snprintf(reply, cap, "Error: no peer in that slot (1-4)");
		}
		return true;
	}
	if (!get_command && (!strcmp(name, "board.add") || !strcmp(name, "board.join"))) {
		uint8_t id[bbs::SHARED_ID_SIZE];
		const char* title = value;
		if (!strcmp(name, "board.add")) {
			getRNG()->random(id, sizeof(id));
		} else {
			char token[2 * bbs::SHARED_ID_SIZE + 1];
			title = zcmd::splitValue(value, token, sizeof(token));
			if (!parseHex(token, sizeof(id), id)) {
				snprintf(reply, cap, "Error: expected <32 hex ID> <name>");
				return true;
			}
		}
		if (strpbrk(title, ":|\r\n\t")) {
			snprintf(reply, cap, "Error: invalid board name");
			return true;
		}
		int board = _bbs_store.addSharedBoard(id, title);
		if (board < 0) {
			snprintf(reply, cap, "Error: cannot add shared board");
		} else {
			char formatted[2 * sizeof(id) + 1];
			hex(formatted, id, sizeof(id));
			snprintf(reply, cap, "OK - board #%d %s", board, formatted);
		}
		return true;
	}
	if (!get_command && (!strcmp(name, "peer.add") || !strcmp(name, "peer.remove"))) {
		char number[4];
		const char* key_text = zcmd::splitValue(value, number, sizeof(number));
		uint8_t board;
		uint8_t raw[bbs::SHARED_ID_SIZE + PUB_KEY_SIZE];
		const uint8_t* id = bbs::parseId8(number, board) ? _bbs_store.sharedBoardId(board) : nullptr;
		if (!id || !parseHex(key_text, PUB_KEY_SIZE, raw + bbs::SHARED_ID_SIZE) ||
		    _bbs_id.matches(raw + bbs::SHARED_ID_SIZE) ||
		    mesh::Identity::isSmallOrder(raw + bbs::SHARED_ID_SIZE)) {
			snprintf(reply, cap, "Error: expected <shared board number> <64 hex peer key>");
			return true;
		}
		memcpy(raw, id, bbs::SHARED_ID_SIZE);
		char encoded[bbs::SYNC_LINK_HEX + 1];
		hex(encoded, raw, sizeof(raw));
		int match = -1;
		int available = -1;
		for (unsigned i = 0; i < bbs::SYNC_LINKS; ++i) {
			const auto* entry = _prefs.bbs.sync_links[i];
			if (!strcmp(entry, encoded)) match = i;
			if (!entry[0] && available < 0) available = i;
		}
		const bool add = !strcmp(name, "peer.add");
		if ((add && match >= 0) || (!add && match < 0)) {
			snprintf(reply, cap, add ? "OK - peer already configured" : "Error: peer absent");
			return true;
		}
		int slot = add ? available : match;
		if (slot < 0) {
			snprintf(reply, cap, "Error: peer slots full");
			return true;
		}
		auto* entry = _prefs.bbs.sync_links[slot];
		memcpy(entry, encoded, sizeof(encoded));
		if (!add) entry[0] = 0;
		if (!savePrefs()) {
			if (add) entry[0] = 0;
			else memcpy(entry, encoded, sizeof(encoded));
			snprintf(reply, cap, "Error: failed to save prefs");
		} else {
			bbsSyncReset(true);
			snprintf(reply, cap, "OK - peer %s in slot %d", add ? "added" : "removed", slot + 1);
		}
		return true;
	}
	snprintf(reply, cap, "Error: unknown sync command");
	return true;
}
