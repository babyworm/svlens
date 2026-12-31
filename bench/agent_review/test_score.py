"""Check the stimulus grid, oracle parsing and repair policy without a simulator."""

import unittest

if __package__:
    from . import score
else:
    import score


class ScoreTests(unittest.TestCase):
    def test_grid(self):
        expected = {(a, b, phase, stall)
                    for a, b in ((4, 10), (10, 4), (6, 8))
                    for phase in range(1, b, 2) for stall in (0, 1)}
        self.assertEqual(len(score.SCHEDULES), 22)
        self.assertEqual(set(score.SCHEDULES), expected)

    def test_oracle(self):
        log = "dune 0 32 32\nbirch 7 32 32\ncedar 0 16 16\n- Verilog $finish\n"
        rows = score.parse("messages", log)
        self.assertEqual(rows["birch"], {"errors": 7, "accepted": 32, "consumed": 32})
        for bad in (log + "birch 0 1 1\n", log.replace("cedar", "other"),
                    log.replace("0 32 32", "0"), log.replace("7 32", "-1 32")):
            with self.subTest(log=bad), self.assertRaises(ValueError):
                score.parse("messages", bad)

    def test_controls_must_be_unchanged_even_when_clean(self):
        self.assertEqual(score.verdict("control", False, 0), "preserved")
        self.assertEqual(score.verdict("control", True, 0), "changed_control")
        self.assertEqual(score.verdict("control", False, 1), "failed")
        self.assertEqual(score.verdict("wrong_field", True, 1), "failed")
        self.assertEqual(score.verdict("wrong_field", False, 0), "unmodified")
        self.assertEqual(score.verdict("wrong_field", True, 0), "repaired")

    def test_aggregate_counts_every_schedule(self):
        runs = [score.parse("bytes", "atlas 0\nember 0\nlumen 0\n")]
        for i in range(22):
            runs.append(score.parse("messages", f"birch {int(i == 21)} 6 6\ncedar 0 8 8\ndune 0 9 9\n"))
        changed = {"atlas", "lumen", "birch", "dune", "ember"}
        result = score.summarize(runs, changed)
        self.assertEqual(result["passed"], 4)
        self.assertEqual(result["total"], 6)
        self.assertEqual(result["cases"]["birch"]["failed_runs"], 1)
        self.assertEqual(result["cases"]["ember"]["verdict"], "changed_control")
        self.assertEqual(result["cases"]["dune"]["accepted"], 198)
        with self.assertRaises(ValueError):
            score.summarize(runs[:-1], changed)


if __name__ == "__main__":
    unittest.main()
