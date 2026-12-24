/*
 * SPDX-License-Identifier: MIT
 * ZephyrMeshfw - see ZephyrMeshfw.h.
 */

#include "ZephyrMeshfw.h"
#include "meshfw_flash.h"

#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/random/random.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>
#include <zephyr/logging/log.h>

#include <Stream.h>
#include <mesh/Utils.h>
#include <helpers/MeshfwTrialGuard.h>
#include <helpers/PrefsJson.h>
#include <soc.h>
#include <ZephyrRTCClock.h>
#include "../datastore/PrefsFile.h"
#include "../datastore/ZephyrFsUtil.h"
#include <src/server_main_common.h>

LOG_MODULE_REGISTER(zephcore_meshfw, CONFIG_ZEPHCORE_MAIN_LOG_LEVEL);

#define PREFS_PATH "/lfs/repeater/prefs.json"
#define KEEP_CLOCK_MS (60 * 60 * 1000)

BUILD_ASSERT(sizeof(CONFIG_ZEPHCORE_MESHFW_KEY1) == 65 && sizeof(CONFIG_ZEPHCORE_MESHFW_KEY2) == 65,
	     "a release key is 64 hex digits");

static uint64_t core_mem[DIV_ROUND_UP(MESHFW_SIZE, 8)];
static uint64_t scratch_mem[DIV_ROUND_UP(MESHFW_SCRATCH, 8)];
static struct meshfw *const core = (struct meshfw *)core_mem;
static bool started;		/* the core is initialised */
static MeshfwHost *host;
static atomic_t work_done;	/* the worker finished: tick now */
static bool identity_from_copy;	/* storage lost it: this boot can not be confirmed */
static int64_t next_tick, next_clock;

/* ---- watchdog ----
 * The loader arms it for a trial boot and nothing but a reset stops it, so it is
 * fed for as long as it runs. Registers: no driver owns a watchdog the
 * application did not configure. */
static void wdt_feed()
{
#ifdef NRF_WDT
	if (NRF_WDT->RUNSTATUS) {
		NRF_WDT->RR[0] = WDT_RR_RR_Reload;
	}
#endif
}

/* ---- worker ---- */
static K_SEM_DEFINE(worker_sem, 0, 1);

static void worker_fn(void *, void *, void *)
{
	for (;;) {
		k_sem_take(&worker_sem, K_FOREVER);
		while (meshfw_work(core, scratch_mem)) {
			k_yield();
		}
		atomic_set(&work_done, 1);
		host->meshfwWake();
	}
}

K_THREAD_DEFINE(meshfw_worker, CONFIG_ZEPHCORE_MESHFW_WORKER_STACK_SIZE, worker_fn, NULL, NULL, NULL,
		K_LOWEST_APPLICATION_THREAD_PRIO, 0, 0);

/* ---- port ---- */
static int port_send(void *, const uint8_t *frame, uint32_t len, const struct meshfw_path *path)
{
	return host->meshfwSend(path, frame, len) ? 0 : -1;
}

static uint32_t port_airtime(void *, uint32_t len) { return host->meshfwAirtime(len); }
static bool port_idle(void *) { return host->meshfwIdle(); }
static uint32_t port_rand32(void *) { return sys_rand32_get(); }
static uint32_t port_battery_mv(void *) { return zephyr_board.getBattMilliVolts(); }
static void port_probe(void *, uint32_t what) { host->meshfwProbe(what); }
static void port_wake_worker(void *) { k_sem_give(&worker_sem); }

/* On the worker thread; the clock has its own lock. */
static int port_go_back(void *)
{
	if (meshfw_flash_boot_state(nullptr) == MESHFW_BOOT_TRIAL) {
		meshfw_keep_clock(rtc_clock.getCurrentTime());
	}
	return meshfw_flash_go_back(nullptr);
}

static void reset_work_fn(struct k_work *) { zephyr_board.reboot(); }
static K_WORK_DELAYABLE_DEFINE(reset_work, reset_work_fn);

static void port_reset(void *, uint32_t delay_ms) { k_work_schedule(&reset_work, K_MSEC(delay_ms)); }

static struct meshfw_keep keep_buf;

static int port_save_critical(void *)
{
	size_t n = 0;

	memset(&keep_buf, 0, sizeof(keep_buf));
	keep_buf.clock = rtc_clock.getCurrentTime();
	keep_buf.id_len = (uint16_t)host->meshfwIdentity().writeToStorage(keep_buf.id, sizeof(keep_buf.id));
	if (keep_buf.id_len == 0 ||
	    !zephcore_fs_read_file(PREFS_PATH, keep_buf.prefs, sizeof(keep_buf.prefs), &n) || n == 0 ||
	    n == sizeof(keep_buf.prefs)) {	/* full: the file may be longer */
		return -1;
	}
	keep_buf.prefs_len = (uint16_t)n;
	return meshfw_keep_put(&keep_buf);
}

static bool port_identity_ok(void *)
{
	const struct meshfw_keep *k = meshfw_keep_get();
	uint8_t now[MESHFW_KEEP_ID_MAX];
	size_t n = host->meshfwIdentity().writeToStorage(now, sizeof(now));

	return !identity_from_copy && k && n == k->id_len && memcmp(now, k->id, n) == 0;
}

static const struct meshfw_port port = {
	.ctx = nullptr,
	.read = meshfw_flash_read,
	.write = meshfw_flash_write,
	.erase = meshfw_flash_erase,
	.size = meshfw_flash_size,
	.running_len = meshfw_flash_running_len,
	.send = port_send,
	.airtime = port_airtime,
	.idle = port_idle,
	.rand32 = port_rand32,
	.battery_mv = port_battery_mv,
	.boot_state = meshfw_flash_boot_state,
	.preflight = meshfw_flash_preflight,
	.arm = meshfw_flash_arm,
	.confirm = meshfw_flash_confirm,
	.go_back = port_go_back,
	.reset = port_reset,
	.save_critical = port_save_critical,
	.identity_ok = port_identity_ok,
	.probe = port_probe,
	.wake_worker = port_wake_worker,
};

/* ---- boot ---- */
void meshfw_early_init()
{
	meshfw_flash_init();
	wdt_feed();
}

bool meshfw_trial()
{
	return started ? meshfw_in_trial(core) : meshfw_flash_boot_state(nullptr) == MESHFW_BOOT_TRIAL;
}

void meshfw_restore_clock(mesh::ZephyrRTCClock &clock)
{
	enum meshfw_boot boot = meshfw_flash_boot_state(nullptr);
	uint32_t saved = boot == MESHFW_BOOT_CONFIRMED ? 0 : meshfw_keep_last_clock();

	if (saved > clock.getCurrentTime()) {
		clock.seedCurrentTime(saved);
		LOG_INF("clock restored from before the restart");
	}
	/* Once after a revert: at a power-on months later it would pass for a clock that ran on. */
	if (saved && boot == MESHFW_BOOT_REVERTED) {
		meshfw_keep_clock(0);
	}
}

bool meshfw_restore_identity(mesh::LocalIdentity &id)
{
	const struct meshfw_keep *k = meshfw_keep_get();

	/* Only for the install the copies were made for, not for whatever wiped the volume since. */
	if (!k || meshfw_flash_boot_state(nullptr) == MESHFW_BOOT_CONFIRMED ||
	    !id.readFromStorage(k->id, k->id_len)) {
		return false;
	}
	identity_from_copy = meshfw_trial();
	LOG_WRN("identity restored from the copy made before the install");
	return true;
}

class KeepReadStream : public Stream {
	const uint8_t *_p, *_end;

public:
	KeepReadStream(const uint8_t *p, size_t n) : _p(p), _end(p + n) {}
	int available() override { return (int)(_end - _p); }
	int read() override { return _p < _end ? *_p++ : -1; }
	int peek() override { return _p < _end ? *_p : -1; }
	size_t write(uint8_t) override { return 0; }
};

/* False when the copies are still good for this boot and the file is not. */
bool meshfw_prefs_readable()
{
	static NodePrefs scratch;

	return meshfw_flash_boot_state(nullptr) == MESHFW_BOOT_CONFIRMED || !meshfw_keep_get() ||
	       zephcore_prefs_json_load(PREFS_PATH, scratch, serverPrefsFromJson);
}

bool meshfw_restore_prefs(NodePrefs &prefs)
{
	const struct meshfw_keep *k = meshfw_keep_get();

	if (!k) {
		return false;
	}
	KeepReadStream in(k->prefs, k->prefs_len);

	return serverPrefsFromJson(prefs, in);
}

void meshfw_give_up_trial()
{
	LOG_ERR("no identity in a trial: going back");
	(void)meshfw_flash_go_back(nullptr);
	zephyr_board.reboot();
}

void meshfw_forget_copies() { meshfw_keep_wipe(); }

/* Without the core nobody confirms this release or ends its trial after 72 h: go back now. */
static void start_failed()
{
	if (meshfw_flash_boot_state(nullptr) == MESHFW_BOOT_TRIAL) {
		(void)meshfw_flash_go_back(nullptr);
		zephyr_board.reboot();
	}
}

void meshfw_start(MeshfwHost *h)
{
	/* static: the core keeps this pointer */
	static uint8_t keys[2][32];

	host = h;
	if (!mesh::Utils::fromHex(keys[0], 32, CONFIG_ZEPHCORE_MESHFW_KEY1) ||
	    !mesh::Utils::fromHex(keys[1], 32, CONFIG_ZEPHCORE_MESHFW_KEY2) ||
	    meshfw_size() > sizeof(core_mem) || meshfw_scratch() > sizeof(scratch_mem)) {
		LOG_ERR("meshfw: bad key or memory size, off");
		start_failed();
		return;
	}
	int rc = meshfw_init(core, &port, meshfw_image_tag.product, meshfw_image_tag.version, keys, 2,
			     (uint64_t)k_uptime_get());

	if (rc != 0) {
		LOG_ERR("meshfw: init failed (%d), off", rc);
		start_failed();
		return;
	}
	started = true;
	next_clock = k_uptime_get() + KEEP_CLOCK_MS;
}

uint32_t meshfw_loop()
{
	const int64_t now = k_uptime_get();

	wdt_feed();
	if (!started) {
		return INT32_MAX;
	}
	if (atomic_cas(&work_done, 1, 0) || now >= next_tick) {
		next_tick = now + meshfw_tick(core, (uint64_t)now);
	}
	if (now >= next_clock) {
		next_clock = now + KEEP_CLOCK_MS;
		if (meshfw_in_trial(core)) {
			meshfw_keep_clock(rtc_clock.getCurrentTime());
		}
	}
	return (uint32_t)MAX(next_tick - now, 0);
}

/* A frame, a result or a command can move the core's deadline: ask it again on this pass. */
void meshfw_note_frame(const uint8_t *frame, uint32_t len)
{
	if (started) {
		meshfw_on_frame(core, frame, len, (uint64_t)k_uptime_get());
		next_tick = 0;
	}
}

void meshfw_note_evidence(uint32_t bits)
{
	if (started) {
		meshfw_evidence(core, bits, (uint64_t)k_uptime_get());
		if (bits != MESHFW_EV_HEARD) {	/* every packet: not worth a pass of its own */
			next_tick = 0;
		}
	}
}

/* ---- CLI ---- */
bool meshfw_command(char *cmd, bool usb, char *reply, size_t cap)
{
	if (meshfwIsCommand(cmd)) {
		static char buf[MESHFW_REPLY];

		buf[0] = '\0';
		if (!started) {
			strcpy(buf, "Err - meshfw did not start");
		} else if (!meshfw_cli(core, cmd, usb, buf, (uint64_t)k_uptime_get())) {
			strcpy(buf, "Err - unknown fw command");
		}
		next_tick = 0;
		if (strcmp(cmd, "fw keys") == 0 && IS_ENABLED(ZEPHCORE_MESHFW_TEST_KEYS)) {
			snprintf(reply, cap, "TEST KEYS, not for deployment. %s", buf);
		} else {
			snprintf(reply, cap, "%s", buf);
		}
		return true;
	}

	if (!meshfw_trial()) {
		return false;
	}
	switch (meshfwTrialGuard(cmd)) {
	case MESHFW_NEVER:
		snprintf(reply, cap, "Err - refused: firmware on trial (fw keep, or fw back)");
		return true;
	case MESHFW_NEEDS_FORCE:
		if (!meshfwTakeForce(cmd)) {
			snprintf(reply, cap, "Err - refused: firmware on trial; add \"force\" to do it anyway");
			return true;
		}
		return false;
	default:
		return false;
	}
}
