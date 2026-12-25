/* SPDX-License-Identifier: MIT  nRF52840 glue: vectors, NVMC, external flash, jump. No libc, no interrupts, no .data/.bss. */
#include "zcboot.h"

#ifndef ZC_HOST /* tests/meshfw/ext runs the rest of this file on a PC */
static uint32_t rd(uint32_t a) { return *(volatile uint32_t *)a; }
static void wr(uint32_t a, uint32_t v) { *(volatile uint32_t *)a = v; }
static void sync(void) { __asm__ volatile("dsb\n isb"); }
#endif

#define NVMC 0x4001E000u

/* A watchdog that the application left running goes on through a reset. */
static void feed(void) { wr(0x40010600u, 0x6E524635u); }

/* ---- internal flash ---- */
static void nv(uint32_t mode) { wr(NVMC + 0x504, mode); sync(); }
static void busy(void) { while (!(rd(NVMC + 0x400) & 1)) {} }

/* ---- external flash (ZC_EXT_*: the QSPI pins, port * 32 + pin) ----
 * Plain SPI by hand, mode 0, one data lane: every such part knows these commands, whatever its quad settings are, and
 * nothing here depends on the QSPI peripheral. Addresses from ZC_EXT_BASE on. */
#ifdef ZC_EXT_CS
#define GPIO(p, reg) (0x50000000u + 0x300u * ((p) / 32) + (reg))
#define BIT(p)       (1u << (p) % 32)
enum { OUTSET = 0x508, OUTCLR = 0x50C, IN = 0x510, DIR = 0x514, PIN_CNF = 0x700 };
enum { CNF_RESET = 2, CNF_OUT = 3, CNF_IN_UP = 3 << 2, CNF_IDLE_UP = 3 << 2 | 2 };
enum { READ = 0x03, PROGRAM = 0x02, STATUS = 0x05, WRITE_ENABLE = 0x06, ERASE_4K = 0x20, READ_ID = 0x9F, WAKE = 0xAB, SLEEP = 0xB9 };

static const uint8_t outputs[] = {ZC_EXT_CS, ZC_EXT_IO2, ZC_EXT_IO3, ZC_EXT_SCK, ZC_EXT_IO0};

static void cnf(uint32_t p, uint32_t v) { wr(GPIO(p, PIN_CNF + 4 * (p % 32)), v); }
static void set(uint32_t p) { wr(GPIO(p, OUTSET), BIT(p)); }
static void clear(uint32_t p) { wr(GPIO(p, OUTCLR), BIT(p)); }

static uint32_t spi(uint32_t out, uint32_t bits)
{
	uint32_t in = 0;

	while (bits--) {
		wr(GPIO(ZC_EXT_IO0, out >> bits & 1 ? OUTSET : OUTCLR), BIT(ZC_EXT_IO0));
		set(ZC_EXT_SCK);
		in = in << 1 | (rd(GPIO(ZC_EXT_IO1, IN)) >> ZC_EXT_IO1 % 32 & 1);
		clear(ZC_EXT_SCK);
	}
	return in;
}

static void command(uint32_t op)
{
	clear(ZC_EXT_CS);
	spi(op, 8);
	set(ZC_EXT_CS);
}

/* The answer to a command. A part that does not answer reads as ones. */
static uint32_t ask(uint32_t op, uint32_t bits)
{
	uint32_t v;

	clear(ZC_EXT_CS);
	spi(op, 8);
	v = spi(0, bits);
	set(ZC_EXT_CS);
	return v;
}

/* An erase takes up to 0.4 s; this gives up after about two. */
static void ext_ready(void)
{
	for (uint32_t i = 0; i < 400000 && (ask(STATUS, 8) & 1); i++) {
		feed();
	}
}

/* On first use. The part may sleep, still wait for its supply, or finish an erase that a reset interrupted: it answers
 * nothing until then. */
static void ext_open(void)
{
	if (rd(GPIO(ZC_EXT_CS, DIR)) & BIT(ZC_EXT_CS)) {
		return;
	}
	set(ZC_EXT_CS);
	set(ZC_EXT_IO2); /* WP#, HOLD# */
	set(ZC_EXT_IO3);
	clear(ZC_EXT_SCK);
	for (uint32_t i = 0; i < sizeof(outputs); i++) {
		cnf(outputs[i], CNF_OUT);
	}
	cnf(ZC_EXT_IO1, CNF_IN_UP);
	for (uint32_t t = 0; t < 10000; t++) {
		uint32_t id;

		command(WAKE);
		for (uint32_t i = 0; i < 1000; i++) { /* 50 us or more */
			(void)rd(GPIO(ZC_EXT_IO1, IN));
		}
		id = ask(READ_ID, 24);
		if (id != 0 && id != 0xFFFFFF) {
			break;
		}
		feed();
	}
	ext_ready();
}

static void ext_close(void)
{
	if (rd(GPIO(ZC_EXT_CS, DIR)) & BIT(ZC_EXT_CS)) {
		command(SLEEP);
		cnf(ZC_EXT_CS, CNF_IDLE_UP);
		for (uint32_t i = 1; i < sizeof(outputs); i++) {
			cnf(outputs[i], CNF_RESET);
		}
		cnf(ZC_EXT_IO1, CNF_RESET);
	}
}

static uint32_t ext_rd(uint32_t a)
{
	uint32_t v;

	ext_open();
	clear(ZC_EXT_CS);
	spi((uint32_t)READ << 24 | (a - ZC_EXT_BASE), 32);
	v = spi(0, 32);
	set(ZC_EXT_CS);
	return __builtin_bswap32(v);
}

static void ext_er(uint32_t a)
{
	ext_open();
	command(WRITE_ENABLE);
	clear(ZC_EXT_CS);
	spi((uint32_t)ERASE_4K << 24 | (a - ZC_EXT_BASE), 32);
	set(ZC_EXT_CS);
	ext_ready();
}

/* 256 bytes at a time, from internal flash or from the part itself */
static void ext_cp(uint32_t to, uint32_t from)
{
	uint32_t w[64];

	for (uint32_t at = 0; at < PAGE; at += sizeof(w)) {
		for (uint32_t i = 0; i < 64; i++) {
			w[i] = fl_rd(from + at + 4 * i);
		}
		ext_open();
		command(WRITE_ENABLE);
		clear(ZC_EXT_CS);
		spi((uint32_t)PROGRAM << 24 | (to + at - ZC_EXT_BASE), 32);
		for (uint32_t i = 0; i < 64; i++) {
			spi(__builtin_bswap32(w[i]), 32);
		}
		set(ZC_EXT_CS);
		ext_ready();
	}
}
#define IS_EXT(a) ((a) >= ZC_EXT_BASE && (a) < ZC_EXT_BASE + (1u << 24))
#else
#define IS_EXT(a) 0
static uint32_t ext_rd(uint32_t a) { (void)a; return FF; }
static void ext_er(uint32_t a) { (void)a; }
static void ext_cp(uint32_t to, uint32_t from) { (void)to; (void)from; }
static void ext_close(void) {}
#endif

/* ---- what zcboot.c asks for ---- */
uint32_t fl_rd(uint32_t a) { return IS_EXT(a) ? ext_rd(a) : rd(a); }
void fl_wr(uint32_t a, uint32_t v) { nv(1); wr(a, v); busy(); nv(0); } /* job pages and slot A only */
void fl_er(uint32_t a)
{
	feed();
	if (IS_EXT(a)) {
		ext_er(a);
	} else {
		nv(2); wr(NVMC + 0x508, a); busy(); nv(0);
	}
}
void fl_cp(uint32_t to, uint32_t from)
{
	if (IS_EXT(to)) {
		ext_cp(to, from);
		return;
	}
	for (uint32_t i = 0; i < PAGE; i += 4) {
		fl_wr(to + i, fl_rd(from + i));
	}
}

/* A supply that keeps collapsing must not erase the same page all night: 2, 4, 8 ... 1024 s. TIMER0 at 31250 Hz. */
void fl_settle(uint32_t n)
{
	uint32_t ticks = n ? 31250u << (n < 10 ? n : 10) : 0;

	wr(0x40008508u, 3);
	wr(0x40008510u, 9);
	wr(0x4000800Cu, 1);
	wr(0x40008000u, 1);
	do {
		feed();
		wr(0x40008040u, 1);
	} while (rd(0x40008540u) < ticks);
	wr(0x40008004u, 1);
}

static const struct zc_geo geo = {ZC_BASE, ZC_MAXP, ZC_SLOT_B};
_Static_assert(LOG + 3 * ZC_MAXP + TRIES + 6 <= PAGE / 4, "job page too small");

/* Address of the vectors to start, or 0 */
static uint32_t choose(void)
{
	int r = zc_run(&geo);
	uint32_t a = SLOT_A(&geo), sp = rd(a), pc = rd(a + 4);

	ext_close();
	return r == ZC_DEAD || sp - 0x20000000u > 0x40000u || !(pc & 1) || pc - a >= ZC_MAXP * PAGE ? 0 : a;
}

#ifndef ZC_HOST
extern uint32_t __stack[];
void Reset_Handler(void);
static void Fault(void);

__attribute__((section(".vectors"), used)) static void (*const vec[16])(void) = {
	(void (*)(void))__stack, Reset_Handler, Fault, Fault, Fault, Fault, Fault, Fault,
	Fault, Fault, Fault, Fault, Fault, Fault, Fault, Fault};

/* Nothing bootable, or a fault in here: ask the UF2 bootloader for Bluetooth DFU, reachable without a cable. */
static void __attribute__((noreturn)) dead(void)
{
	wr(0x4000051Cu, 0xA8);                   /* POWER.GPREGRET = OTA DFU */
	sync();
	wr(0xE000ED0Cu, 0x05FA0004u);            /* AIRCR.SYSRESETREQ */
	for (;;) {}
}
static void Fault(void) { dead(); }

void Reset_Handler(void)
{
	__asm__ volatile("cpsid i");
	uint32_t a = choose();

	if (!a) {
		dead();
	}
	uint32_t sp = rd(a), pc = rd(a + 4);

	for (uint32_t i = 0; i < 8; i++) {       /* write-protect this page until the next reset (first free ACL) */
		uint32_t acl = 0x4001E800u + 16u * i;

		if (!rd(acl + 8)) {
			wr(acl, ZC_BASE); wr(acl + 4, PAGE); wr(acl + 8, 1u << 1);
			break;
		}
	}
	wr(0xE000ED08u, a);                      /* VTOR */
	__asm__ volatile("msr control, %2\n isb\n msr msp, %0\n cpsie i\n bx %1" :: "r"(sp), "r"(pc), "r"(0));
	__builtin_unreachable();
}
#endif
