/* SPDX-License-Identifier: MIT */
#pragma once

#include <AdvertDataHelpers.h>
#include <ContactInfo.h>
#include <string.h>
#include <strings.h>

namespace bbs {

inline bool recentlyHeard(const ContactInfo& contact, uint32_t now)
{
	if (now >= contact.lastmod && now - contact.lastmod >= 3 * 86400u) return false;
	if (contact.type == ADV_TYPE_ROOM) return true;
	if (contact.type != ADV_TYPE_CHAT) return false;

	const char* name = contact.name;
	size_t len = strnlen(name, sizeof(contact.name));
	static const char* const suffixes[] = {" BBS", " BBS [RO]", " BBS [Priv]"};
	for (const char* suffix : suffixes) {
		size_t n = strlen(suffix);
		if (len >= n && !strncasecmp(name + len - n, suffix, n)) return true;
	}
	for (size_t i = 0; i + 4 <= len; ++i) {
		if (!strncasecmp(name + i, "ZBBS", 4)) return true;
	}
	return false;
}

} // namespace bbs
