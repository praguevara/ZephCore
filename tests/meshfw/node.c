/* SPDX-License-Identifier: MIT
 * One node from end to end, with real builds: the whole core, the flash part of the adapter and the loader on a simulated flash
 * (mcuboot/: MCUboot; ext/: a P1 with our own loader and an external flash). The package comes in through `fw load`, as over
 * USB. First the whole story, then `runs` updates with power cuts at any write or erase.
 *   node <old image> <new image> <package.mfw> [runs]
 * Images: zephyr.signed.bin, or zephyr.bin of a P1. */
#include "flash.h"
#include "app.h"
#include "zota.h"

#include <meshfw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MIN 60000ull
#define HOUR (60 * MIN)

static uint8_t *img[2], *package;
static uint32_t len[2], ver[2], package_len;
static uint8_t settings[2];
static const struct app *a;		/* of the image that runs */
static struct { uint8_t format, value; } prefs;	/* the file with the settings */
static char product[64];
static uint64_t mem[MESHFW_SIZE / 8], scratch[MESHFW_SCRATCH / 8];
static struct meshfw *const m = (struct meshfw *)mem;
static uint64_t now, up, reset_at, tick_at;
static bool work, quiet;

static int p_send(void *c, const uint8_t *f, uint32_t n, const struct meshfw_path *p) { (void)c, (void)f, (void)n, (void)p; return 0; }
static uint32_t p_airtime(void *c, uint32_t n) { (void)c; return 150 + n * 6; }
static bool p_true(void *c) { (void)c; return true; }
static uint32_t p_rand(void *c) { (void)c; return rnd(0xffffffff); }
static uint32_t p_mv(void *c) { (void)c; return 4000; }
static int running(void);
static int p_save(void *c, uint8_t next)
{
	struct meshfw_keep k;

	(void)c;
	if (!a->keep_start(&k, settings[running()], next)) {
		memcpy(k.prefs, &prefs, sizeof(prefs));
		k.prefs_len = sizeof(prefs);
	}
	k.clock = 1;
	k.id[0] = 7;
	k.id_len = 1;
	return a->keep_put(&k);
}
static void p_reset(void *c, uint32_t ms) { (void)c; reset_at = now + ms; }
static void p_probe(void *c, uint32_t what) { (void)c; meshfw_evidence(m, what & (MESHFW_EV_ANSWERED | MESHFW_EV_TRACE), now - up); }
static void p_wake(void *c) { (void)c; work = true; }

static int running(void)
{
	for (int k = 0; k < 2; k++) {
		if (!memcmp(flash, img[k], len[k])) {
			return k;
		}
	}
	return -1;
}

/* What the firmware does with its settings at a start (server_main_common.cpp) */
static void read_prefs(uint8_t own)
{
	if (a->boot_state(NULL) != MESHFW_BOOT_CONFIRMED && a->keep_prefs_due(own)) {
		memcpy(&prefs, a->keep_get()->prefs, sizeof(prefs));
		a->keep_clock(MESHFW_KEEP_PREFS_USED);
	}
	check(prefs.format <= own, "an older firmware reads the settings of a newer one", 0);
	prefs.format = own;
}

static void start(unsigned cuts)
{
	int k;

	run_loader(0, cuts);
	k = running();
	check(k >= 0, "a mixed image runs", 0);
	if (k < 0) {
		exit(1);
	}
	a = app(k);
	const struct meshfw_port port = {
		.read = a->read, .write = a->write, .erase = a->erase, .size = a->size, .running_len = a->running_len,
		.send = p_send, .airtime = p_airtime, .idle = p_true, .rand32 = p_rand, .battery_mv = p_mv,
		.boot_state = a->boot_state, .preflight = a->preflight, .arm = a->arm, .confirm = a->confirm, .go_back = a->go_back,
		.reset = p_reset, .save_critical = p_save, .identity_ok = p_true, .probe = p_probe, .wake_worker = p_wake,
	};

	a->init();
	up = now;
	reset_at = tick_at = 0;
	work = false;
	read_prefs(settings[k]);
	check(!meshfw_init(m, &port, product, ver[k], settings[k], 0), "init", 0);
}

static void run_for(uint64_t ms)
{
	for (uint64_t end = now + ms; now < end; now += 1000) {
		if (reset_at && now >= reset_at) {
			start(rnd(3));
		}
		for (int i = 0; i < 50 && work; i++) {
			work = meshfw_work(m, scratch);
			tick_at = 0;
		}
		if (now % (10 * MIN) == 0) {
			meshfw_evidence(m, MESHFW_EV_HEARD | MESHFW_EV_FLOOD, now - up);
		}
		if (now >= tick_at) {
			tick_at = now + meshfw_tick(m, now - up);
		}
		if (now % 10000 == 0) {
			idle();
		}
	}
}

static const char *say(const char *line, bool show)
{
	static char r[MESHFW_REPLY];

	check(meshfw_cli(m, line, true, r, now - up), "not a fw command", 0);
	if (show && !quiet) {
		printf("%3u h  > %-18.18s %s\n", (unsigned)(now / HOUR), line, r);
	}
	tick_at = 0;
	run_for(1000);
	return r;
}

static uint8_t *slurp(const char *f, uint32_t *n)
{
	FILE *h = fopen(f, "rb");
	uint8_t *b = calloc(1, SLOT_BYTES);

	if (!h) {
		perror(f);
		exit(2);
	}
	*n = (uint32_t)fread(b, 1, SLOT_BYTES, h);
	fclose(h);
	return b;
}

/* As tools/meshfw/meshfw.py does it: the reply says where to go on */
static void load(void)
{
	char line[300];
	uint32_t off = 0;

	for (int guard = 0; guard < 100000; guard++) {
		uint32_t cutoff = 1u + package[0], n = package_len - off < 112 ? package_len - off : 112;
		const char *r, *q;
		int at;

		n = off < cutoff && off + n > cutoff ? cutoff - off : n;
		at = snprintf(line, sizeof(line), "fw load %u ", (unsigned)off);
		for (uint32_t i = 0; i < n; i++) {
			at += snprintf(line + at, sizeof(line) - (size_t)at, "%02x", package[off + i]);
		}
		r = say(line, false);
		q = strstr(r, ": at ");
		if (!q) {
			return;
		}
		off = (uint32_t)atoi(q + 5);
	}
}

/* fetch (here: it is there), build, install */
static void bring(void)
{
	char line[100], version[24];
	uint8_t id[ZOTA_ID];
	uint32_t v = ver[1];
	int at = snprintf(version, sizeof(version), "%u.%u.%u", (unsigned)(v >> 24), (unsigned)(v >> 16 & 255), (unsigned)(v >> 8 & 255));

	if (v & 255) {
		snprintf(version + at, sizeof(version) - (size_t)at, "-%u", (unsigned)(v & 255));
	}
	zota_id(package + 1, package[0], id);
	at = snprintf(line, sizeof(line), "fw get %s ", version);
	for (uint32_t i = 0; i < ZOTA_ID; i++) {
		at += snprintf(line + at, sizeof(line) - (size_t)at, "%02x", id[i]);
	}
	say(line, true);
	run_for(10 * MIN);
	say("fw", true);
	snprintf(line, sizeof(line), "fw install %s force", version);
	say(line, true);
	run_for(30 * MIN);
	say("fw", true);
}

/* Power may go at any write or erase, of the application or of MCUboot. True once the new release is kept. */
static bool rough_step(void)
{
	if (running() == 1) {
		run_for(26 * HOUR);
	} else {
		run_for(10 * MIN); /* it hashes the running image first */
		load();
		bring();
	}
	cut = -1;
	return running() == 1 && !meshfw_in_trial(m);
}

static unsigned rough(void)
{
	volatile unsigned cuts = 0;
	volatile bool done = false;

	flash_blank();
	memcpy(flash, img[0], len[0]);
	prefs.format = 1;
	start(0);
	for (volatile unsigned step = 0; step < 60 && !done; step++) {
		if (setjmp(dark)) {
			cuts++;
			now += rnd(10) * MIN;
			start(rnd(3));
			continue;
		}
		cut = step < 12 ? (long)rnd((const uint32_t[]){10, 200, 1400}[rnd(3)]) : -1;
		done = rough_step();
	}
	check(done, "the new release does not get in after power cuts", 0);
	return cuts;
}

/* The tag that an image carries */
static void read_tag(int k)
{
	const uint8_t *t = memmem(img[k], len[k], MESHFW_TAG_MAGIC, sizeof(MESHFW_TAG_MAGIC));
	struct meshfw_image_tag tag;

	if (!t) {
		fprintf(stderr, "no tag in image %d\n", k);
		exit(2);
	}
	memcpy(&tag, t, sizeof(tag));
	ver[k] = tag.version;
	settings[k] = (uint8_t)tag.settings;
	snprintf(product, sizeof(product), "%s", tag.product);
}

int main(int c, char **v)
{
	if (c != 4 && c != 5) {
		fprintf(stderr, "usage: see the head of node.c\n");
		return 2;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	flash_blank();
	img[0] = slurp(v[1], &len[0]);
	img[1] = slurp(v[2], &len[1]);
	package = slurp(v[3], &package_len);
	read_tag(0);
	read_tag(1);
	put_bootloader(true);
	memcpy(flash, img[0], len[0]);

	const bool readable = settings[1] <= settings[0];	/* by the old release, after the new one */

	prefs.format = settings[0];
	prefs.value = 10;
	start(0);
	say("fw", true);
	run_for(10 * MIN);
	load();
	say("fw", true);
	bring();
	check(running() == 1 && meshfw_in_trial(m), "the new release is not on trial", 0);
	prefs.value = 20;
	say("fw back", true);
	run_for(10 * MIN);
	say("fw", true);
	check(running() == 0, "the old release did not come back", 0);
	check(prefs.value == (readable ? 20 : 10), "wrong settings after the way back", 0);
	prefs.value = 11;
	start(0);
	check(running() == 0 && prefs.value == 11, "a restart takes the settings back again", 0);
	bring();
	check(running() == 1 && meshfw_in_trial(m), "no second trial", 0);
#ifdef HAS_CHIP
	/* The external flash dies in the trial, with the old image in it: no way back, so the new one stays. */
	chip_dead = true;
	say("fw back", true);
	run_for(3 * HOUR);
	check(running() == 1 && meshfw_in_trial(m), "it goes back to an image that it cannot read", 0);
	for (int i = 0; i < 5; i++) {
		start(0);
		check(running() == 1, "the loader goes back to an image that it cannot read", 0);
	}
	say("fw", true);
	chip_dead = false;
	start(0);
	run_for(2 * HOUR);
	check(running() == 0, "it does not go back once the chip is there again", 0);
	bring();
	check(running() == 1 && meshfw_in_trial(m), "no third trial", 0);
#endif
	run_for(26 * HOUR);
	say("fw", true);
	check(running() == 1 && !meshfw_in_trial(m), "it is not kept after a day", 0);
	start(0);
	check(running() == 1 && !meshfw_in_trial(m), "or not after a restart", 0);
	prefs.value = 21;
	run_for(10 * MIN);
	say("fw back", true);
	run_for(10 * MIN);
	check(running() == (readable ? 0 : 1), "the way back does not mind the settings", 0);
	say("fw back force", !readable);
	run_for(10 * MIN);
	say("fw", true);
	if (!readable) {
		check(running() == 0, "no way back afterwards", 0);
		check(prefs.value == 11, "not the settings from before the update", 0);
	}

#ifdef HAS_CHIP
	/* The external flash is gone: the image that runs goes on running, and says why it takes nothing. */
	chip_dead = true;
	start(0);
	check(strstr(say("fw", true), "the external flash does not answer") != NULL, "it does not say that the chip is dead", 0);
	check(strstr(say("fw update 1.99.0 00112233445566778899aabbccddeeff", true), "refused") != NULL, "it takes an order without the chip", 0);
	chip_dead = false;
	start(0);
	check(strstr(say("fw", true), "running") != NULL, "it does not come back with the chip", 0);
#endif

	unsigned runs = c == 5 ? (unsigned)atoi(v[4]) : 0, cuts = 0;

	quiet = !getenv("SHOW");
	for (unsigned i = 0; i < runs && !failed; i++) {
		cuts += rough();
	}
	if (runs) {
		printf("%u more updates with %u power cuts\n", runs, cuts);
	}
	printf("%s\n", failed ? "FAILED" : "PASS");
	return failed != 0;
}
