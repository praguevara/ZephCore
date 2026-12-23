"""Pins the release selection and the rewrite of tests/meshbench/update_references.py."""

import importlib.util
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tests/meshbench/update_references.py"
spec = importlib.util.spec_from_file_location("update_references", SCRIPT)
refs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(refs)

DIGEST = "ab" * 32


def release(tag, draft=False, assets=()):
	return {"tag_name": tag, "draft": draft, "assets": list(assets)}


def asset(name, digest="sha256:" + DIGEST):
	return {"name": name, "digest": digest, "browser_download_url": "https://example.invalid/" + name}


class UpdateReferencesTests(unittest.TestCase):
	def test_candidate_version_is_the_cmake_firmware_version(self):
		cmake = 'x\nset(ZEPHCORE_FIRMWARE_VERSION "1.19.1-ztc.1")\ny\n'
		self.assertEqual(refs.candidate_version(cmake), "1.19.1-ztc.1")

	def test_previous_is_the_newest_published_release_below_the_candidate(self):
		releases = [release("1.19.1-ztc.1"), release("1.19.0-ztc.1"), release("1.18.2-ztc.10"),
			release("1.18.2-zephcore"), release("1.19.0-ztc.2", draft=True)]
		self.assertEqual(refs.previous_release(releases, "1.19.1-ztc.1")["tag_name"], "1.19.0-ztc.1")
		self.assertEqual(refs.previous_release(releases, "1.19.2-ztc.1")["tag_name"], "1.19.1-ztc.1")
		self.assertEqual(refs.previous_release(releases, "1.19.0-ztc.1")["tag_name"], "1.18.2-ztc.10")

	def test_previous_without_an_older_release_fails(self):
		with self.assertRaises(ValueError):
			refs.previous_release([release("1.19.1-ztc.1")], "1.19.1-ztc.1")

	def test_last_sync_is_the_newest_zephcore_tag(self):
		tags = ["1.9.0-zephcore", "1.19.1-zephcore", "1.19.0-zephcore", "1.19.1-ztc.1", "repeater-v1.14.1"]
		self.assertEqual(refs.last_sync(tags), "1.19.1-zephcore")
		with self.assertRaises(ValueError):
			refs.last_sync(["1.19.1-ztc.1"])

	def test_pin_takes_the_repeater_uf2_only(self):
		rel = release("1.19.1-zephcore", assets=[asset("rak4631-companion-e6da09f.uf2"),
			asset("rak4631-repeater-e6da09f.zip"), asset("rak4631-repeater-e6da09f.uf2")])
		self.assertEqual(refs.pin(rel, refs.UPSTREAM_ASSET),
			(DIGEST, "https://example.invalid/rak4631-repeater-e6da09f.uf2"))
		rel = release("1.19.1-ztc.1", assets=[asset("rak4631-repeater-zephtacore-607fec3.uf2")])
		self.assertEqual(refs.pin(rel, refs.FORK_ASSET)[0], DIGEST)

	def test_pin_without_a_sha256_fails(self):
		for digest in (None, "sha1:" + DIGEST[:40], "sha256:short"):
			rel = release("1.19.1-zephcore", assets=[asset("rak4631-repeater-e6da09f.uf2", digest)])
			with self.assertRaises(ValueError):
				refs.pin(rel, refs.UPSTREAM_ASSET)

	def test_rewrite_replaces_one_line_only(self):
		text = "# previous.uf2 note\nstable.uf2 old url\nprevious.uf2 old url\n"
		self.assertEqual(refs.rewrite(text, "previous.uf2", DIGEST, "https://new"),
			f"# previous.uf2 note\nstable.uf2 old url\nprevious.uf2 {DIGEST} https://new\n")
		with self.assertRaises(ValueError):
			refs.rewrite(text, "upstream_sync.uf2", DIGEST, "https://new")

	def test_checked_in_references_are_pinned(self):
		files = []
		for line in refs.REFERENCES.read_text().splitlines():
			if not line or line.startswith("#"):
				continue
			file, digest, url = line.split(" ")
			self.assertRegex(digest, r"^[0-9a-f]{64}$")
			self.assertTrue(url.startswith("https://"), url)
			files.append(file)
		self.assertEqual(len(files), len(set(files)))
		self.assertLessEqual({"stable.uf2", "upstream.uf2", "previous.uf2", "upstream_sync.uf2"}, set(files))


if __name__ == "__main__":
	unittest.main()
