/*
 * SPDX-License-Identifier: MIT
 * meshfw_mcuboot - flash side of the meshfw port for boards that boot through
 * MCUboot in the "swap using move" mode. See meshfw_flash.h.
 *
 * An image is the signed file, header and hash included, as MCUboot takes it.
 * MCUboot touches the start of a slot (the images) and its end (the trailer). In
 * between, slot 1 has room for what the core stores (in erase units, 4 or 8 KB):
 *
 *   slot 1   staged or previous image | package | records | order | keep page | reserve for the trailer
 *
 * MCUboot gives a new image one start: any reset before the confirmation brings
 * the previous one back.
 */

#include "meshfw_flash.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <bootutil/bootutil_public.h>
#include <bootutil/image.h>
#include <psa/crypto.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/logging/log.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/util.h>

LOG_MODULE_REGISTER(zephcore_meshfw_flash, CONFIG_ZEPHCORE_DATASTORE_LOG_LEVEL);

#ifndef CONFIG_MCUBOOT_BOOTLOADER_MODE_SWAP_USING_MOVE
#error "meshfw needs an MCUboot that can go back: build with --sysbuild and boards/common/meshfw_mcuboot.conf"
#endif

#define PAGE		MESHFW_PAGE
#define SLOT_SIZE	PARTITION_SIZE(slot1_partition)
#define TRAILER_ROOM	(SLOT_SIZE >= MB(4) ? KB(256) : KB(64))
#define STORE_SIZE	(SLOT_SIZE >= MB(4) ? KB(240) : KB(160))	/* a page for the manifest, and the largest patch if there is room */
#define STATE_SIZE	(2 * PAGE)

#define KEEP_OFF	(SLOT_SIZE - TRAILER_ROOM - PAGE)
#define ORDER_OFF	(KEEP_OFF - PAGE)
#define STATE_OFF	(ORDER_OFF - STATE_SIZE)
#define STORE_OFF	(STATE_OFF - STORE_SIZE)

BUILD_ASSERT(PARTITION_SIZE(slot0_partition) == SLOT_SIZE, "the slots must be of equal size");
BUILD_ASSERT(SLOT_SIZE % PAGE == 0 && TRAILER_ROOM % PAGE == 0 && STORE_SIZE % PAGE == 0);
/* MCUboot notes three steps for each page of a slot, each in a write of up to 16 bytes, and a few flags. */
BUILD_ASSERT(SLOT_SIZE / PAGE * 3 * 16 + 256 <= TRAILER_ROOM);

static const struct flash_area *slot0, *slot1;
static uint32_t running_len;
static enum meshfw_boot boot_state;
static bool can_go_back;

#ifdef CONFIG_FLASH_BASE_ADDRESS
#define FLASH_BASE CONFIG_FLASH_BASE_ADDRESS
#else
#define FLASH_BASE 0	/* a board without zephyr,flash; only Arm images need the address */
#endif
const struct meshfw_image_tag meshfw_image_tag = {
	.magic = MESHFW_TAG_MAGIC,
	.base = FLASH_BASE + PARTITION_OFFSET(slot0_partition),
	.version = ZEPHCORE_MESHFW_VERSION,
	.room = STORE_OFF,
	.store = STORE_SIZE / PAGE,
	.settings = CONFIG_ZEPHCORE_MESHFW_SETTINGS,
	.product = "zephcore/" CONFIG_BOARD "/repeater",
};

/* The last swap that was asked for. MCUboot's own record does not always tell a finished install from a way back that
 * lost power on the way. */
#define ORDER_MAGIC	0x4F465A4Du
struct order {
	uint8_t from[8], to[8];	/* start of the hash that MCUboot checks */
	uint32_t magic;		/* written last */
};

/* Length of the signed image at the start of a slot, 0 if there is none */
static uint32_t image_len(const struct flash_area *fa)
{
	struct image_header h;
	struct image_tlv_info tlv;
	uint32_t end;

	if (flash_area_read(fa, 0, &h, sizeof(h)) || h.ih_magic != IMAGE_MAGIC || h.ih_img_size > SLOT_SIZE) {
		return 0;
	}
	end = h.ih_hdr_size + h.ih_img_size + h.ih_protect_tlv_size;
	if (end > SLOT_SIZE - sizeof(tlv) || flash_area_read(fa, end, &tlv, sizeof(tlv)) ||
	    tlv.it_magic != IMAGE_TLV_INFO_MAGIC) {
		return 0;
	}
	return end + tlv.it_tlv_tot;
}

/* The last entry of a signed image is its hash (imgtool without a key). */
static bool image_id(const struct flash_area *fa, uint8_t id[8])
{
	uint32_t len = image_len(fa);
	struct image_tlv t;

	return len > sizeof(t) + 32 && flash_area_read(fa, len - 32 - sizeof(t), &t, sizeof(t)) == 0 &&
	       t.it_type == IMAGE_TLV_SHA256 && t.it_len == 32 && flash_area_read(fa, len - 32, id, 8) == 0;
}

static enum meshfw_boot read_boot_state(void)
{
	struct order o;
	uint8_t id[8];

	if (!boot_is_img_confirmed()) {
		return MESHFW_BOOT_TRIAL;
	}
	if (slot1 && flash_area_read(slot1, ORDER_OFF, &o, sizeof(o)) == 0 && o.magic == ORDER_MAGIC &&
	    image_id(slot0, id) && memcmp(id, o.from, sizeof(id)) == 0 && memcmp(id, o.to, sizeof(id)) != 0) {
		return MESHFW_BOOT_REVERTED;
	}
	return MESHFW_BOOT_CONFIRMED;
}

/* The flash may want larger units than the 4 bytes of the core (nRF54L: 16). RRAM, which needs no erase, is the only
 * such memory here, so a unit may be written again to add to it. A cut can then damage what shares the unit: pieces are
 * checked against their tags after every start, records fill whole units. */
static int write_units(const struct flash_area *fa, uint32_t off, const uint8_t *b, uint32_t len)
{
	const uint32_t unit = flash_area_align(fa);
	uint8_t x[16];
	int rc = unit > sizeof(x) ? -ENOTSUP : 0;

	while (rc == 0 && len) {
		uint32_t in = off % unit, n = in || len < unit ? MIN(unit - in, len) : len - len % unit;

		if (n % unit == 0) {
			rc = flash_area_write(fa, off, b, n);
		} else {
			rc = flash_area_read(fa, off - in, x, unit);
			if (rc == 0) {
				memcpy(x + in, b, n);
				rc = flash_area_write(fa, off - in, x, unit);
			}
		}
		off += n;
		b += n;
		len -= n;
	}
	return rc;
}

static int note_order(void)
{
	struct order o = {.magic = ORDER_MAGIC};

	if (!image_id(slot0, o.from) || !image_id(slot1, o.to)) {
		return -ENOEXEC;
	}
	if (flash_area_erase(slot1, ORDER_OFF, PAGE) ||
	    write_units(slot1, ORDER_OFF, (const uint8_t *)&o, offsetof(struct order, magic))) {
		return -EIO;
	}
	return write_units(slot1, ORDER_OFF + offsetof(struct order, magic), (const uint8_t *)&o.magic,
			   sizeof(o.magic));
}

/* The usual MCUboot of these boards only overwrites, and an app that came over WiFi may sit on top of one. Only ours
 * holds this log line. */
static bool find_swap_move(void)
{
	static const char line[] = "swap using move";
	const struct flash_area *boot;
	uint8_t b[256];
	bool found = false;

	if (flash_area_open(PARTITION_ID(boot_partition), &boot)) {
		return false;
	}
	for (uint32_t at = 0; !found && at + sizeof(b) <= boot->fa_size; at += sizeof(b) - (sizeof(line) - 1)) {
		if (flash_area_read(boot, at, b, sizeof(b))) {
			break;
		}
		for (uint32_t i = 0; !found && i + sizeof(line) - 1 <= sizeof(b); i++) {
			found = memcmp(b + i, line, sizeof(line) - 1) == 0;
		}
	}
	flash_area_close(boot);
	return found;
}

/* Another firmware may have used the end of slot 0. MCUboot reads that as a damaged record, and then the image counts as
 * unconfirmed and cannot be confirmed. No swap leaves such a record under an image that runs. */
static void clear_leftovers(void)
{
	struct boot_swap_state s;

	if (running_len && running_len <= SLOT_SIZE - PAGE && boot_read_swap_state(slot0, &s) == 0 &&
	    s.magic == BOOT_MAGIC_BAD) {
		(void)flash_area_erase(slot0, SLOT_SIZE - PAGE, PAGE);
	}
}

void meshfw_flash_init(void)
{
	can_go_back = find_swap_move();
	if (flash_area_open(PARTITION_ID(slot0_partition), &slot0) ||
	    flash_area_open(PARTITION_ID(slot1_partition), &slot1)) {
		LOG_ERR("no image slots");
		return;
	}
	running_len = image_len(slot0);
	clear_leftovers();
	boot_state = read_boot_state();
}

/* ---- areas ---- */
uint32_t meshfw_flash_running_len(void *ctx)
{
	ARG_UNUSED(ctx);
	return running_len;
}

uint32_t meshfw_flash_size(void *ctx, enum meshfw_area a)
{
	ARG_UNUSED(ctx);
	switch (a) {
	case MESHFW_RUNNING:
		return SLOT_SIZE;
	case MESHFW_STAGE:
		return STORE_OFF;
	case MESHFW_STORE:
		return STORE_SIZE;
	case MESHFW_STATE:
		return STATE_SIZE;
	}
	return 0;
}

static const struct flash_area *locate(enum meshfw_area a, uint32_t *off, uint32_t len)
{
	uint32_t size = meshfw_flash_size(NULL, a);

	if (*off > size || len > size - *off) {
		return NULL;
	}
	*off += a == MESHFW_STORE ? STORE_OFF : a == MESHFW_STATE ? STATE_OFF : 0;
	return a == MESHFW_RUNNING ? slot0 : slot1;
}

int meshfw_flash_read(void *ctx, enum meshfw_area a, uint32_t off, void *buf, uint32_t len)
{
	const struct flash_area *fa = locate(a, &off, len);

	ARG_UNUSED(ctx);
	return fa ? flash_area_read(fa, off, buf, len) : -EINVAL;
}

int meshfw_flash_write(void *ctx, enum meshfw_area a, uint32_t off, const void *buf, uint32_t len)
{
	const struct flash_area *fa = a == MESHFW_RUNNING ? NULL : locate(a, &off, len);

	ARG_UNUSED(ctx);
	return fa ? write_units(fa, off, buf, len) : -EINVAL;
}

int meshfw_flash_erase(void *ctx, enum meshfw_area a, uint32_t off)
{
	const struct flash_area *fa = a == MESHFW_RUNNING || off % PAGE ? NULL : locate(a, &off, PAGE);

	ARG_UNUSED(ctx);
	return fa ? flash_area_erase(fa, off, PAGE) : -EINVAL;
}

/* ---- loader ---- */
enum meshfw_boot meshfw_flash_boot_state(void *ctx)
{
	ARG_UNUSED(ctx);
	return slot0 ? boot_state : read_boot_state();
}

int meshfw_flash_preflight(void *ctx)
{
	ssize_t trailer = boot_get_area_trailer_status_offset(PARTITION_ID(slot1_partition));

	ARG_UNUSED(ctx);
	if (!running_len) {
		return MESHFW_PF_NO_LOADER;
	}
	return can_go_back && trailer >= (ssize_t)(SLOT_SIZE - TRAILER_ROOM) ? 0 : MESHFW_PF_BOOTLOADER;
}

/* Ask MCUboot to swap the image in slot 1 in, for one start. An old trailer would be in the way. */
static int request_swap(void)
{
	static const uint8_t blank[16] = {[0 ... 15] = 0xff};
	ssize_t from = ROUND_DOWN(boot_get_area_trailer_status_offset(PARTITION_ID(slot1_partition)), PAGE);
	uint8_t b[16];

	if (from < (ssize_t)(SLOT_SIZE - TRAILER_ROOM)) {
		return -EINVAL;
	}
	for (uint32_t p = from; p < SLOT_SIZE; p += PAGE) {
		bool used = false;

		for (uint32_t i = 0; i < PAGE && !used; i += sizeof(b)) {
			used = flash_area_read(slot1, p + i, b, sizeof(b)) || memcmp(b, blank, sizeof(b)) != 0;
		}
		if (used && flash_area_erase(slot1, p, PAGE)) {
			return -EIO;
		}
	}
	int rc = note_order();

	return rc ? rc : boot_request_upgrade(BOOT_UPGRADE_TEST);
}

static int stage_hash(uint32_t len, uint8_t out[32])
{
	psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
	static uint8_t b[512]; /* only the worker comes here */
	size_t n;
	psa_status_t rc = psa_hash_setup(&op, PSA_ALG_SHA_256);

	for (uint32_t off = 0; rc == PSA_SUCCESS && off < len; off += sizeof(b)) {
		uint32_t k = MIN(sizeof(b), len - off);

		rc = flash_area_read(slot1, off, b, k) ? PSA_ERROR_STORAGE_FAILURE : psa_hash_update(&op, b, k);
	}
	if (rc == PSA_SUCCESS) {
		rc = psa_hash_finish(&op, out, 32, &n);
	}
	if (rc != PSA_SUCCESS) {
		(void)psa_hash_abort(&op);
	}
	return rc == PSA_SUCCESS ? 0 : -EIO;
}

/* The core has checked the product; here: a whole MCUboot image, and exactly the one that was ordered. */
int meshfw_flash_arm(void *ctx, uint32_t len, const uint8_t sha[32])
{
	uint8_t got[32];
	int rc = meshfw_flash_preflight(ctx);

	if (rc) {
		return rc;
	}
	if (len > STORE_OFF || image_len(slot1) != len) {
		return -ENOEXEC;
	}
	if (stage_hash(len, got) || memcmp(got, sha, sizeof(got)) != 0) {
		return -EBADMSG;
	}
	return request_swap();
}

int meshfw_flash_confirm(void *ctx)
{
	ARG_UNUSED(ctx);
	if (boot_write_img_confirmed() || !boot_is_img_confirmed()) {
		return -EIO;
	}
	boot_state = MESHFW_BOOT_CONFIRMED;
	(void)flash_area_erase(slot1, ORDER_OFF, PAGE); /* settled: the old image may come back another way */
	return 0;
}

/* In a trial the reset alone brings the previous image back. Afterwards that image is still in slot 1. */
int meshfw_flash_go_back(void *ctx)
{
	ARG_UNUSED(ctx);
	if (boot_state == MESHFW_BOOT_TRIAL) {
		return 0;
	}
	return image_len(slot1) ? request_swap() : -ENOENT;
}

/* ---- keep page ---- */
const uint8_t *meshfw_keep_page(void)
{
	static uint32_t page[PAGE / 4]; /* not every chip maps slot 1 into memory */

	if (!slot1 || flash_area_read(slot1, KEEP_OFF, page, sizeof(page))) {
		memset(page, 0xff, sizeof(page));
	}
	return (const uint8_t *)page;
}

int meshfw_keep_erase(void)
{
	return slot1 ? flash_area_erase(slot1, KEEP_OFF, PAGE) : -ENODEV;
}

int meshfw_keep_write(uint32_t off, const void *buf, uint32_t len)
{
	return slot1 ? write_units(slot1, KEEP_OFF + off, buf, len) : -ENODEV;
}
