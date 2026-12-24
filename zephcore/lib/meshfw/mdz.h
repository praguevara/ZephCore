/* SPDX-License-Identifier: MIT
 * mdz: decoder for relocation-aware firmware patches. Two formats: 1 for Cortex-M (Thumb-2, mdz.c, encoder
 * tools/meshfw/mdz.py), 2 for Espressif chips (Xtensa and RISC-V, mdz2.c, encoder tools/meshfw/mdz2enc.c). A
 * node has the one that its chip needs, everything else has both. */
#ifndef MDZ_H
#define MDZ_H
#include <stdint.h>

#if defined(__XTENSA__) || (defined(__riscv) && __riscv_xlen == 32)
#define MDZ_V1 0
#define MDZ_V2 1
#elif defined(__ARM_ARCH_PROFILE) && __ARM_ARCH_PROFILE == 'M'
#define MDZ_V1 1
#define MDZ_V2 0
#else
#define MDZ_V1 1
#define MDZ_V2 1
#endif

#ifdef __cplusplus
extern "C" {
#endif

#ifndef MDZ_PAGE
#define MDZ_PAGE 256 /* bytes per write_new() call, a power of two */
#endif
#ifndef MDZ_MAX_MAP
#define MDZ_MAX_MAP 512 /* address-map segments; the encoder's limit must not be larger */
#endif

enum {
	MDZ_OK = 0,
	MDZ_E_FORMAT = -1,  /* not a patch, or a version this decoder does not know */
	MDZ_E_LIMIT = -2,   /* needs more than this decoder or the caller allows */
	MDZ_E_CORRUPT = -3, /* damaged, truncated, or made for another image */
	MDZ_E_IO = -4,      /* a callback failed */
};

/* Offsets are relative to the start of each object. Callbacks return 0 on success. */
struct mdz_io {
	void *ctx;
	int (*read_patch)(void *ctx, uint32_t off, void *buf, uint32_t len);
	int (*read_old)(void *ctx, uint32_t off, void *buf, uint32_t len);
	/* Only ever asks for bytes already passed to write_new(). */
	int (*read_new)(void *ctx, uint32_t off, void *buf, uint32_t len);
	/* Called with ascending, contiguous offsets, MDZ_PAGE bytes each, the last one shorter. */
	int (*write_new)(void *ctx, uint32_t off, const void *buf, uint32_t len);
	/* Optional: called once per page and during long scans; feed watchdogs, let threads run. */
	void (*yield)(void *ctx);
};

#define MDZ_CODECS (MDZ_V1 << 1 | MDZ_V2 << 2) /* bit n: this decoder reads format n */

struct mdz_info {
	uint32_t old_len, new_len;
	uint32_t body; /* patch offset of the coded data */
	/* format 1; 0 in format 2 */
	uint32_t text_start, old_text_end, new_text_end; /* offsets */
	uint32_t base; /* link address of offset 0, the same for both images */
	uint32_t ram, ram_len;
};

struct mdz_seg {
	uint32_t from; /* offset in its region, in the old image */
	int32_t delta;
};

#define MDZ_NCTX 2058
#define MDZ_NLIT 4864

#define MDZ2_STATE 22400 /* bytes for format 2, struct mdz2_state in mdz2.h */

/* About 22 KB. Static or borrowed; holds no pointers of its own once mdz_apply() returns. */
struct mdz_state {
	const struct mdz_io *io;
	struct mdz_info in;
	uint32_t patch_len, patch_pos;
	uint32_t range, code;
	uint32_t pos; /* next new-image offset */
	int err;
#if MDZ_V1
	uint8_t hist;
	uint8_t prev;  /* last byte written */
	uint32_t last; /* new offset of the last changed instruction */
	uint32_t old_at, in_n, in_i;
	uint16_t nmap[2];
	uint16_t mtf_n;
	uint32_t mtf[32];
	uint32_t marks[16]; /* literal-pool words ahead of the walk, one bit per word */
	uint32_t kd[512];
	uint8_t kh[512];
	uint8_t inbuf[32], oldbuf[64];
	uint8_t page[MDZ_PAGE];
	struct mdz_seg map[MDZ_MAX_MAP];
	uint16_t ctx[MDZ_NCTX];
	uint16_t lit[MDZ_NLIT];
#endif
#if MDZ_V2
	uint32_t room[(MDZ2_STATE - 21144 * MDZ_V1) / 4];
#endif
};

/* Parse and validate the header only. */
int mdz_info(const struct mdz_io *io, uint32_t patch_len, struct mdz_info *info);

/* Rebuild the new image. old_len and max_new_len are the caller's own limits: the patch is refused if
 * it was made for another length or would write past max_new_len.
 * The result is NOT authenticated: check the SHA-256 of the old image before, and of the new image after,
 * against a signed manifest. A valid patch on the wrong old image decodes to garbage without an error. */
int mdz_apply(struct mdz_state *s, const struct mdz_io *io, uint32_t patch_len, uint32_t old_len,
	      uint32_t max_new_len);

#ifdef __cplusplus
}
#endif
#endif
