/* SPDX-License-Identifier: MIT */
/* The fw commands. Every reply fits one message. */
#include "meshfw_priv.h"

static void proof_names(uint8_t bits, char out[40])
{
	static const char *const name[] = {"heard", "answered", "trace", "relayed"};

	out[0] = 0;
	for (int i = 0; i < 4; i++) {
		if (bits >> i & 1) {
			strcat(out, out[0] ? "," : "");
			strcat(out, name[i]);
		}
	}
}

/* air time in s of a patch of n bytes over the chosen route, at one transmitter */
static unsigned air_seconds(const struct meshfw *m, uint32_t n)
{
	uint32_t c = (n + ZOTA_CHUNK - 1) / ZOTA_CHUNK, k = c + (c + ZOTA_FANOUT - 1) / ZOTA_FANOUT + 1;

	return (unsigned)((uint64_t)k * m->port.airtime(m->port.ctx, MESHFW_MAX_FRAME) / 1000);
}

/* "<before><note>", or nothing without a note */
static const char *noted(const struct meshfw *m, const char *before, char buf[96])
{
	buf[0] = 0;
	if (m->note) {
		snprintf(buf, 96, "%s%s", before, m->note);
	}
	return buf;
}

static void status_trial(struct meshfw *m, char *r)
{
	char missing[40], waived[40], note[96];

	proof_names(MESHFW_EV_ALL & ~(m->proofs | m->cfg.waive), missing);
	proof_names(m->cfg.waive, waived);
	mfw_reply(m, r, "%s, %u h up of 24, missing: %s%s%s. At 72 h it goes back to %s%s",
		  mfw_ver_text(m->version), (unsigned)(uptime(m) / HOUR), missing[0] ? missing : "nothing",
		  waived[0] ? "; not testable here: " : "", waived,
		  m->cfg.from ? mfw_ver_text(m->cfg.from) : "the old one", noted(m, "; ", note));
}

/* All pieces of the release asked for are here. */
static void status_complete(struct meshfw *m, char *r)
{
	const char *v = mfw_ver_text(m->manifest.version);
	char note[96];

	if (m->image != IMAGE_READY) {
		mfw_reply(m, r, "%s is complete, rebuilding%s", v, noted(m, "; last try: ", note));
	} else if (m->cfg.auto_install) {
		mfw_reply(m, r, "%s is checked, installs by itself%s", v, noted(m, "; waiting: ", note));
	} else {
		mfw_reply(m, r, "%s is checked; type fw install %s%s", v, v, noted(m, "; last try: ", note));
	}
}

static void status_fetching(struct meshfw *m, char *r)
{
	const char *holder = "a holder is sending";
	char note[96];

	if (!mfw_goal_here(m)) {
		mfw_reply(m, r, "for %s, asked %u times%s", mfw_ver_text(m->cfg.goal), m->query_tries,
			  m->note ? noted(m, "; last offer ", note) : ", no offer yet");
		return;
	}
	if (!m->holder) {
		holder = "looking for a holder";
	} else if (m->silent_waits) {
		holder = "the holder is silent";
	}
	mfw_reply(m, r, "%s, %u/%u pieces, %s; %u s of air at each of %u senders", mfw_ver_text(m->cfg.goal),
		  m->pieces_here, m->pieces, holder, air_seconds(m, m->manifest.patch_size),
		  m->cfg.route.count + 1u);
}

static void status_running(struct meshfw *m, char *r)
{
	const char *v = mfw_ver_text(m->version);
	char note[96];

	if (m->package != PKG_NONE) {
		mfw_reply(m, r, "running %s; package %s, %u/%u pieces, %s%s", v,
			  mfw_ver_text(m->manifest.version), m->pieces_here, m->pieces,
			  mfw_for_this_build(m) ? "for this build" : "for another build",
			  noted(m, "; ", note));
	} else if (m->cfg.back_to) {
		mfw_reply(m, r, "running %s, fw back gives %s%s", v, mfw_ver_text(m->cfg.back_to),
			  noted(m, "; ", note));
	} else {
		mfw_reply(m, r, "running %s%s", v, noted(m, "; ", note));
	}
}

/* Why this node takes no updates at all */
static const char *off_reason(const struct meshfw *m)
{
	return m->preflight == MESHFW_PF_EXT ? "the external flash does not answer, restart it or look at it"
					     : "no loader here, enrol once over USB";
}

static void cmd_status(struct meshfw *m, char *r)
{
	if (!m->enrolled) {
		mfw_reply(m, r, "running %s; %s", mfw_ver_text(m->version), off_reason(m));
	} else if (m->phase == PHASE_RESET || m->phase == PHASE_BACK) {
		mfw_reply(m, r, "about 30 s offline, then type fw again");
	} else if (m->trial) {
		status_trial(m, r);
	} else if (m->phase) {
		mfw_reply(m, r, "%s, %s", mfw_ver_text(m->manifest.version),
			  m->phase == PHASE_ASK ? "asking neighbours, testing the radio"
						: "checking the image");
	} else if (m->cfg.goal && mfw_goal_here(m) && m->package == PKG_FULL) {
		status_complete(m, r);
	} else if (m->cfg.goal) {
		status_fetching(m, r);
	} else {
		status_running(m, r);
	}
}

/* "via 3f,a2" or "via 3f01,a27c": repeaters from here to the holder */
static bool take_route(const char **s, struct meshfw_path *p)
{
	const char *c = *s;

	memset(p, 0, sizeof(*p));
	for (uint32_t n = 0;; c++) {
		uint32_t z = 0;

		for (; mfw_hex1(c[0]) >= 0 && mfw_hex1(c[1]) >= 0; c += 2, z++) {
			if (n == MESHFW_PATH) {
				return false;
			}
			p->hash[n++] = (uint8_t)(mfw_hex1(c[0]) << 4 | mfw_hex1(c[1]));
		}
		if (!z || z > 2 || (p->count && z != p->hash_size)) {
			return false;
		}
		p->hash_size = (uint8_t)z;
		p->count++;
		if (*c != ',') {
			break;
		}
	}
	if (*c && *c != ' ') {
		return false;
	}
	while (*c == ' ') {
		c++;
	}
	*s = c;
	return true;
}

/* Why package id of version v cannot be asked for now; false if it can. The reply is written. */
static bool get_refused(struct meshfw *m, uint32_t v, const uint8_t *id, const struct meshfw_path *route,
			bool usb, bool force, char *r)
{
	if (route->count > ROUTE_HOPS && !force) {
		mfw_reply(m, r,
			  "refused, %u repeaters would all repeat every packet; bring a holder nearer, or "
			  "add force",
			  route->count);
	} else if (m->cfg.lock && !usb) {
		mfw_reply(m, r, "refused, fw.lock is usb: only over the cable");
	} else if (!m->enrolled) {
		mfw_reply(m, r, "refused, %s", off_reason(m));
	} else if (m->trial || m->phase) {
		mfw_reply(m, r, "refused until this is over");
	} else if (v <= m->version) {
		mfw_reply(m, r, "refused, running %s already; fw back is the way down",
			  mfw_ver_text(m->version));
	} else if (m->cfg.failed && v <= m->cfg.failed && !force) {
		mfw_reply(m, r, "refused, %s failed its health check here; add force to insist",
			  mfw_ver_text(m->cfg.failed));
	} else if (m->package != PKG_NONE && m->cfg.loaded && m->image_sha_ok &&
		   memcmp(m->id, id, ZOTA_ID) != 0) {
		mfw_reply(m, r, "refused, this node holds %s for others; fw drop first",
			  mfw_ver_text(m->manifest.version));
	} else {
		return false;
	}
	return true;
}

/* A new order replaces the old one. Pieces of the same package that are here already stay. */
static void order(struct meshfw *m, uint32_t v, const uint8_t *id, const struct meshfw_path *route,
		  bool force, bool install)
{
	m->cfg.goal = v;
	memcpy(m->cfg.goal_id, id, ZOTA_ID);
	m->cfg.force = force;
	m->cfg.auto_install = install;
	m->cfg.route = *route;
	m->auto_at = 0;
	m->holder = 0;
	m->want_at = 0;
	m->query_at = 0;
	m->note = NULL;
	m->build_tries = 0;
	if (m->image == IMAGE_READY) {
		m->image = IMAGE_UNKNOWN;
	}
	mfw_cfg_save(m);
}

/* fw get fetches and rebuilds; fw update also installs */
static void cmd_get(struct meshfw *m, const char *a, bool usb, bool install, char *r)
{
	uint32_t v = mfw_take_version(&a);
	uint8_t id[ZOTA_ID];
	struct meshfw_path route = {0};
	bool good = v && mfw_take_id(&a, id) && (!mfw_take_word(&a, "via") || take_route(&a, &route)),
	     force = mfw_take_word(&a, "force");

	if (!good || *a) {
		mfw_reply(m, r,
			  "use fw %s <version> <fingerprint, 32 hex digits> [via <hash,hash,...>: from here "
			  "to the holder] [force]",
			  install ? "update" : "get");
		return;
	}
	if (get_refused(m, v, id, &route, usb, force, r)) {
		return;
	}
	order(m, v, id, &route, force, install);
	if (route.count) {
		bool known = mfw_goal_here(m);
		uint32_t n = known ? m->manifest.patch_size : ROUTE_BYTES;

		mfw_reply(m, r, "for %s; %s%u KB is %u s of air at each of %u repeaters, %u s in all",
			  mfw_ver_text(v), known ? "" : "up to ", (unsigned)((n + 1023) / 1024),
			  air_seconds(m, n), route.count, air_seconds(m, n) * (route.count + 1u));
	} else if (mfw_goal_here(m)) {
		mfw_reply(m, r, "%s, %u/%u pieces already here", mfw_ver_text(v), m->pieces_here, m->pieces);
	} else {
		mfw_reply(m, r, "for %s from %s; %s", mfw_ver_text(v), mfw_ver_text(m->version),
			  install ? "installs by itself, fw drop stops it"
				  : "nothing is installed without fw install");
	}
}

static void cmd_install(struct meshfw *m, const char *a, bool usb, char *r)
{
	uint32_t v = mfw_take_version(&a);
	bool low = mfw_take_word(&a, "lowbat"), force = mfw_take_word(&a, "force");
	const char *why = mfw_install_refusal(m, low, force);

	if (!v || *a) {
		mfw_reply(m, r, "use fw install <version> [lowbat] [force]");
	} else if (m->cfg.lock && !usb) {
		mfw_reply(m, r, "refused, fw.lock is usb: only over the cable");
	} else if (m->trial || m->phase) {
		mfw_reply(m, r, "refused until this is over");
	} else if (!mfw_goal_here(m) || m->cfg.goal != v) {
		mfw_reply(m, r, "refused, %s is not here; fw get %s first", mfw_ver_text(v), mfw_ver_text(v));
	} else if (paused(m)) {
		mfw_reply(m, r, "refused; fw pause 0 first");
	} else if (m->image != IMAGE_READY || m->package != PKG_FULL) {
		mfw_reply(m, r, "refused, %s is not complete and checked yet", mfw_ver_text(v));
	} else if (why) {
		mfw_reply(m, r, "refused, %s", why);
	} else {
		mfw_install_start(m, force);
		m->cfg.auto_install = 1; /* if the checks fail now, again in 30 min */
		m->auto_at = m->now + AUTO_RETRY_MS;
		mfw_cfg_save(m);
		mfw_reply(m, r,
			  "%s, checks take up to 6 min, then about 30 s offline; at least 24 h of trial. fw "
			  "back "
			  "undoes it",
			  mfw_ver_text(v));
	}
}

static void cmd_back(struct meshfw *m, const char *a, char *r)
{
	bool force = mfw_take_word(&a, "force");

	if (*a) {
		mfw_reply(m, r, "use fw back [force]");
	} else if (m->phase) {
		mfw_reply(m, r, "refused until this is over");
	} else if (m->trial) {
		mfw_trial_leave(m, EVENT_BACK);
		mfw_reply(m, r, "to %s, about 30 s offline",
			  m->cfg.from ? mfw_ver_text(m->cfg.from) : "the old release");
	} else if (!m->cfg.back_to) {
		mfw_reply(m, r, "refused, no older release kept here");
	} else if (m->cfg.back_settings < m->settings && !force) {
		mfw_reply(m, r,
			  "refused, %s cannot read the settings of %s; with force it returns to those from "
			  "before the update",
			  mfw_ver_text(m->cfg.back_to), mfw_ver_text(m->version));
	} else if (m->job || m->port.save_critical(m->port.ctx, m->cfg.back_settings)) {
		mfw_reply(m, r, "refused, busy; try again in a minute");
	} else {
		uint32_t to = m->cfg.back_to;

		m->cfg.install = INSTALL_BACK;
		m->cfg.from = m->version;
		m->cfg.from_settings = m->settings;
		m->cfg.to = to;
		m->cfg.goal = m->cfg.force = 0;
		if (mfw_cfg_save(m)) {
			m->cfg.install = INSTALL_NONE;
			mfw_reply(m, r, "refused, could not write the record");
			return;
		}
		m->phase = PHASE_BACK;
		mfw_reply(m, r, "to %s, about 30 s offline", mfw_ver_text(to));
	}
}

static void cmd_log(struct meshfw *m, char *r)
{
	static const char *const name[EVENT_N] = {
		"",           "trial of",  "kept", "went back,", "no relay proof,", "identity lost,",
		"restarted,", "never ran", "got",  "loaded"};

	mfw_reply(m, r, "boot %u", m->cfg.boots);
	for (unsigned i = 0; i < EVENTS; i++) {
		char x[60];
		const struct event *e = &m->events[i];

		if (!e->code || e->code >= EVENT_N) {
			break;
		}
		snprintf(x, sizeof(x), "; b%u+%uh %s %s", e->boot, e->hours, name[e->code],
			 mfw_ver_text(e->ver));
		if (strlen(r) + strlen(x) >= MESHFW_REPLY) {
			break;
		}
		strcat(r, x);
	}
}

/* What a patch has to fit, and the package at hand: all that is needed to order one */
static void cmd_id(struct meshfw *m, char *r)
{
	char board[9], build[9], id[2 * ZOTA_ID + 1];

	if (!m->image_sha_ok) {
		mfw_reply(m, r, "busy, try again in a minute");
		return;
	}
	mfw_hex(board, m->product4, 4);
	mfw_hex(build, m->image_sha, 4);
	if (m->package == PKG_NONE) {
		mfw_reply(m, r, "runs %s, board %s, build %s", mfw_ver_text(m->version), board, build);
	} else {
		mfw_reply(m, r, "runs %s, board %s, build %s, package %s %s", mfw_ver_text(m->version), board, build,
			  mfw_ver_text(m->manifest.version), mfw_hex(id, m->id, ZOTA_ID));
	}
}

static void set_share(struct meshfw *m, const char *a, char *r)
{
	bool on = !strcmp(a, "on");

	if (!on && strcmp(a, "off") != 0) {
		mfw_reply(m, r, "use set fw.share on|off");
		return;
	}
	m->cfg.share = on;
	mfw_cfg_save(m);
	mfw_reply(m, r, "share %s", a);
}

static void set_duty(struct meshfw *m, const char *a, char *r)
{
	uint32_t v;

	if (!mfw_tenths(a, &v) || v < DUTY_MIN || v > DUTY_MAX) {
		mfw_reply(m, r, "use set fw.duty 0.1 to 100 (percent of any hour)");
		return;
	}
	m->cfg.duty = (uint16_t)v;
	mfw_cfg_save(m);
	mfw_reply(m, r, "duty %u.%u %%", m->cfg.duty / 10, m->cfg.duty % 10);
}

static void set_lock(struct meshfw *m, const char *a, bool usb, char *r)
{
	bool lock = !strcmp(a, "usb");

	if (!lock && strcmp(a, "off") != 0) {
		mfw_reply(m, r, "use set fw.lock off|usb");
	} else if (!lock && !usb) {
		mfw_reply(m, r, "refused, only the cable opens the lock");
	} else {
		m->cfg.lock = lock;
		mfw_cfg_save(m);
		mfw_reply(m, r, "lock %s", a);
	}
}

static void cmd_set(struct meshfw *m, const char *a, bool usb, char *r)
{
	if (mfw_take_word(&a, "share")) {
		set_share(m, a, r);
	} else if (mfw_take_word(&a, "duty")) {
		set_duty(m, a, r);
	} else if (mfw_take_word(&a, "lock")) {
		set_lock(m, a, usb, r);
	} else {
		mfw_reply(m, r, "unknown; there are fw.share, fw.duty, fw.lock");
	}
}

static void cmd_show(struct meshfw *m, const char *a, char *r)
{
	if (mfw_take_word(&a, "share")) {
		mfw_reply(m, r, "share %s", m->cfg.share ? "on" : "off");
	} else if (mfw_take_word(&a, "duty")) {
		mfw_reply(m, r, "duty %u.%u %%, %u ms used in the last hour", m->cfg.duty / 10,
			  m->cfg.duty % 10, (unsigned)mfw_air_used(m));
	} else if (mfw_take_word(&a, "lock")) {
		mfw_reply(m, r, "lock %s", m->cfg.lock ? "usb" : "off");
	} else {
		mfw_reply(m, r, "unknown; there are fw.share, fw.duty, fw.lock");
	}
}

static void cmd_keep(struct meshfw *m, const char *a, char *r)
{
	if (!m->trial || m->phase || mfw_take_version(&a) != m->version || *a) {
		mfw_reply(m, r, "refused, only fw keep <version> of the release in trial");
	} else if (mfw_trial_confirm(m)) {
		mfw_reply(m, r, "%s", m->note);
	} else {
		mfw_reply(m, r, "%s is kept; fw back still returns to %s", mfw_ver_text(m->version),
			  m->cfg.back_to ? mfw_ver_text(m->cfg.back_to) : "nothing");
	}
}

static void cmd_pause(struct meshfw *m, const char *a, char *r)
{
	uint32_t h = 24;

	if (*a && (!mfw_take_number(&a, 240, &h) || *a)) {
		mfw_reply(m, r, "use fw pause [hours], 0 to go on");
		return;
	}
	m->cfg.pause_h = (uint8_t)h;
	m->pause_end = h ? m->now + h * HOUR : 0;
	if (h && m->job == JOB_BUILD && !m->job_done) {
		m->abort = 1;
	}
	mfw_cfg_save(m);
	if (h) {
		mfw_reply(m, r, "sends and rebuilds nothing for %u h", (unsigned)h);
	} else {
		mfw_reply(m, r, "going on");
	}
}

static void cmd_drop(struct meshfw *m, char *r)
{
	if (m->trial || m->phase > PHASE_ASK) {
		mfw_reply(m, r, "refused, already installing; fw back returns to the old release");
		return;
	}
	if (m->phase == PHASE_ASK) { /* nothing was written yet */
		m->phase = PHASE_NONE;
		mfw_hello_soon(m, FLAG_END, 0);
	}
	m->cfg.goal = m->cfg.force = m->cfg.loaded = 0;
	m->note = NULL;
	m->query_at = m->want_at = m->offer_at = 0;
	m->loading = 0;
	memset(m->rounds, 0, sizeof(m->rounds));
	mfw_cfg_save(m);
	if (m->job && !m->job_done && m->job != JOB_SELF && m->job != JOB_SPARE) {
		m->abort = 1;
	}
	m->drop_pending = 1;
	m->package = PKG_NONE;
	m->image = IMAGE_NONE;
	mfw_reply(m, r, "package and download dropped");
}

bool meshfw_cli(struct meshfw *m, const char *cmd, bool usb, char r[MESHFW_REPLY], uint64_t now)
{
	m->now = now;
	m->wake = now;
	if (!strncmp(cmd, "set fw.", 7)) {
		cmd_set(m, cmd + 7, usb, r);
	} else if (!strncmp(cmd, "get fw.", 7)) {
		cmd_show(m, cmd + 7, r);
	} else if (!mfw_take_word(&cmd, "fw")) {
		return false;
	} else if (!*cmd) {
		cmd_status(m, r);
	} else if (mfw_take_word(&cmd, "update")) {
		cmd_get(m, cmd, usb, true, r);
	} else if (mfw_take_word(&cmd, "get")) {
		cmd_get(m, cmd, usb, false, r);
	} else if (mfw_take_word(&cmd, "install")) {
		cmd_install(m, cmd, usb, r);
	} else if (mfw_take_word(&cmd, "back")) {
		cmd_back(m, cmd, r);
	} else if (mfw_take_word(&cmd, "keep")) {
		cmd_keep(m, cmd, r);
	} else if (mfw_take_word(&cmd, "pause")) {
		cmd_pause(m, cmd, r);
	} else if (mfw_take_word(&cmd, "drop") && !*cmd) {
		cmd_drop(m, r);
	} else if (mfw_take_word(&cmd, "log") && !*cmd) {
		cmd_log(m, r);
	} else if (mfw_take_word(&cmd, "id") && !*cmd) {
		cmd_id(m, r);
	} else if (mfw_take_word(&cmd, "load")) {
		mfw_cmd_load(m, cmd, usb, r);
	} else {
		mfw_reply(m, r, "use fw, fw update|get|install|keep <ver>, fw back|pause|drop|log|id");
	}
	return true;
}
