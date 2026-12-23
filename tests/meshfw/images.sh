#!/bin/sh
# SPDX-License-Identifier: MIT
# images.sh <outdir>: the test images. data/ holds the SenseCAP Solar P1 repeater 1.18.3 and the real patches to 1.19.0 and
# 1.19.1; the two later images are rebuilt from them, as a node does.
set -e
data=$(dirname "$0")/data out=$1
mkdir -p "$out"
xz -dc "$data/1.18.3.bin.xz" > "$out/1.18.3.bin"
cp "$data/1.18.3-1.19.0.mdz" "$out/a.mdz"
cp "$data/1.19.0-1.19.1.mdz" "$out/b.mdz"
"$out/../unpack" "$out/1.18.3.bin" "$out/a.mdz" "$out/1.19.0.bin"
"$out/../unpack" "$out/1.19.0.bin" "$out/b.mdz" "$out/1.19.1.bin"
cp "$data/1.19.0-wrong_vector.mdz" "$out/wrong.mdz"	# to a 1.19.1 whose reset vector is off by 0x3000
# never decoded, only their size counts: 31 KB, and a package with four tags in the manifest
cat "$out/b.mdz" "$out/b.mdz" "$out/b.mdz" "$out/b.mdz" | head -c 30716 > "$out/big.mdz"
head -c 10000 "$out/big.mdz" > "$out/mid.mdz"
(cd "$out" && sha256sum -c --quiet) <<SUMS
600aa0a114c15c364df6ab190025362d1a8d2df997f970bbff1f683413cf4ee0  1.18.3.bin
3577a01c4e107dac6eaa731632217cb64b2bcd444d1f12bc2ed33a338e77610f  1.19.0.bin
0a0adfbc266fc377fe17699838bb83b247bb214d95438527d8690a2469240b87  1.19.1.bin
SUMS
