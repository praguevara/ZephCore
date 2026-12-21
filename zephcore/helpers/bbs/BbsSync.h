/* SPDX-License-Identifier: MIT */
#pragma once

#include <stdint.h>
#include <string.h>

#include "BbsConfig.h"
#include "BbsTypes.h"
#include "../AdvertJitter.h"
#include "../UTF8Helpers.h"

namespace bbs::sync {

constexpr size_t HEADER = 28;
constexpr size_t TAG = 16;
constexpr size_t MAX_BODY = 96;
constexpr size_t FRAME = HEADER + MAX_BODY + TAG;
constexpr size_t KEY = 8 + PUBKEY_LEN;
constexpr size_t POST = 6 + HANDLE_MAX + POST_TEXT_MAX;
constexpr unsigned PAGE_KEYS = 2;

enum Op : uint8_t { Discover = 1, Route, Summary, Page, Post };

inline void put(uint8_t* out, uint64_t value, size_t size)
{
	for (size_t i = 0; i < size; ++i) {
		out[i] = static_cast<uint8_t>(value);
		value >>= 8;
	}
}

inline uint64_t get(const uint8_t* in, size_t size)
{
	uint64_t value = 0;
	while (size) value = (value << 8) | in[--size];
	return value;
}

inline void putKey(uint8_t* out, const SharedKey& key)
{
	put(out, key.counter, 8);
	memcpy(out + 8, key.origin, PUBKEY_LEN);
}

inline SharedKey getKey(const uint8_t* in)
{
	SharedKey key{};
	key.counter = get(in, 8);
	memcpy(key.origin, in + 8, PUBKEY_LEN);
	return key;
}

inline void header(uint8_t* data, Op op, size_t length, uint64_t nonce, const uint8_t* board)
{
	data[0] = 'Z';
	data[1] = 'S';
	data[2] = 1;
	data[3] = op;
	data[4] = length;
	put(data + 5, nonce, 7);
	memcpy(data + 12, board, SHARED_ID_SIZE);
}

inline bool validHeader(const uint8_t* data, size_t len)
{
	if (len < HEADER + TAG || data[0] != 'Z' || data[1] != 'S' || data[2] != 1 ||
	    data[3] < Discover || data[3] > Post || data[4] > MAX_BODY ||
	    len < HEADER + data[4] + TAG || len >= HEADER + data[4] + TAG + 16) return false;
	for (size_t i = HEADER + data[4] + TAG; i < len; ++i) {
		if (data[i]) return false;
	}
	return get(data + 5, 7) != 0;
}

inline size_t encodePost(uint8_t* out, const SharedPost& post)
{
	size_t author = strlen(post.author);
	size_t text = strlen(post.text);
	put(out, post.timestamp, 4);
	out[4] = author;
	out[5] = text;
	memcpy(out + 6, post.author, author);
	memcpy(out + 6 + author, post.text, text);
	return 6 + author + text;
}

inline bool validPostText(const SharedPost& post)
{
	if (post.key.deleted()) return !post.author[0] && !post.text[0] && !post.timestamp;
	return post.text[0] && mesh::validUtf8PrefixLength(post.author, sizeof(post.author)) == strlen(post.author) &&
	       mesh::validUtf8PrefixLength(post.text, sizeof(post.text)) == strlen(post.text);
}

inline bool decodePost(SharedPost& post, const uint8_t* in, size_t size)
{
	if (size < 6 || in[4] > HANDLE_MAX || (!in[5] && !post.key.deleted()) || in[5] > POST_TEXT_MAX ||
	    size != 6U + in[4] + in[5] || memchr(in + 6, 0, size - 6)) return false;
	post.timestamp = get(in, 4);
	memset(post.author, 0, sizeof(post.author));
	memset(post.text, 0, sizeof(post.text));
	memcpy(post.author, in + 6, in[4]);
	memcpy(post.text, in + 6 + in[4], in[5]);
	return validPostText(post);
}

enum class Part { Invalid, More, Complete };

struct Fragments {
	uint8_t post[POST];
	size_t received;
	size_t total;

	Part append(const uint8_t* in, size_t size)
	{
		if (!size || in[0] > POST || in[0] <= received ||
		    (received && total != in[0])) return Part::Invalid;
		const size_t remaining = in[0] - received;
		const size_t part = remaining < MAX_BODY - 1 ? remaining : MAX_BODY - 1;
		if (size != 1 + part) return Part::Invalid;
		memcpy(post + received, in + 1, part);
		total = in[0];
		received += part;
		return received == total ? Part::Complete : Part::More;
	}
};

struct Reply {
	bool pending;
	Op op;
	uint16_t delay_ms;
	uint64_t nonce;
	size_t size;
	uint8_t data[MAX_BODY];
};

// One reply slot per link: a peer has one request in flight, and the airtime budget can hold its reply back
// while other peers ask. Due replies take turns.
struct Replies {
	Reply links[SYNC_LINKS];
	unsigned next;

	int due() const
	{
		for (unsigned i = 0; i < SYNC_LINKS; ++i) {
			const unsigned link = (next + i) % SYNC_LINKS;
			if (links[link].pending) return link;
		}
		return -1;
	}

	void done(unsigned link)
	{
		links[link].pending = false;
		next = (link + 1) % SYNC_LINKS;
	}
};

struct Pull {
	int link;
	Op op;
	uint64_t nonce;
	uint64_t deadline;
	SharedKey cursor;
	SharedKey keys[PAGE_KEYS];
	unsigned count;
	unsigned index;
	unsigned wanted;
	unsigned scanned;
	Fragments fragments;

	void restart(int link_index)
	{
		*this = {};
		link = link_index;
		op = Summary;
	}
};

// Least wait before Route: SERVER_RESPONSE_DELAY in MeshCore.
constexpr uint32_t ROUTE_DELAY_MS = 300;

// Wait before Route, the only answer to a flood. The asker's neighbours forward that flood meanwhile, and one that
// does not hear us would reach the asker together with Route: let the last slot of their window and the frame pass.
inline uint16_t routeDelayMs(uint32_t window_ms, uint32_t forward_airtime_ms)
{
	const uint32_t busy = window_ms + forward_airtime_ms;
	return busy <= ROUTE_DELAY_MS ? ROUTE_DELAY_MS : busy < UINT16_MAX ? busy : UINT16_MAX;
}

// Own plus heard airtime over the last minute from which no round starts.
constexpr uint32_t BUSY_PERCENT = 10;
// First round after a start: one full minute of channel history, then spread over four.
constexpr uint32_t START_MS = 60 * 1000;
constexpr uint32_t START_SPREAD_MS = 4 * 60 * 1000;

inline uint32_t startMs(mesh::RNG& rng)
{
	return START_MS + rng.nextInt(0, START_SPREAD_MS);
}

// Time to the next round of a link, and to the next discovery of a peer.
inline uint32_t windowMs(uint16_t interval_min, mesh::RNG& rng)
{
	return ztc::advertDelayMs(interval_min * 60000U, rng);
}

enum class Turn { Wait, Defer, Go };

// When a link may send. Only the start of a round looks at the channel.
struct Timing {
	uint64_t next;
	uint64_t discover_after; // shared by every link to the same peer

	uint64_t ready(bool routed) const
	{
		return routed || next > discover_after ? next : discover_after;
	}

	Turn turn(uint64_t now, bool routed, bool in_round, bool busy) const
	{
		if (now < ready(routed)) return Turn::Wait;
		return busy && !in_round ? Turn::Defer : Turn::Go;
	}
};

// Alternate reply and active-round pull turns so incoming page scans cannot starve an ongoing pull.
inline bool preferReply(bool has_reply, bool has_active_round, bool last_was_reply)
{
	return has_reply && (!has_active_round || !last_was_reply);
}

inline bool wants(const SharedKey* local, int count, const SharedKey& candidate)
{
	if (count == SHARED_POSTS && compare(local[count - 1], candidate) > 0) return false;
	for (int i = 0; i < count; ++i) {
		if (compare(local[i], candidate) == 0) return candidate.deleted() && !local[i].deleted();
	}
	return true;
}

} // namespace bbs::sync
