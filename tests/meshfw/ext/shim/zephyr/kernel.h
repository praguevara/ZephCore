#pragma once
#include <zephyr/sys/util.h>
/* One thread: a lock only notices when it is not given back. */
struct k_mutex { int taken; };
struct k_work { int x; };
void lock_check(int taken);
#define K_FOREVER 0
#define K_SECONDS(s) ((s) * 1000)
#define K_MUTEX_DEFINE(name) struct k_mutex name
#define K_WORK_DELAYABLE_DEFINE(name, fn) void (*name)(struct k_work *) = fn
extern void (*sleep_work)(struct k_work *);
static inline void k_mutex_lock(struct k_mutex *m, int t) { (void)t; lock_check(m->taken++); }
static inline void k_mutex_unlock(struct k_mutex *m) { lock_check(--m->taken); }
static inline void k_work_reschedule(void (**w)(struct k_work *), int t) { (void)t; sleep_work = *w; }
