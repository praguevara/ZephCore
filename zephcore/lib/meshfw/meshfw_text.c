/* SPDX-License-Identifier: MIT */
/* Reading and writing the text of commands and replies. */
#include "meshfw_priv.h"

#include <stdarg.h>

static const char *state_name(const struct meshfw *m)
{
	if (!m->enrolled) {
		return "off";
	}
	if (m->phase == PHASE_RESET) {
		return "restarting";
	}
	if (m->phase == PHASE_BACK || m->cfg.install == INSTALL_LEAVING) {
		return "going back";
	}
	if (m->trial) {
		return "trial";
	}
	if (m->phase) {
		return "installing";
	}
	if (paused(m)) {
		return "paused";
	}
	if (m->loading || (m->package == PKG_PART && m->cfg.loaded)) {
		return "loading";
	}
	if (m->cfg.goal) {
		return !mfw_goal_here(m) || m->package == PKG_NONE ? "asking"
		       : m->package != PKG_FULL                    ? "getting"
		       : m->image == IMAGE_READY                   ? "ready"
								   : "building";
	}
	return m->package == PKG_FULL ? "holding" : "idle";
}

/* The answer to a command, with the state in front */
void mfw_reply(struct meshfw *m, char *r, const char *fmt, ...)
{
	int n = snprintf(r, MESHFW_REPLY, "%s: ", state_name(m));
	va_list a;

	va_start(a, fmt);
	vsnprintf(r + n, (size_t)(MESHFW_REPLY - n), fmt, a);
	va_end(a);
}

/* main thread only; four results stay valid */
/* The last byte of a version is the revision. 0 to 99: our own release after one of ZephCore, 1.19.1-2 is 2.
 * From 100 on a release of ZephtaCore: 1.19.1-ztc.3 is 130, our second one after it is 1.19.1-ztc.3.1, 131. */
#define ZTC     100u
#define ZTC_OWN 10u

const char *mfw_ver_text(uint32_t v)
{
	static char b[4][24];
	static uint8_t at;
	char *s = b[at++ & 3];
	unsigned rev = v & 255, own = rev;
	int n = snprintf(s, sizeof(b[0]), "%u.%u.%u", (unsigned)(v >> 24), (unsigned)(v >> 16 & 255),
			 (unsigned)(v >> 8 & 255));

	if (rev >= ZTC) {
		n += snprintf(s + n, sizeof(b[0]) - (size_t)n, "-ztc.%u", (rev - ZTC) / ZTC_OWN);
		own = (rev - ZTC) % ZTC_OWN;
	}
	if (own) {
		snprintf(s + n, sizeof(b[0]) - (size_t)n, "%c%u", rev >= ZTC ? '.' : '-', own);
	}
	return s;
}

bool mfw_take_number(const char **s, uint32_t max, uint32_t *v)
{
	const char *p = *s;

	for (*v = 0; *p >= '0' && *p <= '9'; p++) {
		*v = *v * 10 + (uint32_t)(*p - '0');
		if (*v > max) {
			return false;
		}
	}
	if (p == *s) {
		return false;
	}
	*s = p;
	return true;
}

/* What follows the "-" of a version: "2", "ztc.3" or "ztc.3.1" */
static bool take_revision(const char **s, uint32_t *rev)
{
	uint32_t own = 0;

	if (strncmp(*s, "ztc.", 4) != 0) {
		return mfw_take_number(s, ZTC - 1, rev);
	}
	*s += 4;
	if (!mfw_take_number(s, (255 - ZTC) / ZTC_OWN, rev)) {
		return false;
	}
	if (**s == '.') {
		(*s)++;
		if (!mfw_take_number(s, ZTC_OWN - 1, &own)) {
			return false;
		}
	}
	*rev = ZTC + *rev * ZTC_OWN + own;
	return *rev <= 255;
}

/* "1.19.1", "1.19.1-2" or "1.19.1-ztc.3", then a space or the end */
uint32_t mfw_take_version(const char **s)
{
	uint32_t v = 0, x;

	for (int i = 0; i < 3; i++) {
		if ((i && (**s != '.' || !*++*s)) || !mfw_take_number(s, 255, &x)) {
			return 0;
		}
		v = v << 8 | x;
	}
	x = 0;
	if (**s == '-') {
		(*s)++;
		if (!take_revision(s, &x)) {
			return 0;
		}
	}
	if (**s && **s != ' ') {
		return 0;
	}
	while (**s == ' ') {
		(*s)++;
	}
	return v << 8 | x;
}

bool mfw_take_word(const char **s, const char *w)
{
	size_t n = strlen(w);

	if (strncmp(*s, w, n) || ((*s)[n] && (*s)[n] != ' ')) {
		return false;
	}
	*s += n;
	while (**s == ' ') {
		(*s)++;
	}
	return true;
}

int mfw_hex1(char c)
{
	if (c >= '0' && c <= '9') {
		return c - '0';
	}
	if (c >= 'a' && c <= 'f') {
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F') {
		return c - 'A' + 10;
	}
	return -1;
}

int mfw_hex2(const char *s)
{
	int hi = mfw_hex1(s[0]), lo = hi < 0 ? -1 : mfw_hex1(s[1]);

	return lo < 0 ? -1 : hi << 4 | lo;
}

/* "2" or "2.5" up to 100, in tenths */
bool mfw_tenths(const char *s, uint32_t *v)
{
	if (!mfw_take_number(&s, 100, v)) {
		return false;
	}
	*v *= 10;
	if (*s == '.' && s[1] >= '0' && s[1] <= '9') {
		*v += (uint32_t)(s[1] - '0');
		s += 2;
	}
	return !*s;
}

/* out: 2 * n + 1 bytes */
const char *mfw_hex(char *out, const uint8_t *b, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		snprintf(out + 2 * i, 3, "%02x", b[i]);
	}
	return out;
}

/* A whole fingerprint, then a space or the end */
bool mfw_take_id(const char **s, uint8_t id[ZOTA_ID])
{
	for (uint32_t i = 0; i < ZOTA_ID; i++, *s += 2) {
		int x = mfw_hex2(*s);

		if (x < 0) {
			return false;
		}
		id[i] = (uint8_t)x;
	}
	if (**s && **s != ' ') {
		return false;
	}
	while (**s == ' ') {
		(*s)++;
	}
	return true;
}
