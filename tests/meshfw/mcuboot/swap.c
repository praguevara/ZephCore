/* SPDX-License-Identifier: MIT
 * The real MCUboot (swap using move) and the real meshfw_mcuboot.c on one simulated flash, with the slot geometry of the
 * boards (build.sh): installs, trials, ways back, and power cuts at any write or erase of either of them.
 *   swap [runs] */
#include "flash.h"
#include "meshfw_flash.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <bootutil/image.h>
#include <zota.h>

/* ---- images ---- */
#define IMAGES 4
static uint8_t *img[IMAGES];
static uint32_t len[IMAGES];
static uint8_t sha[IMAGES][32];

static void hash(const uint8_t *b, uint32_t n, uint8_t h[32])
{
	zota_sha256_ctx c;

	zota_sha256_init(&c);
	zota_sha256_update(&c, b, n);
	zota_sha256_final(&c, h);
}

static void make_image(int k, uint32_t body)
{
	struct image_header h = {.ih_magic = IMAGE_MAGIC, .ih_hdr_size = 32, .ih_img_size = body, .ih_ver = {1, (uint8_t)k, 0, 0}};
	struct image_tlv_info i = {IMAGE_TLV_INFO_MAGIC, sizeof(i) + sizeof(struct image_tlv) + 32};
	struct image_tlv t = {.it_type = IMAGE_TLV_SHA256, .it_len = 32};
	uint8_t *p = img[k] = malloc(32 + body + 40);

	memcpy(p, &h, 32);
	for (uint32_t j = 0; j < body; j++) {
		p[32 + j] = (uint8_t)rnd(256);
	}
	memcpy(p + 32 + body, &i, 4);
	memcpy(p + 36 + body, &t, 4);
	hash(p, 32 + body, p + 40 + body);
	len[k] = 72 + body;
	hash(p, len[k], sha[k]);
}

/* MCUboot, then the new start: the image number or -1 */
static int boot(unsigned run, unsigned cuts)
{
	if (!run_mcuboot(run, cuts)) {
		return -1;
	}
	meshfw_flash_init();
	for (int k = 0; k < IMAGES; k++) {
		if (!memcmp(flash, img[k], len[k])) {
			check(meshfw_flash_running_len(NULL) == len[k], "length of the running image", run);
			return k;
		}
	}
	check(false, "a mixed image boots", run);
	return -1;
}

#define STORE_BYTES (SLOT_BYTES >= 0x400000 ? 240 * 1024 : 160 * 1024)
static uint8_t kept[STORE_BYTES + 3 * PAGE];	/* package, records, keep page */

/* ZephtaCore keeps its BBS in slot 0, above the image and below the record of the swap (bbs_internal_16.overlay). */
#define BBS_AT (512 * 1024)
#define BBS_BYTES (SLOT_BYTES > 0x180000 ? SLOT_BYTES - 0x10000 - BBS_AT : 0)
static uint8_t bbs[SLOT_BYTES];

/* What the core stores must survive whatever MCUboot does. */
static void keep_fill(void)
{
	for (uint32_t i = 0; i < sizeof(kept); i++) {
		kept[i] = (uint8_t)rnd(256);
	}
	for (uint32_t off = 0; off < STORE_BYTES; off += PAGE) {
		meshfw_flash_erase(NULL, MESHFW_STORE, off);
	}
	for (uint32_t off = 0; off < STORE_BYTES; off += 152) { /* a piece: not a multiple of 16 */
		meshfw_flash_write(NULL, MESHFW_STORE, off, kept + off, MIN(152, STORE_BYTES - off));
	}
	for (uint32_t off = 0; off < 2 * PAGE; off += 64) {
		if (off % PAGE == 0) {
			meshfw_flash_erase(NULL, MESHFW_STATE, off);
		}
		meshfw_flash_write(NULL, MESHFW_STATE, off, kept + STORE_BYTES + off, 64);
	}
	for (uint32_t i = 0; i < BBS_BYTES; i += 64) {
		bbs[i] = flash[BBS_AT + i] = (uint8_t)rnd(256);
	}
	memcpy(bbs, flash + BBS_AT, BBS_BYTES);
	meshfw_keep_erase();
	meshfw_keep_write(4, kept + STORE_BYTES + 2 * PAGE + 4, PAGE - 4);
	meshfw_keep_write(0, kept + STORE_BYTES + 2 * PAGE, 4);
}
static bool keep_same(void)
{
	static uint8_t b[STORE_BYTES + 2 * PAGE];

	return !meshfw_flash_read(NULL, MESHFW_STORE, 0, b, STORE_BYTES) &&
	       !meshfw_flash_read(NULL, MESHFW_STATE, 0, b + STORE_BYTES, 2 * PAGE) && !memcmp(b, kept, sizeof(b)) &&
	       !memcmp(meshfw_keep_page(), kept + sizeof(b), PAGE) && !memcmp(flash + BBS_AT, bbs, BBS_BYTES);
}

static void stage(int k)
{
	static uint8_t w[PAGE];

	for (uint32_t off = 0; off < len[k]; off += PAGE) {
		uint32_t n = MIN(PAGE, len[k] - off);

		meshfw_flash_erase(NULL, MESHFW_STAGE, off);
		memset(w, 0xff, PAGE);
		memcpy(w, img[k] + off, n);
		meshfw_flash_write(NULL, MESHFW_STAGE, off, w, (n + 3) & ~3u);
	}
}

/* What `start ota` over WiFi does: flash_img clears the last page and writes the image, then asks for a swap to keep. */
static void upload(int k)
{
	flash_area_erase(&area[1], SLOT_BYTES - PAGE, PAGE);
	stage(k);
	check(boot_request_upgrade(BOOT_UPGRADE_PERMANENT) == 0, "the upload was refused", 0);
}

/* arm() or go_back() with a cut now and then: both are safe to repeat */
static bool order(int k, unsigned run)
{
	volatile bool cutting = rnd(3) == 0;

	if (setjmp(dark)) {
		cutting = false;
		int now = boot(run, 0);

		if (now == k) {
			return true; /* the order was complete in flash */
		}
	}
	cut = cutting ? (long)rnd(8) : -1;
	int rc = meshfw_flash_boot_state(NULL) == MESHFW_BOOT_CONFIRMED && !memcmp(flash + SLOT_BYTES, img[k], len[k]) && rnd(2)
			 ? meshfw_flash_go_back(NULL)
			 : meshfw_flash_arm(NULL, len[k], sha[k]);
	cut = -1;
	check(rc == 0, "the order was refused", run);
	return false;
}

/* The files for the first install (scripts/meshfw_release.py), written by cable while anything is going on: that image must run.
 * A .hex also blanks the end of slot 1. A merged .bin for ESP32 ends with slot 0, so an order that no start has seen yet
 * may still be carried out: another whole image on trial, and the flashed one after it. */
static void cable(unsigned runs, bool hex)
{
	unsigned other = 0;

	for (unsigned run = 1; run <= runs && failed < 5; run++) {
		int a = (int)rnd(IMAGES), b = (a + 1) % IMAGES, k = (int)rnd(IMAGES);

		memset(flash, 0xff, 2 * SLOT_BYTES);
		memcpy(flash, img[a], len[a]);
		boot(run, 0);
		stage(b);
		check(meshfw_flash_arm(NULL, len[b], sha[b]) == 0, "order", run);
		switch (rnd(4)) {
		case 0: break;				/* ordered only */
		case 1: boot(run, 0); break;		/* on trial */
		default: lose_mcuboot(); break;		/* in the middle of the swap */
		}
		memset(flash + SLOT_BYTES - 0x10000, 0xff, 0x10000);
		if (hex) {
			memset(flash + 2 * SLOT_BYTES - 8192, 0xff, 8192);
		}
		memset(flash, 0xff, len[k] + PAGE);
		memcpy(flash, img[k], len[k]);
		int up = boot(run, 0);

		if (!hex && up == b && b != k) {
			check(meshfw_flash_boot_state(NULL) == MESHFW_BOOT_TRIAL, "only a trial", run);
			up = boot(run, 0);
			other++;
		}
		check(up == k, "the image from the cable does not run", run);
		check(boot(run, 0) == k, "or not for long", run);
		check(meshfw_flash_boot_state(NULL) != MESHFW_BOOT_TRIAL, "it is on trial", run);
	}
	printf("%u installs by cable in the middle of something (%s): %u carried out the old order first\n", runs, hex ? "hex" : "merged bin", other);
}

int main(int c, char **v)
{
	unsigned runs = c > 1 ? (unsigned)atoi(v[1]) : 300, trials = 0, reverts = 0, kept_n = 0, backs = 0, cuts = 0, unseen = 0, uploads = 0;
	unsigned long most = 0;

	make_image(0, 200000);
	make_image(1, 262100);
	make_image(2, 170003);
	make_image(3, MIN(meshfw_flash_size(NULL, MESHFW_STAGE), 440000) - 72); /* the largest that is accepted */
	check(meshfw_flash_size(NULL, MESHFW_STORE) == STORE_BYTES && meshfw_flash_size(NULL, MESHFW_STATE) == 2 * PAGE,
	      "sizes of the areas", 0);
	for (unsigned run = 1; run <= runs && failed < 5; run++) {
		int now = (int)rnd(IMAGES), old, k;

		memset(flash, 0xff, 2 * SLOT_BYTES);
		put_bootloader(false);
		meshfw_flash_init();
		check(meshfw_flash_preflight(NULL) != 0, "an MCUboot without a way back must be refused", run);
		put_bootloader(true);
		for (uint32_t i = 0; i < 2 * SLOT_BYTES && run % 2; i += PAGE) { /* both slots may hold leftovers, up to their ends */
			memset(flash + i, (int)rnd(256), rnd(2) ? PAGE : 0);
		}
		memcpy(flash, img[now], len[now]);
		check(boot(run, 0) == now, "the first image does not boot", run);
		check(meshfw_flash_boot_state(NULL) == MESHFW_BOOT_CONFIRMED, "a cabled image must not be on trial", run);
		check(meshfw_flash_preflight(NULL) == 0, "preflight", run);
		keep_fill();
		for (int step = 0; step < 4 && failed < 5; step++) {
			bool back = step && rnd(3) == 0; /* the image that ran before is still in slot 1 */

			old = now;
			do {
				k = (int)rnd(IMAGES);
			} while (k == now);
			if (!back && rnd(6) == 0) {
				upload(k);
				check(boot(run, rnd(4)) == k, "the uploaded image does not run", run);
				check(meshfw_flash_boot_state(NULL) != MESHFW_BOOT_TRIAL, "an upload has no trial", run);
				check(keep_same(), "the upload touched what the core stores", run);
				now = k;
				uploads++;
				continue;
			}
			if (back) {
				for (int i = 0; i < IMAGES; i++) {
					k = !memcmp(flash + SLOT_BYTES, img[i], len[i]) ? i : k;
				}
				backs++;
			} else {
				stage(k);
			}
			check(keep_same(), "staging touched what the core stores", run);
			if (!order(k, run)) {
				unsigned n = rnd(4), e = (unsigned)ops;

				cuts += n;
				int up = boot(run, n);

				if (n && up == old && meshfw_flash_boot_state(NULL) == MESHFW_BOOT_REVERTED) {
					/* Power went after the swap and before the start: MCUboot counts that as the one start */
					check(keep_same(), "what the core stores is damaged", run);
					unseen++;
					continue;
				}
				check(up == k, "the new image does not run after the swap", run);
				most = !n && ops - e > most ? ops - e : most;
				longest = most ? most : longest;
			}
			trials++;
			check(meshfw_flash_boot_state(NULL) == MESHFW_BOOT_TRIAL, "a new image must be on trial", run);
			check(keep_same(), "the swap touched what the core stores", run);
			if (rnd(2)) {
				check(meshfw_flash_confirm(NULL) == 0, "confirm", run);
				now = k;
				kept_n++;
				check(boot(run, 0) == k, "a confirmed image must stay", run);
				check(meshfw_flash_boot_state(NULL) == MESHFW_BOOT_CONFIRMED, "it must stay confirmed", run);
			} else {
				if (rnd(2)) {
					check(meshfw_flash_go_back(NULL) == 0, "way back in a trial", run);
				}
				unsigned n = rnd(4);

				cuts += n;
				check(boot(run, n) == old, "the old image must come back", run);
				check(meshfw_flash_boot_state(NULL) == MESHFW_BOOT_REVERTED, "and say so", run);
				reverts++;
				check(boot(run, 0) == old, "and stay", run);
			}
			check(keep_same(), "what the core stores is damaged", run);
		}
	}
	printf("%u runs: %u trials (%u of them ways back), %u kept, %u undone, up to %u power cuts, %u swapped back before the first start, "
	       "%u uploads over WiFi; a swap is %lu writes and erases\n", runs, trials, backs, kept_n, reverts, cuts, unseen, uploads, most);
	cable(runs, true);
	cable(runs, false);
	printf("%s\n", failed ? "FAILED" : "PASS");
	return failed != 0;
}
