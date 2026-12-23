"""Check that CI keeps the selected inventory and the comparison baselines."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "meshbench"))
from ci_matrix import plan


class MatrixTests(unittest.TestCase):
	def test_reference_comparison_and_new_cases(self):
		cases = ["candidate", "stable", "upstream", "new", "diamond", "soak"]
		jobs = plan("relay", cases, set())
		self.assertEqual(jobs[0]["cases"], "candidate,stable,upstream")
		self.assertCountEqual([c for j in jobs for c in j["cases"].split(",")], cases)

	def test_bbs_disjoint_groups(self):
		cases = ["bbs_lite_rotation", "bbs_sync_chain_3nodes", "bbs_sync_mesh_4bbs", "bbs_sync_window_32"]
		self.assertEqual(plan("bbs", cases, set())[0]["cases"], cases[0])
		self.assertEqual([j["cases"] for j in plan("bbs-multi", cases, set())], cases[1:3])
		with self.assertRaises(ValueError):
			plan("bbs", cases, {cases[1]})

	def test_exact_ids_and_repeats(self):
		cases = ["interop", "relayed_interop", "diamond"]
		self.assertEqual(plan("relay", cases, {"interop"})[0]["cases"], "interop")
		self.assertEqual(plan("relay", cases, set(), True), [{"name": "attempt", "cases": ",".join(cases)}])
		with self.assertRaises(ValueError):
			plan("relay", cases, {"interop", "typo"})
