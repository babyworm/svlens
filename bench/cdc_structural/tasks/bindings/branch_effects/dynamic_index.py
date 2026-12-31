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
    low: int = 0
    ascending: bool = False
    signed: bool = False
    store: str = "mixed"
    shared: bool = False

    @property
    def bounds(self):
        high = self.low + self.size - 1
        return (self.low, high) if self.ascending else (high, self.low)

    @property
    def addressed(self):
        first = -(1 << (self.width - 1)) if self.signed else 0
        return first <= self.observed < first + (1 << self.width)

    def decode(self, bits):
        value = int(bits, 2)
        return value - (1 << self.width) if self.signed and bits[0] == "1" else value

    def writes_index(self, sel):
        if self.store == "guard":
            return sel == "1"
        return self.store == "bare" or sel != "1"

    @property
    def name(self):
        prefix = "shared_" if self.shared else ""
        if self.low or self.ascending or self.signed or self.store != "mixed":
            left, right = self.bounds
            sign = "s" if self.signed else "u"
            name = f"{self.site}_{self.store}_{sign}{self.width}_{left}_{right}_r{self.observed}"
            return prefix + name.replace("-", "m")
        return (
            f"{prefix}{self.site}_{self.domain}_w{self.width}_n{self.size}"
            f"_f{self.fixed}_r{self.observed}_{self.prior}"
        )

    @property
    def sources(self):
        return ("p", "d", "t", "u", *(f"a{i}" for i in reversed(range(self.width))))

    def clock(self, source):
        local = self.domain == "same" or (self.domain == "dst" and source in ("p", "d", "t"))
        local |= self.domain == "addr_dst" and source.startswith("a")
        return "dst_clk" if local else "src_clk"

    @property
    def pin_roles(self):
        # The dynamic address can always miss. A narrower address may
        # never reach the selected bit, even if the fixed branch can.
        fixed = self.store == "mixed" and self.fixed == self.observed
        addressed = self.addressed
        control = self.store != "bare" and (fixed or addressed)
        direct = {s: "data" if s == "u" else "absent" for s in self.sources}
        selected = {
            "p": "data" if fixed else "absent",
            "d": "data" if addressed else "absent",
            "t": "control" if control else "absent",
            "u": "data" if self.prior == "u" else "absent",
        }
        selected.update({s: "control" if addressed else "absent" for s in self.sources[4:]})
        if self.prior == "post":
            selected = {s: "data" if s == "p" else "absent" for s in self.sources}
        if self.shared:
            return {"q": direct, "snapshot": direct if self.site == "before" else selected}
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
        if self.store == "mixed" and t == "1" and self.fixed == self.observed:
            result = p
        elif self.writes_index(t) and set(index) <= set("01") and self.decode(index) == self.observed:
            result = d
        if self.prior == "post":
            result = p
        if self.shared:
            return u + (u if self.site == "before" else result)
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
        left, right = self.bounds
        sign = "signed " if self.signed else ""
        decl = f"logic [{left}:{right}] saved;"
        body = [] if self.shared else [decl, f"saved = {{{self.size}{{prior}}}};"]
        if self.prior == "pre" and not self.shared:
            body.append(f"saved[{self.observed}] = 1'b0;")
        if self.store == "bare":
            body.append("saved[idx] = lo;")
        elif self.store == "guard":
            body.append("if (sel) saved[idx] = lo;")
        else:
            body.append(f"if (sel) saved[{self.fixed}] = hi; else saved[idx] = lo;")
        if self.prior == "post" and not self.shared:
            body.append(f"saved[{self.observed}] = hi;")
        formal = "bypass" if self.shared else "prior"
        body.append("choose = bypass;" if self.shared else f"choose = saved[{self.observed}];")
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
        snap = f"snapshot <= saved[{self.observed}];" if self.shared else "snapshot <= u;"
        if self.shared and self.prior == "post":
            snap = f"saved[{self.observed}] = p;\n        " + snap
        if self.site == "inside":
            capture += "\n        " + snap
        elif self.site == "before":
            task = snap + "\n        " + task
        else:
            task += "\n        " + snap
        if self.shared:
            ff = f"    {decl}\n{ff}"
            init = f"saved = {{{self.size}{{u}}}};\n        "
            if self.prior == "pre":
                init += f"saved[{self.observed}] = 1'b0;\n        "
            task = init + task
        return f"""module top(input logic src_clk, dst_clk, {ins},
           output logic {outs}, q, snapshot);
{ff}

    function automatic logic choose(input logic hi, lo, sel, {formal}, input logic {sign}[{self.width - 1}:0] idx);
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


def shared_cases():
    """The result bypasses the update. The caller samples its effect separately."""
    for site in SITES:
        yield Sample(site, 2, 4, 3, 3, shared=True)
        yield Sample(site, 1, 2, 1, 0, domain="dst", shared=True)
    yield Sample("before", 2, 4, 3, 3, shared=True)
    yield Sample("inner", 1, 4, 3, 2, shared=True)
    yield Sample("temporary", 1, 4, 3, 3, shared=True)
    yield Sample("after", 2, 4, 3, 3, prior="post", shared=True)
    yield Sample("inner", 2, 4, 3, 3, prior="pre", shared=True)
    yield Sample("inside", 2, 4, 3, 3, domain="addr_dst", shared=True)
    yield Sample("after", 2, 4, 3, 3, domain="same", shared=True)
    yield Sample("temporary", 2, 4, 3, 3, store="bare", shared=True)
    yield Sample("inner", 2, 4, -2, -2, low=-2, ascending=True, signed=True, store="guard", shared=True)
    yield Sample("inside", 2, 4, 5, 2, low=2, signed=True, store="bare", shared=True)


def range_cases():
    # Keep the address bits identical while changing which indices they denote.
    for site, store, width, signed, left, right, read in (
        ("inside", "bare", 2, True, 5, 2, 2),
        ("inside", "bare", 2, False, 5, 2, 2),
        ("after", "guard", 2, False, -1, -4, -1),
        ("after", "guard", 2, True, -1, -4, -1),
        ("temporary", "guard", 2, False, 4, 7, 7),
        ("temporary", "guard", 2, True, -2, 1, -2),
        ("inner", "mixed", 2, True, 5, 2, 5),
        ("inner", "mixed", 2, True, -1, -1, -1),
        ("inner", "mixed", 2, False, 1, 1, 1),
        ("inner", "bare", 2, False, 1, -2, -2),
        ("inner", "bare", 2, True, 1, -2, -2),
        ("inner", "guard", 1, True, 0, -1, -1),
    ):
        yield Sample(
            site, width, abs(left - right) + 1, left, read, low=min(left, right),
            ascending=left < right, signed=signed, store=store,
        )


def nested_write(site):
    """An indexed update calls a function that also writes module state."""
    rtl = Sample(site, 2, 4, 3, 3).rtl
    helper = """
    logic touched;
    function automatic logic mark(input logic x);
        touched = x;
        mark = ~x;
    endfunction
"""
    return rtl.replace("    function automatic logic choose", helper + "    function automatic logic choose").replace(
        "saved[idx] = lo", "saved[idx] = mark(lo)"
    )


def wide_cases():
    for site in SITES:
        yield Sample(site, 12, 4096, 3, 3)
