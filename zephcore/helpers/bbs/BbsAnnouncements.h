/* SPDX-License-Identifier: MIT */
#pragma once

#include "BbsConfig.h"

namespace bbs {

enum AnnouncementMode : uint8_t { ANNOUNCE_OFF, ANNOUNCE_DAILY, ANNOUNCE_NEWS };

struct Announcements {
	uint32_t due = 0;
	uint32_t posts = 0;

	void record(const Config& cfg, uint32_t now)
	{
		if (!cfg.enabled || cfg.access == ACCESS_PRIVATE || !cfg.announce) return;
		if (!posts) {
			due = now + (cfg.announce == ANNOUNCE_DAILY ? 86400000u : 300000u);
			if (!due) due = 1;
		}
		++posts;
	}

	uint32_t take(const Config& cfg)
	{
		uint32_t count = posts;
		*this = {};
		return cfg.enabled && cfg.access != ACCESS_PRIVATE && cfg.announce ? count : 0;
	}
};

} // namespace bbs
