"""Address, payload, selector and previous-value dependencies in automatic functions."""

from dataclasses import dataclass

SITES = ("inside", "after", "inner", "temporary")


@dataclass(frozen=True)
class Sample:
    site: str
    width: int
    size: int
    fixed: int
    observed: int
    prior: str = "u"
    domain: str = "src"

    @property
    def name(self):
        return f"{self.site}_{self.domain}_w{self.width}_n{self.size}_f{self.fixed}_r{self.observed}_{self.prior}"

    @property
    def sources(self):
        return ("p", "d", "t", "u", *(f"a{i}" for i in reversed(range(self.width))))

    def clock(self, source):
        local = self.domain == "dst" and source in ("p", "d", "t")
        local |= self.domain == "addr_dst" and source.startswith("a")
        return "dst_clk" if local else "src_clk"

    @property
    def pin_roles(self):
        # The dynamic address can always miss. A narrower address may
        # never reach the selected bit, even if the fixed branch can.
        fixed = self.fixed == self.observed
        addressed = self.observed < 1 << self.width
        direct = {s: "data" if s == "u" else "absent" for s in self.sources}
        selected = {
            "p": "data" if fixed else "absent",
            "d": "data" if addressed else "absent",
            "t": "control" if fixed or addressed else "absent",
            "u": "data" if self.prior == "u" else "absent",
        }
        selected.update({s: "control" if addressed else "absent" for s in self.sources[4:]})
        if self.prior == "post":
            selected = {s: "data" if s == "p" else "absent" for s in self.sources}
        return {"q": selected, "snapshot": direct}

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

    def expected(self, p, d, t, u, *addr):
        # Unknown indices do not update a bit. The else arm runs on X/Z.
        index = "".join(addr)
        result = "0" if self.prior == "pre" else u
        if t == "1":
            if self.fixed == self.observed:
                result = p
        elif set(index) <= set("01") and int(index, 2) == self.observed:
            result = d
        if self.prior == "post":
            result = p
        return result + u

    @property
    def rtl(self):
        ins = ", ".join(s + "_i" for s in self.sources)
        outs = ", ".join(self.sources)
        blocks = []
        for clk in ("src_clk", "dst_clk"):
            writes = " ".join(f"{s} <= {s}_i;" for s in self.sources if self.clock(s) == clk)
            if writes:
                blocks.append(f"    always_ff @(posedge {clk}) begin {writes} end")
        ff = "\n".join(blocks)
        body = [f"logic [{self.size - 1}:0] saved;", f"saved = {{{self.size}{{prior}}}};"]
        if self.prior == "pre":
            body.append(f"saved[{self.observed}] = 1'b0;")
        body.append(f"if (sel) saved[{self.fixed}] = hi; else saved[idx] = lo;")
        if self.prior == "post":
            body.append(f"saved[{self.observed}] = hi;")
        body.append(f"choose = saved[{self.observed}];")
        update = "\n        ".join(body)

        def fn(names):
            addr = ", ".join(names[4:])
            if self.width > 1:
                addr = "{" + addr + "}"
            return f"choose({', '.join(names[:4])}, {addr})"

        call = fn(self.sources)
        formals = "value"
        capture = "q <= value;"
        if self.site in ("inner", "temporary"):
            names = ["a", "b", "s", "v", *(f"i{i}" for i in reversed(range(self.width)))]
            formals = ", ".join(names)
            call = outs
            capture = f"q <= {fn(names)};"
            if self.site == "temporary":
                capture = f"logic tmp;\n        tmp = {fn(names)};\n        q <= tmp;"
        task = f"receive({call});"
        if self.site == "inside":
            capture += "\n        snapshot <= u;"
        else:
            task += "\n        snapshot <= u;"
        return f"""module top(input logic src_clk, dst_clk, {ins},
           output logic {outs}, q, snapshot);
{ff}

    function automatic logic choose(input logic hi, lo, sel, prior, input logic [{self.width - 1}:0] idx);
        {update}
    endfunction

    task automatic receive(input logic {formals});
        {capture}
    endtask

    always_ff @(posedge dst_clk) begin
        {task}
    end
endmodule
"""


def cases():
    for site in SITES:
        for width, size, fixed, read in ((1, 2, 1, 1), (2, 4, 3, 3), (3, 8, 3, 3)):
            yield Sample(site, width, size, fixed, read)
    for width, size, fixed, read in (
        (1, 4, 3, 3),
        (1, 4, 3, 2),
        (1, 4, 3, 0),
        (2, 4, 3, 1),
        (3, 8, 3, 7),
        (2, 3, 2, 2),
        (3, 5, 3, 3),
        (3, 4, 3, 3),
        (3, 6, 3, 5),
    ):
        yield Sample("inner", width, size, fixed, read)
    for read in (2, 3):
        yield Sample("after", 1, 4, 3, read)
    for site in ("inner", "after"):
        for prior in ("pre", "post"):
            yield Sample(site, 2, 4, 3, 3, prior)
        yield Sample(site, 2, 4, 3, 3, "u", "dst")
    yield Sample("temporary", 2, 4, 3, 3, "u", "addr_dst")
