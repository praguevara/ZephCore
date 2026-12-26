/* SPDX-License-Identifier: MIT
 * The flash of a P1: the internal one at its real addresses, and the external chip as the loader sees it, one edge of a pin at a
 * time. Power cuts leave a write or an erase half done. */
#include "flash.h"
#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <zephyr/drivers/flash.h>
#include <zephyr/kernel.h>

#define FLASH_FROM 0x10000u
#define FLASH_END  0x100000u
#define PAGE_ 4096u
#define CHIP 0x200000u
#define SCK 21
#define CS 25
#define IO0 20
#define IO1 24
#define IO2 22
#define IO3 23

uint8_t *const flash = (uint8_t *)0x2A000u;
const struct device dev_internal = {0}, dev_external = {1};
void (*sleep_work)(struct k_work *);
long cut = -1;
jmp_buf dark;
unsigned failed;
bool chip_dead;
uint32_t loader(void);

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
		if (++failed > 20) {
			exit(1);
		}
	}
}

void lock_check(int taken) { check(taken == 0, "the lock of the external flash is not given back", 0); }

/* ---- writing and erasing, with power cuts ---- */
static void program(uint8_t *at, const uint8_t *b, uint32_t n)
{
	if (cut >= 0 && cut-- == 0) {
		uint32_t k = rnd(n + 1);

		for (uint32_t i = 0; i < n && i <= k; i++) {
			at[i] &= i < k ? b[i] : (uint8_t)(b[i] | rnd(256));
		}
		longjmp(dark, 1);
	}
	for (uint32_t i = 0; i < n; i++) {
		at[i] &= b[i];
	}
}

static void erase(uint8_t *at)
{
	if (cut >= 0 && cut-- == 0) {
		uint32_t k = rnd(3);

		for (uint32_t i = 0; i < PAGE_; i++) {	/* some cells, up to an address, or nothing */
			at[i] |= k == 0 ? (uint8_t)rnd(256) : k == 1 && i < PAGE_ / 2 ? 0xff : 0;
		}
		longjmp(dark, 1);
	}
	memset(at, 0xff, PAGE_);
}

/* ---- the chip ---- */
static struct {
	uint8_t mem[CHIP], in[4 + 256];
	uint32_t bits, busy;			/* polls until the work in progress is done */
	bool asleep, may_write;
} chip;
static uint32_t level, dir;			/* of port 0 */

static bool selected(void) { return dir >> CS & 1 && !(level >> CS & 1); }
static uint32_t address(void) { return ((uint32_t)chip.in[1] << 16 | (uint32_t)chip.in[2] << 8 | chip.in[3]) % CHIP; }

static void chip_done(void)			/* CS goes up: the command counts */
{
	uint8_t op = chip.in[0];

	if (chip.bits < 8 || chip_dead || (chip.asleep && op != 0xAB)) {
		return;
	}
	if (chip.busy) {			/* it takes nothing but the question whether it is done */
		check(op == 0x05 || op == 0xAB || op == 0x9F, "a command to the chip while it is busy", 0);
		chip.busy -= op == 0x9F;	/* time passes */
		return;
	}
	switch (op) {
	case 0xAB: chip.asleep = false; break;
	case 0xB9: chip.asleep = true; break;
	case 0x06: chip.may_write = true; break;
	case 0x20:
		check(chip.bits == 32 && chip.may_write && address() % PAGE_ == 0, "a bad erase command", 0);
		erase(chip.mem + address());
		chip.may_write = false;
		chip.busy = 1 + rnd(50);
		break;
	case 0x02: {
		uint32_t n = chip.bits / 8 - 4;

		check(chip.may_write && chip.bits % 8 == 0 && n && address() % 256 + n <= 256, "a bad program command", 0);
		for (uint32_t i = 0; i < n; i++) {
			check((chip.mem[address() + i] & chip.in[4 + i]) == chip.in[4 + i], "bits written twice in the chip", 0);
		}
		program(chip.mem + address(), chip.in + 4, n);
		chip.may_write = false;
		chip.busy = 1 + rnd(5);
		break;
	}
	case 0x03: case 0x05: case 0x9F: break;
	default: check(false, "a command that the chip does not know", 0);
	}
}

static void chip_clock(void)			/* SCK goes up */
{
	check((level >> IO2 & 1) && (level >> IO3 & 1), "WP# or HOLD# is low", 0);
	if (chip.bits / 8 < sizeof(chip.in)) {
		uint8_t *b = &chip.in[chip.bits / 8];

		*b = (uint8_t)(*b << 1 | (level >> IO0 & 1));
	}
	chip.bits++;
}

static uint32_t chip_out(void)			/* what it puts on IO1 after the last clock */
{
	static const uint8_t id[3] = {0x85, 0x60, 0x15};
	uint32_t k = chip.bits - 1;
	uint8_t op = chip.in[0], v = 0xff;

	if (chip_dead || chip.asleep || chip.bits < 9 || (chip.busy && op != 0x05)) {
		return 1;			/* the pull-up */
	}
	if (op == 0x03 && k >= 32) {
		k -= 32;
		v = chip.mem[(address() + k / 8) % CHIP];
	} else if (op == 0x05) {
		k -= 8;
		if (k == 7 && chip.busy) {
			chip.busy--;
			return 1;
		}
		v = (uint8_t)(chip.busy ? 1 : 0) | (uint8_t)(chip.may_write ? 2 : 0);
	} else if (op == 0x9F) {
		k -= 8;
		v = k / 8 < 3 ? id[k / 8] : 0;
	}
	return v >> (7 - k % 8) & 1;
}

/* ---- the registers that the loader uses ---- */
static uint32_t nvmc, timer;

static void pins(uint32_t l, uint32_t d)
{
	bool was = selected(), clock = level >> SCK & 1;

	level = l;
	dir = d;
	if (!was && selected()) {
		check(!(level >> SCK & 1), "the clock is not low when the chip is selected", 0);
		chip.bits = 0;
	} else if (was && !selected()) {
		chip_done();
	} else if (selected() && !clock && level >> SCK & 1) {
		chip_clock();
	}
}

uint32_t reg_rd(uint32_t a)
{
	if (a >= FLASH_FROM && a < FLASH_END) {
		return *(uint32_t *)(uintptr_t)a;
	}
	switch (a) {
	case 0x4001E400: return 1;
	case 0x40008540: return timer += 100000;
	case 0x50000510: return selected() ? chip_out() << IO1 : ~0u;
	case 0x50000514: return dir;
	default: check(false, "the loader reads an unknown register", 0); return 0;
	}
}

void reg_wr(uint32_t a, uint32_t v)
{
	if (a >= FLASH_FROM && a < FLASH_END) {
		check(nvmc == 1 && a >= 0x28000 && a < 0xCD000, "the loader writes where it should not", 0);
		program((uint8_t *)(uintptr_t)a, (const uint8_t *)&v, 4);
	} else if (a >= 0x50000700 && a < 0x50000780) {
		uint32_t bit = 1u << (a - 0x50000700) / 4;

		pins(level, v & 1 ? dir | bit : dir & ~bit);
	} else {
		switch (a) {
		case 0x4001E504: nvmc = v; break;
		case 0x4001E508:
			check(nvmc == 2 && v % PAGE_ == 0 && v >= 0x28000 && v < 0xCD000, "the loader erases where it should not", 0);
			erase((uint8_t *)(uintptr_t)v);
			break;
		case 0x4000800C: timer = 0; break;
		case 0x50000508: pins(level | v, dir); break;
		case 0x5000050C: pins(level & ~v, dir); break;
		case 0x40008508: case 0x40008510: case 0x40008040: case 0x40008000: case 0x40008004: case 0x40010600: break;
		default: check(false, "the loader writes an unknown register", 0);
		}
	}
}

/* ---- the drivers of the application ---- */
int ext_holders;
static uint8_t *place(const struct device *d, uint32_t off, uint32_t n)
{
	if (d->ext) {
		check(!chip.asleep && ext_holders == 1, "the application uses the chip without holding it awake", 0);
		check(off <= CHIP && n <= CHIP - off, "outside the chip", 0);
		return chip.mem + off;
	}
	check(off >= 0x27000 && off + n <= FLASH_END, "outside the flash", 0);
	return (uint8_t *)(uintptr_t)off;
}

int flash_read(const struct device *d, uint32_t off, void *b, uint32_t n) { memcpy(b, place(d, off, n), n); return 0; }
int flash_write(const struct device *d, uint32_t off, const void *b, uint32_t n)
{
	uint8_t *p = place(d, off, n);

	check(off % 4 == 0 && n % 4 == 0, "a write that is not aligned", 0);
	check(d->ext ? off >= 0x100000 : off >= 0x28000 && (off < 0x2A000 || off >= 0xCD000), "the application writes where it should not", 0);
	program(p, b, n);
	return 0;
}
int flash_erase(const struct device *d, uint32_t off, uint32_t n)
{
	check(off % PAGE_ == 0 && n == PAGE_, "an erase that is not aligned", 0);
	check(d->ext ? off >= 0x100000 : off >= 0x28000 && (off < 0x2A000 || off >= 0xCD000), "the application erases where it should not", 0);
	erase(place(d, off, n));
	return 0;
}
bool zephcore_fs_ext_begin(void) { chip.asleep = false; ext_holders += !chip_dead; return !chip_dead; }
void zephcore_fs_ext_end(void) { check(--ext_holders == 0, "the lock of the external flash", 0); }
void zephcore_fs_ext_idle(void) { check(!ext_holders, "sleep while in use", 0); chip.asleep = true; }
void idle(void)
{
	if (sleep_work) {
		sleep_work(NULL);
		sleep_work = NULL;
	}
}

/* ---- the node ---- */
void put_bootloader(bool ours)
{
	uint32_t *page = (uint32_t *)0x27000u;

	(void)ours;
	page[0] = 0x20040000u;
	page[1] = 0x27101u;
	*(uint32_t *)0xFF000u = 1;		/* the bootloader has a valid application, without a checksum */
}

void flash_blank(void)
{
	static bool mapped;

	if (!mapped && mmap((void *)FLASH_FROM, FLASH_END - FLASH_FROM, PROT_READ | PROT_WRITE,
			    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != (void *)FLASH_FROM) {
		perror("mmap");
		exit(2);
	}
	mapped = true;
	memset((void *)FLASH_FROM, 0xff, FLASH_END - FLASH_FROM);
	for (uint32_t i = 0; i < CHIP; i++) {	/* whatever another firmware left there */
		chip.mem[i] = (uint8_t)rnd(256);
	}
	put_bootloader(true);
}

/* The loader, with power cuts, until something boots */
bool run_loader(unsigned run, unsigned cuts)
{
	volatile unsigned left = cuts;
	uint32_t a;

	chip.busy = chip.asleep || rnd(3) ? 0 : rnd(100);	/* a reset does not reach the chip: it may still work, or sleep */
	if (setjmp(dark)) {
		left--;
		chip.busy = 0;
		chip.asleep = false;
	}
	level = dir = nvmc = 0;			/* the pins are as after a reset */
	chip.may_write = false;
	cut = left ? (long)rnd((const uint32_t[]){30, 3000, 170000}[rnd(3)]) : -1;
	a = loader();
	cut = -1;
	check(!selected() && dir == 0, "the loader leaves the pins as outputs", run);
	check(a == 0x2A000, "nothing to boot", run);
	return a != 0;
}

extern const struct app app_0, app_1;
const struct app *app(int image) { return image ? &app_1 : &app_0; }
