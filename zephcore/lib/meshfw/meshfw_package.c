/* SPDX-License-Identifier: MIT */
/* The package in STORE. Page 0: magic, length, manifest, CRC. Then PER_PAGE pieces of 152 bytes per page, in
 * the order of their places. Which pieces are there is never stored: it follows from their tags, so no bit
 * can outlive its data (F1, F2). */
#include "meshfw_priv.h"

uint32_t mfw_tag_pieces(const struct meshfw *m)
{
	return m->geom.tops + m->geom.pages;
}

static uint32_t place_split(const struct meshfw *m, uint32_t place, uint8_t *level)
{
	if (place < m->geom.tops) {
		*level = 2;
		return place;
	}
	if (place < mfw_tag_pieces(m)) {
		*level = 1;
		return place - m->geom.tops;
	}
	*level = 0;
	return place - mfw_tag_pieces(m);
}

static uint32_t place_of(const struct meshfw *m, uint8_t level, uint32_t i)
{
	return level == 2 ? i : level == 1 ? m->geom.tops + i : mfw_tag_pieces(m) + i;
}

uint32_t mfw_place_off(uint32_t place)
{
	return (1 + place / PER_PAGE) * PAGE + place % PER_PAGE * ZOTA_CHUNK;
}

uint32_t mfw_place_len(const struct meshfw *m, uint32_t place)
{
	uint8_t level;
	uint32_t i = place_split(m, place, &level);
	uint32_t total = level == 0 ? m->manifest.patch_size
				    : (level == 1 ? m->geom.chunks : m->geom.pages) * ZOTA_TAG;

	return min32(total - i * ZOTA_CHUNK, ZOTA_CHUNK);
}

int mfw_piece_here(const struct meshfw *m, uint32_t place)
{
	uint8_t level;
	uint32_t i = place_split(m, place, &level);

	return zota_has(&m->geom, m->have, level, (uint16_t)i);
}

void mfw_have_set(struct meshfw *m, uint32_t place, int on)
{
	uint8_t level;
	uint32_t i = place_split(m, place, &level);

	i += level == 0 ? 0 : level == 1 ? m->geom.chunks : m->geom.chunks + m->geom.pages;
	if (on) {
		setb(m->have, i);
	} else {
		clrb(m->have, i);
	}
}

int mfw_store_rd(void *ctx, uint8_t level, uint32_t off, uint8_t *b, uint32_t n)
{
	struct meshfw *m = ctx;

	return area_read(m, MESHFW_STORE,
			 mfw_place_off(place_of(m, level, off / ZOTA_CHUNK)) + off % ZOTA_CHUNK, b, n);
}

static int store_wr(void *ctx, uint8_t level, uint32_t off, const uint8_t *b, uint32_t n)
{
	struct meshfw *m = ctx;
	uint8_t x[ZOTA_CHUNK];

	memset(x, 0xff, sizeof(x));
	memcpy(x, b, n);
	if (mfw_put_flash(m, MESHFW_STORE, mfw_place_off(place_of(m, level, off / ZOTA_CHUNK)), x,
			  (n + 3) & ~3u)) {
		m->store_dirty = 1; /* cells hold something else: the scan clears the page */
		return -1;
	}
	return 0;
}

static struct zota_io store_io(struct meshfw *m)
{
	struct zota_io io = {mfw_store_rd, store_wr, m};

	return io;
}

/* 1 good, 0 wrong, -1 cannot say because its tag page is missing */
int mfw_piece_ok(struct meshfw *m, uint32_t place, const uint8_t *d)
{
	uint8_t level, want[ZOTA_TAG], got[ZOTA_TAG];
	uint32_t i = place_split(m, place, &level);

	if (level == m->geom.depth) {
		memcpy(want, m->manifest.tags[i], ZOTA_TAG);
	} else if (!mfw_piece_here(m, place_of(m, level + 1, i / ZOTA_FANOUT)) ||
		   mfw_store_rd(m, level + 1, i * ZOTA_TAG, want, ZOTA_TAG)) {
		return -1;
	}
	zota_tag(&m->manifest, level, (uint16_t)i, d, mfw_place_len(m, place), got);
	return !memcmp(want, got, ZOTA_TAG);
}

/* F18, F19: only a verified piece of the package at hand reaches flash */
zota_err mfw_piece_put(struct meshfw *m, uint32_t place, const uint8_t *d, uint32_t n)
{
	struct zota_io io = store_io(m);
	uint8_t level;
	uint32_t i = place_split(m, place, &level);
	zota_err e = zota_put(&m->manifest, &io, m->have, level, (uint16_t)i, d, n);

	if (!e) {
		m->pieces_here++;
	}
	return e;
}

bool mfw_for_this_build(const struct meshfw *m)
{
	return m->package != PKG_NONE && m->image_sha_ok && !memcmp(m->manifest.product, m->product4, 4) &&
	       !memcmp(m->manifest.from, m->image_sha, 4);
}

bool mfw_goal_here(const struct meshfw *m)
{
	return m->cfg.goal && mfw_for_this_build(m) && m->manifest.version == m->cfg.goal;
}

const uint8_t *mfw_release_key(const struct meshfw *m, unsigned i)
{
	static const uint8_t none[32];
	const uint8_t *k = m->key[i][0] ? m->key[i] + 1 : i < m->nkeys ? m->keys[i] : none;

	return memcmp(k, none, sizeof(none)) ? k : NULL;
}

static void trust_fill(const struct meshfw *m, struct zota_trust *t)
{
	memset(t, 0, sizeof(*t));
	t->floor = m->cfg.floor;
	for (unsigned i = 0; i < ZOTA_KEYS; i++) {
		t->key[i] = mfw_release_key(m, i);
	}
}

const char *mfw_refusal(zota_err e)
{
	switch (e) {
	case ZOTA_E_PRODUCT:
		return "made for another board";
	case ZOTA_E_BASE:
		return "made for another build";
	case ZOTA_E_OLD:
		return "not newer";
	case ZOTA_E_FLOOR:
		return "below the floor";
	case ZOTA_E_SPACE:
		return "does not fit";
	case ZOTA_E_CODEC:
		return "in a patch format this node does not know";
	case ZOTA_E_KEY:
		return "signer unknown";
	case ZOTA_E_SIG:
		return "signature wrong";
	default:
		return "not a valid package";
	}
}

/* Room for the pieces and the image. Anyone who stores a package needs this; if it is for this build, also a
 * patch format that we can read. */
zota_err mfw_package_fits(struct meshfw *m, const struct zota_manifest *n)
{
	struct zota_geom g;
	uint32_t pages = area_size(m, MESHFW_STORE) / PAGE;

	if (zota_geometry(n->patch_size, &g)) {
		return ZOTA_E_RANGE;
	}
	bool ours = !memcmp(n->product, m->product4, 4) && !memcmp(n->from, m->image_sha, 4);

	if (n->codec < 1 || n->codec > 2 || (ours && !(MDZ_CODECS >> n->codec & 1)) ||
	    (n->flags & ZOTA_F_FULL)) {
		return ZOTA_E_CODEC;
	}
	if (pages < 2 || g.chunks + g.pages + g.tops > min32((pages - 1) * PER_PAGE, MAXP) ||
	    n->image_size > area_size(m, MESHFW_STAGE)) {
		return ZOTA_E_SPACE;
	}
	return ZOTA_OK;
}

/* Everything about a package for this node, except the signature */
zota_err mfw_package_admit(struct meshfw *m, const struct zota_manifest *n)
{
	struct zota_node me = {.version = m->version,
			       .slot_size = UINT32_MAX,
			       .patch_space = UINT32_MAX,
			       .codecs = 0xffff,
			       .max_window_log2 = 255};
	struct zota_trust t;
	zota_err e;

	trust_fill(m, &t);
	memcpy(me.product, m->product4, 4);
	memcpy(me.image_hash4, m->image_sha, 4);
	e = zota_admit(n, &me, &t);
	return e ? e : mfw_package_fits(m, n);
}

zota_err mfw_package_signed(struct meshfw *m, const uint8_t *raw, uint32_t len)
{
	struct zota_trust t;

	trust_fill(m, &t);
	return zota_authorise(raw, len, &t);
}

/* F10 */
bool mfw_version_refused(const struct meshfw *m, uint32_t ver)
{
	return m->cfg.failed && ver <= m->cfg.failed && !(m->cfg.force && ver == m->cfg.goal);
}

static void package_set(struct meshfw *m, const uint8_t *raw, uint32_t len, const struct zota_manifest *n)
{
	uint8_t id[8];

	memcpy(m->raw, raw, len);
	m->raw_len = (uint8_t)len;
	m->manifest = *n;
	zota_geometry(n->patch_size, &m->geom);
	zota_id(raw, len - ZOTA_TRAILER, id);
	memcpy(m->package_id, id, 4);
	m->pieces = (uint16_t)(m->geom.chunks + mfw_tag_pieces(m));
	m->pieces_here = 0;
	memset(m->have, 0, sizeof(m->have));
	memset(m->rounds, 0, sizeof(m->rounds));
	m->silent_waits = m->store_dirty = m->build_tries = m->drop_pending = m->logged = 0;
	m->offer_at = m->want_at = m->last_piece = m->deadline = 0;
	m->piece_gap = 0;
	m->holder = m->silent_holder = 0;
}

void mfw_package_load(struct meshfw *m)
{
	uint8_t b[PKG_HDR];
	struct zota_manifest n;
	uint32_t len;

	m->package = PKG_NONE;
	if (area_read(m, MESHFW_STORE, 0, b, sizeof(b)) || rd32(b) != PKG_MAGIC ||
	    (len = rd32(b + 4)) > ZOTA_MANIFEST_MAX ||
	    rd32(b + sizeof(b) - 4) != mfw_crc32(b, sizeof(b) - 4) || zota_parse(b + 8, len, &n) ||
	    mfw_package_fits(m, &n) || mfw_package_signed(m, b + 8, len)) {
		return;
	}
	package_set(m, b + 8, len, &n);
	m->package = PKG_SCAN;
}

/* Take over a verified manifest. */
void mfw_package_adopt(struct meshfw *m, const uint8_t *raw, uint32_t len, const struct zota_manifest *n,
		       uint8_t loaded)
{
	package_set(m, raw, len, n);
	m->package = PKG_WIPE;
	m->image = IMAGE_NONE;
	if (m->cfg.loaded != loaded) {
		m->cfg.loaded = loaded;
		mfw_cfg_save(m);
	}
}
