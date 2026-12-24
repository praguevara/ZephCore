/* SPDX-License-Identifier: MIT
 * mdz format 2: firmware patches for Espressif chips, Xtensa and RISC-V. mdz2.c says how it works. */
#ifndef MDZ2_H
#define MDZ2_H
#include "mdz.h"
#ifdef __cplusplus
extern "C" {
#endif

#ifndef MDZ2_POOL
#define MDZ2_POOL 12032 /* address map and model, shared; the patch says how much it was made for */
#endif

struct mdz2_view { /* a line of an image */
	uint32_t at;
	uint8_t b[64];
};

struct mdz2_unit {        /* an instruction, a word or a byte of the old image */
	uint32_t o, t, v; /* offset, target address, the bytes */
	uint8_t w, k;
};

struct mdz2_walk {
	uint32_t o, end;
	uint8_t code, after; /* in a code segment; right behind a jump or among literals */
	uint32_t known;      /* RISC-V: registers that hold the upper part of an address, */
	uint32_t hi[32];     /* and that part */
};

struct mdz2_seg {
	uint32_t va, off, len;
};

struct mdz2_insn {
	uint32_t v, key, mask, dest, imm; /* bytes, hash and mask of the opcode fields, register written */
};

struct mdz2_rc {
	uint32_t range, code, at;
	uint8_t n, i, zeros;
	uint8_t b[32];
};

#define MDZ2_NEAR 32
struct mdz2_near { /* instructions seen in the same context, on both sides of a place */
	uint32_t n[2];
	uint32_t v[2][MDZ2_NEAR];
};

struct mdz2_slot {
	uint8_t p[3]; /* probability, age, check */
};

#define MDZ2_NCTL   594
#define MDZ2_NCTX   395
#define MDZ2_NFLAG  512
#define MDZ2_RAM    64
#define MDZ2_RECENT 16
#define MDZ2_FIX    32

/* Static or borrowed; the head is that of struct mdz_state. */
struct mdz2_state {
	const struct mdz_io *io;
	struct mdz_info in;
	uint32_t patch_len;
	int err;
	uint8_t arch, segs,
		mapped; /* segs: those of the new image are known; mapped: this block tells addresses */
	uint32_t pool;  /* bytes of it in use */
	struct mdz2_rc rc, again;
	struct mdz2_seg seg[2][6];
	uint32_t ram, gp[2];
	uint32_t pos, old_pos;
	uint32_t nmap, nram, nslot, scans;
	uint32_t history, changed;       /* flags of the last units, new offset of the last change */
	struct mdz2_view va, vb, vn, vm; /* walk, look ahead; new image */
	struct mdz2_walk w, ref, tmp;
	uint32_t end; /* of the block, or of the old code that new code may resemble */
	uint32_t hi[32];
	struct mdz2_insn last[3];
	uint8_t ren[32];
	uint32_t recent[3][MDZ2_RECENT];
	uint8_t nrecent[3];
	struct {
		uint32_t from;
		int32_t delta;
	} rmap[MDZ2_RAM], fix[MDZ2_FIX];
	uint8_t page[MDZ_PAGE];
	uint32_t same_off, same_v, same_mask;
	struct mdz2_near near[5];
	uint8_t scan[512];
	int32_t wt[9][3][4], wn[6][5][6], wf[8][7][4], wb[4][5][4];
	uint16_t ctl[MDZ2_NCTL], ctx[MDZ2_NCTX];
	struct mdz2_slot flag[MDZ2_NFLAG];
	uint8_t mem[MDZ2_POOL];
};

int mdz2_info(const struct mdz_io *io, uint32_t patch_len, struct mdz_info *in, uint32_t *pool,
	      uint8_t *arch);
int mdz2_apply(struct mdz2_state *s, const struct mdz_io *io, uint32_t patch_len, uint32_t old_len,
	       uint32_t max_new_len);

#ifdef __cplusplus
}
#endif
#endif
