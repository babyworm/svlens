"""Print independently replayed indexed-read windows and mapped mux inputs as CSV."""

import csv
import itertools
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4]))
from bench.cdc_structural.routes.index_reads.check_reads import (
    READERS,
    design,
    labels,
    mapped_pins,
    replay,
)

FIELDS = ["name", "range", "index", "op", "width", "at00", "at01", "at10", "at11", "slang_extra", "native_extra"]


def candidates():
    for n, lower in ((8, 0), (7, 0), (8, 1), (8, 4), (5, 0)):
        for w in (2, 3):
            for free in ((0,), (1,), (2,), (0, 1), (1, 2), (0, 2)):
                # Address bits are independent here. The curated cases also cover repeated bits.
                bits = {b: (1 if free == (1,) else k) for k, b in enumerate(free)}
                for base in range(lower, lower + n):
                    if any(base >> b & 1 for b in free):
                        continue
                    digits = (f"addr[{bits[i]}]" if i in bits else f"1'b{base >> i & 1}"
                              for i in reversed(range(max(3, base.bit_length()))))
                    index = "{" + ",".join(digits) + "}"
                    selections = [base + sum(((a >> k) & 1) << b for b, k in bits.items()) for a in range(4)]
                    for up, down in itertools.product((False, True), repeat=2):
                        left, right = (lower, lower+n-1) if up else (lower+n-1, lower)
                        # The rightmost declared bit is always local offset zero.
                        lo = [x - lower - (w-1 if down else 0) for x in selections]
                        starts = [n-w-x if up else x for x in lo]
                        if min(starts) < 0 or max(starts) + w > n:
                            continue
                        name = f"r{left}_{right}_{'minus' if down else 'plus'}{w}_{base}_{sum(1 << b for b in free)}"
                        row = {"name": name, "range": f"{left}:{right}", "index": index,
                               "op": "-:" if down else "+:", "width": str(w)}
                        row.update({f"at{a:02b}": str(x) for a, x in enumerate(starts)})
                        yield row, n, w, starts


def reference(path):
    with path.open(newline="") as stream:
        rows = csv.DictReader(stream)
        if rows.fieldnames != FIELDS:
            raise ValueError("Unexpected sweep header")
        for row, (case, n, w, starts) in zip(rows, candidates(), strict=True):
            if None in row or None in row.values() or any(row[k] != v for k, v in case.items()):
                raise ValueError(f"Mismatched reference for {case['name']}")
            yield row, n, w, starts


def verify():
    for row, n, w, starts in candidates():
        with tempfile.TemporaryDirectory(prefix="read_sweep_") as folder:
            tmp = Path(folder)
            (tmp / "top.sv").write_text(design(row, n, w, False))
            settled = labels(row, n, w, starts, "settled")
            if replay(tmp, "top.sv", n, w, starts) != settled:
                raise ValueError(f"{row['name']}: wrong RTL capture")
            for view in READERS:
                pins = mapped_pins(tmp, view)
                # Extra data paths are allowed. A missing active path or any
                # change to the selector inputs would need a different schema.
                extra = sorted(pins["payload"] - settled["payload"])
                row[view + "_extra"] = " ".join(f"{i}>{j}" for i, j, _ in extra)
                if labels(row, n, w, starts, view) != pins or replay(tmp, "gates.sv", n, w, starts) != settled:
                    raise ValueError(f"{row['name']}: inconsistent {view} map or capture")
        yield row


if __name__ == "__main__":
    verified = list(verify())
    writer = csv.DictWriter(sys.stdout, fieldnames=FIELDS, lineterminator="\n")
    writer.writeheader()
    writer.writerows(verified)
