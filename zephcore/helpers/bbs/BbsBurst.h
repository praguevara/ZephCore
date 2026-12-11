/*
 * SPDX-License-Identifier: MIT
 * A @B1: reply too long for one message, sent as "@B1:PART:<seq>:<i>/<n>:<chunk>" frames.
 * The chunks, joined in order, are what follows "@B1:OK:<seq>:" in a single reply.
 */

#pragma once

#include <stddef.h>
#include <stdio.h>

#include "ZCommand.h"

namespace bbs {

class ReplyBurst {
public:
	/* Fits a page of four posts of full length. */
	static constexpr size_t BODY_CAP = 672;
	/* Leaves room for the PART header within MAX_REPLY_BYTES. */
	static constexpr size_t CHUNK_MAX = 120;

	/* Where the NUL-terminated text to send is written, before start(). */
	char* body() { return _body; }

	/* Cuts body() into parts and returns how many there are. */
	unsigned start(const char* seq)
	{
		snprintf(_seq, sizeof(_seq), "%s", (seq && seq[0]) ? seq : "0");
		_parts = 0;
		for (size_t at = 0; _body[at]; at += chunkLen(at)) {
			_parts++;
		}
		_sent = 0;
		_at = 0;
		return _parts;
	}

	/* Writes the next part; false when all of them have been taken. */
	bool next(char* out, size_t cap)
	{
		if (_sent >= _parts) {
			return false;
		}
		const size_t n = chunkLen(_at);
		snprintf(out, cap, "@B1:PART:%s:%u/%u:%.*s", _seq, _sent + 1, _parts, (int)n, _body + _at);
		_at += n;
		_sent++;
		return true;
	}

	void clear()
	{
		_parts = 0;
		_sent = 0;
	}

private:
	/* Never inside a UTF-8 sequence, unless the text is not UTF-8 at all. */
	size_t chunkLen(size_t at) const
	{
		const size_t n = zcmd::utf8Cut(_body + at, CHUNK_MAX);
		return n ? n : CHUNK_MAX;
	}

	char _body[BODY_CAP] = "";
	char _seq[12] = "0";
	size_t _at = 0;
	unsigned _parts = 0;
	unsigned _sent = 0;
};

}  // namespace bbs
