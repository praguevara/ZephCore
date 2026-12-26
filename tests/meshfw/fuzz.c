/* SPDX-License-Identifier: MIT
 * Random and damaged frames, commands, reboots and torn writes against live nodes: a target, a holder and a node in a trial.
 *   fuzz <images> <seconds> [seed] */
#include "world.h"
#include <time.h>

static struct world w;
static struct pkg A, B, F;
static uint8_t pool[64][200];
static uint32_t pooln[64], npool;
static unsigned long frames, cmds, boots;

static void keep(const uint8_t *f, uint32_t n)
{
	uint32_t k = npool++ % 64;

	memcpy(pool[k], f, n);
	pooln[k] = n;
}
static void sniff(struct world *x, int src, const uint8_t *f, uint32_t n)
{
	(void)x;
	(void)src;
	keep(f, n);
}

static void one(int to)
{
	uint8_t f[260];
	uint32_t n = R(0, 200);

	for (uint32_t i = 0; i < sizeof(f); i++) {
		f[i] = (uint8_t)R(0, 256);
	}
	if (R(0, 8) && npool) {
		uint32_t k = R(0, npool < 64 ? npool : 64);

		n = pooln[k];
		memcpy(f, pool[k], n);
		switch (R(0, 5)) {
		case 0: break;
		case 1: f[R(0, n)] ^= (uint8_t)(1 << R(0, 8)); break;
		case 2: f[R(0, n < 24 ? n : 24)] = (uint8_t)R(0, 256); break;
		case 3: n = R(0, 200); break;
		default: f[R(0, n)] = (uint8_t)R(0, 256); f[R(0, n)] = 0xff; break;
		}
	} else if (R(0, 2)) {
		f[0] = (uint8_t)R(0xD1, 0xD6);
		f[2] &= 7;
	}
	deliver(&w, to, f, n);
	frames++;
}

static void command(int to)
{
	static const char *const c[] = {"fw", "fw get 1.19.1", "fw get 1.19.0", "fw get 1.19.1 via 11,22", "fw update 1.19.1", "fw drop", "fw pause 1", "fw pause 0",
		"fw log", "fw id", "fw back", "fw install 1.19.1", "fw install 1.19.0 force", "fw keep 1.19.1", "set fw.share on", "set fw.share off",
		"set fw.duty 5", "set fw.duty 0.1", "get fw.duty", "fw load 0 4a", "fw load 1 a2000100"};
	char x[64];

	cmds++;
	if (R(0, 3)) {
		cli(&w, to, R(0, 2), "%s", c[R(0, sizeof(c) / sizeof(c[0]))]);
		return;
	}
	strcpy(x, c[R(0, sizeof(c) / sizeof(c[0]))]);
	x[R(0, (uint32_t)strlen(x))] = (char)R(32, 127);
	plain_cli = R(0, 2);
	cli(&w, to, R(0, 2), "%s", x);
	plain_cli = false;
}

int main(int c, char **v)
{
	time_t end = time(NULL) + (c > 2 ? atoi(v[2]) : 20);
	uint64_t s = c > 3 ? (uint64_t)atoll(v[3]) : 1;
	unsigned long runs = 0;

	world_images(v[1]);
	make_pkg(&A, V1183, V1190, "a.mdz", VER(1, 19, 0), 0, 0, product);
	make_pkg(&B, V1190, V1191, "b.mdz", VER(1, 19, 1), 0, 0, product);
	make_pkg(&F, V1190, V1191, "b.mdz", VER(1, 19, 1), 0, ZOTA_F_SECURITY, product);
	order_means(&B);
	for (; time(NULL) < end; s++, runs++) {
		const int im[] = {V1190, V1191, V1190};
		uint8_t f[200] = {0xD2, 1, 0, 1, 2, 3, 4};
		uint32_t n;

		seed(s);
		world_init(&w, 3, im);
		w.sniff = sniff;
		w.preempt = 0.2;
		w.bg = 0.02;
		for (int i = 0; i < 3; i++) {
			w.nd[i].kept_by_hand = true;
			w.nd[i].duty = 5;
			w.nd[i].forced = true;
		}
		npool = 0;
		world_run(&w, w.now + 10 * SEC);
		memcpy(f + 7, B.m, B.mlen);
		keep(f, 7 + B.mlen);
		memcpy(f + 7, A.m, A.mlen);
		keep(f, 7 + A.mlen);
		memcpy(f + 7, F.m, F.mlen);
		keep(f, 7 + F.mlen);
		for (uint32_t i = 0; i < 6; i++) {
			place_piece(&B, i, f, &n, 0);
			keep(f, n);
		}
		load_usb(&w, 1, &B);
		cli(&w, 0, true, "fw get 1.19.1");
		for (int k = 0; k < 4000 && !fail_msg[0]; k++) {
			int to = (int)R(0, 3);

			one(to);
			if (!R(0, 30)) {
				command(to);
			}
			if (!R(0, 40)) {
				place_piece(&B, R(0, B.n), f, &n, (uint8_t)k);
				keep(f, n);
				deliver(&w, to, f, n);
			}
			if (!R(0, 400)) {
				w.nd[to].cut_cat = (enum cat)R(0, C_NONE);
				w.nd[to].cut_n = R(0, 500);
			}
			if (!R(0, 500)) {
				power_off(&w, &w.nd[to], 1000);
				boots++;
			}
			world_run(&w, w.now + (R(0, 100) ? R(0, 3000) : R(0, 3 * 3600000)));
		}
		for (int i = 0; i < 3; i++) {
			w.nd[i].cut_cat = C_NONE;
		}
		world_run(&w, w.now + 3 * HOUR);
		world_check(&w);
		if (fail_msg[0]) {
			printf("FAIL seed %lu: %s\n", (unsigned long)s, fail_msg);
			return 1;
		}
	}
	printf("PASS fuzz: %lu worlds, %lu frames, %lu commands, %lu power cuts by hand\n", runs, frames, cmds, boots);
	return 0;
}
