/*
 * SPDX-License-Identifier: MIT
 * Location the BBS shows in /node: the same one the adverts carry.
 */

#pragma once

#include "../NodePrefs.h"
#include "BbsTypes.h"

namespace bbs {

/* Follows advert_loc_policy: none hides it, share uses the live fix, prefs the stored lat/lon. */
inline void setSnapshotLocation(NodeSnapshot& snap, uint8_t policy, double prefs_lat, double prefs_lon,
				double live_lat, double live_lon)
{
	snap.has_gps = false;
	if (policy == ADVERT_LOC_SHARE) {
		snap.lat = live_lat;
		snap.lon = live_lon;
	} else if (policy == ADVERT_LOC_PREFS) {
		snap.lat = prefs_lat;
		snap.lon = prefs_lon;
	} else {
		snap.lat = 0.0;
		snap.lon = 0.0;
		return;
	}
	snap.has_gps = snap.lat != 0.0 || snap.lon != 0.0;
}

}  // namespace bbs
