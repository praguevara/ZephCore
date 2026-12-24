/* SPDX-License-Identifier: MIT
 * The parts of the format 2 decoder that turn patch data into numbers, for every input: ./run.sh prove
 * The whole decoder is too much for CBMC; fuzz_mdz.c runs it on damaged patches. */
#include "mdz2.c"
#include <assert.h>

uint32_t nondet_u32(void);
int32_t nondet_i32(void);

static uint8_t file[24];
static uint32_t file_len;

static int rd(void *c, uint32_t off, void *b, uint32_t n)
{
	(void)c;
	assert(off <= file_len && n <= file_len - off);
	for (uint32_t i = 0; i < n; i++) {
		((uint8_t *)b)[i] = file[off + i];
	}
	return 0;
}

void header(void)
{
	const struct mdz_io io = {0, rd, 0, 0, 0, 0};
	struct mdz_info in;
	uint32_t pool;
	uint8_t arch;

	for (int i = 0; i < 24; i++) {
		file[i] = (uint8_t)nondet_u32();
	}
	file_len = nondet_u32();
	__CPROVER_assume(file_len <= 24);
	if (mdz2_info(&io, file_len, &in, &pool, &arch) == MDZ_OK) {
		assert(in.old_len <= 0xffffff && in.new_len <= 0xffffff && in.body <= file_len && arch <= RISCV);
	}
}

/* the mixer: probabilities stay between 0 and 1, whatever the inputs */
void numbers(void)
{
	int32_t x = nondet_i32();
	uint32_t p = nondet_u32(), range = nondet_u32(), bound;

	__CPROVER_assume(x >= -4095 && x <= 4095 && p >= 1 && p <= 65535 && range >= 1U << 24);
	uint32_t q = squash(x);
	assert(q >= 1 && q <= 65535);
	assert(stretch(p) >= -4096 && stretch(p) <= 4096);
	bound = (uint32_t)(((uint64_t)range * q) >> 16);
	assert(bound > 0 && bound < range); /* so the range never gets empty */
}

/* a context of any content gives a probability that add_slot() and code() can take, and stays one */
void contexts(void)
{
	struct mdz2_slot x = {{(uint8_t)nondet_u32(), (uint8_t)nondet_u32(), 0}};
	uint16_t c = 32768;
	uint32_t p = x.p[0] | (uint32_t)x.p[1] << 8;

	__CPROVER_assume((p & 0xfff0) >= 32 && p <= 65535);
	learn_bit(&x, nondet_u32() & 1);
	p = x.p[0] | (uint32_t)x.p[1] << 8;
	assert((p & 0xfff0) >= 32 && p <= 65535);
	c = (uint16_t)nondet_u32();
	__CPROVER_assume((c & 0xfff8) >= 8 && (c & 7) <= 4);
	adapt(&c, nondet_u32() & 1);
	assert((c & 0xfff8) >= 8 && (c & 7) <= 4);
}

void slots(void)
{
	static struct mdz2_slot t[MDZ2_POOL / 3];
	uint32_t n = nondet_u32();

	__CPROVER_assume(n >= 1 && n <= MDZ2_POOL / 3);
	struct mdz2_slot *x = slot(t, n, nondet_u32());
	assert(x >= t && x < t + n);
}

/* every instruction has at most 7 fields, inside its 32 bits, and every register fits ren[] */
void fields(void)
{
	static S s;
	struct field f;
	uint32_t v = nondet_u32(), i;

	s.arch = (uint8_t)(nondet_u32() & 1 ? XTENSA : RISCV);
	for (i = 0; i < 9 && field(&s, v, i, &f); i++) {
		assert(f.width >= 1 && f.width <= 8 && f.shift + f.width <= 32 && f.role <= IMM);
		assert(f.role != REG || f.width <= 5);
	}
	assert(i <= 7);
}

/* an instruction aimed at its own target is itself: what the encoder relies on */
void targets(void)
{
	static S s;
	uint32_t v = nondet_u32(), pc = nondet_u32(), w, t, k;

	s.arch = (uint8_t)(nondet_u32() & 1 ? XTENSA : RISCV);
	w = length(&s, v);
	v &= w == 4 ? 0xffffffff : (1U << 8 * w) - 1;
	k = kind(&s, v, w, pc, &t);
	assert(k <= K_BRANCH);
	assert(k == K_INS || aim(&s, v, w, k, pc, t) == v);
	if (s.arch == XTENSA) {
		uint32_t y = 0, n = other_form(v, w, pc, t, &y);

		assert(n == 0 || (n == 5 - w && length(&s, y) == n));
	}
}
