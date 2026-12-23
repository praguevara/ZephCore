/*
 * SPDX-License-Identifier: MIT
 * meshfw_flash - flash side of the meshfw port. See meshfw_flash.h.
 *
 * Reads go through the flash API too, except where the loader's code (zcboot.c)
 * and the hash walk a whole image: internal flash is memory mapped.
 */

#include "meshfw_flash.h"
#include "meshfw_layout.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <psa/crypto.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/flash.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/storage/flash_map.h>

#include <zcboot.h>

LOG_MODULE_REGISTER(zephcore_meshfw_flash, CONFIG_ZEPHCORE_DATASTORE_LOG_LEVEL);

#define ADDR(p) PARTITION_OFFSET(p)
#define SIZE(p) PARTITION_SIZE(p)

#define A_BASE		ADDR(meshfw_slot_a)
#define B_BASE		ADDR(meshfw_slot_b)
#define B_PAGES		(SIZE(meshfw_slot_b) / PAGE)
#define KEEP_BASE	ADDR(meshfw_keep)
#define BOOT_SETTINGS	0xFF000u	/* bootloader_settings_t of the Adafruit nRF52 bootloader */

BUILD_ASSERT(PAGE == MESHFW_PAGE);
BUILD_ASSERT(ADDR(meshfw_jobs) == ADDR(meshfw_loader) + PAGE && SIZE(meshfw_jobs) == 2 * PAGE);
BUILD_ASSERT(A_BASE == ADDR(meshfw_loader) + 3 * PAGE && B_BASE == A_BASE + SIZE(meshfw_slot_a));
BUILD_ASSERT(SIZE(meshfw_state) == 2 * PAGE && SIZE(meshfw_keep) == PAGE);

static const struct device *const flash_dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_flash_controller));
static const struct zc_geo geo = {ADDR(meshfw_loader), SIZE(meshfw_slot_a) / PAGE};
static uint32_t store_pages;

/* Bytes of this image as it is in zephyr.bin (linker symbol). */
extern char _flash_used[];

const struct meshfw_image_tag meshfw_image_tag = {
	.magic = MESHFW_TAG_MAGIC,
	.base = A_BASE,
	.len = (uint32_t)_flash_used,
	.version = ZEPHCORE_MESHFW_VERSION,
	.product = "zephcore/" CONFIG_BOARD "/repeater",
};

/* ---- what the loader's code needs from its host ---- */
uint32_t fl_rd(uint32_t addr) { return *(const volatile uint32_t *)addr; }
void fl_wr(uint32_t addr, uint32_t val) { (void)flash_write(flash_dev, addr, &val, sizeof(val)); }
void fl_er(uint32_t page) { (void)flash_erase(flash_dev, page, PAGE); }
void fl_settle(uint32_t resumes) { ARG_UNUSED(resumes); }

/* ---- areas ---- */
void meshfw_flash_init(void)
{
	uint32_t run = DIV_ROUND_UP(meshfw_flash_running_len(NULL), PAGE);

	const struct meshfw_keep *k = meshfw_keep_get();

	/* After an install slot B holds the previous image, which may be the larger one. */
	if (k && zc_state(&geo) != ZC_ST_REVERTED) {
		run = MAX(run, k->image_pages);
	}
	store_pages = meshfw_store_pages(B_PAGES, run);
}

uint32_t meshfw_flash_running_len(void *ctx)
{
	ARG_UNUSED(ctx);
	return (uint32_t)(uintptr_t)_flash_used;
}

uint32_t meshfw_flash_size(void *ctx, enum meshfw_area a)
{
	ARG_UNUSED(ctx);
	switch (a) {
	case MESHFW_RUNNING:
		return SIZE(meshfw_slot_a);
	case MESHFW_STAGE:
		return (B_PAGES - 1 - store_pages) * PAGE;
	case MESHFW_STORE:
		return store_pages * PAGE;
	case MESHFW_STATE:
		return SIZE(meshfw_state);
	}
	return 0;
}

/* Address of `off`, and how many bytes from there are contiguous. */
static int locate(enum meshfw_area a, uint32_t off, uint32_t len, uint32_t *addr, uint32_t *run)
{
	uint32_t size = meshfw_flash_size(NULL, a);

	if (off > size || len > size - off) {
		return -EINVAL;
	}
	*run = size - off;
	switch (a) {
	case MESHFW_RUNNING:
		*addr = A_BASE + off;
		return 0;
	case MESHFW_STAGE:
		*addr = B_BASE + PAGE + off;	/* the loader installs from the second page */
		return 0;
	case MESHFW_STORE:			/* from the top down: same place whatever the image size */
		*addr = B_BASE + (B_PAGES - 1 - off / PAGE) * PAGE + off % PAGE;
		*run = PAGE - off % PAGE;
		return 0;
	case MESHFW_STATE:
		*addr = ADDR(meshfw_state) + off;
		return 0;
	}
	return -EINVAL;
}

int meshfw_flash_read(void *ctx, enum meshfw_area a, uint32_t off, void *buf, uint32_t len)
{
	uint8_t *p = buf;

	ARG_UNUSED(ctx);
	while (len) {
		uint32_t addr, n;
		int rc = locate(a, off, len, &addr, &n);

		if (rc == 0) {
			n = MIN(n, len);
			rc = flash_read(flash_dev, addr, p, n);
		}
		if (rc) {
			return rc;
		}
		p += n;
		off += n;
		len -= n;
	}
	return 0;
}

int meshfw_flash_write(void *ctx, enum meshfw_area a, uint32_t off, const void *buf, uint32_t len)
{
	const uint8_t *p = buf;

	ARG_UNUSED(ctx);
	if (a == MESHFW_RUNNING) {
		return -EPERM;
	}
	while (len) {
		uint32_t addr, n;
		int rc = locate(a, off, len, &addr, &n);

		if (rc == 0) {
			n = MIN(n, len);
			rc = flash_write(flash_dev, addr, p, n);
		}
		if (rc) {
			return rc;
		}
		p += n;
		off += n;
		len -= n;
	}
	return 0;
}

int meshfw_flash_erase(void *ctx, enum meshfw_area a, uint32_t off)
{
	uint32_t addr, n;
	int rc = a == MESHFW_RUNNING || off % PAGE ? -EINVAL : locate(a, off, PAGE, &addr, &n);

	ARG_UNUSED(ctx);
	return rc ? rc : flash_erase(flash_dev, addr, PAGE);
}

/* ---- loader ---- */
enum meshfw_boot meshfw_flash_boot_state(void *ctx)
{
	ARG_UNUSED(ctx);
	switch (zc_state(&geo)) {
	case ZC_ST_TRIAL:
		return MESHFW_BOOT_TRIAL;
	case ZC_ST_REVERTED:
		return MESHFW_BOOT_REVERTED;
	default:
		return MESHFW_BOOT_CONFIRMED;
	}
}

int meshfw_flash_preflight(void *ctx)
{
	uint32_t sp = fl_rd(geo.base), pc = fl_rd(geo.base + 4), bank = fl_rd(BOOT_SETTINGS);

	ARG_UNUSED(ctx);
	if (sp != 0x20040000u || !(pc & 1) || pc - geo.base >= PAGE) {
		return MESHFW_PF_NO_LOADER;
	}
	/* bank_0 = 1 (valid application), bank_0_crc = 0 (not checked). A bootloader that
	 * stores a real CRC refuses the application once slot A has changed. */
	return bank == 1u ? 0 : MESHFW_PF_BOOTLOADER;
}

static bool stage_has_tag(uint32_t from, uint32_t len)
{
	for (uint32_t a = from; a + sizeof(struct meshfw_image_tag) <= from + len; a += 4) {
		const struct meshfw_image_tag *t = (const struct meshfw_image_tag *)a;

		if (memcmp(t->magic, meshfw_image_tag.magic, sizeof(t->magic)) == 0) {
			return t->base == A_BASE && t->len == len &&
			       memcmp(t->product, meshfw_image_tag.product, sizeof(t->product)) == 0;
		}
	}
	return false;
}

int meshfw_flash_arm(void *ctx, uint32_t len, const uint8_t sha[32])
{
	const uint32_t stage = B_BASE + PAGE;
	const uint32_t run = DIV_ROUND_UP(meshfw_flash_running_len(ctx), PAGE);
	uint8_t got[32];
	size_t got_len;

	if (len < 0x200 || len > MIN(meshfw_flash_size(ctx, MESHFW_STAGE), SIZE(meshfw_slot_a))) {
		return -EFBIG;
	}
	int rc = meshfw_flash_preflight(ctx);

	if (rc) {
		return rc;
	}
	/* Linked for slot A, for this product, and exactly the image that was signed. */
	uint32_t sp = fl_rd(stage), pc = fl_rd(stage + 4);

	if (sp - 0x20000000u > 0x40000u || !(pc & 1) || pc - A_BASE >= len || !stage_has_tag(stage, len)) {
		return -ENOEXEC;
	}
	if (psa_hash_compute(PSA_ALG_SHA_256, (const uint8_t *)stage, len, got, sizeof(got), &got_len) !=
		    PSA_SUCCESS ||
	    memcmp(got, sha, sizeof(got)) != 0) {
		return -EBADMSG;
	}
	const uint32_t pages = DIV_ROUND_UP(len, PAGE);

	return zc_request(&geo, pages, run, zc_crc(stage, pages), zc_crc(A_BASE, run)) ? -EIO : 0;
}

int meshfw_flash_confirm(void *ctx)
{
	ARG_UNUSED(ctx);
	(void)zc_confirm(&geo);
	return zc_state(&geo) == ZC_ST_TRIAL ? -EIO : 0;
}

int meshfw_flash_go_back(void *ctx)
{
	ARG_UNUSED(ctx);
	return zc_state(&geo) == ZC_ST_TRIAL ? zc_abandon(&geo) : zc_back(&geo);
}

/* ---- keep page ---- */
#define KEEP_MAGIC	0x504B465Au
#define CLOCK_LOG	(KEEP_BASE + 3072u)
#define CLOCK_WORDS	((PAGE - 3072u) / 4)

BUILD_ASSERT(sizeof(struct meshfw_keep) <= 3072 && sizeof(struct meshfw_keep) % 4 == 0);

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
	const struct meshfw_keep *k = (const struct meshfw_keep *)KEEP_BASE;
	uint8_t check[8];

	if (k->magic != KEEP_MAGIC || !keep_check(k, check) || memcmp(check, k->check, sizeof(check)) != 0) {
		return NULL;
	}
	return k;
}

int meshfw_keep_put(struct meshfw_keep *k)
{
	k->magic = KEEP_MAGIC;
	k->image_pages = DIV_ROUND_UP(meshfw_flash_running_len(NULL), PAGE);
	k->reserved = 0;
	if (!keep_check(k, k->check)) {
		return -EINVAL;
	}
	int rc = flash_erase(flash_dev, KEEP_BASE, PAGE);

	/* The magic last: a write cut short leaves no valid page. */
	if (rc == 0) {
		rc = flash_write(flash_dev, KEEP_BASE + 4, (const uint8_t *)k + 4, sizeof(*k) - 4);
	}
	if (rc == 0) {
		rc = flash_write(flash_dev, KEEP_BASE, &k->magic, 4);
	}
	return rc ? rc : meshfw_keep_get() ? 0 : -EIO;
}

uint32_t meshfw_keep_last_clock(void)
{
	const struct meshfw_keep *k = meshfw_keep_get();
	uint32_t last = k ? k->clock : 0;

	/* Entries only grow; a torn one may read low (ignored) but never as a time that is
	 * days ahead: at most an hour passes between two entries, a week is generous. */
	for (uint32_t i = 0; k && i < CLOCK_WORDS; i++) {
		uint32_t v = fl_rd(CLOCK_LOG + 4 * i);

		if (v == 0) {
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
	for (uint32_t i = 0; i < CLOCK_WORDS; i++) {
		if (fl_rd(CLOCK_LOG + 4 * i) == UINT32_MAX) {
			fl_wr(CLOCK_LOG + 4 * i, clock);
			return;
		}
	}
}

void meshfw_keep_wipe(void)
{
	(void)flash_erase(flash_dev, KEEP_BASE, PAGE);
}
