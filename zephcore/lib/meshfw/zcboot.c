/* SPDX-License-Identifier: MIT */
#include "zcboot.h"

#define W(p, i) ((p) + 4u * (i))

#ifndef ZC_CRC_EXTERN
uint32_t zc_crc(uint32_t a, uint32_t pages)
{
	uint32_t c = FF;

	for (uint32_t e = a + pages * PAGE; a < e; a += 4) {
		c ^= fl_rd(a);
		for (int i = 0; i < 32; i++) {
			c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
		}
	}
	return c;
}
#endif

#ifndef ZC_COPY_EXTERN
void fl_cp(uint32_t d, uint32_t s)
{
	for (uint32_t i = 0; i < PAGE; i += 4) {
		fl_wr(d + i, fl_rd(s + i));
	}
}
#endif

static uint32_t hdr_check(const uint32_t *h)
{
	uint32_t c = 0x5AFEB007u;

	for (uint32_t i = 0; i < H_CHECK; i++) {
		c = (c << 7 | c >> 25) + (h[i] ^ 0x9E3779B9u) * 0x01000193u;
	}
	return c;
}

/* Read a header once and judge that copy: a word that lost power while written may read differently next
 * time. */
static int job_read(const struct zc_geo *g, uint32_t p, uint32_t *h)
{
	for (uint32_t i = 0; i < H_WORDS; i++) {
		h[i] = fl_rd(W(p, i));
	}
	return h[H_MAGIC] == ZC_MAGIC && h[H_NEW] - 1u < g->maxp && h[H_OLD] - 1u < g->maxp &&
	       h[H_CHECK] == hdr_check(h);
}

/* newest valid job page and its header, or 0 */
static uint32_t job_find(const struct zc_geo *g, uint32_t *h)
{
	uint32_t o[H_WORDS];
	int va = job_read(g, JOB(g, 0), h), vb = job_read(g, JOB(g, 1), o);

	if (vb && (!va || (int32_t)(o[H_SEQ] - h[H_SEQ]) > 0)) {
		for (uint32_t i = 0; i < H_WORDS; i++) {
			h[i] = o[i];
		}
		return JOB(g, 1);
	}
	return va ? JOB(g, 0) : 0;
}

/* A flag is two words written in order. Once the second was started the first is known to be complete. */
static void flag_set(uint32_t p, uint32_t f)
{
	fl_wr(W(p, f), 0);
	fl_wr(W(p, f + 1), 0);
}

static int flag_get(uint32_t p, uint32_t f)
{
	if (fl_rd(W(p, f + 1)) != FF) {
		return 1;
	}
	if (fl_rd(W(p, f)) != FF) {
		flag_set(p, f);
		return 1;
	}
	return 0;
}

static int page_equal(uint32_t d, uint32_t s)
{
	for (uint32_t i = 0; i < PAGE; i += 4) {
		if (fl_rd(d + i) != fl_rd(s + i)) {
			return 0;
		}
	}
	return 1;
}

/* force: the page may be half written, so equal contents prove nothing */
static int page_copy(uint32_t d, uint32_t s, int force)
{
	if (!force && page_equal(d, s)) {
		return 0;
	}
	for (int t = 0; t < 3; t++) {
		fl_er(d);
		fl_cp(d, s);
		if (page_equal(d, s)) {
			return 0;
		}
	}
	return -1;
}

/* Progress log: each word holds "k steps done" and its complement; only the topmost well-formed word counts.
 */
#define ENTRY(k) ((k) | ~(k) << 16)

struct log {
	uint32_t p, pos, k;
};

static void log_put(struct log *l, uint32_t k)
{
	uint32_t a = W(l->p, l->pos);

	fl_wr(a, ENTRY(k));
	l->pos++;
	l->k = k;
	for (int i = 0; i < 16 && l->pos < PAGE / 4; i++) {
		if (fl_rd(a) != ENTRY(k)) { /* landed on a word an earlier cut had touched */
			a = W(l->p, l->pos++);
			fl_wr(a, ENTRY(k));
			i = -1;
		}
	}
}

static void log_open(struct log *l, uint32_t p)
{
	uint32_t top = PAGE / 4, i, v = 0;

	while (top > LOG && fl_rd(W(p, top - 1)) == FF) {
		top--;
	}
	for (i = top; i > LOG; i--) {
		v = fl_rd(W(p, i - 1));
		if (((v ^ v >> 16) & 0xFFFF) == 0xFFFF) {
			break;
		}
	}
	l->p = p;
	l->pos = top + 1; /* the word after the top may be a write that lost power: leave it */
	l->k = i > LOG ? v & 0xFFFF : FF;
}

int zc_run(const struct zc_geo *g)
{
	uint32_t h[H_WORDS];
	const uint32_t A = SLOT_A(g), B = SLOT_B(g), p = job_find(g, h);
	struct log l;

	if (!p) {
		return ZC_BOOT;
	}
	const uint32_t nn = h[H_NEW], no = h[H_OLD];
	const uint32_t n = nn > no ? nn : no;
	const uint32_t trial = 2 * n, rev = trial + TRIES, end = rev + 1 + no;

	log_open(&l, p);
	/* Entry rev + 1 starts the revert. From then on a confirmation no longer counts: A is being
	 * rewritten. */
	if (flag_get(p, F_DONE) || (l.k <= rev && l.k > trial && flag_get(p, F_CONFIRM))) {
		return ZC_BOOT;
	}
	if (l.k > end) {
		/* No entry yet, so nothing was touched. Complete the header before relying on it. */
		for (uint32_t i = 0; i < H_WORDS; i++) {
			fl_wr(W(p, i), h[i]);
		}
		if (zc_crc(B + PAGE, nn) != h[H_CRCNEW] || zc_crc(A, no) != h[H_CRCOLD]) {
			fl_wr(W(p, F_REFUSED), 0);
			flag_set(p, F_DONE);
			return ZC_BOOT;
		}
		l.k = 0;
	}
	/* The step in flight is about to be repeated: a fresh entry must first outrank a completion mark that
	 * lost power and may read as set only later. The last words of the page are kept for real progress.
	 */
	if (l.k < trial || l.k > rev) {
		fl_settle((l.pos - LOG - l.k) / 2);
		if (l.pos + end - l.k + 2 < PAGE / 4) {
			log_put(&l, l.k);
		}
	}
	for (int force = 1; l.k < trial; force = 0) {
		uint32_t i = l.k / 2;

		if (!(l.k & 1) ? (i < no && page_copy(B + i * PAGE, A + i * PAGE, force))
			       : (i < nn && page_copy(A + i * PAGE, B + (i + 1) * PAGE, force))) {
			return ZC_DEAD;
		}
		log_put(&l, l.k + 1);
	}
	if (l.k < rev && (l.k > trial || zc_crc(A, nn) == h[H_CRCNEW])) {
		log_put(&l, l.k + 1);
		return ZC_TRIAL;
	}
	if (l.k <= rev) {
		/* B may be in a chip that died: then stay with the image that works, and look again at the
		 * next start. */
		if (zc_crc(B, no) != h[H_CRCOLD] && zc_crc(A, nn) == h[H_CRCNEW]) {
			return ZC_BOOT;
		}
		log_put(&l, rev + 1);
	}
	for (int force = 1; l.k < end; force = 0) {
		uint32_t i = l.k - rev - 1;

		if (page_copy(A + i * PAGE, B + i * PAGE, force)) {
			return ZC_DEAD;
		}
		log_put(&l, l.k + 1);
	}
	if (zc_crc(A, no) != h[H_CRCOLD]) {
		return ZC_DEAD;
	}
	flag_set(p, F_DONE);
	return ZC_BOOT;
}

/* ---- application side ---- */
static int job_open(uint32_t p)
{
	return p && !flag_get(p, F_DONE) && !flag_get(p, F_CONFIRM);
}

int zc_request(const struct zc_geo *g, uint32_t nn, uint32_t no, uint32_t cn, uint32_t co)
{
	uint32_t c[H_WORDS], cur = job_find(g, c);

	if (job_open(cur)) {
		return -1; /* B still holds the way back */
	}
	uint32_t p = cur == JOB(g, 0) ? JOB(g, 1) : JOB(g, 0);
	uint32_t h[H_CHECK] = {ZC_MAGIC, cur ? c[H_SEQ] + 1 : 1, nn, no, cn, co, 0};

	fl_er(p);
	for (uint32_t i = 0; i < H_CHECK; i++) {
		fl_wr(W(p, i), h[i]);
	}
	fl_wr(W(p, H_CHECK), hdr_check(h));
	return job_find(g, c) == p ? 0 : -1;
}

int zc_confirm(const struct zc_geo *g)
{
	uint32_t h[H_WORDS], p = job_find(g, h);

	if (job_open(p)) {
		flag_set(p, F_CONFIRM);
	}
	return 0;
}

#ifndef ZC_LOADER_ONLY /* the loader is built with it, so that its binary stays the one that was tested */
int zc_state(const struct zc_geo *g)
{
	uint32_t h[H_WORDS], p = job_find(g, h), n;
	struct log l;

	if (!p) {
		return ZC_ST_CONFIRMED;
	}
	if (flag_get(p, F_DONE)) {
		return ZC_ST_REVERTED;
	}
	log_open(&l, p);
	n = 2 * (h[H_NEW] > h[H_OLD] ? h[H_NEW] : h[H_OLD]);
	return !flag_get(p, F_CONFIRM) && l.k > n && l.k <= n + TRIES ? ZC_ST_TRIAL : ZC_ST_CONFIRMED;
}

uint32_t zc_previous(const struct zc_geo *g)
{
	uint32_t h[H_WORDS], p = job_find(g, h);

	return p && !flag_get(p, F_DONE) ? h[H_OLD] : 0;
}

/* Uses up the remaining trial boots, if the previous image is there. */
int zc_abandon(const struct zc_geo *g)
{
	uint32_t h[H_WORDS], p = job_find(g, h);
	struct log l;

	if (zc_state(g) != ZC_ST_TRIAL || zc_crc(SLOT_B(g), h[H_OLD]) != h[H_CRCOLD]) {
		return -1;
	}
	log_open(&l, p);
	log_put(&l, 2 * (h[H_NEW] > h[H_OLD] ? h[H_NEW] : h[H_OLD]) + TRIES);
	return 0;
}

static uint32_t crc_more(uint32_t c, uint32_t v)
{
	c ^= v;
	for (int i = 0; i < 32; i++) {
		c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
	}
	return c;
}

/* The previous image sits at B; the loader installs from B + 1. The move goes from the last page down, so
 * after a cut the image is B[0..j] and B[j+2..n]: find the j whose CRC fits and go on from there. */
int zc_back(const struct zc_geo *g)
{
	uint32_t h[H_WORDS], p = job_find(g, h), B = SLOT_B(g), n, j;

	if (!p || flag_get(p, F_DONE) || !flag_get(p, F_CONFIRM)) {
		return -1;
	}
	n = h[H_OLD];
	for (j = n;; j--) { /* pages 0..j-1 still to move */
		uint32_t c = FF;

		for (uint32_t i = 0; i < n; i++) {
			for (uint32_t a = B + (i < j ? i : i + 1) * PAGE, e = a + PAGE; a < e; a += 4) {
				c = crc_more(c, fl_rd(a));
			}
		}
		if (c == h[H_CRCOLD]) {
			break;
		}
		if (j == 0) {
			return -1;
		}
	}
	for (; j > 0; j--) {
		if (page_copy(B + j * PAGE, B + (j - 1) * PAGE, 1)) {
			return -1;
		}
	}
	return zc_request(g, n, h[H_NEW], h[H_CRCOLD], h[H_CRCNEW]);
}
#endif
