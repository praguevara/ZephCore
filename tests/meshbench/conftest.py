"""Select exact scenario names after pytest has applied the workflow's BBS shard."""
import os

import pytest


@pytest.hookimpl(trylast=True)
def pytest_collection_modifyitems(config, items):
	raw = os.getenv("ZTC_CASES", "")
	if not raw:
		return
	requested = {name.strip() for name in raw.split(",")}
	selected, deselected, found = [], [], set()
	for item in items:
		name = item.callspec.id if hasattr(item, "callspec") else item.name.removeprefix("test_")
		if name in requested:
			selected.append(item)
			found.add(name)
		else:
			deselected.append(item)
	if requested - found:
		raise pytest.UsageError(f"Unknown cases in this group: {sorted(requested - found)}")
	if "soak" in found and os.getenv("ZTC_SOAK") != "true":
		raise pytest.UsageError("Selecting soak requires soak=true")
	config.hook.pytest_deselected(items=deselected)
	items[:] = selected
