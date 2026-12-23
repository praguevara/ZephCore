/*
 * SPDX-License-Identifier: MIT
 * The last few node keys: of a repeater, those read from or written to its
 * mtkeys file, so the nodes it talks to are not looked up in flash on every
 * frame; of a companion, those of nodes that are not contacts yet. Pure code,
 * host tested.
 */

#pragma once

#include <stdint.h>
#include <string.h>

namespace mt {

template <int N> class KeyCache {
public:
	bool get(uint32_t node, uint8_t key[32]) const
	{
		for (const Entry &e : _entries) {
			if (e.used && e.node == node) {
				memcpy(key, e.key, 32);
				return true;
			}
		}
		return false;
	}

	/* Keeps node's key, in place of its old one or of the entry written longest ago. */
	void put(uint32_t node, const uint8_t key[32])
	{
		Entry *slot = find(node);

		if (!slot) {
			slot = &_entries[_next];
			_next = (uint8_t)((_next + 1) % N);
		}
		slot->used = true;
		slot->node = node;
		memcpy(slot->key, key, 32);
	}

	/* The first node whose key is kept and match(node) accepts. */
	template <typename Match> bool findNode(Match match, uint32_t &node) const
	{
		for (const Entry &e : _entries) {
			if (e.used && match(e.node)) {
				node = e.node;
				return true;
			}
		}
		return false;
	}

	void remove(uint32_t node)
	{
		Entry *slot = find(node);

		if (slot) {
			slot->used = false;
		}
	}

	void clear()
	{
		for (Entry &e : _entries) {
			e.used = false;
		}
	}

private:
	struct Entry {
		uint32_t node;
		uint8_t key[32];
		bool used;
	};

	Entry *find(uint32_t node)
	{
		for (Entry &e : _entries) {
			if (e.used && e.node == node) {
				return &e;
			}
		}
		return nullptr;
	}

	Entry _entries[N] = {};
	uint8_t _next = 0;
};

/* The last N nodes added, the one added longest ago forgotten first. Node 0 is never one. */
template <int N> class NodeSet {
public:
	bool has(uint32_t node) const
	{
		for (uint32_t n : _nodes) {
			if (node != 0 && n == node) {
				return true;
			}
		}
		return false;
	}

	void add(uint32_t node)
	{
		if (has(node)) {
			return;
		}
		_nodes[_next] = node;
		_next = (uint8_t)((_next + 1) % N);
	}

	void clear() { memset(_nodes, 0, sizeof(_nodes)); }

private:
	uint32_t _nodes[N] = {};
	uint8_t _next = 0;
};

/* Which keys a full file keeps: every node online, and of the others all but the first `drop`
 * in file order, the keys learned longest ago. keep() is asked once per record, in order. */
class KeyEviction {
public:
	typedef bool (*OnlineFn)(uint32_t node, void *ctx);

	KeyEviction(OnlineFn online, void *ctx, uint32_t drop) : _online(online), _ctx(ctx), _drop(drop) {}

	static bool keep(uint32_t node, void *self)
	{
		KeyEviction &e = *static_cast<KeyEviction *>(self);

		if (e._drop == 0 || e._online(node, e._ctx)) {
			return true;
		}
		e._drop--;
		return false;
	}

private:
	OnlineFn _online;
	void *_ctx;
	uint32_t _drop;
};

}  // namespace mt
