/* SPDX-License-Identifier: MIT
 * zcboot: 4 KB chain loader between an untouched UF2 bootloader and the application (nRF52840).
 * The same algorithm is compiled for the target (main_nrf.c) and for the power-cut models (tests/meshfw).
 *
 * Region from BASE (end of the SoftDevice) to END (settings store):
 *   page 0          this loader, never written by the application
 *   page 1, 2       two job pages; one update uses one page, the next update the other
 *   A: MAXP pages   the image that runs (all images are linked here)
 *   B: MAXP+1 pages staged image at B+1, previous image at B after the swap. Behind A, or anywhere else that
 *                   fl_rd(), fl_er() and fl_cp() reach by address, such as an external flash
 *
 * Offset swap, page by page:  B[i] := A[i]; A[i] := B[i+1].  Revert:  A[i] := B[i].
 * A job page is a header, a few flags and a log of words that only go from ones to zero. An entry is written
 * after its step was verified. A write or erase that lost power may read differently every time, so nothing
 * is acted on until it was written completely in the current power cycle. */
#ifndef ZCBOOT_H
#define ZCBOOT_H
#include <stdint.h>

#ifndef PAGE
#define PAGE 4096u
#endif
#ifndef TRIES
#define TRIES 3u
#endif
#define FF       0xFFFFFFFFu
#define ZC_MAGIC 0x4A42435Au

struct zc_geo {
	uint32_t base, maxp, b;
}; /* geometry, constant per layout; b: address of B */
#define JOB(g, k) ((g)->base + PAGE * (1u + (k)))
#define SLOT_A(g) ((g)->base + PAGE * 3u)
#define SLOT_B(g) ((g)->b)

/* job page, word offsets */
enum {
	H_MAGIC,
	H_SEQ,
	H_NEW,
	H_OLD,
	H_CRCNEW,
	H_CRCOLD,
	H_RES,
	H_CHECK,
	H_WORDS,
	F_CONFIRM = H_WORDS,
	F_CONFIRM2,
	F_DONE,
	F_DONE2,
	F_REFUSED,
	LOG
};

/* platform */
uint32_t fl_rd(uint32_t addr);
void fl_wr(uint32_t addr, uint32_t val);
void fl_er(uint32_t page);
void fl_cp(uint32_t to,
	   uint32_t from);        /* one page, `to` is erased; here word by word unless ZC_COPY_EXTERN */
void fl_settle(uint32_t resumes); /* wait longer after every interruption, before the next erase */

enum { ZC_BOOT, ZC_TRIAL, ZC_DEAD }; /* run A; run A unconfirmed; nothing bootable: go to DFU */
int zc_run(const struct zc_geo *g);
/* application side */
int zc_request(const struct zc_geo *g, uint32_t new_pages, uint32_t old_pages, uint32_t crc_new,
	       uint32_t crc_old);
int zc_confirm(const struct zc_geo *g);
uint32_t zc_crc(uint32_t addr, uint32_t pages);
enum { ZC_ST_CONFIRMED, ZC_ST_TRIAL, ZC_ST_REVERTED };
int zc_state(const struct zc_geo *g);         /* how the running image got here */
uint32_t zc_previous(const struct zc_geo *g); /* pages of the previous image at B, 0 = none */
int zc_abandon(const struct zc_geo *g);       /* in a trial: the next reset restores the previous image */
int zc_back(const struct zc_geo *g); /* after a confirmed update: files the previous image as a new job */
#endif
