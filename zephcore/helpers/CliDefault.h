/* SPDX-License-Identifier: MIT */
#pragma once

#include "NodePrefs.h"

/* ZTC: keep factory values in sync with boot without a permanent NodePrefs copy. */
template <typename T>
static __attribute__((noinline)) T cliDefault(T NodePrefs::*field)
{
	NodePrefs defaults;
	initNodePrefs(&defaults);
	return defaults.*field;
}
