"""Reject inconclusive LR1110 hardware comparisons."""
from pathlib import Path
import unittest

from irq_race import parse, verify


class IrqRaceTest(unittest.TestCase):
    def setUp(self):
        rows = Path(__file__).with_name("irq-old.txt").read_text().splitlines()
        self.before, _, self.after = [parse(row) for row in rows if row.startswith("X ")][:3]

    def test_control_from_hardware(self):
        verify(self.before, self.after, "old")

    def test_selective_requires_dio_and_both_late_bits(self):
        # Synthetic expected status based on the control, not a hardware result.
        row = self.after.copy()
        row[1], row[10], row[12], row[14] = 1, 0x400010, 0x440, 1
        verify(self.before, row, "new")
        for index, value in [(14, 0), (12, 0x400), (12, 0), (11, 1), (15, 0), (5, 16)]:
            with self.subTest(index=index, value=value):
                broken = row.copy()
                broken[index] = value
                with self.assertRaises(RuntimeError):
                    verify(self.before, broken, "new")


if __name__ == "__main__":
    unittest.main()
