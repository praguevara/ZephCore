/*
 * SPDX-License-Identifier: MIT
 * ZephtaCore CLI extension handlers for CommonCLI (ADR 0026 & ADR 0031).
 */

#include "CommonCLI.h"
#include <helpers/AutoShutdownCli.h>
#include <helpers/HeapStats.h>
#include <helpers/McFirewall.h>
#include <helpers/NeighbourList.h>
#include <helpers/PingBot.h>
#include <helpers/RegionPages.h>
#include <helpers/ZCommand.h>
#include <helpers/ZInfo.h>
#include <helpers/meshtastic/MtConfig.h>
#include <helpers/meshtastic/MtFirewall.h>
#include <zephyr/kernel.h>
#include <stdio.h>
#include <string.h>

/* Zephtacore: "get/set z.mt.*", the same settings and commands in every role. */
bool CommonCLI::handleMtCmd(uint32_t sender_timestamp, const char* command, char* reply) {
#if IS_ENABLED(CONFIG_ZEPHTACORE_MESHTASTIC)
	const size_t cap = replyCap(sender_timestamp);

	if (strcmp(command, "get z.mt.stats") == 0) {
		_callbacks->formatMtStatsReply(reply, cap);
		return true;
	}
	if (strcmp(command, "get z.mt.trace") == 0) {
		_callbacks->formatMtTrace(reply, cap);
		return true;
	}
	if (strncmp(command, "set z.mt.trace ", 15) == 0) {
		_callbacks->startMtTrace(command + 15, reply, cap);
		return true;
	}
	mt::CmdResult r = mt::handleCommand(_prefs->mt, command, reply, cap, _callbacks->mtStandalone());

	if (r.changed) {
		mt::sanitize(_prefs->mt);
		if (r.added[0] != '\0' && !_callbacks->onMtChannelAdded(r.added)) {
			if (mt::ChannelEntry *e = mt::findChannel(_prefs->mt, r.added)) {
				*e = mt::ChannelEntry{};
			}
			snprintf(reply, cap, "Error: no room in the app for %s, or the app has its own channel by that name", r.added);
			return true;
		}
		if (r.removed[0] != '\0') {
			_callbacks->onMtChannelRemoved(r.removed);
		}
		_callbacks->onMtPrefsChanged();
		savePrefs();
	}
	replyIfUnsaved(reply);
	return r.handled;
#else
	(void)sender_timestamp; (void)command; (void)reply;
	return false;
#endif
}

/* "get z.info": version, uptime, battery, flash, heap and contacts in one line. */
void CommonCLI::replyZInfo(size_t cap, char* reply) {
	zinfo::Info info = {};

	info.fw = _callbacks->getFirmwareVer();
	info.uptime_s = (uint32_t)(k_uptime_get() / 1000);
	info.batt_mv = _board->getBattMilliVolts();
	const HeapTotals heap = heapTotals();

	info.heap_used = heap.used;
	info.heap_total = heap.total;
	info.heap_peak = heap.peak;
	_callbacks->fillZInfo(info);
	zinfo::formatInfo(reply, cap, info);
}

/* "get z.stats": the MeshCore counters and, where built, the Meshtastic ones. */
void CommonCLI::replyZStats(size_t cap, char* reply) {
	zinfo::Stats stats = {};
	char mt[160];  /* the 7 counters of get z.mt.stats at 10 digits each */

	_callbacks->fillZStats(stats);
#if IS_ENABLED(CONFIG_ZEPHTACORE_MESHTASTIC)
	_callbacks->formatMtStatsReply(mt, sizeof(mt));
	/* A role without the Meshtastic side answers "not available": no tail. */
	zinfo::formatStats(reply, cap, stats, strncmp(mt, "> ", 2) == 0 ? mt + 2 : nullptr);
#else
	(void)mt;
	zinfo::formatStats(reply, cap, stats, nullptr);
#endif
}

/* The Zephtacore "z." commands that are not Meshtastic settings. False when the line is none of them. */
#ifndef ZEPHCORE_COMPANION
namespace {
/* The region export, written straight into the pager. */
class PagerStream : public Stream {
public:
	explicit PagerStream(region_pages::Pager &pager) : _pager(pager) {}

	size_t write(uint8_t c) override
	{
		_pager.put((char)c);
		return 1;
	}
	int available() override { return 0; }
	int read() override { return -1; }
	int peek() override { return -1; }

private:
	region_pages::Pager &_pager;
};
}  // namespace

bool CommonCLI::replyRegionPage(uint32_t sender_timestamp, const char* command, char* reply) {
	size_t page;

	if (!region_pages::parseArgs(command, page)) {
		return false;
	}
	if (_region_map == nullptr) {
		snprintf(reply, replyCap(sender_timestamp), "Error: not available in this role");
		return true;
	}
	region_pages::Pager pager(reply, replyCap(sender_timestamp), page);
	PagerStream out(pager);

	_region_map->exportTo(out);
	pager.finish();
	return true;
}
#endif

bool CommonCLI::handleZCmd(uint32_t sender_timestamp, const char* command, char* reply) {
	size_t page;
	bool recent;

	if (neighbours::parseArgs(command, "get z.mc.", page, recent)) {
		_callbacks->formatMcNeighbours(reply, replyCap(sender_timestamp), page, recent);
		return true;
	}
	if (neighbours::parseArgs(command, "get z.mt.", page, recent)) {
#if IS_ENABLED(CONFIG_ZEPHTACORE_MESHTASTIC)
		_callbacks->formatMtNeighbours(reply, replyCap(sender_timestamp), page, recent);
#else
		strcpy(reply, "not available");
#endif
		return true;
	}
	if (autoshutdown::isZCommand(command)) {
#if IS_ENABLED(CONFIG_ZEPHCORE_BATTERY_WAKE)
		bool changed = false;

		autoshutdown::zCommand(*_prefs, command, AUTO_SHUTDOWN_CEILING_MV, reply,
				       replyCap(sender_timestamp), &changed);
		if (changed) {
			savePrefs();
		}
#else
		snprintf(reply, replyCap(sender_timestamp), "Error: not available on this board");
#endif
		replyIfUnsaved(reply);
		return true;
	}
	if (strcmp(command, "get z.tx.stalls") == 0) {
		const int cap = (int)replyCap(sender_timestamp);
		const int used = snprintf(reply, cap, "> ");

		if (_callbacks->formatTxStallStatus(reply + used, cap - used) == 0) {
			snprintf(reply, cap, "not available");
		}
		return true;
	}
	if (strcmp(command, "get z.info") == 0) {
		replyZInfo(replyCap(sender_timestamp), reply);
		return true;
	}
	if (strcmp(command, "get z.stats") == 0) {
		replyZStats(replyCap(sender_timestamp), reply);
		return true;
	}
#ifndef ZEPHCORE_COMPANION  /* no region map on a companion */
	if (replyRegionPage(sender_timestamp, command, reply)) {
		return true;
	}
#endif
	if (strcmp(command, "get z.rescue") == 0) {
		_callbacks->formatRescueReply(reply, replyCap(sender_timestamp));
		return true;
	}
	if (strncmp(command, "get z.room.", 11) == 0 || strncmp(command, "set z.room.", 11) == 0) {
		if (!_callbacks->handleVRoomCommand(sender_timestamp, command, reply)) {
			snprintf(reply, replyCap(sender_timestamp), "Error: not available in this role");
		}
		return true;
	}
	if (strncmp(command, "get z.bbs.", 10) == 0 || strncmp(command, "set z.bbs.", 10) == 0) {
		if (!_callbacks->handleBbsCommand(sender_timestamp, command, reply)) {
			snprintf(reply, replyCap(sender_timestamp), "Error: not available in this role");
		}
		return true;
	}
	if (ping::isCommand(command)) {
		ping::Stats* stats = _callbacks->pingStats();
#if !IS_ENABLED(CONFIG_ZEPHTACORE_MESHTASTIC)
		if (zcmd::parse(command).proto == 't') {
			stats = nullptr;
		}
#endif
		if (!stats) {
			snprintf(reply, replyCap(sender_timestamp), "Error: not available in this role");
			return true;
		}
		const ping::CmdResult pr = ping::handleCommand(_prefs->ping, *stats, command, reply, replyCap(sender_timestamp));

		if (pr.changed) {
			ping::sanitize(_prefs->ping);
			_callbacks->onPingPrefsChanged();
			savePrefs();
		}
		replyIfUnsaved(reply);
		return true;
	}
	if (rxstats::isCommand(command)) {
		const bool mt = rxstats::isMeshtastic(command);
		rxstats::Observer* observer = IS_ENABLED(CONFIG_ZEPHTACORE_MESHTASTIC) || !mt ? _callbacks->rxStats(mt) : nullptr;

		if (!observer) {
			snprintf(reply, replyCap(sender_timestamp), "Error: not available in this role");
		} else {
			rxstats::handleCommand(*observer, command, reply, replyCap(sender_timestamp));
		}
		return true;
	}
	if (fw::isCommand(command)) {
		const bool mt = fw::isMeshtastic(command);
		fw::Firewall* firewall = IS_ENABLED(CONFIG_ZEPHTACORE_MESHTASTIC) || !mt ? _callbacks->firewall(mt) : nullptr;

		if (!firewall) {
			snprintf(reply, replyCap(sender_timestamp), "Error: not available in this role");
			return true;
		}
#if IS_ENABLED(CONFIG_ZEPHTACORE_MESHTASTIC)
		const fw::Rules& rules = mt ? mt::kFwRules : fw::kMcRules;
		fw::Prefs& fwprefs = mt ? _prefs->mtfw : _prefs->fw;
#else
		const fw::Rules& rules = fw::kMcRules;
		fw::Prefs& fwprefs = _prefs->fw;
#endif
		if (fw::handleCommand(fwprefs, *firewall, rules, command, reply, replyCap(sender_timestamp)).changed) {
			savePrefs();
		}
		replyIfUnsaved(reply);
		return true;
	}
	return false;
}

void CommonCLI::handleExtension(uint32_t sender_timestamp, const char *command, char *reply)
{
	char routed[CLI_REPLY_SIZE + sizeof("get z.")];
	const size_t cap = replyCap(sender_timestamp);
	const zcmd::Route result = zcmd::route(command, IS_ENABLED(CONFIG_ZEPHTACORE_MESHTASTIC),
					      IS_ENABLED(CONFIG_ZEPHCORE_REPEATER_ROOM),
					      _callbacks->mtStandalone(), routed, sizeof(routed));

	switch (result) {
	case zcmd::Route::Ready:
#if IS_ENABLED(CONFIG_ZEPHTACORE_MESHTASTIC)
		if (strcmp(routed, "mt.nodeinfo") == 0) {
			snprintf(reply, cap, "%s", _callbacks->sendMtNodeInfo());
			return;
		}
#endif
		if (handleZCmd(sender_timestamp, routed, reply) || handleMtCmd(sender_timestamp, routed, reply)) {
			return;
		}
		snprintf(reply, cap, "Error: not available in this role");
		break;
	case zcmd::Route::Arguments:
		snprintf(reply, cap, "Error: see help %.*s", (int)strcspn(command, " "), command);
		break;
	case zcmd::Route::TooLong:
		snprintf(reply, cap, "Error: command too long");
		break;
	case zcmd::Route::Unknown:
		snprintf(reply, cap, "Error: unknown command. See help");
		break;
	}
}
