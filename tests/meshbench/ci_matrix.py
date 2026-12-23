"""Plan independent jobs from the actual pytest inventory."""
import json
import os
import subprocess
import sys

MULTI = {"bbs_sync_chain_3nodes", "bbs_sync_route_recovery", "bbs_sync_peer_revoke", "bbs_sync_mesh_4bbs"}
RELAY = {
	"references": {"candidate", "stable", "upstream", "previous", "upstream_sync"},
	"routes": {"diamond", "route_recovery"},
	"chains": {"chain", "mixed_chain", "collision_recovery"},
	"usb": {"channel_echo", "companion", "interop", "relayed_interop", "remote_admin"},
	"policy": {"off", "region_deny", "region_hot_toggle", "persistence"},
	"soak": {"soak"},
}


def group(suite, case):
	if suite == "relay":
		return next((key for key, names in RELAY.items() if case in names), "controls")
	if suite == "bbs" and not case.startswith("bbs_sync_"):
		return "local"
	return case


def plan(suite, inventory, requested, repeats=False):
	if suite in ("bbs", "bbs-multi"):
		inventory = [c for c in inventory if c != "bbs_sync_window_32" and (c in MULTI) == (suite == "bbs-multi")]
	if requested:
		missing = requested.difference(inventory)
		if missing:
			raise ValueError(f"Unknown cases for {suite}: {sorted(missing)}")
		inventory = [case for case in inventory if case in requested]
	groups = {}
	for case in inventory:
		key = "attempt" if repeats else group(suite, case)
		groups.setdefault(key, []).append(case)
	if not groups:
		raise ValueError(f"No cases for {suite}")
	return [{"name": key, "cases": ",".join(names)} for key, names in groups.items()]


if __name__ == "__main__":
	selected = os.environ["SUITE"]
	raw = os.environ.get("CASES", "")
	requested = {c.strip() for c in raw.split(",")} if raw else set()
	for suite, module in (("relay", "relay"), ("mt-official", "meshtastic_official"), ("bbs", "bbs"), ("bbs-multi", "bbs")):
		if selected not in ("full", suite):
			continue
		output = subprocess.check_output([sys.executable, "-m", "pytest", "--collect-only", "-q",
			f"tests/meshbench/test_{module}.py"], text=True)
		items = [line.split("::")[-1] for line in output.splitlines() if "::" in line]
		cases = [name.split("[", 1)[1][:-1] if "[" in name else name.removeprefix("test_") for name in items]
		if suite == "relay" and os.environ["SOAK"] != "true":
			cases.remove("soak")
		jobs = plan(suite, cases, requested, suite == "relay" and os.environ["REPEATS"] == "true")
		print(f"{suite}={json.dumps(jobs)}")
