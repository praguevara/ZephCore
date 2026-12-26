/* SPDX-License-Identifier: MIT
 * mdz decoder. The context layout, the adaptation rules and the walk over the old image mirror mdz.py:
 * change them together, and bump the version byte. */
#include "mdz.h"
#if MDZ_V2
#include "mdz2.h"
#endif

#include <string.h>

#if MDZ_V1
#include "mdz_classes.h"

enum {
	NUM = 96,
	SNUM = 98,
	C_MCNT = 0,
	C_MADR = C_MCNT + NUM,
	C_MDEL = C_MADR + NUM,
	C_INS = C_MDEL + SNUM,
	C_LEN = C_INS + NUM,
	C_OFF = C_LEN + NUM,
	C_FLAG = C_OFF + SNUM,
	C_FDAT = C_FLAG + 13 * 4 * 2 * 4,
	C_BYT = C_FDAT + 4,
	C_VKEY = C_BYT + 1,
	C_VHIT = C_VKEY + 13 * 4,
	C_V4 = C_VHIT + 13,
	C_VRANK = C_V4 + 3,
	C_VAL = C_VRANK + NUM,
	C_TOK = C_VAL + SNUM,
	C_SRC = C_TOK + 16,
	C_MLEN = C_SRC + 2,
	C_MOLD = C_MLEN + 2 * NUM,
	C_MNEW = C_MOLD + 2 * SNUM,
	C_CTYP = C_MNEW + 2 * NUM,
	C_COLD = C_CTYP + 1,
	C_CREL = C_COLD + SNUM,
	C_END = C_CREL + SNUM,

	L_BVAL = 0,
	L_DAT = 256,
	L_LO = L_DAT + 2 * 256,
	L_HI = L_LO + MDZ_NK * 256,
	L_END = L_HI + MDZ_NK * 256,

	PMIN = 32,
	WARM = 1024, /* how far before a copy the walk looks for LDR (literal) */
	MTF = 32,
	PAST_END = 4, /* the encoder drops trailing zero bytes */
};

typedef char check_ctx[(C_END == MDZ_NCTX && L_END == MDZ_NLIT) ? 1 : -1];
typedef char check_page[((MDZ_PAGE & (MDZ_PAGE - 1)) == 0 && MDZ_PAGE >= 16) ? 1 : -1];

/* ------------------------------------------------------------------ input */

static void fail(struct mdz_state *s, int err)
{
	if (!s->err) {
		s->err = err;
	}
}

static uint8_t next_byte(struct mdz_state *s)
{
	if (s->in_i == s->in_n) {
		uint32_t n = s->patch_len - s->patch_pos;

		if (n > sizeof(s->inbuf)) {
			n = sizeof(s->inbuf);
		}
		if (n == 0) {
			/* in_n counts the virtual zeros once the patch is used up */
			if (s->in_n >= sizeof(s->inbuf) + PAST_END) {
				fail(s, MDZ_E_CORRUPT);
				return 0;
			}
			s->in_n = s->in_n < sizeof(s->inbuf) ? sizeof(s->inbuf) + 1 : s->in_n + 1;
			s->in_i = s->in_n;
			return 0;
		}
		if (s->io->read_patch(s->io->ctx, s->patch_pos, s->inbuf, n)) {
			fail(s, MDZ_E_IO);
			return 0;
		}
		s->patch_pos += n;
		s->in_n = n;
		s->in_i = 0;
	}
	return s->inbuf[s->in_i++];
}

static uint32_t decode(struct mdz_state *s, uint32_t p)
{
	uint32_t bound = (uint32_t)(((uint64_t)s->range * p) >> 16), bit;

	if (s->code < bound) {
		s->range = bound;
		bit = 1;
	} else {
		s->code -= bound;
		s->range -= bound;
		bit = 0;
	}
	while (s->range < (1U << 24)) {
		s->range <<= 8;
		s->code = s->code << 8 | next_byte(s);
	}
	return bit;
}

static uint32_t adapt(uint32_t p, uint32_t bit, unsigned int shift)
{
	if (bit) {
		p += (65535 - p) >> shift;
	} else {
		p -= p >> shift;
	}
	return p < PMIN ? PMIN : p > 65535 - PMIN ? 65535 - PMIN : p;
}

/* A context is a 13-bit probability and, in the low 3 bits, its age: young ones adapt faster. */
static uint32_t bit(struct mdz_state *s, unsigned int c)
{
	static const uint8_t rate[5] = {1, 2, 3, 3, 4};
	uint32_t v = s->ctx[c], age = v & 7, p = v & 0xfff8, b;

	if (p < PMIN) {
		p = PMIN;
	}
	b = decode(s, p);
	s->ctx[c] = (uint16_t)((adapt(p, b, rate[age]) & 0xfff8) | (age < 4 ? age + 1 : 4));
	return b;
}

static uint8_t tree(struct mdz_state *s, unsigned int c)
{
	uint32_t k = 1;

	while (k < 256) {
		uint16_t *p = &s->lit[c + k];
		uint32_t b = decode(s, *p);

		*p = (uint16_t)adapt(*p, b, 4);
		k = k * 2 + b;
	}
	return (uint8_t)k;
}

/* Exp-Golomb with adaptive prefix and two adaptive leading mantissa bits; result < 2^24 */
static uint32_t num(struct mdz_state *s, unsigned int c)
{
	uint32_t n = 0, v = 1, i;

	while (n < 23 && bit(s, c + n)) {
		n++;
	}
	if (n == 23 && bit(s, c + 23)) {
		fail(s, MDZ_E_CORRUPT);
		return 0;
	}
	for (i = 0; i < n; i++) {
		v = v * 2 + (i < 2 ? bit(s, c + 24 + 3 * n + v - 1) : decode(s, 32768));
	}
	return v - 1;
}

static int32_t snum(struct mdz_state *s, unsigned int c)
{
	uint32_t neg;
	int32_t v;

	if (!bit(s, c + 96)) {
		return 0;
	}
	neg = bit(s, c + 97);
	v = (int32_t)num(s, c) + 1;
	return neg ? -v : v;
}

/* ------------------------------------------------------------------ images */

static uint32_t get16(const uint8_t *p)
{
	return p[0] | (uint32_t)p[1] << 8;
}

static uint32_t get32(const uint8_t *p)
{
	return get16(p) | get16(p + 2) << 16;
}

static void put16(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

/* Every caller has checked off + len <= old_len. */
static void old_read(struct mdz_state *s, uint32_t off, uint8_t *dst, uint32_t len)
{
	while (len--) {
		uint32_t line = off & ~(uint32_t)(sizeof(s->oldbuf) - 1);

		if (line != s->old_at) {
			uint32_t n = s->in.old_len - line;

			if (n > sizeof(s->oldbuf)) {
				n = sizeof(s->oldbuf);
			}
			if (s->io->read_old(s->io->ctx, line, s->oldbuf, n)) {
				fail(s, MDZ_E_IO);
				memset(s->oldbuf, 0, sizeof(s->oldbuf));
			}
			s->old_at = line;
		}
		*dst++ = s->oldbuf[off++ - line];
	}
}

static void flush(struct mdz_state *s, uint32_t n)
{
	if (n && !s->err && s->io->write_new(s->io->ctx, s->pos - n, s->page, n)) {
		fail(s, MDZ_E_IO);
	}
	if (s->io->yield) {
		s->io->yield(s->io->ctx);
	}
}

/* Every caller has checked pos < new_len. */
static void put(struct mdz_state *s, uint8_t b)
{
	s->page[s->pos & (MDZ_PAGE - 1)] = b;
	s->prev = b;
	s->pos++;
	if ((s->pos & (MDZ_PAGE - 1)) == 0) {
		flush(s, MDZ_PAGE);
	}
}

static uint8_t new_at(struct mdz_state *s, uint32_t off)
{
	uint8_t b = 0;

	if (off >= (s->pos & ~(uint32_t)(MDZ_PAGE - 1))) {
		return s->page[off & (MDZ_PAGE - 1)];
	}
	if (s->io->read_new(s->io->ctx, off, &b, 1)) {
		fail(s, MDZ_E_IO);
	}
	return b;
}

/* ------------------------------------------------------------------ Thumb-2 */

static int is32(uint32_t h)
{
	return h >> 11 >= 29;
}

/* BL, B.W (T4) */
static int is_branch(uint32_t h1, uint32_t h2)
{
	return h1 >> 11 == 30 && (h2 & 0x9000) == 0x9000;
}

static int32_t branch_offset(uint32_t h1, uint32_t h2)
{
	uint32_t sg = h1 >> 10 & 1, i1 = (h2 >> 13 & 1) ^ sg ^ 1, i2 = (h2 >> 11 & 1) ^ sg ^ 1;
	int32_t v = (int32_t)(i1 << 23 | i2 << 22 | (h1 & 0x3ff) << 12 | (h2 & 0x7ff) << 1);

	return sg ? v - (1 << 24) : v;
}

static void put_branch(uint8_t *p, uint32_t type, uint32_t v)
{
	uint32_t sg = v >> 24 & 1, i1 = v >> 23 & 1, i2 = v >> 22 & 1;

	put16(p, 0xf000 | sg << 10 | (v >> 12 & 0x3ff));
	put16(p + 2, (type & 0xd000) | (i1 ^ sg ^ 1) << 13 | (i2 ^ sg ^ 1) << 11 | (v >> 1 & 0x7ff));
}

static uint32_t insn_class(uint32_t h, uint32_t h2)
{
	uint32_t t = h >> 12;

	if (t >= 6 && t <= 8) {
		return 1; /* load/store, imm5 */
	}
	if (t == 9) {
		return 2; /* SP-relative */
	}
	if (h >> 11 == 9) {
		return 3; /* LDR (literal) */
	}
	if (h >> 13 == 1) {
		return 4; /* imm8 */
	}
	if (h >> 11 == 3) {
		return 5; /* add/sub register, imm3 */
	}
	if (t == 13 || h >> 11 == 28) {
		return 6; /* short branches */
	}
	if (is32(h)) {
		if (h >> 10 == 0x3e) {
			return 7; /* load/store, wide */
		}
		return h >> 11 == 30 ? (h2 >> 15 ? 9 : 8) : 10;
	}
	return 11;
}

/* Hash of the field that a struct or layout change alters; two uses of one field share a slot. */
static uint32_t insn_key(uint32_t c, uint32_t h, uint32_t h2)
{
	uint32_t v;

	switch (c) {
	case 12:
		v = 0;
		break;
	case 1:
	case 5:
		v = h & 0xffc0;
		break;
	case 2:
	case 3:
	case 4:
		v = h & 0xf8ff;
		break;
	case 6:
		v = h & 0xff00;
		break;
	case 7:
		v = (h & 0xf0) << 8 | (h2 & 0xfff);
		break;
	case 8:
		v = (h & 0x5f0) << 8 | (h2 & 0x70ff);
		break;
	case 9:
		v = h2 & 0xd000;
		break;
	default:
		v = h & 0xfff0;
		break;
	}
	return (v * 0x9E3779B1U + c * 0x7F4A7C15U) >> 23;
}

/* Where an address of the old image went. */
static uint32_t map_addr(const struct mdz_state *s, uint32_t v)
{
	const struct mdz_seg *t = s->map;
	uint32_t lo = 0, hi, x;

	if (v - s->in.ram < s->in.ram_len) {
		x = v - s->in.ram;
		t += s->nmap[0];
		hi = s->nmap[1];
	} else {
		x = v - s->in.base;
		if (x >> 31) {
			return v;
		}
		hi = s->nmap[0];
	}
	while (lo < hi) {
		uint32_t mid = (lo + hi) / 2;

		if (t[mid].from <= x) {
			lo = mid + 1;
		} else {
			hi = mid;
		}
	}
	return lo ? v + (uint32_t)t[lo - 1].delta : v;
}

static int is_pointer(const struct mdz_state *s, uint32_t v)
{
	uint32_t span = s->in.old_len > s->in.new_len ? s->in.old_len : s->in.new_len;

	return v - s->in.base < span || v - s->in.ram < s->in.ram_len;
}

/* ------------------------------------------------------------------ copy */

static uint32_t new_delta(struct mdz_state *s, uint32_t w)
{
	uint32_t v1 = 0, v2 = 0;

	if (w == 2 || bit(s, C_V4)) {
		v1 = (uint32_t)snum(s, C_VAL) & 0xffff;
	}
	if (w == 4 && (v1 == 0 || bit(s, C_V4 + 1))) {
		v2 = (uint32_t)snum(s, C_VAL) & 0xffff;
	}
	return v2 << 16 | v1;
}

/* One predicted instruction or pointer: read its "changed" flag, and the change. */
static void emit_insn(struct mdz_state *s, uint8_t *x, uint32_t w, int pointer)
{
	uint32_t h = get16(x), h2 = w == 4 ? get16(x + 2) : 0, c, d, near, k, kh, ch, i;

	c = pointer || (w == 4 && !is32(h)) ? 12 : insn_class(h, h2);
	d = s->pos - s->last;
	near = d < 32 ? 0 : d < 128 ? 1 : d < 1024 ? 2 : 3;
	k = insn_key(c, h, h2);
	kh = s->kh[k];
	ch = bit(s, C_FLAG + ((c * 4 + kh) * 2 + (s->hist & 1)) * 4 + near);
	s->hist = (uint8_t)(s->hist * 2 + ch);
	s->kh[k] = ch ? (kh > 1 ? 3 : 2) : (kh == 3 ? 2 : 1);
	if (ch) {
		uint32_t dv, r;

		s->last = s->pos;
		if (s->kd[k] && bit(s, C_VKEY + c * 4 + kh)) {
			dv = s->kd[k];
			for (r = 0; r < s->mtf_n && s->mtf[r] != dv; r++) {
			}
		} else if (bit(s, C_VHIT + c)) {
			r = num(s, C_VRANK);
			if (r >= s->mtf_n) {
				fail(s, MDZ_E_CORRUPT);
				return;
			}
			dv = s->mtf[r];
		} else {
			dv = new_delta(s, w);
			r = s->mtf_n;
		}
		if (r == s->mtf_n && s->mtf_n < MTF) {
			s->mtf_n++;
		}
		if (r == MTF) {
			r--;
		}
		for (; r; r--) {
			s->mtf[r] = s->mtf[r - 1];
		}
		s->mtf[0] = dv;
		s->kd[k] = dv;
		put16(x, h + dv);
		if (w == 4) {
			put16(x + 2, h2 + (dv >> 16));
		}
	}
	for (i = 0; i < w; i++) {
		put(s, x[i]);
	}
}

static void emit_bytes(struct mdz_state *s, uint8_t *x, uint32_t w)
{
	uint32_t ch = bit(s, C_FDAT + (s->hist & 3)), i;

	s->hist = (uint8_t)(s->hist * 2 + ch);
	for (i = 0; i < w; i++) {
		if (ch && (w == 1 || bit(s, C_BYT))) {
			x[i] = (uint8_t)(x[i] + tree(s, L_BVAL));
		}
		put(s, x[i]);
	}
}

static uint32_t marked(struct mdz_state *s, uint32_t off)
{
	return s->marks[off >> 7 & 15] >> (off >> 2 & 31) & 1;
}

static void mark(struct mdz_state *s, uint32_t off)
{
	s->marks[off >> 7 & 15] |= 1U << (off >> 2 & 31);
}

/* The marks reach 1 KB ahead and the bitmap covers 2 KB: drop the words the walk has passed. */
static void unmark(struct mdz_state *s, uint32_t from, uint32_t to)
{
	for (from >>= 2; from < to >> 2; from++) {
		s->marks[from >> 5 & 15] &= ~(1U << (from & 31));
	}
}

/* Text part of a copy: walk whole instructions from o up to lim. */
static uint32_t copy_text(struct mdz_state *s, uint32_t o, uint32_t lim)
{
	uint32_t i = s->in.text_start, w;

	if (o - i > WARM) {
		i = o - WARM;
	}
	memset(s->marks, 0, sizeof(s->marks));
	for (; i + 2 <= lim && !s->err; unmark(s, i, i + w), i += w) {
		uint8_t x[4];
		uint32_t h, h2;

		w = 4;
		if ((i & 3) == 0 && marked(s, i)) {
			if (i + 4 <= o) {
				continue;
			}
			if (i >= o && i + 4 <= lim) {
				uint32_t v;
				int ptr;

				old_read(s, i, x, 4);
				v = get32(x);
				ptr = is_pointer(s, v);
				if (ptr) {
					v = map_addr(s, v);
					put16(x, v);
					put16(x + 2, v >> 16);
				}
				emit_insn(s, x, 4, ptr);
				continue;
			}
		}
		w = 2;
		old_read(s, i, x, 2);
		h = get16(x);
		if (h >> 11 == 9) {
			mark(s, ((i + 4) & ~3U) + (h & 255) * 4);
		} else if (is32(h) && i + 4 <= s->in.old_text_end) {
			old_read(s, i + 2, x + 2, 2);
			h2 = get16(x + 2);
			if (h == 0xf8df && (h2 & 0xfff) <= 1020 && (h2 & 3) == 0) {
				mark(s, ((i + 4) & ~3U) + (h2 & 0xfff));
			}
			if (i < o) {
				w = i + 4 <= o ? 4 : o - i;
			} else if (i + 4 <= lim) {
				w = 4;
				if (is_branch(h, h2)) {
					uint32_t t = s->in.base + i + 4 + (uint32_t)branch_offset(h, h2);

					put_branch(x, h2, map_addr(s, t) - (s->in.base + s->pos + 4));
				}
			}
		}
		if (i >= o) {
			emit_insn(s, x, w, 0);
		}
	}
	return i;
}

static void copy(struct mdz_state *s, uint32_t o, uint32_t len)
{
	uint32_t end = o + len;

	while (o < end && !s->err) {
		uint8_t x[4];
		uint32_t w = 1;

		if (o < s->in.text_start || o >= s->in.old_text_end) {
			w = 4 - (o & 3);
			w = w < end - o ? w : end - o;
			old_read(s, o, x, w);
			if (w == 4 && is_pointer(s, get32(x))) {
				uint32_t v = map_addr(s, get32(x));

				put16(x, v);
				put16(x + 2, v >> 16);
				emit_insn(s, x, 4, 1);
				o += 4;
				continue;
			}
		} else {
			uint32_t lim = end < s->in.old_text_end ? end : s->in.old_text_end;

			if ((o & 1) == 0 && o + 2 <= lim) {
				o = copy_text(s, o, lim);
				continue;
			}
			old_read(s, o, x, 1);
		}
		emit_bytes(s, x, w);
		o += w;
	}
}

/* ------------------------------------------------------------------ insert */

static int looks_like_bl(struct mdz_state *s, uint32_t i, uint32_t *target)
{
	uint8_t x[4];

	old_read(s, i, x, 4);
	if (x[1] >> 3 != 30 || (x[3] >> 4 & 13) != 13) {
		return 0;
	}
	*target = s->in.base + i + 4 + (uint32_t)branch_offset(get16(x), get16(x + 2));
	return 1;
}

/* Target of the k-th BL at or after ref in the old image (k >= 0), or of the -k-th before it. */
static uint32_t nth_call(struct mdz_state *s, uint32_t ref, int32_t k)
{
	uint32_t i = (ref + 1) & ~1U, t0 = s->in.text_start, t1 = s->in.old_text_end, t = 0, n = 0;

	if (i < t0) {
		i = t0;
	}
	if (i > t1) {
		i = t1;
	}
	for (;;) {
		if (++n % 4096 == 0 && s->io->yield) {
			s->io->yield(s->io->ctx);
		}
		if (k < 0) {
			if (i < t0 + 2) {
				break;
			}
			i -= 2;
			if (i + 4 <= t1 && looks_like_bl(s, i, &t) && ++k == 0) {
				return map_addr(s, t);
			}
		} else {
			if (i + 4 > t1) {
				break;
			}
			if (looks_like_bl(s, i, &t) && k-- == 0) {
				return map_addr(s, t);
			}
			i += 2;
		}
	}
	fail(s, MDZ_E_CORRUPT);
	return 0;
}

static void match(struct mdz_state *s, uint32_t *ref, uint32_t end, uint32_t bytes)
{
	uint32_t u = bytes ? 1 : 2, from_old = bit(s, C_SRC + bytes), src, len;

	if (from_old) {
		src = (*ref & ~(u - 1)) + (uint32_t)snum(s, C_MOLD + bytes * SNUM) * u;
	} else {
		src = s->pos - (num(s, C_MNEW + bytes * NUM) + 1) * u;
	}
	len = (num(s, C_MLEN + bytes * NUM) + (bytes ? 3 : 2)) * u;
	if (len > end - s->pos || src > (from_old ? s->in.old_len : s->pos - 1) ||
	    (from_old && len > s->in.old_len - src)) {
		fail(s, MDZ_E_CORRUPT);
		return;
	}
	*ref = from_old ? src + len : *ref + len;
	while (len-- && !s->err) {
		uint8_t b;

		if (from_old) {
			old_read(s, src++, &b, 1);
		} else {
			b = new_at(s, src++);
		}
		put(s, b);
	}
}

/* New bytes, up to offset end: literals, exact matches in either image, and calls. */
static void insert(struct mdz_state *s, uint32_t ref, uint32_t end)
{
	uint32_t prev = 0, code_end = end < s->in.new_text_end ? end : s->in.new_text_end;

	while (s->pos < end && !s->err) {
		uint32_t bytes = s->pos < s->in.text_start || s->pos + 2 > code_end || (s->pos & 1);
		uint32_t c = C_TOK + (prev * 2 + bytes) * 2;

		if (bit(s, c)) {
			match(s, &ref, end, bytes);
			prev = 1;
		} else if (bytes) {
			put(s, tree(s, L_DAT + (s->pos && s->prev >> 6 == 1 ? 256 : 0)));
			ref++;
			prev = 0;
		} else if (bit(s, c + 1)) {
			uint8_t x[4];
			uint32_t v, i;

			if (s->pos + 4 > code_end) {
				fail(s, MDZ_E_CORRUPT);
				return;
			}
			if (bit(s, C_CTYP)) {
				v = nth_call(s, ref, snum(s, C_COLD)) - (s->in.base + s->pos + 4);
			} else {
				v = (uint32_t)snum(s, C_CREL) * 2 - 4;
			}
			put_branch(x, 0xd000, v);
			for (i = 0; i < 4; i++) {
				put(s, x[i]);
			}
			ref += 4;
			prev = 2;
		} else {
			uint8_t hi = tree(s, L_HI + (mdz_classes[s->prev] >> 4) * 256U);
			uint8_t lo = tree(s, L_LO + (mdz_classes[hi] & 15) * 256U);

			put(s, lo);
			put(s, hi);
			ref += 2;
			prev = 0;
		}
	}
}

/* ------------------------------------------------------------------ setup */

static void prime_tree(uint16_t *p, uint32_t v)
{
	uint32_t k = 1;
	int i;

	for (i = 7; i >= 0; i--) {
		uint32_t b = v >> i & 1;

		p[k] = (uint16_t)adapt(p[k], b, 5);
		k = k * 2 + b;
	}
}

/* Teach the literal model from the code that is already on the device. */
static void prime(struct mdz_state *s)
{
	uint32_t i, prev = 0;
	uint8_t x[2];

	for (i = s->in.text_start; i + 2 <= s->in.old_text_end && !s->err; i += 2) {
		old_read(s, i, x, 2);
		prime_tree(&s->lit[L_HI + (mdz_classes[prev] >> 4) * 256U], x[1]);
		prime_tree(&s->lit[L_LO + (mdz_classes[x[1]] & 15) * 256U], x[0]);
		prev = x[1];
		if ((i & 0xfff) == 0 && s->io->yield) {
			s->io->yield(s->io->ctx);
		}
	}
}

static void read_map(struct mdz_state *s)
{
	uint32_t r, total = 0;

	for (r = 0; r < 2; r++) {
		uint32_t n = num(s, C_MCNT), i, from = 0;
		int32_t delta = 0;

		if (n > MDZ_MAX_MAP - total) {
			fail(s, MDZ_E_LIMIT);
			return;
		}
		s->nmap[r] = (uint16_t)n;
		for (i = 0; i < n && !s->err; i++) {
			from += num(s, C_MADR) * 2;
			delta += snum(s, C_MDEL);
			if (from > 0x7fffffffU || delta > 0x3fffffff || delta < -0x3fffffff) {
				fail(s, MDZ_E_CORRUPT);
				return;
			}
			s->map[total + i].from = from;
			s->map[total + i].delta = delta;
		}
		total += n;
	}
}

static int info1(const struct mdz_io *io, uint32_t patch_len, struct mdz_info *in)
{
	uint8_t b[48];
	uint32_t n = patch_len < sizeof(b) ? patch_len : sizeof(b), i = 3, f, v[8];

	if (n < 11) {
		return MDZ_E_FORMAT;
	}
	if (io->read_patch(io->ctx, 0, b, n)) {
		return MDZ_E_IO;
	}
	if (b[0] != 'M' || b[1] != 'Z' || b[2] != 1) {
		return MDZ_E_FORMAT;
	}
	for (f = 0; f < 8; f++) {
		uint32_t shift = 0;

		v[f] = 0;
		do {
			if (i == n || shift > 21) {
				return MDZ_E_FORMAT;
			}
			v[f] |= (uint32_t)(b[i] & 127) << shift;
			shift += 7;
		} while (b[i++] & 128);
	}
	in->old_len = v[0];
	in->new_len = v[1];
	in->text_start = v[2];
	in->old_text_end = v[3] * 2;
	in->new_text_end = v[4] * 2;
	in->base = v[5] << 8;
	in->ram = v[6] << 20;
	in->ram_len = v[7] << 10;
	in->body = i;
	if (in->old_len > 0x1000000U || in->new_len > 0x1000000U || (in->text_start & 3) ||
	    in->text_start > in->old_text_end || in->old_text_end > in->old_len ||
	    in->new_text_end > in->new_len || v[5] >> 24 || v[6] >> 12 || v[7] >> 20) {
		return MDZ_E_FORMAT;
	}
	return MDZ_OK;
}

static int apply1(struct mdz_state *s, const struct mdz_io *io, uint32_t patch_len, uint32_t old_len,
		  uint32_t max_new_len)
{
	uint32_t i, po = 0;

	memset(s, 0, sizeof(*s));
	s->io = io;
	s->err = info1(io, patch_len, &s->in);
	if (s->err) {
		return s->err;
	}
	if (s->in.old_len != old_len) {
		return MDZ_E_CORRUPT;
	}
	if (s->in.new_len > max_new_len) {
		return MDZ_E_LIMIT;
	}
	s->patch_len = patch_len;
	s->patch_pos = s->in.body;
	s->range = 0xffffffffU;
	s->old_at = 1; /* never a line address */
	s->last = 0U - 9999U;
	for (i = 0; i < MDZ_NCTX; i++) {
		s->ctx[i] = 32768;
	}
	for (i = 0; i < MDZ_NLIT; i++) {
		s->lit[i] = 32768;
	}
	for (i = 0; i < 4; i++) {
		s->code = s->code << 8 | next_byte(s);
	}
	prime(s);
	read_map(s);
	while (s->pos < s->in.new_len && !s->err) {
		uint32_t n = num(s, C_INS), len, o;

		if (n > s->in.new_len - s->pos) {
			fail(s, MDZ_E_CORRUPT);
			break;
		}
		insert(s, po, s->pos + n);
		if (s->pos == s->in.new_len || s->err) {
			break;
		}
		len = num(s, C_LEN) + 1;
		o = po + (uint32_t)snum(s, C_OFF);
		if (len > s->in.new_len - s->pos || o > s->in.old_len || len > s->in.old_len - o) {
			fail(s, MDZ_E_CORRUPT);
			break;
		}
		copy(s, o, len);
		po = o + len;
	}
	flush(s, s->pos & (MDZ_PAGE - 1));
	return s->err;
}
#endif

int mdz_info(const struct mdz_io *io, uint32_t patch_len, struct mdz_info *in)
{
	int err = MDZ_E_FORMAT;

#if MDZ_V1
	err = info1(io, patch_len, in);
#endif
#if MDZ_V2
	if (err == MDZ_E_FORMAT) {
		uint32_t pool;
		uint8_t arch;

		err = mdz2_info(io, patch_len, in, &pool, &arch);
	}
#endif
	return err;
}

int mdz_apply(struct mdz_state *s, const struct mdz_io *io, uint32_t patch_len, uint32_t old_len,
	      uint32_t max_new_len)
{
	int err = MDZ_E_FORMAT;

#if MDZ_V1
	err = apply1(s, io, patch_len, old_len, max_new_len);
#endif
#if MDZ_V2
	if (err == MDZ_E_FORMAT) {
		struct mdz_info in;

		err = mdz2_apply((struct mdz2_state *)(void *)s, io, patch_len, old_len, max_new_len);
		in = ((struct mdz2_state *)(void *)s)->in;
		s->in = in;
	}
#endif
	return err;
}
