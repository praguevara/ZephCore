/* SPDX-License-Identifier: MIT
 * The simulated world behind a pipe, for test_pc.py: real node code, the PC program in place of the simulated companion.
 *   bench <images> <nodes> <stock repeaters between them and the companion> <loss>
 * Commands, one per line; each answer ends with a line ".":
 *   run <ms>            "rx <hex>" for every frame that the companion hears
 *   send <route hex> <frame hex>     route: path_len byte and hashes
 *   cli <node> <command>             the reply
 *   package             the package 1.19.0 to 1.19.1, signed with a test key
 *   image <node>        version it runs, and whether it is on trial */
#include "world.h"

static struct world w;

static void heard(const uint8_t *f, uint32_t n)
{
	printf("rx ");
	for (uint32_t i = 0; i < n; i++) {
		printf("%02x", f[i]);
	}
	printf("\n");
}

static uint32_t unhex(const char *s, uint8_t *b, uint32_t max)
{
	uint32_t n = 0;

	while (n < max && sscanf(s + 2 * n, "%2hhx", &b[n]) == 1) {
		n++;
	}
	return n;
}

int main(int c, char **v)
{
	static struct pkg p;
	static char line[2000];
	char a[64], b[800];
	unsigned long long ms;
	int k;

	if (c != 5) {
		return 2;
	}
	int nodes = atoi(v[2]), relays = atoi(v[3]), at[MAXN] = {V1190, V1190, V1190, V1190, V1190, V1190};

	seed(1);
	world_no_keys = true;
	world_images(v[1]);
	make_pkg(&p, V1190, V1191, "../../data/1.19.0-1.19.1.mdz", VER(1, 19, 1), 0, 0, product);
	world_init(&w, nodes, at);
	w.loss = atof(v[4]);
	add_companion(&w, &p, 5);
	w.co.heard = heard;
	w.bg = 0.05;		/* without any other traffic a node never sees that it relays */
	int last = -1;

	for (int n = 0; n < nodes && !relays; n++) {
		link_set(&w, n, w.co.st, 0);
	}
	for (int i = 0; i < relays; i++) {	/* a chain: nodes - 0xa0 - 0xa1 ... - companion */
		int s = add_station(&w, true);

		w.st[s].hash[0] = (uint8_t)(0xa0 + i);
		w.st[s].hash[1] = 0x11;
		link_set(&w, s, w.co.st, i == relays - 1 ? 0 : 1);
		for (int n = 0; n < nodes; n++) {
			link_set(&w, s, n, i ? 1 : 0);
		}
		if (last >= 0) {
			link_set(&w, s, last, 0);
		}
		for (int o = w.co.st + 1; o < last; o++) {
			link_set(&w, s, o, 1);
		}
		last = s;
	}
	while (fgets(line, sizeof(line), stdin)) {
		line[strcspn(line, "\n")] = 0;
		if (sscanf(line, "run %llu", &ms) == 1) {
			world_run(&w, w.now + ms);
		} else if (sscanf(line, "send %63s %799s", a, b) == 2) {
			uint8_t f[200], r[9];
			struct route to = {0};
			uint32_t n = unhex(b, f, sizeof(f));

			unhex(a, r, sizeof(r));
			to.count = r[0] & 63;
			to.hs = (r[0] >> 6) + 1;
			memcpy(to.h, r + 1, to.count * to.hs);
			companion_send(&w, f, n, &to);
		} else if (sscanf(line, "cli %d %799[^\n]", &k, b) == 2) {
			printf("%s\n", cli(&w, k, false, "%s", b));
		} else if (!strcmp(line, "package")) {
			for (uint32_t i = 0; i < p.len; i++) {
				printf("%02x", p.f[i]);
			}
			printf("\n");
		} else if (sscanf(line, "image %d", &k) == 1) {
			printf("%d %d\n", w.nd[k].img, w.nd[k].m ? meshfw_in_trial(w.nd[k].m) : -1);
		}
		printf(".\n");
		fflush(stdout);
	}
	world_check(&w);
	return failures != 0;
}
