/* SPDX-License-Identifier: MIT
 * Signed manifest, stop record, tag tree and admission policy for mesh firmware updates.
 * No heap, no I/O, no globals. Every parser is strict: one accepted encoding per meaning.
 */
#ifndef ZOTA_H
#define ZOTA_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ZOTA_CHUNK        152u /* patch bytes in one data packet; fits a stock companion's host frame */
#define ZOTA_TAG          8u   /* truncated SHA-256 per chunk / page */
#define ZOTA_FANOUT       19u  /* tags in one index page (19 * 8 = 152) */
#define ZOTA_INLINE_MAX   4u   /* tags carried inside the manifest */
#define ZOTA_FIXED        57u  /* manifest body before the inline tags */
#define ZOTA_TRAILER      66u  /* key hint (2) + signature (64) */
#define ZOTA_MANIFEST_MAX (ZOTA_FIXED + ZOTA_INLINE_MAX * ZOTA_TAG + ZOTA_TRAILER)   /* 155 */
#define ZOTA_PATCH_MAX    (ZOTA_INLINE_MAX * ZOTA_FANOUT * ZOTA_FANOUT * ZOTA_CHUNK) /* 219488 */
#define ZOTA_IMAGE_MAX    0x400000u
#define ZOTA_KEYS         2u

enum { ZOTA_FMT_MANIFEST = 0xA1 };
enum { ZOTA_F_FULL = 1, ZOTA_F_PRERELEASE = 2, ZOTA_F_SECURITY = 4, ZOTA_F_KNOWN = 7 };

typedef enum {
	ZOTA_OK = 0,
	ZOTA_E_LEN,
	ZOTA_E_FORMAT,
	ZOTA_E_FLAGS,
	ZOTA_E_RANGE, /* parse */
	ZOTA_E_PRODUCT,
	ZOTA_E_BASE,
	ZOTA_E_OLD,
	ZOTA_E_FLOOR, /* admission, cheap */
	ZOTA_E_SPACE,
	ZOTA_E_CODEC,
	ZOTA_E_KEY,
	ZOTA_E_SIG,
	ZOTA_E_INDEX,
	ZOTA_E_PARENT,
	ZOTA_E_TAG,
	ZOTA_E_DUP,
	ZOTA_E_IO, /* transfer */
} zota_err;

struct zota_manifest {
	uint8_t flags, codec; /* codec: low nibble id, high nibble log2(window) - 8 */
	uint8_t product[4], from[4], to[32];
	uint32_t image_size, patch_size, version, floor;
	uint8_t n_inline, tags[ZOTA_INLINE_MAX][ZOTA_TAG];
	uint8_t key_hint[2];
	uint8_t sig[64];
};

struct zota_trust {
	const uint8_t *key[ZOTA_KEYS]; /* release keys; NULL: slot empty */
	uint32_t floor;                /* nothing older is accepted */
};

struct zota_node { /* what the running image knows about itself */
	uint8_t product[4], image_hash4[4];
	uint32_t version, slot_size, patch_space;
	uint16_t codecs; /* bit n: codec id n supported */
	uint8_t max_window_log2;
};

/* geometry, derived from the patch size alone */
struct zota_geom {
	uint32_t chunks, pages, tops;
	uint8_t n_inline, depth;
};
zota_err zota_geometry(uint32_t patch_size, struct zota_geom *g);

zota_err zota_parse(const uint8_t *buf, size_t len, struct zota_manifest *m);
/* writes the body; returns its length, 0 on invalid input. buf holds ZOTA_MANIFEST_MAX bytes */
size_t zota_encode_body(const struct zota_manifest *m, uint8_t *buf);
void zota_id(const uint8_t *buf, size_t body_len, uint8_t id[8]);

/* one Ed25519 check; rejects small-order keys (the all-zero key accepts anything otherwise) */
int zota_sig_ok(const uint8_t sig[64], const uint8_t pub[32], const uint8_t *body, size_t body_len);

/* cheap rejections first, no signature */
zota_err zota_admit(const struct zota_manifest *m, const struct zota_node *n, const struct zota_trust *t);
/* the manifest is signed by one of the release keys */
zota_err zota_authorise(const uint8_t *buf, size_t len, const struct zota_trust *t);

/* tag of a node of the tree; level 0 chunk, 1 page, 2 top page */
void zota_tag(const struct zota_manifest *m, uint8_t level, uint16_t index, const uint8_t *data, size_t len,
	      uint8_t tag[ZOTA_TAG]);

struct zota_io { /* staging area; level selects the region */
	int (*rd)(void *ctx, uint8_t level, uint32_t off, uint8_t *buf, uint32_t len);
	int (*wr)(void *ctx, uint8_t level, uint32_t off, const uint8_t *buf, uint32_t len);
	void *ctx;
};
/* Verify one received piece and store it. Nothing is written unless its tag matches. */
zota_err zota_put(const struct zota_manifest *m, const struct zota_io *io, uint8_t *have, uint8_t level,
		  uint16_t index, const uint8_t *data, size_t len);
/* bytes the `have` bitmap needs: chunks, then pages, then top pages */
size_t zota_have_size(const struct zota_geom *g);
int zota_has(const struct zota_geom *g, const uint8_t *have, uint8_t level, uint16_t index);

/* provided by the port: PSA on a node, a small C version on the host */
typedef struct {
	uint32_t h[8];
	uint64_t n;
	uint8_t b[64];
} zota_sha256_ctx;
void zota_sha256_init(zota_sha256_ctx *c);
void zota_sha256_update(zota_sha256_ctx *c, const void *p, size_t n);
void zota_sha256_final(zota_sha256_ctx *c, uint8_t out[32]);

#ifdef __cplusplus
}
#endif
#endif
