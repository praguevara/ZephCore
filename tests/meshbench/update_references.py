"""Pin the MeshBench references that follow releases and upstream syncs.

previous.uf2 is the newest published ZephtaCore release older than the candidate,
whose version is ZEPHCORE_FIRMWARE_VERSION in zephcore/CMakeLists.txt (the tag
build.yml publishes it under). upstream_sync.uf2 is the newest ZephCore
X.Y.Z-zephcore tag merged into HEAD. Both are the RAK4631 repeater UF2, pinned
by the SHA-256 GitHub reports for the asset. Run from the repository root after
a release or a sync and commit the diff to references.txt.
"""
import json
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
REFERENCES = Path(__file__).with_name("references.txt")
FORK = "xejarque/ZephtaCore"
UPSTREAM = "liquidraver/ZephCore"
FORK_ASSET = re.compile(r"rak4631-repeater-zephtacore-[0-9a-f]+\.uf2")
UPSTREAM_ASSET = re.compile(r"rak4631-repeater-[0-9a-f]+\.uf2")
FORK_TAG = re.compile(r"(\d+)\.(\d+)\.(\d+)-ztc\.(\d+)")
UPSTREAM_TAG = re.compile(r"(\d+)\.(\d+)\.(\d+)-zephcore")


def version(tag, pattern):
	match = pattern.fullmatch(tag)
	return tuple(map(int, match.groups())) if match else None


def candidate_version(cmake):
	tag, = re.findall(r'set\(ZEPHCORE_FIRMWARE_VERSION "([^"]+)"\)', cmake)
	return tag


def previous_release(releases, candidate):
	limit = version(candidate, FORK_TAG)
	if limit is None:
		raise ValueError(f"candidate {candidate!r} is not X.Y.Z-ztc.N")
	older = [r for r in releases if not r["draft"]
		and (version(r["tag_name"], FORK_TAG) or limit) < limit]
	if not older:
		raise ValueError(f"no published release older than {candidate}")
	return max(older, key=lambda r: version(r["tag_name"], FORK_TAG))


def last_sync(tags):
	synced = [t for t in tags if version(t, UPSTREAM_TAG)]
	if not synced:
		raise ValueError("no X.Y.Z-zephcore tag is merged into HEAD; fetch the upstream tags")
	return max(synced, key=lambda t: version(t, UPSTREAM_TAG))


def pin(release, pattern):
	asset, = [a for a in release["assets"] if pattern.fullmatch(a["name"])]
	algorithm, _, digest = (asset.get("digest") or "").partition(":")
	if algorithm != "sha256" or not re.fullmatch(r"[0-9a-f]{64}", digest):
		raise ValueError(f"{asset['name']}: GitHub reports no SHA-256")
	return digest, asset["browser_download_url"]


def rewrite(text, file, digest, url):
	lines = text.splitlines(keepends=True)
	index, = [i for i, line in enumerate(lines) if line.split(" ", 1)[0] == file]
	lines[index] = f"{file} {digest} {url}\n"
	return "".join(lines)


def gh_json(*args):
	return json.loads(subprocess.run(["gh", "api", *args], check=True,
		capture_output=True, text=True).stdout)


def main():
	candidate = candidate_version((ROOT / "zephcore/CMakeLists.txt").read_text())
	tags = subprocess.run(["git", "tag", "--merged", "HEAD"], cwd=ROOT, check=True,
		capture_output=True, text=True).stdout.split()
	releases = [r for page in gh_json("--paginate", "--slurp", f"repos/{FORK}/releases") for r in page]
	previous = previous_release(releases, candidate)
	sync = gh_json(f"repos/{UPSTREAM}/releases/tags/{last_sync(tags)}")
	text = REFERENCES.read_text()
	text = rewrite(text, "previous.uf2", *pin(previous, FORK_ASSET))
	text = rewrite(text, "upstream_sync.uf2", *pin(sync, UPSTREAM_ASSET))
	REFERENCES.write_text(text)
	print(f"candidate {candidate}: previous {previous['tag_name']}, upstream_sync {sync['tag_name']}")


if __name__ == "__main__":
	sys.exit(main())
