/*
 * SPDX-License-Identifier: MIT
 * OtaCompat - board and partition-map compatibility tag for MCUboot OTA streams.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ZTC_OTA_MAGIC_LEN 8U
#define ZTC_OTA_BOARD_MAX 48U
#define ZTC_OTA_PAYLOAD_LEN (4U + ZTC_OTA_BOARD_MAX)

struct ztc_ota_tag {
	char magic[ZTC_OTA_MAGIC_LEN];
	uint8_t slot0_le[4];
	char board[ZTC_OTA_BOARD_MAX];
};

enum ztc_ota_tag_result {
	ZTC_OTA_TAG_NONE = 0,
	ZTC_OTA_TAG_MATCH = 1,
	ZTC_OTA_TAG_MISMATCH = 2,
};

struct ztc_ota_scan_state {
	uint32_t expected_slot0;
	const char *expected_board;
	uint8_t matched;
	uint8_t payload[ZTC_OTA_PAYLOAD_LEN];
	enum ztc_ota_tag_result result;
};

static inline bool ztc_ota_magic_byte(uint8_t idx, uint8_t b)
{
	switch (idx) {
	case 0: return b == 'Z';
	case 1: return b == 'T';
	case 2: return b == 'C';
	case 3: return b == 'O';
	case 4: return b == 'T';
	case 5: return b == 'A';
	case 6: return b == '1';
	case 7: return b == ':';
	default: return false;
	}
}

static inline void ztc_ota_scan_init(struct ztc_ota_scan_state *state,
				     uint32_t expected_slot0,
				     const char *expected_board)
{
	if (!state) return;
	memset(state, 0, sizeof(*state));
	state->expected_slot0 = expected_slot0;
	state->expected_board = expected_board ? expected_board : "";
}

static inline void ztc_ota_scan_feed(struct ztc_ota_scan_state *state,
				     const uint8_t *data, size_t len)
{
	if (!state || !data || state->result != ZTC_OTA_TAG_NONE) return;

	for (size_t i = 0; i < len; ++i) {
		uint8_t b = data[i];
		if (state->matched < ZTC_OTA_MAGIC_LEN) {
			if (ztc_ota_magic_byte(state->matched, b)) {
				state->matched++;
			} else {
				state->matched = ztc_ota_magic_byte(0, b) ? 1U : 0U;
			}
			continue;
		}
		state->payload[state->matched - ZTC_OTA_MAGIC_LEN] = b;
		state->matched++;
		if (state->matched == ZTC_OTA_MAGIC_LEN + ZTC_OTA_PAYLOAD_LEN) {
			const uint8_t *p = state->payload;
			const uint32_t slot0 = (uint32_t)p[0] |
					       ((uint32_t)p[1] << 8) |
					       ((uint32_t)p[2] << 16) |
					       ((uint32_t)p[3] << 24);
			const char *board = (const char *)(p + 4);
			if (memchr(board, '\0', ZTC_OTA_BOARD_MAX) != NULL) {
				if (slot0 == state->expected_slot0 &&
				    strncmp(board, state->expected_board, ZTC_OTA_BOARD_MAX) == 0) {
					state->result = ZTC_OTA_TAG_MATCH;
				} else {
					state->result = ZTC_OTA_TAG_MISMATCH;
				}
				return;
			}
			state->matched = 0;
		}
	}
}

#ifdef __cplusplus
}
#endif
