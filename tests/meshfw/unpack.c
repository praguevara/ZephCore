/* SPDX-License-Identifier: MIT
 * unpack <old.bin> <patch.mdz> <new.bin>: the decoder of the node, on files. */
#include "mdz.h"
#include <stdio.h>
#include <string.h>

static uint8_t old[1 << 20], patch[1 << 20], out[1 << 20];
static uint32_t old_len, patch_len, done;

static int rd_patch(void *c, uint32_t off, void *b, uint32_t n)
{
	(void)c;
	memcpy(b, patch + off, n);
	return 0;
}
static int rd_old(void *c, uint32_t off, void *b, uint32_t n)
{
	(void)c;
	memcpy(b, old + off, n);
	return 0;
}
static int rd_new(void *c, uint32_t off, void *b, uint32_t n)
{
	(void)c;
	memcpy(b, out + off, n);
	return 0;
}
static int wr_new(void *c, uint32_t off, const void *b, uint32_t n)
{
	(void)c;
	memcpy(out + off, b, n);
	done = off + n;
	return 0;
}

static uint32_t load(const char *name, uint8_t *b)
{
	FILE *f = fopen(name, "rb");
	uint32_t n = f ? (uint32_t)fread(b, 1, sizeof(old), f) : 0;

	if (f) {
		fclose(f);
	}
	return n;
}

int main(int c, char **v)
{
	static struct mdz_state s;
	const struct mdz_io io = {NULL, rd_patch, rd_old, rd_new, wr_new, NULL};
	FILE *f;

	if (c != 4 || !(old_len = load(v[1], old)) || !(patch_len = load(v[2], patch))) {
		fprintf(stderr, "unpack <old.bin> <patch.mdz> <new.bin>\n");
		return 2;
	}
	if (mdz_apply(&s, &io, patch_len, old_len, sizeof(out)) != MDZ_OK || !(f = fopen(v[3], "wb"))) {
		return 1;
	}
	return fwrite(out, 1, done, f) != done || fclose(f);
}
