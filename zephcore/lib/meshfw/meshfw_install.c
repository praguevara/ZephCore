/* SPDX-License-Identifier: MIT */
/* Install, trial and the way back. */
#include "meshfw_priv.h"

void mfw_trial_leave(struct meshfw *m, uint8_t code)
{
	m->cfg.install = INSTALL_LEAVING;
	if (code == EVENT_HEALTH || code == EVENT_IDENT) {
		m->cfg.failed = m->version > m->cfg.failed ? m->version : m->cfg.failed;
	}
	mfw_cfg_save(m);
	mfw_log_event(m, code, m->version);
	m->phase = PHASE_BACK;
}

int mfw_trial_confirm(struct meshfw *m)
{
	/* An identity that came from the copy is in RAM only: once confirmed, the next start would make a new
	 * one. The other image starts as REVERTED and writes it back. */
	if (!m->port.identity_ok(m->port.ctx)) {
		m->note = "storage lost the identity, going back";
		mfw_trial_leave(m, EVENT_IDENT);
		return -1;
	}
	if (m->port.confirm(m->port.ctx)) {
		m->note = "the loader did not take the confirmation";
		return -1;
	}
	if (m->cfg.install != INSTALL_BACK) {
		if (m->package != PKG_NONE && !memcmp(m->manifest.product, m->product4, 4) &&
		    m->manifest.version == m->version && m->manifest.floor > m->cfg.floor) {
			m->cfg.floor = m->manifest.floor;
		}
	}
	if (m->cfg.failed == m->version) {
		m->cfg.failed = 0;
	}
	if (m->cfg.install != INSTALL_BACK) {
		mfw_hello_soon(m, FLAG_END, 1000);
	}
	m->cfg.back_to = m->cfg.install == INSTALL_ARMED || m->cfg.install == INSTALL_BACK ? m->cfg.from : 0;
	m->cfg.back_settings = m->cfg.from_settings;
	mfw_log_event(m, m->cfg.install == INSTALL_BACK ? EVENT_BACK : EVENT_CONFIRM, m->version);
	m->cfg.install = INSTALL_NONE;
	mfw_cfg_save(m);
	m->trial = 0;
	return 0;
}

void mfw_trial_tick(struct meshfw *m)
{
	uint64_t up = uptime(m);

	if (m->phase || m->now < m->retry_at) {
		wake_at(m, m->retry_at > m->now ? m->retry_at : m->now + 1000);
		return;
	}
	if (m->cfg.install == INSTALL_BACK &&
	    m->version == m->cfg.to) { /* an image that was confirmed before */
		if (mfw_trial_confirm(m)) {
			m->retry_at = m->now + MIN_MS;
		}
		return;
	}
	if (m->cfg.install == INSTALL_LEAVING) {
		m->phase = PHASE_BACK;
		return;
	}
	if (up >= MIN_MS && !m->checked_id) {
		m->checked_id = 1;
		if (!m->port.identity_ok(m->port.ctx)) {
			mfw_trial_leave(m, EVENT_IDENT);
			return;
		}
	}
	if (up >= TRIAL_MIN / 2 && !m->second_half) { /* late failures: the evidence must be there again */
		m->second_half = 1;
		m->proofs = 0;
		m->probe_at = m->now;
	}
	if (up >= TRIAL_MIN && !(MESHFW_EV_ALL & ~(m->proofs | m->cfg.waive)) &&
	    m->port.identity_ok(m->port.ctx)) {
		if (mfw_trial_confirm(m)) {
			m->retry_at = m->now + MIN_MS;
		}
		return;
	}
	if (up >= TRIAL_MAX) {
		mfw_trial_leave(m, EVENT_HEALTH);
		return;
	}
	if ((MESHFW_EV_ALL & ~m->proofs) && m->now >= m->probe_at) {
		m->probe_at = m->now + 30 * MIN_MS;
		m->port.probe(m->port.ctx, MESHFW_EV_ALL & ~(uint32_t)m->proofs);
	}
	wake_at(m, m->probe_at > m->now ? m->probe_at : m->now + 30 * MIN_MS);
	wake_at(m, m->boot + (up < MIN_MS          ? MIN_MS
			      : up < TRIAL_MIN / 2 ? TRIAL_MIN / 2
			      : up < TRIAL_MIN     ? TRIAL_MIN
						   : TRIAL_MAX));
}

/* Asking the neighbours and taking the baseline */
void mfw_ask_tick(struct meshfw *m)
{
	uint8_t miss = MESHFW_EV_ALL & ~m->proofs;

	if (m->now >= m->ask_end) {
		m->phase = PHASE_NONE;
		m->note = "channel never free";
		return;
	}
	if (miss && m->now >= m->probe_at && m->now < m->base_end) {
		m->probe_at = m->now + MIN_MS;
		m->port.probe(m->port.ctx, miss);
	}
	if (!m->object_end || m->now < m->object_end || (miss && m->now < m->base_end)) {
		wake_at(m, m->now + 1000);
		return;
	}
	if (miss == MESHFW_EV_ALL && !m->install_force) {
		m->phase = PHASE_NONE;
		m->note = "nobody heard on the old firmware";
		return;
	}
	if (miss && uptime(m) < TRIAL_MIN && !m->install_force) {
		m->phase = PHASE_NONE; /* too early to call it impossible here; mfw_auto_tick() tries again */
		m->note = miss & MESHFW_EV_FLOOD ? "nobody repeated our floods yet"
						 : "the radio check is not complete yet";
		return;
	}
	/* What did not work before the update is not asked of it afterwards. */
	m->cfg.waive = miss;
	m->phase = PHASE_VERIFY;
}

/* Why the checked image is not installed now; NULL if nothing is in the way */
const char *mfw_install_refusal(struct meshfw *m, bool lowbat, bool force)
{
	uint32_t mv = m->port.battery_mv(m->port.ctx);

	if (m->port.preflight(m->port.ctx)) {
		return "the loader or bootloader here cannot take an update";
	}
	if (force) {
		return NULL;
	}
	if (mfw_version_refused(m, m->manifest.version)) {
		return "it failed its health check here; add force to insist";
	}
	if (mfw_neighbour_busy(m)) {
		return "a neighbour is installing or in a trial; wait, or add force";
	}
	if (mv && mv < LOW_MV && !lowbat) {
		return "the battery is low; wait for sun, or add lowbat";
	}
	return NULL;
}

void mfw_install_start(struct meshfw *m, bool force)
{
	m->phase = PHASE_ASK;
	m->install_force = force;
	m->note = NULL;
	m->object_end = 0;
	m->base_end = m->now + BASELINE_MS;
	m->ask_end = m->now + ASK_LIMIT_MS;
	m->probe_at = m->now;
	mfw_hello_soon(m, FLAG_ASK, random_in(m, 0, 3000));
}

/* Once ordered with fw update or fw install, it tries again later when something is in the way. */
void mfw_auto_tick(struct meshfw *m)
{
	if (!m->cfg.auto_install || m->trial || m->phase || paused(m) || m->image != IMAGE_READY ||
	    m->package != PKG_FULL || !mfw_goal_here(m)) {
		return;
	}
	if (m->now >= m->auto_at) {
		const char *why = mfw_install_refusal(m, false, m->cfg.force);

		m->auto_at = m->now + AUTO_RETRY_MS +
			     random_in(m, 0, (uint32_t)MIN_MS * 10); /* two nodes must not stay in step */
		if (!why) {
			mfw_install_start(m, m->cfg.force);
			return;
		}
		m->note = why;
	}
	wake_at(m, m->auto_at);
}

void mfw_restart_soon(struct meshfw *m)
{
	m->phase = PHASE_RESET;
	m->port.reset(m->port.ctx, 3000);
}

/* F11, P2-6: every check again, identity saved, our record first, then the loader's */
void mfw_arm_prepare(struct meshfw *m)
{
	const char *bad = NULL;

	if (mfw_package_admit(m, &m->manifest) || !mfw_goal_here(m)) {
		bad = "package no longer acceptable";
	} else if (m->port.preflight(m->port.ctx)) {
		bad = "loader or bootloader not fit";
	} else if (m->port.save_critical(m->port.ctx, m->manifest.settings)) {
		bad = "could not save the identity";
	}
	if (!bad) {
		m->cfg.install = INSTALL_ARMED;
		m->cfg.from = m->version;
		m->cfg.from_settings = m->settings;
		m->cfg.to = m->manifest.version;
		if (mfw_cfg_save(m)) {
			bad = "could not write the record";
		}
	}
	if (bad) {
		m->cfg.install = INSTALL_NONE;
		m->note = bad;
		m->phase = PHASE_NONE;
		return;
	}
	m->phase = PHASE_ARM;
	mfw_job_start(m, JOB_ARM);
}

/* What the last install left behind */
void mfw_boot_check(struct meshfw *m, enum meshfw_boot b)
{
	uint8_t inst = m->cfg.install;

	m->trial = b == MESHFW_BOOT_TRIAL;
	if (m->trial) {
		m->cfg.back_to = 0;
		if (inst == INSTALL_ARMED) {
			mfw_log_event(m, EVENT_TRIAL, m->version);
		} else if (inst != INSTALL_BACK) {
			m->cfg.waive = 0;
		}
		return;
	}
	if (inst == INSTALL_NONE) {
		return;
	}
	if (inst != INSTALL_LEAVING && m->version == m->cfg.to) { /* confirmed, but the record lost power */
		m->cfg.back_to = m->cfg.from;
		m->cfg.back_settings = m->cfg.from_settings;
	} else if (b == MESHFW_BOOT_REVERTED) {
		m->cfg.back_to = 0;
		if (inst != INSTALL_LEAVING) {
			mfw_log_event(
				m, EVENT_STARTS,
				m->cfg.to); /* crash, hang or power: never held against the release (P2-10) */
			m->note = "last install went back: restarted without a verdict";
		}
	} else if (inst == INSTALL_BACK && m->version == m->cfg.from && m->cfg.back_to) {
		m->phase = PHASE_BACK; /* power failed before the job was filed: the owner's order still
					  stands */
		return;
	} else {
		mfw_log_event(m, EVENT_NOTRUN, m->cfg.to);
		m->note = "the install did not start; type it again";
	}
	m->cfg.install = INSTALL_NONE;
}
