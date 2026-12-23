/*
 * SPDX-License-Identifier: MIT
 * BbsText - parsing and field helpers shared by the BBS engine and the repeater CLI.
 */

#pragma once

#include <ctype.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace bbs {

/* Decimal digits only, no sign or trailing text, no overflow. */
inline bool parseU32(const char* s, uint32_t& out)
{
	if (!s || !isdigit((unsigned char)*s)) return false;
	uint32_t v = 0;
	while (*s && isdigit((unsigned char)*s)) {
		uint32_t d = (uint32_t)(*s - '0');
		if (v > (0xFFFFFFFFu - d) / 10u) return false;
		v = v * 10u + d;
		s++;
	}
	if (*s != '\0') return false;
	out = v;
	return true;
}

/* Board and bulletin ids are 1..255; anything else names none. */
inline bool toId8(uint32_t v, uint8_t& out)
{
	if (v < 1 || v > 255) return false;
	out = (uint8_t)v;
	return true;
}

inline bool parseId8(const char* s, uint8_t& out)
{
	uint32_t v = 0;
	return parseU32(s, v) && toId8(v, out);
}

/* Copies at most cap-1 bytes of in without splitting a UTF-8 sequence; returns the length. */
inline size_t copyText(const char* in, char* out, size_t cap)
{
	if (!out || cap == 0) return 0;
	size_t n = in ? strlen(in) : 0;
	if (n > cap - 1) {
		n = cap - 1;
		while (n > 0 && ((uint8_t)in[n] & 0xC0) == 0x80) n--;
	}
	if (n > 0) memcpy(out, in, n);
	out[n] = '\0';
	return n;
}

/* The length of s[0, len) without a UTF-8 sequence left incomplete at its end. */
inline size_t utf8Whole(const char* s, size_t len)
{
	size_t i = len;
	while (i > 0 && len - i < 3 && ((uint8_t)s[i - 1] & 0xC0) == 0x80) i--;
	if (i == 0) return len;
	const uint8_t lead = (uint8_t)s[i - 1];
	const size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
	return (len - (i - 1) >= need) ? len : i - 1;
}

/* copyText, with ':' '|' CR and LF turned into spaces so the text stays one B1 field. */
inline size_t copyField(const char* in, char* out, size_t cap)
{
	const size_t n = copyText(in, out, cap);
	for (size_t i = 0; i < n; i++) {
		if (out[i] == ':' || out[i] == '|' || out[i] == '\r' || out[i] == '\n') out[i] = ' ';
	}
	return n;
}

/* copyField, with ';' '=' and control characters also turned into spaces so the text
 * stays one value of a k=v; payload. */
inline size_t copyValueField(const char* in, char* out, size_t cap)
{
	const size_t n = copyField(in, out, cap);
	for (size_t i = 0; i < n; i++) {
		const uint8_t c = (uint8_t)out[i];
		if (c == ';' || c == '=' || c < 0x20 || c == 0x7F) out[i] = ' ';
	}
	return n;
}

/* Index of the first item of a 1-based page; false when the page is past the end.
 * Pages come from the network, so the product is never formed out of range. */
inline bool pageStart(int page, int per_page, int count, int& start)
{
	start = 0;
	if (per_page <= 0 || count <= 0) return false;
	if (page > 1) {
		if (page - 1 > (count - 1) / per_page) return false;
		start = (page - 1) * per_page;
	}
	return true;
}

/* Appends an item snprintf wrote into a buffer of item_cap: whole, or not at all when
 * it was cut or does not fit in out. */
inline void appendItem(char* out, size_t cap, size_t& used, const char* item, int len, size_t item_cap)
{
	if (len <= 0 || (size_t)len >= item_cap || used + (size_t)len >= cap) return;
	memcpy(out + used, item, (size_t)len);
	used += (size_t)len;
}

}  // namespace bbs
