/*
 * SPDX-License-Identifier: MIT
 * BbsChess - legal move generation, FEN export, and bounded minimax AI.
 */

#include "BbsChess.h"
#include <ctype.h>
#include <stdio.h>

namespace bbs {

namespace {

inline int sqFile(int sq) { return sq & 7; }
inline int sqRank(int sq) { return sq >> 3; }
inline int makeSq(int r, int f) { return (r << 3) | f; }
inline bool inBoard(int r, int f) { return r >= 0 && r < 8 && f >= 0 && f < 8; }
inline int pieceSide(int8_t p) { return p > 0 ? 0 : (p < 0 ? 1 : -1); }
inline int pieceType(int8_t p) { return p < 0 ? -p : p; }

char pieceChar(int8_t p)
{
	switch (p) {
	case CH_WP: return 'P';
	case CH_WN: return 'N';
	case CH_WB: return 'B';
	case CH_WR: return 'R';
	case CH_WQ: return 'Q';
	case CH_WK: return 'K';
	case CH_BP: return 'p';
	case CH_BN: return 'n';
	case CH_BB: return 'b';
	case CH_BR: return 'r';
	case CH_BQ: return 'q';
	case CH_BK: return 'k';
	default: return '.';
	}
}

void moveToUci(const ChessMove& mv, char* out, size_t cap)
{
	if (!out || cap < 5) return;
	out[0] = (char)('a' + sqFile(mv.from));
	out[1] = (char)('1' + sqRank(mv.from));
	out[2] = (char)('a' + sqFile(mv.to));
	out[3] = (char)('1' + sqRank(mv.to));
	size_t idx = 4;
	if (mv.promo && cap >= 6) {
		switch (mv.promo) {
		case CH_WN: out[idx++] = 'n'; break;
		case CH_WB: out[idx++] = 'b'; break;
		case CH_WR: out[idx++] = 'r'; break;
		case CH_WQ: out[idx++] = 'q'; break;
		default: break;
		}
	}
	out[idx] = '\0';
}

void applyMoveUnchecked(ChessMatch& m, const ChessMove& mv)
{
	int8_t p = m.board[mv.from];
	int8_t cap = m.board[mv.to];
	int pt = pieceType(p);
	uint8_t side = m.turn;
	int fr = sqRank(mv.from), ff = sqFile(mv.from);
	int tr = sqRank(mv.to), tf = sqFile(mv.to);

	/* En passant capture */
	if (pt == CH_WP && mv.to == m.ep_sq && cap == CH_EMPTY) {
		int cap_sq = makeSq(fr, tf);
		m.board[cap_sq] = CH_EMPTY;
		cap = (side == 0) ? CH_BP : CH_WP;
	}

	/* Move piece */
	m.board[mv.from] = CH_EMPTY;
	if (mv.promo) {
		m.board[mv.to] = (side == 0) ? (int8_t)mv.promo : (int8_t)(-mv.promo);
	} else {
		m.board[mv.to] = p;
	}

	/* Castling rook move */
	if (pt == CH_WK && (tf - ff == 2 || ff - tf == 2)) {
		if (tf == 6) {
			m.board[makeSq(fr, 5)] = m.board[makeSq(fr, 7)];
			m.board[makeSq(fr, 7)] = CH_EMPTY;
		} else if (tf == 2) {
			m.board[makeSq(fr, 3)] = m.board[makeSq(fr, 0)];
			m.board[makeSq(fr, 0)] = CH_EMPTY;
		}
	}

	/* Update castling rights */
	if (pt == CH_WK) {
		m.castling &= (side == 0) ? (uint8_t)~0x03 : (uint8_t)~0x0C;
	}
	if (mv.from == 0 || mv.to == 0) m.castling &= (uint8_t)~0x02;
	if (mv.from == 7 || mv.to == 7) m.castling &= (uint8_t)~0x01;
	if (mv.from == 56 || mv.to == 56) m.castling &= (uint8_t)~0x08;
	if (mv.from == 63 || mv.to == 63) m.castling &= (uint8_t)~0x04;

	/* Update en passant square */
	m.ep_sq = -1;
	if (pt == CH_WP && (tr - fr == 2 || fr - tr == 2)) {
		m.ep_sq = (int8_t)makeSq((fr + tr) / 2, ff);
	}

	if (pt == CH_WP || cap != CH_EMPTY) {
		m.halfmove = 0;
	} else if (m.halfmove < 250) {
		m.halfmove++;
	}

	if (side == 1) {
		m.fullmove++;
	}
	m.turn = side ? 0 : 1;
}

int generatePseudoMoves(const ChessMatch& m, ChessMove* out, int max_out)
{
	int count = 0;
	auto push = [&](int from, int to, uint8_t promo = 0) {
		if (count < max_out) {
			out[count++] = ChessMove{(uint8_t)from, (uint8_t)to, promo};
		}
	};

	uint8_t side = m.turn;
	int dir = (side == 0) ? 1 : -1;
	int start_rank = (side == 0) ? 1 : 6;
	int promo_rank = (side == 0) ? 7 : 0;

	static constexpr int kKnight[8][2] = {
		{-2, -1}, {-2, 1}, {-1, -2}, {-1, 2}, {1, -2}, {1, 2}, {2, -1}, {2, 1}
	};
	static constexpr int kBishop[4][2] = {{-1, -1}, {-1, 1}, {1, -1}, {1, 1}};
	static constexpr int kRook[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
	static constexpr int kKing[8][2] = {
		{-1, -1}, {-1, 0}, {-1, 1}, {0, -1}, {0, 1}, {1, -1}, {1, 0}, {1, 1}
	};

	for (int sq = 0; sq < 64; sq++) {
		int8_t p = m.board[sq];
		if (pieceSide(p) != (int)side) continue;
		int pt = pieceType(p);
		int r = sqRank(sq), f = sqFile(sq);

		if (pt == CH_WP) {
			int nr = r + dir;
			if (inBoard(nr, f) && m.board[makeSq(nr, f)] == CH_EMPTY) {
				if (nr == promo_rank) {
					push(sq, makeSq(nr, f), CH_WQ);
					push(sq, makeSq(nr, f), CH_WR);
					push(sq, makeSq(nr, f), CH_WB);
					push(sq, makeSq(nr, f), CH_WN);
				} else {
					push(sq, makeSq(nr, f));
					int nr2 = r + 2 * dir;
					if (r == start_rank && m.board[makeSq(nr2, f)] == CH_EMPTY) {
						push(sq, makeSq(nr2, f));
					}
				}
			}
			for (int df = -1; df <= 1; df += 2) {
				int nf = f + df;
				if (!inBoard(nr, nf)) continue;
				int tsq = makeSq(nr, nf);
				if (pieceSide(m.board[tsq]) == (int)(side ^ 1)) {
					if (nr == promo_rank) {
						push(sq, tsq, CH_WQ);
						push(sq, tsq, CH_WR);
						push(sq, tsq, CH_WB);
						push(sq, tsq, CH_WN);
					} else {
						push(sq, tsq);
					}
				} else if (tsq == m.ep_sq) {
					push(sq, tsq);
				}
			}
		} else if (pt == CH_WN) {
			for (int k = 0; k < 8; k++) {
				int nr = r + kKnight[k][0], nf = f + kKnight[k][1];
				if (inBoard(nr, nf) && pieceSide(m.board[makeSq(nr, nf)]) != (int)side) {
					push(sq, makeSq(nr, nf));
				}
			}
		} else if (pt == CH_WB || pt == CH_WR || pt == CH_WQ) {
			const int (*dirs)[2] = (pt == CH_WB) ? kBishop : kRook;
			int n_dirs = (pt == CH_WQ) ? 8 : 4;
			for (int d = 0; d < n_dirs; d++) {
				int dr = (pt == CH_WQ && d >= 4) ? kBishop[d - 4][0] : dirs[d][0];
				int df = (pt == CH_WQ && d >= 4) ? kBishop[d - 4][1] : dirs[d][1];
				int nr = r + dr, nf = f + df;
				while (inBoard(nr, nf)) {
					int tsq = makeSq(nr, nf);
					int s = pieceSide(m.board[tsq]);
					if (s == (int)side) break;
					push(sq, tsq);
					if (s != -1) break;
					nr += dr;
					nf += df;
				}
			}
		} else if (pt == CH_WK) {
			for (int k = 0; k < 8; k++) {
				int nr = r + kKing[k][0], nf = f + kKing[k][1];
				if (inBoard(nr, nf) && pieceSide(m.board[makeSq(nr, nf)]) != (int)side) {
					push(sq, makeSq(nr, nf));
				}
			}
			/* Castling */
			int home_r = (side == 0) ? 0 : 7;
			uint8_t k_bit = (side == 0) ? 0x01 : 0x04;
			uint8_t q_bit = (side == 0) ? 0x02 : 0x08;
			if (r == home_r && f == 4 && !chessIsSquareAttacked(m, sq, side ^ 1)) {
				if ((m.castling & k_bit) &&
				    m.board[makeSq(home_r, 5)] == CH_EMPTY &&
				    m.board[makeSq(home_r, 6)] == CH_EMPTY &&
				    !chessIsSquareAttacked(m, makeSq(home_r, 5), side ^ 1) &&
				    !chessIsSquareAttacked(m, makeSq(home_r, 6), side ^ 1)) {
					push(sq, makeSq(home_r, 6));
				}
				if ((m.castling & q_bit) &&
				    m.board[makeSq(home_r, 3)] == CH_EMPTY &&
				    m.board[makeSq(home_r, 2)] == CH_EMPTY &&
				    m.board[makeSq(home_r, 1)] == CH_EMPTY &&
				    !chessIsSquareAttacked(m, makeSq(home_r, 3), side ^ 1) &&
				    !chessIsSquareAttacked(m, makeSq(home_r, 2), side ^ 1)) {
					push(sq, makeSq(home_r, 2));
				}
			}
		}
	}
	return count;
}

int evalBoard(const ChessMatch& m)
{
	static constexpr int kVal[7] = {0, 100, 320, 330, 500, 900, 20000};
	int score = 0;
	for (int sq = 0; sq < 64; sq++) {
		int8_t p = m.board[sq];
		if (p == CH_EMPTY) continue;
		int pt = pieceType(p);
		int r = sqRank(sq), f = sqFile(sq);
		int center = (3 - (f > 3 ? f - 4 : 3 - f)) + (3 - (r > 3 ? r - 4 : 3 - r));
		int v = kVal[pt] + (pt <= CH_WQ ? center * 4 : 0);
		if (pt == CH_WP) {
			v += (p > 0 ? r : (7 - r)) * 6;
		}
		score += (p > 0) ? v : -v;
	}
	return (m.turn == 0) ? score : -score;
}

struct BotSearchCtx {
	uint32_t nodes;
	static constexpr uint32_t MAX_NODES = 3500;
	ChessMove lists[4][224];
};

int alphabeta(ChessMatch& m, int depth, int alpha, int beta, BotSearchCtx& ctx)
{
	if (ctx.nodes >= BotSearchCtx::MAX_NODES || depth <= 0) {
		ctx.nodes++;
		return evalBoard(m);
	}
	ctx.nodes++;
	ChessMove* moves = ctx.lists[depth];
	int n = chessGenerateLegalMoves(m, moves, 224);
	if (n == 0) {
		return chessInCheck(m, m.turn) ? (-15000 - depth * 10) : 0;
	}
	/* Put captures first for quick pruning */
	int cap_idx = 0;
	for (int i = 0; i < n; i++) {
		if (m.board[moves[i].to] != CH_EMPTY) {
			ChessMove tmp = moves[cap_idx];
			moves[cap_idx] = moves[i];
			moves[i] = tmp;
			cap_idx++;
		}
	}

	int best = -30000;
	for (int i = 0; i < n; i++) {
		ChessMatch next = m;
		applyMoveUnchecked(next, moves[i]);
		int sc = -alphabeta(next, depth - 1, -beta, -alpha, ctx);
		if (sc > best) best = sc;
		if (best > alpha) alpha = best;
		if (alpha >= beta) break;
		if (ctx.nodes >= BotSearchCtx::MAX_NODES) break;
	}
	return best;
}

}  // namespace

void chessInit(ChessMatch& m, uint32_t id, const uint8_t* white_pub, const char* white_name,
	       const uint8_t* black_pub, const char* black_name, bool vs_bot, uint32_t now)
{
	m.clear();
	m.valid = 1;
	m.vs_bot = vs_bot ? 1 : 0;
	m.turn = 0;
	m.status = GAME_ACTIVE;
	m.castling = 0x0F;
	m.ep_sq = -1;
	m.fullmove = 1;
	m.id = id;
	m.updated_at = now;
	if (white_pub) memcpy(m.white_pub, white_pub, PUBKEY_LEN);
	if (black_pub) memcpy(m.black_pub, black_pub, PUBKEY_LEN);
	snprintf(m.white_name, sizeof(m.white_name), "%s", white_name ? white_name : "White");
	snprintf(m.black_name, sizeof(m.black_name), "%s", black_name ? black_name : "Black");

	static constexpr int8_t kBack[8] = {CH_WR, CH_WN, CH_WB, CH_WQ, CH_WK, CH_WB, CH_WN, CH_WR};
	for (int f = 0; f < 8; f++) {
		m.board[makeSq(0, f)] = kBack[f];
		m.board[makeSq(1, f)] = CH_WP;
		m.board[makeSq(6, f)] = CH_BP;
		m.board[makeSq(7, f)] = (int8_t)(-kBack[f]);
	}
}

bool chessIsSquareAttacked(const ChessMatch& m, int sq, uint8_t by_side)
{
	int r = sqRank(sq), f = sqFile(sq);
	/* Pawns attacking sq */
	int pawn_r = (by_side == 0) ? (r - 1) : (r + 1);
	int8_t atk_pawn = (by_side == 0) ? CH_WP : CH_BP;
	if (inBoard(pawn_r, f - 1) && m.board[makeSq(pawn_r, f - 1)] == atk_pawn) return true;
	if (inBoard(pawn_r, f + 1) && m.board[makeSq(pawn_r, f + 1)] == atk_pawn) return true;

	/* Knights */
	static constexpr int kKnight[8][2] = {
		{-2, -1}, {-2, 1}, {-1, -2}, {-1, 2}, {1, -2}, {1, 2}, {2, -1}, {2, 1}
	};
	int8_t atk_n = (by_side == 0) ? CH_WN : CH_BN;
	for (int k = 0; k < 8; k++) {
		int nr = r + kKnight[k][0], nf = f + kKnight[k][1];
		if (inBoard(nr, nf) && m.board[makeSq(nr, nf)] == atk_n) return true;
	}

	/* King */
	static constexpr int kKing[8][2] = {
		{-1, -1}, {-1, 0}, {-1, 1}, {0, -1}, {0, 1}, {1, -1}, {1, 0}, {1, 1}
	};
	int8_t atk_k = (by_side == 0) ? CH_WK : CH_BK;
	for (int k = 0; k < 8; k++) {
		int nr = r + kKing[k][0], nf = f + kKing[k][1];
		if (inBoard(nr, nf) && m.board[makeSq(nr, nf)] == atk_k) return true;
	}

	/* Sliders */
	static constexpr int kDiag[4][2] = {{-1, -1}, {-1, 1}, {1, -1}, {1, 1}};
	static constexpr int kOrth[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
	int8_t atk_b = (by_side == 0) ? CH_WB : CH_BB;
	int8_t atk_r = (by_side == 0) ? CH_WR : CH_BR;
	int8_t atk_q = (by_side == 0) ? CH_WQ : CH_BQ;

	for (int d = 0; d < 4; d++) {
		int nr = r + kDiag[d][0], nf = f + kDiag[d][1];
		while (inBoard(nr, nf)) {
			int8_t p = m.board[makeSq(nr, nf)];
			if (p != CH_EMPTY) {
				if (p == atk_b || p == atk_q) return true;
				break;
			}
			nr += kDiag[d][0];
			nf += kDiag[d][1];
		}
		nr = r + kOrth[d][0];
		nf = f + kOrth[d][1];
		while (inBoard(nr, nf)) {
			int8_t p = m.board[makeSq(nr, nf)];
			if (p != CH_EMPTY) {
				if (p == atk_r || p == atk_q) return true;
				break;
			}
			nr += kOrth[d][0];
			nf += kOrth[d][1];
		}
	}
	return false;
}

bool chessInCheck(const ChessMatch& m, uint8_t side)
{
	int8_t k = (side == 0) ? CH_WK : CH_BK;
	for (int sq = 0; sq < 64; sq++) {
		if (m.board[sq] == k) {
			return chessIsSquareAttacked(m, sq, side ^ 1);
		}
	}
	return false;
}

namespace {

bool isLegal(const ChessMatch& m, const ChessMove& mv)
{
	ChessMatch copy = m;
	applyMoveUnchecked(copy, mv);
	return !chessInCheck(copy, m.turn);
}

}  // namespace

bool chessInsufficientMaterial(const ChessMatch& m)
{
	int minors = 0;
	int bishop_colour[2] = {-1, -1};
	for (int sq = 0; sq < 64; sq++) {
		const int pt = pieceType(m.board[sq]);
		if (pt == CH_EMPTY || pt == CH_WK) continue;
		if (pt != CH_WN && pt != CH_WB) return false;
		minors++;
		if (pt == CH_WB) {
			bishop_colour[pieceSide(m.board[sq])] = (sqRank(sq) + sqFile(sq)) & 1;
		}
	}
	if (minors <= 1) return true;
	return minors == 2 && bishop_colour[0] >= 0 && bishop_colour[0] == bishop_colour[1];
}

int chessGenerateLegalMoves(const ChessMatch& m, ChessMove* out, int max_out)
{
	ChessMove pseudo[CHESS_MAX_PSEUDO_MOVES];
	int pn = generatePseudoMoves(m, pseudo, CHESS_MAX_PSEUDO_MOVES);
	int count = 0;
	for (int i = 0; i < pn && count < max_out; i++) {
		if (isLegal(m, pseudo[i])) {
			out[count++] = pseudo[i];
		}
	}
	return count;
}

bool chessHasLegalMove(const ChessMatch& m)
{
	ChessMove pseudo[CHESS_MAX_PSEUDO_MOVES];
	int pn = generatePseudoMoves(m, pseudo, CHESS_MAX_PSEUDO_MOVES);
	for (int i = 0; i < pn; i++) {
		if (isLegal(m, pseudo[i])) {
			return true;
		}
	}
	return false;
}

bool chessApplyUciMove(ChessMatch& m, const char* uci, uint32_t now)
{
	if (!m.valid || m.status != GAME_ACTIVE || !uci) return false;
	size_t len = strlen(uci);
	if (len < 4 || len > 5) return false;
	int ff = tolower((unsigned char)uci[0]) - 'a';
	int fr = uci[1] - '1';
	int tf = tolower((unsigned char)uci[2]) - 'a';
	int tr = uci[3] - '1';
	if (!inBoard(fr, ff) || !inBoard(tr, tf)) return false;

	uint8_t promo = 0;
	if (len == 5) {
		switch (tolower((unsigned char)uci[4])) {
		case 'q': promo = CH_WQ; break;
		case 'r': promo = CH_WR; break;
		case 'b': promo = CH_WB; break;
		case 'n': promo = CH_WN; break;
		default: return false;
		}
	}

	uint8_t from = (uint8_t)makeSq(fr, ff);
	uint8_t to = (uint8_t)makeSq(tr, tf);

	ChessMove pseudo[CHESS_MAX_PSEUDO_MOVES];
	int pn = generatePseudoMoves(m, pseudo, CHESS_MAX_PSEUDO_MOVES);
	bool matched = false;
	ChessMove chosen{};
	for (int i = 0; i < pn; i++) {
		if (pseudo[i].from == from && pseudo[i].to == to && pseudo[i].promo == promo) {
			chosen = pseudo[i];
			matched = isLegal(m, chosen);
			break;
		}
	}
	if (!matched) return false;

	applyMoveUnchecked(m, chosen);
	moveToUci(chosen, m.last_move, sizeof(m.last_move));
	m.updated_at = now;

	if (!chessHasLegalMove(m)) {
		if (chessInCheck(m, m.turn)) {
			m.status = (m.turn == 0) ? GAME_BLACK_WIN : GAME_WHITE_WIN;
		} else {
			m.status = GAME_DRAW;
		}
	} else if (m.halfmove >= 100 || chessInsufficientMaterial(m)) {
		m.status = GAME_DRAW;
	}
	return true;
}

bool chessToFen(const ChessMatch& m, char* out, size_t cap)
{
	if (!out || cap < 24) return false;
	size_t w = 0;
	for (int r = 7; r >= 0; r--) {
		int empty = 0;
		for (int f = 0; f < 8; f++) {
			int8_t p = m.board[makeSq(r, f)];
			if (p == CH_EMPTY) {
				empty++;
			} else {
				if (empty > 0) {
					if (w + 1 >= cap) return false;
					out[w++] = (char)('0' + empty);
					empty = 0;
				}
				if (w + 1 >= cap) return false;
				out[w++] = pieceChar(p);
			}
		}
		if (empty > 0) {
			if (w + 1 >= cap) return false;
			out[w++] = (char)('0' + empty);
		}
		if (r > 0) {
			if (w + 1 >= cap) return false;
			out[w++] = '/';
		}
	}
	char cast[5];
	size_t cw = 0;
	if (m.castling & 0x01) cast[cw++] = 'K';
	if (m.castling & 0x02) cast[cw++] = 'Q';
	if (m.castling & 0x04) cast[cw++] = 'k';
	if (m.castling & 0x08) cast[cw++] = 'q';
	if (cw == 0) cast[cw++] = '-';
	cast[cw] = '\0';

	char ep[3] = {'-', '\0', '\0'};
	if (m.ep_sq >= 0 && m.ep_sq < 64) {
		ep[0] = (char)('a' + sqFile(m.ep_sq));
		ep[1] = (char)('1' + sqRank(m.ep_sq));
	}

	int n = snprintf(out + w, cap - w, " %c %s %s %u %u",
			 m.turn == 0 ? 'w' : 'b', cast, ep,
			 (unsigned)m.halfmove, (unsigned)m.fullmove);
	return n > 0 && w + (size_t)n < cap;
}

bool chessComputeBotMove(const ChessMatch& m, char* uci_out, size_t cap)
{
	if (!m.valid || m.status != GAME_ACTIVE || !uci_out || cap < 6) return false;
	static BotSearchCtx ctx;
	ctx.nodes = 0;
	ChessMove* moves = ctx.lists[3];
	int n = chessGenerateLegalMoves(m, moves, 224);
	if (n <= 0) return false;

	int best_idx = 0;
	int best_score = -40000;
	for (int i = 0; i < n; i++) {
		ChessMatch next = m;
		applyMoveUnchecked(next, moves[i]);
		int sc = -alphabeta(next, 2, -30000, 30000, ctx);
		if (sc > best_score) {
			best_score = sc;
			best_idx = i;
		}
		if (ctx.nodes >= BotSearchCtx::MAX_NODES) break;
	}
	moveToUci(moves[best_idx], uci_out, cap);
	return true;
}

}  // namespace bbs
