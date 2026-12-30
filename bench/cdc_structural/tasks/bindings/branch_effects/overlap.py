"""Check the value and FF dependencies of each bit under overlapping writes."""

import argparse
import json
from dataclasses import dataclass
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from . import check_labels as oracle
    from .split import Split
else:
    import check_labels as oracle
    from split import Split


@dataclass(frozen=True)
class Pattern:
    left: int
    right: int
    update: str
    # Each declared subscript maps to (then value, else value).
    bits: dict[int, tuple[str, str]]


PATTERNS = {
    "middle": Pattern(
        3,
        0,
        "if (sel) saved[3:2] = {data_in, ~data_in}; else saved[2:1] = {data_in, ~data_in};",
        {3: ("p", "u"), 2: ("~p", "p"), 1: ("u", "~p"), 0: ("u", "u")},
    ),
    "unequal": Pattern(
        1,
        5,
        "if (sel) saved[1:3] = {data_in, 1'b0, data_in}; else saved[3:4] = {~data_in, data_in};",
        {1: ("p", "u"), 2: ("0", "u"), 3: ("p", "~p"), 4: ("u", "p"), 5: ("u", "u")},
    ),
    "whole_then": Pattern(
        7,
        4,
        "if (sel) saved = {data_in, ~data_in, data_in, 1'b0}; else saved[6:5] = {data_in, ~data_in};",
        {7: ("p", "u"), 6: ("~p", "p"), 5: ("p", "~p"), 4: ("0", "u")},
    ),
    "whole_else": Pattern(
        0,
        3,
        "if (sel) saved[1:2] = {data_in, ~data_in}; else saved = {1'b1, ~data_in, data_in, data_in};",
        {0: ("u", "1"), 1: ("p", "~p"), 2: ("~p", "p"), 3: ("u", "p")},
    ),
}


@dataclass(frozen=True)
class Overlap(Split):
    pattern: str

    @property
    def name(self):
        return f"{self.pattern}_{super().name}"

    @property
    def update(self):
        return PATTERNS[self.pattern].update

    @property
    def values(self):
        if self.scope == "saved" and self.site == "before":
            return "u", "u"
        return PATTERNS[self.pattern].bits[self.observed]

    @property
    def pin_roles(self):
        yes, no = self.values
        direct = {"p": "absent", "t": "absent", "u": "data"}
        selected = {
            "p": "data" if {yes, no} & {"p", "~p"} else "absent",
            "t": "control" if yes != no else "absent",
            "u": "data" if "u" in (yes, no) else "absent",
        }
        if self.scope == "saved":
            return {"q": direct, "snapshot": selected}
        return {"q": selected, "snapshot": direct}

    def expected(self, p, t, u):
        # A procedural if takes the else branch on X and Z.
        values = {"p": p, "~p": {"0": "1", "1": "0"}.get(p, "x"), "u": u, "0": "0", "1": "1"}
        yes, no = self.values
        sample = values[yes if t == "1" else no]
        return u + sample if self.scope == "saved" else sample + u


def cases():
    for scope in ("saved", "argument", "local"):
        for name, pattern in PATTERNS.items():
            for bit in pattern.bits:
                yield Overlap(scope, "inner", "src", pattern.left, pattern.right, bit, name)
        yield Overlap(scope, "after", "dst", 3, 0, 2, "middle")
    for site, bit in (("before", 2), ("inside", 3), ("temporary", 1)):
        yield Overlap("saved", site, "src", 3, 0, bit, "middle")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep stimuli, netlists and proof logs")
    args = parser.parse_args()
    labels = Path(__file__).with_name("overlap_labels.csv")
    with TemporaryDirectory() as tmp:
        counts = oracle.verify(args.save or Path(tmp), cases(), labels)
    print(json.dumps(counts, indent=2))


if __name__ == "__main__":
    main()
