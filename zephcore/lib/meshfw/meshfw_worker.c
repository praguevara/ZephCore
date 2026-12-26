/* SPDX-License-Identifier: MIT */
/* The jobs of the worker thread: flash work and hashing, at most one page per call except for the rebuild. */
#include "meshfw_priv.h"

void mfw_job_start(struct meshfw *m, uint8_t job)
{
	m->step = m->match = 0;
	m->abort = 0;
	m->job_rc = 0;
	m->job_done = 0;
	m->job = job;
	m->port.wake_worker(m->port.ctx);
}

static int erase_used(struct meshfw *m, enum meshfw_area a, uint32_t off, uint8_t *buf)
{
	if (area_read(m, a, off, buf, PAGE)) {
		return -1;
	}
	return mfw_is_blank(buf, PAGE) ? 0 : area_erase(m, a, off);
}

/* New package: void the old one first, clear the pages it needs, write the manifest last. */
static int step_wipe(struct meshfw *m, uint8_t *buf)
{
	uint32_t pages = (m->pieces + PER_PAGE - 1) / PER_PAGE;

	if (m->step == 0) {
		m->step = 1;
		return area_erase(m, MESHFW_STORE, 0) ? -1 : 1;
	}
	if (m->step <= pages) {
		return erase_used(m, MESHFW_STORE, m->step++ * PAGE, buf) ? -1 : 1;
	}
	memset(buf, 0xff, PKG_HDR);
	wr32(buf, PKG_MAGIC);
	wr32(buf + 4, m->raw_len);
	memcpy(buf + 8, m->raw, m->raw_len);
	wr32(buf + PKG_HDR - 4, mfw_crc32(buf, PKG_HDR - 4));
	return mfw_put_flash(m, MESHFW_STORE, 0, buf, PKG_HDR);
}

/* One page: find the good pieces; if anything else is there, keep only the good ones (F3). Tag pages come
 * first. */
static int step_scan(struct meshfw *m, uint8_t *buf)
{
	uint32_t first = m->step * PER_PAGE, last = min32(first + PER_PAGE, m->pieces),
		 off = (m->step + 1) * PAGE;
	bool bad = false;

	if (first >= m->pieces) {
		return 0;
	}
	if (area_read(m, MESHFW_STORE, off, buf, PAGE)) {
		return -1;
	}
	for (uint32_t i = first; i < last; i++) {
		const uint8_t *d = buf + (i - first) * ZOTA_CHUNK;
		int ok = mfw_piece_ok(m, i, d);

		mfw_have_set(m, i, ok == 1);
		bad |= ok == 0 && !mfw_is_blank(d, mfw_place_len(m, i));
	}
	if (bad && !m->trial) {
		if (area_erase(m, MESHFW_STORE, off)) {
			return -1;
		}
		for (uint32_t i = first; i < last; i++) {
			uint32_t at = (i - first) * ZOTA_CHUNK;

			if (mfw_piece_here(m, i) &&
			    mfw_put_flash(m, MESHFW_STORE, off + at, buf + at, ZOTA_CHUNK)) {
				mfw_have_set(m, i, 0);
			}
		}
	}
	m->step++;
	return 1;
}

static int patch_rd(void *ctx, uint32_t off, void *buf, uint32_t n)
{
	struct meshfw *m = ctx;
	uint8_t *b = buf;

	while (n) {
		uint32_t k = min32(n, ZOTA_CHUNK - off % ZOTA_CHUNK);

		if (mfw_store_rd(m, 0, off, b, k)) {
			return -1;
		}
		off += k;
		b += k;
		n -= k;
	}
	return 0;
}

static int old_rd(void *ctx, uint32_t off, void *b, uint32_t n)
{
	struct meshfw *m = ctx;

	return m->abort ? -1 : area_read(m, MESHFW_RUNNING, off, b, n);
}

static int new_rd(void *ctx, uint32_t off, void *b, uint32_t n)
{
	struct meshfw *m = ctx;

	return area_read(m, MESHFW_STAGE, off, b, n);
}

static int new_wr(void *ctx, uint32_t off, const void *b, uint32_t n)
{
	struct meshfw *m = ctx;
	uint32_t w[MDZ_PAGE / 4];

	if (m->abort || (off % PAGE == 0 && area_erase(m, MESHFW_STAGE, off))) {
		return -1;
	}
	memset(w, 0xff, sizeof(w));
	memcpy(w, b, n);
	return area_write(m, MESHFW_STAGE, off, w, (n + 3) & ~3u);
}

static int step_build(struct meshfw *m, struct mdz_state *s)
{
	const struct mdz_io io = {m, patch_rd, old_rd, new_rd, new_wr, NULL};
	int r = mdz_apply(s, &io, m->manifest.patch_size, m->port.running_len(m->port.ctx),
			  m->manifest.image_size);

	return m->abort                                       ? JOB_E_ABORT
	       : r == MDZ_E_IO                                ? JOB_E_HASH
	       : r || s->in.new_len != m->manifest.image_size ? JOB_E_PATCH
							      : 0;
}

/* P2-14: both images start with the same code at their reset vector, inside the image, at the patch's link
 * address */
#define MCUBOOT_MAGIC 0x96F3B83Du /* first word of an image for MCUboot */

static int vector_ok(struct meshfw *m)
{
	const struct mdz_io io = {m, patch_rd, old_rd, new_rd, NULL, NULL};
	struct mdz_info in;
	uint8_t v[2][8], code[2][6];
	uint32_t len[2] = {m->port.running_len(m->port.ctx), m->manifest.image_size};

	if (mdz_info(&io, m->manifest.patch_size, &in) || old_rd(m, 0, v[0], 8) || new_rd(m, 0, v[1], 8)) {
		return 0;
	}
	if (rd32(v[0]) == MCUBOOT_MAGIC && rd32(v[1]) == MCUBOOT_MAGIC) {
		return 1; /* MCUboot looks at its images itself */
	}
	for (int i = 0; i < 2; i++) {
		uint32_t pc = rd32(v[i] + 4), at = pc - 1 - in.base;

		if (!(pc & 1) || at >= len[i] - 6 || rd32(v[i]) - in.ram - 1 >= in.ram_len ||
		    (i ? new_rd : old_rd)(m, at, code[i], 6)) {
			return 0;
		}
	}
	return !memcmp(code[0], code[1], 6);
}

/* F4, F11: hash what is in flash; look for the product string on the way */
static int step_verify(struct meshfw *m, uint8_t *buf)
{
	uint32_t len = m->manifest.image_size, plen = (uint32_t)strlen(m->product) + 1, keep = plen - 1;
	uint32_t off = m->step * PAGE, n;
	uint8_t h[32];

	if (off < len) {
		uint32_t back = min32(off, keep);

		n = min32(len - off, PAGE);
		if (area_read(m, MESHFW_STAGE, off - back, buf, n + back)) {
			return JOB_E_HASH;
		}
		if (off == 0) {
			zota_sha256_init(&m->sha);
		}
		zota_sha256_update(&m->sha, buf + back, n);
		for (uint32_t i = 0; !m->match && i + plen <= n + back; i++) {
			m->match = buf[i] == (uint8_t)m->product[0] && !memcmp(buf + i, m->product, plen);
		}
		m->step++;
		return 1;
	}
	zota_sha256_final(&m->sha, h);
	return memcmp(h, m->manifest.to, 32) ? JOB_E_HASH
	       : !vector_ok(m)               ? JOB_E_VECTOR
	       : !m->match                   ? JOB_E_PRODUCT
					     : 0;
}

static int step_self(struct meshfw *m, uint8_t *buf)
{
	uint32_t len = m->port.running_len(m->port.ctx), off = m->step * PAGE;

	if (off == 0) {
		zota_sha256_init(&m->sha);
	}
	if (off < len) {
		uint32_t n = min32(len - off, PAGE);

		if (area_read(m, MESHFW_RUNNING, off, buf, n)) {
			return -1;
		}
		zota_sha256_update(&m->sha, buf, n);
		m->step++;
		return 1;
	}
	zota_sha256_final(&m->sha, m->image_sha);
	return 0;
}

bool meshfw_work(struct meshfw *m, void *scratch)
{
	int r = -1;

	if (m->job == JOB_NONE || m->job_done) {
		return false;
	}
	if (m->abort) {
		r = JOB_E_ABORT;
	} else {
		switch (m->job) {
		case JOB_SELF:
			r = step_self(m, scratch);
			break;
		case JOB_WIPE:
			r = step_wipe(m, scratch);
			break;
		case JOB_DROP:
			r = area_erase(m, MESHFW_STORE, 0);
			break;
		case JOB_SCAN:
			r = step_scan(m, scratch);
			break;
		case JOB_BUILD:
			r = step_build(m, scratch);
			break;
		case JOB_VERIFY:
			r = step_verify(m, scratch);
			break;
		case JOB_ARM:
			r = m->port.arm(m->port.ctx, m->manifest.image_size, m->manifest.to);
			break;
		case JOB_BACK:
			r = m->port.go_back(m->port.ctx);
			break;
		case JOB_SPARE:
			r = area_erase(m, MESHFW_STATE, (m->rec_page ^ 1u) * PAGE);
			break;
		default:
			break;
		}
	}
	if (r > 0) {
		return true;
	}
	m->job_rc = r;
	m->job_done = 1;
	return false;
}
