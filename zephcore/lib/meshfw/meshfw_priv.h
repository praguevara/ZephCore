/* SPDX-License-Identifier: MIT */
/* What the files of the core share. Not for users of the library: they include meshfw.h.
 *
 * Threads: the main thread owns everything except what the running job owns. A job is started by the main
 * thread (job_start) and belongs to the worker until job_done is set. Records in STATE are written by the
 * main thread only.
 *
 * Rule names in comments (F1, P2-7 ...) are explained in docs/MESHFW.md. */
#ifndef MESHFW_PRIV_H
#define MESHFW_PRIV_H
#include "meshfw.h"
#include "mdz.h"
#include "zota.h"

#include <stdio.h>
#include <string.h>

#define PAGE     MESHFW_PAGE
#define PER_PAGE (PAGE / ZOTA_CHUNK) /* pieces in one flash page: 26 in 4 KB */
#define MAXP     1536u               /* pieces in one package: the largest patch of zota.h has 1524 */
#define MIN_MS   60000ull
#define HOUR     3600000ull

#define DUTY_MIN      1u /* in 0.1 % */
#define DUTY_DEFAULT  50u
#define DUTY_MAX      1000u /* the radio has its own limit: set dutycycle */
#define TRIAL_MIN     (24 * HOUR)
#define TRIAL_MAX     (72 * HOUR)
#define BASELINE_MS   (5 * MIN_MS)
#define ASK_LIMIT_MS  (30 * MIN_MS)
#define AUTO_RETRY_MS (30 * MIN_MS)
#define ROUTE_HOPS    4u /* repeaters, and bytes of patch, on a route without `force` */
#define ROUTE_BYTES   20480u
#define LOW_MV        3500u
#define BUILD_TRIES   3u
#define ROUNDS        2u /* different routes a holder serves in turn */
#define NEIGHBOURS    8u
#define EVENTS        6u

enum { FLAG_TRIAL = 1, FLAG_ASK = 2, FLAG_END = 4, FLAG_ALL = 7 };
/* the package in STORE: being cleared for, unknown (look at every piece), some pieces, all pieces */
enum { PKG_NONE, PKG_WIPE, PKG_SCAN, PKG_PART, PKG_FULL };
/* cfg.install: what the next boot should find */
enum { INSTALL_NONE, INSTALL_ARMED, INSTALL_LEAVING, INSTALL_BACK };
/* install or way back in progress */
enum { PHASE_NONE, PHASE_ASK, PHASE_VERIFY, PHASE_ARM, PHASE_BACK, PHASE_RESET };
enum { IMAGE_NONE, IMAGE_UNKNOWN, IMAGE_READY }; /* rebuilt image */
enum { ROUND_OFF, ROUND_NEW, ROUND_RUNNING };
enum {
	JOB_NONE,
	JOB_SELF,   /* hash the running image */
	JOB_WIPE,   /* clear STORE for a new package */
	JOB_DROP,   /* void the package */
	JOB_SCAN,   /* find the good pieces */
	JOB_BUILD,  /* rebuild the new image */
	JOB_VERIFY, /* hash and check it */
	JOB_ARM,    /* file the install with the loader */
	JOB_BACK,   /* file the way back */
	JOB_SPARE,  /* erase the spare record page */
};
enum { JOB_E_HASH = -1, JOB_E_VECTOR = -2, JOB_E_PRODUCT = -3, JOB_E_ABORT = -4, JOB_E_PATCH = -5 };
enum {
	EVENT_NONE,
	EVENT_TRIAL,
	EVENT_CONFIRM,
	EVENT_BACK,
	EVENT_HEALTH,
	EVENT_IDENT,
	EVENT_STARTS,
	EVENT_NOTRUN,
	EVENT_GOT,
	EVENT_LOAD,
	EVENT_N
};
enum { REC_PAGE = 1, REC_CFG, REC_LOG };

/* Settings and the open install, as stored */
struct cfg {
	uint32_t node_id;
	uint32_t floor;  /* nothing older is accepted */
	uint32_t failed; /* highest release that failed its health check here */
	uint32_t goal;   /* release asked for with fw get, and the fingerprint of its package */
	uint8_t goal_id[ZOTA_ID];
	uint32_t from, to;    /* of the open install */
	uint32_t back_to;     /* release that fw back returns to */
	uint16_t boots, duty; /* duty in 0.1 % */
	uint8_t share, lock, force, install, waive, loaded, pause_h;
	struct meshfw_path route;             /* from here to the holder; count 0 = zero hop */
	uint8_t auto_install;                 /* fw update: install as soon as the image is checked */
	uint8_t from_settings, back_settings; /* how `from` and `back_to` store their settings */
};

/* What one route asked this holder for */
struct round {
	struct meshfw_path to;
	uint8_t state;
	uint16_t cursor;
	uint8_t wanted[MAXP / 8];
};

struct event {
	uint32_t ver;
	uint16_t hours;
	uint8_t boot, code;
};

struct meshfw {
	struct meshfw_port port;
	const char *product;
	uint32_t version;
	uint8_t settings;
	uint64_t boot, now, wake;
	uint8_t product4[4];                 /* start of the hash of the product name */
	uint8_t image_sha[32], image_sha_ok; /* of the running image */
	uint8_t enrolled;                    /* it can take updates; else why not: */
	int preflight;
	uint8_t trial, checked_id;

	/* records */
	struct cfg cfg;
	struct event events[EVENTS];
	uint32_t rec_seq;
	uint8_t rec_page, rec_next, rec_spare_ok, cfg_dirty;

	/* package */
	struct zota_manifest manifest;
	struct zota_geom geom;
	uint8_t raw[ZOTA_MANIFEST_MAX], raw_len; /* the manifest as it came */
	uint8_t id[ZOTA_ID];                     /* its fingerprint; frames carry the first 4 bytes */
	uint8_t package;
	uint8_t store_dirty, drop_pending, logged;
	uint16_t pieces, pieces_here;
	uint8_t have[MAXP / 8 + 1]; /* zota's order: chunks, pages, tops */
	uint8_t image, build_tries;

	/* worker. The main thread sets job last, the worker job_done: whoever reads them sees all that came
	 * before. */
	_Atomic uint8_t job, job_done, abort;
	int job_rc;
	uint32_t step, match;
	zota_sha256_ctx sha;

	/* as a target */
	uint32_t holder, silent_holder;
	uint64_t query_at, want_at, deadline, last_piece, last_want;
	uint32_t piece_gap;
	uint8_t query_tries, silent_waits;

	/* as a holder */
	struct round rounds[ROUNDS];
	struct meshfw_path offer_to;
	uint8_t round_at;
	uint16_t sent_day;
	uint64_t offer_at, piece_at, day_end;

	/* radio */
	uint8_t frame_ctr, hello_flags, hellos;
	uint64_t hello_at, pause_end, clear_at, free_at;
	uint16_t air_ms[61]; /* per minute */
	uint32_t air_min;
	struct {
		uint32_t id;
		uint64_t until;
	} neighbours[NEIGHBOURS];

	/* install and trial */
	uint8_t phase, install_force, proofs, second_half;
	uint64_t object_end, base_end, ask_end, probe_at, retry_at, auto_at;
	const char *note;

	/* fw load */
	uint8_t load_buf[ZOTA_CHUNK], loading;
	uint32_t load_off;
	uint16_t load_fill, load_place;
	uint64_t load_end;
};

/* page 0 of STORE */
#define PKG_MAGIC 0x3246574Du /* "MWF2" */
#define PKG_HDR   (8 + ((ZOTA_MANIFEST_MAX + 3) & ~3u) + 4)

/* ---- small things ---- */

static inline uint32_t rd32(const uint8_t *p)
{
	return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline void wr32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static inline uint32_t min32(uint32_t a, uint32_t b)
{
	return a < b ? a : b;
}

static inline int getb(const uint8_t *b, uint32_t i)
{
	return b[i / 8] >> (i % 8) & 1;
}

static inline void setb(uint8_t *b, uint32_t i)
{
	b[i / 8] |= (uint8_t)(1u << (i % 8));
}

static inline void clrb(uint8_t *b, uint32_t i)
{
	b[i / 8] &= (uint8_t) ~(1u << (i % 8));
}

static inline uint64_t uptime(const struct meshfw *m)
{
	return m->now - m->boot;
}

/* lo to hi - 1 */
static inline uint32_t random_in(struct meshfw *m, uint32_t lo, uint32_t hi)
{
	return lo + m->port.rand32(m->port.ctx) % (hi - lo);
}

static inline bool paused(const struct meshfw *m)
{
	return m->cfg.pause_h != 0;
}

/* meshfw_tick() wants to run again at t */
static inline void wake_at(struct meshfw *m, uint64_t t)
{
	if (t < m->wake) {
		m->wake = t;
	}
}

static inline bool is_due(const struct meshfw *m, uint64_t t)
{
	return t && m->now >= t;
}

static inline int area_read(struct meshfw *m, enum meshfw_area a, uint32_t off, void *b, uint32_t n)
{
	return m->port.read(m->port.ctx, a, off, b, n);
}

static inline int area_write(struct meshfw *m, enum meshfw_area a, uint32_t off, const void *b, uint32_t n)
{
	return m->port.write(m->port.ctx, a, off, b, n);
}

static inline int area_erase(struct meshfw *m, enum meshfw_area a, uint32_t off)
{
	return m->port.erase(m->port.ctx, a, off);
}

static inline uint32_t area_size(const struct meshfw *m, enum meshfw_area a)
{
	return m->port.size(m->port.ctx, a);
}

/* meshfw_records.c */
bool mfw_is_blank(const uint8_t *p, uint32_t n);
uint32_t mfw_crc32(const uint8_t *p, uint32_t n);
int mfw_put_flash(struct meshfw *m, enum meshfw_area a, uint32_t off, const uint8_t *b, uint32_t n);
int mfw_rec_save(struct meshfw *m, uint8_t type);
int mfw_cfg_save(struct meshfw *m);
void mfw_log_event(struct meshfw *m, uint8_t code, uint32_t ver);
int mfw_rec_load(struct meshfw *m);

/* meshfw_package.c */
uint32_t mfw_tag_pieces(const struct meshfw *m);
uint32_t mfw_place_off(uint32_t place);
uint32_t mfw_place_len(const struct meshfw *m, uint32_t place);
int mfw_piece_here(const struct meshfw *m, uint32_t place);
void mfw_have_set(struct meshfw *m, uint32_t place, int on);
int mfw_store_rd(void *ctx, uint8_t level, uint32_t off, uint8_t *b, uint32_t n);
int mfw_piece_ok(struct meshfw *m, uint32_t place, const uint8_t *d);
zota_err mfw_piece_put(struct meshfw *m, uint32_t place, const uint8_t *d, uint32_t n);
bool mfw_for_this_build(const struct meshfw *m);
bool mfw_goal_here(const struct meshfw *m);
const char *mfw_refusal(zota_err e);
zota_err mfw_package_fits(struct meshfw *m, const struct zota_manifest *n);
zota_err mfw_package_admit(struct meshfw *m, const struct zota_manifest *n);
bool mfw_version_refused(const struct meshfw *m, uint32_t ver);
void mfw_package_load(struct meshfw *m);
void mfw_package_adopt(struct meshfw *m, const uint8_t *raw, uint32_t len, const struct zota_manifest *n,
		       uint8_t loaded);

/* meshfw_worker.c */
void mfw_job_start(struct meshfw *m, uint8_t job);

/* meshfw_radio.c */
void mfw_neighbour_set(struct meshfw *m, uint32_t id, uint64_t ms);
uint32_t mfw_neighbour_busy(const struct meshfw *m);
uint32_t mfw_air_used(struct meshfw *m);
uint32_t mfw_air_cost(const struct meshfw *m, uint32_t n, const struct meshfw_path *to);
int mfw_transmit(struct meshfw *m, uint8_t *f, uint32_t n, const struct meshfw_path *to);
uint32_t mfw_path_put(uint8_t *f, const struct meshfw_path *p, bool turn);
uint32_t mfw_path_get(const uint8_t *f, uint32_t len, struct meshfw_path *p);
uint8_t mfw_my_flags(const struct meshfw *m);
void mfw_hello_soon(struct meshfw *m, uint8_t flags, uint32_t wait);

/* meshfw_transfer.c */
void mfw_radio_tick(struct meshfw *m);
void mfw_query_start(struct meshfw *m);

/* meshfw_install.c */
void mfw_trial_leave(struct meshfw *m, uint8_t code);
int mfw_trial_confirm(struct meshfw *m);
void mfw_trial_tick(struct meshfw *m);
void mfw_ask_tick(struct meshfw *m);
const char *mfw_install_refusal(struct meshfw *m, bool lowbat, bool force);
void mfw_install_start(struct meshfw *m, bool force);
void mfw_auto_tick(struct meshfw *m);
void mfw_restart_soon(struct meshfw *m);
void mfw_arm_prepare(struct meshfw *m);
void mfw_boot_check(struct meshfw *m, enum meshfw_boot b);

/* meshfw_text.c */
void mfw_reply(struct meshfw *m, char *r, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
const char *mfw_ver_text(uint32_t v);
bool mfw_take_number(const char **s, uint32_t max, uint32_t *v);
uint32_t mfw_take_version(const char **s);
bool mfw_take_word(const char **s, const char *w);
int mfw_hex1(char c);
int mfw_hex2(const char *s);
const char *mfw_hex(char *out, const uint8_t *b, uint32_t n);
bool mfw_take_id(const char **s, uint8_t id[ZOTA_ID]);
bool mfw_tenths(const char *s, uint32_t *v);

/* meshfw_load.c */
void mfw_cmd_load(struct meshfw *m, const char *a, bool usb, char *r);
extern const struct meshfw_path MFW_ZERO_HOP;

#endif
