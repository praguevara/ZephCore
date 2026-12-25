/*
 * SPDX-License-Identifier: MIT
 * meshfw_flash - flash side of the meshfw port, with our own loader. See meshfw_flash.h.
 *
 * Slot B is behind slot A in the internal flash (meshfw.overlay), where it shares its
 * space with the package, or in an external flash (meshfw_ext.overlay).
 */

#include "meshfw_flash.h"
#include "meshfw_layout.h"

#include <errno.h>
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

#define EXT DT_NODE_EXISTS(DT_NODELABEL(meshfw_store))
#define EXT_BASE	0x12000000u	/* the external flash in the addresses below */

#define A_BASE		ADDR(meshfw_slot_a)
#define KEEP_BASE	ADDR(meshfw_keep)
#define BOOT_SETTINGS	0xFF000u	/* bootloader_settings_t of the Adafruit nRF52 bootloader */
#define B_PAGES		(SIZE(meshfw_slot_b) / PAGE)
#define LINE		256u	/* bytes read or copied at once */

BUILD_ASSERT(PAGE == MESHFW_PAGE);
BUILD_ASSERT(ADDR(meshfw_jobs) == ADDR(meshfw_loader) + PAGE && SIZE(meshfw_jobs) == 2 * PAGE);
BUILD_ASSERT(A_BASE == ADDR(meshfw_loader) + 3 * PAGE);
BUILD_ASSERT(SIZE(meshfw_state) == 2 * PAGE && SIZE(meshfw_keep) == PAGE);
#if EXT
#include <adapters/datastore/ZephyrFsFormat.h>
#define B_BASE		(EXT_BASE + ADDR(meshfw_slot_b))
#define STORE_BASE	(EXT_BASE + ADDR(meshfw_store))
BUILD_ASSERT(SIZE(meshfw_slot_b) >= SIZE(meshfw_slot_a) + PAGE);
#else
#define B_BASE		ADDR(meshfw_slot_b)
BUILD_ASSERT(B_BASE == A_BASE + SIZE(meshfw_slot_a));
#endif

static const struct device *const flash_dev = DEVICE_DT_GET(DT_CHOSEN(zephyr_flash_controller));
static const struct zc_geo geo = {ADDR(meshfw_loader), SIZE(meshfw_slot_a) / PAGE, B_BASE};
static uint32_t store_pages;

/* Bytes of this image as it is in zephyr.bin (linker symbol). */
extern char _flash_used[];

const struct meshfw_image_tag meshfw_image_tag = {
	.magic = MESHFW_TAG_MAGIC,
	.base = A_BASE,
	.len = (uint32_t)_flash_used,
	.version = ZEPHCORE_MESHFW_VERSION,
	.room = EXT ? SIZE(meshfw_slot_a) : 0,
#if EXT
	.store = SIZE(meshfw_store) / PAGE,
#endif
	.settings = CONFIG_ZEPHCORE_MESHFW_SETTINGS,
	.product = "zephcore/" CONFIG_BOARD "/repeater",
};

/* ---- memory by address: internal, or external from EXT_BASE on ---- */
#if EXT
static const struct device *const ext_dev = PARTITION_DEVICE(meshfw_slot_b);
static K_MUTEX_DEFINE(ext_lock);

static void ext_sleep(struct k_work *work)
{
	ARG_UNUSED(work);
	k_mutex_lock(&ext_lock, K_FOREVER);
	zephcore_fs_ext_power_down();
	k_mutex_unlock(&ext_lock);
}
static K_WORK_DELAYABLE_DEFINE(ext_sleep_work, ext_sleep);

/* The part sleeps when nobody has used it for a while. */
static bool ext_begin(void)
{
	k_mutex_lock(&ext_lock, K_FOREVER);
	if (zephcore_fs_ext_power_up()) {
		return true;
	}
	k_mutex_unlock(&ext_lock);
	return false;
}

static int ext_end(int rc)
{
	k_work_reschedule(&ext_sleep_work, K_SECONDS(2));
	k_mutex_unlock(&ext_lock);
	return rc;
}

static bool ext_works(void) { return ext_begin() && ext_end(0) == 0; }
#define IS_EXT(addr) ((addr) >= EXT_BASE)
#define EXT_DO(call) (ext_begin() ? ext_end(call) : -EIO)
#else
static bool ext_works(void) { return true; }
#define IS_EXT(addr) false
#define EXT_DO(call) -EINVAL
#endif

static int mem_read(uint32_t addr, void *b, uint32_t n)
{
	return IS_EXT(addr) ? EXT_DO(flash_read(ext_dev, addr - EXT_BASE, b, n)) : flash_read(flash_dev, addr, b, n);
}

static int mem_write(uint32_t addr, const void *b, uint32_t n)
{
	return IS_EXT(addr) ? EXT_DO(flash_write(ext_dev, addr - EXT_BASE, b, n)) : flash_write(flash_dev, addr, b, n);
}

static int mem_erase(uint32_t addr)
{
	return IS_EXT(addr) ? EXT_DO(flash_erase(ext_dev, addr - EXT_BASE, PAGE)) : flash_erase(flash_dev, addr, PAGE);
}

/* ---- what the loader's code needs from its host ---- */
static uint32_t line[LINE / 4], line_at = UINT32_MAX; /* the last piece read from the external flash; worker only */

uint32_t fl_rd(uint32_t addr)
{
	if (!IS_EXT(addr)) {
		return *(const volatile uint32_t *)(uintptr_t)addr;
	}
	if (addr - addr % LINE != line_at) {
		line_at = addr - addr % LINE;
		if (mem_read(line_at, line, sizeof(line))) {
			memset(line, 0xff, sizeof(line));
			line_at = UINT32_MAX;
		}
	}
	return line[addr % LINE / 4];
}

void fl_wr(uint32_t addr, uint32_t val) { (void)mem_write(addr, &val, sizeof(val)); }
void fl_er(uint32_t page) { line_at = UINT32_MAX; (void)mem_erase(page); }
void fl_settle(uint32_t resumes) { ARG_UNUSED(resumes); }

void fl_cp(uint32_t to, uint32_t from)
{
	static uint32_t b[LINE / 4];

	for (uint32_t i = 0; i < PAGE; i += sizeof(b)) {
		if (mem_read(from + i, b, sizeof(b)) || mem_write(to + i, b, sizeof(b))) {
			break; /* the caller compares */
		}
	}
	line_at = UINT32_MAX;
}

/* ---- areas ---- */
void meshfw_flash_init(void)
{
#if EXT
	store_pages = SIZE(meshfw_store) / PAGE;
#else
	uint32_t run = DIV_ROUND_UP(meshfw_flash_running_len(NULL), PAGE);

	/* After an install slot B holds the previous image, which may be the larger one. */
	store_pages = meshfw_store_pages(B_PAGES, MAX(run, zc_previous(&geo)));
#endif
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
		return EXT ? SIZE(meshfw_slot_a) : (B_PAGES - 1 - store_pages) * PAGE;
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
	case MESHFW_STORE:
#if EXT
		*addr = STORE_BASE + off;
#else	/* from the top down: same place whatever the image size */
		*addr = B_BASE + (B_PAGES - 1 - off / PAGE) * PAGE + off % PAGE;
		*run = PAGE - off % PAGE;
#endif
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
			rc = mem_read(addr, p, n);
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
			rc = mem_write(addr, p, n);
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
	return rc ? rc : mem_erase(addr);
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
	if (bank != 1u) {
		return MESHFW_PF_BOOTLOADER;
	}
	return ext_works() ? 0 : MESHFW_PF_EXT;
}

static bool stage_has_tag(uint32_t from, uint32_t len)
{
	uint32_t want;

	memcpy(&want, meshfw_image_tag.magic, sizeof(want));
	for (uint32_t a = from; a + sizeof(struct meshfw_image_tag) <= from + len; a += 4) {
		struct meshfw_image_tag t;

		if (fl_rd(a) == want && mem_read(a, &t, sizeof(t)) == 0 &&
		    memcmp(t.magic, meshfw_image_tag.magic, sizeof(t.magic)) == 0) {
			return t.base == A_BASE && t.len == len && t.room == meshfw_image_tag.room &&
			       t.store == meshfw_image_tag.store &&
			       memcmp(t.product, meshfw_image_tag.product, sizeof(t.product)) == 0;
		}
	}
	return false;
}

static int stage_hash(uint32_t from, uint32_t len, uint8_t out[32])
{
	psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
	static uint8_t b[512]; /* only the worker comes here */
	size_t n;
	psa_status_t rc = psa_hash_setup(&op, PSA_ALG_SHA_256);

	for (uint32_t off = 0; rc == PSA_SUCCESS && off < len; off += sizeof(b)) {
		uint32_t k = MIN(sizeof(b), len - off);

		rc = mem_read(from + off, b, k) ? PSA_ERROR_STORAGE_FAILURE : psa_hash_update(&op, b, k);
	}
	if (rc == PSA_SUCCESS) {
		rc = psa_hash_finish(&op, out, 32, &n);
	}
	if (rc != PSA_SUCCESS) {
		(void)psa_hash_abort(&op);
	}
	return rc == PSA_SUCCESS ? 0 : -EIO;
}

int meshfw_flash_arm(void *ctx, uint32_t len, const uint8_t sha[32])
{
	const uint32_t stage = B_BASE + PAGE;
	const uint32_t run = DIV_ROUND_UP(meshfw_flash_running_len(ctx), PAGE);
	uint8_t got[32];

	if (len < 0x200 || len > MIN(meshfw_flash_size(ctx, MESHFW_STAGE), SIZE(meshfw_slot_a))) {
		return -EFBIG;
	}
	int rc = meshfw_flash_preflight(ctx);

	if (rc) {
		return rc;
	}
	line_at = UINT32_MAX;
	/* Linked for slot A, for this product, and exactly the image that was ordered. */
	uint32_t sp = fl_rd(stage), pc = fl_rd(stage + 4);

	if (sp - 0x20000000u > 0x40000u || !(pc & 1) || pc - A_BASE >= len || !stage_has_tag(stage, len)) {
		return -ENOEXEC;
	}
	if (stage_hash(stage, len, got) || memcmp(got, sha, sizeof(got)) != 0) {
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
	line_at = UINT32_MAX;
	return zc_state(&geo) == ZC_ST_TRIAL ? zc_abandon(&geo) : zc_back(&geo);
}

/* ---- keep page ---- */
const uint8_t *meshfw_keep_page(void)
{
	return (const uint8_t *)KEEP_BASE;
}

int meshfw_keep_erase(void)
{
	return flash_erase(flash_dev, KEEP_BASE, PAGE);
}

int meshfw_keep_write(uint32_t off, const void *buf, uint32_t len)
{
	return flash_write(flash_dev, KEEP_BASE + off, buf, len);
}
