/*
 * SPDX-License-Identifier: MIT
 * The keep page: identity, preferences and clock across an install. See meshfw_flash.h.
 */

#include "meshfw_flash.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <psa/crypto.h>
#include <zephyr/sys/util.h>

#define KEEP_MAGIC	0x504B465Au
#define CLOCK_LOG	3584u	/* 128 words: a trial ends after 72 hours */
#define CLOCK_WORDS	((MESHFW_PAGE - CLOCK_LOG) / 4)

BUILD_ASSERT(sizeof(struct meshfw_keep) <= CLOCK_LOG && sizeof(struct meshfw_keep) % 4 == 0);

static uint32_t clock_at(const uint8_t *page, uint32_t i)
{
	uint32_t v;

	memcpy(&v, page + CLOCK_LOG + 4 * i, sizeof(v));
	return v;
}

static bool keep_check(const struct meshfw_keep *k, uint8_t out[8])
{
	uint8_t h[32];
	size_t n;

	if (k->id_len > sizeof(k->id) || k->prefs_len > sizeof(k->prefs) ||
	    psa_hash_compute(PSA_ALG_SHA_256, (const uint8_t *)&k->clock,
			     offsetof(struct meshfw_keep, check) - offsetof(struct meshfw_keep, clock), h,
			     sizeof(h), &n) != PSA_SUCCESS) {
		return false;
	}
	memcpy(out, h, 4);
	if (psa_hash_compute(PSA_ALG_SHA_256, k->id, sizeof(k->id) + sizeof(k->prefs), h, sizeof(h), &n) !=
	    PSA_SUCCESS) {
		return false;
	}
	memcpy(out + 4, h, 4);
	return true;
}

const struct meshfw_keep *meshfw_keep_get(void)
{
	const struct meshfw_keep *k = (const struct meshfw_keep *)meshfw_keep_page();
	uint8_t check[8];

	if (k->magic != KEEP_MAGIC || !keep_check(k, check) || memcmp(check, k->check, sizeof(check)) != 0) {
		return NULL;
	}
	return k;
}

int meshfw_keep_put(struct meshfw_keep *k)
{
	k->magic = KEEP_MAGIC;
	if (!keep_check(k, k->check)) {
		return -EINVAL;
	}
	int rc = meshfw_keep_erase();

	/* The magic last: a write cut short leaves no valid page. */
	if (rc == 0) {
		rc = meshfw_keep_write(4, (const uint8_t *)k + 4, sizeof(*k) - 4);
	}
	if (rc == 0) {
		rc = meshfw_keep_write(0, &k->magic, 4);
	}
	return rc ? rc : meshfw_keep_get() ? 0 : -EIO;
}

uint32_t meshfw_keep_last_clock(void)
{
	const struct meshfw_keep *k = meshfw_keep_get();
	const uint8_t *page = (const uint8_t *)k;
	uint32_t last = k ? k->clock : 0;

	/* Entries only grow; a torn one may read low (ignored) but never as a time that is
	 * days ahead: at most an hour passes between two entries, a week is generous. */
	for (uint32_t i = 0; k && i < CLOCK_WORDS; i++) {
		uint32_t v = clock_at(page, i);

		if (v == MESHFW_KEEP_CLOCK_USED) {
			return 0;
		}
		if (v != UINT32_MAX && v > last && v - last < 7 * 86400u) {
			last = v;
		}
	}
	return last;
}

void meshfw_keep_clock(uint32_t clock)
{
	const uint8_t *page = meshfw_keep_page();

	for (uint32_t i = 0; i < CLOCK_WORDS; i++) {
		if (clock_at(page, i) == UINT32_MAX) {
			(void)meshfw_keep_write(CLOCK_LOG + 4 * i, &clock, sizeof(clock));
			return;
		}
	}
}

bool meshfw_keep_start(struct meshfw_keep *k, uint8_t own, uint8_t next)
{
	const struct meshfw_keep *old = meshfw_keep_get();
	bool theirs = next < own && old && old->settings == next;

	if (theirs) {
		*k = *old;
		memset(k->id, 0, sizeof(k->id));
	} else {
		memset(k, 0, sizeof(*k));
		k->settings = own;
	}
	k->newest = MAX(own, next);
	return theirs;
}

bool meshfw_keep_prefs_due(uint8_t own)
{
	const struct meshfw_keep *k = meshfw_keep_get();
	const uint8_t *page = (const uint8_t *)k;

	if (!k || k->settings != own || k->newest <= own) {
		return false;
	}
	for (uint32_t i = 0; i < CLOCK_WORDS; i++) {
		if (clock_at(page, i) == MESHFW_KEEP_PREFS_USED) {
			return false;
		}
	}
	return true;
}

void meshfw_keep_wipe(void)
{
	(void)meshfw_keep_erase();
}
