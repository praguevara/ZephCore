#!/bin/sh
# SPDX-License-Identifier: MIT
# Two P1 builds for `run.sh ext`, in tests/meshfw/build/p1: the new one is 40 KB larger and stores its settings in another way.
# Needs the west workspace.
set -e
cd "$(dirname "$0")/../../.."
out=$PWD/tests/meshfw/build/p1
mkdir -p "$out"
printf 'CONFIG_ASSERT=y\nCONFIG_ASSERT_VERBOSE=n\n' >"$out/larger.conf"
conf="boards/common/repeater.conf;boards/common/meshfw_ext.conf"
[ ! -f zephcore/boards/common/zephtacore.conf ] || conf="boards/common/repeater.conf;boards/common/zephtacore.conf;boards/common/meshfw_ext.conf"
west build -b sensecap_solar zephcore -d "$out/old" --pristine -- -DEXTRA_CONF_FILE="$conf"
west build -b sensecap_solar zephcore -d "$out/new" --pristine -- -DEXTRA_CONF_FILE="$conf;$out/larger.conf" \
	-DCONFIG_ZEPHCORE_MESHFW_REVISION=1 -DCONFIG_ZEPHCORE_MESHFW_SETTINGS=200
