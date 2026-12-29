"""Reuse the ordered task fixtures and change when internal values are observed."""

import csv
from dataclasses import dataclass
from itertools import chain
from pathlib import Path

from bench.cdc_structural.tasks.bindings.effects import check_labels as effects
from bench.cdc_structural.tasks.bindings.effects.designs import PEEK, PROXY, design

HERE = Path(__file__).resolve().parent
SIGNALS = ("saved", "side", "first", "second")


@dataclass(frozen=True)
class Circuit:
    name: str
    rtl: str
    q: str
    snapshot: str
    next_saved: str = ""
    observer: bool = False


def circuits():
    for case in chain(effects.cases(), effects.controls()):
        yield Circuit(case.name, case.rtl, case.values["q"], case.values["snapshot"])

    yield Circuit("read_prior", design("receive(saved, p); saved = t;"), "previous", "p_i", "t_i")
    hidden = design("receive(proxy(t), t); saved = p;", PEEK, PROXY)
    yield Circuit("prior_via_proxy", hidden, "previous", "t_i", "p_i")
    copied = design("first = saved; saved = t; receive(first, p);")
    yield Circuit("snapshot_prior", copied, "previous", "p_i", "t_i")
    yield Circuit("scheduled_prior", design("saved <= t; receive(saved, p);"), "previous", "p_i", "t_i")
    guarded = design("if (p) saved = t; receive(saved, p);")
    yield Circuit("conditional", guarded, "p_i ? t_i : previous", "p_i", "p_i ? t_i : previous")

    for name, read, helpers in (
        ("observer_wire", "saved", ()),
        ("observer_proxy", "proxy(t)", (PEEK, PROXY)),
    ):
        rtl = design("saved = t; receive(saved, saved); saved = p;", *helpers)
        rtl = rtl.replace("output logic q, snapshot", "input logic obs_clk, output logic q, snapshot, tap")
        rtl = rtl.replace("endmodule", f"    always_ff @(posedge obs_clk) tap <= {read};\nendmodule")
        yield Circuit(name, rtl, "t_i", "t_i", "p_i", True)

    yield Circuit("unused_blocking", design("saved = t; receive(p, p);"), "p_i", "p_i")
    yield Circuit("unused_nba", design("saved <= t; receive(p, p);"), "p_i", "p_i")


def records():
    groups = {}
    with (HERE / "labels.csv").open(newline="") as stream:
        for row in csv.DictReader(stream):
            name = row["name"]
            if name in groups:
                raise ValueError(f"Duplicate case {name}")
            groups[name] = set(row["scratch"].split()), set(row["retained"].split())
    observations = {}
    with (HERE / "observations.csv").open(newline="") as stream:
        for row in csv.DictReader(stream):
            if row["name"] in observations or not row["observation"]:
                raise ValueError(f"Invalid observation {row}")
            observations[row["name"]] = {row["signal"]}
    for case in circuits():
        if case.name not in groups and case.name not in observations:
            raise ValueError(f"Missing label or observation for {case.name}")
        scratch, retained = groups.pop(case.name, (set(), set()))
        unknown = observations.pop(case.name, set())
        if (
            scratch & retained
            or (scratch | retained) & unknown
            or not (scratch | retained | unknown) <= set(SIGNALS)
            or bool(retained) != bool(case.next_saved)
        ):
            raise ValueError(f"Conflicting labels for {case.name}")
        yield case, scratch, retained, unknown
    if groups or observations:
        raise ValueError(f"Unused labels {groups} or observations {observations}")
