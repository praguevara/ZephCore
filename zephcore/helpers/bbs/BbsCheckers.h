/*
 * SPDX-License-Identifier: MIT
 * BbsCheckers - compact, zero-heap correspondence Checkers (8x8) & bounded AI.
 *
 * Host-tested, zero Zephyr dependencies.
 */

#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "BbsChess.h"  // GameStatus

namespace bbs {

enum CheckersPiece : int8_t {
	CK_EMPTY = 0,
	CK_WM = 1,   // White man (moves up: rank 0 -> 7)
	CK_WK = 2,   // White king
	CK_BM = -1,  // Black man (moves down: rank 7 -> 0)
	CK_BK = -2,  // Black king
};

struct CheckersMove {
	uint8_t len;       // number of squares in path (2..9)
	uint8_t path[9];   // dark square indices 0..31
	uint8_t is_jump;
};

struct CheckersMatch {
	uint8_t valid;
	uint8_t vs_bot;
	uint8_t turn;       // 0 = White, 1 = Black
	uint8_t status;     // GameStatus
	uint16_t fullmove;
	uint8_t bot_white;  // vs_bot only: 1 when the bot has White
	uint8_t quiet_plies;  // plies since the last capture or man move
	uint32_t id;
	uint32_t updated_at;
	uint8_t white_pub[PUBKEY_LEN];
	uint8_t black_pub[PUBKEY_LEN];
	char white_name[HANDLE_MAX + 1];
	char black_name[HANDLE_MAX + 1];
	char last_move[18];
	int8_t board[32];   // dark squares 0..31 where (rank + file) % 2 == 0

	void clear() { memset(this, 0, sizeof(*this)); }
};

/* A game is drawn after 40 moves each with no capture and no man moved. */
static constexpr uint8_t CHECKERS_DRAW_QUIET_PLIES = 80;

void checkersInit(CheckersMatch& m, uint32_t id, const uint8_t* white_pub, const char* white_name,
		  const uint8_t* black_pub, const char* black_name, bool vs_bot, uint32_t now);

/* At most max_out legal moves; moves past it are left out of the list only. */
int checkersGenerateLegalMoves(const CheckersMatch& m, CheckersMove* out, int max_out);
bool checkersHasLegalMove(const CheckersMatch& m);
bool checkersApplyMove(CheckersMatch& m, const char* move_str, uint32_t now);
bool checkersToCompactBoard(const CheckersMatch& m, char* out, size_t cap);
void checkersMoveToStr(const CheckersMove& mv, char* out, size_t cap);
bool checkersComputeBotMove(const CheckersMatch& m, char* move_out, size_t cap);

}  // namespace bbs
