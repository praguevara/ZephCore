/* SPDX-License-Identifier: MIT
 * mdz2enc <old.bin> <new.bin> <patch>: makes a patch of format 2, see lib/meshfw/mdz2.c. */

#define MDZ2_ENCODER
#define MDZ2_POOL 262144 /* while it searches; the patch is made for POOL_NODE */
#include "mdz2.c"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define POOL_NODE 12032 /* MDZ2_POOL of nodes */

struct blk {
	uint32_t o, n, ol, nl; /* old and new offset, lengths */
};

static struct {
	uint8_t *old, *new;
	uint32_t old_len, new_len;
	/* the script */
	struct blk *b;
	uint32_t nb;
	uint8_t *kind, *flip,
		*pad; /* by new offset: kind of the unit that starts here + 1, other form, zeros */
	uint32_t end;
	uint32_t nram, ram_from[MDZ2_RAM];
	int32_t ram_delta[MDZ2_RAM];
	/* output */
	int dry;
	uint8_t *log, *out;
	uint32_t nlog, log_cap, log_at, nout, out_cap;
	uint64_t low;
	uint32_t range, pending;
	int cache;
} E;

static void *need(void *p)
{
	if (!p) {
		fprintf(stderr, "mdz2enc: out of memory\n");
		exit(1);
	}
	return p;
}

/* ------------------------------------------------------------------ range coder, and the encoder's half of
 * mdz2.c */

static void out(uint32_t b)
{
	if (E.nout == E.out_cap) {
		E.out_cap = E.out_cap * 2 + 65536;
		E.out = need(realloc(E.out, E.out_cap));
	}
	E.out[E.nout++] = (uint8_t)b;
}

static void shift(void)
{
	if (E.low < 0xff000000 || E.low >> 32) {
		if (E.cache >= 0) {
			out((uint32_t)E.cache + (uint32_t)(E.low >> 32));
		}
		while (E.pending) {
			out(255 + (uint32_t)(E.low >> 32));
			E.pending--;
		}
		E.cache = (int)(E.low >> 24 & 255);
	} else {
		E.pending++;
	}
	E.low = (E.low & 0xffffff) << 8;
}

static void put_log(uint32_t bit_)
{
	if (E.nlog == E.log_cap) {
		E.log_cap = E.log_cap * 2 + 65536;
		E.log = need(realloc(E.log, E.log_cap));
	}
	E.log[E.nlog++] = (uint8_t)bit_;
}

static void encode(S *s, uint32_t p, uint32_t b)
{
	uint32_t bound = (uint32_t)(((uint64_t)E.range * p) >> 16);

	if (E.dry) {
		return;
	}
	if (E.log_at == ~0U) { /* the control part, for the second pass */
		put_log(b);
	}
	if (b) {
		E.range = bound;
	} else {
		E.low += bound;
		E.range -= bound;
	}
	while (E.range < 1U << 24) {
		E.range <<= 8;
		shift();
	}
	(void)s;
}

static void finish(void)
{
	int k, i;

	for (k = 24; k >= 0; k -= 8) { /* the value in the last interval with most zeros */
		uint64_t v = (E.low + (1U << k) - 1) >> k << k;

		if (v < E.low + E.range) {
			E.low = v;
			break;
		}
	}
	for (i = 0; i < 5; i++) {
		shift();
	}
	for (i = 0; i < 4 && E.nout && E.out[E.nout - 1] == 0; i++) {
		E.nout--;
	}
}

static uint32_t log_bit(S *s, uint32_t b)
{
	if (E.log_at == ~0U) {
		E.log_at = 0;
	}
	if (E.log_at == E.nlog) {
		fail(s, MDZ_E_CORRUPT);
		return b;
	}
	return E.log[E.log_at++];
}

static void want_counts(S *s, uint32_t *nblock)
{
	uint32_t i;

	*nblock = E.nb;
	s->nram = E.nram;
	for (i = 0; i < E.nram; i++) {
		s->rmap[i].from = E.ram_from[i] - s->ram;
		s->rmap[i].delta = E.ram_delta[i];
	}
}

static void want_block(S *s, uint32_t k, uint32_t n, uint32_t *ins, uint32_t *off, uint32_t *len)
{
	if (E.dry && k && n != E.b[k - 1].n + E.b[k - 1].nl) {
		E.b[k - 1].ol = 0; /* a node would read it in another way than units() did */
		fail(s, MDZ_E_CORRUPT);
	}
	*ins = E.b[k].n - n;
	*off = E.b[k].o;
	*len = E.b[k].ol;
	E.end = E.b[k].n + E.b[k].nl;
}

static uint32_t want_new(S *s, uint32_t off, uint32_t w)
{
	uint32_t v = 0, i;

	(void)s;
	for (i = 0; i < w && off + i < E.new_len; i++) {
		v |= (uint32_t)E.new[off + i] << 8 * i;
	}
	return v;
}

static uint32_t want_kind(S *s, uint32_t end)
{
	uint32_t k = E.kind[s->pos], w;

	if (k && k - 1 <= K_LAST_INSN) {
		w = length(s, E.new[s->pos]);
		return s->pos + w <= end ? 0 : 2;
	}
	return (k == K_POINTER + 1 || k == K_WORD + 1) && s->pos + 4 <= end ? 1 : 2;
}

static uint32_t want_flip(S *s, uint32_t n)
{
	(void)s;
	return n < E.end && E.flip[n];
}

static uint32_t want_pad(S *s, uint32_t n)
{
	(void)s;
	return n < E.end ? E.pad[n] : 0;
}

/* ------------------------------------------------------------------ images as lists of units */

struct side {
	S *s;
	struct mdz2_unit *u;
	uint32_t *token;
	uint32_t n;
};

static int rd_old(void *c, uint32_t off, void *b, uint32_t n)
{
	(void)c;
	memcpy(b, E.old + off, n);
	return 0;
}

static int rd_new(void *c, uint32_t off, void *b, uint32_t n)
{
	(void)c;
	memcpy(b, E.new + off, n);
	return 0;
}

static int wr_new(void *c, uint32_t off, const void *b, uint32_t n)
{
	(void)c;
	if (memcmp(b, E.new + off, n)) {
		fprintf(stderr, "mdz2enc: went wrong at %#x\n", off);
		exit(1);
	}
	return 0;
}

static const struct mdz_io io = {NULL, NULL, rd_old, rd_new, wr_new, NULL},
			   io_new = {NULL, NULL, rd_new, NULL, NULL, NULL};

static uint32_t find_arch(const uint8_t *b, uint32_t n)
{
	uint32_t i, entry = 0, ret = 0;

	if (n < LOADER_END || b[0x20] != 0xd3 || b[0x21] != 0x37 || b[0x22] != 0xe6 || b[0x23] != 0xac) {
		return NONE;
	}
	for (i = 0; i + 4 <= n; i += 2) {
		entry += !(i & 3) && b[i] == 0x36 && (b[i + 1] & 15) == 1 && b[i + 2] < 8;
		ret += b[i] == 0x82 && b[i + 1] == 0x80;
	}
	return entry > ret ? XTENSA : RISCV;
}

/* A state that knows both images. */
static S *setup(const struct mdz_io *with, uint32_t old_len, uint32_t arch)
{
	S *s = need(calloc(1, sizeof(*s)));

	s->io = with;
	s->in.old_len = old_len;
	s->in.new_len = E.new_len;
	s->pool = MDZ2_POOL;
	s->arch = (uint8_t)arch;
	init(s);
	if (arch) {
		read_segments(s, 0);
		s->ram = s->seg[0][1].va & 0xfff00000;
	}
	return s;
}

static uint32_t placed(const S *s, const struct mdz2_unit *u, uint32_t pc, uint32_t t)
{
	return u->k == K_POINTER                  ? t
	       : u->k == K_HI                     ? set_high(u->v, pc, t)
	       : u->k == K_LO                     ? set_low(u->v, t & 0xfff)
	       : u->k > K_INS && u->k <= K_BRANCH ? aim(s, u->v, u->w, u->k, pc, t)
						  : u->v;
}

static void units(struct side *x)
{
	S *s = x->s;
	struct mdz2_walk w = {0};
	uint32_t i;

	x->u = need(malloc(s->in.old_len * sizeof(*x->u)));
	x->token = need(malloc(s->in.old_len * 4));
	for (x->n = 0; w.o < s->in.old_len; x->n++) {
		next(s, &w, &s->va, &x->u[x->n]);
	}
	if (s->gp[0]) { /* known from the start the second time */
		memset(&w, 0, sizeof(w));
		for (i = 0; i < x->n; i++) {
			next(s, &w, &s->va, &x->u[i]);
		}
	}
	for (i = 0; i < x->n; i++) { /* the same for both forms and all targets */
		uint32_t v = placed(s, &x->u[i], 0, 4), wide = x->u[i].w;

		if (x->u[i].k == K_POINTER) {
			v = 1;
		} else if (s->arch == XTENSA && wide == 2 && x->u[i].k <= K_LAST_INSN &&
			   other_form(v, 2, 0, 4, &v)) {
			wide = 3;
		}
		x->token[i] = (v * 31 + wide * 7 + (x->u[i].k >= K_POINTER)) * 0x9E3779B1U;
	}
}

/* ------------------------------------------------------------------ alignment
 *
 * Cheapest way to write the new image as copies of old units and new units, in estimated bits: a search over
 * the new units that keeps the best few places in the old image. */

#define STATES  200
#define INSERTS 16

struct state {
	double cost;
	uint32_t i;        /* next old unit */
	uint32_t from, at; /* where the block that is open, or was open last, began: old and new unit */
	uint32_t end;      /* new unit behind it, ~0 while it is open */
	uint32_t old_end;
	int32_t back; /* what came before it */
};

struct step {
	uint32_t i, j, old_end, end; /* a block, or with end == ~0 a changed form at new unit j */
	int32_t back;
};

struct index {
	uint32_t *head, *pos, *hash, mask;
};

static double OPEN = 20; /* bits for a new block */
static const double MISS = 8, NIBBLE = 2.4,
		    FLIP = 5; /* a changed unit, each half byte of it; the other form */

static uint32_t gram(const struct side *x, uint32_t i, uint32_t n)
{
	uint32_t h = 0, k;

	if (x->u[i].k == K_BYTE && x->u[i].w == 1) {
		n *= 2;
	}
	for (k = 0; k < n && i < x->n; i++) {
		if (x->u[i].k != K_PAD) {
			h = ((h ^ x->token[i]) * 0x2F0B4C47U) + (h >> 15);
			k++;
		}
	}
	return h + n;
}

static void make_index(struct index *x, const struct side *a, uint32_t n)
{
	uint32_t i;

	x->mask = (1U << 19) - 1;
	x->head = need(calloc(x->mask + 2, 4));
	x->pos = need(malloc((a->n + 1) * 4));
	x->hash = need(malloc((a->n + 1) * 4));
	for (i = 0; i < a->n; i++) {
		x->hash[i] = gram(a, i, n);
		x->head[(x->hash[i] >> 7 & x->mask) + 1]++;
	}
	for (i = 0; i <= x->mask; i++) {
		x->head[i + 1] += x->head[i];
	}
	for (i = a->n; i-- > 0;) { /* filled from behind, so that positions ascend */
		uint32_t *h = &x->head[(x->hash[i] >> 7 & x->mask) + 1];

		x->pos[--*h] = i;
	}
	/* now head[b + 1] is the start of b */
}

static double insert_cost(const struct mdz2_unit *v)
{
	return v->k == K_BYTE                     ? 6.0 * v->w
	       : v->k == K_PAD                    ? 1
	       : v->k >= K_POINTER                ? 19
	       : v->k == K_CALL || v->k == K_L32R ? 15
	       : v->w == 2                        ? 9.5
	       : v->w == 3                        ? 12.5
						  : 17;
}

struct aligner {
	struct side *a, *b;
	struct index few, many;
	S *map; /* knows where addresses went, or NULL */
	struct step *step;
	uint32_t nstep, step_cap;
	uint32_t *slot, *stamp; /* state by old unit: this round's */
};

/* Bits to write new unit j as a copy of old unit i; form: with the other width. */
static double copy_cost(struct aligner *x, uint32_t i, uint32_t j, int *form)
{
	const struct mdz2_unit *u = &x->a->u[i], *v = &x->b->u[j];
	uint32_t y = u->v, pc, t, d, n = 0;
	double c = 0;

	*form = 0;
	if ((u->k == K_PAD) != (v->k == K_PAD)) {
		return 1e9;
	}
	if (x->map) {
		pc = address(x->map, 1, v->o);
		t = u->k != K_INS && u->k < K_BYTE ? move(x->map, u->t) : 0;
	} else { /* any target will do if the rest is the same */
		pc = 0;
		t = v->k == u->k ? v->t : 4;
		pc = v->k == u->k ? address(x->b->s, 0, v->o) : 0;
	}
	if (u->w != v->w) {
		if (u->k > K_LAST_INSN || v->k > K_LAST_INSN || x->a->s->arch != XTENSA ||
		    other_form(u->v, u->w, 0, 4, &y) != v->w) {
			return 1e9;
		}
		*form = 1;
		c = FLIP;
		if (u->k == K_BRANCH) {
			y = aim(x->a->s, y, v->w, K_BRANCH, pc, t);
		}
	} else if (u->k <= K_LAST_INSN && length(x->a->s, v->v) != u->w) {
		return 1e9; /* filler in front of a function: no instruction, and a node takes only one for another */
	} else {
		y = placed(x->a->s, u, pc, t);
	}
	if (u->k == K_LO && v->w == 4) { /* relative to an auipc, most often the instruction before */
		uint32_t reg, low;

		if (adds_low(u->v, 4, &reg, &low) && ((low ^ u->t) & 0xfff)) {
			if (i && j && x->a->u[i - 1].k == K_HI && x->map) {
				y = set_low(u->v, (t - address(x->map, 1, x->b->u[j - 1].o)) & 0xfff);
			} else if (set_low(u->v, 0) == set_low(v->v, 0)) {
				return 0.5;
			}
		}
	}
	if (y == v->v) {
		return c + (!x->map && u->k != K_INS && u->k < K_WORD ? 0.5 : 0.02);
	}
	if (u->k == K_BYTE) {
		for (d = 0; d < u->w; d++) {
			c += (y ^ v->v) >> 8 * d & 255 ? 10 : 0.3;
		}
		return c;
	}
	for (d = y ^ v->v; d; d >>= 4) {
		n += (d & 15) != 0;
	}
	return c + MISS + NIBBLE * n + (c > 0 && x->a->token[i] != x->b->token[j] ? 2 : 0);
}

static int32_t add_step(struct aligner *x, uint32_t i, uint32_t j, uint32_t old_end, uint32_t end,
			int32_t back)
{
	struct step t = {i, j, old_end, end, back};

	if (x->nstep == x->step_cap) {
		x->step_cap = x->step_cap * 2 + 65536;
		x->step = need(realloc(x->step, x->step_cap * sizeof(t)));
	}
	x->step[x->nstep] = t;
	return (int32_t)x->nstep++;
}

/* drop steps that no state needs */
static void compact(struct aligner *x, struct state *t, uint32_t n)
{
	uint32_t *to = need(calloc(x->nstep, 4)), i, k = 0;

	for (i = 0; i < n; i++) {
		if (t[i].back >= 0) {
			to[t[i].back] = 1;
		}
	}
	for (i = x->nstep; i-- > 0;) {
		if (to[i] && x->step[i].back >= 0) {
			to[x->step[i].back] = 1;
		}
	}
	for (i = 0; i < x->nstep; i++) {
		if (to[i]) {
			struct step q = x->step[i];

			q.back = q.back >= 0 ? (int32_t)to[q.back] : -1;
			to[i] = k;
			x->step[k++] = q;
		}
	}
	for (i = 0; i < n; i++) {
		t[i].back = t[i].back >= 0 ? (int32_t)to[t[i].back] : -1;
	}
	x->nstep = k;
	free(to);
}

static int by_value(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;

	return x < y ? -1 : x > y;
}

#define MAX_NEW 4096
struct list {
	struct state s[MAX_NEW];
	uint32_t n;
};

static void offer(struct aligner *x, struct list *l, uint32_t round, struct state t)
{
	uint32_t k = t.i * 2 + (t.end == ~0U);

	if (x->stamp[k] == round) {
		if (t.cost < l->s[x->slot[k]].cost) {
			l->s[x->slot[k]] = t;
		}
	} else if (l->n < MAX_NEW) {
		x->stamp[k] = round;
		x->slot[k] = l->n;
		l->s[l->n++] = t;
	}
}

/* a copy may skip the zeros in the old image */
static void offer_copy(struct aligner *x, struct list *l, uint32_t round, struct state t)
{
	offer(x, l, round, t);
	if (t.i < x->a->n && x->a->u[t.i].k == K_PAD) {
		t.i++;
		t.cost += 0.3;
		offer(x, l, round, t);
	}
}

/* The cheapest states, the best one first. */
static void thin(struct list *l)
{
	uint32_t count[2][101] = {{0}}, limit[2] = {STATES, INSERTS}, top[2], k, n = 0, side;
	double best = 1e30;

	for (k = 0; k < l->n; k++) {
		best = l->s[k].cost < best ? l->s[k].cost : best;
	}
	for (k = 0; k < l->n; k++) {
		if (l->s[k].cost - best < 100) {
			count[l->s[k].end != ~0U][(int)(l->s[k].cost - best)]++;
		}
	}
	for (side = 0; side < 2; side++) {
		uint32_t sum = 0;

		for (top[side] = 0; top[side] < 100; top[side]++) {
			sum += count[side][top[side]];
			if (sum > limit[side] && top[side]) {
				break;
			}
		}
	}
	for (k = 0; k < l->n; k++) {
		if (l->s[k].cost - best < top[l->s[k].end != ~0U]) {
			l->s[n++] = l->s[k];
			if (l->s[n - 1].cost == best) {
				struct state t = l->s[0];

				l->s[0] = l->s[n - 1];
				l->s[n - 1] = t;
			}
		}
	}
	l->n = n;
}

static uint32_t candidates(const struct index *x, uint32_t h, uint32_t near, uint32_t reach, uint32_t few,
			   uint32_t *c)
{
	uint32_t b = h >> 7 & x->mask, lo = x->head[b + 1], hi = b == x->mask ? 0 : x->head[b + 2], n = 0,
		 m = 0, i, k;
	static uint32_t same[65536];

	if (b == x->mask) {
		return 0;
	}
	for (i = lo; i < hi && m < 65536; i++) {
		if (x->hash[x->pos[i]] == h) {
			same[m++] = x->pos[i];
		}
	}
	for (k = 0; k < m && same[k] < near; k++) {
	}
	for (i = k > reach ? k - reach : 0; i < m && i <= k + reach; i++) {
		c[n++] = same[i];
	}
	for (i = 0; m <= few && i < m; i++) {
		c[n++] = same[i];
	}
	return n;
}

static void align(struct aligner *x)
{
	static struct list l[2];
	struct list *cur = &l[0], *next_ = &l[1];
	const struct mdz2_unit *u = x->a->u, *v = x->b->u;
	uint32_t na = x->a->n, nb = x->b->n, j, k, home = 0, c[256], nc;
	int form;

	memset(x->stamp, 0, (na + 1) * 8);
	x->nstep = 0;
	cur->n = 1;
	memset(&cur->s[0], 0, sizeof(cur->s[0]));
	cur->s[0].back = -1;
	for (j = 0; j < nb; j++) {
		double best = cur->s[0].cost, ic = insert_cost(&v[j]);
		uint32_t i0 = cur->s[0].i, round = j + 1;
		int pad = v[j].k == K_PAD, fits = 0;

		if (cur->s[0].end == ~0U && j - cur->s[0].at >= 64) {
			home = i0; /* a long copy: the search comes back here */
		}
		next_->n = 0;
		for (k = 0; k < cur->n; k++) {
			struct state t = cur->s[k];

			if (t.end == ~0U && t.i < na) {
				double d = copy_cost(x, t.i, j, &form);

				fits |= k == 0 &&
					d < 1; /* then a new block is not better than one that starts later */
				if (d < 100) {
					struct state q = t;

					if (form) {
						q.back = add_step(x, t.i, j, 0, ~0U, t.back);
					}
					q.i++;
					q.cost += d;
					offer_copy(x, next_, round, q);
				}
			}
			if (t.end == ~0U && pad) {
				struct state q = t;

				q.cost += 0.4;
				offer(x, next_, round, q);
			}
			if (t.cost <= best + 70) {
				struct state q = t;

				if (q.end == ~0U) {
					q.end = j;
					q.old_end = q.i;
					q.cost += 4;
				}
				q.cost += ic;
				offer(x, next_, round, q);
			}
		}
		nc = 0;
		if (!pad && !fits) {
			uint32_t h = gram(x->b, j, 4), q = 0, d;

			nc += candidates(&x->few, h, i0, 3, 8, c);
			nc += candidates(&x->few, h, home, 2, 0, c + nc);
			h = gram(x->b, j, 12);
			nc += candidates(&x->many, h, i0, 4, 16, c + nc);
			nc += candidates(&x->many, h, home, 2, 0, c + nc);
			for (k = 0; k < cur->n && q < 5; k++, q++) {
				if (cur->s[k].cost > best + 12) {
					continue;
				}
				for (d = cur->s[k].end == ~0U; d < 40 && nc < 256; d++) {
					if (cur->s[k].i + d < na &&
					    x->a->token[cur->s[k].i + d] == x->b->token[j]) {
						c[nc++] = cur->s[k].i + d;
					}
				}
			}
			qsort(c, nc, 4, by_value);
		}
		for (k = 0; k < nc; k++) {
			double d, low = 1e30;
			const struct state *b = NULL;
			struct state q;
			uint32_t i;

			if ((k && c[k] == c[k - 1]) || (d = copy_cost(x, c[k], j, &form)) > 30) {
				continue;
			}
			for (i = 0; i < cur->n; i++) {
				const struct state *t = &cur->s[i];
				double far = (double)u[c[k]].o - (t->i < na ? u[t->i].o : E.old_len), z;

				if (t->end == ~0U && t->i == c[k]) {
					continue;
				}
				z = t->cost + OPEN +
				    (far != 0 ? 2 + 1.5 * log2(fabs(far) + 1) + (far < 0 ? 3 : 0) : 0);
				if (z < low) {
					low = z;
					b = t;
				}
			}
			if (!b || low + d > best + 100) {
				continue;
			}
			q = *b;
			if (q.cost > 0 || q.end || q.at || q.back >= 0) { /* not the very first */
				q.back = add_step(x, b->from, b->at, b->end == ~0U ? b->i : b->old_end,
						  b->end == ~0U ? j : b->end, b->back);
			}
			q.cost = low + d;
			q.from = c[k];
			q.at = j;
			q.end = ~0U;
			q.i = c[k] + 1;
			if (form) {
				q.back = add_step(x, c[k], j, 0, ~0U, q.back);
			}
			offer_copy(x, next_, round, q);
		}
		thin(next_);
		if (x->nstep > 4000000) {
			compact(x, next_->s, next_->n);
		}
		cur = next_;
		next_ = cur == &l[0] ? &l[1] : &l[0];
	}
	{ /* the way back; a block's steps for changed forms follow it */
		struct state t = cur->s[0];
		int32_t i;

		i = add_step(x, t.from, t.at, t.end == ~0U ? t.i : t.old_end, t.end == ~0U ? nb : t.end,
			     t.back);
		E.nb = 0;
		memset(E.flip, 0, E.new_len + 1);
		for (; i >= 0; i = x->step[i].back) {
			const struct step *q = &x->step[i];
			struct blk *b;

			if (q->end == ~0U) {
				E.flip[v[q->j].o] = 1;
				continue;
			}
			b = &E.b[E.nb];
			if (q->end == 0) {
				continue;
			}
			b->o = u[q->i].o;
			b->n = v[q->j].o;
			b->ol = (q->old_end < na ? u[q->old_end].o : E.old_len) - b->o;
			k = q->end; /* zeros at the end belong to it only if there are some in the old image
				     */
			k -= v[k - 1].k == K_PAD && u[q->old_end - 1].k != K_PAD;
			b->nl = (k < nb ? v[k].o : E.new_len) - b->n;
			E.nb += b->ol && b->nl;
		}
		for (j = 0; j < E.nb / 2; j++) {
			struct blk b = E.b[j];

			E.b[j] = E.b[E.nb - 1 - j];
			E.b[E.nb - 1 - j] = b;
		}
	}
}

/* ------------------------------------------------------------------ where variables went in RAM */

struct vote {
	uint32_t t;
	int32_t d;
};

static int by_vote(const void *a, const void *b)
{
	const struct vote *x = a, *y = b;

	return x->t != y->t ? (x->t < y->t ? -1 : 1) : x->d < y->d ? -1 : x->d > y->d;
}

/* Piecewise constant, fewest segments and mispredicted sites. */
static void fit(struct vote *v, uint32_t n)
{
	enum { SEG = 30, WRONG = 12, KEEP = 64 };
	struct {
		int32_t d;
		double c;
		int32_t back;
	} cur[KEEP * 2], best;
	struct {
		uint32_t t;
		int32_t d, back;
	} *step = need(malloc((n + 1) * 2 * sizeof(*step)));
	uint32_t i, k, m, ncur = 1, nstep = 0;
	int32_t p;

	qsort(v, n, sizeof(*v), by_vote);
	cur[0].d = 0;
	cur[0].c = 0;
	cur[0].back = -1;
	for (i = 0; i < n; i = m) {
		uint32_t w = 0, q;

		for (m = i; m < n && v[m].t == v[i].t; m++) {
		}
		best = cur[0];
		for (k = 1; k < ncur; k++) {
			if (cur[k].c < best.c) {
				best = cur[k];
			}
		}
		for (q = i; q < m; q++) { /* deltas seen here for the first time */
			for (k = 0; k < ncur && cur[k].d != v[q].d; k++) {
			}
			if (k == ncur && ncur < KEEP * 2) {
				step[nstep].t = v[i].t;
				step[nstep].d = v[q].d;
				step[nstep].back = best.back;
				cur[ncur].d = v[q].d;
				cur[ncur].c = best.c + SEG;
				cur[ncur++].back = (int32_t)nstep++;
			}
		}
		for (k = 0; k < ncur; k++) {
			uint32_t hit = 0;

			for (q = i; q < m; q++) {
				hit += v[q].d == cur[k].d;
			}
			if (cur[k].c > best.c + SEG && hit) {
				step[nstep].t = v[i].t;
				step[nstep].d = cur[k].d;
				step[nstep].back = best.back;
				cur[k].c = best.c + SEG;
				cur[k].back = (int32_t)nstep++;
			}
			cur[k].c += (double)(m - i - hit) * WRONG;
		}
		for (k = 0; k < ncur; k++) {
			if (cur[k].c <= best.c + SEG + (m - i) * WRONG && w < KEEP) {
				cur[w++] = cur[k];
			}
		}
		ncur = w;
	}
	best = cur[0];
	for (k = 1; k < ncur; k++) {
		if (cur[k].c < best.c) {
			best = cur[k];
		}
	}
	for (n = 0, p = best.back; p >= 0; p = step[p].back) {
		n++;
	}
	E.nram = n < MDZ2_RAM ? n : MDZ2_RAM;
	for (p = best.back; p >= 0; p = step[p].back) {
		if (--n < MDZ2_RAM) {
			E.ram_from[n] = step[p].t;
			E.ram_delta[n] = step[p].d;
		}
	}
	free(step);
}

static int in_ram(const S *s, uint32_t v)
{
	return s->ram && v - s->ram < 0x100000 && by_address(s, 0, v) < 0;
}

static uint32_t unit_at(const struct side *x, uint32_t off)
{
	uint32_t lo = 0, hi = x->n;

	while (lo < hi) {
		uint32_t m = (lo + hi) / 2;

		if (x->u[m].o < off) {
			lo = m + 1;
		} else {
			hi = m;
		}
	}
	return lo;
}

static void find_ram(const struct side *a, const struct side *b)
{
	struct vote *v = need(malloc((a->n + 1) * sizeof(*v)));
	uint32_t n = 0, k, hi[32] = {0};

	for (k = 0; k < E.nb; k++) {
		uint32_t i = unit_at(a, E.b[k].o), j = unit_at(b, E.b[k].n);

		while (i < a->n && j < b->n && a->u[i].o < E.b[k].o + E.b[k].ol) {
			const struct mdz2_unit *u = &a->u[i], *w = &b->u[j];
			uint32_t t = 0, reg, low;

			if (u->k == K_PAD || w->k == K_PAD) {
				i += u->k == K_PAD;
				j += w->k == K_PAD;
				continue;
			}
			if (u->k == K_POINTER && w->w == 4) {
				t = w->v;
			} else if (u->k == K_LO && adds_low(w->v, w->w, &reg, &low)) {
				t = hi[reg] + low;
			}
			if (t && in_ram(a->s, u->t) && in_ram(b->s, t)) {
				v[n].t = u->t;
				v[n++].d = (int32_t)(t - u->t);
			}
			if (b->s->arch == RISCV && w->w == 4 &&
			    ((w->v & 127) == 0x37 || (w->v & 127) == 0x17)) {
				hi[w->v >> 7 & 31] = (w->v & 0xfffff000) +
						     ((w->v & 127) == 0x17 ? address(b->s, 0, w->o) : 0);
			} else if (b->s->arch == RISCV && (w->v & 0xfffff) == 0x18193) {
				hi[3] += (uint32_t)sext(w->v >> 20, 12);
			}
			i++;
			j++;
		}
	}
	fit(v, n);
	free(v);
}

/* ------------------------------------------------------------------ all together */

/* The map that a node makes from the control part. Blocks that the node would read in another way go. */
static S *try_map(uint32_t arch)
{
	uint32_t i, k, bad;
	S *s;

	do {
		uint32_t n = 0;

		s = setup(&io, E.old_len, arch);
		s->pos = E.new_len;
		if (arch) {
			read_segments(s, 1);
		}
		s->segs = 1;
		s->nram = E.nram;
		for (i = 0; i < E.nram; i++) {
			s->rmap[i].from = E.ram_from[i];
			s->rmap[i].delta = E.ram_delta[i];
		}
		fresh(s);
		E.dry = 1;
		read_map(s, E.nb);
		E.dry = 0;
		bad = 0;
		for (k = 0; k < E.nb; k++) {
			if (E.b[k].ol == 0) {
				bad++;
			} else {
				E.b[n++] = E.b[k];
			}
		}
		E.nb = n;
		if (bad) {
			free(s);
		} else if (s->err) { /* too many */
			free(s);
			return NULL;
		}
	} while (bad);
	return s;
}

static uint8_t *slurp(const char *f, uint32_t *n)
{
	FILE *h = fopen(f, "rb");
	uint8_t *b = need(calloc(1, (1 << 24) + 8));

	if (!h) {
		perror(f);
		exit(1);
	}
	*n = (uint32_t)fread(b, 1, 1 << 24, h);
	fclose(h);
	return b;
}

int main(int argc, char **argv)
{
	struct aligner x = {0};
	struct side a = {0}, b = {0};
	uint32_t arch, i, round, len[2], f;
	S *s;
	FILE *h;

	if (argc != 4) {
		fprintf(stderr, "usage: mdz2enc <old.bin> <new.bin> <patch>\n");
		return 2;
	}
	E.old = slurp(argv[1], &E.old_len);
	E.new = slurp(argv[2], &E.new_len);
	if (!E.old_len || !E.new_len) {
		return 1;
	}
	arch = find_arch(E.old, E.old_len);
	if (arch != find_arch(E.new, E.new_len)) {
		arch = NONE;
	}
	a.s = setup(&io, E.old_len, arch);
	b.s = setup(&io_new, E.new_len, arch);
	units(&a);
	units(&b);
	E.kind = need(calloc(1, E.new_len + 1));
	E.flip = need(calloc(1, E.new_len + 1));
	E.pad = need(calloc(1, E.new_len + 1));
	E.b = need(malloc((b.n + 1) * sizeof(*E.b)));
	for (i = 0; i < b.n; i++) {
		E.kind[b.u[i].o] = (uint8_t)(b.u[i].k + 1);
		E.pad[b.u[i].o] = b.u[i].k == K_PAD ? b.u[i].w : 0;
	}
	x.a = &a;
	x.b = &b;
	x.stamp = need(malloc((a.n + 1) * 8));
	x.slot = need(malloc((a.n + 1) * 8));
	make_index(&x.few, &a, 4);
	make_index(&x.many, &a, 12);
	for (round = 0; round < 3;
	     round++) { /* where addresses went follows from the blocks, and the best blocks from that */
		align(&x);
		find_ram(&a, &b);
		free(x.map);
		x.map = try_map(arch);
		if (!x.map || E.nb > MAX_BLOCKS || (round == 2 && x.map->nmap * RUN + 1024 * 3 > POOL_NODE)) {
			OPEN *= 1.3; /* more pieces than a node has room for */
			round = 0;
		}
	}

	s = need(calloc(1, sizeof(*s)));
	s->io = &io;
	s->arch = (uint8_t)arch;
	s->pool = POOL_NODE;
	s->in.old_len = len[0] = E.old_len;
	s->in.new_len = len[1] = E.new_len;
	E.cache = -1;
	E.range = 0xffffffff;
	E.log_at = ~0U;
	out('M');
	out('Z');
	out(2);
	out(arch);
	out(POOL_NODE / 256);
	for (f = 0; f < 2; f++) {
		for (; len[f] > 127; len[f] >>= 7) {
			out(len[f] | 128);
		}
		out(len[f]);
	}
	rebuild(s);
	finish();
	if (s->err || s->pos != E.new_len) {
		fprintf(stderr, "mdz2enc: failed (%d) at %#x\n", s->err, s->pos);
		return 1;
	}
	h = fopen(argv[3], "wb");
	if (!h || fwrite(E.out, 1, E.nout, h) != E.nout || fclose(h)) {
		perror(argv[3]);
		return 1;
	}
	return 0;
}
