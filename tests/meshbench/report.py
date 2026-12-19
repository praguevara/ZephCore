"""Summarize MeshBench results: a verdict per case, then the observed relay traffic."""
import argparse
from fnmatch import fnmatchcase
import json
from pathlib import Path
import re
from statistics import median
import sys
import xml.etree.ElementTree as ET

# A failure raised by an assertion or pytest.fail() is a finding about the firmware; any other
# exception, a setup/teardown error or missing evidence points at the harness or the runner.
FUNCTIONAL_TYPES = ("AssertionError", "Failed")
# pytest ends a failure's traceback with "<file>:<line>: <exception type>".
TRACEBACK_TYPE = re.compile(r":\d+: ([\w.]+)\s*$")
EVIDENCE_CLASSES = ("test_relay", "test_bbs")

PASSED = "passed"
FUNCTIONAL = "functional failure"
INFRASTRUCTURE = "infrastructure error"
EXPECTED_SKIP = "expected skip"
UNEXPECTED_SKIP = "unexpected skip"
MISSING = "missing"
OK_STATES = (PASSED, EXPECTED_SKIP)


def case_id(module, name):
	return f"{module}.py::{name}"


def scenario(name):
	"""The results/ directory a test writes to."""
	if "[" in name:
		return name.split("[", 1)[1].rstrip("]")
	return name.removeprefix("test_")


def matches(cid, pattern):
	"""fnmatch with '*' and '?' only: '[' in a pytest id is literal."""
	return fnmatchcase(cid, pattern.replace("[", "[[]"))


def read_collected(lab):
	path = lab / "collected.txt"
	if not path.exists():
		return []
	ids = []
	for line in path.read_text().splitlines():
		if "::" not in line:
			continue
		path_part, name = line.strip().split("::", 1)
		ids.append(case_id(Path(path_part).stem, name))
	return ids


def classify(test, lab, expect_skip):
	module = test.attrib.get("classname", "").rsplit(".", 1)[-1]
	name = test.attrib["name"]
	cid = case_id(module, name)
	outcome = next((e for e in test if e.tag in ("failure", "error", "skipped")), None)
	if outcome is None:
		if module in EVIDENCE_CLASSES and not (lab / "results" / scenario(name) / "engine.log").exists():
			return cid, INFRASTRUCTURE, "no engine.log in results"
		return cid, PASSED, ""
	message = outcome.attrib.get("message", "").splitlines()[0] if outcome.attrib.get("message") else ""
	if outcome.tag == "skipped":
		state = EXPECTED_SKIP if any(matches(cid, p) for p in expect_skip) else UNEXPECTED_SKIP
		return cid, state, message
	if outcome.tag == "failure" and exception_type(outcome) in FUNCTIONAL_TYPES:
		return cid, FUNCTIONAL, message
	return cid, INFRASTRUCTURE, message


def exception_type(outcome):
	match = TRACEBACK_TYPE.search((outcome.text or "").strip())
	return match.group(1) if match else ""


def verdict(lab, expect_skip):
	"""Return [(case id, state, detail)], in JUnit order, then collected cases JUnit lacks."""
	junit = lab / "report.xml"
	collected = read_collected(lab)
	if not junit.exists():
		rows = [("(run)", INFRASTRUCTURE, "no JUnit report")]
		return rows + [(cid, MISSING, "not run") for cid in collected]
	try:
		tests = list(ET.parse(junit).iter("testcase"))
	except ET.ParseError as e:
		return [("(run)", INFRASTRUCTURE, f"unreadable JUnit report: {e}")]
	rows = [classify(t, lab, expect_skip) for t in tests]
	seen = {r[0] for r in rows}
	rows += [(cid, MISSING, "collected but absent from JUnit") for cid in collected if cid not in seen]
	if not collected:
		rows.append(("(run)", INFRASTRUCTURE, "no case inventory (collected.txt)"))
	return rows


def print_verdict(rows):
	counts = {}
	for _, state, _ in rows:
		counts[state] = counts.get(state, 0) + 1
	ok = all(state in OK_STATES for _, state, _ in rows)
	print(f"## MeshBench verdict: {'PASS' if ok else 'FAIL'}")
	print(" · ".join(f"{state}: {n}" for state, n in sorted(counts.items())))
	print("\n| Case | Verdict | Detail |")
	print("|---|---|---|")
	for cid, state, detail in rows:
		cell = detail.replace("|", "\\|")
		print(f"| {cid} | {state} | {cell} |")
	return ok


def durations(lab):
	"""Return [(case id, seconds)] of the cases that ran; none for an unreadable or absent JUnit."""
	try:
		tests = list(ET.parse(lab / "report.xml").iter("testcase"))
	except (FileNotFoundError, ET.ParseError):
		return []
	return [(case_id(t.attrib.get("classname", "").rsplit(".", 1)[-1], t.attrib["name"]), float(t.attrib.get("time", 0)))
		for t in tests if t.find("skipped") is None]


def print_repeats(root, attempts, expect_skip):
	"""One row per case over the labs under root, one lab per independent attempt of the same commit."""
	labs = sorted(p for p in root.iterdir() if p.is_dir()) if root.is_dir() else []
	states, seconds = {}, {}
	for lab in labs:
		for cid, state, _ in verdict(lab, expect_skip):
			states.setdefault(cid, []).append(state)
		for cid, spent in durations(lab):
			seconds.setdefault(cid, []).append(spent)
	ok = len(labs) == attempts and all(len(s) == attempts and set(s) <= set(OK_STATES) for s in states.values())
	print(f"## MeshBench repeats: {'PASS' if ok else 'FAIL'}")
	print(f"Attempts with evidence: {len(labs)} of {attempts}")
	print("\n| Case | Passed | Other verdicts | Seconds min / median / max |")
	print("|---|---|---|---|")
	for cid, found in states.items():
		other = [s for s in found if s != PASSED]
		summary = ", ".join(f"{s}: {other.count(s)}" for s in sorted(set(other)))
		spent = seconds.get(cid)
		spread = f"{min(spent):.0f} / {median(spent):.0f} / {max(spent):.0f}" if spent else "—"
		print(f"| {cid} | {found.count(PASSED)}/{attempts} | {summary or '—'} | {spread} |")
	return ok


def summarize_relay(lab):
	print("\n## RAK4631 · MeshBench relay traffic")
	print("| Case | pytest | Alice TX | Relays TX | Bob RX | First delivery (engine ms) | Test image SHA-256 |")
	print("|---|---|---:|---:|---:|---:|---|")
	rows = {}
	for test in ET.parse(lab / "report.xml").iter("testcase"):
		if test.attrib.get("classname", "").rsplit(".", 1)[-1] != "test_relay":
			continue
		case = scenario(test.attrib["name"])
		result = next((e.tag for e in test if e.tag in ("failure", "error", "skipped")), "passed")
		out = lab / "results" / case
		if result == "skipped" or not (out / "images.json").exists():
			print(f"| {case} | {result} | — | — | — | — | — |")
			continue
		images = json.loads((out / "images.json").read_text())
		if case in ("companion", "interop", "relayed_interop", "remote_admin"):
			if case in ("relayed_interop", "remote_admin") and (out / "events.json").exists():
				events = json.loads((out / "events.json").read_text())
				forwarded = sum(1 for e in events if e["kind"] == "tx" and e["from_"] == "Relay")
				digest = f"`{images['Alice']}` / `{images['Relay']}`"
				print(f"| {case} | {result} | — | {forwarded} | — | — | {digest} |")
			else:
				print(f"| {case} | {result} | — | — | — | — | `{images['Alice']}` |")
			continue
		digest = images["Relay"]
		sizes = json.loads((out / "sizes.json").read_text()) if (out / "sizes.json").exists() else {}
		uf2_bytes = sizes.get("Relay")
		sent = forwarded = received = 0
		delay = "—"
		for path in sorted(out.glob("events*.json"), key=lambda p: (len(p.name), p.name)):
			events = json.loads(path.read_text())
			for tx in events:
				if tx["kind"] != "tx" or tx["from_"] != "Alice" or not tx["detail"].startswith("116 bytes,"):
					continue
				sent += 1
				for e in events:
					if e["message_id"] != tx["message_id"]:
						continue
					if e["kind"] == "tx" and e["from_"] in ("Relay", "Relay2"):
						forwarded += 1
					if e["kind"] == "rx" and e["to"] == "Bob":
						received += 1
						if delay == "—":
							delay = e["at_ms"] - tx["at_ms"]
		rows[case] = {"result": result, "sent": sent, "forwarded": forwarded, "received": received,
			"delay": delay, "uf2_bytes": uf2_bytes}
		print(f"| {case} | {result} | {sent} | {forwarded} | {received} | {delay} | `{digest}` |")

	cand = rows.get("candidate")
	refs = [r for r in ("stable", "upstream") if r in rows]
	if cand and refs:
		print("\n### Candidate vs reference")
		print("| Reference | Candidate | Reference status | Relays TX (cand / ref) | First delivery (cand vs ref, ms) | UF2 size (cand vs ref, B) |")
		print("|---|---|---|---|---|---|")
		for ref_name in refs:
			ref = rows[ref_name]
			if isinstance(cand["delay"], int) and isinstance(ref["delay"], int):
				delta = cand["delay"] - ref["delay"]
				sign = "+" if delta > 0 else ""
				latency = f"{cand['delay']} vs {ref['delay']} ({sign}{delta})"
			else:
				latency = f"{cand['delay']} vs {ref['delay']}"
			if isinstance(cand["uf2_bytes"], int) and isinstance(ref["uf2_bytes"], int):
				sdelta = cand["uf2_bytes"] - ref["uf2_bytes"]
				ssign = "+" if sdelta > 0 else ""
				size_cmp = f"{cand['uf2_bytes']} vs {ref['uf2_bytes']} ({ssign}{sdelta})"
			else:
				size_cmp = "—"
			print(f"| {ref_name} | {cand['result']} | {ref['result']} | {cand['forwarded']} / {ref['forwarded']} | {latency} | {size_cmp} |")

	mem_path = lab / "memory.json"
	if mem_path.exists():
		mem = json.loads(mem_path.read_text())
		if mem:
			print("\n### Firmware memory (RAK4631)")
			print("| Role | Flash (B) | RAM (B) | text | data | bss | UF2 (B) |")
			print("|---|---:|---:|---:|---:|---:|---:|")
			for role, m in mem.items():
				print(f"| {role} | {m['flash']} | {m['ram']} | {m['text']} | {m['data']} | {m['bss']} | {m['uf2']} |")


def main(argv=None):
	parser = argparse.ArgumentParser(description=__doc__)
	parser.add_argument("lab", type=Path)
	parser.add_argument("--expect-skip", action="append", default=[], metavar="PATTERN",
		help="pattern (file.py::test[case], '*' wildcard) of a skip this profile expects")
	parser.add_argument("--check", action="store_true", help="exit 1 unless every case passed or skipped as expected")
	parser.add_argument("--repeats", type=int, metavar="N",
		help="lab holds one lab directory per attempt; summarize the N attempts per case")
	args = parser.parse_args(argv)
	if args.repeats:
		ok = print_repeats(args.lab, args.repeats, args.expect_skip)
		return 0 if ok or not args.check else 1
	rows = verdict(args.lab, args.expect_skip)
	ok = print_verdict(rows)
	if any(cid.startswith("test_relay.py::") and state != MISSING for cid, state, _ in rows):
		summarize_relay(args.lab)
	return 0 if ok or not args.check else 1


if __name__ == "__main__":
	sys.exit(main())
