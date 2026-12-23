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


def percentile(values, pct):
	"""Return linear-interpolated percentile (0..100) for a non-empty sequence."""
	ordered = sorted(values)
	if len(ordered) == 1:
		return ordered[0]
	pos = (len(ordered) - 1) * pct / 100.0
	low = int(pos)
	high = min(low + 1, len(ordered) - 1)
	frac = pos - low
	return ordered[low] + (ordered[high] - ordered[low]) * frac


def _relay_message_metrics(out):
	sent_ids = []
	delivered_first = {}
	delivered_count = {}
	forwarded = 0
	floods = {}
	if out.name == "soak" and (out / "diagnosis.json").exists():
		floods = {d["round"]: d["flood_packet"] for d in json.loads((out / "diagnosis.json").read_text())
			if "flood_packet" in d}
	for path in sorted(out.glob("events*.json"), key=lambda p: (len(p.name), p.name)):
		events = json.loads(path.read_text())
		flood = floods.get(int(path.stem.split("-")[-1]) if "-" in path.stem else 0)
		for tx in events:
			if tx["kind"] != "tx" or tx["from_"] != "Alice" or not tx["detail"].startswith("116 bytes,"):
				continue
			if flood is not None and tx["packet_id"] != flood:
				continue
			mid = tx["message_id"]
			sent_ids.append(mid)
			for e in events:
				if e["message_id"] != mid:
					continue
				if e["kind"] == "tx" and e["from_"] in ("Relay", "Relay2"):
					forwarded += 1
				if e["kind"] == "rx" and e["to"] == "Bob":
					delivered_count[mid] = delivered_count.get(mid, 0) + 1
					latency = e["at_ms"] - tx["at_ms"]
					if mid not in delivered_first or latency < delivered_first[mid]:
						delivered_first[mid] = latency
	unique = len(delivered_first)
	dups = sum(c - 1 for c in delivered_count.values() if c > 1)
	losses = sum(1 for mid in sent_ids if mid not in delivered_first)
	latencies = list(delivered_first.values())
	return {
		"sent": len(sent_ids),
		"unique": unique,
		"dups": dups,
		"forwarded": forwarded,
		"losses": losses,
		"latencies": latencies,
		"delay": latencies[0] if latencies else "—",
	}


def _clock_drift_summary(out):
	"""Return firmware-vs-engine ratio from timing.json when samples span >= 2 s of engine time."""
	path = out / "timing.json"
	if not path.exists():
		return "—"
	rounds = json.loads(path.read_text())
	ratios = []
	for rnd in rounds:
		ref = rnd.get("reference_before_advert")
		checks = rnd.get("clock_checks") or []
		if ref and checks and "uptime_secs" in ref and "uptime_secs" in checks[-1]:
			dt_engine = (checks[-1]["engine_reply_ms"] - ref["engine_sent_ms"]) / 1000.0
			dt_fw = checks[-1]["uptime_secs"] - ref["uptime_secs"]
			if dt_engine >= 2.0 and dt_fw >= 0:
				ratios.append(dt_fw / dt_engine)
		for marks in (rnd.get("relays") or {}).values():
			samples = [marks[k] for k in ("rx", "tx", "tx_done") if k in marks and "uptime_secs" in marks[k]]
			if len(samples) >= 2:
				dt_engine = (samples[-1]["engine_reply_ms"] - samples[0]["engine_sent_ms"]) / 1000.0
				dt_fw = samples[-1]["uptime_secs"] - samples[0]["uptime_secs"]
				if dt_engine >= 2.0 and dt_fw >= 0:
					ratios.append(dt_fw / dt_engine)
	if not ratios:
		return "—"
	return f"{median(ratios):.2f}x"


def summarize_relay(lab):
	print("\n## RAK4631 · MeshBench relay traffic")
	print("| Case | pytest | Alice TX | Relays TX | Bob RX | First delivery (engine ms) | Test image SHA-256 |")
	print("|---|---|---:|---:|---:|---:|---|")
	rows = {}
	message_rows = []
	companion_rows = []
	for test in ET.parse(lab / "report.xml").iter("testcase"):
		if test.attrib.get("classname", "").rsplit(".", 1)[-1] != "test_relay":
			continue
		case = scenario(test.attrib["name"])
		wall_s = float(test.attrib.get("time", 0))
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
			msg_path = out / "messages.json"
			if msg_path.exists():
				for entry in json.loads(msg_path.read_text()):
					if entry.get("step") != "message":
						continue
					t0 = entry.get("engine_ms")
					rx_ms = entry.get("received_ms")
					ack_ms = entry.get("ack_ms")
					rx_lat = f"{rx_ms - t0}" if isinstance(t0, int) and isinstance(rx_ms, int) else "—"
					ack_lat = f"{ack_ms - t0}" if isinstance(t0, int) and isinstance(ack_ms, int) else "—"
					companion_rows.append((case, f"{entry.get('source', '?')} -> {entry.get('dest', '?')}",
						entry.get("text", ""), "yes" if isinstance(rx_ms, int) else "no",
						"late (app timeout)" if entry.get("late_ack") else "yes" if isinstance(ack_ms, int) else "no", rx_lat, ack_lat))
			continue
		digest = images["Relay"]
		sizes = json.loads((out / "sizes.json").read_text()) if (out / "sizes.json").exists() else {}
		uf2_bytes = sizes.get("Relay")
		m = _relay_message_metrics(out)
		received = m["unique"] + m["dups"]
		rows[case] = {"result": result, "sent": m["sent"], "forwarded": m["forwarded"], "received": received,
			"delay": m["delay"], "uf2_bytes": uf2_bytes, "unique": m["unique"], "dups": m["dups"], "losses": m["losses"]}
		message_rows.append((case, m, wall_s, _clock_drift_summary(out)))
		print(f"| {case} | {result} | {m['sent']} | {m['forwarded']} | {received} | {m['delay']} | `{digest}` |")

	cand = rows.get("candidate")
	refs = [r for r in ("stable", "upstream", "previous", "upstream_sync") if r in rows]
	if cand and refs:
		print("\n### Candidate vs reference")
		print("| Reference | Candidate | Reference status | Relays TX (cand / ref) | First delivery (cand vs ref, ms) | UF2 size (cand vs ref, B; not ELF flash) |")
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

	if message_rows:
		print("\n### Relay delivery metrics (engine ms vs wall s)")
		print("| Case | Unique | Dups | Losses | Forwards | P50 / P95 / P99 (engine ms) | FW/engine clock | Wall (s) |")
		print("|---|---:|---:|---:|---:|---|---:|---:|")
		for case, m, wall_s, drift in message_rows:
			if m["latencies"]:
				spread = f"{percentile(m['latencies'], 50):.0f} / {percentile(m['latencies'], 95):.0f} / {percentile(m['latencies'], 99):.0f}"
			else:
				spread = "—"
			print(f"| {case} | {m['unique']} | {m['dups']} | {m['losses']} | {m['forwarded']} | {spread} | {drift} | {wall_s:.1f} |")

	if companion_rows:
		print("\n### Companion message metrics (per direction, engine ms)")
		print("| Case | Direction | Text | Delivered | ACK | RX latency (ms) | ACK latency (ms) |")
		print("|---|---|---|---|---|---:|---:|")
		for row in companion_rows:
			print(f"| {row[0]} | {row[1]} | `{row[2]}` | {row[3]} | {row[4]} | {row[5]} | {row[6]} |")

	soak_rows = [m["latencies"] for case, m, _, _ in message_rows if case == "soak" and len(m["latencies"]) >= 2]
	if soak_rows:
		lats = soak_rows[0]
		half = len(lats) // 2
		first_med = median(lats[:half])
		second_med = median(lats[half:])
		drift = second_med - first_med
		sign = "+" if drift > 0 else ""
		print("\n### Soak latency trend (engine ms)")
		print("| Rounds | First-half median | Second-half median | Drift | Min / Max |")
		print("|---:|---:|---:|---:|---|")
		print(f"| {len(lats)} | {first_med:.0f} | {second_med:.0f} | {sign}{drift:.0f} | {min(lats)} / {max(lats)} |")

	mem_path = lab / "memory.json"
	if mem_path.exists():
		mem = json.loads(mem_path.read_text())
		if mem:
			print("\n### Firmware memory (RAK4631 ELF vs UF2)")
			print("| Role | ELF Flash (B) | ELF RAM (B) | text | data | bss | UF2 (B) |")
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
