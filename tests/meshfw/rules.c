/* SPDX-License-Identifier: MIT
 * One test per rule of the design, by its name there. Frames are written out by hand from PROTOCOL.md, not with the core's code. */
#include "meshfw_priv.h"
#include "world.h"

static struct world w;
static struct pkg A, B, B2, BIG, FOREIGN;	/* 1.18.3 to 1.19.0; 1.19.0 to 1.19.1; ...; not the one ordered as 1.19.1 */
static struct { int src; uint8_t f[200]; uint32_t n; uint64_t t; } heard[4000];
static unsigned nheard;

static void sniff(struct world *x, int src, const uint8_t *f, uint32_t n)
{
	if (nheard < 4000) {
		heard[nheard].src = src;
		heard[nheard].t = x->now;
		heard[nheard].n = n;
		memcpy(heard[nheard++].f, f, n);
	}
}
static unsigned count(int src, uint8_t type)
{
	unsigned c = 0;

	for (unsigned i = 0; i < nheard; i++) {
		c += heard[i].src == src && heard[i].f[0] == type;
	}
	return c;
}
static const uint8_t *last(int src, uint8_t type, uint32_t *n)
{
	for (unsigned i = nheard; i-- > 0;) {
		if (heard[i].src == src && heard[i].f[0] == type) {
			if (n) {
				*n = heard[i].n;
			}
			return heard[i].f;
		}
	}
	return (const uint8_t *)"\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0";
}

#define CHECK(c) do { if (!(c)) bad(&w, "line %d: %s", __LINE__, #c); } while (0)
#define HAS(r, s) do { const char *r_ = (r); if (!strstr(r_, s)) bad(&w, "line %d: \"%s\" not in: %s", __LINE__, s, r_); } while (0)
#define IS(r, s) do { const char *r_ = (r); if (!is(r_, s)) bad(&w, "line %d: state is not %s: %s", __LINE__, s, r_); } while (0)
#define RUN(ms) world_run(&w, w.now + (ms))
#define FW(i) cli(&w, i, true, "fw")

static void fresh(int n, int im)
{
	int im_[MAXN] = {im, im, im, im, im, im};

	world_init(&w, n, im_);
	w.sniff = sniff;
	nheard = 0;
	RUN(20 * SEC);
}

static uint32_t offer(uint8_t *f, const struct pkg *p, uint32_t holder)
{
	f[0] = 0xD2;
	f[1] = (uint8_t)R(0, 256);
	f[2] = 0;
	memcpy(f + 3, &holder, 4);
	memcpy(f + 7, p->m, p->mlen);
	return 7 + p->mlen;
}
static uint32_t want(uint8_t *f, const struct pkg *p, uint32_t holder, uint32_t asker, const uint8_t *path, const uint8_t *bits, uint32_t nb)
{
	uint32_t k = path ? 1 + (path[0] & 63) * ((path[0] >> 6) + 1) : 1;

	f[0] = 0xD3;
	f[1] = (uint8_t)R(0, 256);
	f[2] = 0;
	memcpy(f + 3, &p->id, 4);
	memcpy(f + 7, &holder, 4);
	memcpy(f + 11, &asker, 4);
	f[15] = 0;
	if (path) {
		memcpy(f + 15, path, k);
	}
	memcpy(f + 15 + k, bits, nb);
	return 15 + k + nb;
}
static uint32_t query(uint8_t *f, const struct pkg *p, uint32_t asker)
{
	f[0] = 0xD1;
	f[1] = (uint8_t)R(0, 256);
	f[2] = 0;
	memcpy(f + 3, &asker, 4);
	memcpy(f + 7, p->m + 3, 8);
	memcpy(f + 15, p->m + 49, 4);
	f[19] = 0;
	return 20;
}
static uint32_t all(const struct pkg *p, uint8_t *bits)
{
	memset(bits, 0, 128);
	for (uint32_t i = 0; i < p->n; i++) {
		bits[i / 8] |= (uint8_t)(1 << (i % 8));
	}
	return (p->n + 7) / 8;
}
static void give(int i, const struct pkg *p, uint32_t from, uint32_t to)
{
	uint8_t f[200];
	uint32_t n;

	for (uint32_t k = from; k < to; k++) {
		place_piece(p, k, f, &n, (uint8_t)k);
		deliver(&w, i, f, n);
		RUN(50);
	}
}
static void hand_offer(int i, const struct pkg *p, uint32_t holder)
{
	uint8_t f[200];
	uint32_t n = offer(f, p, holder);

	deliver(&w, i, f, n);
	RUN(12 * SEC);
}
static unsigned pieces(int i)			/* "n/m pieces" of the status line */
{
	const char *r = FW(i), *q = strchr(r, '/');

	if (!q) {
		return 0;
	}
	while (q > r && q[-1] >= '0' && q[-1] <= '9') {
		q--;
	}
	return (unsigned)atoi(q);
}
static void evidence(int i)			/* what a day of normal traffic gives */
{
	if (w.nd[i].m) {
		meshfw_evidence(w.nd[i].m, MESHFW_EV_ALL, w.now - w.nd[i].boot_t);
	}
}
static void ready(int i, const struct pkg *p)
{
	uint32_t v = p->m[52] * 65536u + p->m[51] * 256u + p->m[50];

	cli(&w, i, true, "fw get %u.%u.%u", v >> 16, v >> 8 & 255, v & 255);
	hand_offer(i, p, 77);
	give(i, p, 0, p->n);
	RUN(2 * MIN);
	evidence(i);
}
static void reboot(int i) { power_off(&w, &w.nd[i], 1000); RUN(60 * SEC); }
static void trial_on(int i, const struct pkg *p)	/* install and boot the new release */
{
	ready(i, p);
	w.bg = 0.05;
	HAS(cli(&w, i, true, "fw install 1.19.%d", p == &A ? 0 : 1), "installing: ");
	RUN(12 * MIN);
	IS(FW(i), "trial");
}

/* ---- the tests ---- */

static void F1_new_manifest_starts_empty(void)
{
	fresh(1, V1190);
	cli(&w, 0, true, "fw get 1.19.1");
	hand_offer(0, &B, 77);
	give(0, &B, 0, 20);
	CHECK(pieces(0) == 20);
	cli(&w, 0, true, "fw drop");
	RUN(5 * SEC);
	cli(&w, 0, true, "fw get 1.19.2");
	hand_offer(0, &B2, 77);			/* the same patch under another version: all bytes equal, all tags equal */
	CHECK(pieces(0) == 0);
	give(0, &B, 0, 20);			/* pieces that name the other package */
	CHECK(pieces(0) == 0);
	give(0, &B2, 0, 3);
	CHECK(pieces(0) == 3);
}

static void F2_no_piece_counts_without_its_data(void)
{
	for (int cut = 0; cut < 120; cut += 3) {
		uint8_t f[200];
		uint32_t n;
		unsigned k;

		fresh(1, V1190);
		cli(&w, 0, true, "fw get 1.19.1");
		hand_offer(0, &B, 77);
		w.nd[0].cut_cat = C_STORE;
		w.nd[0].cut_n = cut;
		give(0, &B, 0, 4);
		RUN(2 * HOUR);
		k = pieces(0);
		CHECK(k <= 4 && (k == 4 || w.nd[0].cuts == 1));
		for (uint32_t i = 0; i < k && k < 4; i++) {
			place_piece(&B, i, f, &n, 0);
			CHECK(!memcmp(flash_at(&w.nd[0], MESHFW_STORE, PAGE + i * ZOTA_CHUNK), f + 8, n - 8));
		}
		give(0, &B, 0, B.n);
		RUN(2 * MIN);
		IS(FW(0), "ready");
	}
}

static void F3_only_the_bad_piece_is_dropped(void)
{
	uint32_t *p;

	fresh(1, V1190);
	cli(&w, 0, true, "fw get 1.19.1");
	hand_offer(0, &B, 77);
	give(0, &B, 0, 40);
	p = flash_at(&w.nd[0], MESHFW_STORE, PAGE + 10 * ZOTA_CHUNK);
	p[5] &= p[5] - 1;			/* one bit fell to 0 */
	reboot(0);
	CHECK(pieces(0) == 39);
	give(0, &B, 0, B.n);
	RUN(2 * MIN);
	IS(FW(0), "ready");
	/* the same in a complete package: the check before the rebuild finds it */
	fresh(1, V1190);
	cli(&w, 0, true, "fw get 1.19.1");
	hand_offer(0, &B, 77);
	give(0, &B, 0, B.n - 1);
	p = flash_at(&w.nd[0], MESHFW_STORE, PAGE + 12 * ZOTA_CHUNK);
	p[7] &= p[7] - 1;
	give(0, &B, B.n - 1, B.n);
	RUN(MIN);
	IS(FW(0), "getting");
	CHECK(pieces(0) == B.n - 1);
}

static void F4_rebuilt_image_is_hashed_from_flash(void)
{
	uint32_t *p;

	fresh(1, V1190);
	ready(0, &B);
	IS(FW(0), "ready");
	p = flash_at(&w.nd[0], MESHFW_STAGE, 100000);
	p[0] &= p[0] - 1;
	w.bg = 0.05;
	cli(&w, 0, true, "fw install 1.19.1");
	RUN(8 * MIN);				/* p_arm would report a wrong image */
	CHECK(w.nd[0].trials == 0);
	IS(FW(0), "ready");			/* rebuilt in the meantime */
	cli(&w, 0, true, "fw install 1.19.1");
	RUN(12 * MIN);
	IS(FW(0), "trial");
}

static void F5_F6_slot_b_is_untouched_during_a_trial(void)
{
	uint8_t f[200];
	uint32_t n;

	fresh(2, V1183);
	trial_on(0, &A);
	w.nd[0].cost = 0;
	n = offer(f, &B, 78);			/* the next release, for the build now on trial */
	for (int i = 0; i < 5; i++) {
		deliver(&w, 0, f, n);
		RUN(15 * SEC);
	}
	give(0, &B, 0, 10);
	HAS(cli(&w, 0, true, "fw get 1.19.1"), "refused");
	HAS(cli(&w, 0, true, "fw drop"), "refused");
	HAS(cli(&w, 0, true, "fw load 0 00"), "refused");
	IS(FW(0), "trial");
	uint32_t *p = flash_at(&w.nd[0], MESHFW_STORE, PAGE + 5 * ZOTA_CHUNK);

	p[3] &= p[3] - 1;			/* a piece rots: the scan after a restart may look, not clean up */
	reboot(0);
	IS(FW(0), "trial");
	HAS(cli(&w, 0, true, "fw back"), "going back: ");
	RUN(2 * MIN);
	CHECK(w.nd[0].img == V1183);
}

static void F5_way_back_is_given_up_before_it_is_overwritten(void)
{
	fresh(2, V1183);
	trial_on(0, &A);
	cli(&w, 0, true, "fw keep 1.19.0");
	RUN(MIN);
	cli(&w, 0, true, "fw drop");
	RUN(5 * SEC);
	ready(0, &B);				/* rebuilt where the old image was */
	HAS(cli(&w, 0, true, "fw back"), "refused, no older release");
	reboot(0);
	HAS(cli(&w, 0, true, "fw back"), "refused, no older release");
}

static void blocked_frames_do_not_make_it_spin(void)
{
	unsigned t;

	fresh(1, V1190);
	cli(&w, 0, true, "fw get 1.19.1");
	hand_offer(0, &B, 77);
	RUN(30 * MIN);
	w.bg = 0.97;				/* a WANT is due soon and may not go out */
	t = w.nd[0].ticks;
	RUN(2 * HOUR);
	CHECK(w.nd[0].ticks - t < 2000);
}

static void budget_counts_every_hop(void)
{
	uint8_t f[200], bits[128];
	uint32_t id, nb = all(&B, bits);

	fresh(1, V1191);
	w.nd[0].duty = 1;
	cli(&w, 0, true, "set fw.duty 1");
	CHECK(load_usb(&w, 0, &B));
	RUN(HOUR);
	deliver(&w, 0, f, query(f, &B, 5));
	RUN(MIN);
	memcpy(&id, last(0, 0xD2, NULL) + 3, 4);
	RUN(HOUR);
	nheard = 0;
	deliver(&w, 0, f, want(f, &B, id, 5, (const uint8_t *)"\x03\x31\x32\x33", bits, nb));
	RUN(5 * HOUR);
	CHECK(count(0, 0xD4) >= 30 && count(0, 0xD4) <= 40);	/* 4 x 1.1 s at 1 %: one in 7 to 8 min; the world's send() adds it up too */
}

static void F10_failed_release_is_refused_until_higher_or_force(void)
{
	fresh(2, V1190);
	w.nd[0].beh[V1191] = NORELAY;
	ready(0, &B);
	w.bg = 0.05;
	RUN(3 * HOUR);
	cli(&w, 0, true, "fw install 1.19.1");
	RUN(71 * HOUR);
	IS(FW(0), "trial");
	RUN(2 * HOUR);
	CHECK(w.nd[0].img == V1190 && w.nd[0].confirms == 0);
	HAS(cli(&w, 0, true, "fw log"), "no relay proof, 1.19.1");
	HAS(cli(&w, 0, true, "fw get 1.19.1"), "refused, 1.19.1 failed its health check");
	reboot(0);
	HAS(cli(&w, 0, true, "fw get 1.19.1"), "refused");
	CHECK(!strstr(cli(&w, 0, true, "fw get 1.19.2"), "refused"));
	CHECK(!strstr(cli(&w, 0, true, "fw get 1.19.1 force"), "refused"));
	RUN(2 * MIN);
	IS(FW(0), "ready");			/* F21: from the package kept here */
}

static void F10_failed_release_is_not_served(void)
{
	uint8_t f[200];

	fresh(2, V1190);
	w.nd[0].beh[V1191] = NORELAY;
	ready(0, &B);
	w.bg = 0.05;
	RUN(3 * HOUR);
	cli(&w, 0, true, "fw install 1.19.1");
	RUN(74 * HOUR);
	CHECK(w.nd[0].img == V1190);
	nheard = 0;
	deliver(&w, 0, f, query(f, &B, 5));
	RUN(5 * MIN);
	CHECK(count(0, 0xD2) == 0);
}

static void F11_everything_is_checked_again_when_arming(void)
{
	static struct pkg p;

	make_pkg(&p, V1190, V1191, "b.mdz", VER(1, 19, 2), 0, 0, product);
	fresh(1, V1190);
	ready(0, &B);
	w.bg = 0.05;
	IS(FW(0), "ready");
	w.nd[0].preflight_bad = true;
	HAS(cli(&w, 0, true, "fw install 1.19.1"), "refused");
	w.nd[0].preflight_bad = false;
	cli(&w, 0, true, "fw install 1.19.1");
	RUN(10 * SEC);
	w.nd[0].preflight_bad = true;
	RUN(12 * MIN);
	CHECK(w.nd[0].trials == 0);
	HAS(FW(0), "loader or bootloader not fit");
}

static void F12_install_names_the_version(void)
{
	fresh(1, V1190);
	ready(0, &B);
	HAS(cli(&w, 0, true, "fw install"), "ready: use ");
	HAS(cli(&w, 0, true, "fw install 1.19.2"), "ready: refused");
	HAS(cli(&w, 0, true, "fw install 1.19"), "ready: use ");
	HAS(cli(&w, 0, true, "fw install 1.19.1 now"), "ready: use ");
}

/* a release for a chip whose patch format this decoder lacks */
static void unknown_patch_format(void)
{
	static struct pkg x;

	make_pkg(&x, V1190, V1191, "format3.mdz", VER(1, 19, 1), 0, 0, product);
	fresh(1, V1190);
	cli(&w, 0, true, "fw get 1.19.1");
	hand_offer(0, &x, 77);
	IS(FW(0), "asking");
	HAS(FW(0), "in a patch format this node does not know");
	cli(&w, 0, true, "fw drop");
	CHECK(!load_usb(&w, 0, &x));
}

static void F18_only_the_package_that_was_ordered(void)
{
	uint8_t f[200];
	uint32_t n;
	static struct pkg x;

	fresh(1, V1190);
	cli(&w, 0, true, "fw get 1.19.1");
	hand_offer(0, &B, 77);
	give(0, &B, 0, 20);
	n = offer(f, &FOREIGN, 9);
	deliver(&w, 0, f, n);
	RUN(20 * SEC);
	n = offer(f, &B2, 9);			/* a higher version that nobody ordered */
	deliver(&w, 0, f, n);
	RUN(20 * SEC);
	CHECK(pieces(0) == 20);
	/* and another one never starts anything */
	fresh(1, V1190);
	cli(&w, 0, true, "fw get 1.19.1");
	hand_offer(0, &FOREIGN, 77);
	IS(FW(0), "asking");
	HAS(FW(0), "had another fingerprint");
	x = B;
	x.m = x.f + 1;
	x.m[x.mlen - 1] ^= 1;
	hand_offer(0, &x, 77);
	HAS(FW(0), "had another fingerprint");
	CHECK(count(0, 0xD3) == 0);
	/* the whole fingerprint counts: one that differs in its last digit only */
	plain_cli = true;
	char line[100];
	int at = sprintf(line, "fw get 1.19.1 ");

	for (int i = 0; i < 16; i++) {
		at += sprintf(line + at, "%02x", B.fp[i] ^ (i == 15));
	}
	HAS(cli(&w, 0, true, "%s", line), "asking: ");
	hand_offer(0, &B, 77);
	HAS(FW(0), "had another fingerprint");
	line[at - 1] = 0;
	HAS(cli(&w, 0, true, "%s", line), "use fw get");	/* cut short */
	HAS(cli(&w, 0, true, "fw get 1.19.1"), "use fw get");	/* or missing */
	HAS(cli(&w, 0, true, "fw update 1.19.1 via 12"), "use fw update");
}

/* The package at hand is another one of the same version: it does not pass for the one ordered. */
static void a_loaded_package_needs_its_own_order(void)
{
	fresh(1, V1190);
	CHECK(load_usb(&w, 0, &FOREIGN));
	RUN(MIN);
	HAS(cli(&w, 0, false, "fw update 1.19.1"), "fw drop first");
	order_means(&FOREIGN);
	IS(cli(&w, 0, false, "fw update 1.19.1"), "building");
	RUN(3 * MIN);
	evidence(0);
	w.bg = 0.05;
	RUN(45 * MIN);
	IS(FW(0), "trial");
}

static void ids(void)
{
	char want_[80];
	int at = 0;

	fresh(1, V1190);
	HAS(cli(&w, 0, false, "fw id"), "idle: runs 1.19.0, board ");
	at = sprintf(want_, "build %02x%02x%02x%02x", img[V1190].sha[0], img[V1190].sha[1], img[V1190].sha[2], img[V1190].sha[3]);
	HAS(cli(&w, 0, false, "fw id"), want_);
	CHECK(load_usb(&w, 0, &B));
	at += sprintf(want_ + at, ", package 1.19.1 ");
	for (int i = 0; i < 16; i++) {
		at += sprintf(want_ + at, "%02x", B.fp[i]);
	}
	HAS(cli(&w, 0, false, "fw id"), want_);
}

/* 1.19.1 stores its settings in a way that 1.19.0 cannot read. */
static void going_back_over_a_settings_change(void)
{
	static struct pkg p;

	img[V1191].settings = 2;
	make_pkg(&p, V1190, V1191, "b.mdz", VER(1, 19, 1), 0, 0, product);
	fresh(2, V1190);
	trial_on(0, &p);
	CHECK(w.nd[0].next_settings == 2);
	HAS(cli(&w, 0, true, "fw back"), "to 1.19.0");		/* in a trial: always */
	RUN(3 * MIN);
	CHECK(w.nd[0].img == V1190);
	trial_on(0, &p);
	cli(&w, 0, true, "fw keep 1.19.1");
	RUN(HOUR);
	reboot(0);
	HAS(cli(&w, 0, true, "fw back"), "refused, 1.19.0 cannot read the settings of 1.19.1");
	HAS(cli(&w, 0, true, "fw back now"), "use fw back");
	HAS(cli(&w, 0, true, "fw back force"), "to 1.19.0");
	CHECK(w.nd[0].next_settings == 1);
	RUN(3 * MIN);
	CHECK(w.nd[0].img == V1190);
	HAS(cli(&w, 0, true, "fw back"), "to 1.19.1");		/* the newer one reads both */
	CHECK(w.nd[0].next_settings == 2);
	RUN(3 * MIN);
	CHECK(w.nd[0].img == V1191);
	HAS(cli(&w, 0, true, "fw back"), "refused, 1.19.0 cannot read");
	img[V1191].settings = 1;
}

static void F19_every_piece_is_checked(void)
{
	uint8_t f[200];
	uint32_t n;

	fresh(1, V1190);
	cli(&w, 0, true, "fw get 1.19.1");
	hand_offer(0, &B, 77);
	for (uint32_t k = 0; k < B.n; k++) {
		place_piece(&B, k, f, &n, 1);
		f[8 + R(0, n - 8)] ^= (uint8_t)(1 << R(0, 8));
		deliver(&w, 0, f, n);
		CHECK(pieces(0) == k);
		place_piece(&B, k, f, &n, 1);
		f[2] ^= 1;				/* another package */
		deliver(&w, 0, f, n);
		place_piece(&B, k, f, &n, 1);
		f[6] ^= 1;				/* another place */
		deliver(&w, 0, f, n);
		CHECK(pieces(0) <= k + 1);
		give(0, &B, k, k + 1);
	}
	RUN(2 * MIN);
	IS(FW(0), "ready");
}

static void F21_package_is_kept_and_served_after_installing(void)
{
	uint8_t f[200];

	fresh(2, V1190);
	trial_on(0, &B);
	HAS(cli(&w, 0, true, "fw keep 1.19.1"), "is kept");
	reboot(0);
	IS(FW(0), "holding");
	RUN(HOUR);
	nheard = 0;
	deliver(&w, 0, f, query(f, &B, 5));
	RUN(MIN);
	CHECK(count(0, 0xD2) == 1);
	CHECK(!memcmp(last(0, 0xD2, NULL) + 7, B.m, B.mlen));
}

static void F22_silent_holder_is_changed(void)
{
	fresh(1, V1190);
	cli(&w, 0, true, "fw get 1.19.1");
	hand_offer(0, &B, 77);
	RUN(4 * HOUR);
	CHECK(count(0, 0xD3) >= 3 && count(0, 0xD3) < 20);	/* with growing waits */
	CHECK(count(0, 0xD1) >= 2);
	hand_offer(0, &B, 0x11223344);
	RUN(MIN);
	CHECK(!memcmp(last(0, 0xD3, NULL) + 7, "\x44\x33\x22\x11", 4));
}

static void F24_no_two_frames_are_equal(void)
{
	fresh(1, V1190);
	cli(&w, 0, true, "fw get 1.19.1");
	RUN(100 * HOUR);
	CHECK(count(0, 0xD1) > 15);
	for (unsigned i = 0; i < nheard; i++) {
		for (unsigned j = i > 160 ? i - 160 : 0; j < i; j++) {
			CHECK(heard[i].n != heard[j].n || memcmp(heard[i].f, heard[j].f, heard[i].n));
		}
	}
}

static void P1_4_trial_is_announced_and_blocks_neighbours(void)
{
	static const uint8_t ask[] = {0xD5, 1, 2, 9, 9, 9, 0xF9}, end[] = {0xD5, 2, 4, 9, 9, 9, 9}, on[] = {0xD5, 3, 1, 9, 9, 9, 9};

	fresh(2, V1190);
	ready(1, &B);
	nheard = 0;
	trial_on(0, &B);
	CHECK(count(0, 0xD5) >= 3);				/* two questions, one announcement */
	CHECK(last(0, 0xD5, NULL)[2] == 1);
	HAS(cli(&w, 1, true, "fw install 1.19.1"), "installing or in a trial");
	deliver(&w, 0, ask, sizeof(ask));
	nheard = 0;
	RUN(MIN);
	CHECK(count(0, 0xD5) == 1 && last(0, 0xD5, NULL)[2] == 1);	/* it objects */
	nheard = 0;
	cli(&w, 0, true, "fw keep 1.19.1");
	RUN(MIN);
	CHECK(count(0, 0xD5) >= 1 && last(0, 0xD5, NULL)[2] == 4);
	HAS(cli(&w, 1, true, "fw install 1.19.1"), "installing: ");
	RUN(3 * SEC);
	deliver(&w, 1, on, sizeof(on));				/* somebody else is: stop */
	HAS(FW(1), "a neighbour is in a trial");
	HAS(cli(&w, 1, true, "fw install 1.19.1"), "refused");
	deliver(&w, 1, end, sizeof(end));
	HAS(cli(&w, 1, true, "fw install 1.19.1"), "installing: ");
	RUN(12 * MIN);
	IS(FW(1), "trial");
}

static void P1_4_neighbour_block_expires_and_yields_to_force(void)
{
	static const uint8_t on[] = {0xD5, 3, 1, 9, 9, 9, 9};

	fresh(1, V1190);
	ready(0, &B);
	w.bg = 0.05;
	deliver(&w, 0, on, sizeof(on));
	HAS(cli(&w, 0, true, "fw install 1.19.1"), "refused");
	RUN(74 * HOUR);
	HAS(cli(&w, 0, true, "fw install 1.19.1"), "installing: ");
	fresh(1, V1190);
	ready(0, &B);
	deliver(&w, 0, on, sizeof(on));
	HAS(cli(&w, 0, true, "fw install 1.19.1 force"), "installing: ");
}

/* One command over the air, nothing else: fetched, rebuilt, installed, kept after the trial. */
static void update_does_everything(void)
{
	fresh(2, V1190);
	load_usb(&w, 1, &B);
	w.bg = 0.05;
	HAS(cli(&w, 0, false, "fw update 1.19.1"), "installs by itself");
	reboot(0);				/* the order survives a restart */
	RUN(30 * HOUR);
	CHECK(w.nd[0].img == V1191 && w.nd[0].confirms == 1);
	IS(FW(0), "holding");
}

static void update_waits_for_a_neighbour(void)
{
	const uint8_t on[] = {0xD5, 9, 1, 1, 2, 3, 4}, end[] = {0xD5, 10, 4, 1, 2, 3, 4};

	fresh(2, V1190);
	load_usb(&w, 1, &B);
	w.bg = 0.05;
	deliver(&w, 0, on, sizeof(on));
	cli(&w, 0, false, "fw update 1.19.1");
	for (int h = 0; h < 10; h++) {		/* it says so every hour */
		deliver(&w, 0, on, sizeof(on));
		RUN(2 * HOUR);
	}
	CHECK(w.nd[0].trials == 0);
	HAS(FW(0), "waiting: a neighbour");
	deliver(&w, 0, end, sizeof(end));
	RUN(HOUR);
	IS(FW(0), "trial");
}

static void drop_cancels_until_the_restart(void)
{
	fresh(2, V1190);
	ready(0, &B);
	w.bg = 0.05;
	IS(cli(&w, 0, true, "fw install 1.19.1"), "installing");
	RUN(10 * SEC);
	IS(cli(&w, 0, false, "fw drop"), "idle");
	RUN(48 * HOUR);
	CHECK(w.nd[0].trials == 0 && w.nd[0].img == V1190);
}

/* The last order counts, until the node is about to restart. */
static void a_new_update_replaces_the_old(void)
{
	static struct pkg C;

	make_pkg(&C, V1190, V1191, "b.mdz", VER(1, 19, 2), 0, 0, product);
	fresh(1, V1190);
	cli(&w, 0, false, "fw update 1.19.1");
	hand_offer(0, &B, 77);
	give(0, &B, 0, 20);
	CHECK(pieces(0) == 20);
	IS(cli(&w, 0, false, "fw update 1.19.2"), "asking");
	RUN(15 * SEC);
	hand_offer(0, &C, 77);
	RUN(15 * SEC);
	CHECK(pieces(0) == 0);			/* pieces of another patch are of no use */
	give(0, &B, 0, B.n);			/* the old sender is still at it */
	CHECK(pieces(0) == 0);
	give(0, &C, 0, C.n);
	RUN(5 * MIN);
	HAS(FW(0), "installing: 1.19.2");
	fresh(1, V1190);			/* the same version, but another package */
	order_means(&FOREIGN);
	cli(&w, 0, false, "fw get 1.19.1");
	hand_offer(0, &FOREIGN, 77);
	give(0, &FOREIGN, 0, 20);
	order_means(&B);
	IS(cli(&w, 0, false, "fw get 1.19.1"), "asking");
	hand_offer(0, &B, 77);
	CHECK(pieces(0) == 0);
	fresh(1, V1190);			/* in a trial: first decide about that one */
	trial_on(0, &B);
	HAS(cli(&w, 0, false, "fw update 1.19.2"), "refused until this is over");
}

static void get_installs_nothing(void)
{
	fresh(2, V1190);
	load_usb(&w, 1, &B);
	w.bg = 0.05;
	cli(&w, 0, false, "fw get 1.19.1");
	RUN(48 * HOUR);
	CHECK(w.nd[0].trials == 0);
	HAS(FW(0), "type fw install 1.19.1");
	cli(&w, 0, false, "fw update 1.19.1");
	cli(&w, 0, false, "fw drop");
	RUN(48 * HOUR);
	CHECK(w.nd[0].trials == 0);
}

static void P1_7_usb_lock(void)
{
	fresh(1, V1190);
	HAS(cli(&w, 0, false, "set fw.lock usb"), "lock usb");
	HAS(cli(&w, 0, false, "fw get 1.19.1"), "refused, fw.lock");
	HAS(cli(&w, 0, false, "set fw.lock off"), "refused");
	reboot(0);
	HAS(cli(&w, 0, false, "get fw.lock"), "lock usb");
	ready(0, &B);
	IS(FW(0), "ready");
	HAS(cli(&w, 0, false, "fw install 1.19.1"), "refused, fw.lock");
	HAS(cli(&w, 0, false, "fw update 1.19.1"), "refused, fw.lock");
	HAS(cli(&w, 0, true, "set fw.lock off"), "lock off");
	HAS(cli(&w, 0, false, "fw load 0 00"), "only over USB");
	HAS(cli(&w, 0, false, "fw install 1.19.1"), "installing: ");
}

static void P2_1_back_works_in_and_after_a_trial(void)
{
	unsigned boots;

	fresh(2, V1190);
	trial_on(0, &B);
	boots = w.nd[0].boots;
	HAS(cli(&w, 0, true, "fw back"), "to 1.19.0");
	RUN(2 * MIN);
	CHECK(w.nd[0].img == V1190 && w.nd[0].boots == boots + 1);	/* one reset, not three */
	HAS(cli(&w, 0, true, "fw log"), "went back, 1.19.1");
	CHECK(!strstr(cli(&w, 0, true, "fw get 1.19.1"), "refused"));	/* the owner's wish is no verdict */
	RUN(2 * MIN);
	evidence(0);
	cli(&w, 0, true, "fw install 1.19.1");
	RUN(12 * MIN);
	cli(&w, 0, true, "fw keep 1.19.1");
	RUN(HOUR);
	HAS(cli(&w, 0, true, "fw back"), "to 1.19.0");
	RUN(3 * MIN);
	CHECK(w.nd[0].img == V1190);
	IS(FW(0), "holding");
	reboot(0);
	reboot(0);
	reboot(0);
	reboot(0);
	CHECK(w.nd[0].img == V1190);				/* and it stays */
	HAS(cli(&w, 0, true, "fw back"), "to 1.19.1");
	RUN(3 * MIN);
	CHECK(w.nd[0].img == V1191);
}

static void P2_1_back_survives_a_power_cut(void)
{
	for (int k = 0; k < 24; k += 2) {
		fresh(2, V1190);
		trial_on(0, &B);
		cli(&w, 0, true, "fw keep 1.19.1");
		RUN(HOUR);
		w.nd[0].cut_cat = k < 8 ? C_JOB : k < 16 ? C_STAGE : C_STATE;	/* the job page, the move by one page, the record */
		w.nd[0].cut_n = k < 8 ? k : k < 16 ? (k - 8) * 8200 : 32 + (k - 16) * 3;	/* after the first record */
		cli(&w, 0, true, "fw back");
		RUN(3 * HOUR);
		CHECK(w.nd[0].cuts == 1 || k >= 16);
		CHECK(w.nd[0].img == V1190);
		CHECK(!is(FW(0), "trial"));
	}
}

static void P2_1_no_way_back_is_said(void)
{
	fresh(1, V1190);
	HAS(cli(&w, 0, true, "fw back"), "refused, no older release");
	fresh(2, V1190);
	trial_on(0, &B);
	cli(&w, 0, true, "fw keep 1.19.1");
	RUN(MIN);
	HAS(FW(0), "1.19.1");
	reboot(0);
	HAS(cli(&w, 0, true, "fw back"), "to 1.19.0");
}

static void P2_4_routes(void)
{
	const uint8_t *f;
	uint32_t n = 0;

	fresh(1, V1190);
	w.nd[0].duty = 100.0;
	cli(&w, 0, true, "set fw.duty 3");
	RUN(HOUR);
	HAS(cli(&w, 0, true, "fw get 1.19.1 via aa01,bb02,cc03"), "at each of 3 repeaters");
	RUN(MIN);
	f = last(0, 0xD1, &n);
	CHECK(n == 26 && f[19] == (1 << 6 | 3) && !memcmp(f + 20, "\xcc\x03\xbb\x02\xaa\x01", 6));	/* reversed */
	hand_offer(0, &B, 77);
	RUN(MIN);
	f = last(0, 0xD3, &n);
	CHECK(f[15] == (1 << 6 | 3) && !memcmp(f + 16, "\xcc\x03\xbb\x02\xaa\x01", 6) && n == 22 + (B.n + 7) / 8);
	deliver(&w, 0, f, n);					/* a relay repeats it: nothing happens */
	give(0, &B, 0, B.n);
	RUN(2 * MIN);
	IS(FW(0), "ready");
	/* limits */
	fresh(1, V1183);
	HAS(cli(&w, 0, true, "fw get 1.19.0 via 01,02,03,04,05"), "refused, 5 repeaters");
	CHECK(!strstr(cli(&w, 0, true, "fw get 1.19.0 via 01,02,03,04,05 force"), "refused"));
	HAS(cli(&w, 0, true, "fw get 1.19.0 via 01,0203"), "use fw get");
	HAS(cli(&w, 0, true, "fw get 1.19.0 via 010203"), "use fw get");
	HAS(cli(&w, 0, true, "fw get 1.19.0 via"), "use fw get");
	HAS(cli(&w, 0, true, "fw get 1.19.0 via 01,"), "use fw get");
	HAS(cli(&w, 0, true, "fw get 1.19.0 via 01,02,03,04,05,06,07,08,09 force"), "use fw get");
	HAS(cli(&w, 0, true, "fw get 1.19.0 via zz"), "use fw get");
	cli(&w, 0, true, "fw get 1.19.0 via 01");
	order_means(&BIG);
	cli(&w, 0, true, "fw get 1.19.0 via 01");
	hand_offer(0, &BIG, 77);
	HAS(FW(0), "over 20 KB");
	CHECK(count(0, 0xD3) == 0);
	cli(&w, 0, true, "fw get 1.19.0 via 01 force");
	RUN(20 * SEC);
	hand_offer(0, &BIG, 77);
	IS(FW(0), "getting");
}

static void P2_4_holder_answers_over_the_way_back(void)
{
	static const uint8_t back[] = {0x42, 0x31, 0x32};
	uint8_t f[200], bits[128] = {0x0f};
	uint32_t n, id;

	fresh(1, V1191);
	CHECK(load_usb(&w, 0, &B));
	RUN(HOUR);
	w.link[0][0] = 0;
	nheard = 0;
	n = query(f, &B, 5);
	memcpy(f + 19, back, 3);
	deliver(&w, 0, f, n + 2);
	RUN(MIN);
	CHECK(count(0, 0xD2) == 0);		/* hash size 2 with 2 hashes is 4 bytes, not 2: ignored */
	f[19] = 0x02;
	deliver(&w, 0, f, n + 2);
	RUN(MIN);
	CHECK(count(0, 0xD2) == 1 && w.tx[(w.ntx - 1) % NTX].to.count == 2 && !memcmp(w.tx[(w.ntx - 1) % NTX].to.h, "12", 2));
	memcpy(&id, last(0, 0xD2, NULL) + 3, 4);
	n = want(f, &B, id, 5, (const uint8_t *)"\x02\x31\x32", bits, 1);
	deliver(&w, 0, f, n);
	n = want(f, &B, id, 6, NULL, bits, 1);			/* somebody else, zero hop: served after it */
	deliver(&w, 0, f, n);
	RUN(3 * HOUR);
	CHECK(count(0, 0xD4) == 8);
}

static void P2_5_too_big_is_refused_before_asking(void)
{
	static struct pkg x;

	fresh(1, V1183);
	order_means(&BIG);
	cli(&w, 0, true, "fw get 1.19.0");
	hand_offer(0, &BIG, 77);		/* 31 KB fits 17 pages */
	IS(FW(0), "getting");
	/* an image larger than the staging area */
	fresh(1, V1183);
	make_pkg(&x, V1183, V1190, "a.mdz", VER(1, 19, 0), 0, 0, product);
	x.m[45] = 5;				/* image_size, 24 bits: over 300 KB */
	pkg_id(&x);
	order_means(&x);
	cli(&w, 0, true, "fw get 1.19.0");
	hand_offer(0, &x, 77);
	HAS(FW(0), "does not fit");
	CHECK(count(0, 0xD3) == 0);
	CHECK(!load_usb(&w, 0, &x));
}

static void P2_6_lost_identity_goes_back_at_once(void)
{
	fresh(2, V1190);
	w.nd[0].beh[V1191] = IDLOSS;
	ready(0, &B);
	w.bg = 0.05;
	cli(&w, 0, true, "fw install 1.19.1");
	RUN(15 * MIN);
	CHECK(w.nd[0].trials >= 1 && w.nd[0].img == V1190);
	CHECK(!memcmp(w.nd[0].id, w.nd[0].orig, 32));
	HAS(cli(&w, 0, true, "fw log"), "identity lost, 1.19.1");
	HAS(cli(&w, 0, true, "fw get 1.19.1"), "refused");
}

static void P2_10_power_losses_never_blacklist(void)
{
	fresh(2, V1190);
	trial_on(0, &B);
	reboot(0);
	IS(FW(0), "trial");
	reboot(0);
	reboot(0);
	CHECK(w.nd[0].img == V1190);
	HAS(cli(&w, 0, true, "fw log"), "restarted, 1.19.1");
	CHECK(!strstr(cli(&w, 0, true, "fw get 1.19.1"), "refused"));
	CHECK(!meshfw_in_trial(w.nd[0].m));
}

static void P2_12_preflight(void)
{
	fresh(1, V1190);
	w.nd[0].preflight_bad = true;
	reboot(0);
	IS(FW(0), "off");
	HAS(cli(&w, 0, true, "fw get 1.19.1"), "refused");
	hand_offer(0, &B, 77);
	IS(FW(0), "off");
	w.nd[0].preflight_bad = false;
	reboot(0);
	ready(0, &B);
	w.nd[0].preflight_bad = true;
	HAS(cli(&w, 0, true, "fw install 1.19.1"), "refused, the loader");
}

static void P2_13_one_page_per_call(void)
{
	const uint64_t page = 85000 + 1024 * 41;
	unsigned over = 0;

	fresh(1, V1190);
	cli(&w, 0, true, "fw get 1.19.1");
	hand_offer(0, &B, 77);
	give(0, &B, 0, B.n);
	for (int i = 0; i < 4000; i++) {
		w.nd[0].longest = 0;
		RUN(20);
		over += w.nd[0].longest > page + 100;
	}
	IS(FW(0), "ready");
	CHECK(over == 1);			/* the rebuild, and nothing else */
}

static void P2_14_wrong_vector_or_product_is_never_armed(void)
{
	static struct pkg x;
	struct image keep = img[V1191];
	static uint8_t out[400000];
	zota_sha256_ctx c;

	/* the product string is not in the image */
	product = "zephcore/other_board/repeater";
	make_pkg(&x, V1190, V1191, "b.mdz", VER(1, 19, 1), 0, 0, product);
	fresh(1, V1190);
	ready(0, &x);
	RUN(3 * MIN);
	HAS(FW(0), "does not rebuild a bootable image");
	HAS(cli(&w, 0, true, "fw install 1.19.1"), "refused");
	product = "SenseCAP Solar";
	/* ordered and rebuilt, but the reset vector points as if linked 0x3000 higher */
	memcpy(out, keep.d, keep.len);
	out[5] = (uint8_t)(out[5] + 0x30);
	img[V1191].d = out;
	zota_sha256_init(&c);
	zota_sha256_update(&c, out, keep.len);
	zota_sha256_final(&c, img[V1191].sha);
	make_pkg(&x, V1190, V1191, "wrong.mdz", VER(1, 19, 1), 0, 0, product);
	fresh(1, V1190);
	ready(0, &x);
	RUN(3 * MIN);
	HAS(FW(0), "does not rebuild a bootable image");
	img[V1191] = keep;
}

/* What nobody ordered is not stored, however often it passes by. */
static void unasked_offers_are_ignored(void)
{
	fresh(3, V1190);
	hand_offer(0, &B, 77);
	give(0, &B, 0, B.n);
	RUN(30 * HOUR);
	CHECK(count(0, 0xD1) + count(0, 0xD2) + count(0, 0xD3) + count(0, 0xD4) == 0);
	IS(FW(0), "idle");
	CHECK(w.nd[0].trials == 0);
}

/* Two nodes wait for the same package: what one asks for, the other one hears. */
static void one_sending_serves_all_who_ordered(void)
{
	fresh(3, V1190);
	CHECK(load_usb(&w, 2, &B));
	RUN(MIN);
	nheard = 0;
	cli(&w, 0, true, "fw get 1.19.1");
	cli(&w, 1, true, "fw get 1.19.1");
	RUN(2 * HOUR);
	IS(FW(0), "ready");
	IS(FW(1), "ready");
	CHECK(count(2, 0xD4) < B.n + B.n / 4);
}

static void an_order_never_replaces_what_the_owner_loaded(void)
{
	fresh(1, V1190);
	CHECK(load_usb(&w, 0, &A));		/* for others: this node runs 1.19.0 already */
	RUN(MIN);
	hand_offer(0, &B, 77);
	HAS(FW(0), "package 1.19.0");
	HAS(cli(&w, 0, true, "fw get 1.19.1"), "fw drop first");
	cli(&w, 0, true, "fw drop");
	RUN(5 * SEC);
	cli(&w, 0, true, "fw get 1.19.1");
	hand_offer(0, &B, 77);
	IS(FW(0), "getting");
}

static void holder_union_and_once_only(void)
{
	uint8_t f[200], bits[128] = {0}, two[128] = {0};
	unsigned n[200] = {0};
	uint32_t id, last_place = 0, k;
	bool order = true;

	fresh(1, V1191);
	CHECK(load_usb(&w, 0, &B));
	RUN(HOUR);
	nheard = 0;
	deliver(&w, 0, f, query(f, &B, 5));
	deliver(&w, 0, f, query(f, &B, 6));
	RUN(MIN);
	CHECK(count(0, 0xD2) == 1);
	memcpy(&id, last(0, 0xD2, NULL) + 3, 4);
	bits[0] = 0x31;
	bits[1] = 0x01;
	two[0] = 0x12;
	two[2] = 0x80;
	deliver(&w, 0, f, want(f, &B, id, 5, NULL, bits, 2));
	RUN(5 * SEC);
	CHECK(count(0, 0xD4) == 0);			/* it collects for 10 s */
	deliver(&w, 0, f, want(f, &B, id, 6, NULL, two, 3));
	RUN(4 * HOUR);
	for (unsigned i = 0; i < nheard; i++) {
		if (heard[i].f[0] == 0xD4) {
			k = heard[i].f[6];
			n[k]++;
			order &= k >= last_place;
			last_place = k;
		}
	}
	CHECK(order && count(0, 0xD4) == 6);
	CHECK(n[0] == 1 && n[1] == 1 && n[4] == 1 && n[5] == 1 && n[8] == 1 && n[23] == 1);
	/* not addressed to this holder: silent */
	deliver(&w, 0, f, want(f, &B, id ^ 1, 6, NULL, two, 3));
	RUN(HOUR);
	CHECK(count(0, 0xD4) == 6);
}

static void holder_silent_if_it_hears_the_same_offer(void)
{
	uint8_t f[200];

	fresh(1, V1191);
	CHECK(load_usb(&w, 0, &B));
	RUN(HOUR);
	nheard = 0;
	deliver(&w, 0, f, query(f, &B, 5));
	deliver(&w, 0, f, offer(f, &B, 88));
	RUN(MIN);
	CHECK(count(0, 0xD2) == 0);
	f[0] = 0;
	query(f, &B, 5);
	f[17]++;				/* another version */
	deliver(&w, 0, f, 20);
	RUN(MIN);
	CHECK(count(0, 0xD2) == 0);
}

static void there_is_a_daily_cap(void)
{
	uint8_t f[200], bits[128];
	uint32_t id, nb = all(&A, bits);

	fresh(1, V1190);
	w.nd[0].duty = 100;
	cli(&w, 0, true, "set fw.duty 100");
	CHECK(load_usb(&w, 0, &A));
	RUN(HOUR);
	deliver(&w, 0, f, query(f, &A, 5));
	RUN(MIN);
	memcpy(&id, last(0, 0xD2, NULL) + 3, 4);
	for (int i = 0; i < 22 * 6; i++) {
		deliver(&w, 0, f, want(f, &A, id, 5, NULL, bits, nb));
		RUN(10 * MIN);
	}
	CHECK(count(0, 0xD4) == 20 * A.n);
	RUN(4 * HOUR);
	deliver(&w, 0, f, want(f, &A, id, 5, NULL, bits, nb));
	RUN(4 * HOUR);
	CHECK(count(0, 0xD4) > 20 * A.n);
}

static void budget_and_duty(void)
{
	/* the budget and a free channel are checked on every frame in the world's send() */
	uint8_t f[200], bits[128];
	uint32_t id, nb = all(&B, bits);

	fresh(1, V1191);
	w.nd[0].duty = 1;
	cli(&w, 0, true, "set fw.duty 1");
	cli(&w, 0, true, "fw get 1.19.2");
	RUN(8 * SEC);
	CHECK(nheard == 0);			/* empty at boot: 20 bytes need about 45 s of saving */
	RUN(MIN);
	CHECK(nheard == 1);
	cli(&w, 0, true, "fw drop");
	CHECK(load_usb(&w, 0, &B));
	w.bg = 0.2;
	RUN(HOUR);
	deliver(&w, 0, f, query(f, &B, 5));
	RUN(5 * MIN);
	memcpy(&id, last(0, 0xD2, NULL) + 3, 4);
	deliver(&w, 0, f, want(f, &B, id, 5, NULL, bits, nb));
	RUN(5 * HOUR);
	CHECK(count(0, 0xD4) >= B.n);
	HAS(cli(&w, 0, true, "get fw.duty"), "duty 1.0 %");
	HAS(cli(&w, 0, true, "set fw.duty 101"), "use set fw.duty");
	HAS(cli(&w, 0, false, "set fw.duty 100"), "duty 100.0 %");
	w.nd[0].duty = 100;
	nheard = 0;
	deliver(&w, 0, f, want(f, &B, id, 5, NULL, bits, nb));
	RUN(5 * MIN);
	CHECK(count(0, 0xD4) >= B.n);		/* the whole patch in minutes */
}

static void pause_drop_and_resume(void)
{
	fresh(1, V1190);
	cli(&w, 0, true, "fw get 1.19.1");
	hand_offer(0, &B, 77);
	give(0, &B, 0, 20);
	IS(cli(&w, 0, true, "fw pause 5"), "paused");
	nheard = 0;
	RUN(4 * HOUR);
	CHECK(nheard == 0);
	RUN(2 * HOUR);
	IS(FW(0), "getting");
	CHECK(pieces(0) == 20);
	IS(cli(&w, 0, true, "fw pause"), "paused");
	reboot(0);
	IS(FW(0), "paused");
	IS(cli(&w, 0, true, "fw pause 0"), "getting");
	reboot(0);				/* the download goes on by itself */
	CHECK(pieces(0) == 20);
	RUN(HOUR);
	CHECK(count(0, 0xD1) >= 1);
	IS(cli(&w, 0, true, "fw drop"), "idle");
	RUN(5 * SEC);
	reboot(0);
	IS(FW(0), "idle");
}

static void baseline_waives_what_the_old_firmware_could_not_show(void)
{
	fresh(2, V1190);
	w.nd[0].beh[V1190] = NORELAY;		/* a leaf: nobody repeats after it, whatever the release */
	w.nd[0].beh[V1191] = NORELAY;
	w.nd[0].kept_by_hand = true;		/* the world would call this confirmation wrong */
	cli(&w, 0, true, "fw get 1.19.1");
	hand_offer(0, &B, 77);
	give(0, &B, 0, B.n);
	w.bg = 0.05;
	RUN(HOUR);
	cli(&w, 0, true, "fw install 1.19.1");
	RUN(12 * MIN);
	HAS(FW(0), "ready: ");			/* one hour proves nothing */
	HAS(FW(0), "nobody repeated our floods yet");
	RUN(24 * HOUR);				/* it tries again by itself */
	IS(FW(0), "trial");
	HAS(FW(0), "not testable here: relayed");
	RUN(25 * HOUR);
	CHECK(w.nd[0].confirms == 1);
	/* nobody at all: do not start, not even after a day */
	fresh(1, V1190);
	ready(0, &B);
	reboot(0);
	RUN(25 * HOUR);
	cli(&w, 0, true, "fw install 1.19.1");
	RUN(12 * MIN);
	CHECK(w.nd[0].trials == 0);
	HAS(FW(0), "nobody heard");
}

static void health_needs_a_day_and_fresh_evidence(void)
{
	fresh(2, V1190);
	ready(0, &B);
	w.bg = 0.05;
	RUN(3 * HOUR);
	cli(&w, 0, true, "fw install 1.19.1");
	RUN(23 * HOUR);
	CHECK(w.nd[0].confirms == 0);
	RUN(3 * HOUR);
	CHECK(w.nd[0].confirms == 1);
	HAS(cli(&w, 0, true, "fw log"), "kept 1.19.1");
	/* deaf from the 6th hour on: the evidence of the first hours does not count */
	fresh(2, V1190);
	ready(0, &B);
	w.bg = 0.05;
	RUN(3 * HOUR);
	cli(&w, 0, true, "fw install 1.19.1");
	RUN(6 * HOUR);
	IS(FW(0), "trial");
	w.nd[0].beh[V1191] = DEAF;
	RUN(70 * HOUR);
	CHECK(w.nd[0].confirms == 0 && w.nd[0].img == V1190);
}

static void battery_and_force(void)
{
	fresh(1, V1190);
	ready(0, &B);
	w.nd[0].mv = 3300;
	HAS(cli(&w, 0, true, "fw install 1.19.1"), "the battery is low");
	w.nd[0].mv = 0;				/* unknown */
	HAS(cli(&w, 0, true, "fw install 1.19.1"), "installing: ");
}

static void records_survive_torn_writes(void)
{
	for (int s = 0; s < 100; s++) {
		int share = 1;

		seed((uint64_t)s + 5);
		fresh(1, V1190);
		for (int i = 0; i < 80; i++) {
			unsigned cuts = w.nd[0].cuts;
			int want_ = (int)R(0, 2);
			const char *r;

			w.nd[0].cut_cat = C_STATE;
			w.nd[0].cut_n = R(0, 3) ? 1000 : (long)R(0, 40);
			cli(&w, 0, true, "set fw.share %s", want_ ? "on" : "off");
			RUN(10 * SEC);
			w.nd[0].cut_cat = C_NONE;
			if (w.nd[0].cuts == cuts) {
				share = want_;
				continue;
			}
			RUN(2 * HOUR);
			r = cli(&w, 0, true, "get fw.share");
			if (strstr(r, want_ ? "share on" : "share off")) {
				share = want_;
			}
			CHECK(strstr(r, share ? "share on" : "share off"));
		}
	}
}

static void node_id_never_changes(void)
{
	uint8_t id[4] = {0};

	for (int s = 0; s < 15; s++) {
		seed((uint64_t)s + 900);
		fresh(1, V1190);
		for (int i = 0; i < 12; i++) {
			cli(&w, 0, true, "fw get 1.19.%d", 1 + i % 3);
			RUN(2 * MIN);
			if (!count(0, 0xD1)) {
				RUN(HOUR);
			}
			if (i) {
				CHECK(!memcmp(id, last(0, 0xD1, NULL) + 3, 4));
			}
			memcpy(id, last(0, 0xD1, NULL) + 3, 4);
			for (int k = 0; k < 20; k++) {
				w.nd[0].cut_cat = C_STATE;
				w.nd[0].cut_n = (long)R(0, 100);
				cli(&w, 0, true, "set fw.duty 1.0");
				RUN(MIN);
			}
			w.nd[0].cut_cat = C_NONE;
			RUN(2 * HOUR);
			nheard = 0;
		}
	}
}

static void malformed_frames(void)
{
	uint8_t f[200], g[200], bits[128];
	uint32_t n, id = 77, nb = all(&B, bits);

	fresh(1, V1190);
	cli(&w, 0, true, "fw get 1.19.1");
	n = offer(f, &B, 77);
	for (uint32_t k = 0; k < 200; k++) {		/* every length but the right one */
		if (k != n) {
			deliver(&w, 0, f, k);
		}
	}
	RUN(20 * SEC);
	IS(FW(0), "asking");
	for (uint32_t k = 0; k < n * 8; k++) {		/* every single bit */
		memcpy(g, f, n);
		g[k / 8] ^= (uint8_t)(1 << (k % 8));
		if (k / 8 == 1 || k == 16 || (k / 8 >= 3 && k / 8 < 7)) {
			continue;			/* counter, trial flag and holder id prove nothing */
		}
		deliver(&w, 0, g, n);
		RUN(SEC);
		if (!is(FW(0), "asking")) {
			bad(&w, "accepted with bit %u changed", k);
			return;
		}
	}
	/* WANT and PIECE against a holder */
	fresh(1, V1191);
	CHECK(load_usb(&w, 0, &B));
	RUN(HOUR);
	deliver(&w, 0, g, query(g, &B, 5));
	RUN(MIN);
	memcpy(&id, last(0, 0xD2, NULL) + 3, 4);
	nheard = 0;
	n = want(f, &B, id, 5, NULL, bits, nb);
	for (uint32_t k = 0; k < 16; k++) {
		deliver(&w, 0, f, k);
	}
	bits[nb - 1] |= 0x80;				/* padding bit */
	CHECK(B.n % 8);
	deliver(&w, 0, g, want(g, &B, id, 5, NULL, bits, nb));
	bits[nb - 1] &= 0x7f;
	bits[nb] = 0;
	deliver(&w, 0, g, want(g, &B, id, 5, NULL, bits, nb + 1));	/* trailing zero byte */
	memcpy(g, f, n);
	g[2] = 0x40;
	deliver(&w, 0, g, n);				/* unknown flag */
	g[2] = 0;
	g[15] = 0xC1;
	deliver(&w, 0, g, n);				/* hash size 4 */
	g[15] = 9;
	deliver(&w, 0, g, n);				/* nine hashes */
	g[15] = 0x40;
	deliver(&w, 0, g, n);				/* no hashes, but a size */
	RUN(HOUR);
	CHECK(nheard == 0);
	deliver(&w, 0, f, n);
	RUN(HOUR);
	CHECK(nheard > 5);
}

static void every_reply(void)
{
	static const char *const cmd[] = {"fw", "fw ", "fw get", "fw get x", "fw get 1.19.1", "fw get 1.19.0", "fw get 1.2", "fw get 999.1.1",
		"fw get 1.19.1-7", "fw get 1.19.1-100", "fw get 1.19.1-ztc", "fw get 1.19.1-ztc.3.1", "fw get 1.19.1-ztc.16", "fw get 1.19.1-ztc.15.6", "fw get 1.19.1-ztc.1.10", "fw get 1.19.1 force", "fw get 1.19.1 via 12,34", "fw get 1.19.1 via 1234,5678,9abc,def0 force",
		"fw update", "fw update 1.19.1", "fw update 1.19.1 via 11,22", "fw install", "fw install 1.19.1", "fw install 1.19.1 force", "fw install 255.255.255-ztc.15.5", "fw back", "fw back x", "fw keep",
		"fw keep 1.19.1", "fw keep 1.19.0", "fw pause", "fw pause 1", "fw pause 0", "fw pause 999", "fw pause -1", "fw drop", "fw drop x",
		"fw log", "fw id", "fw back force", "fw load", "fw load 0", "fw load 0 zz", "fw load 0 0", "fw load 5 00", "fw load 0 ff00", "fw load 99999999999 00",
		"fw nonsense", "fw get 1.19.1 force force", "get fw.share", "get fw.duty", "get fw.lock", "get fw.x", "get fw.", "set fw.",
		"set fw.share", "set fw.share on", "set fw.share off", "set fw.share maybe", "set fw.duty 0.1", "set fw.duty 3.0", "set fw.duty 100", "set fw.duty 100.1",
		"set fw.duty 0", "set fw.duty 1.", "set fw.duty x", "set fw.lock usb", "set fw.lock off", "set fw.lock", "set fw.key1 00",
		"fw get 1.19.1 00", "fw get 1.19.1 00112233445566778899aabbccddeeff00", "fw update 1.19.1 00112233445566778899aabbccddeeff x"};
	char longest[600];
	unsigned most = 0;

	memset(longest, 'a', sizeof(longest) - 1);
	longest[sizeof(longest) - 1] = 0;
	for (int state = 0; state < 9; state++) {
		for (unsigned c = 0; c < sizeof(cmd) / sizeof(cmd[0]); c++) {
			for (int usb = 0; usb < 2; usb++) {
				const char *r;

				if (c == 0 && !usb) {
					fresh(2, V1190);
					w.nd[0].duty = 100;
					switch (state) {
					case 1: cli(&w, 0, true, "fw get 1.19.1"); break;
					case 2: cli(&w, 0, true, "fw get 1.19.1"); hand_offer(0, &B, 7); give(0, &B, 0, 9); break;
					case 3: ready(0, &B); break;
					case 4: trial_on(0, &B); break;
					case 5: load_usb(&w, 0, &A); RUN(MIN); break;
					case 6: w.nd[0].preflight_bad = true; reboot(0); break;
					case 7: trial_on(0, &B); cli(&w, 0, true, "fw keep 1.19.1"); RUN(MIN); break;
					case 8: ready(0, &B); w.bg = 0.05; cli(&w, 0, true, "fw install 1.19.1"); break;
					default: break;
					}
				}
				r = cli(&w, 0, usb, "%s", cmd[c]);	/* cli() checks length, state and characters */
				if (*r) {
					most = strlen(r) > most ? (unsigned)strlen(r) : most;
				}
				if (R(0, 4) == 0) {
					RUN(R(1, 5000));
				}
			}
		}
		cli(&w, 0, true, "fw %s", longest);
		cli(&w, 0, true, "set fw.%s", longest);
		cli(&w, 0, true, "fw load 0 %s", longest);
		cli(&w, 0, true, "fw get %s", longest);
	}
	CHECK(!strcmp(cli(&w, 0, true, "fwd"), "not ours"));
	CHECK(!strcmp(cli(&w, 0, true, "set name fw"), "not ours"));
	CHECK(!strcmp(cli(&w, 0, true, "get radio"), "not ours"));
	printf("    longest reply %u of %d characters\n", most, MESHFW_REPLY - 1);
}

static void usb_load(void)
{
	static struct pkg x;
	const char *r;

	fresh(1, V1191);
	CHECK(load_usb(&w, 0, &B));
	RUN(MIN);
	HAS(FW(0), "for another build");
	CHECK(w.nd[0].trials == 0);
	CHECK(load_usb(&w, 0, &B));		/* again: nothing to do */
	RUN(MIN);
	IS(FW(0), "holding");
	CHECK(load_usb(&w, 0, &A));		/* another one takes its place */
	RUN(MIN);
	HAS(FW(0), "package 1.19.0");
	x = B;
	x.m = x.f + 1;
	x.f[x.len - 100] ^= 4;
	CHECK(!load_usb(&w, 0, &x));		/* damaged */
	x = B;
	x.m = x.f + 1;
	x.f[40] ^= 4;				/* in the hash of the image: a complete package, but not the one that is ordered */
	CHECK(load_usb(&w, 0, &x));
	RUN(MIN);
	HAS(cli(&w, 0, true, "fw id"), "package 1.19.1 ");
	r = FW(0);
	CHECK(*r);
	reboot(0);
	CHECK(load_usb(&w, 0, &B));
	RUN(MIN);
	IS(FW(0), "holding");
	reboot(0);
	IS(FW(0), "holding");
}

#define T(f) {#f, f}
static void usb_load_of_a_four_page_package(void)	/* 4 tags in the manifest: the longest one */
{
	static struct pkg p;

	make_pkg(&p, V1183, V1190, "mid.mdz", VER(1, 19, 0), 0, 0, product);
	CHECK(p.mlen == ZOTA_MANIFEST_MAX);
	fresh(1, V1183);
	CHECK(load_usb(&w, 0, &p));
}

static void garbage_in_a_known_place_does_not_stop_the_download(void)
{
	uint8_t f[200];
	uint32_t n;
	unsigned before;

	fresh(1, V1190);
	cli(&w, 0, true, "fw get 1.19.1");
	hand_offer(0, &B, 77);
	give(0, &B, 0, 10);
	RUN(MIN);
	before = count(0, 0xD3);
	for (int i = 0; i < 360; i++) {
		place_piece(&B, 0, f, &n, (uint8_t)i);
		memset(f + 8, 0x55, n - 8);
		deliver(&w, 0, f, n);
		RUN(4 * MIN);
	}
	CHECK(count(0, 0xD3) - before > 5);
}

/* 1.19.1-ztc.3 is revision 130, the second own release after it 131 (meshfw_text.c). The node writes what it reads. */
static void versions_as_text(void)
{
	static const struct { const char *text; unsigned rev; } right[] = {
		{"1.19.1", 0}, {"1.19.1-7", 7}, {"1.19.1-99", 99}, {"1.19.1-ztc.3", 130}, {"1.19.1-ztc.3.1", 131}, {"1.19.1-ztc.15.5", 255}};
	static const char *const wrong[] = {"1.19.1-100", "1.19.1-", "1.19.1-ztc", "1.19.1-ztc.", "1.19.1-ztc.3.", "1.19.1-ztc.3.10",
		"1.19.1-ztc.16", "1.19.1-ztc.15.6", "1.19.1-ztc.3x", "1.19.1.1"};

	for (unsigned i = 0; i < sizeof(right) / sizeof(right[0]); i++) {
		const char *s = right[i].text;

		CHECK(mfw_take_version(&s) == (VER(1, 19, 1) | right[i].rev) && !*s);
		CHECK(!strcmp(mfw_ver_text(VER(1, 19, 1) | right[i].rev), right[i].text));
	}
	for (unsigned i = 0; i < sizeof(wrong) / sizeof(wrong[0]); i++) {
		const char *s = wrong[i];

		CHECK(!mfw_take_version(&s));
	}
}

static void short_version_and_small_duty(void)
{
	char *h = malloc(9), r[MESHFW_REPLY];

	fresh(1, V1190);
	memcpy(h, "fw get 1", 9);		/* exact size, so that ASan sees a read past the end */
	meshfw_cli(w.nd[0].m, h, true, r, w.now - w.nd[0].boot_t);
	free(h);
	HAS(cli(&w, 0, true, "set fw.duty 0.05"), "use set");
	HAS(cli(&w, 0, true, "set fw.duty 0.5"), "duty 0.5");
}

static void floor_survives_a_power_cut_while_confirming(void)
{
	static struct pkg p, low;

	make_pkg(&p, V1190, V1191, "b.mdz", VER(1, 19, 1), VER(1, 19, 1), 0, product);
	make_pkg(&low, V1190, V1191, "b.mdz", VER(1, 19, 0) | 5, 0, 0, product);
	fresh(1, V1190);
	trial_on(0, &p);
	RUN(MIN);
	w.nd[0].cut_cat = C_STATE;		/* the loader took it, our record did not make it */
	w.nd[0].cut_n = 0;
	cli(&w, 0, true, "fw keep 1.19.1");
	RUN(2 * HOUR);
	CHECK(w.nd[0].cuts == 1 && !meshfw_in_trial(w.nd[0].m));
	cli(&w, 0, true, "fw back");
	RUN(12 * MIN);
	CHECK(w.nd[0].img == V1190);
	cli(&w, 0, true, "fw drop");
	RUN(5 * SEC);
	cli(&w, 0, true, "fw get 1.19.0-5");
	hand_offer(0, &low, 77);
	HAS(FW(0), "below the floor");
}

static void low_battery_does_not_waive_the_relay_proof(void)
{
	fresh(1, V1190);
	w.nd[0].mv = 3300;
	w.nd[0].beh[V1191] = NORELAY;
	cli(&w, 0, true, "fw get 1.19.1");
	hand_offer(0, &B, 77);
	give(0, &B, 0, B.n);
	RUN(2 * MIN);
	w.bg = 0.05;
	RUN(10 * MIN);
	HAS(cli(&w, 0, true, "fw install 1.19.1"), "add lowbat");
	HAS(cli(&w, 0, true, "fw install 1.19.1 lowbat"), "installing: ");
	RUN(15 * MIN);
	CHECK(w.nd[0].trials == 0);
	HAS(FW(0), "nobody repeated our floods yet");
}

static void torn_page_in_the_swap_is_written_again(void)	/* the last words of a page: it may read as good and still be marginal */
{
	for (int i = 0; i < 60; i++) {
		seed(1000 + (uint64_t)i);
		fresh(1, V1190);
		ready(0, &B);
		w.bg = 0.05;
		cli(&w, 0, true, "fw install 1.19.1");
		w.nd[0].cut_cat = C_SWAP;
		w.nd[0].cut_n = 1024 + 1025 * (i % 4);
		RUN(90 * MIN);
		CHECK(w.nd[0].cuts == 1 && w.nd[0].img == V1191);
		world_check(&w);
	}
}

static void confirmation_needs_the_loader_and_the_identity(void)
{
	fresh(1, V1190);
	trial_on(0, &B);
	w.nd[0].confirm_bad = true;
	RUN(30 * HOUR);
	CHECK(meshfw_in_trial(w.nd[0].m));
	HAS(cli(&w, 0, true, "fw keep 1.19.1"), "did not take");
	w.nd[0].confirm_bad = false;
	RUN(2 * HOUR);
	CHECK(w.nd[0].confirms == 1 && !meshfw_in_trial(w.nd[0].m));
	fresh(1, V1190);
	trial_on(0, &B);
	RUN(10 * HOUR);
	memset(w.nd[0].id, 0xEE, 32);		/* lost after the check in the first minute */
	RUN(70 * HOUR);
	CHECK(w.nd[0].confirms == 0 && w.nd[0].img == V1190);
}

/* After a storage loss the identity is in RAM only: confirming would let the next start make a new one. */
static void nothing_is_confirmed_without_the_identity(void)
{
	fresh(1, V1190);
	trial_on(0, &B);
	memset(w.nd[0].id, 0xEE, 32);
	HAS(cli(&w, 0, true, "fw keep 1.19.1"), "lost the identity");
	RUN(5 * MIN);
	CHECK(w.nd[0].confirms == 0 && w.nd[0].img == V1190);
	CHECK(!memcmp(w.nd[0].id, w.nd[0].orig, 32));

	fresh(1, V1190);			/* the same on the way back to the old release */
	trial_on(0, &B);
	cli(&w, 0, true, "fw keep 1.19.1");
	RUN(MIN);
	w.nd[0].beh[V1190] = IDLOSS;
	unsigned before = w.nd[0].confirms;
	HAS(cli(&w, 0, true, "fw back"), "going back");
	RUN(10 * MIN);
	CHECK(w.nd[0].confirms == before && w.nd[0].img == V1191);
	CHECK(!memcmp(w.nd[0].id, w.nd[0].orig, 32));
}

static const struct { const char *name; void (*f)(void); } tests[] = {
	T(F1_new_manifest_starts_empty), T(F2_no_piece_counts_without_its_data), T(F3_only_the_bad_piece_is_dropped),
	T(F4_rebuilt_image_is_hashed_from_flash), T(F5_F6_slot_b_is_untouched_during_a_trial),
	T(F5_way_back_is_given_up_before_it_is_overwritten), T(budget_counts_every_hop), T(blocked_frames_do_not_make_it_spin),
	T(F10_failed_release_is_refused_until_higher_or_force), T(F10_failed_release_is_not_served),
	T(unknown_patch_format),
	T(F11_everything_is_checked_again_when_arming), T(F12_install_names_the_version), T(F18_only_the_package_that_was_ordered), T(a_loaded_package_needs_its_own_order), T(ids), T(going_back_over_a_settings_change),
	T(F19_every_piece_is_checked), T(F21_package_is_kept_and_served_after_installing), T(F22_silent_holder_is_changed),
	T(F24_no_two_frames_are_equal), T(P1_4_trial_is_announced_and_blocks_neighbours),
	T(P1_4_neighbour_block_expires_and_yields_to_force), T(update_does_everything), T(update_waits_for_a_neighbour), T(a_new_update_replaces_the_old), T(get_installs_nothing), T(drop_cancels_until_the_restart), T(P1_7_usb_lock),
	T(P2_1_back_works_in_and_after_a_trial), T(P2_1_back_survives_a_power_cut), T(P2_1_no_way_back_is_said), T(P2_4_routes), T(P2_4_holder_answers_over_the_way_back),
	T(P2_5_too_big_is_refused_before_asking), T(P2_6_lost_identity_goes_back_at_once), T(P2_10_power_losses_never_blacklist),
	T(P2_12_preflight), T(P2_13_one_page_per_call), T(P2_14_wrong_vector_or_product_is_never_armed),
	T(unasked_offers_are_ignored), T(one_sending_serves_all_who_ordered), T(an_order_never_replaces_what_the_owner_loaded), T(holder_union_and_once_only),
	T(holder_silent_if_it_hears_the_same_offer), T(there_is_a_daily_cap), T(budget_and_duty), T(pause_drop_and_resume),
	T(baseline_waives_what_the_old_firmware_could_not_show), T(health_needs_a_day_and_fresh_evidence), T(battery_and_force),
	T(usb_load_of_a_four_page_package),
	T(garbage_in_a_known_place_does_not_stop_the_download),
	T(versions_as_text),
	T(short_version_and_small_duty),
	T(floor_survives_a_power_cut_while_confirming),
	T(low_battery_does_not_waive_the_relay_proof),
	T(torn_page_in_the_swap_is_written_again),
	T(confirmation_needs_the_loader_and_the_identity), T(nothing_is_confirmed_without_the_identity),
	T(records_survive_torn_writes), T(node_id_never_changes), T(malformed_frames), T(every_reply), T(usb_load),
};

int main(int c, char **v)
{
	unsigned failed = 0, ran = 0;

	setvbuf(stdout, NULL, _IOLBF, 0);
	world_images(v[1]);
	verbose = getenv("V") != NULL;
	make_pkg(&A, V1183, V1190, "a.mdz", VER(1, 19, 0), 0, 0, product);
	make_pkg(&B, V1190, V1191, "b.mdz", VER(1, 19, 1), 0, 0, product);
	make_pkg(&B2, V1190, V1191, "b.mdz", VER(1, 19, 2), 0, 0, product);
	make_pkg(&BIG, V1183, V1190, "big.mdz", VER(1, 19, 0), 0, 0, product);
	make_pkg(&FOREIGN, V1190, V1191, "b.mdz", VER(1, 19, 1), 0, ZOTA_F_SECURITY, product);
	for (unsigned i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		if (c > 2 && !strstr(tests[i].name, v[2])) {
			continue;
		}
		seed(i + 1);
		order_means(&A);
		order_means(&B);
		order_means(&B2);
		plain_cli = false;
		fail_msg[0] = 0;
		failures = 0;
		tests[i].f();
		world_check(&w);
		ran++;
		failed += failures != 0;
		if (failures && c > 3) {	/* mutants.py: the first one is enough */
			printf("FAIL %s: %s\n", tests[i].name, fail_msg);
			return 1;
		}
		printf("%s %s%s%s\n", failures ? "FAIL" : "PASS", tests[i].name, failures ? ": " : "", fail_msg);
	}
	printf("%u tests, %u failed\n", ran, failed);
	return failed != 0;
}
