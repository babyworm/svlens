"""Repeated partial writes within one call, followed by two FF captures."""

from dataclasses import dataclass

from bench.cdc_structural.tasks.bindings.branch_effects.words.designs import (
    Sample as Word,
)

SITES = ("shared", "neighbor", "same", "copyout", "live", "shadow", "pair", "local")


@dataclass(frozen=True)
class Sample(Word):
    count: int

    def __post_init__(self):
        if self.site not in SITES or self.count < 0:
            raise ValueError((self.site, self.count))

    @property
    def name(self):
        return f"toggle_{self.site}_{self.count}"

    @property
    def rtl(self):
        template = {"copyout": "output", "same": "same"}.get(self.site, "shared")
        rtl = Word(template).rtl
        bit = {"neighbor": "a[0]", "local": "w[1]"}.get(self.site, "a[1]")
        steps = []
        if self.site in ("neighbor", "live", "shadow"):
            steps.append(f"{bit} = y;")
        elif self.site in ("pair", "local"):
            steps.append(f"{bit[0]}[1:0] = {{1'b0, y}};")
        steps.extend([f"{bit} = ~{bit};"] * self.count)
        if self.site == "shadow":
            steps.append("a[1] = 1'b0;")
        if self.site == "local":
            steps.append("a[1] = w[1];")
            head = "task automatic update(input logic c, x, y);\n"
            if rtl.count(head) != 1:
                raise ValueError("Expected one task")
            rtl = rtl.replace(head, head + "        logic [1:0] w;\n")
        branch = "if (c) a[1] = x;"
        if rtl.count(branch) != 1:
            raise ValueError("Expected one guarded lane write")
        return rtl.replace(branch, "\n        ".join([*steps, branch]))

    @property
    def pin_roles(self):
        roles = super().pin_roles
        if self.site == "live":
            roles["q"]["u"] = "data"
        return roles

    def expected(self, p, t, u):
        if p == "1":
            return t + "0"
        if self.site in ("neighbor", "shadow"):
            return "0" + u
        prior = u if self.site == "live" else "0"
        if self.count and prior in "xz":
            prior = "x"
        elif self.count % 2:
            prior = "1" if prior == "0" else "0"
        return prior + u


def cases():
    for site in SITES:
        prefix = {"shared": (0, 5, 6, 9), "live": (0,), "pair": (1,), "local": (1,)}.get(site, ())
        for count in (*prefix, 10, 15):
            yield Sample(site, count)
