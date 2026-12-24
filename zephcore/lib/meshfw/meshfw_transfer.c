/* SPDX-License-Identifier: MIT */
/* Asking for a package, offering it, sending and receiving its pieces. Frames: PROTOCOL.md. */
#include "meshfw_priv.h"

#define COLLECT_MS  10000u /* a holder waits this long for more WANTs */
#define OBJECT_MS   30000u /* an installer waits this long for objections */
#define ASKED_MS    (20 * MIN_MS)
#define SIG_WAIT_MS 10000u /* between two signature checks */
#define DAY_LOADS   20u    /* whole packages sent per day, whoever asks */
#define QUERY_TRIES 150u   /* then only every 6 h */

enum { FRAME_QUERY = 0xD1, FRAME_OFFER, FRAME_WANT, FRAME_PIECE, FRAME_HELLO };
_Static_assert(ROUNDS == 2, "want_from_me() and meshfw_tick() know two");
/* bytes before the payload; QUERY and WANT: plus the way back */
enum { HDR_QUERY = 20, HDR_OFFER = 7, HDR_WANT = 16, HDR_PIECE = 8, HDR_HELLO = 7 };

static bool can_serve(const struct meshfw *m)
{
	return m->package == PKG_FULL && m->cfg.share && m->enrolled && !paused(m) &&
	       !mfw_version_refused(m, m->manifest.version);
}

static void day_roll(struct meshfw *m)
{
	if (m->now >= m->day_end) {
		m->day_end = m->now + 24 * HOUR;
		m->sent_day = 0;
	}
}

/* tag pages first, then chunks from the cursor on, then from the start */
static uint32_t next_piece(const struct meshfw *m, const struct round *d)
{
	uint32_t t = mfw_tag_pieces(m);

	for (uint32_t i = 0; i < t; i++) {
		if (getb(d->wanted, i)) {
			return i;
		}
	}
	for (uint32_t k = 0, i = d->cursor > t ? d->cursor : t; k < m->pieces; k++, i++) {
		if (i >= m->pieces) {
			i = t;
		}
		if (getb(d->wanted, i)) {
			return i;
		}
	}
	return MAXP;
}

static uint32_t missing_pieces(const struct meshfw *m, uint8_t *bits)
{
	uint32_t top = 0;

	for (uint32_t i = 0; i < m->pieces; i++) {
		if (!mfw_piece_here(m, i)) {
			setb(bits, i);
			top = i / 8 + 1;
		}
	}
	return top;
}

/* how long to wait for the next piece */
static void deadline_set(struct meshfw *m)
{
	/* no piece heard yet: assume a holder that keeps to 1 % over the same route */
	uint64_t t = m->piece_gap ? min32(m->pieces - m->pieces_here + 1u, 4) * (uint64_t)m->piece_gap
				  : 250ull * mfw_air_cost(m, MESHFW_MAX_FRAME, &m->cfg.route);
	uint32_t least = (m->piece_gap ? 1 : 5) * MIN_MS;

	m->deadline = m->now + COLLECT_MS + (t > least ? t : least) * (min32(m->silent_waits, 2) + 1);
}

/* A WANT is out: ours, or one that covers ours */
static void want_sent(struct meshfw *m)
{
	m->want_at = 0;
	m->last_want = m->now;
	deadline_set(m);
}

static void send_hello(struct meshfw *m)
{
	uint8_t f[HDR_HELLO] = {FRAME_HELLO, 0, m->hello_flags};

	wr32(f + 3, m->cfg.node_id);
	if (!mfw_transmit(m, f, HDR_HELLO, &MFW_ZERO_HOP)) {
		return;
	}
	if (--m->hellos) {
		m->hello_at = m->now + random_in(m, 6000, 12000);
	} else if (m->trial) { /* again and again: whoever missed one, or the end, is right within three hours
				*/
		m->hello_flags = FLAG_TRIAL;
		m->hellos = 1;
		m->hello_at = m->now + HOUR - random_in(m, 0, 10 * MIN_MS);
	} else {
		m->hello_at = 0;
	}
	if (m->phase == PHASE_ASK && !m->object_end) {
		m->object_end = m->now + OBJECT_MS;
	}
}

static void send_offer(struct meshfw *m)
{
	uint8_t f[HDR_OFFER + ZOTA_MANIFEST_MAX] = {FRAME_OFFER, 0, mfw_my_flags(m)};

	wr32(f + 3, m->cfg.node_id);
	memcpy(f + HDR_OFFER, m->raw, m->raw_len);
	if (mfw_transmit(m, f, HDR_OFFER + m->raw_len, &m->offer_to)) {
		m->offer_at = 0;
	}
}

/* Every 30 min for 3 days, then every 6 h */
static uint64_t query_wait(const struct meshfw *m)
{
	static const uint8_t first[] = {1, 2, 4, 8, 15};
	uint32_t min = 360;

	if (m->query_tries < sizeof(first)) {
		min = first[m->query_tries];
	} else if (m->query_tries < QUERY_TRIES) {
		min = 30;
	}
	return min * MIN_MS;
}

static void send_query(struct meshfw *m)
{
	uint8_t f[MESHFW_MAX_FRAME] = {FRAME_QUERY, 0, mfw_my_flags(m)};
	uint32_t n;

	wr32(f + 3, m->cfg.node_id);
	memcpy(f + 7, m->product4, 4);
	memcpy(f + 11, m->image_sha, 4);
	wr32(f + 15, m->cfg.goal);
	n = HDR_QUERY - 1 + mfw_path_put(f + HDR_QUERY - 1, &m->cfg.route, true);
	if (!mfw_transmit(m, f, n, &m->cfg.route)) {
		return;
	}
	m->query_at = m->holder ? 0 : m->now + random_in(m, 0, 10000) + query_wait(m);
	if (m->query_tries < QUERY_TRIES) {
		m->query_tries++;
	}
}

static void send_want(struct meshfw *m)
{
	uint8_t f[MESHFW_MAX_FRAME] = {FRAME_WANT, 0, mfw_my_flags(m)};
	uint32_t at, n;

	memcpy(f + 3, m->package_id, 4);
	wr32(f + 7, m->holder);
	wr32(f + 11, m->cfg.node_id);
	at = HDR_WANT - 1 + mfw_path_put(f + HDR_WANT - 1, &m->cfg.route, true);
	n = missing_pieces(m, f + at);
	if (!n || mfw_transmit(m, f, at + n, &m->cfg.route)) {
		want_sent(m);
	}
}

/* A zero-hop round for most of the package: say it once more for listeners that have not asked. */
static bool offer_first(struct meshfw *m, const struct round *d)
{
	uint32_t count = 0;

	for (uint32_t k = 0; k < m->pieces; k++) {
		count += (uint32_t)getb(d->wanted, k);
	}
	if (d->to.count || count * 2 < m->pieces) {
		return false;
	}
	m->offer_to = MFW_ZERO_HOP;
	m->offer_at = m->now;
	wake_at(m, m->now + 100);
	return true;
}

static void send_piece(struct meshfw *m)
{
	uint8_t f[MESHFW_MAX_FRAME] = {FRAME_PIECE};
	struct round *d = &m->rounds[m->round_at];
	uint32_t n, at;

	if (d->state == ROUND_OFF) {
		m->round_at = (uint8_t)((m->round_at + 1) % ROUNDS);
		d = &m->rounds[m->round_at];
	}
	if (d->state == ROUND_OFF || m->now < m->piece_at) {
		return;
	}
	at = next_piece(m, d);
	day_roll(m);
	if (!can_serve(m) || at == MAXP || m->sent_day >= DAY_LOADS * m->pieces) {
		memset(d, 0, sizeof(*d));
		wake_at(m, m->now + 100);
		return;
	}
	if (d->state == ROUND_NEW) {
		d->state = ROUND_RUNNING;
		if (offer_first(m, d)) {
			return;
		}
	}
	n = mfw_place_len(m, at);
	memcpy(f + 2, m->package_id, 4);
	f[6] = (uint8_t)at;
	f[7] = (uint8_t)(at >> 8);
	if (area_read(m, MESHFW_STORE, mfw_place_off(at), f + HDR_PIECE, n) ||
	    mfw_piece_ok(m, at, f + HDR_PIECE) != 1) {
		m->package = PKG_SCAN; /* it rotted here: look at everything again */
		wake_at(m, m->now + 100);
		return;
	}
	if (mfw_transmit(m, f, HDR_PIECE + n, &d->to)) {
		clrb(d->wanted, at);
		d->cursor = (uint16_t)(at + 1);
		m->sent_day++;
		m->piece_at = m->now + (uint64_t)mfw_air_cost(m, HDR_PIECE + n, &d->to) * 1000 / m->cfg.duty;
	}
}

/* Sends at most one frame. */
void mfw_radio_tick(struct meshfw *m)
{
	if (paused(m) || m->phase == PHASE_RESET) {
		return;
	}
	if (is_due(m, m->hello_at)) {
		send_hello(m);
		return;
	}
	if (m->offer_at && !can_serve(m)) {
		m->offer_at = 0;
	}
	if (is_due(m, m->offer_at)) {
		send_offer(m);
	} else if (is_due(m, m->query_at)) {
		send_query(m);
	} else if (is_due(m, m->want_at)) {
		send_want(m);
	} else {
		send_piece(m);
	}
}

void mfw_query_start(struct meshfw *m)
{
	m->query_tries = 0;
	m->query_at = m->now + random_in(m, 100, 1000);
	wake_at(m, m->query_at);
}

/* Somebody offers the package at hand: nothing to add, and a source for what is missing. */
static void offer_known(struct meshfw *m, uint32_t from)
{
	m->offer_at = 0;
	if (m->package != PKG_PART || !mfw_goal_here(m) || (m->holder && !m->silent_holder)) {
		return;
	}
	m->holder = from;
	m->query_at = 0;
	m->silent_waits = 0;
	m->silent_holder = 0;
	m->want_at = m->now + random_in(m, 500, 3000);
	wake_at(m, m->want_at);
}

/* Is there room and interest for package x? The signature is not checked yet. */
static bool offer_wanted(struct meshfw *m, const struct zota_manifest *x, bool asked)
{
	if (asked) { /* another package of the same release: finish the one at hand */
		return !(mfw_goal_here(m) && m->pieces_here);
	}
	if (m->cfg.goal || !m->cfg.share) {
		return false;
	}
	if (m->package == PKG_NONE) {
		return true;
	}
	return !m->cfg.loaded && !(mfw_for_this_build(m) && x->version <= m->manifest.version);
}

static void on_offer(struct meshfw *m, const uint8_t *f, uint32_t len)
{
	const uint8_t *raw = f + HDR_OFFER;
	uint32_t n = len - HDR_OFFER, from = rd32(f + 3);
	struct zota_manifest x;
	zota_err e;
	bool asked;

	if (m->package != PKG_NONE && n == m->raw_len && !memcmp(raw, m->raw, n)) {
		offer_known(m, from);
		return;
	}
	if (m->trial || m->phase || !m->image_sha_ok || !m->enrolled || m->loading || m->job ||
	    m->drop_pending || m->package == PKG_WIPE || zota_parse(raw, n, &x)) {
		return;
	}
	asked = m->cfg.goal && x.version == m->cfg.goal;
	if (!offer_wanted(m, &x, asked)) {
		return;
	}
	e = mfw_package_admit(m, &x);
	if (!e) {
		if (mfw_version_refused(m, x.version) ||
		    (m->last_sig && m->now - m->last_sig < SIG_WAIT_MS)) {
			return;
		}
		m->last_sig = m->now;
		e = mfw_package_signed(m, raw, n);
	}
	if (e) {
		m->note = asked ? mfw_refusal(e) : m->note;
		return;
	}
	if (asked && m->cfg.route.count && x.patch_size > ROUTE_BYTES && !m->cfg.force) {
		m->note = "is over 20 KB: too much for a route without force";
		return;
	}
	m->note = NULL;
	mfw_package_adopt(m, raw, n, &x, 0);
	if (asked) {
		m->holder = from;
		m->query_at = 0;
	}
}

/* The bitmap of a WANT: no more bytes than needed, no places that do not exist */
static bool bitmap_ok(const struct meshfw *m, const uint8_t *bits, uint32_t bytes)
{
	if (!bytes || !bits[bytes - 1] || bytes > (m->pieces + 7u) / 8) {
		return false;
	}
	for (uint32_t i = m->pieces; i < bytes * 8; i++) {
		if (getb(bits, i)) {
			return false;
		}
	}
	return true;
}

/* The round for this route, a new one if there is room, or NULL */
static struct round *round_for(struct meshfw *m, const struct meshfw_path *back)
{
	struct round *spare = NULL;

	for (unsigned i = ROUNDS; i-- > 0;) {
		if (m->rounds[i].state == ROUND_OFF) {
			spare = &m->rounds[i];
		} else if (!memcmp(&m->rounds[i].to, back, sizeof(*back))) {
			return &m->rounds[i];
		}
	}
	if (spare) {
		spare->state = ROUND_NEW;
		spare->to = *back;
	}
	return spare;
}

static void want_from_me(struct meshfw *m, const uint8_t *bits, uint32_t bytes,
			 const struct meshfw_path *back)
{
	bool idle = m->rounds[0].state == ROUND_OFF && m->rounds[1].state == ROUND_OFF;
	struct round *d = round_for(m, back);

	day_roll(m);
	if (!d || m->sent_day >= DAY_LOADS * m->pieces) {
		return;
	}
	for (uint32_t i = 0; i < bytes; i++) {
		d->wanted[i] |= bits[i];
	}
	if (idle && m->piece_at < m->now + COLLECT_MS) {
		m->piece_at = m->now + COLLECT_MS;
	}
	wake_at(m, m->piece_at);
}

/* Another node asks our holder: is everything that we miss in its question? */
static bool covered(const struct meshfw *m, const uint8_t *bits, uint32_t bytes)
{
	for (uint32_t i = 0; i < m->pieces; i++) {
		if (!mfw_piece_here(m, i) && (i >= bytes * 8 || !getb(bits, i))) {
			return false;
		}
	}
	return true;
}

static void on_want(struct meshfw *m, const uint8_t *f, uint32_t len, const struct meshfw_path *back,
		    uint32_t hdr)
{
	const uint8_t *bits = f + hdr;
	uint32_t bytes = len - hdr, holder = rd32(f + 7);

	if (m->package == PKG_NONE || memcmp(f + 3, m->package_id, 4) != 0 || !bitmap_ok(m, bits, bytes)) {
		return;
	}
	if (holder == m->cfg.node_id && can_serve(m)) {
		want_from_me(m, bits, bytes, back);
	} else if (m->package == PKG_PART && holder == m->holder && m->want_at &&
		   back->count == m->cfg.route.count && covered(m, bits, bytes)) {
		want_sent(m);
	}
}

static void on_piece(struct meshfw *m, const uint8_t *f, uint32_t len)
{
	uint32_t i = f[6] | (uint32_t)f[7] << 8;
	bool later = false;
	zota_err e;

	if (m->package != PKG_PART || memcmp(f + 2, m->package_id, 4) || i >= m->pieces ||
	    len - HDR_PIECE != mfw_place_len(m, i)) {
		return;
	}
	if (m->trial || m->phase) {
		return;
	}
	e = mfw_piece_put(m, i, f + HDR_PIECE, len - HDR_PIECE);
	if (e == ZOTA_E_TAG || e == ZOTA_E_DUP) {
		return; /* a piece we have is not compared with its tag: it proves nothing about its sender */
	}
	if (m->store_dirty) {
		m->store_dirty = 0;
		m->package = PKG_SCAN;
		return;
	}
	if (!mfw_goal_here(m)) {
		return;
	}
	if (m->last_piece && m->now - m->last_piece < 2 * HOUR) {
		uint32_t d = (uint32_t)(m->now - m->last_piece);

		m->piece_gap =
			!m->piece_gap || d < m->piece_gap
				? d
				: m->piece_gap + (d - m->piece_gap) / 16; /* gaps of lost pieces are longer */
	}
	m->last_piece = m->now;
	m->silent_waits = 0;
	m->query_at = 0;
	m->silent_holder = 0;
	for (uint32_t k = i + 1; k < m->pieces && !later; k++) {
		later = !mfw_piece_here(m, k);
	}
	deadline_set(m);
	if (m->pieces_here < m->pieces && !m->want_at &&
	    m->now - m->last_want > (later ? 5 * MIN_MS : MIN_MS) && (!later || e == ZOTA_E_PARENT)) {
		m->want_at = m->now + random_in(m, 3000, 8000);
	}
}

static void on_hello(struct meshfw *m, uint32_t from, uint8_t flags)
{
	if (flags & FLAG_ASK) {
		if (!m->phase) { /* it cannot object while it swaps: remember that it asked */
			mfw_neighbour_set(m, from, ASKED_MS);
		}
		if (m->trial || m->phase >= PHASE_VERIFY) {
			mfw_hello_soon(m, FLAG_TRIAL, random_in(m, 500, 4000));
		} else if (m->phase == PHASE_ASK && !m->install_force) {
			if (from < m->cfg.node_id) {
				m->phase = PHASE_NONE;
				m->note = "a neighbour installs first";
				m->hello_at = 0;
			} else {
				mfw_hello_soon(m, FLAG_ASK, random_in(m, 500, 4000));
			}
		}
	}
}

static void on_query(struct meshfw *m, const uint8_t *f, const struct meshfw_path *back)
{
	if (m->offer_at || !can_serve(m) || memcmp(f + 7, m->manifest.product, 4) != 0 ||
	    memcmp(f + 11, m->manifest.from, 4) != 0 || rd32(f + 15) != m->manifest.version) {
		return;
	}
	day_roll(m);
	if (m->sent_day < DAY_LOADS * m->pieces) {
		m->offer_at = m->now + random_in(m, 1000, 8000);
		m->offer_to = *back;
		wake_at(m, m->offer_at);
	}
}

/* What a neighbour's flags say about its own install */
static void on_flags(struct meshfw *m, uint32_t from, uint8_t flags)
{
	if (flags & FLAG_TRIAL) {
		mfw_neighbour_set(m, from, 3 * HOUR);
		if (m->phase == PHASE_ASK && !m->install_force) {
			m->phase = PHASE_NONE;
			m->note = "a neighbour is in a trial";
			m->hello_at = 0;
		}
	} else if (flags & FLAG_END) {
		mfw_neighbour_set(m, from, 0);
	}
}

void meshfw_on_frame(struct meshfw *m, const uint8_t *f, uint32_t len, uint64_t now)
{
	struct meshfw_path back;
	uint32_t from, n;
	bool near = true; /* the sender is a neighbour, as far as the frame says */

	m->now = now;
	if (len < HDR_HELLO || len > MESHFW_MAX_FRAME) {
		return;
	}
	if (f[0] == FRAME_PIECE) {
		if (len > HDR_PIECE) {
			on_piece(m, f, len);
		}
		return;
	}
	if (f[2] & ~(f[0] == FRAME_HELLO ? FLAG_ALL : FLAG_TRIAL)) {
		return;
	}
	switch (f[0]) {
	case FRAME_QUERY:
		n = len < HDR_QUERY ? 0 : mfw_path_get(f + HDR_QUERY - 1, len - HDR_QUERY + 1, &back);
		if (!n || len != HDR_QUERY - 1 + n) {
			return;
		}
		near = !back.count;
		from = rd32(f + 3);
		on_query(m, f, &back);
		break;
	case FRAME_OFFER:
		if (len < HDR_OFFER + ZOTA_FIXED + ZOTA_TAG + ZOTA_TRAILER ||
		    len > HDR_OFFER + ZOTA_MANIFEST_MAX) {
			return;
		}
		near = !m->cfg.route.count;
		from = rd32(f + 3);
		if (from != m->cfg.node_id) {
			on_offer(m, f, len);
		}
		break;
	case FRAME_WANT:
		n = len <= HDR_WANT ? 0 : mfw_path_get(f + HDR_WANT - 1, len - HDR_WANT + 1, &back);
		if (!n) {
			return;
		}
		near = !back.count;
		from = rd32(f + 11);
		if (from != m->cfg.node_id) { /* else our own, repeated by a relay */
			on_want(m, f, len, &back, HDR_WANT - 1 + n);
		}
		break;
	case FRAME_HELLO:
		if (len != HDR_HELLO) {
			return;
		}
		from = rd32(f + 3);
		if (from != m->cfg.node_id) {
			on_hello(m, from, f[2]);
		}
		break;
	default:
		return;
	}
	if (from != m->cfg.node_id && near) {
		on_flags(m, from, f[2]);
	}
}
