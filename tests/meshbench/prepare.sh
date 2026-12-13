#!/bin/bash
# Prepare an isolated MeshBench lab. Never edit the installed application.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
mkdir -p "${1:?pass a scratch directory}"
cd "$1"
fetch() {
	local file=$1 digest=$2 url=$3
	if [[ ! -f $file ]]; then
		curl -fsSL "$url" -o "$file.part"
		mv "$file.part" "$file"
	fi
	echo "$digest  $file" | shasum -a 256 -c -
}
fetch official.uf2 cf3fafb6863e46b23b06eb2a37164903a1f9ae9b9dff008bf7e91d66f7026fe3 \
	https://github.com/meshcore-dev/MeshCore/releases/download/repeater-v1.14.1/RAK_4631_repeater-v1.14.1-467959c.uf2
fetch sd.zip 6c82006927dfe8bf29e2b3ba19d23fe6e2a4fc70f0d9055101789d78756c425c \
	https://nsscprodmedia.blob.core.windows.net/prod/software-and-other-downloads/softdevices/s140/s140nrf52611.zip
mkdir -p s140-6.1.1
unzip -jo sd.zip '*.hex' '*.txt' -d s140-6.1.1
case "$(uname -s)-$(uname -m)" in
Darwin-arm64)
	fetch mb.dmg e772c2832ab2bce72f1c59fe6e4713e1f8fb55142129b397b6a67502f744122a \
		https://github.com/MeshBench/meshbench/releases/download/v0.5.0/MeshBench-arm64-bundled.dmg
	mount=$(mktemp -d)
	hdiutil attach -quiet -readonly -nobrowse -mountpoint "$mount" mb.dmg
	trap 'hdiutil detach -quiet "$mount"' EXIT
	ditto "$mount/MeshBench.app" MeshBench.app
	ditto MeshBench.app/Contents/MacOS/renode-support support
	;;
Linux-x86_64)
	fetch mb.tar.gz f764558183a5406998b116e77ff121c6244f07548103fc06cd87a12c0c437857 \
		https://github.com/MeshBench/meshbench/releases/download/v0.5.0/meshbench-linux-x86_64-bundled.tar.gz
	tar -xzf mb.tar.gz
	mkdir -p support
	cp -R meshbench/renode-support/. support/
	;;
*)
	echo "MeshBench requires Linux x86_64 or macOS arm64" >&2
	exit 1
	;;
esac
patch -d support -p1 < "$here/saadc.patch"
