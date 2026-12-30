"""Replay the intended FF dependencies even when task expansion has stopped."""

from itertools import product
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from . import check_dynamic_index as check
    from . import check_labels as oracle
    from .dynamic_index import SITES, Sample, nested_write, wide_cases
else:
    import check_dynamic_index as check
    import check_labels as oracle
    from dynamic_index import SITES, Sample, nested_write, wide_cases


class Nested(Sample):
    @property
    def rtl(self):
        return nested_write(self.site)

    def expected(self, p, d, t, u, *addr):
        # mark() writes module state and returns the inverse payload.
        return super().expected(p, "1" if d == "0" else "0", t, u, *addr)


def replay(cases, root):
    captures = 0
    for case in cases:
        cwd = root / case.name
        cwd.mkdir()
        width = len(case.sources)
        binary = tuple(map("".join, product("01", repeat=width)))
        (cwd / "top.sv").write_text(case.rtl)
        (cwd / "tb.sv").write_text(check.testbench(width, len(binary), "binary.mem"))
        (cwd / "binary.mem").write_text("\n".join(binary) + "\n")
        oracle.replay_differences(cwd, case, "top.sv", case.sources, binary, binary)
        captures += len(binary)
    return captures


if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        root = Path(tmp)
        print("nested writes", replay((Nested(site, 2, 4, 3, 3) for site in SITES), root))
        print("wide writes", replay(wide_cases(), root))
