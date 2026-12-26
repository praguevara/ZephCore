/* SPDX-License-Identifier: MIT */
#include "zota.h"
#include <string.h>

static void put24(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
}
static void put32(uint8_t *p, uint32_t v)
{
	put24(p, v);
	p[3] = (uint8_t)(v >> 24);
}
static uint32_t get24(const uint8_t *p)
{
	return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16;
}
static uint32_t get32(const uint8_t *p)
{
	return get24(p) | (uint32_t)p[3] << 24;
}
static uint32_t divup(uint32_t a, uint32_t b)
{
	return (a + b - 1) / b;
}
static int zero(const uint8_t *p, size_t n)
{
	uint8_t x = 0;
	while (n--) {
		x |= *p++;
	}
	return x == 0;
}

zota_err zota_geometry(uint32_t patch_size, struct zota_geom *g)
{
	if (patch_size == 0 || patch_size > ZOTA_PATCH_MAX) {
		return ZOTA_E_RANGE;
	}
	g->chunks = divup(patch_size, ZOTA_CHUNK);
	g->pages = divup(g->chunks, ZOTA_FANOUT);
	if (g->pages <= ZOTA_INLINE_MAX) {
		g->tops = 0;
		g->depth = 1;
		g->n_inline = (uint8_t)g->pages;
	} else {
		g->tops = divup(g->pages, ZOTA_FANOUT);
		g->depth = 2;
		g->n_inline = (uint8_t)g->tops;
	}
	return ZOTA_OK;
}

static zota_err check_fields(const struct zota_manifest *m, struct zota_geom *g)
{
	if (m->flags & ~ZOTA_F_KNOWN) {
		return ZOTA_E_FLAGS;
	}
	if (!!(m->flags & ZOTA_F_FULL) != zero(m->from, 4)) {
		return ZOTA_E_FLAGS;
	}
	if (m->image_size == 0 || m->image_size > ZOTA_IMAGE_MAX) {
		return ZOTA_E_RANGE;
	}
	if (m->patch_size > m->image_size) {
		return ZOTA_E_RANGE;
	}
	if (m->floor > m->version || m->version == 0) {
		return ZOTA_E_RANGE;
	}
	zota_err e = zota_geometry(m->patch_size, g);
	if (e) {
		return e;
	}
	return m->n_inline == g->n_inline ? ZOTA_OK : ZOTA_E_LEN;
}

zota_err zota_parse(const uint8_t *b, size_t len, struct zota_manifest *m)
{
	struct zota_geom g;
	if (len < ZOTA_FIXED + ZOTA_TAG || len > ZOTA_MANIFEST_MAX) {
		return ZOTA_E_LEN;
	}
	if ((len - ZOTA_FIXED) % ZOTA_TAG) {
		return ZOTA_E_LEN;
	}
	if (b[0] != ZOTA_FMT_MANIFEST) {
		return ZOTA_E_FORMAT;
	}
	memset(m, 0, sizeof(*m));
	m->flags = b[1];
	m->codec = b[2];
	memcpy(m->product, b + 3, 4);
	memcpy(m->from, b + 7, 4);
	memcpy(m->to, b + 11, 32);
	m->image_size = get24(b + 43);
	m->patch_size = get24(b + 46);
	m->version = get32(b + 49);
	m->floor = get32(b + 53);
	m->settings = b[57];
	m->n_inline = (uint8_t)((len - ZOTA_FIXED) / ZOTA_TAG);
	memcpy(m->tags, b + ZOTA_FIXED, (size_t)m->n_inline * ZOTA_TAG);
	return check_fields(m, &g);
}

size_t zota_encode(const struct zota_manifest *m, uint8_t *b)
{
	struct zota_geom g;
	if (check_fields(m, &g)) {
		return 0;
	}
	b[0] = ZOTA_FMT_MANIFEST;
	b[1] = m->flags;
	b[2] = m->codec;
	memcpy(b + 3, m->product, 4);
	memcpy(b + 7, m->from, 4);
	memcpy(b + 11, m->to, 32);
	put24(b + 43, m->image_size);
	put24(b + 46, m->patch_size);
	put32(b + 49, m->version);
	put32(b + 53, m->floor);
	b[57] = m->settings;
	memcpy(b + ZOTA_FIXED, m->tags, (size_t)m->n_inline * ZOTA_TAG);
	return ZOTA_FIXED + (size_t)m->n_inline * ZOTA_TAG;
}

void zota_id(const uint8_t *b, size_t len, uint8_t id[ZOTA_ID])
{
	zota_sha256_ctx c;
	uint8_t h[32];
	zota_sha256_init(&c);
	zota_sha256_update(&c, b, len);
	zota_sha256_final(&c, h);
	memcpy(id, h, ZOTA_ID);
}

zota_err zota_admit(const struct zota_manifest *m, const struct zota_node *n, uint32_t floor)
{
	if (memcmp(m->product, n->product, 4)) {
		return ZOTA_E_PRODUCT;
	}
	if (!(m->flags & ZOTA_F_FULL) && memcmp(m->from, n->image_hash4, 4)) {
		return ZOTA_E_BASE;
	}
	if (m->version <= n->version) {
		return ZOTA_E_OLD;
	}
	if (m->version < floor) {
		return ZOTA_E_FLOOR;
	}
	if (m->image_size > n->slot_size || m->patch_size > n->patch_space) {
		return ZOTA_E_SPACE;
	}
	if (!(n->codecs >> (m->codec & 15) & 1) || (m->codec >> 4) + 8 > n->max_window_log2) {
		return ZOTA_E_CODEC;
	}
	return ZOTA_OK;
}

void zota_tag(const struct zota_manifest *m, uint8_t level, uint16_t index, const uint8_t *d, size_t n,
	      uint8_t tag[ZOTA_TAG])
{
	/* salted with the image pair, level and index: no reuse of work across updates or positions */
	uint8_t head[19], h[32];
	zota_sha256_ctx c;
	head[0] = level;
	head[1] = (uint8_t)index;
	head[2] = (uint8_t)(index >> 8);
	memcpy(head + 3, m->to, 8);
	memcpy(head + 11, m->from, 4);
	memcpy(head + 15, m->product, 4);
	zota_sha256_init(&c);
	zota_sha256_update(&c, head, sizeof(head));
	zota_sha256_update(&c, d, n);
	zota_sha256_final(&c, h);
	memcpy(tag, h, ZOTA_TAG);
}

static uint32_t count_at(const struct zota_geom *g, uint8_t level)
{
	return level == 0 ? g->chunks : level == 1 ? g->pages : level == 2 ? g->tops : 0;
}

static uint32_t len_at(const struct zota_manifest *m, const struct zota_geom *g, uint8_t level, uint32_t i)
{
	uint32_t total = level == 0 ? m->patch_size : count_at(g, level - 1) * ZOTA_TAG;
	uint32_t off = i * ZOTA_CHUNK;
	return total - off < ZOTA_CHUNK ? total - off : ZOTA_CHUNK;
}

static uint32_t bit_at(const struct zota_geom *g, uint8_t level, uint32_t i)
{
	return level == 0 ? i : level == 1 ? g->chunks + i : g->chunks + g->pages + i;
}

size_t zota_have_size(const struct zota_geom *g)
{
	return (g->chunks + g->pages + g->tops + 7) / 8;
}

int zota_has(const struct zota_geom *g, const uint8_t *have, uint8_t level, uint16_t i)
{
	uint32_t b = bit_at(g, level, i);
	return have[b / 8] >> (b % 8) & 1;
}

static zota_err expected_tag(const struct zota_manifest *m, const struct zota_geom *g,
			     const struct zota_io *io, const uint8_t *have, uint8_t level, uint32_t i,
			     uint8_t tag[ZOTA_TAG])
{
	if (level == g->depth) {
		memcpy(tag, m->tags[i], ZOTA_TAG);
		return ZOTA_OK;
	}
	if (!zota_has(g, have, level + 1, (uint16_t)(i / ZOTA_FANOUT))) {
		return ZOTA_E_PARENT;
	}
	return io->rd(io->ctx, level + 1, i * ZOTA_TAG, tag, ZOTA_TAG) ? ZOTA_E_IO : ZOTA_OK;
}

zota_err zota_put(const struct zota_manifest *m, const struct zota_io *io, uint8_t *have, uint8_t level,
		  uint16_t i, const uint8_t *d, size_t n)
{
	struct zota_geom g;
	uint8_t want[ZOTA_TAG], got[ZOTA_TAG];
	zota_err e = zota_geometry(m->patch_size, &g);
	if (e) {
		return e;
	}
	if (i >= count_at(&g, level)) {
		return ZOTA_E_INDEX;
	}
	if (n != len_at(m, &g, level, i)) {
		return ZOTA_E_LEN;
	}
	if (zota_has(&g, have, level, i)) {
		return ZOTA_E_DUP;
	}
	if ((e = expected_tag(m, &g, io, have, level, i, want)) != ZOTA_OK) {
		return e;
	}
	zota_tag(m, level, i, d, n, got);
	if (memcmp(want, got, ZOTA_TAG)) {
		return ZOTA_E_TAG;
	}
	if (io->wr(io->ctx, level, (uint32_t)i * ZOTA_CHUNK, d, (uint32_t)n)) {
		return ZOTA_E_IO;
	}
	uint32_t b = bit_at(&g, level, i);
	have[b / 8] |= (uint8_t)(1u << (b % 8));
	return ZOTA_OK;
}
