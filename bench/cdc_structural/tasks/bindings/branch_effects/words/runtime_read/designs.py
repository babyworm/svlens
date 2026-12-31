"""Read a word in a task through an index that is only known at run time."""

from dataclasses import dataclass

SOURCES = ("p", "t", "u", "i1", "i0")
TASKS = {
    "entry": "q <= a[idx]; snapshot <= y;",
    "written": "a[1] = c; q <= a[idx]; snapshot <= y;",
    "cleared": "a[3] = 1'b0; q <= a[idx]; snapshot <= y;",
    "local": "w = a; w[1] = c; w[1] = w[idx]; q <= w[1]; snapshot <= y;",
    "store": "a[1] = a[idx]; q <= a[1]; snapshot <= y;",
    "branch": "if (c) a[1] = x; q <= a[idx]; snapshot <= y;",
    "up": "w[1:0] = a[idx[0] +: 2]; q <= w[1]; snapshot <= w[0];",
    "down": "w[1:0] = a[{1'b1, idx[0]} -: 2]; q <= w[1]; snapshot <= w[0];",
}
# The caller writes these FFs to a[3] down to a[0].
WORDS = {"branch": "ttuu", "up": "ptut", "down": "ptut"}


@dataclass(frozen=True)
class Sample:
    site: str

    sources = SOURCES

    def __post_init__(self):
        if self.site not in TASKS:
            raise ValueError(self.site)

    @property
    def name(self):
        return "runtime_" + self.site

    def clock(self, _source):
        return "src_clk"

    @property
    def word(self):
        return WORDS.get(self.site, "pttu")

    @property
    def pin_roles(self):
        data = {"cleared": "tu", "branch": "tu", "up": "tu", "down": "pt"}.get(self.site, "ptu")
        q = {s: "data" if s in data else "absent" for s in SOURCES}
        q["i0"] = "control"
        if self.site == "branch":
            q["p"] = "control"
        q["i1"] = "absent" if self.site in ("up", "down") else "control"
        snapshot = dict.fromkeys(SOURCES, "absent")
        snapshot["u"] = "data"
        if self.site in ("up", "down"):
            snapshot.update(t="data", i0="control")
        return {"q": q, "snapshot": snapshot}

    @property
    def labels(self):
        for target, pins in self.pin_roles.items():
            for source, role in pins.items():
                yield (self.name, source, target, "src_clk", "dst_clk", role, "raw" if role != "absent" else "absent")

    def expected(self, p, t, u, i1, i0):
        word = [{"p": p, "t": t, "u": u}[s] for s in reversed(self.word)]  # lane 0 first
        index = int(i1 + i0, 2) if set(i1 + i0) <= set("01") else None
        if self.site in ("up", "down"):
            if i0 not in "01":
                return "xx"
            low = int(i0) + (self.site == "down")
            return word[low + 1] + word[low]
        if self.site in ("written", "local"):
            word[1] = p
        elif self.site == "cleared":
            word[3] = "0"
        elif self.site == "branch" and p == "1":
            word[1] = t
        return ("x" if index is None else word[index]) + u

    @property
    def rtl(self):
        ins = ", ".join(s + "_i" for s in SOURCES)
        outs = ", ".join(SOURCES)
        launch = " ".join(f"{s} <= {s}_i;" for s in SOURCES)
        local = "logic [3:0] w;\n        " if "w[" in TASKS[self.site] else ""
        body = TASKS[self.site].replace("; ", ";\n        ")
        return f"""module top(input logic src_clk, dst_clk, {ins},
           output logic {outs}, q, snapshot);
    logic [3:0] a;
    task automatic capture(input logic c, x, y, input logic [1:0] idx);
        {local}{body}
    endtask
    always_ff @(posedge src_clk) begin {launch} end
    always_ff @(posedge dst_clk) begin
        a = {{{", ".join(self.word)}}};
        capture(p, t, u, {{i1, i0}});
    end
endmodule
"""


def cases():
    yield from map(Sample, TASKS)
