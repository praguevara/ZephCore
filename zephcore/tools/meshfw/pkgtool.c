/* SPDX-License-Identifier: MIT
 * pkgtool - host half of release.py, built from the code that runs on the node (lib/meshfw), so a package
 * is made and checked with the node's own parser, tags and patch decoder.
 *
 *   pkgtool make  <product> <old.bin> <new.bin> <patch> <x.y.z> <floor x.y.z> <settings> <out.pkg>
 *   pkgtool check <pkg> <product> <old.bin> <new.bin>
 */
#include "mdz.h"
#include "zota.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void __attribute__((noreturn)) die(const char *what) { fprintf(stderr, "pkgtool: %s\n", what); exit(1); }

static uint8_t *slurp(const char *f, uint32_t *n)
{
	FILE *h = fopen(f, "rb");
	uint8_t *b = malloc(ZOTA_IMAGE_MAX + 1);

	if (!h || !b) {
		die(f);
	}
	*n = (uint32_t)fread(b, 1, ZOTA_IMAGE_MAX + 1, h);
	fclose(h);
	return b;
}

static void sha(const uint8_t *b, size_t n, uint8_t out[32])
{
	zota_sha256_ctx c;

	zota_sha256_init(&c);
	zota_sha256_update(&c, b, n);
	zota_sha256_final(&c, out);
}

static uint32_t version(const char *s)
{
	unsigned a, b, c, r = 0;
	char end;
	int n = sscanf(s, "%u.%u.%u-%u%c", &a, &b, &c, &r, &end);

	if ((n != 4 && (n != 3 || strchr(s, '-'))) || a > 255 || b > 255 || c > 255 || r > 255) {
		die("bad version");
	}
	return a << 24 | b << 16 | c << 8 | r;
}

static uint32_t count(uint32_t n, uint32_t unit) { return (n + unit - 1) / unit; }

/* Length, manifest, tag pages of every level, highest first, patch. The tags of the highest level are in the manifest. */
static int cmd_make(char **v)
{
	uint8_t raw[1 + ZOTA_MANIFEST_MAX];
	FILE *f;
	struct zota_manifest m = {0};
	struct zota_geom g;
	uint8_t h[32], *level[3];
	uint32_t len[3], n;
	uint8_t *b;

	sha((const uint8_t *)v[0], strlen(v[0]), h);
	memcpy(m.product, h, 4);
	b = slurp(v[1], &n);
	sha(b, n, h);
	memcpy(m.from, h, 4);
	b = slurp(v[2], &n);
	sha(b, n, m.to);
	m.image_size = n;
	level[0] = slurp(v[3], &len[0]);
	m.patch_size = len[0];
	m.version = version(v[4]);
	m.floor = version(v[5]);
	m.settings = (uint8_t)atoi(v[6]);
	if (len[0] < 3 || memcmp(level[0], "MZ", 2)) {
		die("not a patch");
	}
	m.codec = level[0][2]; /* its format */
	if (zota_geometry(m.patch_size, &g)) {
		die("patch size out of range");
	}
	m.n_inline = g.n_inline;
	for (uint8_t l = 0;; l++) {
		uint32_t cnt = count(len[l], ZOTA_CHUNK);
		uint8_t *up = calloc(cnt, ZOTA_TAG);

		if (!up) {
			die("memory");
		}
		for (uint32_t i = 0; i < cnt; i++) {
			uint32_t left = len[l] - i * ZOTA_CHUNK;

			zota_tag(&m, l, (uint16_t)i, level[l] + i * ZOTA_CHUNK, left < ZOTA_CHUNK ? left : ZOTA_CHUNK,
				 up + i * ZOTA_TAG);
		}
		if (l == g.depth) {
			memcpy(m.tags, up, cnt * ZOTA_TAG);
			break;
		}
		level[l + 1] = up;
		len[l + 1] = cnt * ZOTA_TAG;
	}
	n = (uint32_t)zota_encode(&m, raw + 1);
	if (!n) {
		die("inconsistent manifest");
	}
	raw[0] = (uint8_t)n;
	f = fopen(v[7], "wb");
	if (!f || fwrite(raw, 1, 1 + n, f) != 1 + n) {
		die(v[7]);
	}
	for (int l = g.depth; l >= 0; l--) {
		if (fwrite(level[l], 1, len[l], f) != len[l]) {
			die(v[7]);
		}
	}
	if (fclose(f)) {
		die(v[7]);
	}
	return 0;
}

struct mem { uint8_t *b[3], *old, *out; uint32_t nold, nout, cap; };

static int put(void *c, uint8_t l, uint32_t off, const uint8_t *b, uint32_t n)
{
	memcpy(((struct mem *)c)->b[l] + off, b, n);
	return 0;
}
static int get(void *c, uint8_t l, uint32_t off, uint8_t *b, uint32_t n)
{
	memcpy(b, ((struct mem *)c)->b[l] + off, n);
	return 0;
}
static int span(const uint8_t *from, uint32_t have, uint32_t off, void *b, uint32_t n)
{
	if (off > have || n > have - off) {
		return -1;
	}
	memcpy(b, from + off, n);
	return 0;
}
static int rd_patch(void *c, uint32_t off, void *b, uint32_t n) { memcpy(b, ((struct mem *)c)->b[0] + off, n); return 0; }
static int rd_old(void *c, uint32_t off, void *b, uint32_t n) { struct mem *m = c; return span(m->old, m->nold, off, b, n); }
static int rd_new(void *c, uint32_t off, void *b, uint32_t n) { struct mem *m = c; return span(m->out, m->nout, off, b, n); }
static int wr_new(void *c, uint32_t off, const void *b, uint32_t n)
{
	struct mem *m = c;

	if (off != m->nout || n > m->cap - off) {
		return -1;
	}
	memcpy(m->out + off, b, n);
	m->nout += n;
	return 0;
}

/* What a node does with it: parse, identify, take piece by piece, rebuild, hash. */
static int cmd_check(char **v)
{
	static struct mdz_state state;
	struct zota_manifest m;
	struct zota_geom g;
	struct mem s = {0};
	uint32_t n, nnew, at;
	uint8_t h[32], *p = slurp(v[0], &n), *new, *have;

	if (n < 1 || p[0] > n - 1 || zota_parse(p + 1, p[0], &m) || zota_geometry(m.patch_size, &g)) {
		die("not a package");
	}
	s.old = slurp(v[2], &s.nold);
	new = slurp(v[3], &nnew);
	sha((const uint8_t *)v[1], strlen(v[1]), h);
	if (memcmp(h, m.product, 4)) {
		die("made for another product");
	}
	sha(s.old, s.nold, h);
	if (memcmp(h, m.from, 4)) {
		die("made for another old image");
	}
	const uint32_t len[3] = {m.patch_size, g.pages ? g.chunks * ZOTA_TAG : 0, g.tops ? g.pages * ZOTA_TAG : 0};
	const struct zota_io io = {get, put, &s};

	have = calloc(1, zota_have_size(&g));
	for (int l = 0; l < 3; l++) {
		s.b[l] = calloc(1, len[l] + 1);
	}
	at = 1u + p[0];
	if (!have || n - at != len[0] + len[1] + len[2]) {
		die("wrong length");
	}
	for (int l = 2; l >= 0; l--) {
		for (uint32_t off = 0; off < len[l]; off += ZOTA_CHUNK) {
			uint32_t z = len[l] - off < ZOTA_CHUNK ? len[l] - off : ZOTA_CHUNK;

			if (zota_put(&m, &io, have, (uint8_t)l, (uint16_t)(off / ZOTA_CHUNK), p + at, z)) {
				die("a piece does not match its tag");
			}
			at += z;
		}
	}
	if (m.patch_size < 3 || s.b[0][2] != m.codec) {
		die("the manifest names another patch format");
	}
	s.cap = m.image_size;
	s.out = malloc(s.cap + 1);
	const struct mdz_io d = {&s, rd_patch, rd_old, rd_new, wr_new, NULL};

	if (!s.out || mdz_apply(&state, &d, m.patch_size, s.nold, m.image_size)) {
		die("the patch does not decode");
	}
	sha(s.out, s.nout, h);
	if (s.nout != nnew || memcmp(s.out, new, nnew) || memcmp(h, m.to, 32)) {
		die("the rebuilt image is not the new build");
	}
	/* vector_ok() and the product string of meshfw.c: a node checks both before it installs */
	struct mdz_info in;
	const uint8_t *img[2] = {s.old, new}, *code[2];
	const uint32_t size[2] = {s.nold, nnew}, plen = (uint32_t)strlen(v[1]) + 1;
	int named = 0;

	if (mdz_info(&d, m.patch_size, &in)) {
		die("the patch has no header");
	}
	static const uint8_t mcuboot[4] = {0x3d, 0xb8, 0xf3, 0x96};
	int signed_images = size[0] > 4 && size[1] > 4 && !memcmp(img[0], mcuboot, 4) && !memcmp(img[1], mcuboot, 4);

	for (int i = 0; i < 2 && !signed_images; i++) {
		uint32_t sp, pc, pos;

		if (size[i] < 8) {
			die("image too short");
		}
		memcpy(&sp, img[i], 4);
		memcpy(&pc, img[i] + 4, 4);
		pos = pc - 1 - in.base;
		if (!(pc & 1) || pos >= size[i] - 6 || sp - in.ram - 1 >= in.ram_len) {
			die("a reset vector does not point into its image");
		}
		code[i] = img[i] + pos;
	}
	if (!signed_images && memcmp(code[0], code[1], 6)) {
		die("the images start with different code: nodes would refuse to install");
	}
	for (uint32_t i = 0; !named && i + plen <= nnew; i++) {
		named = !memcmp(new + i, v[1], plen);
	}
	if (!named) {
		die("the new image does not name the product");
	}
	printf("%u %u %u\n", (unsigned)(g.chunks + g.pages + g.tops), (unsigned)m.patch_size, (unsigned)m.image_size);
	return 0;
}

int main(int c, char **v)
{
	if (c == 10 && !strcmp(v[1], "make")) {
		return cmd_make(v + 2);
	}
	if (c == 6 && !strcmp(v[1], "check")) {
		return cmd_check(v + 2);
	}
	fprintf(stderr, "usage: see the head of pkgtool.c\n");
	return 2;
}
