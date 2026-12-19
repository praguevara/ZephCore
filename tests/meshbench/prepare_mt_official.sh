#!/bin/bash
# Fetch the pinned official Meshtastic RAK4631 image for test_meshtastic_official.py.
set -euo pipefail
mkdir -p "${1:?pass the MeshBench lab directory}"
cd "$1"
version=2.7.26.54e0d8d
zip=firmware-nrf52840-$version.zip
if [[ ! -f $zip ]]; then
	curl -fsSL "https://github.com/meshtastic/firmware/releases/download/v$version/$zip" -o "$zip.part"
	mv "$zip.part" "$zip"
fi
echo "69ae5c1f38474e32d815dc8bc54291944fb1eb2bf0c3bd0abf5513cb078de5b2  $zip" | shasum -a 256 -c -
unzip -p "$zip" "firmware-rak4631-$version.uf2" > mt-official.uf2
echo "34fb3710683494aec9cf7b999a324ac9247beb649549fb7ac19cba9ddb3e8e1b  mt-official.uf2" | shasum -a 256 -c -
