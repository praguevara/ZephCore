#!/bin/sh
# SPDX-License-Identifier: MIT
# build.sh <out> <old image> <new image>: the node of ../node.c as a P1. Needs a 32-bit gcc (gcc-multilib): the addresses are the real ones.
set -e
cd "$(dirname "$0")"
root=../../.. L=../../../zephcore/lib/meshfw
F="-m32 -std=gnu11 -g -O2 -Wall -Wextra -Wno-unused-function -Wno-int-to-pointer-cast ${SAN--fsanitize=address,undefined -fno-sanitize-recover=all} -no-pie -fno-pie"
I="-Ishim -I../mcuboot/shim -I. -I.. -I$root/zephcore/adapters/meshfw -I$L -I$root/zephcore"
grep -aq "zephtacore/sensecap_solar/repeater" "$2" && who=zephtacore || who=zephcore
D='-DCONFIG_BOARD="sensecap_solar" -DCONFIG_ZEPHCORE_DATASTORE_LOG_LEVEL=0'
word() { python3 - "$1" "$2" <<'P'
import struct, sys
d = open(sys.argv[1], "rb").read()
print(struct.unpack_from("<6I", d, d.index(b"meshfw-image-v2\0") + 16)[int(sys.argv[2])])
P
}
o="$1"
mkdir -p "$o"
k=0
for i in "$2" "$3"; do
	gcc $F $I $D -DZEPHCORE_MESHFW_PRODUCT="\"$who\"" -DAPP=$k -DZEPHCORE_MESHFW_VERSION="$(word "$i" 2)u" -DCONFIG_ZEPHCORE_MESHFW_SETTINGS="$(word "$i" 5)" -c app.c -o "$o/app$k.o"
	k=$((k + 1))
done
gcc $F $I -o "$o/node" ../node.c flash.c loader.c "$o/app0.o" "$o/app1.o" $(ls $L/*.c | grep -v zcboot) \
	-Wl,--defsym,flash_used_0=$(stat -c%s "$2"),--defsym,flash_used_1=$(stat -c%s "$3")
