/* SPDX-License-Identifier: MIT
 * End-to-end simulation: owners, holders, listeners, stock repeaters, a companion with a PC tool, power cuts, bad releases.
 *   sim <images> <scenario|all> <seeds> [first seed]     V=1 shows every command */
#include "world.h"

static struct world w;
static struct pkg A, B, F, BIG;

struct result { bool full, done, reverted; double t_full, t_done, air_t, air_h, air_r, air_rmax; unsigned listeners, cuts, both; };
struct sum { unsigned runs, viol, full, new_, old, reverted, listeners, cuts, both; double t_full, t_done, air_t, air_h, air_r, air_rmax, t_max, ratio; };

enum { LOAD_NODE, COMPANION };
struct scen {
	const char *name;
	int nodes, holder, from;	/* node 0 is the target; node 1 the holder for LOAD_NODE; the rest want the same package, but do not install */
	double loss;
	int relays;
	const char *flags;
};

static const struct scen S[] = {
	{"pair", 2, LOAD_NODE, V1190, 0, 0, ""},
	{"pair small patch", 2, LOAD_NODE, V1183, 0, 0, ""},
	{"three at once", 4, LOAD_NODE, V1190, 0.02, 0, "listen"},
	{"loss 10 %", 2, LOAD_NODE, V1190, 0.10, 0, ""},
	{"loss 30 %", 2, LOAD_NODE, V1190, 0.30, 0, ""},
	{"loss 50 %", 2, LOAD_NODE, V1190, 0.50, 0, ""},
	{"three, loss 30 %", 4, LOAD_NODE, V1190, 0.30, 0, "listen"},
	{"power cuts", 2, LOAD_NODE, V1190, 0.05, 0, "cuts"},
	{"power cuts, three", 4, LOAD_NODE, V1183, 0.10, 0, "cuts listen"},
	{"brownouts", 2, LOAD_NODE, V1190, 0.05, 0, "brown"},
	{"bad chunks injected", 2, LOAD_NODE, V1190, 0.05, 0, "poison"},
	{"boots, does not relay", 2, LOAD_NODE, V1190, 0.05, 0, "norelay"},
	{"deaf", 2, LOAD_NODE, V1190, 0.05, 0, "deaf"},
	{"crashes", 2, LOAD_NODE, V1190, 0.05, 0, "crash"},
	{"crashes, power cuts", 2, LOAD_NODE, V1190, 0.05, 0, "crash cuts"},
	{"hangs, watchdog", 2, LOAD_NODE, V1190, 0.05, 0, "hang"},
	{"hangs, no watchdog", 2, LOAD_NODE, V1190, 0.05, 0, "hang ladder"},
	{"loses the identity", 2, LOAD_NODE, V1190, 0.05, 0, "idloss"},
	{"fw back in the trial", 2, LOAD_NODE, V1190, 0.05, 0, "back1"},
	{"fw back in trial, cuts", 2, LOAD_NODE, V1190, 0.05, 0, "back1 cuts"},
	{"fw back when kept", 2, LOAD_NODE, V1190, 0.05, 0, "back2"},
	{"fw back when kept, cuts", 2, LOAD_NODE, V1190, 0.05, 0, "back2 cuts"},
	{"two install at once", 3, LOAD_NODE, V1190, 0.0, 0, "together"},
	{"same, loss 30 %", 3, LOAD_NODE, V1190, 0.3, 0, "together"},
	{"target has other build", 2, LOAD_NODE, V1183, 0.05, 0, "otherbuild"},
	{"not the one ordered", 1, COMPANION, V1190, 0.05, 0, "foreign"},
	{"holder vanishes", 3, COMPANION, V1190, 0.05, 0, "vanish"},
	{"2nd release in trial", 2, LOAD_NODE, V1183, 0.05, 0, "second"},
	{"too big for a route", 1, COMPANION, V1183, 0.05, 2, "big"},
	{"companion, no relay", 1, COMPANION, V1190, 0.05, 0, ""},
	{"2.8 KB, 1 relay", 1, COMPANION, V1183, 0.05, 1, ""},
	{"2.8 KB, 2 relays", 1, COMPANION, V1183, 0.05, 2, ""},
	{"2.8 KB, 3 relays", 1, COMPANION, V1183, 0.05, 3, ""},
	{"2.8 KB, 4 relays", 1, COMPANION, V1183, 0.05, 4, ""},
	{"7.8 KB, 1 relay", 1, COMPANION, V1190, 0.05, 1, ""},
	{"7.8 KB, 2 relays", 1, COMPANION, V1190, 0.05, 2, ""},
	{"7.8 KB, 3 relays", 1, COMPANION, V1190, 0.05, 3, ""},
	{"7.8 KB, 4 relays", 1, COMPANION, V1190, 0.05, 4, ""},
	{"7.8 KB, 4 relays, 15 %", 1, COMPANION, V1190, 0.15, 4, ""},
	{"3 relays, cuts, vanish", 1, COMPANION, V1190, 0.05, 3, "cuts vanish"},
	{"one-way link", 1, COMPANION, V1190, 0.05, 2, "oneway"},
	{"listener by the route", 2, COMPANION, V1190, 0.05, 3, "byroute"},
};

#define ON(f) (strstr(s->flags, f) != NULL)

static double ideal(const struct pkg *p, int hops)	/* one QUERY, OFFER, WANT and every piece once; ms at one sender */
{
	uint8_t f[200];
	uint32_t n, path = (uint32_t)hops;
	double t = airtime(20 + 2 * path) + airtime(7 + p->mlen + path) + airtime(16 + (p->n + 7) / 8 + 2 * path);

	for (uint32_t i = 0; i < p->n; i++) {
		place_piece(p, i, f, &n, 0);
		t += airtime(n + path);
	}
	return t;
}

static void arm_cut(struct node *n, bool late)
{
	static const uint32_t most[] = {3000, 500, 66000, 60, 132000, 66000};
	enum cat c = (enum cat)R(late ? C_JOB : 0, C_NONE);
	double x = U();

	n->cut_cat = c;
	n->cut_n = (long)(U() < 0.5 ? x * most[c] : x * x * x * x * most[c]);
}

static struct result run(const struct scen *s, uint64_t sd)
{
	struct result r = {0};
	const struct pkg *p = ON("big") ? &BIG : ON("foreign") ? &F : s->from == V1183 && !ON("otherbuild") ? &A : &B;
	int to = p == &A || p == &BIG ? V1190 : V1191, im[MAXN], tries = 0, cuts = 0, gets = 0, backs = 0, ladder = 0;
	uint64_t installed = 0, t0, next_poison = 0, brown = 0, vanished = 0, next_try = 0;
	double air0[MAXS] = {0};
	char via[64] = "", ver[20];
	const char *q;
	bool lookout = true, asked2 = false;

	seed(sd * 977 + (uint64_t)(s - S) * 131071 + 3);
	for (int i = 0; i < MAXN; i++) {
		im[i] = s->from;
	}
	if (s->holder == LOAD_NODE) {
		im[1] = R(0, 2) ? s->from : to;
	}
	world_init(&w, s->nodes, im);
	w.loss = s->loss;
	w.bg = s->relays ? 0 : 0.05;
	w.preempt = 0.3;
	snprintf(ver, sizeof(ver), "1.19.%d", to == V1190 ? 0 : 1);
	for (int i = 0; i < s->relays; i++) {
		int k = add_station(&w, true);

		link_set(&w, i ? k - 1 : 0, k, 0);
		w.st[k].other = 0.05;			/* a packet of others every 20 s, about 3 % of the time */
		sprintf(via + strlen(via), "%s%02x", i ? "," : " via ", w.st[k].hash[0]);
	}
	if (s->holder == COMPANION) {
		add_companion(&w, p, 1);
		link_set(&w, s->relays ? w.co.st - 1 : 0, w.co.st, 0);
	}
	if (ON("vanish") && s->nodes > 1) {		/* all in one place */
		for (int i = 1; i < s->nodes; i++) {
			link_set(&w, i, w.co.st, 0);
		}
	}
	if (ON("oneway")) {
		w.link[s->nodes][0] = 1;		/* the first relay hears the target, not the other way round */
	}
	if (ON("byroute")) {
		link_set(&w, 0, 1, 1);
		link_set(&w, 1, s->nodes + 1, 0);	/* node 1 lives next to the second relay */
	}
	w.nd[0].beh[to] = ON("norelay") ? NORELAY : ON("deaf") ? DEAF : ON("crash") ? CRASH : ON("hang") ? HANG : ON("idloss") ? IDLOSS : GOOD;
	w.nd[0].wdt = !ON("ladder");
	world_run(&w, w.now + 20 * SEC);
	if (s->holder == LOAD_NODE && !load_usb(&w, 1, p)) {
		bad(&w, "load failed");
	}
	world_run(&w, w.now + HOUR);
	for (int i = 0; i < w.ns; i++) {
		air0[i] = (double)w.st[i].air_fw;
	}
	for (int i = s->holder == LOAD_NODE ? 2 : 1; (ON("listen") || ON("byroute")) && i < s->nodes; i++) {
		cli(&w, i, true, "fw get %s%s", ver, ON("byroute") ? "" : via);
	}
	t0 = w.now;
	cuts = ON("cuts") ? (int)R(1, 5) : 0;
	if (cuts) {
		arm_cut(&w.nd[0], false);
		if (s->nodes > 2 || !R(0, 3)) {
			arm_cut(&w.nd[R(1, (uint32_t)s->nodes < 2 ? 2 : (uint32_t)s->nodes) % s->nodes], false);
		}
	}
	while (w.now < t0 + 240 * HOUR && !(r.done && w.now > installed + 5 * HOUR)) {
		struct node *n = &w.nd[0];

		if (ON("brown") && installed && w.now < installed + 12 * HOUR) {
			if (w.now >= brown && n->on) {
				power_off(&w, n, R(1000, 60000));
				brown = w.now + (U() < 0.7 ? R(5000, 120000) : R(120000, 7200000));
			}
			world_run(&w, w.now + 5 * SEC);
		} else {
			world_run(&w, w.now + (r.full ? 5 * MIN : 2 * MIN));
		}
		if (cuts && n->cut_cat == C_NONE && (int)n->cuts < cuts) {
			arm_cut(n, r.full);
		}
		if (ON("poison") && w.now > next_poison) {
			uint8_t f[200];
			uint32_t k;

			place_piece(p, R(0, p->n), f, &k, (uint8_t)R(0, 256));
			f[8 + R(0, k - 8)] ^= (uint8_t)R(1, 256);
			inject(&w, f, k);
			next_poison = w.now + R(60000, 600000);
		}
		if (ON("vanish") && !vanished && *(q = cli(&w, 0, true, "fw")) && is(q, "getting") && strstr(q, "/") && atoi(strchr(q, ' ') + 9) > (int)R(5, 30)) {
			vanished = w.now;
			w.co.gone = true;
			memset(w.co.ask, 0, sizeof(w.co.ask));
			w.co.offer_at = w.co.piece_at = 0;
		}
		if (vanished && w.co.gone && w.now > vanished + 6 * HOUR) {	/* another PC tool with the same file */
			w.co.gone = false;
			w.co.id = R(1, 1u << 31);
		}
		if (ON("ladder") && installed && n->on && !n->m && n->beh[n->img] == HANG && w.now > installed + 48 * HOUR + (uint64_t)ladder * MIN * 10) {
			if (!ladder && n->boots > 2) {
				/* dead until somebody comes: that is what the watchdog is for */
				r.both = 1;
			}
			ladder++;
			power_off(&w, n, 5000);
			continue;
		}
		q = cli(&w, 0, true, "fw");
		if (!*q) {
			continue;
		}
		if (!r.full && (is(q, "building") || is(q, "ready"))) {
			r.full = true;
			r.t_full = (double)(w.now - t0) / 3.6e6;
			for (int i = 0; i < w.ns; i++) {
				double a = ((double)w.st[i].air_fw - air0[i]) / 1000;

				if (i == 0) {
					r.air_t = a;
				} else if (w.st[i].relay) {
					r.air_r += a / s->relays;
					r.air_rmax = a > r.air_rmax ? a : r.air_rmax;
				} else {
					r.air_h += a;
				}
			}
		}
		if (is(q, "ready")) {
			if (w.now >= next_try && strstr(cli(&w, 0, true, "fw install %s", ver), "installing: ")) {
				tries++;
				next_try = w.now + HOUR;
				if (!installed) {
					installed = w.now;
				}
			}
		} else if (is(q, "trial")) {
			installed = installed ? installed : w.now;
			if (ON("back1") && !backs && !R(0, 4)) {
				backs += !!*cli(&w, 0, true, "fw back");
			}
			if (ON("second") && n->img == V1190 && !asked2) {
				uint8_t f[200] = {0xD2, 1, 0, 1, 1, 1, 1};
				uint32_t k;

				memcpy(f + 7, B.m, B.mlen);
				inject(&w, f, 7 + B.mlen);
				world_run(&w, w.now + 30 * SEC);
				place_piece(&B, R(0, B.n), f, &k, (uint8_t)R(0, 256));
				inject(&w, f, k);
				cli(&w, 0, true, "fw get 1.19.1");
				asked2 = w.now > installed + 20 * HOUR;
			}
		} else if (ON("back1") && backs) {
			lookout = false;
		} else if (!is(q, "getting") && !is(q, "asking") && !is(q, "building") && !is(q, "installing") && !is(q, "restarting") &&
			   !is(q, "going back") && !is(q, "paused") && lookout) {
			if (n->img == to) {
				if (!r.done) {
					r.done = true;
					r.t_done = (double)(w.now - t0) / 3.6e6;
					installed = w.now;
				}
				if (ON("back2") && !backs) {
					q = cli(&w, 0, true, "fw back");
					backs += strstr(q, "to 1.19.0") != NULL;
					lookout = !backs;
				}
			} else if (gets < 20 && !strstr(cli(&w, 0, true, "fw get %s%s", ver, via), "refused")) {
				gets++;
			}
		}
		if (ON("together") && s->nodes == 3) {
			q = cli(&w, 2, true, "fw");
			if (is(q, "idle") || is(q, "holding")) {
				if (w.nd[2].img != to) {
					cli(&w, 2, true, "fw get %s", ver);
				}
			} else if (is(q, "ready")) {
				cli(&w, 2, true, "fw install %s", ver);
			}
		}
	}
	if (ON("listen") || ON("byroute")) {
		for (int i = 1; i < s->nodes; i++) {
			if (s->holder == LOAD_NODE && i == 1) {
				continue;
			}
			q = cli(&w, i, true, "fw");
			r.listeners += is(q, "ready");
			if (w.nd[i].trials) {
				bad(&w, "a listener installed by itself");
			}
		}
	}
	if (ON("second") && w.nd[0].img == V1190 && r.done) {		/* now the next one */
		if (!load_usb(&w, 1, &B)) {
			bad(&w, "second load failed");
		}
		world_run(&w, w.now + MIN);
		for (int i = 0; i < 8 && w.nd[0].img != V1191; i++) {
			cli(&w, 0, true, "fw drop");
			world_run(&w, w.now + 10 * SEC);
			cli(&w, 0, true, "fw get 1.19.1");
			world_run(&w, w.now + 12 * HOUR);
			cli(&w, 0, true, "fw install 1.19.1");
			world_run(&w, w.now + 30 * MIN);
		}
		if (w.nd[0].img != V1191) {
			bad(&w, "the second release never came");
		}
	}
	w.nd[0].cut_cat = C_NONE;
	world_run(&w, w.now + 10 * HOUR);
	world_check(&w);
	{
		const struct node *n = &w.nd[0];
		enum beh b = n->beh[to];
		bool is_new = n->img == to || (ON("second") && n->img == V1191);

		r.reverted = n->reverts > 0;
		r.cuts = n->cuts;
		if (!r.both) {
			r.both = w.both_down > 0;
			if (r.both && verbose) {
				printf("BOTH\n");
			}
		}
		if (!n->on || (!n->m && !(ON("ladder")))) {
			bad(&w, "the target does not run at the end");
		}
		if (b != GOOD && is_new && !meshfw_in_trial(n->m)) {
			bad(&w, "a bad release stays");
		}
		if ((ON("back1") || ON("back2")) && backs && n->img != s->from) {
			bad(&w, "fw back did not bring the old release");
		}
		if ((ON("foreign") || ON("otherbuild") || ON("big") || ON("oneway")) && (is_new || n->trials || (!ON("oneway") && w.frames[3]))) {
			bad(&w, "something was sent or installed that should not");
		}
		if (b == GOOD && !cuts && !*s->flags && !r.done) {
			bad(&w, "a plain update did not finish: %s", cli(&w, 0, true, "fw"));
		}
		if (b == GOOD && !ON("back") && !ON("foreign") && !ON("otherbuild") && !ON("big") && !ON("oneway") && !is_new) {
			bad(&w, "a good release never arrived: %s", cli(&w, 0, true, "fw"));
		}
		if (w.co.host_max > 172) {
			bad(&w, "a host frame of %u bytes", w.co.host_max);
		}
		r.done = is_new;
	}
	return r;
}

int main(int c, char **v)
{
	unsigned seeds = c > 3 ? (unsigned)atoi(v[3]) : 10, first = c > 4 ? (unsigned)atoi(v[4]) : 1, total = 0, viol = 0;

	setvbuf(stdout, NULL, _IOLBF, 0);
	verbose = getenv("V") != NULL;
	world_images(v[1]);
	make_pkg(&A, V1183, V1190, "a.mdz", VER(1, 19, 0), 0, 0, product);
	make_pkg(&B, V1190, V1191, "b.mdz", VER(1, 19, 1), 0, 0, product);
	make_pkg(&F, V1190, V1191, "b.mdz", VER(1, 19, 1), 0, ZOTA_F_SECURITY, product);
	make_pkg(&BIG, V1183, V1190, "big.mdz", VER(1, 19, 0), 0, 0, product);
	printf("%-25s %5s %4s %5s %5s %5s %5s %6s %6s %6s %7s %7s %7s %7s %6s %5s %5s\n", "scenario", "runs", "viol", "got", "new", "old", "back",
	       "t_got", "t_max", "t_end", "target", "holder", "relay", "ideal", "ratio", "lstn", "cuts");
	for (unsigned i = 0; i < sizeof(S) / sizeof(S[0]); i++) {
		const struct scen *s = &S[i];
		const struct pkg *p = s->from == V1183 ? &A : &B;
		struct sum z = {0};
		double id = ideal(p, s->relays) / 1000;

		order_means(&B);
		order_means(strstr(s->flags, "big") ? &BIG : &A);
		if (strcmp(v[2], "all") && !strstr(s->name, v[2])) {
			continue;
		}
		for (unsigned k = first; k < first + seeds; k++) {
			struct result r;

			fail_msg[0] = 0;
			failures = 0;
			r = run(s, k);
			z.runs++;
			if (failures) {
				z.viol++;
				if (z.viol <= 3) {
					printf("  VIOLATION %s, seed %u: %s\n", s->name, k, fail_msg);
				}
			}
			z.full += r.full;
			z.new_ += r.done;
			z.old += !r.done;
			z.reverted += r.reverted;
			z.listeners += r.listeners;
			z.cuts += r.cuts;
			z.both += r.both;
			if (r.full) {
				z.t_full += r.t_full;
				z.t_max = r.t_full > z.t_max ? r.t_full : z.t_max;
				z.air_t += r.air_t;
				z.air_h += r.air_h;
				z.air_r += r.air_r;
				z.ratio += (r.air_t + r.air_h + r.air_r * s->relays) / (id * (s->relays + 1));
			}
			z.t_done += r.done ? r.t_done : 0;
		}
		double g = z.full ? z.full : 1, d = z.new_ ? z.new_ : 1;

		printf("%-25s %5u %4u %5u %5u %5u %5u %5.1fh %5.1fh %5.1fh %6.1fs %6.1fs %6.1fs %6.1fs %6.2f %5u %5u", s->name, z.runs, z.viol, z.full,
		       z.new_, z.old, z.reverted, z.t_full / g, z.t_max, z.t_done / d, z.air_t / g, z.air_h / g, z.air_r / g, id, z.ratio / g,
		       z.listeners, z.cuts);
		printf(z.both ? ON("ladder") ? "  (dead for two days: %u)\n" : "  (two in a trial at once: %u)\n" : "\n", z.both);
		total += z.runs;
		viol += z.viol;
	}
	printf("power cuts while writing: package %u, records %u, rebuild %u, job page %u, swap %u, second swap %u\n", cuts_in[C_STORE],
	       cuts_in[C_STATE], cuts_in[C_STAGE], cuts_in[C_JOB], cuts_in[C_SWAP], cuts_in[C_REVERT]);
	printf("%u runs, %u with a violated invariant\n", total, viol);
	return viol != 0;
}
