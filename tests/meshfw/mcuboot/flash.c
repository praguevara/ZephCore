/* SPDX-License-Identifier: MIT
 * The simulated flash with its power cuts, and the real MCUboot on it. */
#include "flash.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <bootutil/bootutil.h>
#include <bootutil/bootutil_public.h>
#include <flash_map_backend/flash_map_backend.h>
#include "bootutil_priv.h"

uint8_t flash[2 * SLOT_BYTES + BOOT_BYTES];
const struct flash_area area[3] = {{.fa_id = 1, .fa_off = 0, .fa_size = SLOT_BYTES}, {.fa_id = 2, .fa_off = SLOT_BYTES, .fa_size = SLOT_BYTES},
				   {.fa_id = 0, .fa_off = 2 * SLOT_BYTES, .fa_size = BOOT_BYTES}};
long cut = -1;
unsigned long ops, longest = 900;
jmp_buf dark;
unsigned failed;

static uint64_t rs = 88172645463325252ull;
uint32_t rnd(uint32_t n)
{
	rs ^= rs << 13;
	rs ^= rs >> 7;
	rs ^= rs << 17;
	return (uint32_t)(rs % n);
}

void check(bool ok, const char *what, unsigned run)
{
	if (!ok) {
		printf("FAIL run %u: %s\n", run, what);
		failed++;
	}
}

/* Not the code, only the line that tells our MCUboot from the usual one, at a place that crosses a read */
void put_bootloader(bool ours)
{
	uint8_t *b = flash + 2 * SLOT_BYTES;

	memset(b, 0x5a, BOOT_BYTES);
	if (ours) {
		memcpy(b + 235, "Starting swap using move algorithm.", 35);
	}
}

/* ---- flash: a cut leaves the write or erase half done ---- */
int flash_area_open(uint8_t id, const struct flash_area **fa) { *fa = id < 3 ? &area[(id + 2) % 3] : NULL; return *fa ? 0 : -EINVAL; }
void flash_area_close(const struct flash_area *fa) { (void)fa; }
uint32_t flash_area_align(const struct flash_area *fa) { (void)fa; return UNIT; }
uint8_t flash_area_erased_val(const struct flash_area *fa) { (void)fa; return 0xff; }
int flash_area_read(const struct flash_area *fa, uint32_t off, void *b, uint32_t n)
{
	if (off > fa->fa_size || n > fa->fa_size - off) {
		return -EINVAL;
	}
	memcpy(b, flash + fa->fa_off + off, n);
	return 0;
}
/* The first `n` bytes of `len`; in RRAM the line at the cut may hold any mixture of old and new */
static void program(uint8_t *p, const uint8_t *b, uint32_t n, uint32_t len)
{
	for (uint32_t i = 0; i < n; i++) {
		p[i] = RRAM ? (b ? b[i] : 0xff) : p[i] & b[i];
	}
	for (uint32_t i = n; RRAM && i < len && i % UNIT; i++) {
		uint8_t mix = (uint8_t)rnd(256);

		p[i] = (uint8_t)((p[i] & mix) | ((b ? b[i] : 0xff) & ~mix));
	}
}

int flash_area_write(const struct flash_area *fa, uint32_t off, const void *src, uint32_t n)
{
	uint8_t *p = flash + fa->fa_off + off;
	const uint8_t *b = src;

	if (off > fa->fa_size || n > fa->fa_size - off || off % UNIT || n % UNIT) {
		check(false, "write outside a slot or not aligned", 0);
		return -EINVAL;
	}
	ops++;
	if (cut >= 0 && cut-- == 0) {
		program(p, b, rnd(n + 1), n);
		longjmp(dark, 1);
	}
	program(p, b, n, n);
	return 0;
}
int flash_area_erase(const struct flash_area *fa, uint32_t off, uint32_t n)
{
	if (off > fa->fa_size || n > fa->fa_size - off || off % PAGE || n % PAGE) {
		check(false, "erase outside a slot or not aligned", 0);
		return -EINVAL;
	}
	for (uint32_t i = 0; i < n; i += PAGE) {
		ops++;
		if (cut >= 0 && cut-- == 0) {
			if (RRAM) {
				program(flash + fa->fa_off + off + i, NULL, rnd(PAGE + 1), PAGE);
			} else {
				memset(flash + fa->fa_off + off + i, 0xff, rnd(PAGE));
			}
			longjmp(dark, 1);
		}
		memset(flash + fa->fa_off + off + i, 0xff, PAGE);
	}
	return 0;
}
int flash_area_get_sectors(int id, uint32_t *n, struct flash_sector *s)
{
	(void)id;
	*n = SLOT_BYTES / PAGE;
	for (uint32_t i = 0; i < *n; i++) {
		s[i] = (struct flash_sector){i * PAGE, PAGE};
	}
	return 0;
}
int flash_area_get_sector(const struct flash_area *fa, uint32_t off, struct flash_sector *s) { (void)fa; *s = (struct flash_sector){off / PAGE * PAGE, PAGE}; return 0; }
int flash_area_sector_from_off(uint32_t off, struct flash_sector *s) { return flash_area_get_sector(NULL, off, s); }
int flash_area_id_from_multi_image_slot(int img, int slot) { (void)img; return slot + 1; }
int flash_area_id_from_image_slot(int slot) { return slot + 1; }
int flash_area_id_to_multi_image_slot(int img, int id) { (void)img; return id - 1; }
int flash_device_base(uint8_t id, uintptr_t *b) { (void)id; *b = 0; return 0; }

int sim_log_enabled(int level) { return level <= (getenv("V") ? 4 : 0); }
void sim_assert(int x, const char *t, const char *f, unsigned l, const char *fn)
{
	if (!x) {
		printf("MCUboot assertion %s, %s:%u %s\n", t, f, l, fn);
		abort();
	}
}

/* ---- zephyr/subsys/dfu/boot/mcuboot.c, the four functions in use ---- */
int boot_request_upgrade(int permanent) { return boot_set_pending(permanent) ? -EFAULT : 0; }
bool boot_is_img_confirmed(void)
{
	struct boot_swap_state s;

	return !boot_read_swap_state(&area[0], &s) && (s.magic == BOOT_MAGIC_UNSET || s.image_ok == BOOT_FLAG_SET);
}
int boot_write_img_confirmed(void) { return boot_set_next(&area[0], true, true) ? -EIO : 0; }
ssize_t boot_get_area_trailer_status_offset(uint8_t id) { (void)id; return SLOT_BYTES - BOOT_MAGIC_SZ - BOOT_MAX_ALIGN * 2; }

static struct boot_loader_state loader;

/* MCUboot, with power cuts, until something boots */
bool run_mcuboot(unsigned run, unsigned cuts)
{
	struct boot_rsp rsp;
	volatile unsigned left = cuts;

	for (;;) {
		if (setjmp(dark)) {
			left--;
		}
		/* anywhere, at once, or in the last steps */
		cut = !left ? -1 : rnd(3) ? (long)rnd((uint32_t)longest) : rnd(2) ? (long)rnd(12) : (long)(longest - rnd(40));
		boot_state_init(&loader);
		if (context_boot_go(&loader, &rsp)) {
			cut = -1;
			check(false, "MCUboot found nothing to boot", run);
			return false;
		}
		cut = -1;
		return true;
	}
}

void lose_mcuboot(void)
{
	struct boot_rsp rsp;

	if (!setjmp(dark)) {
		cut = (long)rnd((uint32_t)longest);
		boot_state_init(&loader);
		(void)context_boot_go(&loader, &rsp);
	}
	cut = -1;
}

void flash_blank(void)
{
	memset(flash, 0xff, sizeof(flash));
	put_bootloader(true);
}

/* One adapter for both images: what differs is in the images themselves. */
const struct app *app(int image)
{
	static const struct app a = {
		meshfw_flash_init, meshfw_flash_read, meshfw_flash_write, meshfw_flash_erase, meshfw_flash_size, meshfw_flash_running_len,
		meshfw_flash_boot_state, meshfw_flash_preflight, meshfw_flash_arm, meshfw_flash_confirm, meshfw_flash_go_back,
		&meshfw_image_tag, meshfw_keep_get, meshfw_keep_put, meshfw_keep_start, meshfw_keep_prefs_due, meshfw_keep_clock,
	};

	(void)image;
	return &a;
}
