/*
 * SPDX-License-Identifier: MIT
 * BbsCheckers - 8x8 Checkers legal move gen (mandatory multi-jumps) & bounded AI.
 */

#include "BbsCheckers.h"
#include <ctype.h>
#include <stdio.h>

namespace bbs {

namespace {

inline int darkRank(int idx) { return idx >> 2; }
inline int darkFile(int idx)
{
	int r = idx >> 2;
	return (idx & 3) * 2 + (r & 1);
}
inline int rcToDark(int r, int f)
{
	if (r < 0 || r >= 8 || f < 0 || f >= 8 || ((r + f) & 1) != 0) return -1;
	return (r << 2) | (f >> 1);
}
inline int ckSide(int8_t p) { return p > 0 ? 0 : (p < 0 ? 1 : -1); }
inline bool ckIsKing(int8_t p) { return p == CK_WK || p == CK_BK; }

/* Visits every maximal jump sequence of piece from sq; a crowning jump ends the sequence. */
template <typename Visit>
void forEachJump(int8_t board[32], uint8_t side, int sq, int8_t piece, CheckersMove& cur,
		 Visit& visit, bool& found_any)
{
	static constexpr int kDirs[4][2] = {{1, -1}, {1, 1}, {-1, -1}, {-1, 1}};
	int r = darkRank(sq), f = darkFile(sq);

	for (int d = 0; d < 4; d++) {
		int dr = kDirs[d][0], df = kDirs[d][1];
		if (!ckIsKing(piece)) {
			if (side == 0 && dr < 0) continue;
			if (side == 1 && dr > 0) continue;
		}
		int mr = r + dr, mf = f + df;
		int lr = r + 2 * dr, lf = f + 2 * df;
		int mid = rcToDark(mr, mf);
		int land = rcToDark(lr, lf);
		if (mid < 0 || land < 0) continue;
		if (ckSide(board[mid]) != (int)(side ^ 1) || board[land] != CK_EMPTY) continue;
		if (cur.len >= 9) continue;

		int8_t saved_mid = board[mid];
		int8_t saved_sq = board[sq];
		board[sq] = CK_EMPTY;
		board[mid] = CK_EMPTY;
		board[land] = piece;
		cur.path[cur.len++] = (uint8_t)land;

		bool crowned = !ckIsKing(piece) && ((side == 0 && lr == 7) || (side == 1 && lr == 0));
		bool sub = false;
		if (!crowned) {
			forEachJump(board, side, land, piece, cur, visit, sub);
		}
		if (!sub) {
			visit(cur);
		}
		found_any = true;

		cur.len--;
		board[land] = CK_EMPTY;
		board[mid] = saved_mid;
		board[sq] = saved_sq;
	}
}

/* Visits every legal move of the side to move: the jumps if there is one
 * (capture is mandatory), else the simple moves. */
template <typename Visit>
void forEachLegalMove(const CheckersMatch& m, Visit visit)
{
	int8_t work[32];
	memcpy(work, m.board, 32);
	bool any_jump = false;
	for (int i = 0; i < 32; i++) {
		if (ckSide(work[i]) != (int)m.turn) continue;
		CheckersMove cur{};
		cur.len = 1;
		cur.path[0] = (uint8_t)i;
		cur.is_jump = 1;
		bool found = false;
		forEachJump(work, m.turn, i, work[i], cur, visit, found);
		any_jump = any_jump || found;
	}
	if (any_jump) {
		return;
	}

	static constexpr int kDirs[4][2] = {{1, -1}, {1, 1}, {-1, -1}, {-1, 1}};
	for (int i = 0; i < 32; i++) {
		int8_t p = m.board[i];
		if (ckSide(p) != (int)m.turn) continue;
		int r = darkRank(i), f = darkFile(i);
		for (int d = 0; d < 4; d++) {
			int dr = kDirs[d][0], df = kDirs[d][1];
			if (!ckIsKing(p)) {
				if (m.turn == 0 && dr < 0) continue;
				if (m.turn == 1 && dr > 0) continue;
			}
			int dst = rcToDark(r + dr, f + df);
			if (dst >= 0 && m.board[dst] == CK_EMPTY) {
				visit(CheckersMove{2, {(uint8_t)i, (uint8_t)dst}, 0});
			}
		}
	}
}

void applyMoveUnchecked(CheckersMatch& m, const CheckersMove& mv)
{
	int8_t p = m.board[mv.path[0]];
	if (mv.is_jump || !ckIsKing(p)) {
		m.quiet_plies = 0;
	} else if (m.quiet_plies < 255) {
		m.quiet_plies++;
	}
	m.board[mv.path[0]] = CK_EMPTY;
	for (uint8_t i = 0; i + 1 < mv.len; i++) {
		int r1 = darkRank(mv.path[i]), f1 = darkFile(mv.path[i]);
		int r2 = darkRank(mv.path[i + 1]), f2 = darkFile(mv.path[i + 1]);
		if (r2 - r1 == 2 || r1 - r2 == 2) {
			int mid = rcToDark((r1 + r2) / 2, (f1 + f2) / 2);
			if (mid >= 0) m.board[mid] = CK_EMPTY;
		}
	}
	uint8_t dst = mv.path[mv.len - 1];
	int dr = darkRank(dst);
	if (p == CK_WM && dr == 7) p = CK_WK;
	if (p == CK_BM && dr == 0) p = CK_BK;
	m.board[dst] = p;
	if (m.turn == 1) m.fullmove++;
	m.turn = m.turn ? 0 : 1;
}

int evalBoard(const CheckersMatch& m)
{
	int sc = 0;
	for (int i = 0; i < 32; i++) {
		int8_t p = m.board[i];
		if (p == CK_EMPTY) continue;
		int r = darkRank(i);
		int v = ckIsKing(p) ? 180 : (100 + (p > 0 ? r * 4 : (7 - r) * 4));
		sc += (p > 0) ? v : -v;
	}
	return m.turn == 0 ? sc : -sc;
}

struct CkSearchCtx {
	uint32_t nodes;
	static constexpr uint32_t MAX_NODES = 3500;
	CheckersMove lists[5][48];
};

int alphabeta(CheckersMatch& m, int depth, int alpha, int beta, CkSearchCtx& ctx)
{
	if (ctx.nodes >= CkSearchCtx::MAX_NODES || depth <= 0) {
		ctx.nodes++;
		return evalBoard(m);
	}
	ctx.nodes++;
	CheckersMove* moves = ctx.lists[depth];
	int n = checkersGenerateLegalMoves(m, moves, 48);
	if (n == 0) {
		return -10000 - depth * 10;
	}
	int best = -20000;
	for (int i = 0; i < n; i++) {
		CheckersMatch next = m;
		applyMoveUnchecked(next, moves[i]);
		int sc = -alphabeta(next, depth - 1, -beta, -alpha, ctx);
		if (sc > best) best = sc;
		if (best > alpha) alpha = best;
		if (alpha >= beta) break;
		if (ctx.nodes >= CkSearchCtx::MAX_NODES) break;
	}
	return best;
}

}  // namespace

void checkersInit(CheckersMatch& m, uint32_t id, const uint8_t* white_pub, const char* white_name,
		  const uint8_t* black_pub, const char* black_name, bool vs_bot, uint32_t now)
{
	m.clear();
	m.valid = 1;
	m.vs_bot = vs_bot ? 1 : 0;
	m.turn = 0;
	m.status = GAME_ACTIVE;
	m.fullmove = 1;
	m.id = id;
	m.updated_at = now;
	if (white_pub) memcpy(m.white_pub, white_pub, PUBKEY_LEN);
	if (black_pub) memcpy(m.black_pub, black_pub, PUBKEY_LEN);
	snprintf(m.white_name, sizeof(m.white_name), "%s", white_name ? white_name : "White");
	snprintf(m.black_name, sizeof(m.black_name), "%s", black_name ? black_name : "Black");

	for (int i = 0; i < 12; i++) m.board[i] = CK_WM;
	for (int i = 20; i < 32; i++) m.board[i] = CK_BM;
}

int checkersGenerateLegalMoves(const CheckersMatch& m, CheckersMove* out, int max_out)
{
	int count = 0;
	forEachLegalMove(m, [&](const CheckersMove& mv) {
		if (count < max_out) out[count++] = mv;
	});
	return count;
}

bool checkersHasLegalMove(const CheckersMatch& m)
{
	bool any = false;
	forEachLegalMove(m, [&](const CheckersMove&) { any = true; });
	return any;
}

void checkersMoveToStr(const CheckersMove& mv, char* out, size_t cap)
{
	if (!out || cap == 0) return;
	size_t w = 0;
	for (uint8_t i = 0; i < mv.len && w + 2 < cap; i++) {
		out[w++] = (char)('a' + darkFile(mv.path[i]));
		out[w++] = (char)('1' + darkRank(mv.path[i]));
	}
	out[w] = '\0';
}

bool checkersApplyMove(CheckersMatch& m, const char* move_str, uint32_t now)
{
	if (!m.valid || m.status != GAME_ACTIVE || !move_str) return false;
	size_t slen = strlen(move_str);
	if (slen < 4 || (slen % 2) != 0 || slen > 18) return false;

	uint8_t parsed[9];
	uint8_t plen = (uint8_t)(slen / 2);
	for (uint8_t i = 0; i < plen; i++) {
		int f = tolower((unsigned char)move_str[i * 2]) - 'a';
		int r = move_str[i * 2 + 1] - '1';
		int sq = rcToDark(r, f);
		if (sq < 0) return false;
		parsed[i] = (uint8_t)sq;
	}

	CheckersMove chosen{};
	bool matched = false;
	forEachLegalMove(m, [&](const CheckersMove& mv) {
		if (!matched && mv.len == plen && memcmp(mv.path, parsed, plen) == 0) {
			chosen = mv;
			matched = true;
		}
	});
	if (!matched) return false;

	applyMoveUnchecked(m, chosen);
	checkersMoveToStr(chosen, m.last_move, sizeof(m.last_move));
	m.updated_at = now;

	if (!checkersHasLegalMove(m)) {
		m.status = (m.turn == 0) ? GAME_BLACK_WIN : GAME_WHITE_WIN;
	} else if (m.quiet_plies >= CHECKERS_DRAW_QUIET_PLIES) {
		m.status = GAME_DRAW;
	}
	return true;
}

bool checkersToCompactBoard(const CheckersMatch& m, char* out, size_t cap)
{
	if (!out || cap < 34) return false;
	for (int i = 0; i < 32; i++) {
		switch (m.board[i]) {
		case CK_WM: out[i] = 'w'; break;
		case CK_WK: out[i] = 'W'; break;
		case CK_BM: out[i] = 'b'; break;
		case CK_BK: out[i] = 'B'; break;
		default: out[i] = '.'; break;
		}
	}
	out[32] = '\0';
	return true;
}

bool checkersComputeBotMove(const CheckersMatch& m, char* move_out, size_t cap)
{
	if (!m.valid || m.status != GAME_ACTIVE || !move_out || cap < 5) return false;
	static CkSearchCtx ctx;
	ctx.nodes = 0;
	CheckersMove* moves = ctx.lists[4];
	int n = checkersGenerateLegalMoves(m, moves, 48);
	if (n <= 0) return false;

	int best_idx = 0;
	int best_score = -30000;
	for (int i = 0; i < n; i++) {
		CheckersMatch next = m;
		applyMoveUnchecked(next, moves[i]);
		int sc = -alphabeta(next, 3, -20000, 20000, ctx);
		if (sc > best_score) {
			best_score = sc;
			best_idx = i;
		}
		if (ctx.nodes >= CkSearchCtx::MAX_NODES) break;
	}
	checkersMoveToStr(moves[best_idx], move_out, cap);
	return true;
}

}  // namespace bbs
