/* SPDX-License-Identifier: MIT */
/* fw load: a package typed in over USB, any number of bytes per line. */
#include "meshfw_priv.h"

enum load_step {
	LOAD_MORE, /* go on with the next byte */
	LOAD_WAIT, /* stop here; the reply says where to go on */
	LOAD_REPLIED,
	LOAD_BAD,
};

/* The first byte of the file: the length of the manifest */
static enum load_step load_length(struct meshfw *m, uint8_t len)
{
	if (m->job || m->drop_pending || m->package == PKG_WIPE || m->package == PKG_SCAN) {
		return LOAD_WAIT;
	}
	m->raw_len = len;
	m->load_off = 1;
	if (len > ZOTA_MANIFEST_MAX || len < ZOTA_FIXED + ZOTA_TAG + ZOTA_TRAILER) {
		return LOAD_BAD;
	}
	m->offer_at = 0;
	memset(m->rounds, 0, sizeof(m->rounds));
	m->package = PKG_NONE; /* its manifest in RAM is being replaced; flash is untouched */
	return LOAD_MORE;
}

static enum load_step load_manifest(struct meshfw *m, char *r)
{
	struct zota_manifest n;
	uint8_t len = m->raw_len;
	zota_err e = zota_parse(m->load_buf, len, &n);

	e = e ? e : mfw_package_fits(m, &n);
	e = e ? e : mfw_package_signed(m, m->load_buf, len);
	mfw_package_load(m);
	if (e) {
		m->loading = 0;
		mfw_reply(m, r, "refused, %s", mfw_refusal(e));
		return LOAD_REPLIED;
	}
	if (m->package == PKG_NONE || m->raw_len != len || memcmp(m->raw, m->load_buf, len) != 0) {
		mfw_package_adopt(m, m->load_buf, len, &n, 1);
	} else if (!m->cfg.loaded) {
		m->cfg.loaded = 1;
		mfw_cfg_save(m);
	}
	wake_at(m, m->now);
	return LOAD_WAIT; /* the worker clears or scans the store first */
}

static enum load_step load_piece(struct meshfw *m, uint32_t len, char *r)
{
	if (!mfw_piece_here(m, m->load_place)) {
		zota_err e = mfw_piece_put(m, m->load_place, m->load_buf, len);

		if (e == ZOTA_E_IO) { /* clear the page, then the same piece again */
			m->store_dirty = 0;
			m->package = PKG_SCAN;
			m->loading = 0;
			mfw_reply(m, r, "refused, flash page being cleaned; start again");
			return LOAD_REPLIED;
		}
		if (e) {
			return LOAD_BAD;
		}
	}
	if (++m->load_place < m->pieces) {
		return LOAD_MORE;
	}
	m->loading = 0;
	mfw_reply(m, r, "loaded %s, %u pieces, for %s. Next: fw get %s on the target",
		  mfw_ver_text(m->manifest.version), m->pieces,
		  mfw_for_this_build(m) ? "this build" : "another build", mfw_ver_text(m->manifest.version));
	return LOAD_REPLIED;
}

static enum load_step load_byte(struct meshfw *m, uint8_t x, char *r)
{
	uint32_t hdr = 1u + m->raw_len, need;

	if (m->load_off == 0) {
		return load_length(m, x);
	}
	if (m->load_off >= hdr && m->package != PKG_PART && m->package != PKG_FULL) {
		return LOAD_WAIT;
	}
	need = m->load_off < hdr ? m->raw_len : mfw_place_len(m, m->load_place);
	m->load_buf[m->load_fill++] = x;
	m->load_off++;
	if (m->load_fill < need) {
		return LOAD_MORE;
	}
	m->load_fill = 0;
	return m->load_off <= hdr ? load_manifest(m, r) : load_piece(m, need, r);
}

void mfw_cmd_load(struct meshfw *m, const char *a, bool usb, char *r)
{
	enum load_step step = LOAD_MORE;
	uint32_t off;

	if (!usb) {
		mfw_reply(m, r, "refused, only over USB");
		return;
	}
	if (!m->enrolled || m->trial || m->phase || m->cfg.goal || !m->image_sha_ok) {
		mfw_reply(m, r, "refused, %s",
			  !m->enrolled  ? "no loader here"
			  : m->cfg.goal ? "fw drop first"
					: "not now");
		return;
	}
	if (!mfw_take_number(&a, 0xffffff, &off) || *a++ != ' ') {
		mfw_reply(m, r, "use fw load <offset> <hex>");
		return;
	}
	if (off == 0) {
		m->loading = 1;
		m->load_off = m->load_fill = m->load_place = 0;
	}
	m->load_end = m->now + 10 * MIN_MS;
	for (; step == LOAD_MORE && *a && m->loading && off == m->load_off; off++, a += 2) {
		int x = mfw_hex2(a);

		if (x < 0) {
			mfw_reply(m, r, "at %u, not hex", (unsigned)m->load_off);
			return;
		}
		step = load_byte(m, (uint8_t)x, r);
	}
	if (step == LOAD_BAD) {
		m->loading = 0;
		mfw_package_load(m);
		mfw_reply(m, r, "refused, the file is damaged; start again");
	} else if (step != LOAD_REPLIED) {
		mfw_reply(m, r, "at %u", (unsigned)(m->loading ? m->load_off : 0));
	}
}
