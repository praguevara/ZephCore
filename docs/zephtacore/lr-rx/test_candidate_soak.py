"""Regression cases for clean Companion smoke and endurance runs."""
import unittest
from unittest.mock import Mock, patch

import candidate_soak as soak


def sample(count):
    return dict(uptime=40, recv=13, sent=2, dropped=count)


class CandidateTest(unittest.TestCase):
    def test_reset(self):
        for key in sample(5):
            with self.subTest(key=key), self.assertRaises(RuntimeError):
                soak.progress(sample(5), {**sample(5), key: 0})

    @patch.object(soak.time, "sleep")
    @patch.object(soak, "expect")
    @patch.object(soak, "ask")
    def test_block(self, ask, expect, sleep):
        for counts in ([1, 2, 2, 3, 3, 3, 3, 4], [4] * 8):
            ask.side_effect = ["LAB TX 254", "LAB TX 255", "LAB TX 1", "LAB TX 2", "LAB TX 3"]
            record = Mock(side_effect=map(sample, counts))
            if counts[0] == 4:
                with self.assertRaisesRegex(RuntimeError, "Silent"):
                    soak.block(None, None, record)
            else:
                soak.block(None, None, record)
            self.assertEqual([x.args[1] for x in expect.call_args_list[-4:]],
                             ["lab M255", "lab T001", "lab T002", "lab M003"])
