/* SPDX-License-Identifier: MIT */
#include "world.h"
#include <math.h>
#include <stdarg.h>

struct image img[NIMG];
char fail_msg[400];
int failures;
bool verbose;
unsigned cuts_in[C_NONE + 1];
const char *product = "SenseCAP Solar";
bool plain_cli;
static struct { uint32_t ver; uint8_t fp[ZOTA_ID]; } orders[16];
static uint64_t rs = 1;
static struct world *W;
static struct node *cur;		/* the node whose code runs now */
static jmp_buf cut_jmp;
static bool in_loader, in_nested, in_work;
static const struct zc_geo G = {BASE, SLOTP, BASE + (3 + SLOTP) * PAGE};

static uint64_t rnd64(void)
{
	uint64_t z = (rs += 0x9E3779B97F4A7C15ull);

	z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9ull;
	z = (z ^ z >> 27) * 0x94D049BB133111EBull;
	return z ^ z >> 31;
}
void seed(uint64_t s) { rs = s * 0x2545F4914F6CDD1Dull + 7; }
double U(void) { return (double)(rnd64() >> 11) / 9007199254740992.0; }
uint32_t R(uint32_t lo, uint32_t hi) { return lo + (uint32_t)(rnd64() % (hi - lo)); }
static uint64_t expo(double mean) { return (uint64_t)(-log(1 - U()) * mean) + 1; }

void bad(struct world *w, const char *fmt, ...)
{
	va_list a;

	failures++;
	if (!fail_msg[0]) {
		int k = snprintf(fail_msg, sizeof(fail_msg), "[%.1f h] ", w ? (double)w->now / 3.6e6 : 0);

		va_start(a, fmt);
		vsnprintf(fail_msg + k, sizeof(fail_msg) - (size_t)k, fmt, a);
		va_end(a);
	}
}

/* ---- images and packages ---- */

static uint8_t *slurp(const char *dir, const char *name, uint32_t *n)
{
	char p[500];
	FILE *f;
	uint8_t *b = calloc(1, 400000);

	snprintf(p, sizeof(p), "%s/%s", dir, name);
	f = fopen(p, "rb");
	if (!f || !b) {
		perror(p);
		exit(2);
	}
	*n = (uint32_t)fread(b, 1, 400000, f);
	fclose(f);
	return b;
}

static const char *idir;
static void sha(const void *d, size_t n, uint8_t o[32])
{
	zota_sha256_ctx c;

	zota_sha256_init(&c);
	zota_sha256_update(&c, d, n);
	zota_sha256_final(&c, o);
}

void world_images(const char *dir)
{
	static const char *const name[] = {"1.18.3.bin", "1.19.0.bin", "1.19.1.bin"};
	static const uint32_t ver[] = {VER(1, 18, 3), VER(1, 19, 0), VER(1, 19, 1)};

	idir = dir;
	for (int i = 0; i < NIMG; i++) {
		img[i].d = slurp(dir, name[i], &img[i].len);
		img[i].ver = ver[i];
		img[i].settings = 1;
		sha(img[i].d, img[i].len, img[i].sha);
	}
}

void pkg_id(struct pkg *p)
{
	uint8_t h[32];

	sha(p->m, p->mlen, h);
	memcpy(&p->id, h, 4);
	memcpy(p->fp, h, sizeof(p->fp));
}

void order_means(const struct pkg *p)
{
	uint32_t ver, i = 0;

	memcpy(&ver, p->m + 49, 4);
	while (orders[i].ver && orders[i].ver != ver) {
		i++;
	}
	orders[i].ver = ver;
	memcpy(orders[i].fp, p->fp, ZOTA_ID);
}

void make_pkg(struct pkg *p, int from, int to, const char *patch, uint32_t ver, uint32_t floor, uint8_t flags, const char *prod)
{
	struct zota_manifest m = {0};
	struct zota_geom g;
	uint8_t h[32], *lvl[3];
	uint32_t n, len[3];
	uint8_t *d = slurp(idir, patch, &n);
	size_t b;

	sha(prod, strlen(prod), h);
	memcpy(m.product, h, 4);
	memcpy(m.from, img[from].sha, 4);
	memcpy(m.to, img[to].sha, 32);
	m.image_size = img[to].len;
	m.patch_size = n;
	m.version = ver;
	m.floor = floor;
	m.codec = d[2];
	m.flags = flags;
	m.settings = img[to].settings;
	zota_geometry(n, &g);
	m.n_inline = g.n_inline;
	lvl[0] = d;
	len[0] = n;
	for (int l = 0;; l++) {
		uint32_t c = (len[l] + ZOTA_CHUNK - 1) / ZOTA_CHUNK;
		uint8_t *t = calloc(c, ZOTA_TAG);

		for (uint32_t i = 0; i < c; i++) {
			uint32_t z = len[l] - i * ZOTA_CHUNK;

			zota_tag(&m, (uint8_t)l, (uint16_t)i, lvl[l] + i * ZOTA_CHUNK, z < ZOTA_CHUNK ? z : ZOTA_CHUNK, t + i * ZOTA_TAG);
		}
		if (l == g.depth) {
			memcpy(m.tags, t, c * ZOTA_TAG);
			free(t);
			break;
		}
		lvl[l + 1] = t;
		len[l + 1] = c * ZOTA_TAG;
	}
	p->m = p->f + 1;
	b = zota_encode(&m, p->m);
	if (!b) {
		fprintf(stderr, "make_pkg\n");
		exit(2);
	}
	p->mlen = (uint32_t)b;
	pkg_id(p);
	order_means(p);
	p->f[0] = (uint8_t)p->mlen;
	p->len = 1 + p->mlen;
	for (int l = g.depth; l >= 0; l--) {
		memcpy(p->f + p->len, lvl[l], len[l]);
		p->len += len[l];
		free(lvl[l]);
	}
	p->tags = g.pages + g.tops;
	p->n = g.chunks + p->tags;
	p->patch = n;
}

/* The file holds the levels one after the other; each level is cut into pieces on its own. */
void place_piece(const struct pkg *p, uint32_t i, uint8_t *f, uint32_t *n, uint8_t ctr)
{
	struct zota_geom g;
	uint32_t at = 1 + p->mlen, len;

	zota_geometry(p->patch, &g);
	f[0] = 0xD4;
	f[1] = ctr;
	memcpy(f + 2, &p->id, 4);
	f[6] = (uint8_t)i;
	f[7] = (uint8_t)(i >> 8);
	if (i < g.tops) {
		len = g.pages * ZOTA_TAG;
	} else if (i < g.tops + g.pages) {
		i -= g.tops;
		at += g.tops ? g.pages * ZOTA_TAG : 0;
		len = g.chunks * ZOTA_TAG;
	} else {
		i -= g.tops + g.pages;
		at += (g.tops ? g.pages * ZOTA_TAG : 0) + g.chunks * ZOTA_TAG;
		len = p->patch;
	}
	len -= i * ZOTA_CHUNK;
	len = len < ZOTA_CHUNK ? len : ZOTA_CHUNK;
	memcpy(f + 8, p->f + at + i * ZOTA_CHUNK, len);
	*n = 8 + len;
}

/* ---- flash ---- */

static enum cat cat_of(uint32_t pg)
{
	if (in_loader) {
		return pg < 3 ? C_JOB : C_SWAP;
	}
	return pg < 3 ? C_JOB : pg >= NPG - 2 ? C_STATE : pg >= NPG - 2 - TAILP ? C_STORE : C_STAGE;
}

static bool cut_now(uint32_t pg)
{
	enum cat c = cat_of(pg);

	if (cur->cut_cat == C_REVERT ? !(c == C_SWAP && cur->trials) : cur->cut_cat != c) {
		return false;
	}
	return cur->cut_n-- == 0;
}

static void preempted(void)		/* the worker waits for the flash; the main thread runs */
{
	if (W->preempt > 0 && cur->m && !in_nested && U() < W->preempt) {
		in_nested = true;
		meshfw_tick(cur->m, W->now - cur->boot_t);
		in_nested = false;
	}
}

static void op_write(uint32_t a, uint32_t val)
{
	uint32_t i = (a - BASE) / 4, pg = i / WPP;

	if ((a & 3) || pg >= NPG) {
		fprintf(stderr, "write out of range %x\n", a);
		abort();
	}
	if (cut_now(pg)) {
		uint32_t can = ~val & (cur->v[i] | cur->w[i]);

		switch (R(0, 4)) {
		case 0: break;
		case 1: cur->v[i] &= ~(can & (uint32_t)rnd64()); break;
		case 2: cur->w[i] |= can & (uint32_t)rnd64(); cur->weak[pg] = 1; break;
		default: cur->w[i] |= can; cur->weak[pg] = 1; break;
		}
		longjmp(cut_jmp, 1);
	}
	if (!in_loader && val != 0xffffffffu && (cur->v[i] & val) != val) {
		bad(W, "node %d: write of %08x over %08x at %x", cur->i, val, cur->v[i], a);
	}
	if (val != 0xffffffffu && ++cur->wn[i] > (cur->cuts ? 4 : 2) && !in_loader && pg >= 3) {	/* chip: 2; more only after cuts in that very write */
		bad(W, "node %d: write no. %u to a word of page %u", cur->i, cur->wn[i], pg);
	}
	cur->v[i] &= val;
	cur->w[i] &= val;
	cur->cost += 41;
}

static void op_erase(uint32_t a)
{
	uint32_t pg = (a - BASE) / PAGE;

	if ((a - BASE) % PAGE || pg >= NPG) {
		fprintf(stderr, "erase out of range %x\n", a);
		abort();
	}
	if (cut_now(pg)) {
		uint32_t kind = R(0, 4);

		for (uint32_t i = pg * WPP; kind && i < (pg + 1) * WPP; i++) {
			uint32_t z = ~cur->v[i] | cur->w[i], up = z & (kind == 1 ? (uint32_t)rnd64() : ~0u);

			if (kind == 3) {
				cur->w[i] |= z;		/* reads anything */
			} else {
				cur->v[i] |= up;
				cur->w[i] = kind == 2 ? up & (uint32_t)rnd64() : cur->w[i] & ~up;
			}
			cur->wn[i] = 0;
		}
		cur->weak[pg] = 1;
		longjmp(cut_jmp, 1);
	}
	memset(cur->v + pg * WPP, 0xff, PAGE);
	memset(cur->w + pg * WPP, 0, PAGE);
	memset(cur->wn + pg * WPP, 0, WPP);
	cur->weak[pg] = 0;
	cur->er[pg]++;
	cur->cost += 85000;
}

static uint32_t op_read(uint32_t a)
{
	uint32_t i = (a - BASE) / 4, pg = i / WPP;

	uint32_t z;

	if (!cur->weak[pg] || !cur->w[i]) {
		return cur->v[i];
	}
	/* cells of one word were left at about the same level: often they all read as written, or all as erased */
	z = (uint32_t)rnd64();
	return cur->v[i] ^ ((z & 3) == 0 ? cur->w[i] : (z & 3) == 1 ? 0 : (uint32_t)rnd64() & cur->w[i]);
}

uint32_t fl_rd(uint32_t a) { return op_read(a); }
void fl_wr(uint32_t a, uint32_t v) { op_write(a, v); }
void fl_er(uint32_t a) { op_erase(a); }
void fl_settle(uint32_t n) { cur->cost += n ? 1000000ull << (n < 10 ? n : 10) : 0; }

uint32_t zc_crc(uint32_t a, uint32_t pages)	/* same result as the loader's own, by table */
{
	static uint32_t T[4][256];
	uint32_t c = FF;

	if (!T[0][1]) {
		for (uint32_t i = 0; i < 256; i++) {
			c = i;
			for (int k = 0; k < 8; k++) {
				c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
			}
			T[0][i] = c;
		}
		for (int k = 1; k < 4; k++) {
			for (int i = 0; i < 256; i++) {
				T[k][i] = (T[k - 1][i] >> 8) ^ T[0][T[k - 1][i] & 255];
			}
		}
		c = FF;
	}
	for (uint32_t e = a + pages * PAGE; a < e; a += 4) {
		c ^= fl_rd(a);
		c = T[3][c & 255] ^ T[2][c >> 8 & 255] ^ T[1][c >> 16 & 255] ^ T[0][c >> 24];
	}
	return c;
}

/* ---- port ---- */

static uint32_t area(enum meshfw_area a)
{
	switch (a) {
	case MESHFW_RUNNING: return SLOT_A(&G);
	case MESHFW_STAGE: return SLOT_B(&G) + PAGE;
	case MESHFW_STORE: return BASE + (NPG - 2 - TAILP) * PAGE;
	default: return BASE + (NPG - 2) * PAGE;
	}
}
static uint32_t p_size(void *c, enum meshfw_area a)
{
	(void)c;
	return a == MESHFW_RUNNING ? SLOTP * PAGE : a == MESHFW_STAGE ? STAGEP * PAGE : a == MESHFW_STORE ? TAILP * PAGE : 2 * PAGE;
}
uint32_t *flash_at(struct node *n, enum meshfw_area a, uint32_t off) { return n->v + (area(a) + off - BASE) / 4; }

static int p_read(void *c, enum meshfw_area a, uint32_t off, void *b, uint32_t n)
{
	struct node *d = c;
	uint32_t at = area(a) + off;
	uint8_t *o = b;
	bool weak = false;

	if (off > p_size(c, a) || n > p_size(c, a) - off) {
		bad(W, "read outside area %d: %u+%u", a, off, n);
		return -1;
	}
	for (uint32_t p = (at - BASE) / PAGE; n && p <= (at + n - 1 - BASE) / PAGE; p++) {
		weak |= d->weak[p];
	}
	if (!weak) {
		memcpy(o, (uint8_t *)d->v + (at - BASE), n);
		return 0;
	}
	while (n--) {
		*o++ = (uint8_t)(op_read(at & ~3u) >> (at & 3) * 8);
		at++;
	}
	return 0;
}

static void slot_b_guard(enum meshfw_area a)
{
	if (a == MESHFW_RUNNING) {
		bad(W, "write to the running image");
	}
	if ((a == MESHFW_STAGE || a == MESHFW_STORE) && zc_state(&G) == ZC_ST_TRIAL) {
		bad(W, "F5: node %d writes slot B (area %d) during a trial", cur->i, a);
	}
}

static int p_write(void *c, enum meshfw_area a, uint32_t off, const void *b, uint32_t n)
{
	uint32_t w;

	if ((off & 3) || (n & 3) || off > p_size(c, a) || n > p_size(c, a) - off) {
		bad(W, "write outside area %d or unaligned: %u+%u", a, off, n);
		return -1;
	}
	if (a != MESHFW_STATE && (a == MESHFW_STORE || !(off & (PAGE - 1)))) {
		slot_b_guard(a);
	}
	for (uint32_t i = 0; i < n; i += 4) {
		memcpy(&w, (const uint8_t *)b + i, 4);
		op_write(area(a) + off + i, w);
	}
	return 0;
}
static int p_erase(void *c, enum meshfw_area a, uint32_t off)
{
	if ((off & (PAGE - 1)) || off >= p_size(c, a)) {
		bad(W, "erase outside area %d: %u", a, off);
		return -1;
	}
	slot_b_guard(a);
	op_erase(area(a) + off);
	if (in_work) {
		preempted();
	}
	return 0;
}
static uint32_t p_running_len(void *c) { return img[((struct node *)c)->img].len; }

uint32_t airtime(uint32_t n)			/* SF8, 62.5 kHz, CR 4/5, 32 symbols of preamble, two header bytes */
{
	double k = 8 + fmax(ceil((8.0 * (n + 2) - 32 + 44) / 32.0) * 5, 0);

	return (uint32_t)((32 + 4.25 + k) * 4.096 + 0.5);
}
static uint32_t p_airtime(void *c, uint32_t n) { (void)c; return airtime(n); }

static uint32_t quiet(int s)			/* ms since station s last heard or sent anything */
{
	uint64_t last = W->st[s].tx_end;

	if (last > W->now) {
		return 0;
	}
	if (W->bg_t1 && W->bg_t0 + 33 <= W->now) {
		if (W->now < W->bg_t1) {
			return 0;
		}
		last = W->bg_t1 > last ? W->bg_t1 : last;
	}
	for (unsigned i = 0; i < NTX; i++) {
		const struct tx *x = &W->tx[i];

		if (x->t1 && x->t0 + 33 <= W->now && (x->src < 0 || W->link[x->src][s] < 1)) {	/* noticed after eight symbols */
			if (W->now < x->t1) {
				return 0;
			}
			last = x->t1 > last ? x->t1 : last;
		}
	}
	return (uint32_t)(W->now - last > 100000 ? 100000 : W->now - last);
}
static bool p_idle(void *c) { return quiet(((struct node *)c)->i) > 0; }	/* and CAD hears what quiet() hears */
static uint32_t p_rand(void *c) { (void)c; return (uint32_t)rnd64(); }
static uint32_t p_mv(void *c) { return ((struct node *)c)->mv; }

static struct tx *transmit(int src, const uint8_t *f, uint32_t n, const struct route *to, bool foreign)
{
	struct tx *x = &W->tx[W->ntx++ % NTX];

	memset(x, 0, sizeof(*x));
	x->src = src;
	x->t0 = W->now;
	x->t1 = W->now + airtime(n + to->count * to->hs);
	x->n = n;
	x->to = *to;
	x->foreign = foreign;
	memcpy(x->f, f, n);
	if (src >= 0) {
		struct station *s = &W->st[src];

		s->tx_end = x->t1;
		if (foreign) {
			s->air_other += x->t1 - x->t0;
		} else {
			s->air_fw += x->t1 - x->t0;
			s->sent_fw++;
		}
	}
	if (!foreign && f[0] >= 0xD1 && f[0] <= 0xD5 && (src < W->n || src == W->co.st)) {
		W->frames[f[0] - 0xD1]++;
	}
	return x;
}

static int p_send(void *c, const uint8_t *f, uint32_t n, const struct meshfw_path *path)
{
	struct node *d = c;
	struct route to = {0};
	uint32_t a, all;
	uint64_t up = W->now - d->boot_t, win = up < HOUR ? up : HOUR, sum;

	if (d->send_fail) {
		return -1;
	}
	if (path) {
		if (!path->count || path->hash_size < 1 || path->hash_size > 2 || path->count * path->hash_size > 8) {
			bad(W, "bad path");
			return -1;
		}
		to.count = path->count;
		to.hs = path->hash_size;
		memcpy(to.h, path->hash, 8);
	}
	if (n > MESHFW_MAX_FRAME || !n || 2u + to.count * to.hs + n > 172) {
		bad(W, "frame of %u bytes does not fit a companion", n);
		return -1;
	}
	if (!quiet(d->i)) {
		bad(W, "sent into another packet");
	}
	a = airtime(n + to.count * to.hs);
	all = a * (to.count + 1u);
	sum = all;
	for (unsigned k = d->nh; k-- > 0 && d->nh - k < 4096;) {
		if (d->hist[k % 4096].t + HOUR <= W->now || d->hist[k % 4096].t < d->boot_t) {
			break;
		}
		sum += d->hist[k % 4096].a;
	}
	if ((double)sum > (double)win * d->duty / 100 + 1 && sum != all) {
		bad(W, "budget: node %d used %u ms, up %u s", d->i, (unsigned)sum, (unsigned)(up / 1000));
	}
	d->hist[d->nh % 4096].t = W->now;
	d->hist[d->nh++ % 4096].a = all;
	transmit(d->i, f, n, &to, false);
	if (W->sniff) {
		W->sniff(W, d->i, f, n);
	}
	return 0;
}

void inject(struct world *w, const uint8_t *f, uint32_t n)
{
	struct route none = {0};

	W = w;
	transmit(-1, f, n, &none, false);
}

static enum meshfw_boot p_boot_state(void *c)
{
	(void)c;
	switch (zc_state(&G)) {
	case ZC_ST_TRIAL: return MESHFW_BOOT_TRIAL;
	case ZC_ST_REVERTED: return MESHFW_BOOT_REVERTED;
	default: return MESHFW_BOOT_CONFIRMED;
	}
}
static int p_preflight(void *c) { return ((struct node *)c)->preflight_bad ? -1 : 0; }

static int which(struct node *n, uint32_t addr)		/* image that stands at addr, or -1 */
{
	for (int i = 0; i < NIMG; i++) {
		if (!memcmp((uint8_t *)n->v + (addr - BASE), img[i].d, img[i].len)) {
			return i;
		}
	}
	return -1;
}

static int p_arm(void *c, uint32_t len, const uint8_t s[32])
{
	struct node *n = c;
	int k = which(n, SLOT_B(&G) + PAGE);
	uint32_t nn = (len + PAGE - 1) / PAGE, no = (img[n->img].len + PAGE - 1) / PAGE;

	if (k < 0 || memcmp(img[k].sha, s, 32) || img[k].len != len) {
		bad(W, "F4: armed something that is not a known image");
	}
	if (!n->has_saved || memcmp(n->saved, n->id, 32)) {
		bad(W, "P2-6: armed without saving the identity");
	}
	return zc_request(&G, nn, no, zc_crc(SLOT_B(&G) + PAGE, nn), zc_crc(SLOT_A(&G), no));
}
static bool p_id(void *c);
static int p_confirm(void *c)
{
	struct node *n = c;

	if (n->confirm_bad) {
		return -1;
	}
	if (!p_id(n)) {
		bad(W, "node %d confirmed without its identity in storage", n->i);
	}
	if (zc_state(&G) == ZC_ST_TRIAL) {
		n->confirms++;
		if (n->beh[n->img] != GOOD && !n->kept_by_hand) {
			bad(W, "node %d confirmed a release that behaves %d", n->i, n->beh[n->img]);
		}
	}
	return zc_confirm(&G);
}
static int p_go_back(void *c)
{
	(void)c;
	return zc_state(&G) == ZC_ST_TRIAL ? zc_abandon(&G) : zc_back(&G);
}
static void p_reset(void *c, uint32_t ms) { ((struct node *)c)->reset_at = W->now + ms; }
static int p_save(void *c, uint8_t next)
{
	struct node *n = c;

	n->next_settings = next;
	memcpy(n->saved, n->id, 32);
	n->has_saved = true;
	return 0;
}
static bool p_id(void *c) { return !memcmp(((struct node *)c)->saved, ((struct node *)c)->id, 32); }
static void p_probe(void *c, uint32_t what)
{
	struct node *n = c;
	uint32_t got = 0;
	bool any = W->bg > 0;			/* other people's repeaters */

	for (int i = 0; i < W->ns; i++) {
		any |= i != n->i && W->link[i][n->i] < 1 && W->link[n->i][i] < 1 && (i >= W->n || (W->nd[i].on && W->nd[i].m));
	}
	if (any) {
		got = U() < 0.9 ? MESHFW_EV_ANSWERED : 0;
		got |= U() < 0.8 ? MESHFW_EV_TRACE : 0;
	}
	n->ev_bits = got & what;
	n->ev_at = W->now + 5 * SEC;
}
static void p_wake(void *c)
{
	struct node *n = c;

	if (!n->work_at) {
		n->work_at = W->now + 1;
	}
}

static const struct meshfw_port PORT = {
	.read = p_read, .write = p_write, .erase = p_erase, .size = p_size, .running_len = p_running_len, .send = p_send,
	.airtime = p_airtime, .idle = p_idle, .rand32 = p_rand, .battery_mv = p_mv,
	.boot_state = p_boot_state, .preflight = p_preflight, .arm = p_arm, .confirm = p_confirm, .go_back = p_go_back,
	.reset = p_reset, .save_critical = p_save, .identity_ok = p_id, .probe = p_probe, .wake_worker = p_wake,
};

/* ---- power, boot ---- */

void power_off(struct world *w, struct node *n, uint64_t back)
{
	n->on = false;
	n->m = NULL;
	memset(n->mem, 0xA5, sizeof(n->mem));
	n->tick_at = n->work_at = n->reset_at = n->wd_at = n->ev_at = 0;
	n->boot_at = w->now + back;
	for (int i = 0; i < NTX; i++) {
		if (w->tx[i].src == n->i && w->tx[i].t1 > w->now) {
			w->tx[i].dead = true;
		}
	}
}

static uint64_t off_time(void) { return U() < 0.5 ? R(500, 5000) : R(5000, 3600000); }

static void lost_power(struct node *n)
{
	in_loader = in_nested = in_work = false;
	cuts_in[n->cut_cat]++;
	n->cut_cat = C_NONE;
	n->cuts++;
	power_off(W, n, off_time());
}

static void boot(struct node *n)
{
	int r, st, before = n->img;

	n->boot_at = 0;
	cur = n;
	n->cost = 0;
	n->boots++;
	if (setjmp(cut_jmp)) {
		lost_power(n);
		return;
	}
	in_loader = true;
	r = zc_run(&G);
	in_loader = false;
	if (r == ZC_DEAD) {
		bad(W, "node %d: the loader found nothing to boot", n->i);
		return;
	}
	n->img = which(n, SLOT_A(&G));
	if (n->img < 0) {
		n->img = 0;
		bad(W, "node %d boots something that is not a complete known image", n->i);
		return;
	}
	for (uint32_t p = 3; p < 3 + (img[n->img].len + PAGE - 1) / PAGE; p++) {
		for (uint32_t i = 0; n->weak[p] && i < WPP; i++) {
			if (n->w[p * WPP + i]) {
				bad(W, "node %d boots an image with marginal cells", n->i);
				return;
			}
		}
	}
	st = zc_state(&G);
	if (r == ZC_TRIAL || st == ZC_ST_REVERTED) {
		int k = r == ZC_TRIAL ? which(n, SLOT_B(&G)) : -1;

		if (zc_previous(&G) != (k < 0 ? 0 : (img[k].len + PAGE - 1) / PAGE) || (r == ZC_TRIAL && k < 0)) {
			bad(W, "node %d is wrong about the previous image", n->i);
		}
	}
	n->trials += r == ZC_TRIAL;
	n->reverts += st == ZC_ST_REVERTED && n->img != before;
	n->on = true;
	n->boot_t = W->now + n->cost / 1000 + 1500;	/* the loader's work, and start-up */
	n->tick_at = n->boot_t;
	n->wd_at = r == ZC_TRIAL && n->wdt && n->beh[n->img] == HANG ? n->boot_t + 300 * SEC : 0;
}

static void start_app(struct node *n)
{
	enum beh b = n->beh[n->img];
	struct meshfw_port p = PORT;

	if (b == HANG) {
		n->tick_at = 0;
		return;
	}
	if (b == IDLOSS) {
		memset(n->id, 0xEE, 32);
	} else if (n->has_saved && memcmp(n->id, n->saved, 32)) {
		memcpy(n->id, n->saved, 32);		/* the adapter restores the raw copy */
	}
	n->m = (struct meshfw *)n->mem;
	p.ctx = n;
	if (meshfw_init(n->m, &p, product, img[n->img].ver, img[n->img].settings, W->now - n->boot_t)) {
		bad(W, "node %d: init failed", n->i);
	}
	if (b == CRASH) {
		n->reset_at = W->now + R(1000, 20000);
	}
}

void world_init(struct world *w, int n, const int *image)
{
	static uint32_t *mem[MAXN][2];
	static uint8_t *cnt[MAXN];

	memset(w, 0, sizeof(*w));
	W = w;
	w->now = 1000;
	w->n = w->ns = n;
	w->co.st = -1;
	for (int i = 0; i < MAXS; i++) {
		for (int j = 0; j < MAXS; j++) {
			w->link[i][j] = i < n && j < n ? 0 : 1;
		}
	}
	for (int i = 0; i < n; i++) {
		struct node *d = &w->nd[i];

		if (!mem[i][0]) {
			mem[i][0] = malloc(NPG * PAGE);
			mem[i][1] = malloc(NPG * PAGE);
			cnt[i] = malloc(NPG * WPP);
		}
		d->i = i;
		d->v = mem[i][0];
		d->w = mem[i][1];
		d->wn = cnt[i];
		memset(d->v, 0xff, NPG * PAGE);
		memset(d->w, 0, NPG * PAGE);
		memset(d->wn, 0, NPG * WPP);
		for (uint32_t k = 0; k < SLOTP + 1; k++) {	/* slot B holds leftovers */
			if (U() < 0.7) {
				memset(d->v + (3 + SLOTP + k) * WPP, (int)R(0, 255), PAGE);
			}
		}
		if (U() < 0.3) {				/* and STATE too, on a node never enrolled before */
			memset(d->v + (NPG - 2) * WPP, (int)R(0, 255), 2 * PAGE);
		}
		memcpy((uint8_t *)d->v + 3 * PAGE, img[image[i]].d, img[image[i]].len);
		d->img = d->start_img = image[i];
		for (int k = 0; k < 32; k++) {
			d->id[k] = d->orig[k] = (uint8_t)rnd64();
		}
		d->cut_cat = C_NONE;
		d->wdt = true;
		d->duty = 5;
		d->mv = 3900;
		d->boot_at = 1000 + R(0, 3000);
		w->st[i].hash[0] = d->id[0];
		w->st[i].hash[1] = d->id[1];
	}
}

int add_station(struct world *w, bool relay)
{
	int s = w->ns++;

	w->st[s].relay = relay;
	w->st[s].hash[0] = (uint8_t)(0x10 * (s + 1) + s);
	w->st[s].hash[1] = (uint8_t)rnd64();
	return s;
}
void link_set(struct world *w, int a, int b, double loss) { w->link[a][b] = w->link[b][a] = loss; }

/* ---- companion holder ---- */

void add_companion(struct world *w, const struct pkg *p, double duty)
{
	w->co.st = add_station(w, false);
	w->co.p = p;
	w->co.id = (uint32_t)rnd64() | 1;
	w->co.duty = duty;
}

static bool route_get(const uint8_t *f, uint32_t len, struct route *r, uint32_t *used)
{
	memset(r, 0, sizeof(*r));
	r->count = f[0] & 63;
	r->hs = (f[0] >> 6) + 1;
	*used = 1u + r->count * r->hs;
	if (r->count * r->hs > 8 || *used > len) {
		return false;
	}
	memcpy(r->h, f + 1, r->count * r->hs);
	return true;
}

static void co_hear(const uint8_t *f, uint32_t n)
{
	struct companion *c = &W->co;
	uint32_t used, id;
	struct route r;

	c->host_max = n + 4 > c->host_max ? n + 4 : c->host_max;
	if (c->heard) {
		c->heard(f, n);
		return;
	}
	if (c->gone || n < 17) {
		return;
	}
	if (n >= 20 && f[0] == 0xD1 && !memcmp(f + 7, c->p->m + 3, 4) && !memcmp(f + 11, c->p->m + 7, 4) && !memcmp(f + 15, c->p->m + 49, 4) &&
	    route_get(f + 19, n - 19, &r, &used)) {
		c->to = r;
		c->offer_at = W->now + R(1000, 3000);
	}
	memcpy(&id, f + 3, 4);
	if (f[0] == 0xD3 && id == c->p->id && !memcmp(f + 7, &c->id, 4) && route_get(f + 15, n - 15, &r, &used)) {
		bool idle = true;

		for (unsigned i = 0; i < sizeof(c->ask); i++) {
			idle &= !c->ask[i];
		}
		c->to = r;
		memset(c->ask, 0, sizeof(c->ask));
		memcpy(c->ask, f + 15 + used, n - 15 - used);	/* the last WANT is all it knows */
		if (idle && c->piece_at < W->now + 10 * SEC) {
			c->piece_at = W->now + 10 * SEC;
		}
	}
}

static void co_step(void)
{
	struct companion *c = &W->co;
	uint8_t f[200];
	uint32_t n = 0, i;
	uint64_t a;

	if (quiet(c->st) < 2000 || W->now < c->clear_at) {
		uint64_t t = W->now + 500;

		c->offer_at = c->offer_at ? (c->offer_at > t ? c->offer_at : t) : 0;
		c->piece_at = c->piece_at > t ? c->piece_at : t;
		return;
	}
	if (c->offer_at && c->offer_at <= W->now) {
		f[0] = 0xD2;
		f[1] = ++c->ctr;
		f[2] = 0;
		memcpy(f + 3, &c->id, 4);
		memcpy(f + 7, c->p->m, c->p->mlen);
		n = 7 + c->p->mlen;
		c->offer_at = 0;
	} else {
		for (i = 0; i < c->p->n && !(c->ask[i / 8] >> (i % 8) & 1); i++) {
		}
		if (i == c->p->n) {
			c->piece_at = 0;
			return;
		}
		place_piece(c->p, i, f, &n, ++c->ctr);
		c->ask[i / 8] &= (uint8_t)~(1 << (i % 8));
	}
	i = 2 + c->to.count * c->to.hs + n;
	if (i > 172) {
		bad(W, "companion: host frame of %u bytes", i);
	}
	c->host_max = i > c->host_max ? i : c->host_max;
	transmit(c->st, f, n, &c->to, false);
	a = airtime(n + c->to.count * c->to.hs);
	c->clear_at = W->now + (c->to.count + 1u) * (2 * a + 1000);
	if (f[0] == 0xD4) {
		c->piece_at = W->now + (uint64_t)((double)a * (c->to.count + 1) * 100 / c->duty);
	}
}

void companion_send(struct world *w, const uint8_t *f, uint32_t n, const struct route *to)
{
	W = w;
	if (2 + to->count * to->hs + n > 172) {
		bad(W, "companion: host frame of %u bytes", 2 + to->count * to->hs + n);
	}
	transmit(w->co.st, f, n, to, false);
}

/* ---- stock repeaters ---- */

static uint32_t fnv(const uint8_t *f, uint32_t n)
{
	uint32_t h = 2166136261u;

	while (n--) {
		h = (h ^ *f++) * 16777619u;
	}
	return h ? h : 1;
}

static bool seen(struct station *s, uint32_t h)
{
	for (int i = 0; i < 160; i++) {
		if (s->seen[i] == h) {
			return true;
		}
	}
	s->seen[s->seen_at++ % 160] = h;
	return false;
}

static void queue(struct station *s, const uint8_t *f, uint32_t n, const struct route *to, bool foreign)
{
	if (s->qt - s->qh == 16) {
		s->q_full++;
		return;
	}
	memcpy(s->q[s->qt % 16].f, f, n);
	s->q[s->qt % 16].n = n;
	s->q[s->qt % 16].to = *to;
	s->q[s->qt++ % 16].foreign = foreign;
	if (!s->send_at) {
		s->send_at = W->now + R(100, 1200);
	}
}

static void relay_hear(int i, const struct tx *x)
{
	struct station *s = &W->st[i];
	struct route to = x->to;

	if (!to.count || memcmp(to.h, s->hash, to.hs)) {
		return;
	}
	if (seen(s, fnv(x->f, x->n))) {
		s->dup_dropped++;
		return;
	}
	to.count--;
	memmove(to.h, to.h + to.hs, 8u - to.hs);
	queue(s, x->f, x->n, &to, false);
}

static void relay_send(int i)
{
	struct station *s = &W->st[i];

	s->send_at = 0;
	if (s->qh == s->qt || (i < W->n && !W->nd[i].on)) {
		s->qh = s->qt;
		return;
	}
	if (quiet(i) < 20) {
		s->send_at = W->now + R(100, 800);
		return;
	}
	transmit(i, s->q[s->qh % 16].f, s->q[s->qh % 16].n, &s->q[s->qh % 16].to, s->q[s->qh % 16].foreign);
	s->qh++;
	s->send_at = s->qh != s->qt ? s->tx_end + R(100, 1200) : 0;
}

/* ---- running ---- */

#define GUARD(n) (cur = (n), !setjmp(cut_jmp))

static void tick(struct node *n)
{
	uint32_t d;

	if (!GUARD(n)) {
		lost_power(n);
		return;
	}
	if (!n->m) {
		start_app(n);
	}
	if (n->m) {
		n->ticks++;
		d = meshfw_tick(n->m, W->now - n->boot_t);
		n->tick_at = W->now + (d ? d : 1);
	}
}

void deliver(struct world *w, int i, const uint8_t *f, uint32_t len)
{
	struct node *n = &w->nd[i];
	static uint8_t *copy;

	W = w;
	if (!n->on || !n->m) {
		return;
	}
	free(copy);
	copy = malloc(len ? len : 1);		/* exact size, so that ASan sees a read past the end */
	memcpy(copy, f, len);
	if (!GUARD(n)) {
		lost_power(n);
		return;
	}
	meshfw_on_frame(n->m, copy, len, w->now - n->boot_t);
	meshfw_evidence(n->m, MESHFW_EV_HEARD, w->now - n->boot_t);
	n->tick_at = w->now;
}

static void work(struct node *n)
{
	bool more;

	n->work_at = 0;
	if (!n->m) {
		return;
	}
	if (!GUARD(n)) {
		lost_power(n);
		return;
	}
	n->cost = 0;
	memset(n->scratch, (int)R(0, 255), sizeof(n->scratch));
	in_work = true;
	more = meshfw_work(n->m, n->scratch);
	in_work = false;
	n->steps++;
	n->longest = n->cost > n->longest ? n->cost : n->longest;
	n->work_at = more ? W->now + n->cost / 1000 + 5 : 0;
	if (!more) {
		n->tick_at = W->now + n->cost / 1000 + 5;
	}
}

/* one message in a while is a flood that this node repeats and somebody repeats after it */
static uint32_t flood(const struct node *n, double p)
{
	return n->beh[n->img] != NORELAY && U() < p ? MESHFW_EV_FLOOD : 0;
}

static bool overlap(uint64_t a0, uint64_t a1, uint64_t b0, uint64_t b1) { return a0 < b1 && b0 < a1; }

static void tx_done(struct tx *x)
{
	x->done = true;
	if (x->dead) {
		return;
	}
	for (int r = 0; r < W->ns; r++) {
		double p = W->loss + (x->src >= 0 ? W->link[x->src][r] : 0);
		bool hit = W->bg_t1 && overlap(x->t0, x->t1, W->bg_t0, W->bg_t1);

		if (r == x->src || p >= 1 ||
		    (r < W->n && (!W->nd[r].on || !W->nd[r].m || W->nd[r].boot_t > x->t0 || W->nd[r].beh[W->nd[r].img] == DEAF))) {
			continue;
		}
		for (int k = 0; k < NTX && !hit; k++) {
			const struct tx *y = &W->tx[k];

			hit = y != x && y->t1 && overlap(x->t0, x->t1, y->t0, y->t1) &&
			      (y->src == r || y->src < 0 || W->link[y->src][r] < 1);
		}
		if (hit) {
			W->collisions++;
			continue;
		}
		if (U() < p) {
			continue;
		}
		if (x->foreign) {
			if (r < W->n && W->nd[r].m) {
				cur = &W->nd[r];
				meshfw_evidence(cur->m, MESHFW_EV_HEARD | flood(cur, 0.01), W->now - cur->boot_t);
			}
			continue;
		}
		relay_hear(r, x);
		if (r < W->n) {
			deliver(W, r, x->f, x->n);
		} else if (r == W->co.st && !x->to.count) {
			co_hear(x->f, x->n);
		}
	}
}

static void watch(struct world *w)		/* holds at any time */
{
	int down = 0;

	for (int i = 0; i < w->n; i++) {
		down += w->nd[i].m && meshfw_in_trial(w->nd[i].m) && !w->nd[i].forced;
	}
	w->both_down += down > 1;
}

static void background(struct world *w)
{
	for (int k = 0; w->polite > 0 && k < NTX; k++) {
		if (w->tx[k].t1 > w->now && !w->tx[k].done && U() < w->polite) {
			w->bg_next = w->tx[k].t1 + R(50, 1000);
			return;
		}
	}
	w->bg_t0 = w->now;
	w->bg_t1 = w->now + R(300, 1000);
	w->bg_next = w->bg_t1 + expo(650 * (1 - w->bg) / w->bg);
	for (int i = 0; i < w->n; i++) {
		struct node *d = &w->nd[i];

		if (d->on && d->m && d->beh[d->img] != DEAF && U() < 0.1) {
			cur = d;
			meshfw_evidence(d->m, MESHFW_EV_HEARD | flood(d, 0.05), w->now - d->boot_t);
		}
	}
}

static void other_traffic(int i)		/* a stock repeater forwards somebody's message */
{
	struct station *s = &W->st[i];
	struct route none = {0};
	uint8_t f[120];

	for (unsigned k = 0; k < sizeof(f); k++) {
		f[k] = (uint8_t)rnd64();
	}
	seen(s, fnv(f, sizeof(f)));
	queue(s, f, R(20, 120), &none, true);
	s->other_at = W->now + expo(1000 / s->other);
}

void world_run(struct world *w, uint64_t until)
{
	W = w;
	for (;;) {
		uint64_t t = until;
		int who = -1, what = 0;
		struct tx *x = NULL;
		struct node *n;

#define EV(at, k, i) do { if ((at) && (at) < t) { t = (at); what = (k); who = (i); } } while (0)
		for (int i = 0; i < w->n; i++) {
			n = &w->nd[i];
			if (!n->on) {
				EV(n->boot_at, 1, i);
				continue;
			}
			EV(n->reset_at, 2, i);
			EV(n->wd_at, 2, i);
			EV(n->tick_at, 3, i);
			EV(n->work_at, 4, i);
			EV(n->ev_at, 5, i);
		}
		for (int i = 0; i < w->ns; i++) {
			struct station *s = &w->st[i];

			if (s->other > 0 && !s->other_at) {
				s->other_at = w->now + expo(1000 / s->other);
			}
			EV(s->other_at, 8, i);
			EV(s->send_at, 9, i);
		}
		if (w->co.st >= 0 && !w->co.gone) {
			EV(w->co.offer_at, 10, 0);
			EV(w->co.piece_at, 10, 0);
		}
		for (int k = 0; k < NTX; k++) {
			if (w->tx[k].t1 && !w->tx[k].done && w->tx[k].t1 < t) {
				t = w->tx[k].t1;
				what = 6;
				x = &w->tx[k];
			}
		}
		if (w->bg > 0) {
			if (!w->bg_next) {
				w->bg_next = w->now + 1;
			}
			EV(w->bg_next, 7, 0);
		}
		if (!what) {
			w->now = until > w->now ? until : w->now;
			return;
		}
		w->now = t > w->now ? t : w->now;
		n = who >= 0 && who < w->n ? &w->nd[who] : NULL;
		switch (what) {
		case 1: boot(n); break;
		case 2: power_off(w, n, 1); break;
		case 3: tick(n); break;
		case 4: work(n); break;
		case 5:
			n->ev_at = 0;
			if (n->m && n->beh[n->img] != DEAF) {
				cur = n;
				meshfw_evidence(n->m, n->ev_bits, w->now - n->boot_t);
				n->tick_at = w->now;
			}
			break;
		case 6: tx_done(x); break;
		case 7: background(w); break;
		case 8: other_traffic(who); break;
		case 9: relay_send(who); break;
		default: co_step(); break;
		}
		watch(w);
	}
}

static const char *const STATES[] = {"off", "restarting", "going back", "trial", "installing", "paused", "loading", "asking",
				     "getting", "ready", "building", "holding", "idle"};
bool is(const char *r, const char *state)
{
	size_t n = strlen(state);

	return !strncmp(r, state, n) && r[n] == ':' && r[n + 1] == ' ';
}
bool cli_ok(struct world *w, const char *r)
{
	size_t n = strnlen(r, MESHFW_REPLY);
	bool ok = false;

	for (unsigned i = 0; i < sizeof(STATES) / sizeof(STATES[0]); i++) {
		ok |= is(r, STATES[i]);
	}
	if (!ok || n >= MESHFW_REPLY || n < 8) {
		bad(w, "reply does not start with a state, or has a bad length (%zu): %.150s", n, r);
		return false;
	}
	for (size_t i = 0; i < n; i++) {
		if (r[i] < 32 || r[i] > 126) {
			bad(w, "reply holds byte %02x", (uint8_t)r[i]);
			return false;
		}
	}
	return true;
}

/* "fw get 1.19.1" or "fw update 1.19.1", with or without more words: puts the fingerprint behind the version */
static void add_order(char *line, size_t cap)
{
	unsigned a, b, c, r = 0;
	int at = 0, n = 0;
	uint32_t ver, k = 0;
	char rest[1024], word[8];
	uint8_t none[ZOTA_ID] = {0xEE};

	if (sscanf(line, "fw %7s %n", word, &at) != 1 || (strcmp(word, "get") && strcmp(word, "update")) ||
	    sscanf(line + at, "%3u.%3u.%3u%n", &a, &b, &c, &n) != 3) {
		return;
	}
	at += n;
	n = 0;
	if (line[at] == '-' && sscanf(line + at, "-%3u%n", &r, &n) == 1) {
		at += n;
	}
	if (line[at] && line[at] != ' ') {
		return;
	}
	ver = a << 24 | b << 16 | c << 8 | r;
	while (orders[k].ver && orders[k].ver != ver) {
		k++;
	}
	snprintf(rest, sizeof(rest), "%s", line + at);
	at += snprintf(line + at, cap - (size_t)at, " ");
	for (int i = 0; i < (int)ZOTA_ID; i++) {
		at += snprintf(line + at, cap - (size_t)at, "%02x", orders[k].ver ? orders[k].fp[i] : none[i]);
	}
	snprintf(line + at, cap - (size_t)at, "%s", rest);
}

const char *cli(struct world *w, int i, bool usb, const char *fmt, ...)
{
	static char out[4][MESHFW_REPLY + 1], line[1024], *heap;
	static int at;
	struct node *n = &w->nd[i];
	char *r = out[at++ & 3];
	va_list a;

	W = w;
	va_start(a, fmt);
	vsnprintf(line, sizeof(line), fmt, a);
	va_end(a);
	if (!n->on || !n->m) {
		return "";			/* nobody answers */
	}
	free(heap);
	heap = malloc(MESHFW_REPLY);
	memset(heap, 0x7f, MESHFW_REPLY);
	if (!plain_cli) {
		add_order(line, sizeof(line));
	}
	if (!GUARD(n)) {
		lost_power(n);
		return "";
	}
	if (!meshfw_cli(n->m, line, usb, heap, w->now - n->boot_t)) {
		return "not ours";
	}
	memcpy(r, heap, MESHFW_REPLY);
	r[MESHFW_REPLY] = 0;
	cli_ok(w, r);
	n->tick_at = w->now;
	if (verbose) {
		printf("%9.2f h  node %d  %-28.28s -> %s\n", (double)w->now / 3.6e6, i, line, r);
	}
	return r;
}

bool load_usb(struct world *w, int i, const struct pkg *p)
{
	uint32_t at = 0, next, k;
	char hex[2 * 64 + 1];

	for (int guard = 0; guard < 20000; guard++) {
		const char *r, *q;

		k = p->len - at < 64 ? p->len - at : 64;
		hex[0] = 0;
		for (uint32_t j = 0; j < k; j++) {
			sprintf(hex + 2 * j, "%02x", p->f[at + j]);
		}
		r = cli(w, i, true, "fw load %u %s", at, hex);
		if (strstr(r, ": loaded, ")) {
			return true;
		}
		if (!*r || strstr(r, "not now")) {
			world_run(w, w->now + 5 * SEC);
			at = 0;
			continue;
		}
		q = strstr(r, ": at ");
		if (!q) {
			return false;
		}
		next = (uint32_t)atoi(q + 5);
		if (next == at) {
			world_run(w, w->now + 200);
		}
		at = next;
	}
	return false;
}

/* after a run: a complete known image, identity kept */
void world_check(struct world *w)
{
	W = w;
	for (int i = 0; i < w->n; i++) {
		struct node *n = &w->nd[i];
		int k;

		if (n->ticks > 20000 + w->now / 2000) {
			bad(w, "node %d: %u ticks in %.0f h, the core spins", i, n->ticks, (double)w->now / 3.6e6);
		}
		cur = n;
		k = which(n, SLOT_A(&G));
		if (k < 0) {
			bad(w, "node %d ends without a complete known image", i);
		} else if (k < n->start_img) {
			bad(w, "node %d ends below its first release", i);
		} else if (n->beh[k] != IDLOSS && n->on && n->m && memcmp(n->id, n->orig, 32)) {
			bad(w, "node %d lost its identity", i);
		}
	}
}
