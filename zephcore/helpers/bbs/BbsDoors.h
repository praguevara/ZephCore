/*
 * SPDX-License-Identifier: MIT
 * BbsDoors - lightweight text Door Games (Wordle, Hangman, Blackjack, Trivia)
 * playable over both plain MeshCore chat and @B1: Retro Client.
 *
 * Host-tested, zero Zephyr dependencies, zero heap allocations.
 */

#pragma once

#include <stdint.h>
#include <stddef.h>
#include "BbsTypes.h"

namespace bbs {

struct DoorSession {
	uint8_t valid;
	uint8_t pubkey[PUBKEY_LEN];
	uint32_t last_activity;

	/* Wordle */
	uint8_t wordle_active;
	uint8_t wordle_lang;
	uint8_t wordle_idx;
	uint8_t wordle_tries;

	/* Hangman */
	uint8_t hang_active;
	uint8_t hang_lang;
	uint8_t hang_idx;
	uint8_t hang_lives;
	uint32_t hang_guessed_mask;

	/* Blackjack */
	uint8_t bj_active;
	uint8_t bj_p_total;
	uint8_t bj_p_aces;
	uint8_t bj_d_total;
	uint8_t bj_d_aces;
	uint32_t bj_rng;

	/* Trivia */
	uint8_t triv_active;
	uint8_t triv_lang;
	uint8_t triv_idx;
	uint8_t triv_streak;
	uint16_t triv_seen;  // questions asked in this session, one bit each

	void clear() { memset(this, 0, sizeof(*this)); }
};

class BbsDoors {
public:
	BbsDoors();

	void reset();
	/* Returns points earned in this turn (>= 0) to add to user.doors_score. */
	uint16_t handleWordle(const uint8_t* pubkey, uint8_t lang, uint32_t now,
			      const char* arg, char* out, size_t cap);
	uint16_t handleHangman(const uint8_t* pubkey, uint8_t lang, uint32_t now,
			       const char* arg, char* out, size_t cap);
	uint16_t handleBlackjack(const uint8_t* pubkey, uint8_t lang, uint32_t now,
				 const char* arg, char* out, size_t cap);
	uint16_t handleTrivia(const uint8_t* pubkey, uint8_t lang, uint32_t now,
			      const char* arg, char* out, size_t cap);

private:
	DoorSession _slots[MAX_SESSIONS];
	DoorSession* getSlot(const uint8_t* pubkey, uint32_t now);
	static uint32_t nextRand(uint32_t& state);
};

}  // namespace bbs
