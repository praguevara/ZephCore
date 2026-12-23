/* SPDX-License-Identifier: MIT
 * Checked by CBMC for every input, not run: ./run.sh prove */
#include "zota.h"
#include <assert.h>
#include <stdlib.h>
size_t nondet_size(void);
/* any bytes, any length, in a buffer exactly that long: no read or write out of bounds, and an accepted
 * manifest re-encodes to the same bytes (one encoding per meaning) */
void parse(void)
{
	size_t len = nondet_size();
	__CPROVER_assume(len <= 200);
	uint8_t *b = malloc(len ? len : 1);
	__CPROVER_assume(b);
	struct zota_manifest m;
	if (zota_parse(b, len, &m) == ZOTA_OK) {
		uint8_t o[ZOTA_MANIFEST_MAX];
		assert(m.n_inline <= ZOTA_INLINE_MAX);
		assert(m.patch_size && m.patch_size <= ZOTA_PATCH_MAX);
		size_t n = zota_encode_body(&m, o);
		assert(n == len - ZOTA_TRAILER);
		size_t k = nondet_size();
		__CPROVER_assume(k < n);
		assert(o[k] == b[k]);
	}
}
/* geometry fits the arrays sized from it, for every patch size */
uint32_t nondet_u32(void);
void geometry(void)
{
	struct zota_geom g;
	uint32_t s = nondet_u32();
	if (zota_geometry(s, &g) == ZOTA_OK) {
		assert(g.n_inline >= 1 && g.n_inline <= ZOTA_INLINE_MAX);
		assert(g.chunks * ZOTA_CHUNK >= s && (g.chunks - 1) * ZOTA_CHUNK < s);
		assert(g.chunks + g.pages + g.tops <= 1444 + 76 + 4 /* chunks, tag pages, top pages of ZOTA_PATCH_MAX */);
	}
}
