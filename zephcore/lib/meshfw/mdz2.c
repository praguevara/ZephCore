/* SPDX-License-Identifier: MIT
 * mdz format 2: decoder for relocation-aware patches of Espressif images (Xtensa, RISC-V).
 *
 * The control part of a patch lists the blocks that the new image copies from the old one. It is read twice:
 * first to learn where every old address went, then block by block next to the contents. Copied instructions
 * are predicted with their targets moved; what differs, and what is new, is coded field by field. The model
 * of a new instruction learns from the old code around the same place, which is read again for every
 * instruction: slow, but it needs no memory.
 *
 * tools/meshfw/mdz2enc.c includes this file with MDZ2_ENCODER set, so encoder and decoder are the same code:
 * functions that code a value take it, use it only in the encoder, and return what a decoder reads. */
#include "mdz2.h"

#if MDZ_V2
#include <string.h>

typedef struct mdz2_state S;

#if MDZ_V1 /* not a node: any chip */
#define MDZ2_XTENSA 1
#define MDZ2_RISCV  1
#elif defined(__XTENSA__)
#define MDZ2_XTENSA 1
#define MDZ2_RISCV  0
#else
#define MDZ2_XTENSA 0
#define MDZ2_RISCV  1
#endif

#ifdef MDZ2_ENCODER
#define ENC(x) (x)
static void encode(S *s, uint32_t p, uint32_t bit);
static uint32_t log_bit(S *s, uint32_t bit);
static void want_counts(S *s, uint32_t *nblock);
static uint32_t want_kind(S *s, uint32_t end);
static uint32_t want_new(S *s, uint32_t off, uint32_t w);
static uint32_t want_flip(S *s, uint32_t n);
static uint32_t want_pad(S *s, uint32_t n);
static void want_block(S *s, uint32_t k, uint32_t n, uint32_t *ins, uint32_t *off, uint32_t *len);
#else
#define ENC(x) ((void)(x), 0U)
#endif

enum { NONE, XTENSA, RISCV };

enum { /* kinds of units; those up to K_LAST_INSN are instructions */
       K_INS,
       K_CALL,
       K_L32R,
       K_JUMP,
       K_BRANCH,
       K_HI,
       K_LO,
       K_LAST_INSN = K_LO,
       K_POINTER,
       K_WORD,
       K_BYTE,
       K_PAD,
};

enum {
	NUM = 48, /* contexts of an unsigned number */
	SNUM = 50,

	C_NBLOCK = 0,
	C_NRAM = C_NBLOCK + NUM,
	C_RADDR = C_NRAM + NUM,
	C_RDELTA = C_RADDR + NUM,
	C_INS = C_RDELTA + SNUM,
	C_EQUAL = C_INS + NUM,
	C_SKIP = C_EQUAL + 4,
	C_LEN = C_SKIP + 4 * SNUM,
	C_PAD = C_LEN + 2 * NUM,
	C_PADN = C_PAD + 16,
	C_FLIP = C_PADN + 4,
	C_CTL_END = C_FLIP + 32,

	C_LIT = 0,
	C_BYTE = C_LIT + 8,
	C_PNEAR = C_BYTE + 4,
	C_PDELTA = C_PNEAR + 1,
	C_SAME = C_PDELTA + SNUM,
	C_TNEAR = C_SAME + 8,
	C_TDELTA = C_TNEAR + 4,
	C_CALL = C_TDELTA + 3 * SNUM,
	C_L32R = C_CALL + SNUM,
	C_HIT = C_L32R + NUM,
	C_INDEX = C_HIT + 8,
	C_CTX_END = C_INDEX + 4 * 16,

	SCAN = 32768,  /* how far around a place the model looks for old code */
	SCANS = 65536, /* how often: bounds the time */
	BACK = 4096,   /* how far back to look for the start of a function */
	POOL = 4096,   /* and how far to look for a literal */
	MIN_SLOTS = 512,
	MAX_BLOCKS = 16384,
	RUN = 6, /* bytes of a map entry */
	LOADER = 0x20,
	LOADER_END = 0x70, /* the table of segments in every image that MCUboot starts */
	SMAX = 2815,
};

typedef char check_ctl[C_CTL_END <= MDZ2_NCTL && C_CTX_END <= MDZ2_NCTX ? 1 : -1];
#ifndef MDZ2_ENCODER
typedef char check_size[sizeof(struct mdz2_state) <= sizeof(struct mdz_state) ? 1 : -1];
#endif
typedef char check_page[MDZ_PAGE % 64 == 0 && MDZ_PAGE >= 128 ? 1 : -1];

static void fail(S *s, int err)
{
	if (!s->err) {
		s->err = err;
	}
}

static int32_t sext(uint32_t v, unsigned int bits)
{
	uint32_t m = 1U << (bits - 1);

	v &= (m << 1) - 1;
	return (int32_t)(v ^ m) - (int32_t)m;
}

/* ------------------------------------------------------------------ range coder */

#ifndef MDZ2_ENCODER
static uint8_t next_byte(S *s, struct mdz2_rc *r)
{
	if (r->i == r->n) {
		uint32_t left = s->patch_len - r->at, n = left < sizeof(r->b) ? left : sizeof(r->b);

		if (n == 0) { /* the encoder drops trailing zeros */
			if (++r->zeros > 4) {
				r->zeros--;
				fail(s, MDZ_E_CORRUPT);
			}
			return 0;
		}
		if (s->io->read_patch(s->io->ctx, r->at, r->b, n)) {
			fail(s, MDZ_E_IO);
			return 0;
		}
		r->at += n;
		r->n = (uint8_t)n;
		r->i = 0;
	}
	return r->b[r->i++];
}

static uint32_t decode(S *s, struct mdz2_rc *r, uint32_t p)
{
	uint32_t bound = (uint32_t)(((uint64_t)r->range * p) >> 16), bit = r->code < bound;

	if (bit) {
		r->range = bound;
	} else {
		r->code -= bound;
		r->range -= bound;
	}
	while (r->range < (1U << 24)) {
		r->range <<= 8;
		r->code = r->code << 8 | next_byte(s, r);
	}
	return bit;
}

static void start(S *s, struct mdz2_rc *r)
{
	int i;

	r->range = 0xffffffffU;
	r->code = 0;
	r->at = s->in.body;
	r->n = r->i = r->zeros = 0;
	for (i = 0; i < 4; i++) {
		r->code = r->code << 8 | next_byte(s, r);
	}
}
#endif

/* One bit with the probability p / 65536 that it is 1. */
static uint32_t code(S *s, uint32_t p, uint32_t bit)
{
#ifdef MDZ2_ENCODER
	encode(s, p, bit);
	return bit;
#else
	(void)bit;
	return decode(s, &s->rc, p);
#endif
}

/* ------------------------------------------------------------------ simple contexts: 13 bits and an age */

static uint32_t adapt(uint16_t *c, uint32_t bit)
{
	static const uint8_t rate[5] = {1, 2, 3, 3, 4};
	uint32_t age = *c & 7, p = *c & 0xfff8;

	p = bit ? p + ((65535 - p) >> rate[age]) : p - (p >> rate[age]);
	p = p < 8 ? 8 : p;
	*c = (uint16_t)((p & 0xfff8) | (age < 4 ? age + 1 : 4));
	return bit;
}

/* control: 1 reads the control part, 2 reads it again, 0 anything else */
static uint32_t bit(S *s, int control, unsigned int c, uint32_t b)
{
	uint16_t *x = control ? &s->ctl[c] : &s->ctx[c];
	uint32_t p = *x & 0xfff8;

	if (control == 2) {
#ifdef MDZ2_ENCODER
		b = log_bit(s, b);
#else
		b = decode(s, &s->again, p);
#endif
	} else {
		b = code(s, p, b);
	}
	return adapt(x, b);
}

static uint32_t raw(S *s, int control, uint32_t b)
{
#ifdef MDZ2_ENCODER
	return control == 2 ? log_bit(s, b) : code(s, 32768, b);
#else
	return control == 2 ? decode(s, &s->again, 32768) : code(s, 32768, b);
#endif
}

/* Exp-Golomb, below 2^24 */
static uint32_t num(S *s, int control, unsigned int c, uint32_t v)
{
	uint32_t n = 0, m = 1, i;

	v = ENC(v) + 1;
	while (n < 24 && bit(s, control, c + n, v >> (n + 1) != 0)) {
		n++;
	}
	if (n == 24) {
		fail(s, MDZ_E_CORRUPT);
		return 0;
	}
	for (i = n; i-- > 0;) {
		uint32_t b = v >> i & 1;

		m = m * 2 + (i == n - 1 ? bit(s, control, c + 24 + n, b) : raw(s, control, b));
	}
	return m - 1;
}

static int32_t snum(S *s, int control, unsigned int c, int32_t v)
{
	uint32_t neg;
	int32_t m;

	v = (int32_t)ENC(v);
	if (!bit(s, control, c + 48, v != 0)) {
		return 0;
	}
	neg = bit(s, control, c + 49, v < 0);
	m = (int32_t)num(s, control, c, (uint32_t)(v < 0 ? -v : v) - 1) + 1;
	return neg ? -m : m;
}

/* ------------------------------------------------------------------ images: bytes beyond the end read as 0
 */

static uint32_t get(S *s, struct mdz2_view *v, int new, uint32_t off)
{
	uint32_t line = off & ~63U, n = 64;

	if (off >= (new ? s->pos : s->in.old_len)) {
		return 0;
	}
	if (new &&off >= (s->pos & ~(uint32_t)(MDZ_PAGE - 1))) {
		return s->page[off & (MDZ_PAGE - 1)];
	}
	if (v->at != line) {
		if (!new && s->in.old_len - line < n) {
			n = s->in.old_len - line;
		}
		if ((new ? s->io->read_new : s->io->read_old)(s->io->ctx, line, v->b, n)) {
			fail(s, MDZ_E_IO);
			memset(v->b, 0, sizeof(v->b));
		}
		v->at = line;
	}
	return v->b[off & 63];
}

static uint32_t old_bytes(S *s, struct mdz2_view *v, uint32_t off, uint32_t w)
{
	uint32_t r = 0, i;

	for (i = 0; i < w; i++) {
		r |= get(s, v, 0, off + i) << (8 * i);
	}
	return r;
}

static uint32_t new_word(S *s, struct mdz2_view *v, uint32_t off)
{
	return get(s, v, 1, off) | get(s, v, 1, off + 1) << 8 | get(s, v, 1, off + 2) << 16 |
	       get(s, v, 1, off + 3) << 24;
}

static void put(S *s, uint32_t b)
{
	uint32_t n = s->pos & (MDZ_PAGE - 1);

	if (s->pos >= s->in.new_len) {
		fail(s, MDZ_E_CORRUPT);
	}
	if (s->err) {
		return;
	}
	s->page[n] = (uint8_t)b;
	s->pos++;
	if (n == MDZ_PAGE - 1 || s->pos == s->in.new_len) {
		if (s->io->write_new(s->io->ctx, s->pos - n - 1, s->page, n + 1)) {
			fail(s, MDZ_E_IO);
		}
		if (s->io->yield) {
			s->io->yield(s->io->ctx);
		}
	}
}

static void put_all(S *s, uint32_t v, uint32_t w)
{
	while (w--) {
		put(s, v & 255);
		v >>= 8;
	}
}

/* ------------------------------------------------------------------ addresses */

static int segment(const S *s, int new, uint32_t off)
{
	int i;

	for (i = 0; i < 6; i++) {
		if (off - s->seg[new][i].off < s->seg[new][i].len) {
			return i;
		}
	}
	return -1;
}

static int is_code(int seg)
{
	return seg >= 0 && !(seg & 1);
}

static uint32_t address(const S *s, int new, uint32_t off)
{
	int i = segment(s, new, off);

	return i < 0 ? off : off - s->seg[new][i].off + s->seg[new][i].va;
}

static int by_address(const S *s, int new, uint32_t v)
{
	int i;

	for (i = 0; i < 6; i++) {
		if (v - s->seg[new][i].va < s->seg[new][i].len) {
			return i;
		}
	}
	return -1;
}

static int is_pointer(const S *s, uint32_t v)
{
	return by_address(s, 0, v) >= 0 || (s->ram && v - s->ram < 0x100000);
}

/* The table that the loader of the chip uses: magic, entry, and address, offset, size of code in RAM, data in
 * RAM, the same for RTC RAM, then code and constants in flash. */
static void read_segments(S *s, int new)
{
	uint32_t i, f, w[3], limit = new ? s->in.new_len : s->in.old_len;

	for (i = 0; i < 6; i++) {
		for (f = 0; f < 3; f++) {
			uint32_t off = LOADER + 8 + i * 12 + f * 4;

			w[f] = new ? new_word(s, &s->vn, off) : old_bytes(s, &s->va, off, 4);
		}
		if (w[1] <= limit && w[2] <= limit - w[1]) {
			s->seg[new][i].va = w[0];
			s->seg[new][i].off = w[1];
			s->seg[new][i].len = w[2];
		}
	}
}

static uint32_t run(const S *s, uint32_t i, uint32_t *to)
{
	const uint8_t *p = s->mem + i * RUN;

	*to = p[3] | (uint32_t)p[4] << 8 | (uint32_t)p[5] << 16;
	return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16;
}

/* first run that starts behind an old offset */
static uint32_t find_run(const S *s, uint32_t off)
{
	uint32_t lo = 0, hi = s->nmap, to;

	while (lo < hi) {
		uint32_t mid = (lo + hi) / 2;

		if (run(s, mid, &to) <= off) {
			lo = mid + 1;
		} else {
			hi = mid;
		}
	}
	return lo;
}

/* Where an old offset went. */
static uint32_t map_offset(const S *s, uint32_t off)
{
	uint32_t i = find_run(s, off), from, to;

	if (i == 0) {
		return off;
	}
	from = run(s, i - 1, &to);
	return off - from + to;
}

/* From this old offset on, up to the next run, the new offset is to; runs from there up to end go. */
static void add_run(S *s, uint32_t from, uint32_t end, uint32_t to)
{
	uint32_t a = from ? find_run(s, from - 1) : 0, b = end > from ? find_run(s, end - 1) : a;
	uint8_t *p = s->mem + a * RUN;

	if ((s->nmap - (b - a) + 1) * RUN + MIN_SLOTS * sizeof(struct mdz2_slot) > s->pool) {
		fail(s, MDZ_E_LIMIT);
		return;
	}
	memmove(p + RUN, s->mem + b * RUN, (s->nmap - b) * RUN);
	s->nmap = s->nmap - (b - a) + 1;
	p[0] = (uint8_t)from;
	p[1] = (uint8_t)(from >> 8);
	p[2] = (uint8_t)(from >> 16);
	p[3] = (uint8_t)to;
	p[4] = (uint8_t)(to >> 8);
	p[5] = (uint8_t)(to >> 16);
}

/* Where an old address went. */
static uint32_t move(S *s, uint32_t v)
{
	int i = by_address(s, 0, v);

	if (i >= 0) {
		if (!s->segs) {
			if (s->pos < LOADER_END) {
				return v;
			}
			read_segments(s, 1);
			s->segs = 1;
		}
		return map_offset(s, v - s->seg[0][i].va + s->seg[0][i].off) - s->seg[1][i].off +
		       s->seg[1][i].va;
	}
	if (s->ram && v - s->ram < 0x100000) {
		uint32_t k = 0;

		while (k < s->nram && s->rmap[k].from <= v) {
			k++;
		}
		return k ? v + (uint32_t)s->rmap[k - 1].delta : v;
	}
	return v;
}

/* ------------------------------------------------------------------ instructions */

static uint32_t length(const S *s, uint32_t v)
{
	return s->arch == RISCV ? ((v & 3) == 3 ? 4 : 2) : (v & 15) < 8 ? 3 : (v & 15) < 14 ? 2 : 4;
}

struct field {
	uint8_t shift, width, role;
};
enum { OP, REG, IMM };

/* Field number i of an instruction, as far as the fields before it are known. */
static int field(const S *s, uint32_t v, uint32_t i, struct field *f)
{
#if MDZ2_XTENSA
	static const struct field rrr[] = {{20, 4, OP}, {16, 4, OP}, {12, 4, REG},
					   {8, 4, REG}, {4, 4, REG}, {0}},
				  l32r[] = {{4, 4, REG}, {16, 8, IMM}, {8, 8, IMM}, {0}},
				  rri8[] = {{12, 4, OP}, {8, 4, REG}, {4, 4, REG}, {16, 8, IMM}, {0}},
				  call[] = {{4, 2, OP}, {16, 8, IMM}, {8, 8, IMM}, {6, 2, IMM}, {0}},
				  bri12[] = {{4, 2, OP},   {6, 2, OP},   {8, 4, REG},
					     {16, 8, IMM}, {12, 4, IMM}, {0}},
				  bri8[] = {{4, 2, OP},  {6, 2, OP},   {12, 4, OP},
					    {8, 4, REG}, {16, 8, IMM}, {0}},
				  mem_n[] = {{8, 4, REG}, {4, 4, REG}, {12, 4, IMM}, {0}},
				  add_n[] = {{12, 4, REG}, {8, 4, REG}, {4, 4, REG}, {0}},
				  addi_n[] = {{8, 4, REG}, {12, 4, REG}, {4, 4, IMM}, {0}},
				  movi_n[] = {{4, 4, OP}, {8, 4, REG}, {12, 4, IMM}, {0}},
				  mov_n[] = {{12, 4, OP}, {8, 4, REG}, {4, 4, REG}, {0}},
				  other[] = {{4, 4, OP}, {8, 4, OP}, {12, 4, OP}, {16, 8, OP}, {0}},
				  wide[] = {{4, 4, OP},  {8, 4, OP},  {12, 4, OP},
					    {16, 8, OP}, {24, 8, OP}, {0}};
	static const struct field *const table[16] = {rrr,   l32r,  rri8,  other,  other,  call,  call, rri8,
						      mem_n, mem_n, add_n, addi_n, movi_n, mov_n, wide, wide};
#endif
#if MDZ2_RISCV
	static const struct field r4[] = {{12, 3, OP},  {7, 5, REG},  {15, 5, REG},
					  {25, 7, IMM}, {20, 5, IMM}, {0}},
				  r4r[] = {{12, 3, OP},  {25, 7, OP},  {7, 5, REG},
					   {15, 5, REG}, {20, 5, REG}, {0}},
				  r4s[] = {{12, 3, OP},  {20, 5, REG}, {15, 5, REG},
					   {25, 7, IMM}, {7, 5, IMM},  {0}},
				  r4u[] = {{7, 5, REG}, {25, 7, IMM}, {20, 5, IMM}, {12, 8, IMM}, {0}},
				  q0[] = {{13, 3, OP},  {7, 3, REG}, {2, 3, REG},
					  {10, 3, IMM}, {5, 2, IMM}, {0}},
				  q1[] = {{13, 3, OP}, {12, 1, IMM}, {7, 5, REG}, {2, 5, IMM}, {0}},
				  q2[] = {{13, 3, OP}, {12, 1, OP}, {7, 5, REG}, {2, 5, REG}, {0}};
#endif
	const struct field *t = NULL;

#if MDZ2_XTENSA
	if (s->arch == XTENSA) {
		static const struct field op0 = {0, 4, OP};

		if (i == 0) {
			*f = op0;
			return 1;
		}
		t = table[v & 15];
		if ((v & 15) == 6 && i > 1 && (v & 0x30)) {
			t = (v & 0x30) == 0x10 || (v & 0xf0) == 0x30 ? bri12 : bri8;
		}
		i--;
	}
#endif
#if MDZ2_RISCV
	if (s->arch == RISCV) {
		static const struct field first[2] = {{0, 2, OP}, {2, 5, OP}};
		uint32_t op = v >> 2 & 31;

		if (i < 1 + ((v & 3) == 3)) {
			*f = first[i];
			return 1;
		}
		i -= 1 + ((v & 3) == 3);
		t = (v & 3) == 0                      ? q0
		    : (v & 3) == 1                    ? q1
		    : (v & 3) == 2                    ? q2
		    : op == 12                        ? r4r
		    : op == 8 || op == 24             ? r4s
		    : op == 13 || op == 5 || op == 27 ? r4u
						      : r4;
	}
#endif
	if (!t || !t[i].width) {
		return 0;
	}
	*f = t[i];
	return 1;
}

static uint32_t bits(uint32_t v, const struct field *f)
{
	return v >> f->shift & ((1U << f->width) - 1);
}

static void describe(const S *s, uint32_t v, struct mdz2_insn *d)
{
	struct field f;
	uint32_t i;

	d->v = v;
	d->key = 1;
	d->mask = 0;
	d->dest = 99;
	d->imm = 0;
	for (i = 0; field(s, v, i, &f); i++) {
		if (f.role == OP) {
			d->key = d->key * 37 + bits(v, &f) + 1;
			d->mask |= ((1U << f.width) - 1) << f.shift;
		} else if (f.role == REG && d->dest == 99) {
			d->dest = bits(v, &f);
		} else if (f.role == IMM) {
			d->imm = d->imm << f.width | bits(v, &f);
		}
	}
#if MDZ2_XTENSA
	if (s->arch == XTENSA) { /* the register that is written; 16: none */
		uint32_t o = v & 15, r = v >> 12 & 15;

		d->dest = o == 0 || o == 10 || o == 11  ? r
			  : o == 1 || o == 8 || o == 13 ? v >> 4 & 15
			  : o == 2                      ? (r >= 4 && r < 8 ? 16 : v >> 4 & 15)
			  : o == 7 || o == 9            ? 16
			  : o == 12                     ? v >> 8 & 15
							: d->dest;
	}
#endif
}

/* What an instruction at address pc refers to. */
static uint32_t kind(const S *s, uint32_t v, uint32_t w, uint32_t pc, uint32_t *t)
{
	*t = 0;
#if MDZ2_XTENSA
	if (s->arch == XTENSA) {
		uint32_t n = v >> 4 & 3, m = v >> 6 & 3, r = v >> 12 & 15;

		if (w == 2 && (v & 0x8f) == 0x8c) {
			*t = pc + 4 + ((v & 0x30) | r);
			return K_BRANCH;
		}
		if (w != 3) {
			return K_INS;
		}
		switch (v & 15) {
		case 1:
			*t = ((pc + 3) & ~3U) + (0xfffc0000 | (v >> 8 & 0xffff) << 2);
			return K_L32R;
		case 5:
			*t = (pc & ~3U) + 4 + (uint32_t)sext(v >> 6, 18) * 4;
			return K_CALL;
		case 6:
			if (n == 0) {
				*t = pc + 4 + (uint32_t)sext(v >> 6, 18);
				return K_JUMP;
			}
			if (n == 1) {
				*t = pc + 4 + (uint32_t)sext(v >> 12, 12);
				return K_BRANCH;
			}
			if (n == 3 && m == 1 && r >= 8 && r <= 10) { /* loop */
				*t = pc + 4 + (v >> 16 & 255);
				return K_BRANCH;
			}
			if (n == 3 && (m == 0 || (m == 1 && r > 1))) {
				return K_INS;
			}
			*t = pc + 4 + (uint32_t)sext(v >> 16, 8);
			return K_BRANCH;
		case 7:
			*t = pc + 4 + (uint32_t)sext(v >> 16, 8);
			return K_BRANCH;
		default:
			return K_INS;
		}
	}
#endif
#if MDZ2_RISCV
	if (s->arch == RISCV) {
		uint32_t op = v & 127;

		if (w == 4 && op == 0x6f) {
			*t = pc + (uint32_t)sext((v >> 31) << 20 | (v >> 12 & 255) << 12 |
							 (v >> 20 & 1) << 11 | (v >> 21 & 1023) << 1,
						 21);
			return K_CALL;
		}
		if (w == 4 && op == 0x63) {
			*t = pc + (uint32_t)sext((v >> 31) << 12 | (v >> 7 & 1) << 11 | (v >> 25 & 63) << 5 |
							 (v >> 8 & 15) << 1,
						 13);
			return K_BRANCH;
		}
		if (w == 2 && (v & 3) == 1 && (v >> 13 & 3) == 1) {
			*t = pc + (uint32_t)sext((v >> 12 & 1) << 11 | (v >> 8 & 1) << 10 |
							 (v >> 9 & 3) << 8 | (v >> 6 & 1) << 7 |
							 (v >> 7 & 1) << 6 | (v >> 2 & 1) << 5 |
							 (v >> 11 & 1) << 4 | (v >> 3 & 7) << 1,
						 12);
			return K_JUMP;
		}
		if (w == 2 && (v & 3) == 1 && (v >> 14 & 3) == 3) {
			*t = pc + (uint32_t)sext((v >> 12 & 1) << 8 | (v >> 5 & 3) << 6 | (v >> 2 & 1) << 5 |
							 (v >> 10 & 3) << 3 | (v >> 3 & 3) << 1,
						 9);
			return K_BRANCH;
		}
	}
#endif
	return K_INS;
}

/* The same instruction with another target. */
static uint32_t aim(const S *s, uint32_t v, uint32_t w, uint32_t k, uint32_t pc, uint32_t t)
{
	uint32_t d = t - pc;

#if MDZ2_XTENSA
	if (s->arch == XTENSA) {
		d -= 4;
		if (w == 2) {
			return (v & 0x0fcf) | (d & 0x30) | (d & 15) << 12;
		}
		switch (k) {
		case K_CALL:
			return (v & 63) | ((t - (pc & ~3U) - 4) >> 2 & 0x3ffff) << 6;
		case K_L32R:
			return (v & 255) | ((t - ((pc + 3) & ~3U)) >> 2 & 0xffff) << 8;
		case K_JUMP:
			return (v & 63) | (d & 0x3ffff) << 6;
		default:
			return (v & 0x3f) == 0x16 ? (v & 0xfff) | (d & 0xfff) << 12
						  : (v & 0xffff) | (d & 255) << 16;
		}
	}
#endif
#if MDZ2_RISCV
	if (s->arch == RISCV) {
		if (w == 4 && k == K_CALL) {
			return (v & 0xfff) | (d >> 20 & 1) << 31 | (d >> 1 & 1023) << 21 |
			       (d >> 11 & 1) << 20 | (d >> 12 & 255) << 12;
		}
		if (w == 4) {
			return (v & 0x1fff07f) | (d >> 12 & 1) << 31 | (d >> 5 & 63) << 25 |
			       (d >> 1 & 15) << 8 | (d >> 11 & 1) << 7;
		}
		if (k == K_JUMP) {
			return (v & 0xe003) | (d >> 11 & 1) << 12 | (d >> 4 & 1) << 11 | (d >> 8 & 3) << 9 |
			       (d >> 10 & 1) << 8 | (d >> 6 & 1) << 7 | (d >> 7 & 1) << 6 |
			       (d >> 1 & 7) << 3 | (d >> 5 & 1) << 2;
		}
		return (v & 0xe383) | (d >> 8 & 1) << 12 | (d >> 3 & 3) << 10 | (d >> 6 & 3) << 5 |
		       (d >> 1 & 3) << 3 | (d >> 5 & 1) << 2;
	}
#endif
	return v;
}

#if MDZ2_XTENSA
/* The assembler picks the short or the long form of an instruction to align what follows: the other form of a
 * common instruction with a target t, and its width, or 0. */
static uint32_t other_form(uint32_t v, uint32_t w, uint32_t pc, uint32_t t, uint32_t *to)
{
	uint32_t o = v & 15, tt = v >> 4 & 15, r = v >> 12 & 15, sr = v >> 8 & 15, z = v >> 16 & 255,
		 d = t - pc - 4;

	if (w == 2) {
		switch (o) {
		case 8: /* l32i, s32i */
		case 9:
			*to = tt << 4 | 2 | sr << 8 | (o == 8 ? 2U : 6U) << 12 | r << 16;
			return 3;
		case 10: /* add */
			*to = tt << 4 | sr << 8 | r << 12 | 0x800000;
			return 3;
		case 11: /* addi */
			*to = r << 4 | 2 | sr << 8 | 0xc000 | (tt ? tt : 255) << 16;
			return 3;
		case 12:
			if (tt < 8) { /* movi */
				z = tt << 4 | r;
				z = z < 96 ? z : z | 0xf80;
				*to = sr << 4 | 2 | (z >> 8) << 8 | 0xa000 | (z & 255) << 16;
			} else { /* beqz, bnez */
				*to = (tt & 4 ? 0x56 : 0x16) | sr << 8 | (d & 0xfff) << 12;
			}
			return 3;
		case 13:
			if (r == 0) { /* mov: or */
				*to = sr << 4 | sr << 8 | tt << 12 | 0x200000;
				return 3;
			}
			if (r == 15 && sr == 0 && (tt < 2 || tt == 3)) { /* ret, retw, nop */
				*to = tt == 3 ? 0x20f0 : 0x80 + tt * 0x10;
				return 3;
			}
			return 0;
		default:
			return 0;
		}
	}
	if (w != 3) {
		return 0;
	}
	if (o == 2 && (r == 2 || r == 6) && z < 16) {
		*to = tt << 4 | (r == 2 ? 8 : 9) | sr << 8 | z << 12;
		return 2;
	}
	if (o == 2 && r == 12 && (z == 255 || (z && z < 16))) {
		*to = (z == 255 ? 0 : z) << 4 | 11 | sr << 8 | tt << 12;
		return 2;
	}
	if (o == 2 && r == 10 && ((z |= sr << 8) >= 0xfe0 || z < 96)) {
		*to = (z >> 4 & 7) << 4 | 12 | tt << 8 | (z & 15) << 12;
		return 2;
	}
	if (o == 0 && z == 0x80) {
		*to = tt << 4 | 10 | sr << 8 | r << 12;
		return 2;
	}
	if (o == 0 && z == 0x20 && tt == sr) {
		*to = r << 4 | 13 | sr << 8;
		return 2;
	}
	if (v == 0x80 || v == 0x90 || v == 0x20f0) {
		*to = 0xf00d + (v == 0x20f0 ? 0x30 : v - 0x80);
		return 2;
	}
	if ((v & 0xbf) == 0x16 && d < 64) {
		*to = (v & 0x40) | 0x8c | (d & 0x30) | sr << 8 | (d & 15) << 12;
		return 2;
	}
	return 0;
}
#endif

#if MDZ2_RISCV
/* The register that an instruction writes, or -1. */
static int written(uint32_t v, uint32_t w)
{
	uint32_t op = v & 127, q = v & 3, f = v >> 13 & 7;

	if (w == 4) {
		return op == 0x23 || op == 0x63 || op == 0x27 || op == 0x0f || op == 0x07 ||
				       (op >= 0x43 && op < 0x50)
			       ? -1
			       : (int)(v >> 7 & 31);
	}
	if (q == 0) {
		return f == 0 || f == 2 ? 8 + (int)(v >> 2 & 7) : -1;
	}
	if (q == 1) {
		return f == 1 ? 1 : f < 4 ? (int)(v >> 7 & 31) : f == 4 ? 8 + (int)(v >> 7 & 7) : -1;
	}
	if (f == 4 && !(v >> 2 & 31)) {
		return v >> 12 & 1 ? 1 : -1;
	}
	return f == 0 || f == 2 || f == 4 ? (int)(v >> 7 & 31) : -1;
}

/* Does it add 12 bits to a register: load, store, addi, jalr. */
static int adds_low(uint32_t v, uint32_t w, uint32_t *reg, uint32_t *low)
{
	uint32_t op = v & 127;

	*reg = v >> 15 & 31;
	if (w == 4 && (op == 0x03 || op == 0x07 || op == 0x67 || (v & 0x707f) == 0x13)) {
		*low = (uint32_t)sext(v >> 20, 12);
		return 1;
	}
	if (w == 4 && (op == 0x23 || op == 0x27)) {
		*low = (uint32_t)sext((v >> 25) << 5 | (v >> 7 & 31), 12);
		return 1;
	}
	return 0;
}

static uint32_t set_low(uint32_t v, uint32_t low)
{
	uint32_t op = v & 127;

	return op == 0x23 || op == 0x27 ? (v & 0x1fff07f) | (low >> 5 & 127) << 25 | (low & 31) << 7
					: (v & 0xfffff) | low << 20;
}

static uint32_t set_high(uint32_t v, uint32_t pc, uint32_t t)
{
	return (v & 0xfff) | ((((v & 127) == 0x17 ? t - pc : t) + 0x800) & 0xfffff000);
}

/* Follow lui and auipc in the new image. */
static void track(S *s, uint32_t v, uint32_t w, uint32_t pc)
{
	uint32_t op = v & 127;

	if (s->arch == RISCV && w == 4) {
		if (op == 0x37 || op == 0x17) {
			s->hi[v >> 7 & 31] = (v & 0xfffff000) + (op == 0x17 ? pc : 0);
		} else if ((v & 0xfffff) == 0x18193) { /* addi gp, gp */
			s->hi[3] += (uint32_t)sext(v >> 20, 12);
		}
	}
}
#endif

/* ------------------------------------------------------------------ walk over the old image */

#if MDZ2_XTENSA
static int is_entry(S *s, struct mdz2_view *v, uint32_t off)
{
	return (off & 3) == 0 && get(s, v, 0, off) == 0x36 && (get(s, v, 0, off + 1) & 15) == 1 &&
	       get(s, v, 0, off + 2) < 8;
}

static int like_pointer(const S *s, uint32_t v)
{
	return is_pointer(s, v) || v >> 20 == 0x400 || v >> 20 == 0x600; /* ROM, registers */
}

/* Words from here to the next function: do they look like literals? */
static int literals(S *s, uint32_t off, uint32_t end)
{
	int score = 0, i;

	for (i = 0; i < 24 && end - off >= 4; i++, off += 4) {
		uint32_t v;

		if (i && is_entry(s, &s->vb, off)) {
			return score > 0;
		}
		v = old_bytes(s, &s->vb, off, 4);
		score += like_pointer(s, v) ? 2 : v >> 24 == 0 || v >> 24 == 255 || !(v & 0xffff) ? 1 : -3;
	}
	return 0;
}
#endif

/* The segment, or the gap between segments, that holds the next unit. */
static void enter(const S *s, struct mdz2_walk *w)
{
	int i = segment(s, 0, w->o), k;

	w->code = s->arch && is_code(i);
	w->after = 1;
	w->known = 0;
	if (i >= 0) {
		w->end = s->seg[0][i].off + s->seg[0][i].len;
		return;
	}
	w->end = s->in.old_len;
	for (k = 0; k < 6; k++) {
		if (s->seg[0][k].len && s->seg[0][k].off > w->o && s->seg[0][k].off < w->end) {
			w->end = s->seg[0][k].off;
		}
	}
}

/* The next unit; w->o is below old_len and moves on by at least one. */
static void next(S *s, struct mdz2_walk *w, struct mdz2_view *view, struct mdz2_unit *u)
{
	uint32_t left, v, n;

	if (w->o >= w->end) {
		enter(s, w);
	}
	left = w->end - w->o;
	u->o = w->o;
	u->t = 0;
	u->v = 0;
	u->w = 1;
	u->k = K_BYTE;
	w->o++;
	if (!w->code) {
		u->v = get(s, view, 0, u->o);
		if ((u->o & 3) == 0 && left >= 4 && segment(s, 0, u->o) >= 0) {
			v = old_bytes(s, view, u->o, 4);
			if (is_pointer(s, v)) {
				u->w = 4;
				u->k = K_POINTER;
				u->t = u->v = v;
				w->o += 3;
			}
		}
		return;
	}
	v = old_bytes(s, view, u->o, left < 4 ? left : 4);
	n = length(s, v);
	u->v = v & 255;
#if MDZ2_XTENSA
	if (s->arch == XTENSA) {
		uint32_t aligned = !(u->o & 3), edge = (u->o | 3) + 1;

		if (aligned && is_entry(s, view, u->o)) {
			w->after = 0;
		}
		if (aligned && w->after && left >= 4) {
			if (w->after == 2 || like_pointer(s, v) || literals(s, u->o, w->end)) {
				w->after = 2;
				u->w = 4;
				u->k = is_pointer(s, v) ? K_POINTER : K_WORD;
				u->t = u->v = v;
				w->o += 3;
				return;
			}
		}
		if (w->after == 1 && !aligned && edge - u->o <= left &&
		    !(v & (0xffffffffU >> (8 * (4 - (edge - u->o)))))) {
			u->w = (uint8_t)(edge - u->o);
			u->k = K_PAD;
			w->o = edge;
			return;
		}
		if (n > left) {
			return;
		}
		if (edge < u->o + n && left >= edge - u->o + 4 && is_entry(s, view, edge)) {
			u->w = (uint8_t)(edge - u->o);
			u->v = v & 0xffffff;
			w->o = edge;
			return;
		}
		if (n < 4) {
			v &= (1U << 8 * n) - 1;
		}
		w->after = n == 2 ? v == 0xf00d || v == 0xf01d
				  : n == 3 && (v == 0 || v == 0x80 || v == 0x90 || (v & 0xfff0ff) == 0xa0 ||
					       (v & 0x3f) == 6);
	}
#endif
#if MDZ2_RISCV
	if (s->arch == RISCV) {
		uint32_t reg, low, op = v & 127;
		int rd;

		if (n > left || (u->o & 1)) {
			return;
		}
		if (n < 4) {
			v &= 0xffff;
		}
		rd = written(v, n);
		if (n == 4 &&
		    (op == 0x37 || op == 0x17)) { /* lui, auipc: the target is known with the first user */
			uint32_t hi = (v & 0xfffff000) + (op == 0x17 ? address(s, 0, u->o) : 0), p = u->o + 4,
				 i;

			u->w = 4;
			u->k = K_INS;
			u->v = v;
			w->o += 3;
			for (i = 0; i < 32 && p + 4 <= w->end; i++) {
				uint32_t x = old_bytes(s, &s->vb, p, 4), l = length(s, x);

				if (adds_low(x, l, &reg, &low) && (int)reg == rd) {
					u->k = K_HI;
					u->t = hi + low;
					break;
				}
				if (written(l == 2 ? x & 0xffff : x, l) == rd) {
					break;
				}
				p += l;
			}
			w->hi[rd] = hi;
			w->known |= 1U << rd;
			return;
		}
		if (adds_low(v, n, &reg, &low) && reg) {
			if (reg == 3 && s->gp[0] && !(w->known & 8)) {
				w->hi[3] = s->gp[0];
				w->known |= 8;
			}
			if (w->known >> reg & 1) {
				u->w = 4;
				u->k = K_LO;
				u->v = v;
				u->t = w->hi[reg] + low;
				w->o += 3;
				if (reg == 3 && rd == 3) {
					w->hi[3] = s->gp[0] = u->t;
				} else if (rd > 0) {
					w->known &= ~(1U << rd);
				}
				return;
			}
		}
		if (rd > 0 && rd != 3) {
			w->known &= ~(1U << rd);
		}
	}
#endif
	if (n > left) {
		return;
	}
	u->w = (uint8_t)n;
	u->v = v;
	u->k = (uint8_t)kind(s, v, n, address(s, 0, u->o), &u->t);
	w->o += n - 1;
}

/* Move to an old offset, in step with the instructions before it. */
static void seek(S *s, struct mdz2_walk *w, uint32_t off)
{
	struct mdz2_unit u;

	if (w->o > off || off - w->o > 512 || off >= w->end) {
		int i = segment(s, 0, off);

		w->o = w->end = off;
		if (off >= s->in.old_len) {
			return;
		}
		enter(s, w);
		if (w->code) {
			uint32_t lo = s->seg[0][i].off, p = off & ~3U;

			lo = off - lo > BACK ? off - BACK : lo;
			w->o = s->arch == RISCV ? (off - lo > 256 ? off - 256 : lo) & ~1U : lo;
			w->o = w->o < s->seg[0][i].off ? s->seg[0][i].off : w->o;
#if MDZ2_XTENSA
			while (s->arch == XTENSA && p >= lo + 4 && !is_entry(s, &s->vb, p)) {
				p -= 4;
			}
			if (s->arch == XTENSA && p > lo && is_entry(s, &s->vb, p)) {
				w->o = p;
			}
#else
			(void)p;
#endif
		}
	}
	while (w->o < off && !s->err) {
		next(s, w, &s->va, &u);
	}
	if (w->o > off) { /* in the middle of a unit */
		w->o = off;
		w->after = 1;
	}
}

/* ------------------------------------------------------------------ mixed contexts */

static int32_t lg(uint32_t x) /* 256 log2(x) */
{
	uint32_t e = 31, m;

	while (!(x >> e)) {
		e--;
	}
	m = x << (15 - e) & 0x7fff;
	return (int32_t)(256 * e + ((m + ((m * (32768 - m) >> 15) * 11 >> 5)) >> 7));
}

static int32_t stretch(uint32_t p)
{
	return lg(p) - lg(65536 - p);
}

static uint32_t squash(int32_t x)
{
	uint32_t a = (uint32_t)(x < 0 ? -x : x), f, q, p;

	a = a > 4095 ? 4095 : a;
	f = a & 255;
	q = (65536 - f * 172 + (f * f * 11276 >> 16)) >> (a >> 8);
	p = 0xffffffffU / (65536 + q);
	p = p > 65534 ? 65534 : p;
	return x < 0 ? 65536 - p : p;
}

static uint32_t hash(uint32_t a, uint32_t b)
{
	a = (a ^ b) * 0x9E3779B1U;
	return a ^ a >> 15;
}

/* 12 bits of probability, 4 bits of age; a slot that belongs to another context starts anew */
static struct mdz2_slot *slot(struct mdz2_slot *t, uint32_t n, uint32_t h)
{
	struct mdz2_slot *x;

	h *= 0x85EBCA6BU;
	x = t + (((uint64_t)h * n) >> 32);
	h = h >> 3 & 255;
	if (x->p[2] != h) {
		x->p[0] = 0;
		x->p[1] = 128;
		x->p[2] = (uint8_t)h;
	}
	return x;
}

struct mix {
	uint32_t n;
	int32_t st[13], *w[13];
};

static void add_input(struct mix *m, uint32_t p, int32_t *w)
{
	m->st[m->n] = stretch(p);
	m->w[m->n++] = w;
}

static void add_slot(struct mix *m, const struct mdz2_slot *x, int32_t w[4])
{
	uint32_t p = x->p[0] | (uint32_t)x->p[1] << 8, age = p & 15;

	if (age) {
		p &= 0xfff0;
		add_input(m, p < 32 ? 32 : p, w + (age < 3 ? 1 : age < 10 ? 2 : 3));
	}
}

static uint32_t mixed(S *s, struct mix *m, uint32_t b)
{
	int64_t sum = 0;
	int32_t e;
	uint32_t i, p;

	for (i = 0; i < m->n; i++) {
		sum += (int64_t)*m->w[i] * m->st[i];
	}
	sum >>= 16;
	p = squash(sum > 4095 ? 4095 : sum < -4095 ? -4095 : (int32_t)sum);
	b = code(s, p, b);
	e = (int32_t)(b << 16) - (int32_t)p;
	for (i = 0; i < m->n; i++) {
		int32_t w = *m->w[i] + (int32_t)(((int64_t)m->st[i] * e * 6) >> 18);

		*m->w[i] = w > 1 << 20 ? 1 << 20 : w < -(1 << 20) ? -(1 << 20) : w;
	}
	return b;
}

static void learn_bit(struct mdz2_slot *x, uint32_t b)
{
	static const uint16_t rate[16] = {40960, 25206, 18204, 14246, 11702, 9929, 8623, 7620,
					  6826,  6182,  5649,  5201,  4818,  4488, 4200, 3947};
	uint32_t p = x->p[0] | (uint32_t)x->p[1] << 8, age = p & 15;

	p &= 0xfff0;
	p = b ? p + ((65535 - p) * rate[age] >> 16) : p - (p * rate[age] >> 16);
	p = p < 32 ? 32 : p > 65503 ? 65503 : p;
	p = (p & 0xfff0) | (age < 15 ? age + 1 : 15);
	x->p[0] = (uint8_t)p;
	x->p[1] = (uint8_t)(p >> 8);
}

/* A value of some bits, most significant first; h[]: hashes of its contexts. */
static uint32_t value(S *s, const uint32_t *h, uint32_t n, uint32_t width, uint32_t y, int32_t (*w)[4])
{
	struct mdz2_slot *t = (struct mdz2_slot *)(void *)(s->mem + s->nmap * RUN), *x[5];
	uint32_t node = 1, k, i;

	for (k = width; k-- > 0;) {
		struct mix m = {0};
		uint32_t b;

		for (i = 0; i < n; i++) {
			x[i] = slot(t, s->nslot, hash(h[i], node));
			add_slot(&m, x[i], w[i]);
		}
		b = mixed(s, &m, y >> k & 1);
		for (i = 0; i < n; i++) {
			learn_bit(x[i], b);
		}
		node = node * 2 + b;
	}
	return node - (1U << width);
}

/* ------------------------------------------------------------------ old code as a model of new code */

static void remember(struct mdz2_near *n, int side, uint32_t v)
{
	if (side == 0 || n->n[1] < MDZ2_NEAR) {
		n->v[side][n->n[side]++ % MDZ2_NEAR] = v;
	}
}

/* Around an old offset, collect what follows the last instructions, or (mask != 0) instructions with these
 * fields. This is where the decoder spends its time, so it has a simpler walk of its own. */
static void scan(S *s, uint32_t off, uint32_t v, uint32_t mask)
{
	int i = segment(s, 0, off), k, xtensa = s->arch == XTENSA;
	uint32_t p1 = 0, p2 = 0, p3 = 0, lo, hi, o, n, w, after = 1;
	const struct mdz2_insn *l = s->last, first = l[0];
	uint8_t *b = s->scan, *p;

	if (mask) {
		if (s->same_off == off && s->same_v == v && s->same_mask == mask) {
			return;
		}
		s->same_off = off;
		s->same_v = v;
		s->same_mask = mask;
	}
	for (k = mask ? 4 : 0; k < (mask ? 5 : 4); k++) {
		s->near[k].n[0] = s->near[k].n[1] = 0;
	}
	if (!is_code(i)) {
		i = segment(s, 1, s->pos);
		if (!is_code(i) || !s->seg[0][i].len) {
			return;
		}
		off = s->seg[0][i].off;
	}
	if (s->scans == SCANS) {
		return;
	}
	s->scans++;
	if (s->io->yield) {
		s->io->yield(s->io->ctx);
	}
	lo = s->seg[0][i].off;
	hi = lo + s->seg[0][i].len;
	o = off - lo > SCAN ? (off - SCAN) & ~3U : lo;
	hi = hi - off > SCAN ? off + SCAN : hi;
	while (o + 4 <= hi) {
		n = hi - o < sizeof(s->scan) ? hi - o : sizeof(s->scan);
		if (s->io->read_old(s->io->ctx, o, b, n)) {
			fail(s, MDZ_E_IO);
			return;
		}
		for (p = b; p < b + n - 3; p += w, o += w) {
			uint32_t x = p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16;

			if (xtensa) {
				if (after) { /* zeros and literals up to the next function */
					uint32_t y = x | (uint32_t)p[3] << 24;

					if (o & 3) {
						w = 1;
						if (after == 2 || p[0] == 0) {
							continue;
						}
					} else if ((x & 0xf80fff) == 0x136) {
						after = 0;
					} else if (after == 2 || is_pointer(s, y) || y >> 20 == 0x400 ||
						   y >> 20 == 0x600) {
						after = 2;
						w = 4;
						continue;
					}
				}
				w = p[0] & 8 ? 2 : 3;
				if (w == 2) {
					w = (p[0] & 15) < 14 ? 2 : 4;
					x = w == 2 ? x & 0xffff : x;
				}
				after = (0x2041 >> (x & 15) & 1) &&
					(x == 0xf01d || (x & 0x3f) == 6 || x == 0 || x == 0x90);
			} else if ((x & 3) == 3) {
				w = 4;
				x |= (uint32_t)p[3] << 24;
			} else {
				w = 2;
				x &= 0xffff;
			}
			if (mask) {
				if ((x & mask) == v) {
					remember(&s->near[4], o >= off, x);
					if (s->near[4].n[1] == MDZ2_NEAR) {
						return;
					}
				}
				continue;
			}
			if (((p1 ^ first.v) & first.mask) == 0) {
				k = o >= off;
				remember(&s->near[0], k, x);
				if (p1 == first.v) {
					remember(&s->near[1], k, x);
				}
				if (((p2 ^ l[1].v) & l[1].mask) == 0) {
					remember(&s->near[2], k, x);
					if (((p3 ^ l[2].v) & l[2].mask) == 0) {
						remember(&s->near[3], k, x);
					}
				}
			}
			p3 = p2;
			p2 = p1;
			p1 = x;
		}
	}
}

/* How often is this bit set in the instructions that agree with the known ones? */
static void add_near(struct mix *m, const struct mdz2_near *n, uint32_t v, uint32_t mask, uint32_t bit,
		     int32_t w[6])
{
	uint32_t c[2] = {0, 0}, all, side, i;

	for (side = 0; side < 2; side++) {
		for (i = 0; i < MDZ2_NEAR && i < n->n[side]; i++) {
			if (((n->v[side][i] ^ v) & mask) == 0) {
				c[(n->v[side][i] & bit) != 0]++;
			}
		}
	}
	all = c[0] + c[1];
	if (all) {
		add_input(m, (c[1] * 4 + 1) * 65536 / (all * 4 + 2),
			  w + (all == 1   ? 0
			       : all < 4  ? 1
			       : all < 8  ? 2
			       : all < 16 ? 3
			       : all < 64 ? 4
					  : 5));
	}
}

enum { ALL, FORM, IMMEDIATES };

/* An instruction. ref: a similar old one, or 0; miss: known to differ from it. FORM leaves the immediate
 * fields out, IMMEDIATES codes just them, and v has the others. */
static uint32_t insn(S *s, uint32_t y, uint32_t ref, int miss, int part, uint32_t v, uint32_t near)
{
	uint32_t rk = ref ? (uint32_t)miss + 1 : 0, key = 1, regs = 0, imm = 0, mask = 0, op = 0, wrong = 0,
		 i;
	int same = ref != 0, second = 0;
	struct field f;

	if (part != IMMEDIATES) {
		scan(s, near, 0, 0);
	}
	for (i = 0; field(s, v, i, &f); i++) {
		struct mdz2_slot *t = (struct mdz2_slot *)(void *)(s->mem + s->nmap * RUN), *x[3];
		uint32_t all = (1U << f.width) - 1, r = 999, q, h[3], n = 3, node = 1, k, j,
			 got = bits(v, &f);

		if (same) {
			r = bits(ref, &f);
		}
		if (part == IMMEDIATES ? f.role != IMM : part == FORM && f.role == IMM) {
			goto known;
		}
		if (f.role != OP && !second) {
			second = 1;
			scan(s, near, v & op, op);
		}
		q = hash(key * 4 + rk, i);
		if (f.role == OP) {
			h[0] = hash(q, 1);
			h[1] = hash(hash(i * 1000 + r, rk), wrong + 0x200);
			n = 2;
		} else if (f.role == REG) {
			uint32_t moved = r == 999 ? r : s->ren[r];

			h[0] = hash(hash(q, r * 1000 + moved), wrong + 0x300);
			h[1] = hash(hash(moved, rk * 8 + f.width), wrong + 0x400);
			h[2] = hash(hash(r, s->last[0].dest), f.shift * 4 + rk + 0x500);
		} else {
			h[0] = hash(hash(q, imm), 0x600);
			h[1] = hash(hash(q, r), imm + 0x700);
			h[2] = hash(hash(r, rk), wrong * 2 + (f.shift > 12) + 0x800);
		}
		v &= ~(all << f.shift);
		for (k = f.width; k-- > 0;) {
			uint32_t bit = 1U << (f.shift + k), own = mask | (all << f.shift & ~(bit * 2 - 1)), b;
			struct mix m = {0};

			for (j = 0; j < n; j++) {
				x[j] = slot(t, s->nslot, hash(h[j], node));
				add_slot(&m, x[j], s->wt[f.role * 3 + rk][j]);
			}
			for (j = 0; j < 5; j++) {
				int32_t *w = s->wn[f.role * 2 + (uint32_t)miss][j];

				add_near(&m, &s->near[j], v, own, bit, w);
				if (f.role != OP && op != mask) {
					add_near(&m, &s->near[j], v, own & (op | all << f.shift), bit, w);
				}
			}
			b = mixed(s, &m, ENC(y) >> f.shift >> k & 1);
			for (j = 0; j < n; j++) {
				learn_bit(x[j], b);
			}
			node = node * 2 + b;
			v |= b ? bit : 0;
		}
		got = bits(v, &f);
		if (same && got != r) {
			wrong++;
		}
known:
		mask |= all << f.shift;
		if (f.role == OP) {
			key = key * 37 + got + 1;
			op |= all << f.shift;
			same = same && got == r;
		} else if (f.role == REG) {
			regs = regs * 32 + got + 1;
		} else {
			imm = imm << f.width | got;
		}
	}
	(void)regs;
	return v;
}

/* Registers of a rewritten function change their names. */
static void renamed(S *s, uint32_t from, uint32_t to)
{
	struct field f;
	uint32_t i;

	for (i = 0; field(s, to, i, &f); i++) {
		if (f.role == OP && bits(from, &f) != bits(to, &f)) {
			return;
		}
	}
	for (i = 0; field(s, to, i, &f); i++) {
		if (f.role == REG) {
			s->ren[bits(from, &f)] = (uint8_t)bits(to, &f);
		}
	}
}

static void push(S *s, uint32_t v)
{
	s->last[2] = s->last[1];
	s->last[1] = s->last[0];
	describe(s, v, &s->last[0]);
}

static void push_word(S *s, uint32_t v)
{
	struct mdz2_insn *l = &s->last[0];

	l->v = v;
	l->key = 0;
	l->mask = 0xffffffff;
	l->dest = 99;
}

/* ------------------------------------------------------------------ targets */

static int group(uint32_t k)
{
	return k == K_JUMP || k == K_BRANCH ? 0 : k == K_CALL ? 1 : k == K_L32R ? 2 : -1;
}

static void seen(S *s, uint32_t k, uint32_t t)
{
	int g = group(k);
	uint32_t i;

	if (g < 0) {
		return;
	}
	for (i = 0; i < s->nrecent[g] && s->recent[g][i] != t; i++) {
	}
	if (i == s->nrecent[g]) {
		if (i == MDZ2_RECENT) {
			i--;
		} else {
			s->nrecent[g]++;
		}
	}
	memmove(&s->recent[g][1], &s->recent[g][0], i * 4);
	s->recent[g][0] = t;
}

/* One of the last targets of its kind? */
static int recent(S *s, uint32_t k, int miss, uint32_t want, uint32_t *t)
{
	uint32_t g = (uint32_t)group(k), i = 0, node = 1, b;

	while (i < s->nrecent[g] && s->recent[g][i] != (uint32_t)ENC(want)) {
		i++;
	}
	if (!bit(s, 0, C_HIT + (k - K_CALL) * 2 + (unsigned int)miss, i < s->nrecent[g])) {
		return 0;
	}
	for (b = 8; b; b >>= 1) {
		node = node * 2 + bit(s, 0, C_INDEX + (k - K_CALL) * 16 + node, (i & b) != 0);
	}
	*t = s->recent[g][node - 16];
	return 1;
}

/* ------------------------------------------------------------------ copied units */

static uint32_t word(S *s, uint32_t y)
{
	uint32_t h[4], v = 0, k, last = s->last[0].key ? 0 : s->last[0].v;

	for (k = 32; k;) {
		k -= 8;
		h[0] = hash(k, 0x900);
		h[1] = hash(hash(v, k), 0xa00);
		h[2] = hash(v & 255, k + 0xb00);
		h[3] = hash(hash(v, last >> k & 255), k + 0xc00);
		v = v << 8 | value(s, h, 4, 8, ENC(y) >> k & 255, s->wb[0]);
	}
	return v;
}

static uint32_t changed(S *s, const struct mdz2_unit *u, uint32_t x, uint32_t w, int fixed, uint32_t yes)
{
	static const uint8_t near_limit[5] = {4, 6, 8, 10, 13};
	struct mdz2_slot *t[7];
	struct mdz2_insn d = {0};
	struct mix m = {0};
	uint32_t h[7], cls = u->k > K_LO ? 7U : (uint32_t)u->k, near = 0, n = 3,
		       left = (s->end - u->o - u->w) / 4, i, key;

	while (near < 5 && s->pos - s->changed >= 1U << near_limit[near]) {
		near++;
	}
	h[0] = (s->history & 15) * 8 + cls;
	h[1] = ((cls * 2 + (uint32_t)fixed) * 4 + (s->history & 3)) * 4 + (near < 3 ? near : 3) + 0x1000;
	h[2] = (s->history & 255) * 8 + near + 0x2000;
	if (u->k != K_BYTE) {
		describe(s, x, &d);
		key = u->k == K_INS ? d.key : 1000U + u->k;
		h[3] = hash(key, near + 0x3000);
		h[4] = hash(hash(key, d.imm), 0x4000);
		h[5] = near * 4 + (left < 3 ? left : 3) + 0x5000;
		h[6] = hash(hash(u->t, cls), 0x6000);
		n = 7;
	}
	for (i = 0; i < n; i++) {
		t[i] = slot(s->flag, MDZ2_NFLAG, hash(h[i], w == 2));
		add_slot(&m, t[i], s->wf[cls][i]);
	}
	yes = mixed(s, &m, yes);
	for (i = 0; i < n; i++) {
		learn_bit(t[i], yes);
	}
	s->history = s->history * 2 + yes;
	return yes;
}

/* Contents of a word of literals at an old address: where is it in the new image? The linker shares and moves
 * them. */
static uint32_t literal(S *s, uint32_t from, uint32_t t)
{
	int i = by_address(s, 0, from), k = by_address(s, 1, t);
	uint32_t want, off, d;

	if (i < 0 || k < 0) {
		return 0;
	}
	want = move(s, old_bytes(s, &s->vb, from - s->seg[0][i].va + s->seg[0][i].off, 4));
	off = t - s->seg[1][k].va + s->seg[1][k].off;
	if ((off + 4 <= s->pos && new_word(s, &s->vn, off) == want) || s->scans == SCANS) {
		return 0;
	}
	s->scans++;
	for (d = 4; d < POOL; d += 4) {
		if (off >= d && off - d + 4 <= s->pos && new_word(s, &s->vn, off - d) == want) {
			return t - d;
		}
		if (off + d + 4 <= s->pos && new_word(s, &s->vm, off + d) == want) {
			return t + d;
		}
	}
	return 0;
}

/* Bytes of the new image in place of a unit of the old one that has w bytes there; x: the same with the other
 * form. */
static void copy_unit(S *s, const struct mdz2_unit *u, uint32_t x, uint32_t w)
{
	uint32_t here = address(s, 1, s->pos), t = u->t, y = 0, k2 = K_INS, t2 = 0, i;
	int fixed = 0, target = u->k == K_CALL || u->k == K_L32R || u->k == K_POINTER || u->k == K_LO;
	uint32_t f = (t * 0x9E3779B1U >> 16) % MDZ2_FIX;

	if (u->k != K_INS && u->k < K_BYTE) {
		t = move(s, t);
		if (target && s->fix[f].from == u->t && u->t) {
			fixed = 1;
			t += (uint32_t)s->fix[f].delta;
		} else if (u->k == K_L32R && (i = literal(s, u->t, t)) != 0) {
			t = i;
		}
		if (u->k <= K_BRANCH) {
			x = aim(s, x, w, u->k, here, t);
		} else if (u->k == K_POINTER) {
			x = t;
#if MDZ2_RISCV
		} else if (u->k == K_HI) {
			x = set_high(x, here, t);
		} else if (u->k == K_LO) {
			x = set_low(x, t - s->hi[x >> 15 & 31]);
#endif
		}
	}
#ifdef MDZ2_ENCODER
	y = want_new(s, s->pos, w);
#endif
	i = changed(s, u, x, w, fixed, y != x);
	if (!i) {
		y = x;
	} else if (u->k == K_BYTE) {
		uint32_t v = 0, h[3];

		for (k2 = 0; k2 < w; k2++) {
			h[0] = 0xd00;
			h[1] = 0xe00 + (x >> 8 * k2 & 255);
			h[2] = 0xf00 + (k2 ? v >> (8 * k2 - 8) & 255 : get(s, &s->vn, 1, s->pos - 1));
			v |= value(s, h, 3, 8, ENC(y) >> 8 * k2 & 255, s->wb[1]) << 8 * k2;
		}
		y = v;
		s->changed = s->pos;
	} else if (u->k == K_POINTER) {
		s->changed = s->pos;
		if (bit(s, 0, C_PNEAR, y - t + 2047 < 4095)) {
			y = t + (uint32_t)snum(s, 0, C_PDELTA, (int32_t)(ENC(y) - t));
		} else {
			y = word(s, y);
		}
	} else if (u->k == K_WORD) {
		s->changed = s->pos;
		y = word(s, y);
	} else {
		unsigned int unit = u->k == K_CALL || u->k == K_L32R ? (s->arch == RISCV ? 1 : 2) : 0;
		int32_t d;

		s->changed = s->pos;
		k2 = kind(s, y, w, here, &t2);
		d = (int32_t)((t2 >> unit) - (t >> unit));
		if (u->k == K_INS || u->k > K_BRANCH ||
		    !bit(s, 0, C_SAME + u->k, k2 == u->k && d < 1 << 22 && d > -(1 << 22))) {
			y = insn(s, y, x, 1, ALL, 0, u->o);
		} else {
			uint32_t v = insn(s, y, x, 1, FORM, 0, u->o);

			if (recent(s, u->k, 1, t2, &t2)) {
			} else if (unit == 0 || bit(s, 0, C_TNEAR + u->k, d < 512 && d > -512)) {
				d = snum(s, 0, C_TDELTA + (unit ? u->k - K_CALL + 1 : 0) * SNUM, d);
				t2 = ((t >> unit) + (uint32_t)d) << unit;
			} else if (u->k == K_CALL) {
				d = snum(s, 0, C_CALL, (int32_t)((here >> unit) - (t2 >> unit)));
				t2 = ((here >> unit) - (uint32_t)d) << unit;
			} else {
				t2 = ((here >> 2) - num(s, 0, C_L32R, ((here >> 2) - (t2 >> 2)) & 0xffff))
				     << 2;
			}
			y = aim(s, v, w, u->k, here, t2);
		}
		if (length(s, y) != w) {
			fail(s, MDZ_E_CORRUPT);
		}
	}
	if (u->k <= K_LAST_INSN) {
		k2 = kind(s, y, w, here, &t2);
		seen(s, k2, t2);
	}
	if (y != x && target) {
#if MDZ2_RISCV
		uint32_t reg, low;

		if (u->k == K_LO && adds_low(y, w, &reg, &low)) {
			k2 = K_LO;
			t2 = s->hi[reg] + low;
		}
#endif
		if (u->k == K_POINTER) {
			k2 = K_POINTER;
			t2 = y;
		}
		if (k2 == u->k) {
			s->fix[f].from = u->t;
			s->fix[f].delta = (int32_t)(t2 - move(s, u->t));
		}
	}
	put_all(s, y, w);
	if (u->k <= K_LAST_INSN) {
		if (w == u->w) {
			renamed(s, u->v, y);
		}
		push(s, y);
#if MDZ2_RISCV
		track(s, y, w, here);
#endif
	} else {
		push_word(s, w == 4 ? y : 0);
	}
}

/* ------------------------------------------------------------------ blocks */

#if MDZ2_XTENSA
/* Zeros before an instruction or a literal that is not to cross, or has to start at, a multiple of 4. */
static uint32_t padding(uint32_t off, int aligned, uint32_t w)
{
	return aligned || (off & 3) + w > 4 ? (0U - off) & 3 : 0;
}
#endif

/* One block of old code and data. control 1: only where it goes to, from new offset n on. control 2: its
 * contents. Returns the new offset behind it. */
static uint32_t block(S *s, uint32_t off, uint32_t len, uint32_t n, int control)
{
	struct mdz2_walk *w = &s->w;
	uint32_t end = off + len;
#if MDZ2_XTENSA
	int jumped = 0;
#endif

	seek(s, w, off);
	s->end = end;
	while (w->o < end && !s->err) {
		struct mdz2_unit u;
		uint32_t x, width;

		next(s, w, &s->va, &u);
#if MDZ2_XTENSA
		if (jumped && s->arch == XTENSA && (u.k == K_PAD || w->code)) {
			uint32_t was = u.k == K_PAD ? u.w : 0, o = u.o, guess, c, now;

			if (was && w->o < end) {
				next(s, w, &s->va, &u);
			}
			c = u.k == K_POINTER || u.k == K_WORD || is_entry(s, &s->va, u.o);
			guess = padding(o, (int)c, u.w) == was ? padding(n, (int)c, u.w) : was;
			c = C_PAD + ((n - o) & 3 ? 8 : 0) + (guess != was ? 4 : 0) + c * 2 + (was != 0);
#ifdef MDZ2_ENCODER
			now = want_pad(s, n);
#else
			now = 0;
#endif
			if (!bit(s, control, c, now != guess)) {
				now = guess;
			} else {
				now = bit(s, control, C_PADN, now >> 1) * 2;
#ifdef MDZ2_ENCODER
				now += bit(s, control, C_PADN + 1 + now / 2, want_pad(s, n) & 1);
#else
				now += bit(s, control, C_PADN + 1 + now / 2, 0);
#endif
			}
			n += now;
			if (control == 2) {
				put_all(s, 0, now);
			}
			if (now != was && s->mapped && o + was < end) {
				add_run(s, o + was, o + was + 1, n);
			}
			if (u.k == K_PAD) { /* the block ends with it */
				break;
			}
		}
#endif
#if MDZ2_XTENSA
		jumped = w->after == 1 && u.k <= K_LAST_INSN;
#endif
		if (u.o + u.w > end) {
			u.w = (uint8_t)(end - u.o);
			u.v &= (1U << 8 * u.w) - 1;
			u.k = K_BYTE;
			w->o = end;
		}
		if (u.k == K_PAD) {
			u.k = K_BYTE;
		}
		x = u.v;
		width = u.w;
#if MDZ2_XTENSA
		if (s->arch == XTENSA && u.k <= K_BRANCH) {
			uint32_t y, v = other_form(x, width, 0, 4, &y); /* copy_unit() aims it */

			if (v && bit(s, control, C_FLIP + (((n - u.o) & 3) * 2 + (width == 3)) * 4 + (n & 3),
#ifdef MDZ2_ENCODER
				     want_flip(s, n)
#else
				     0
#endif
					     )) {
				x = y;
				width = v;
			}
		}
#endif
		if (control == 2) {
			copy_unit(s, &u, x, width);
		}
		n += width;
		if (width != u.w && s->mapped && u.o + u.w < end) {
			add_run(s, u.o + u.w, u.o + u.w + 1, n);
		}
	}
	return n;
}

/* New bytes up to offset end: instructions, words of literals, bytes. */
static void insert(S *s, uint32_t end)
{
	struct mdz2_walk *r = &s->ref;
	uint32_t was = 0;

	*r = s->w;
	while (s->pos < end && !s->err) {
		uint32_t pos = s->pos, h[5], y, w, i, what;
		struct mdz2_unit u = {0};

		if (!is_code(segment(s, 1, pos)) || !s->arch) {
			uint32_t b[5] = {0};

			for (i = 1; i < 5 && i <= pos; i++) {
				b[i] = get(s, &s->vn, 1, pos - i);
			}
			h[0] = 0x1000;
			h[1] = 0x1100 + b[1];
			h[2] = hash(b[1] << 8 | b[2], 0x1200);
			h[3] = hash(b[1] << 16 | b[2] << 8 | b[3], 0x1300);
			h[4] = 0x1400 + b[4] * 4 + (pos & 3);
#ifdef MDZ2_ENCODER
			y = want_new(s, pos, 1);
#else
			y = 0;
#endif
			put(s, value(s, h, 5, 8, y, s->wb[2]));
			push_word(s, 0);
			continue;
		}
#ifdef MDZ2_ENCODER
		what = want_kind(s, end); /* 0 instruction, 1 word, 2 byte */
		w = what == 0 ? length(s, want_new(s, pos, 1)) : what == 1 ? 4 : 1;
		y = want_new(s, pos, w);
#else
		what = y = 0;
#endif
		i = C_LIT + was * 4 + ((pos & 3) == 0) * 2 +
		    (s->last[0].v == 0xf01d || s->last[0].v == 0x8082);
		if (bit(s, 0, i, what != 0)) {
			was = 1;
			if (bit(s, 0, C_BYTE + (pos & 3), what == 2)) {
				h[0] = 0x1500;
				h[1] = 0x1600 + get(s, &s->vn, 1, pos - 1);
				put(s, value(s, h, 2, 8, y, s->wb[3]));
				push_word(s, 0);
			} else {
				y = word(s, y);
				put_all(s, y, 4);
				push_word(s, y);
			}
			continue;
		}
		was = 0;
		if (r->o < s->end) { /* similar to the old code that is not copied here? */
			s->tmp = *r;
			next(s, &s->tmp, &s->va, &u);
			if (u.k > K_LAST_INSN) {
				u.v = 0;
			}
		}
		{
			uint32_t v = insn(s, y, u.v, 0, FORM, 0, r->o), here = address(s, 1, pos), t, k;

			w = length(s, v);
			k = kind(s, v, w, here, &t);
#ifdef MDZ2_ENCODER
			kind(s, y, w, here, &t);
#endif
			if (group(k) >= 0 && recent(s, k, 0, t, &t)) {
				y = aim(s, v, w, k, here, t);
			} else {
				y = insn(s, y, u.v, 0, IMMEDIATES, v, r->o);
			}
			if (w > end - pos) {
				fail(s, MDZ_E_CORRUPT);
				return;
			}
			k = kind(s, y, w, here, &t);
			seen(s, k, t);
		}
		put_all(s, y, w);
		push(s, y);
#if MDZ2_RISCV
		track(s, y, w, address(s, 1, pos));
#endif
		s->tmp = *r;
		for (i = 0; i < 8 && s->tmp.o < s->end; i++) {
			struct mdz2_insn d;

			next(s, &s->tmp, &s->va, &u);
			if (u.k > K_LAST_INSN) {
				continue;
			}
			describe(s, u.v, &d);
			if (d.key == s->last[0].key) {
				if (u.w == w) {
					renamed(s, u.v, y);
				}
				*r = s->tmp;
				break;
			}
		}
	}
}

/* Where a block goes: read it, and enter it into the map. */
static void head(S *s, int control, uint32_t *ins, uint32_t *off, uint32_t *len)
{
	uint32_t c, skip;

	*ins = num(s, control, C_INS, *ins);
	c = *ins == 0 ? 0 : *ins < 8 ? 1 : *ins < 64 ? 2 : 3;
	skip = *off - s->old_pos;
	if (bit(s, control, C_EQUAL + c, skip == *ins)) {
		skip = *ins;
	} else {
		skip = (uint32_t)snum(s, control, C_SKIP + c * SNUM, (int32_t)skip);
	}
	*off = s->old_pos + skip;
	*len = num(s, control, C_LEN + (skip + 4096 > 8192 ? NUM : 0), *len - 1) + 1;
	if (*off > s->in.old_len || *len > s->in.old_len - *off) {
		fail(s, MDZ_E_CORRUPT);
	}
}

static void read_map(S *s, uint32_t nblock)
{
	uint32_t n = 0, end = 0, k;
	for (k = 0; k < nblock && !s->err; k++) {
		uint32_t ins = 0, off = 0, len = 1, after;

#ifdef MDZ2_ENCODER
		want_block(s, k, n, &ins, &off, &len);
#endif
		head(s, 1, &ins, &off, &len);
		if (s->err || ins > s->in.new_len - n) {
			fail(s, MDZ_E_CORRUPT);
			return;
		}
		n += ins;
		after = map_offset(s, off + len);
		/* small pieces from elsewhere say nothing about the addresses there */
		s->mapped = off - end < 4096 || len >= 64;
		if (s->mapped) {
			add_run(s, off, off + len, n);
			if (off - end >= 4096 && !s->err) {
				add_run(s, off + len, off + len + 1, after);
			}
			end = off + len;
		}
		n = block(s, off, len, n, 1);
		if (n > s->in.new_len) {
			fail(s, MDZ_E_CORRUPT);
		}
		s->old_pos = off + len;
	}
}

static void fill(void *weights, uint32_t n, int32_t v)
{
	int32_t *w = weights;

	while (n--) {
		*w++ = v;
	}
}

static void init(S *s)
{
	uint32_t i;

	fill(s->wt, sizeof(s->wt) / 4, 14418); /* 0.22 */
	fill(s->wf, sizeof(s->wf) / 4, 24000); /* 0.37 */
	fill(s->wb, sizeof(s->wb) / 4, 14418);
	fill(s->wn, sizeof(s->wn) / 4, 9830); /* 0.15 */
	for (i = 0; i < MDZ2_NCTX; i++) {
		s->ctx[i] = 32768;
	}
	for (i = 0; i < 32; i++) {
		s->ren[i] = (uint8_t)i;
	}
	s->same_off = ~0U;
	s->changed = 0U - 99999U;
	s->va.at = s->vb.at = s->vn.at = s->vm.at = 1; /* no line starts there */
}

static void fresh(S *s) /* the control part starts */
{
	uint32_t i;

	for (i = 0; i < MDZ2_NCTL; i++) {
		s->ctl[i] = 32768;
	}
	memset(&s->w, 0, sizeof(s->w));
	s->old_pos = 0;
}

static void rebuild(S *s)
{
	uint32_t nblock = 0, i, from = 0, to;
	int32_t delta = 0;

	init(s);
	fresh(s);
	if (s->in.old_len >= LOADER_END && old_bytes(s, &s->va, LOADER, 4) == 0xace637d3) {
		read_segments(s, 0);
		s->ram = s->seg[0][1].va & 0xfff00000;
	} else {
		s->arch = NONE;
	}
#ifdef MDZ2_ENCODER
	want_counts(s, &nblock);
#endif
	nblock = num(s, 1, C_NBLOCK, nblock);
	s->nram = num(s, 1, C_NRAM, s->nram);
	if (nblock > MAX_BLOCKS || s->nram > MDZ2_RAM) {
		fail(s, MDZ_E_LIMIT);
		return;
	}
	for (i = 0; i < s->nram; i++) {
		from += num(s, 1, C_RADDR, s->rmap[i].from - from);
		delta += snum(s, 1, C_RDELTA, s->rmap[i].delta - delta);
		s->rmap[i].from = s->ram + from;
		s->rmap[i].delta = delta;
	}
	read_map(s, nblock);
	s->mapped = 0;
	to = s->nmap * RUN;
	s->nslot = (s->pool - to) / sizeof(struct mdz2_slot);
	memset(s->mem + to, 0, s->pool - to);

	/* again, with the contents */
	fresh(s);
	nblock = num(s, 2, C_NBLOCK, 0);
	i = num(s, 2, C_NRAM, 0);
	while (i--) {
		num(s, 2, C_RADDR, 0);
		snum(s, 2, C_RDELTA, 0);
	}
	while (!s->err) {
		uint32_t ins = 0, off = 0, len = 1;

		if (nblock == 0) {
			s->end = s->old_pos;
			insert(s, s->in.new_len);
			return;
		}
		nblock--;
		head(s, 2, &ins, &off, &len);
		if (s->err) {
			return;
		}
		s->end = off - s->old_pos <= 20000 ? off : s->old_pos;
		insert(s, s->pos + ins);
		block(s, off, len, s->pos, 2);
		s->old_pos = off + len;
	}
}

int mdz2_info(const struct mdz_io *io, uint32_t patch_len, struct mdz_info *in, uint32_t *pool, uint8_t *arch)
{
	uint8_t b[16];
	uint32_t n = patch_len < sizeof(b) ? patch_len : sizeof(b), i = 5, f, v[2];

	memset(in, 0, sizeof(*in));
	if (n < 8) {
		return MDZ_E_FORMAT;
	}
	if (io->read_patch(io->ctx, 0, b, n)) {
		return MDZ_E_IO;
	}
	if (b[0] != 'M' || b[1] != 'Z' || b[2] != 2 || b[3] > RISCV) {
		return MDZ_E_FORMAT;
	}
	*arch = b[3];
	*pool = b[4] * 256U;
	for (f = 0; f < 2; f++) {
		uint32_t shift = 0;

		v[f] = 0;
		do {
			if (i == n || shift > 21) {
				return MDZ_E_FORMAT;
			}
			v[f] |= (uint32_t)(b[i] & 127) << shift;
			shift += 7;
		} while (b[i++] & 128);
		if (v[f] > 0xffffff) {
			return MDZ_E_FORMAT;
		}
	}
	in->old_len = v[0];
	in->new_len = v[1];
	in->body = i;
	return MDZ_OK;
}

#ifndef MDZ2_ENCODER
int mdz2_apply(struct mdz2_state *s, const struct mdz_io *io, uint32_t patch_len, uint32_t old_len,
	       uint32_t max_new_len)
{
	int err;

	memset(s, 0, sizeof(*s));
	s->io = io;
	err = mdz2_info(io, patch_len, &s->in, &s->pool, &s->arch);
	if (err) {
		return err;
	}
	if (s->in.old_len != old_len) {
		return MDZ_E_CORRUPT;
	}
	if (s->in.new_len > max_new_len || s->pool > MDZ2_POOL || s->pool < 2048 ||
	    (s->arch == XTENSA && !MDZ2_XTENSA) || (s->arch == RISCV && !MDZ2_RISCV)) {
		return MDZ_E_LIMIT;
	}
	s->patch_len = patch_len;
	start(s, &s->rc);
	start(s, &s->again);
	rebuild(s);
	if (!s->err && s->pos != s->in.new_len) {
		fail(s, MDZ_E_CORRUPT);
	}
	return s->err;
}
#endif
#endif
