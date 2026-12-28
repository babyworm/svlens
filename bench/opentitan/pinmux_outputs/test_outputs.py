"""Check the pin inventory and reject incomplete or unrelated CDC evidence."""

import json
import tempfile
import unittest
from pathlib import Path

if __package__:
    from . import grade
else:
    import grade


class OutputTest(unittest.TestCase):
    def test_all_pads_have_distinct_selectors_and_both_witnesses(self):
        pads = [
            f"IO{bank}{n}"
            for bank, count in (("A", 9), ("B", 13), ("C", 13), ("R", 14))
            for n in range(count)
            if bank != "R" or n not in (8, 9)
        ]
        rows = grade.labels()
        for k, pad in enumerate(pads):
            for kind in ("out", "oe"):
                row = rows[f"top_earlgrey.mio_{kind}_o[{k}]"]
                self.assertEqual((row["pad"], int(row["index"])), (pad, k))
                self.assertEqual(int(row["outsel_offset"], 16), 0x278 + 4 * k)
                self.assertEqual(
                    (row["select_a"], row["clock_a"], row["reset_value"]),
                    ("3", "clk_io_div4_peri", "0"),
                )
                if kind == "out":
                    self.assertEqual(row["ff_a"], "top_earlgrey.u_gpio.cio_gpio_q[0]")
                    self.assertEqual(
                        (row["select_b"], row["clock_b"]), ("65", "clk_aon_powerup")
                    )
                    self.assertEqual(
                        row["ff_b"], "top_earlgrey.u_pwm_aon.u_pwm_core.phase_ctr_q[15]"
                    )
                else:
                    self.assertEqual(
                        row["ff_a"], "top_earlgrey.u_gpio.cio_gpio_en_q[0]"
                    )
                    self.assertEqual(
                        (row["select_b"], row["clock_b"]), ("41", "clk_io_div2_peri")
                    )
                    self.assertEqual(
                        row["ff_b"],
                        "top_earlgrey.u_spi_host1.u_spi_core.u_fsm.csb_q[0]",
                    )

    def test_grade_requires_both_ff_banks_and_clock_evidence(self):
        gpio = "top_earlgrey.u_gpio.cio_gpio_en_q"
        spi = "top_earlgrey.u_spi_host1.u_spi_core.u_fsm.gen_csb_gen[0].csb_q"
        port = "top_earlgrey.mio_oe_o[46]"
        row = {
            "rule": "Port_output",
            "dest": port,
            "path": [gpio, spi],
            "category": "CAUTION",
            "rationale": f"{gpio} (clk_io_div4_peri), {spi} (clk_io_div2_peri)",
        }
        wrong = dict(row, rationale=row["rationale"].replace("div2", "div4"))
        self.assertEqual(grade.compare([wrong])["incomplete"], [port])
        self.assertEqual(grade.compare([dict(row, path=[gpio])])["incomplete"], [port])
        self.assertEqual(grade.compare([row, row])["duplicate"], [port])
        self.assertEqual(
            grade.compare([dict(row, dest=port.replace("46", "47"))])["extra"],
            ["top_earlgrey.mio_oe_o[47]"],
        )
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "report"
            data = json.dumps(
                {
                    "crossings": [
                        row,
                        dict(row, rule="Ac_cdc03"),
                        dict(row, dest="top_earlgrey.dio_oe_o[1]"),
                    ]
                }
            )
            for content in (
                data,
                f'<script id="report-data" type="application/json">{data}</script>',
            ):
                path.write_text(content)
                result = grade.compare(grade.read_report(path))
                self.assertEqual((result["verified"], len(result["missing"])), (1, 93))
                self.assertEqual(result["duplicate"] + result["extra"], [])


if __name__ == "__main__":
    unittest.main()
