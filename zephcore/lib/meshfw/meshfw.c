/* SPDX-License-Identifier: MIT */
/* Start-up and the main loop: finishes jobs, starts the next one, keeps the time. */
#include "meshfw_priv.h"

_Static_assert(sizeof(struct meshfw) <= MESHFW_SIZE, "raise MESHFW_SIZE");
_Static_assert(sizeof(struct mdz_state) <= MESHFW_SCRATCH, "raise MESHFW_SCRATCH");
_Static_assert(2 * PAGE <= MESHFW_SCRATCH, "raise MESHFW_SCRATCH");

size_t meshfw_size(void)
{
	return sizeof(struct meshfw);
}

size_t meshfw_scratch(void)
{
	return sizeof(struct mdz_state);
}

static void wipe_done(struct meshfw *m, int rc)
{
	if (m->package == PKG_WIPE) {
		m->package = rc ? PKG_NONE : PKG_PART;
	}
	if (m->package == PKG_PART && mfw_goal_here(m)) {
		m->want_at = m->now + random_in(m, 500, 3000);
	}
}

static void scan_done(struct meshfw *m, int rc)
{
	if (m->package != PKG_SCAN) {
		return;
	}
	m->pieces_here = 0;
	for (uint32_t i = 0; i < m->pieces; i++) {
		m->pieces_here += (uint16_t)mfw_piece_here(m, i);
	}
	if (rc) {
		m->package = PKG_NONE;
	} else {
		m->package = m->pieces_here == m->pieces ? PKG_FULL : PKG_PART;
	}
	if (m->package == PKG_FULL) {
		m->want_at = m->query_at = 0;
		m->image = IMAGE_UNKNOWN;
		if (!m->trial && !m->logged) {
			mfw_log_event(m, m->cfg.loaded ? EVENT_LOAD : EVENT_GOT, m->manifest.version);
		}
		m->logged = 1;
	} else if (m->holder) {
		m->want_at = m->now + random_in(m, 500, 3000);
	}
}

static void verify_done(struct meshfw *m, int rc)
{
	if (m->phase != PHASE_VERIFY) {
		m->image = rc == 0 ? IMAGE_READY : IMAGE_NONE;
		if (rc == JOB_E_VECTOR || rc == JOB_E_PRODUCT) {
			m->build_tries = BUILD_TRIES; /* another rebuild gives the same image */
		}
	} else if (rc == 0 && m->package == PKG_FULL) {
		mfw_arm_prepare(m);
	} else {
		m->phase = PHASE_NONE;
		m->image = IMAGE_NONE;
		m->note = "the rebuilt image went bad";
	}
}

static void arm_done(struct meshfw *m, int rc)
{
	if (rc) {
		m->cfg.install = INSTALL_NONE;
		mfw_cfg_save(m);
		m->phase = PHASE_NONE;
		m->note = "the loader refused the job";
		return;
	}
	m->cfg.goal = m->cfg.force = 0;
	mfw_cfg_save(m);
	mfw_restart_soon(m);
}

static void back_done(struct meshfw *m, int rc)
{
	if (!rc) {
		mfw_restart_soon(m);
		return;
	}
	m->phase = PHASE_NONE;
	m->note = "the loader has no way back";
	m->retry_at = m->now + HOUR;
	if (!m->trial) {
		m->cfg.install = INSTALL_NONE;
		mfw_cfg_save(m);
	}
}

static void job_finish(struct meshfw *m)
{
	uint8_t job = m->job;
	int rc = m->job_rc;

	m->job = JOB_NONE;
	switch (job) {
	case JOB_SELF:
		m->image_sha_ok = rc == 0;
		break;
	case JOB_WIPE:
		wipe_done(m, rc);
		break;
	case JOB_SCAN:
		scan_done(m, rc);
		break;
	case JOB_BUILD:
		m->image = rc == 0 ? IMAGE_UNKNOWN : IMAGE_NONE;
		m->build_tries += rc != JOB_E_ABORT;
		break;
	case JOB_VERIFY:
		verify_done(m, rc);
		break;
	case JOB_ARM:
		arm_done(m, rc);
		break;
	case JOB_BACK:
		back_done(m, rc);
		break;
	case JOB_SPARE:
		m->rec_spare_ok = rc == 0;
		break;
	default:
		break;
	}
	wake_at(m, m->now);
}

/* The only place that starts jobs, except mfw_arm_prepare(). */
static void next_job(struct meshfw *m)
{
	if (m->phase == PHASE_BACK) {
		mfw_job_start(m, JOB_BACK);
	} else if (m->phase == PHASE_VERIFY) {
		mfw_job_start(m, JOB_VERIFY);
	} else if (m->phase == PHASE_RESET) {
		return;
	} else if (!m->rec_spare_ok) {
		mfw_job_start(m, JOB_SPARE);
	} else if (!m->image_sha_ok) {
		mfw_job_start(m, JOB_SELF);
	} else if (m->drop_pending) {
		m->drop_pending = 0;
		mfw_job_start(m, JOB_DROP);
	} else if (m->package == PKG_WIPE) {
		mfw_job_start(m, JOB_WIPE);
	} else if (m->package == PKG_PART && m->pieces_here == m->pieces) {
		m->package = PKG_SCAN;
		mfw_job_start(m, JOB_SCAN);
	} else if (m->package == PKG_SCAN) {
		mfw_job_start(m, JOB_SCAN);
	} else if (!m->trial && !m->phase && !m->cfg.install && !paused(m) && m->package == PKG_FULL &&
		   mfw_goal_here(m) && m->image != IMAGE_READY) {
		if (m->build_tries >= BUILD_TRIES) {
			m->cfg.goal = m->cfg.force = 0;
			mfw_cfg_save(m);
			m->note = "the patch does not rebuild a bootable image";
		} else if (m->image == IMAGE_UNKNOWN) {
			mfw_job_start(m, JOB_VERIFY);
		} else {
			if (m->cfg.back_to) { /* the staging area holds the way back until now */
				m->cfg.back_to = 0;
				if (mfw_cfg_save(m)) {
					return;
				}
			}
			mfw_job_start(m, JOB_BUILD);
		}
	}
}

static void fetch_tick(struct meshfw *m)
{
	if (!m->cfg.goal || m->trial || m->phase || !m->image_sha_ok || paused(m)) {
		return;
	}
	if (mfw_goal_here(m)) {
		if (m->package != PKG_PART || m->job) {
			return;
		}
		if (m->holder && !m->want_at && m->now >= m->deadline) {
			m->want_at = m->now;
			m->silent_waits += m->silent_waits < 252;
			if (m->silent_waits % 3 ==
			    0) { /* F22: look for another one, but do not give this one up */
				m->silent_holder = m->holder;
				m->query_at = m->now;
				m->want_at += MIN_MS;
			}
		}
		if (m->holder) {
			if (!m->want_at) { /* what is due and may not go out yet is woken by mfw_transmit() */
				wake_at(m, m->deadline);
			}
			return;
		}
	} else if (m->package == PKG_WIPE) {
		return;
	}
	if (!m->query_at) {
		mfw_query_start(m);
	}
}

uint32_t meshfw_tick(struct meshfw *m, uint64_t now)
{
	m->now = now;
	m->wake = now + HOUR;
	if (m->phase == PHASE_RESET) {
		return 60000;
	}
	if (m->pause_end && now >= m->pause_end) {
		m->pause_end = 0;
		m->cfg.pause_h = 0;
		m->cfg_dirty = 1;
	}
	if (m->loading && now >= m->load_end) {
		m->loading = 0;
		if (m->package == PKG_NONE) {
			mfw_package_load(m);
		}
	}
	if (m->job && m->job_done) {
		job_finish(m);
	}
	if (m->cfg_dirty) {
		m->cfg_dirty = 0;
		mfw_cfg_save(m);
	}
	if (m->trial) {
		mfw_trial_tick(m);
	} else if (m->phase == PHASE_ASK) {
		mfw_ask_tick(m);
	} else {
		mfw_auto_tick(m);
	}
	if (m->package == PKG_FULL && m->want_at) {
		m->want_at = 0;
	}
	fetch_tick(m);
	if (!m->job) {
		next_job(m);
	}
	mfw_radio_tick(m);
	if (!paused(m)) {
		uint64_t t[] = {m->hello_at, m->offer_at, m->query_at, m->want_at,
				m->rounds[0].state || m->rounds[1].state ? m->piece_at : 0};

		for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
			if (t[i] > now) {
				wake_at(m, t[i]);
			}
		}
	} else if (m->pause_end) {
		wake_at(m, m->pause_end);
	}
	return m->wake > now ? (uint32_t)(m->wake - now) : 1;
}

void meshfw_evidence(struct meshfw *m, uint32_t bits, uint64_t now)
{
	m->now = now;
	m->proofs |= bits & MESHFW_EV_ALL;
}

bool meshfw_in_trial(const struct meshfw *m)
{
	return m->trial;
}

int meshfw_init(struct meshfw *m, const struct meshfw_port *port, const char *product, uint32_t version,
		const uint8_t (*keys)[32], unsigned nkeys, uint64_t now)
{
	zota_sha256_ctx c;
	uint8_t h[32];

	memset(m, 0, sizeof(*m));
	m->port = *port;
	m->product = product;
	m->version = version;
	m->keys = keys;
	m->nkeys = nkeys < 2 ? nkeys : 2;
	m->boot = m->now = now;
	m->wake = now;
	zota_sha256_init(&c);
	zota_sha256_update(&c, product, strlen(product));
	zota_sha256_final(&c, h);
	memcpy(m->product4, h, 4);
	if (strlen(product) > 200 || mfw_rec_load(m)) {
		return -1;
	}
	m->frame_ctr = (uint8_t)m->port.rand32(m->port.ctx);
	m->cfg.boots++;
	m->enrolled = m->port.preflight(m->port.ctx) == 0;
	mfw_boot_check(m, m->port.boot_state(m->port.ctx));
	if (m->cfg.goal <= version) {
		m->cfg.goal = m->cfg.force = 0;
	}
	if (m->cfg.pause_h) {
		m->pause_end = now + m->cfg.pause_h * HOUR;
	}
	mfw_package_load(m);
	m->logged = m->package != PKG_NONE;
	if (!m->trial && m->package != PKG_NONE && !memcmp(m->manifest.product, m->product4, 4) &&
	    m->manifest.version == version && m->manifest.floor > m->cfg.floor) {
		m->cfg.floor = m->manifest.floor; /* confirmed, but the record lost power */
	}
	if (m->trial) {
		if (m->cfg.install != INSTALL_BACK) {
			mfw_hello_soon(m, FLAG_TRIAL, 5000);
		}
		m->probe_at = now + 2 * MIN_MS;
	}
	return mfw_cfg_save(m);
}
