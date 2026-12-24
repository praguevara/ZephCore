/* SPDX-License-Identifier: MIT
 * One node from end to end, with real builds: the whole core, meshfw_mcuboot.c and MCUboot on the simulated flash. The package
 * comes in through `fw load`, as over USB. First the whole story, then `runs` updates with power cuts at any write or erase.
 *   node <old zephyr.signed.bin> <new zephyr.signed.bin> <package>.load.txt <x.y.z old> <x.y.z new> <key 1, 64 hex digits> [runs] */
#include "flash.h"
#include "meshfw_flash.h"

#include <meshfw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MIN 60000ull
#define HOUR (60 * MIN)

static uint8_t *img[2], key[1][32];
static uint32_t len[2], ver[2];
static char product[64];
static uint64_t mem[MESHFW_SIZE / 8], scratch[MESHFW_SCRATCH / 8];
static struct meshfw *const m = (struct meshfw *)mem;
static uint64_t now, up, reset_at, tick_at, wake_at;
static bool work, quiet;

static int p_send(void *c, const uint8_t *f, uint32_t n, const struct meshfw_path *p) { (void)c, (void)f, (void)n, (void)p; return 0; }
static uint32_t p_airtime(void *c, uint32_t n) { (void)c; return 150 + n * 6; }
static bool p_true(void *c) { (void)c; return true; }
static uint32_t p_rand(void *c) { (void)c; return rnd(0xffffffff); }
static uint32_t p_mv(void *c) { (void)c; return 4000; }
static int p_save(void *c) { (void)c; return 0; }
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

static void start(unsigned cuts)
{
	static const struct meshfw_port port = {
		.read = meshfw_flash_read, .write = meshfw_flash_write, .erase = meshfw_flash_erase, .size = meshfw_flash_size,
		.running_len = meshfw_flash_running_len, .send = p_send, .airtime = p_airtime, .idle = p_true, .rand32 = p_rand,
		.battery_mv = p_mv, .boot_state = meshfw_flash_boot_state, .preflight = meshfw_flash_preflight, .arm = meshfw_flash_arm,
		.confirm = meshfw_flash_confirm, .go_back = meshfw_flash_go_back, .reset = p_reset, .save_critical = p_save,
		.identity_ok = p_true, .probe = p_probe, .wake_worker = p_wake,
	};

	run_mcuboot(0, cuts);
	meshfw_flash_init();
	up = now;
	reset_at = tick_at = 0;
	work = false;
	check(running() >= 0, "a mixed image runs", 0);
	check(!meshfw_init(m, &port, product, ver[running() == 1], (const uint8_t (*)[32])key, 1, 0), "init", 0);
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
	}
}

static const char *say(const char *line, bool show)
{
	static char r[MESHFW_REPLY];

	check(meshfw_cli(m, line, true, r, now - up), "not a fw command", 0);
	if (show && !quiet) {
		printf("%3u h  > %-18s %s\n", (unsigned)(now / HOUR), line, r);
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

static uint32_t version(const char *s)
{
	unsigned a = 0, b = 0, c = 0, r = 0;

	sscanf(s, "%u.%u.%u-%u", &a, &b, &c, &r);
	return a << 24 | b << 16 | c << 8 | r;
}

static void load(const char *file)
{
	char line[400];
	FILE *h = fopen(file, "r");

	while (h && fgets(line, sizeof(line), h)) {
		line[strcspn(line, "\r\n")] = 0;
		say(line, false);
		run_for(3000);
	}
	fclose(h);
}

/* fetch (here: it is there), build, install */
static void bring(const char *version)
{
	char line[40];

	snprintf(line, sizeof(line), "fw get %s", version);
	say(line, true);
	run_for(10 * MIN);
	say("fw", true);
	snprintf(line, sizeof(line), "fw install %s force", version);
	say(line, true);
	run_for(30 * MIN);
	say("fw", true);
}

/* Power may go at any write or erase, of the application or of MCUboot. True once the new release is kept. */
static bool rough_step(const char *file, const char *version)
{
	if (running() == 1) {
		run_for(26 * HOUR);
	} else {
		run_for(10 * MIN); /* it hashes the running image first */
		load(file);
		bring(version);
	}
	cut = -1;
	return running() == 1 && !meshfw_in_trial(m);
}

static unsigned rough(const char *file, const char *version)
{
	volatile unsigned cuts = 0;
	volatile bool done = false;

	memset(flash, 0xff, 2 * SLOT_BYTES);
	memcpy(flash, img[0], len[0]);
	start(0);
	for (volatile unsigned step = 0; step < 60 && !done; step++) {
		if (setjmp(dark)) {
			cuts++;
			now += rnd(10) * MIN;
			start(rnd(3));
			continue;
		}
		cut = step < 12 ? (long)rnd((const uint32_t[]){10, 200, 1400}[rnd(3)]) : -1;
		done = rough_step(file, version);
	}
	check(done, "the new release does not get in after power cuts", 0);
	return cuts;
}

int main(int c, char **v)
{
	static const char tag[] = "meshfw-image-v1";

	if (c != 7 && c != 8) {
		fprintf(stderr, "usage: see the head of node.c\n");
		return 2;
	}
	img[0] = slurp(v[1], &len[0]);
	img[1] = slurp(v[2], &len[1]);
	ver[0] = version(v[4]);
	ver[1] = version(v[5]);
	for (int i = 0; i < 32; i++) {
		sscanf(v[6] + 2 * i, "%2hhx", &key[0][i]);
	}
	uint8_t *t = memmem(img[0], len[0], tag, sizeof(tag));

	check(t != NULL, "no tag in the old build", 0);
	snprintf(product, sizeof(product), "%s", t ? (char *)t + 28 : "");
	memset(flash, 0xff, sizeof(flash));
	put_bootloader(true);
	memcpy(flash, img[0], len[0]);

	start(0);
	say("fw", true);
	run_for(10 * MIN);
	load(v[3]);
	say("fw", true);
	bring(v[5]);
	check(running() == 1 && meshfw_in_trial(m), "the new release is not on trial", 0);
	say("fw back", true);
	run_for(10 * MIN);
	say("fw", true);
	check(running() == 0, "the old release did not come back", 0);
	bring(v[5]);
	check(running() == 1 && meshfw_in_trial(m), "no second trial", 0);
	run_for(26 * HOUR);
	say("fw", true);
	check(running() == 1 && !meshfw_in_trial(m), "it is not kept after a day", 0);
	start(0);
	check(running() == 1 && !meshfw_in_trial(m), "or not after a restart", 0);
	run_for(10 * MIN);
	say("fw back", true);
	run_for(10 * MIN);
	say("fw", true);
	check(running() == 0, "no way back afterwards", 0);

	unsigned runs = c == 8 ? (unsigned)atoi(v[7]) : 0, cuts = 0;

	quiet = !getenv("SHOW");
	for (unsigned i = 0; i < runs && !failed; i++) {
		cuts += rough(v[3], v[5]);
	}
	if (runs) {
		printf("%u more updates with %u power cuts\n", runs, cuts);
	}
	printf("%s\n", failed ? "FAILED" : "PASS");
	return failed != 0;
}
