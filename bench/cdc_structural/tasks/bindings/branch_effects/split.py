"""Two conditional writes to different bits of one packed variable."""

import argparse
import json
from dataclasses import dataclass
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import TYPE_CHECKING

if TYPE_CHECKING or __package__:
    from . import check_labels as oracle
else:
    import check_labels as oracle


@dataclass(frozen=True)
class Split:
    scope: str
    site: str
    domain: str
    left: int
    right: int
    observed: int

    @property
    def name(self):
        return f"{self.scope}_{self.site}_{self.domain}_{self.left}_{self.right}_read_{self.observed}"

    def clock(self, source):
        return "src_clk" if source == "u" else self.domain + "_clk"

    @property
    def labels(self):
        for target, pins in self.pin_roles.items():
            for source, role in pins.items():
                alert = role != "absent" and self.clock(source) != "dst_clk"
                yield (
                    self.name,
                    source,
                    target,
                    self.clock(source),
                    "dst_clk",
                    role,
                    "raw" if alert else "absent",
                )

    @property
    def pin_roles(self):
        direct = {"p": "absent", "t": "absent", "u": "data"}
        mux = {"p": "data", "t": "control", "u": "data"}
        if self.observed not in (self.left, self.right):
            return {"q": direct, "snapshot": direct}
        if self.scope == "saved":
            return {"q": direct, "snapshot": direct if self.site == "before" else mux}
        return {"q": mux, "snapshot": direct}

    def expected(self, p, t, u):
        # The other branch leaves this bit at its initial value. An X or Z
        # selector follows the procedural else, even on the right bit.
        if self.observed == self.left:
            selected = p if t == "1" else u
        elif self.observed == self.right:
            selected = u if t == "1" else {"0": "1", "1": "0"}.get(p, "x")
        else:
            selected = u
        if self.scope == "saved":
            return u + (u if self.site == "before" else selected)
        return selected + u

    @property
    def update(self):
        return f"if (sel) saved[{self.left}] = data_in; else saved[{self.right}] = ~data_in;"

    @property
    def rtl(self):
        def fill(var):
            width = abs(self.right - self.left) + 1
            return f"{{{var}, {var}}}" if width == 2 else f"{{{width}{{{var}}}}}"

        packed = f"[{self.left}:{self.right}]"
        update = self.update
        value = f"saved[{self.observed}]"
        decl, init, formal, result, snapshot = "", "", "bypass", value, "u"
        if self.scope == "saved":
            decl, init = f"    logic {packed} saved;\n", f"        saved = {fill('u')};\n"
            result, snapshot = "bypass", value
        elif self.scope == "argument":
            formal = f"input logic {packed} saved"
        elif self.scope == "local":
            update = f"logic {packed} saved;\n        saved = {fill('bypass')};\n        {update}"
        else:
            raise ValueError(self.scope)
        source = fill("u") if self.scope == "argument" else "u"
        inputs, body, call = "a", "q <= a;", f"receive(choose(p, t, {source}));"
        snap = f"snapshot <= {snapshot};"
        if self.site in ("inner", "temporary"):
            data = fill("c") if self.scope == "argument" else "c"
            inputs, body, call = "a, b, c", f"q <= choose(a, b, {data});", "receive(p, t, u);"
            if self.site == "temporary":
                body = f"logic result;\n        result = choose(a, b, {data});\n        q <= result;"
        if self.site == "inside":
            body += "\n        " + snap
        elif self.site == "before":
            call = snap + "\n        " + call
        else:
            call += "\n        " + snap
        return f"""module top(input logic src_clk, dst_clk, p_i, t_i, u_i,
           output logic p, t, u, q, snapshot);
{decl}    always_ff @(posedge {self.domain}_clk) begin p <= p_i; t <= t_i; end
    always_ff @(posedge src_clk) u <= u_i;

    function automatic logic choose(input logic data_in, sel, {formal});
        {update}
        choose = {result};
    endfunction

    task automatic receive(input logic {inputs});
        {body}
    endtask

    always_ff @(posedge dst_clk) begin
{init}        {call}
    end
endmodule
"""


def cases():
    for scope in ("saved", "argument", "local"):
        for site in ("inside", "after", "inner", "temporary"):
            for observed in (1, 0):
                yield Split(scope, site, "src", 1, 0, observed)
        yield Split(scope, "after", "dst", 0, 1, 1)
    yield Split("saved", "before", "src", 1, 0, 1)


def gaps():
    for scope in ("local", "argument", "saved"):
        for left, right in ((3, 0), (1, 4), (6, 3)):
            yield Split(scope, "inner", "src", left, right, min(left, right) + 1)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--save", type=Path, help="Keep stimuli, netlists and proof logs")
    args = parser.parse_args()
    labels = Path(__file__).with_name("split_labels.csv")
    with TemporaryDirectory() as tmp:
        counts = oracle.verify(args.save or Path(tmp), [*cases(), *gaps()], labels)
    print(json.dumps(counts, indent=2))


if __name__ == "__main__":
    main()
