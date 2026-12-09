/*
 * SPDX-License-Identifier: MIT
 * BbsMedia - zero-heap CRC-16/CCITT, Base64, and media helpers.
 */

#include "BbsMedia.h"
#include <ctype.h>

namespace bbs {

namespace {

int ciCmp(const char* a, const char* b)
{
	while (*a && *b) {
		int ca = tolower((unsigned char)*a);
		int cb = tolower((unsigned char)*b);
		if (ca != cb) return ca - cb;
		a++;
		b++;
	}
	return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

int b64Val(char c)
{
	if (c >= 'A' && c <= 'Z') return c - 'A';
	if (c >= 'a' && c <= 'z') return 26 + (c - 'a');
	if (c >= '0' && c <= '9') return 52 + (c - '0');
	if (c == '+') return 62;
	if (c == '/') return 63;
	return -1;
}

}  // namespace

uint16_t crc16Ccitt(const uint8_t* data, size_t len, uint16_t init)
{
	uint16_t crc = init;
	if (!data && len > 0) return crc;
	for (size_t i = 0; i < len; i++) {
		crc ^= (uint16_t)data[i] << 8;
		for (int b = 0; b < 8; b++) {
			if (crc & 0x8000U) {
				crc = (uint16_t)((crc << 1) ^ 0x1021U);
			} else {
				crc = (uint16_t)(crc << 1);
			}
		}
	}
	return crc;
}

size_t base64Encode(const uint8_t* in, size_t in_len, char* out, size_t out_cap)
{
	static constexpr char kTab[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	if (!out || out_cap == 0) return 0;
	if (!in && in_len > 0) {
		out[0] = '\0';
		return 0;
	}
	size_t needed = ((in_len + 2) / 3) * 4;
	if (needed + 1 > out_cap) {
		out[0] = '\0';
		return 0;
	}

	size_t w = 0;
	for (size_t i = 0; i < in_len; i += 3) {
		uint32_t a = in[i];
		uint32_t b = (i + 1 < in_len) ? in[i + 1] : 0;
		uint32_t c = (i + 2 < in_len) ? in[i + 2] : 0;
		uint32_t triple = (a << 16) | (b << 8) | c;

		out[w++] = kTab[(triple >> 18) & 0x3fU];
		out[w++] = kTab[(triple >> 12) & 0x3fU];
		out[w++] = (i + 1 < in_len) ? kTab[(triple >> 6) & 0x3fU] : '=';
		out[w++] = (i + 2 < in_len) ? kTab[triple & 0x3fU] : '=';
	}
	out[w] = '\0';
	return w;
}

int base64Decode(const char* in, size_t in_len, uint8_t* out, size_t out_cap)
{
	if (!in || !out) return -1;
	if (in_len == 0) return 0;
	if ((in_len % 4) != 0) return -1;

	size_t w = 0;
	for (size_t i = 0; i < in_len; i += 4) {
		char c0 = in[i];
		char c1 = in[i + 1];
		char c2 = in[i + 2];
		char c3 = in[i + 3];

		int v0 = b64Val(c0);
		int v1 = b64Val(c1);
		if (v0 < 0 || v1 < 0) return -1;

		bool pad2 = (c2 == '=');
		bool pad3 = (c3 == '=');
		if (pad2 && !pad3) return -1;
		if ((pad2 || pad3) && (i + 4 < in_len)) return -1;

		int v2 = pad2 ? 0 : b64Val(c2);
		int v3 = pad3 ? 0 : b64Val(c3);
		if (v2 < 0 || v3 < 0) return -1;

		uint32_t triple = ((uint32_t)v0 << 18) | ((uint32_t)v1 << 12) |
				  ((uint32_t)v2 << 6) | (uint32_t)v3;

		if (w >= out_cap) return -1;
		out[w++] = (uint8_t)((triple >> 16) & 0xffU);
		if (!pad2) {
			if (w >= out_cap) return -1;
			out[w++] = (uint8_t)((triple >> 8) & 0xffU);
		}
		if (!pad3) {
			if (w >= out_cap) return -1;
			out[w++] = (uint8_t)(triple & 0xffU);
		}
	}
	return (int)w;
}

const char* mediaKindName(uint8_t kind)
{
	switch (kind) {
	case MEDIA_ANSI:  return "ansi";
	case MEDIA_IMAGE: return "img";
	case MEDIA_AUDIO: return "aud";
	default:          return "?";
	}
}

const char* mediaErrorName(int err)
{
	switch (err) {
	case MEDIA_ERR_INCOMPLETE: return "INCOMPLETE";
	case MEDIA_ERR_BAD_CRC:    return "BAD_CRC";
	case MEDIA_ERR_BUSY:       return "BUSY";
	case MEDIA_ERR_FULL:       return "FULL";
	default:                   return "IO_ERR";
	}
}

bool parseMediaKind(const char* s, uint8_t& out)
{
	if (!s || !s[0]) return false;
	if (ciCmp(s, "ansi") == 0 || ciCmp(s, "art") == 0 || ciCmp(s, "txt") == 0) {
		out = MEDIA_ANSI;
		return true;
	}
	if (ciCmp(s, "img") == 0 || ciCmp(s, "image") == 0) {
		out = MEDIA_IMAGE;
		return true;
	}
	if (ciCmp(s, "aud") == 0 || ciCmp(s, "audio") == 0 || ciCmp(s, "c2") == 0) {
		out = MEDIA_AUDIO;
		return true;
	}
	return false;
}

}  // namespace bbs
