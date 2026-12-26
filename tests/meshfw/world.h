/* SPDX-License-Identifier: MIT
 * A world of virtual nodes for the meshfw tests. Each node has its own flash (4 KB pages, word writes, 1 to 0 only, writes
 * and erases that lose power half-way, cells left marginal), the real loader (zcboot.c), and runs the real meshfw.c with the
 * real patch decoder. The radio is a shared channel with air time, half duplex, collisions and loss per link.
 * Stock repeaters forward direct-routed packets by path and drop what their 160-entry table has seen. */
#ifndef WORLD_H
#define WORLD_H
#include "meshfw.h"
#include "mdz.h"
#include "zcboot.h"
#include "zota.h"
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAXN 6				/* nodes that run meshfw */
#define MAXS 14				/* stations: nodes, stock repeaters, a companion */
#define BASE 0x27000u
#define SLOTP 82u			/* pages of slot A, as in the P1 loader; slot B has one more */
#define TAILP 17u			/* STORE */
#define STAGEP (SLOTP - TAILP)
#define NPG (3 + SLOTP + SLOTP + 1 + 2)	/* the last two pages are STATE */
#define WPP (PAGE / 4)
#define SEC 1000ull
#define MIN (60 * SEC)
#define HOUR (3600 * SEC)
extern const char *product;		/* "SenseCAP Solar", a string that the real 1.18.x and 1.19.x P1 images contain */
#define NTX 128

enum { V1183, V1190, V1191, NIMG };
#define VER(a, b, c) ((uint32_t)(a) << 24 | (b) << 16 | (c) << 8)
struct image { uint32_t ver, len; uint8_t *d; uint8_t sha[32]; uint8_t settings; };
struct pkg { uint8_t f[80000]; uint32_t len, mlen, n, tags; uint8_t *m; uint32_t patch, id; uint8_t fp[ZOTA_ID]; };

enum cat { C_STORE, C_STATE, C_STAGE, C_JOB, C_SWAP, C_REVERT, C_NONE };
enum beh { GOOD, NORELAY, DEAF, CRASH, HANG, IDLOSS };

struct node {
	int i;
	uint32_t *v, *w;
	uint8_t weak[NPG];
	uint8_t *wn;				/* writes per word since erase */
	uint32_t er[NPG];
	bool on;
	uint64_t boot_at, tick_at, work_at, reset_at, wd_at, ev_at, boot_t;
	uint32_t ev_bits;
	uint64_t cost;				/* microseconds of flash work */
	uint64_t mem[MESHFW_SIZE / 8], scratch[MESHFW_SCRATCH / 8];
	struct meshfw *m;
	int img;				/* index of the running image */
	enum beh beh[NIMG];			/* how each release behaves on this node */
	bool wdt;
	uint8_t id[32], saved[32], orig[32];
	uint8_t next_settings;			/* what save_critical() was told */
	bool has_saved;
	enum cat cut_cat;
	long cut_n;
	uint32_t mv;
	double duty;				/* what the budget check allows, in percent */
	bool preflight_bad, send_fail, confirm_bad;
	/* books */
	unsigned boots, trials, confirms, reverts, cuts, steps, ticks;
	uint64_t longest;			/* microseconds of flash work in one worker call */
	struct { uint64_t t; uint32_t a; } hist[4096];
	unsigned nh;
	bool kept_by_hand, forced;
	int start_img;
};

struct route { uint8_t count, hs, h[8]; };
struct tx { int src; uint64_t t0, t1; uint8_t f[MESHFW_MAX_FRAME]; uint32_t n; struct route to; bool dead, done, foreign, mark; };

struct station {
	uint8_t hash[2];
	bool relay;				/* stock repeater */
	double other;				/* packets per second of other traffic it repeats */
	uint64_t other_at, send_at;
	struct { uint8_t f[MESHFW_MAX_FRAME]; uint32_t n; struct route to; bool foreign; } q[16];
	unsigned qh, qt;
	uint32_t seen[160], seen_at;
	uint64_t tx_end, air_fw, air_other;
	unsigned sent_fw, dup_dropped, q_full;
};

struct companion {				/* stock companion radio plus a PC tool that has only the package file */
	int st;
	const struct pkg *p;
	uint32_t id;
	uint8_t ctr, ask[128];
	struct route to;
	uint64_t offer_at, piece_at, clear_at;
	double duty;
	unsigned host_max;			/* longest host frame needed */
	bool gone;
	void (*heard)(const uint8_t *f, uint32_t n);	/* instead of this PC tool: the real one, bench.c */
};

struct world {
	uint64_t now;
	int n, ns;
	struct node nd[MAXN];
	struct station st[MAXS];
	struct companion co;
	double loss, link[MAXS][MAXS];		/* loss of each link, 1 = not heard; `loss` comes on top */
	double bg;				/* share of the time taken by other traffic, everywhere */
	double polite;				/* share of it that hears our frames and waits (CAD); 0 = worst case */
	uint64_t bg_next, bg_t0, bg_t1;
	struct tx tx[NTX];
	unsigned ntx;
	void (*sniff)(struct world *w, int src, const uint8_t *f, uint32_t n);
	unsigned frames[6], collisions;
	double preempt;				/* chance that the main thread runs in the middle of a worker's erase */
	unsigned both_down;			/* moments with two nodes in a trial at once */
};

extern struct image img[NIMG];
extern char fail_msg[400];
extern int failures;
extern bool verbose;
extern bool plain_cli;			/* cli() sends lines as they are */
extern unsigned cuts_in[C_NONE + 1];	/* power cuts by what was being written, all worlds */

void world_images(const char *dir);
/* flags: ZOTA_F_SECURITY makes another package out of the same patch */
void make_pkg(struct pkg *p, int from, int to, const char *patch, uint32_t ver, uint32_t floor, uint8_t flags, const char *prod);
void pkg_id(struct pkg *p);		/* after a change to the manifest */
/* What cli() adds to "fw get 1.19.1" and "fw update 1.19.1": the fingerprint of p. make_pkg() does this for its package. */
void order_means(const struct pkg *p);
void seed(uint64_t s);
double U(void);
uint32_t R(uint32_t lo, uint32_t hi);	/* lo..hi-1 */
void bad(struct world *w, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

void world_init(struct world *w, int n, const int *image);
int add_station(struct world *w, bool relay);
void link_set(struct world *w, int a, int b, double loss);	/* both ways */
void add_companion(struct world *w, const struct pkg *p, double duty);
void companion_send(struct world *w, const uint8_t *f, uint32_t n, const struct route *to);
void world_run(struct world *w, uint64_t until);
const char *cli(struct world *w, int i, bool usb, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
bool cli_ok(struct world *w, const char *r);
void power_off(struct world *w, struct node *n, uint64_t back);
bool load_usb(struct world *w, int i, const struct pkg *p);
void inject(struct world *w, const uint8_t *f, uint32_t n);
void deliver(struct world *w, int i, const uint8_t *f, uint32_t n);
void world_check(struct world *w);
uint32_t airtime(uint32_t n);
bool is(const char *r, const char *state);
uint32_t *flash_at(struct node *n, enum meshfw_area a, uint32_t off);
void place_piece(const struct pkg *p, uint32_t i, uint8_t *f, uint32_t *n, uint8_t ctr);	/* a PIECE frame */
#endif
