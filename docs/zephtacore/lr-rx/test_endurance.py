"""Host tests for the passive and active LR1110 lab runner."""
import contextlib
import io
import unittest
from types import SimpleNamespace
from unittest.mock import patch

import endurance


class EnduranceTest(unittest.TestCase):
    def setUp(self):
        self.args = SimpleNamespace(seconds=0, send=None)
        self.stream = io.StringIO()
        self.enter = contextlib.ExitStack()
        self.addCleanup(self.enter.close)
        self.enter.enter_context(contextlib.redirect_stdout(self.stream))
        self.enter.enter_context(contextlib.redirect_stderr(io.StringIO()))
        self.enter.enter_context(patch.object(endurance.time, "sleep"))
        self.sender = self.enter.enter_context(patch.object(endurance.serial, "Serial"))
        self.run_probe = self.enter.enter_context(patch.object(endurance.probe, "run", return_value=3))
        self.enter.enter_context(patch.object(endurance.probe, "expect"))
        self.sample = self.enter.enter_context(patch.object(endurance.probe, "sample", return_value=[2]))
        self.ask = self.enter.enter_context(patch.object(endurance.probe, "ask", return_value="R 0 0 3"))
        self.values = [0] * (len(endurance.monitor.fields) + 1)
        self.enter.enter_context(patch.object(endurance.monitor, "read_hist", return_value=self.values))

    def test_passive(self):
        endurance.run(None, self.args, None)
        self.sender.assert_not_called()
        self.assertEqual(len(self.stream.getvalue().splitlines()), 2)

    def test_active(self):
        self.args.send = "tx"
        endurance.run(None, self.args, io.StringIO())
        self.run_probe.assert_called_once()
        self.assertEqual(self.run_probe.call_args.args[2].send, "MTTM")

    def test_no_matches_captures_irq_progress(self):
        self.args.send = "tx"
        self.run_probe.return_value = 0
        for delta, reason in [(0, "no IRQ edges"), (1, "IRQ activity")]:
            with self.subTest(delta=delta):
                after = self.values.copy()
                after[1 + endurance.monitor.fields.index("edges")] += delta
                endurance.monitor.read_hist.side_effect = [self.values, after]
                with self.assertRaisesRegex(RuntimeError, reason):
                    endurance.run(None, self.args, io.StringIO())
                self.assertEqual(self.ask.call_args.args[1], "first")

    def test_fault_stops_before_tx(self):
        for field in ("busy_fail", "recover", "read_fail"):
            with self.subTest(field=field):
                index = endurance.monitor.fields.index(field) + 1
                self.values[index] = 1
                with self.assertRaisesRegex(RuntimeError, "Driver fault"):
                    endurance.run(None, self.args, io.StringIO())
                self.values[index] = 0
                self.sender.assert_not_called()

    def test_wrong_mode(self):
        self.ask.return_value = "R 0 0 2"
        with self.assertRaisesRegex(RuntimeError, "mode 3"):
            endurance.run(None, self.args, io.StringIO())
        self.sender.assert_not_called()


if __name__ == "__main__":
    unittest.main()
