"""Summarize observed relay traffic alongside the pytest verdict."""
import json
from pathlib import Path
import sys
import xml.etree.ElementTree as ET


def summarize(lab):
	print("## RAK4631 · MeshBench")
	print("| Case | pytest | Alice TX | Relays TX | Bob RX | First delivery (engine ms) | Test image SHA-256 |")
	print("|---|---|---:|---:|---:|---:|---|")
	rows = {}
	for test in ET.parse(lab / "report.xml").iter("testcase"):
		case = test.attrib["name"].split("[")[-1].rstrip("]")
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


if __name__ == "__main__":
	summarize(Path(sys.argv[1]))
