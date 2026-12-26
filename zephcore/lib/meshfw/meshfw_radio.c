/* SPDX-License-Identifier: MIT */
/* One frame on the air: the 1 % budget, quiet channel, routes, and which neighbours are busy. */
#include "meshfw_priv.h"

#define GAP_MS 300u /* after a frame, so that others get their turn at a high duty */

const struct meshfw_path MFW_ZERO_HOP;

/* Neighbour id is busy for ms more; 0 = no longer */
void mfw_neighbour_set(struct meshfw *m, uint32_t id, uint64_t ms)
{
	unsigned at = 0;

	for (unsigned i = 0; i < NEIGHBOURS; i++) {
		if (m->neighbours[i].until && m->neighbours[i].id == id) {
			at = i;
			break;
		}
		if (m->neighbours[i].until < m->neighbours[at].until) {
			at = i;
		}
	}
	if (ms) {
		if (m->neighbours[at].id != id || m->neighbours[at].until < m->now + ms) {
			m->neighbours[at].id = id;
			m->neighbours[at].until = m->now + ms;
		}
	} else if (m->neighbours[at].id == id) {
		m->neighbours[at].until = 0;
	}
}

uint32_t mfw_neighbour_busy(const struct meshfw *m)
{
	for (unsigned i = 0; i < NEIGHBOURS; i++) {
		if (m->neighbours[i].until > m->now) {
			return m->neighbours[i].id;
		}
	}
	return 0;
}

/* air time of the last 60 minutes; the ring holds 61 so that it never counts less */
uint32_t mfw_air_used(struct meshfw *m)
{
	uint32_t now = (uint32_t)(uptime(m) / MIN_MS), sum = 0;

	if (now - m->air_min > 61) {
		m->air_min = now - 61;
	}
	while (m->air_min < now) {
		m->air_ms[++m->air_min % 61] = 0;
	}
	for (unsigned i = 0; i < 61; i++) {
		sum += m->air_ms[i];
	}
	return sum;
}

/* What a frame costs the channel: once here and once at every repeater of its route */
uint32_t mfw_air_cost(const struct meshfw *m, uint32_t n, const struct meshfw_path *to)
{
	return m->port.airtime(m->port.ctx, n + (uint32_t)to->count * to->hash_size) * (to->count + 1u);
}

/* 1 sent, 0 not now (wake is set) */
int mfw_transmit(struct meshfw *m, uint8_t *f, uint32_t n, const struct meshfw_path *to)
{
	uint32_t air = mfw_air_cost(m, n, to), used = mfw_air_used(m);
	uint64_t up = uptime(m), limit = (up < HOUR ? up : HOUR) * m->cfg.duty / 1000;

	if (m->now < m->clear_at) { /* the last frame, or its copies on a route, may still be on the air */
		wake_at(m, m->clear_at);
		return 0;
	}

	if (!m->port.idle(m->port.ctx)) { /* listening before talking is the radio's job, for every packet */
		wake_at(m, m->now + random_in(m, 100, 500));
		return 0;
	}
	/* a long route at a low duty can cost more than an hour's share: then one frame, and a longer rest */
	if (used + air > limit && !(!used && m->now >= m->free_at && up * m->cfg.duty / 1000 >= air)) {
		uint64_t need = (uint64_t)(used + air) * 1000 / m->cfg.duty;

		wake_at(m, up < need && need < 100 * HOUR && !used ? m->boot + need + 1 : m->now + 10000);
		return 0;
	}
	f[1] = ++m->frame_ctr; /* F24 */
	if (m->port.send(m->port.ctx, f, n, to->count ? to : NULL)) {
		wake_at(m, m->now + 5000);
		return 0;
	}
	m->air_ms[m->air_min % 61] = (uint16_t)min32(m->air_ms[m->air_min % 61] + air, 65535);
	m->free_at = m->now + (uint64_t)air * 1000 / m->cfg.duty;
	m->clear_at = m->now + (to->count ? 2 * air + (to->count + 1u) * 1000
					  : air + random_in(m, GAP_MS, 3 * GAP_MS));
	wake_at(m, m->clear_at);
	return 1;
}

/* path as in MeshCore: one byte (hash size - 1) << 6 | count, then the hashes */
uint32_t mfw_path_put(uint8_t *f, const struct meshfw_path *p, bool turn)
{
	uint32_t z = p->hash_size;

	f[0] = p->count ? (uint8_t)((z - 1) << 6 | p->count) : 0;
	for (uint32_t i = 0; i < p->count; i++) {
		memcpy(f + 1 + i * z, p->hash + (turn ? p->count - 1 - i : i) * z, z);
	}
	return 1 + p->count * z;
}

/* bytes used, 0 if not valid */
uint32_t mfw_path_get(const uint8_t *f, uint32_t len, struct meshfw_path *p)
{
	uint32_t count = f[0] & 63, z = (f[0] >> 6) + 1u, n = count * z;

	memset(p, 0, sizeof(*p));
	if (z > 2 || n > MESHFW_PATH || 1 + n > len || (!count && f[0])) {
		return 0;
	}
	p->count = (uint8_t)count;
	p->hash_size = count ? (uint8_t)z : 0;
	memcpy(p->hash, f + 1, n);
	return 1 + n;
}

uint8_t mfw_my_flags(const struct meshfw *m)
{
	return m->trial ? FLAG_TRIAL : 0;
}

void mfw_hello_soon(struct meshfw *m, uint8_t flags, uint32_t wait)
{
	m->hello_flags = flags;
	m->hello_at = m->now + wait;
	m->hellos = flags & FLAG_ASK ? 2 : flags & FLAG_END ? 3 : 1;
	wake_at(m, m->hello_at);
}
