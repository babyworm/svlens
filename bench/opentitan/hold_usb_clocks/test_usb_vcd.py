"""Exercise the VCD reader without a simulator, strobe log or generated RTL."""

import tempfile
import unittest
from collections import defaultdict
from pathlib import Path

if __package__:
    from . import usb_clocks
else:
    import usb_clocks


def before_wave():
    # Start high on USB. Deliberately put Q updates before clock lines in a tick.
    initial = {
        "clk_usb": "1", "clk_usb_i": "1", "clk_sys": "0", "clk_fast": "0", "observing": "0",
        "rst_usb_n": "1", "rst_sys_n": "1", "roots": "11111", "clk_status": "1",
        "slow_state": "0110", "fast_state": "01000", "fetch_en_o": "1010",
        "vbus": "0", "power": "0", "link_q": "000", "first_q": "000", "second_q": "000",
    }
    lines = ["$timescale 1ps $end", "$scope module replay $end"]
    changes = defaultdict(list)
    for name, bits in initial.items():
        width = len(bits)
        suffix = f" [{width - 1}:0]" if width > 1 else ""
        lines.append(f"$var wire {width} @{name} {name}{suffix} $end")
        changes[-2].append(f"b{bits} @{name}" if suffix else f"{bits}@{name}")
    lines.extend(["$upscope $end", "$enddefinitions $end"])
    changes[0] = ["1@observing"]
    for t, sig in ((1200, "vbus"), (2727, "power"), (2927, "link_q"),
                   (2929, "first_q"), (3329, "second_q")):
        for value in (1, 0):
            changes[t + 1200 * (1 - value)].append(
                f"b{value} @{sig}" if sig.endswith("_q") else f"{value}@{sig}")
    for start, period, clk, raw in ((27, 100, "clk_usb", "clk_usb_i"), (129, 200, "clk_sys", "clk_fast")):
        for i, t in enumerate(range(start, 4800, period)):
            bit = (i + int(clk == "clk_sys")) % 2
            changes[t].extend([f"{bit}@{clk}", f"{bit}@{raw}"])
    changes[4800] = []
    for t in sorted(changes):
        lines.extend([f"#{(usb_clocks.START + t) * 1000}", *changes[t]])
    return "\n".join(lines) + "\n"


class WaveTest(unittest.TestCase):
    def test_independent_waveform_and_mutations(self):
        before = next(r for r in usb_clocks.labels() if r["name"] == "before")
        original = before_wave()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "before.vcd"
            path.write_text(original)
            self.assertEqual(len(usb_clocks.check_vcd(path, before)), 36)
            for old, new in (
                ("1ps", "1ns"),
                ("@second_q second_q", "@first_q second_q"),
                ("b1 @first_q", "bx @first_q"),
                ("b1 @second_q", "b0 @second_q"),
                ("b1 @first_q", "b1 @second_q"),
                ("b1 @link_q", "b1 @first_q"),
                ("#3123148000", "#3123148000\n1@clk_sys\n1@clk_fast"),
                ("#3123148000", "#3123147000"),
                ("1@clk_sys", "0@clk_sys"),
                ("1@clk_fast", "0@clk_fast"),
                ("#3120221000", "#3120220500"),
                ("#3120221000", "#3120220000"),
                ("#3120248000", "#3120249000"),
                ("#3125021000", ""),
                # Both mutations preserve every post-edge strobe sample.
                ("#3123148000", "#3123146000\nb1 @first_q\n#3123147000\nb0 @first_q\n#3123148000"),
                ("#3123150000", "#3123149000\nb1 @first_q\n#3123150000"),
            ):
                with self.subTest(old=old, new=new):
                    self.assertIn(old, original)
                    path.write_text(original.replace(old, new, 1))
                    with self.assertRaises(ValueError):
                        usb_clocks.check_vcd(path, before)
