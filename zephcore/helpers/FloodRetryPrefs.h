/*
 * SPDX-License-Identifier: MIT
 * The repeater lists of `flood.retry.ignore` and `flood.retry.prefixes`: up to
 * eight 3-byte public key prefixes in hex, "71CE82,C7618C", "" = none. The
 * latter may also be "auto" (helpers/ExitFinder.h).
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define FLOOD_RETRY_LIST_MAX   8
#define FLOOD_RETRY_LIST_SIZE  (FLOOD_RETRY_LIST_MAX * 7)  /* 6 digits and a comma or the NUL */
#define FLOOD_RETRY_COUNT_MAX  5
#define FLOOD_RETRY_HOLD_MAX_MIN 30
#define DIRECT_RETRY_COUNT_MAX 3
#define FLOOD_RETRY_PATH_DEFAULT 2
#define FLOOD_RETRY_PATH_OFF   63   /* the longest path: no limit */
#define FLOOD_RETRY_AUTO       "auto"

static inline int floodRetryHexDigit(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	return -1;
}

/* Well-formed, or empty. */
static inline bool floodRetryListValid(const char* list)
{
	size_t n = strnlen(list, FLOOD_RETRY_LIST_SIZE);
	if (n == 0) return true;
	if (n == FLOOD_RETRY_LIST_SIZE || n % 7 != 6) return false;
	for (size_t i = 0; i < n; i++) {
		if (i % 7 == 6 ? list[i] != ',' : floodRetryHexDigit(list[i]) < 0) return false;
	}
	return true;
}

/* Is a repeater with this path hash (its key's first 1-3 bytes) in a valid list? */
static inline bool floodRetryListHas(const char* list, const uint8_t* hash, uint8_t len)
{
	if (len == 0 || len > 3) return false;
	for (; *list; list += 7) {
		uint8_t i = 0;
		while (i < len &&
		       ((floodRetryHexDigit(list[2 * i]) << 4) | floodRetryHexDigit(list[2 * i + 1])) == hash[i]) {
			i++;
		}
		if (i == len) return true;
		if (list[6] == '\0') break;
	}
	return false;
}
