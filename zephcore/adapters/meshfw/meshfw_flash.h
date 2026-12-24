/*
 * SPDX-License-Identifier: MIT
 * meshfw_flash - flash side of the meshfw port: the areas of the portable core,
 * the loader's jobs, the bootloader preflight and the keep page.
 * meshfw_flash.c: nRF52840 with our own loader. meshfw_mcuboot.c: any chip whose
 * application runs from an MCUboot slot.
 */
#ifndef MESHFW_FLASH_H
#define MESHFW_FLASH_H

#include <meshfw.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Sizes the areas for this boot. Before anything else here. */
void meshfw_flash_init(void);

int meshfw_flash_read(void *ctx, enum meshfw_area a, uint32_t off, void *buf, uint32_t len);
int meshfw_flash_write(void *ctx, enum meshfw_area a, uint32_t off, const void *buf, uint32_t len);
int meshfw_flash_erase(void *ctx, enum meshfw_area a, uint32_t off);
uint32_t meshfw_flash_size(void *ctx, enum meshfw_area a);
uint32_t meshfw_flash_running_len(void *ctx);

enum meshfw_boot meshfw_flash_boot_state(void *ctx);
/* 0, or why this node cannot take an update: */
enum { MESHFW_PF_NO_LOADER = -1, MESHFW_PF_BOOTLOADER = -2 };
int meshfw_flash_preflight(void *ctx);
int meshfw_flash_arm(void *ctx, uint32_t len, const uint8_t sha[32]);
int meshfw_flash_confirm(void *ctx);
int meshfw_flash_go_back(void *ctx);

/* What an image says about itself. The adapter looks for it in a staged image, tools/meshfw/release.py in a build. */
#define MESHFW_TAG_MAGIC "meshfw-image-v1"
struct meshfw_image_tag {
	char magic[16];
	uint32_t base, len, version;	/* with MCUboot: address of slot 0, room for the next image */
	char product[52];	/* "zephcore/<board>/<role>" */
};
extern const struct meshfw_image_tag meshfw_image_tag;

/* Keep page: what an install must not lose. The clock is appended to while a
 * trial runs, so a revert does not take the wall clock back to the install. */
#define MESHFW_KEEP_ID_MAX	128
#define MESHFW_KEEP_PREFS_MAX	2784

struct meshfw_keep {
	uint32_t magic;
	uint32_t clock;
	uint16_t id_len, prefs_len;
	uint16_t image_pages, reserved;	/* size of the image that was running */
	uint8_t check[8];	/* SHA-256 over id and prefs, truncated */
	uint8_t id[MESHFW_KEEP_ID_MAX];
	uint8_t prefs[MESHFW_KEEP_PREFS_MAX];
};

const struct meshfw_keep *meshfw_keep_get(void);	/* NULL unless complete and undamaged */
int meshfw_keep_put(struct meshfw_keep *k);		/* fills in magic, image_pages and check */
void meshfw_keep_clock(uint32_t clock);
uint32_t meshfw_keep_last_clock(void);			/* 0 = none, or a 0 was noted: used up */
void meshfw_keep_wipe(void);

/* The page itself, by meshfw_flash.c or meshfw_mcuboot.c. keep_page(): valid until the next call of anything here. */
const uint8_t *meshfw_keep_page(void);
int meshfw_keep_erase(void);
int meshfw_keep_write(uint32_t off, const void *buf, uint32_t len);

#ifdef __cplusplus
}
#endif
#endif
