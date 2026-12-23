/*
 * SPDX-License-Identifier: MIT
 * A Meshtastic text may be longer than a MeshCore one. Pure code, host tested.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace mt {

/* Copies text (not NUL terminated) into dst, cap bytes with the NUL. One that does not fit is cut
 * between characters and ends in "…". Returns the length written. */
inline size_t clipText(char *dst, size_t cap, const char *text, size_t len)
{
	static const char mark[] = "\xE2\x80\xA6";
	const size_t mark_len = sizeof(mark) - 1;

	if (cap == 0) {
		return 0;
	}
	if (len < cap) {
		memcpy(dst, text, len);
		dst[len] = '\0';
		return len;
	}
	if (cap <= mark_len) {
		dst[0] = '\0';
		return 0;
	}
	size_t n = cap - 1 - mark_len;

	while (n > 0 && ((uint8_t)text[n] & 0xC0) == 0x80) {
		n--;
	}
	memcpy(dst, text, n);
	memcpy(dst + n, mark, sizeof(mark));
	return n + mark_len;
}

}  // namespace mt
