/* SPDX-License-Identifier: MIT
 * Damaged patches against the decoder of the node: it must end, in time, and touch nothing but its own memory (ASan looks).
 *   fuzz_mdz <seconds> <seed> <old.bin> <patch.mdz> [<old.bin> <patch.mdz>]... */
#include "mdz.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_NEW (1u << 20)

static uint8_t *old, *patch, *out;
static uint32_t old_len, patch_len, done, limit;
static uint64_t work, calls, most;
static long die_at; /* the call that fails, or -1 */
static uint64_t rng;

static uint32_t rnd(uint32_t n)
{
	rng = rng * 6364136223846793005u + 1442695040888963407u;
	return (uint32_t)((rng >> 33) % n);
}

static void need(int ok, const char *what)
{
	if (!ok) {
		printf("FAIL fuzz_mdz: %s\n", what);
		exit(1);
	}
}

static int used(uint32_t n)
{
	work += n;
	return die_at >= 0 && calls++ >= (uint64_t)die_at;
}

static int rd_patch(void *c, uint32_t off, void *b, uint32_t n)
{
	(void)c;
	need(off <= patch_len && n <= patch_len - off, "reads behind the patch");
	memcpy(b, patch + off, n);
	return used(n);
}

static int rd_old(void *c, uint32_t off, void *b, uint32_t n)
{
	(void)c;
	need(off <= old_len && n <= old_len - off, "reads behind the old image");
	memcpy(b, old + off, n);
	return used(n);
}

static int rd_new(void *c, uint32_t off, void *b, uint32_t n)
{
	(void)c;
	need(off <= done && n <= done - off, "reads what it has not written");
	memcpy(b, out + off, n);
	return used(n);
}

static int wr_new(void *c, uint32_t off, const void *b, uint32_t n)
{
	(void)c;
	need(off == done && n <= limit - off, "writes out of order or too much");
	memcpy(out + off, b, n);
	done += n;
	return used(n);
}

static uint8_t *load(const char *name, uint32_t *n)
{
	FILE *f = fopen(name, "rb");
	uint8_t *b = malloc(1 << 20);

	need(f && b, name);
	*n = (uint32_t)fread(b, 1, 1 << 20, f);
	fclose(f);
	return b;
}

static int decode(uint32_t max)
{
	static const struct mdz_io io = {NULL, rd_patch, rd_old, rd_new, wr_new, NULL};
	struct mdz_state *s = malloc(sizeof(*s));
	int r;

	memset(s, 0xa5, sizeof(*s));
	done = 0;
	work = calls = 0;
	limit = max;
	r = mdz_apply(s, &io, patch_len, old_len, max);
	free(s);
	most = work > most ? work : most;
	return r;
}

int main(int c, char **v)
{
	unsigned long runs = 0, good = 0;
	time_t end;

	if (c < 5) {
		return 2;
	}
	rng = (uint64_t)atoll(v[2]);
	out = malloc(MAX_NEW);
	end = time(NULL) + atoi(v[1]);
	for (int k = 3; k + 1 < c; k += 2) {
		uint32_t whole, n_new;
		uint8_t *p, *right = malloc(MAX_NEW);
		time_t stop = time(NULL) + (end - time(NULL)) / ((c - k) / 2);

		old = load(v[k], &old_len);
		p = load(v[k + 1], &whole);
		patch = malloc(whole);
		memcpy(patch, p, whole);
		patch_len = whole;
		die_at = -1;
		need(decode(MAX_NEW) == MDZ_OK, "a good patch fails");
		n_new = done;
		memcpy(right, out, done);
		need(decode(n_new - 1) == MDZ_E_LIMIT && !done, "a small slot does not matter");
		for (; time(NULL) < stop; runs++) {
			uint32_t kind = rnd(8), i;
			int r;

			free(patch);
			patch_len = kind == 0 ? rnd(whole) : whole;
			patch = malloc(patch_len ? patch_len : 1); /* exactly: reads behind it show */
			memcpy(patch, p, patch_len);
			for (i = kind < 2 ? 0 : kind < 6 ? 1 : 1 + rnd(20); i && patch_len; i--) {
				uint32_t at = kind == 2 ? rnd(patch_len < 16 ? patch_len : 16) : rnd(patch_len);

				patch[at] = rnd(2) ? (uint8_t)rnd(256) : (uint8_t)(patch[at] ^ 1 << rnd(8));
			}
			die_at = kind == 1 ? (long)rnd(20000) : -1;
			r = decode(MAX_NEW);
			need(r <= 0 && r >= MDZ_E_IO, "a strange result");
			need(kind != 1 || calls <= (uint64_t)die_at || r == MDZ_E_IO, "goes on after a failed read or write");
			if (r == MDZ_OK && done == n_new && !memcmp(out, right, done)) {
				good++;
			}
		}
		free(p);
		free(old);
		free(right);
		free(patch);
		patch = NULL;
	}
	printf("PASS fuzz_mdz: %lu damaged patches, %lu harmless, at most %llu KB read for one\n", runs, good,
	       (unsigned long long)(most >> 10));
	free(out);
	return 0;
}
