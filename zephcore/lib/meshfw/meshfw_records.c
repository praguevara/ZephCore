/* SPDX-License-Identifier: MIT */
/* Records in STATE: two pages of 64-byte records; the newest valid one of each type counts.
 * The page record in slot 0 is written last, so a page is valid only when it holds a complete copy. Slot 1 is
 * used after a reset only: once it was started, slot 0 is known to be complete. */
#include "meshfw_priv.h"

#define SLOT 64u /* one record: type, version, 0, 0, 56 bytes, CRC-32 */
#define BODY 56u

_Static_assert(sizeof(struct cfg) <= BODY, "settings do not fit a record");
_Static_assert(sizeof(struct event) * EVENTS <= BODY, "log does not fit a record");

bool mfw_is_blank(const uint8_t *p, uint32_t n)
{
	while (n && *p == 0xff) {
		p++;
		n--;
	}
	return n == 0;
}

uint32_t mfw_crc32(const uint8_t *p, uint32_t n)
{
	uint32_t c = 0xffffffffu;

	while (n--) {
		c ^= *p++;
		for (int i = 0; i < 8; i++) {
			c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
		}
	}
	return ~c;
}

/* Write and read back. Also completes a half-written copy of the same bytes. */
int mfw_put_flash(struct meshfw *m, enum meshfw_area a, uint32_t off, const uint8_t *b, uint32_t n)
{
	uint8_t x[64];

	if (area_write(m, a, off, b, n)) {
		return -1;
	}
	for (uint32_t i = 0; i < n; i += sizeof(x)) {
		uint32_t k = min32(n - i, sizeof(x));

		if (area_read(m, a, off + i, x, k) || memcmp(x, b + i, k)) {
			return -1;
		}
	}
	return 0;
}

static int rec_write(struct meshfw *m, uint32_t page, uint32_t slot, uint8_t type, const void *body,
		     uint32_t n)
{
	uint8_t r[SLOT] = {type, 1};

	memcpy(r + 4, body, n);
	wr32(r + 4 + BODY, mfw_crc32(r, 4 + BODY));
	return mfw_put_flash(m, MESHFW_STATE, page * PAGE + slot * SLOT, r, SLOT);
}

static bool rec_read(struct meshfw *m, uint32_t page, uint32_t slot, uint8_t r[SLOT])
{
	return !area_read(m, MESHFW_STATE, page * PAGE + slot * SLOT, r, SLOT) &&
	       rd32(r + 4 + BODY) == mfw_crc32(r, 4 + BODY) && r[1] == 1;
}

static const void *rec_body(const struct meshfw *m, uint8_t type, uint32_t *n)
{
	switch (type) {
	case REC_CFG:
		*n = sizeof(m->cfg);
		return &m->cfg;
	case REC_LOG:
		*n = sizeof(m->events);
		return m->events;
	default:
		*n = 33;
		return m->key[type - REC_KEY0];
	}
}

static int rec_compact(struct meshfw *m)
{
	uint8_t to = m->rec_page ^ 1, slot = 2;
	uint32_t n, seq = m->rec_seq + 1;

	if (m->job == JOB_SPARE && !m->job_done) {
		return -1;
	}
	if (!m->rec_spare_ok && area_erase(m, MESHFW_STATE, to * PAGE)) {
		return -1;
	}
	m->rec_spare_ok = 0;
	for (uint8_t t = REC_CFG; t <= REC_KEY1; t++) {
		const void *b = rec_body(m, t, &n);

		if (rec_write(m, to, slot++, t, b, n)) {
			return -1;
		}
	}
	if (rec_write(m, to, 0, REC_PAGE, &seq, 4)) {
		return -1;
	}
	m->rec_page = to;
	m->rec_next = slot;
	m->rec_seq = seq;
	return 0;
}

/* The second try writes to the same page after erasing it again. */
static int rec_compact_twice(struct meshfw *m)
{
	return rec_compact(m) ? rec_compact(m) : 0;
}

int mfw_rec_save(struct meshfw *m, uint8_t type)
{
	uint32_t n;
	const void *b = rec_body(m, type, &n);

	while (m->rec_next < PAGE / SLOT) {
		if (!rec_write(m, m->rec_page, m->rec_next++, type, b, n)) {
			return 0;
		}
	}
	if (!rec_compact_twice(m)) {
		return 0;
	}
	m->cfg_dirty = 1;
	wake_at(m, m->now + 1000);
	return -1;
}

int mfw_cfg_save(struct meshfw *m)
{
	return mfw_rec_save(m, REC_CFG);
}

void mfw_log_event(struct meshfw *m, uint8_t code, uint32_t ver)
{
	memmove(m->events + 1, m->events, sizeof(m->events) - sizeof(m->events[0]));
	m->events[0].ver = ver;
	m->events[0].hours = (uint16_t)min32((uint32_t)(uptime(m) / HOUR), 65535);
	m->events[0].boot = (uint8_t)m->cfg.boots;
	m->events[0].code = code;
	mfw_rec_save(m, REC_LOG);
}

int mfw_rec_load(struct meshfw *m)
{
	uint8_t r[SLOT];
	uint32_t seq[2], last = 1;
	bool ok[2], other_blank = true;

	for (uint32_t p = 0; p < 2; p++) {
		ok[p] = rec_read(m, p, 0, r) && r[0] == REC_PAGE;
		seq[p] = rd32(r + 4);
	}
	m->cfg.share = 1;
	m->cfg.duty = DUTY_DEFAULT;
	if (!ok[0] && !ok[1]) {
		m->cfg.node_id = m->port.rand32(m->port.ctx) | 1;
		m->rec_page = 1;
		return rec_compact_twice(m);
	}
	m->rec_page = ok[1] && (!ok[0] || (int32_t)(seq[1] - seq[0]) > 0);
	m->rec_seq = seq[m->rec_page];
	for (uint32_t s = 0; s < PAGE / SLOT; s++) {
		if (area_read(m, MESHFW_STATE, (m->rec_page ^ 1u) * PAGE + s * SLOT, r, SLOT) ||
		    !mfw_is_blank(r, SLOT)) {
			other_blank = false;
		}
	}
	m->rec_spare_ok = other_blank;
	if (!other_blank && !area_read(m, MESHFW_STATE, m->rec_page * PAGE + SLOT, r, SLOT) &&
	    mfw_is_blank(r, SLOT)) {
		uint32_t q = m->rec_seq; /* slot 0 may be a write that lost power: complete it before the old
					    page goes */

		rec_write(m, m->rec_page, 0, REC_PAGE, &q, 4);
		rec_write(m, m->rec_page, 1, REC_PAGE, &q, 4);
	}
	for (uint32_t s = 2; s < PAGE / SLOT; s++) {
		bool good = rec_read(m, m->rec_page, s, r);

		if (!mfw_is_blank(r, SLOT)) {
			last = s;
		}
		if (!good) {
			continue;
		}
		if (r[0] == REC_CFG) {
			memcpy(&m->cfg, r + 4, sizeof(m->cfg));
		} else if (r[0] == REC_LOG) {
			memcpy(m->events, r + 4, sizeof(m->events));
		} else if (r[0] == REC_KEY0 || r[0] == REC_KEY1) {
			memcpy(m->key[r[0] - REC_KEY0], r + 4, 33);
		}
	}
	m->rec_next = (uint8_t)(last + 2); /* the next slot may have been touched by a lost write */
	return 0;
}
