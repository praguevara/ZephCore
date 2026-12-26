/* The main thread and the worker thread as real threads. Only the library is instrumented, not this harness. */
#include "world.h"
#include <pthread.h>
#include <unistd.h>
static struct world w; static struct pkg B; static int stop;
static void *worker(void *x)
{
	struct node *n = x;
	while (!__atomic_load_n(&stop, __ATOMIC_RELAXED)) {
		if (n->m) { n->cost = 0; meshfw_work(n->m, n->scratch); }
		usleep(20);
	}
	return NULL;
}
int main(int c, char **v)
{
	const int im[] = {V1190}; pthread_t t; unsigned loads = 0, ready = 0, drops = 0, pauses = 0;
	world_images(v[1]); seed(c > 2 ? (uint64_t)atoll(v[2]) : 1);
	make_pkg(&B, V1190, V1191, "b.mdz", VER(1, 19, 1), 0, 0, product);
	world_init(&w, 1, im);
	world_run(&w, w.now + 5000);
	struct node *n = &w.nd[0];
	pthread_create(&t, NULL, worker, n);
	for (int round = 0; round < 12 && !fail_msg[0]; round++) {
		uint32_t at = 0; int idle = 0;
		for (int k = 0; k < 30000 && idle < 4000; k++) {
			char hex[129] = ""; const char *r, *q;
			w.now += 5;
			meshfw_tick(n->m, w.now - n->boot_t);
			if (at < B.len && !(k & 1)) {
				uint32_t l = B.len - at < 64 ? B.len - at : 64;
				for (uint32_t j = 0; j < l; j++) sprintf(hex + 2 * j, "%02x", B.f[at + j]);
				r = cli(&w, 0, true, "fw load %u %s", at, hex);
				if (strstr(r, ": loaded, ")) { at = B.len; loads++; r = cli(&w, 0, true, "fw get 1.19.1"); if (round < 2) printf("  get: %s\n", r); }
				else if ((q = strstr(r, ": at "))) { uint32_t nx = (uint32_t)atoi(q + 5); if (nx == at) usleep(50); at = nx; }
				else { usleep(100); at = 0; }
			} else {
				if (!(k % 64)) { r = cli(&w, 0, true, "fw"); if (at >= B.len && round == 0 && !(k % 1024)) printf("  %s\n", r); if (is(r, "ready")) { ready++; break; } }
				if (at >= B.len) { idle++; usleep(100); }
				if (at >= B.len && round % 3 == 1 && idle == 40) { cli(&w, 0, true, "fw pause 1"); cli(&w, 0, true, "fw pause 0"); pauses++; }
			}
		}
		if (round % 3 != 2) { cli(&w, 0, true, "fw drop"); drops++; }
	}
	__atomic_store_n(&stop, 1, __ATOMIC_RELAXED); pthread_join(t, NULL);
	printf("loads %u ready %u drops %u pauses %u fail '%s'\n", loads, ready, drops, pauses, fail_msg);
	return 0;
}
