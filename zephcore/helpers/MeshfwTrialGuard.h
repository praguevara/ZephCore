/*
 * SPDX-License-Identifier: MIT
 * Which CLI commands a node refuses while its firmware is on trial (ADR 0022).
 *
 * Every reset spends one of the three trial boots, and a radio change can cut
 * the node off from the neighbours that prove it works: both need " force" at
 * the end of the line. Erasing storage or replacing the identity is never done
 * in a trial, forced or not: going back would not undo it.
 */
#pragma once

#include <string.h>

enum MeshfwGuard { MESHFW_ALLOW, MESHFW_NEEDS_FORCE, MESHFW_NEVER };

/* The matches are those of CommonCLI::handleCommand(): prefix or whole line. */
static inline MeshfwGuard meshfwTrialGuard(const char *cmd)
{
	static const char *const never[] = {"set prv.key "};
	static const char *const force[] = {"reboot", "clkreboot", "poweroff", "shutdown", "start ota",
					    "start dfu", "tempradio ", "set radio ", "set freq "};

	if (strcmp(cmd, "erase") == 0 || strcmp(cmd, "erase force") == 0) {
		return MESHFW_NEVER;
	}
	for (const char *p : never) {
		if (strncmp(cmd, p, strlen(p)) == 0) {
			return MESHFW_NEVER;
		}
	}
	for (const char *p : force) {
		if (strncmp(cmd, p, strlen(p)) == 0) {
			return MESHFW_NEEDS_FORCE;
		}
	}
	return MESHFW_ALLOW;
}

/* Cuts a trailing " force" off; false if there was none. */
static inline bool meshfwTakeForce(char *cmd)
{
	static const char word[] = " force";
	size_t n = strlen(cmd), w = sizeof(word) - 1;

	if (n <= w || strcmp(cmd + n - w, word) != 0) {
		return false;
	}
	cmd[n - w] = '\0';
	return true;
}

/* `fw`, `fw ...`, `set fw....`, `get fw....`; not the forwarder's `fwd`. */
static inline bool meshfwIsCommand(const char *cmd)
{
	return strcmp(cmd, "fw") == 0 || strncmp(cmd, "fw ", 3) == 0 || strncmp(cmd, "set fw.", 7) == 0 ||
	       strncmp(cmd, "get fw.", 7) == 0;
}
