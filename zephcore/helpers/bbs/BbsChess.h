/*
 * SPDX-License-Identifier: MIT
 * BbsChess - compact, zero-heap correspondence Chess rules & bounded AI.
 *
 * Host-tested, zero Zephyr dependencies.
 */

#pragma once

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "BbsTypes.h"

namespace bbs {

enum GameStatus : uint8_t {
	GAME_ACTIVE = 0,
	GAME_WHITE_WIN = 1,
	GAME_BLACK_WIN = 2,
	GAME_DRAW = 3,
};

enum ChessPiece : int8_t {
	CH_EMPTY = 0,
	CH_WP = 1, CH_WN = 2, CH_WB = 3, CH_WR = 4, CH_WQ = 5, CH_WK = 6,
	CH_BP = -1, CH_BN = -2, CH_BB = -3, CH_BR = -4, CH_BQ = -5, CH_BK = -6,
};

struct ChessMove {
	uint8_t from;
	uint8_t to;
	uint8_t promo;  // 0 or 2..5 (N/B/R/Q)
};

struct ChessMatch {
	uint8_t valid;
	uint8_t vs_bot;
	uint8_t turn;       // 0 = White, 1 = Black
	uint8_t status;     // GameStatus
	uint8_t castling;   // bit0=WK, bit1=WQ, bit2=BK, bit3=BQ
	int8_t ep_sq;       // -1 or 0..63
	uint8_t halfmove;
	uint8_t bot_white;  // vs_bot only: 1 when the bot has White
	uint16_t fullmove;
	uint32_t id;
	uint32_t updated_at;
	uint8_t white_pub[PUBKEY_LEN];
	uint8_t black_pub[PUBKEY_LEN];
	char white_name[HANDLE_MAX + 1];
	char black_name[HANDLE_MAX + 1];
	char last_move[8];
	int8_t board[64];   // sq = rank * 8 + file (rank 0 = '1', rank 7 = '8')

	void clear() { memset(this, 0, sizeof(*this)); ep_sq = -1; }
};

/* 0 when pub plays White, 1 Black, -1 neither; the bot's side matches no key. */
template <typename MatchT>
inline int matchSideOf(const MatchT& m, const uint8_t* pub)
{
	const bool bot_w = m.vs_bot && m.bot_white;
	const bool bot_b = m.vs_bot && !m.bot_white;
	if (!bot_w && memcmp(m.white_pub, pub, PUBKEY_LEN) == 0) return 0;
	if (!bot_b && memcmp(m.black_pub, pub, PUBKEY_LEN) == 0) return 1;
	return -1;
}

template <typename MatchT>
inline bool botToMove(const MatchT& m)
{
	return m.valid && m.vs_bot && m.status == GAME_ACTIVE && m.turn == (m.bot_white ? 0 : 1);
}

void chessInit(ChessMatch& m, uint32_t id, const uint8_t* white_pub, const char* white_name,
	       const uint8_t* black_pub, const char* black_name, bool vs_bot, uint32_t now);

bool chessIsSquareAttacked(const ChessMatch& m, int sq, uint8_t by_side);
bool chessInCheck(const ChessMatch& m, uint8_t side);
/* No position has more pseudo-legal moves than this, so a list of this size is never cut. */
static constexpr int CHESS_MAX_PSEUDO_MOVES = 323;

/* At most max_out legal moves; 218 is the most any position has. */
int chessGenerateLegalMoves(const ChessMatch& m, ChessMove* out, int max_out);
bool chessHasLegalMove(const ChessMatch& m);
/* K v K, K and one minor v K, or K+B v K+B with bishops on one colour: no mate is possible. */
bool chessInsufficientMaterial(const ChessMatch& m);
bool chessApplyUciMove(ChessMatch& m, const char* uci, uint32_t now);
bool chessToFen(const ChessMatch& m, char* out, size_t cap);
bool chessComputeBotMove(const ChessMatch& m, char* uci_out, size_t cap);

}  // namespace bbs
