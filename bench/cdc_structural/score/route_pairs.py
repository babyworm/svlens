"""Independent launch, intermediate and receiver roles for small CDC fixtures."""

import json
import sys
from collections import Counter, defaultdict
from dataclasses import dataclass
from itertools import chain
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "routes"))
from check_project import roles
from cone.check_cone import cases as loop_cases
from enable.check_labels import designs as enabled
from mux.check_mux import cases as mux_cases
from pages.check_pages import cases as page_cases
from pages.check_pages import writes
from repeat.compare import Network
from tasks.bindings.actuals.check_labels import cases as binding_actuals
from tasks.bindings.boundaries.check_labels import cases as binding_boundaries
from tasks.bindings.branch_effects import (
    address_overlay,
    constant_index,
    dynamic_index,
    local_index,
    overlap,
    overlay,
    split,
)
from tasks.bindings.branch_effects import designs as branch_effects
from tasks.bindings.branch_effects.correlated import designs as correlated
from tasks.bindings.branch_effects.shared_updates import designs as shared_updates
from tasks.bindings.branch_effects.words import designs as words
from tasks.bindings.branch_effects.words.copyout import designs as copyout
from tasks.bindings.branch_effects.words.mixed import designs as mixed
from tasks.bindings.branches.check_labels import cases as binding_branches
from tasks.bindings.check_labels import cases as bindings
from tasks.bindings.effects.check_labels import cases as binding_effects
from tasks.bindings.flow import check_flow
from tasks.bindings.flow.counter_index import check_labels as counter_index
from tasks.bindings.predecessors.check_labels import cases as predecessors
from tasks.bindings.references import check_labels as references
from tasks.bounded.check_labels import cases as bounded
from tasks.priority.check_labels import cases as priority
from tasks.rewrite.check_labels import cases as rewrites
from tasks.rewrite.limits import cases as limits


@dataclass
class Case:
    family: str
    name: str
    rtl: str
    alerts: list
    graph: list
    notice: tuple | None = None
    offset: int | None = None
    stages: dict[str, dict[str, dict[str, str]]] | None = None


def raw(name, rtl, family, labels, target="first_q"):
    graph = [(source, target, role) for source, role in labels.items()]
    alerts = [(s, d, "absent" if role == "absent" else "raw") for s, d, role in graph]
    return Case(family, name, rtl, alerts, graph)


def inputs(data, sync=False):
    suffix = "_sync" if sync else ""
    return {s + suffix: "data" if data in (s, "xor") else "absent" for s in ("p", "t")}


def task_case(family, name, rtl, roles):
    graph = [(s, d, role) for d, reads in roles.items() for s, role in reads.items()]
    alerts = [(s, d, "absent" if r == "absent" else "raw") for s, d, r in graph]
    return Case(family, name, rtl, alerts, graph)


def stage_cases(case):
    if case.stages is None:
        return
    if set(case.stages) != {"settled", "noopt", "proc", "opt"}:
        raise ValueError(f"{case.name}: incomplete reference stages")
    pairs = {(s, d) for s, d, _ in case.graph}
    for stage, labels in case.stages.items():
        variant = task_case(case.family, case.name, case.rtl, labels)
        if {(s, d) for s, d, _ in variant.graph} != pairs:
            raise ValueError(f"{case.name}/{stage}: changed reference pairs")
        if stage == "proc" and set(variant.graph) != set(case.graph):
            raise ValueError(f"{case.name}: proc roles differ from primary graph labels")
        yield stage, variant


def cases():
    for name, rtl, role in enabled():
        # A competing side input makes the reader unsafe. Only self_gate
        # uses the same first stage for both the data and the enable.
        form = name.rsplit("_", 1)[0]
        first = {"self_gate": "both", "tap_enable": "control"}.get(form, "data")
        graph = [
            ("src", "first", "data"),
            ("first", "q", first),
            ("en", "q", "absent" if form in ("tap_enable", "external") else "control"),
            ("side", "q", "data" if form in ("tap_enable", "competing") else "absent"),
        ]
        yield Case(
            "routes/enable", name, rtl, [("src", "first", "raw" if role == "external" else role)], graph
        )

    for name, rtl, labels in mux_cases():
        yield raw(name, rtl, "routes/mux", labels, name + ".first_q")
    for name, rtl, labels in page_cases():
        yield raw(name, rtl, "routes/pages", labels)
    for key, rtl, labels in writes():
        yield raw("-".join(map(str, key)), rtl, "routes/pages/writes", labels)
    for name, rtl, labels in loop_cases():
        yield raw(name, rtl, "routes/cone", labels)
    for rtl, n, data, select in roles():
        role = {
            (False, False): "absent",
            (False, True): "control",
            (True, False): "data",
            (True, True): "both",
        }
        kind = role[data, select]
        case = raw(f"{kind}_{n}", rtl, "routes/roles", {"tag_q": kind})
        case.offset = 128 * n
        yield case

    for name, rtl, data, sync in rewrites():
        if not sync:
            yield raw(name, rtl, "tasks/rewrite/raw", inputs(data), "q")
            continue
        pairs = (("p", "f"), ("t", "g"))
        alerts = [(s, d, "join" if data == "xor" else "copy") for s, d in pairs]
        graph = [(s, d, "data") for s, d in pairs] + [(d, s + "_sync", "data") for s, d in pairs]
        graph.extend((s, "q", role) for s, role in inputs(data, True).items())
        yield Case("tasks/rewrite/sync", name, rtl, alerts, graph)

    for rtl, task, kind, limit, data in limits():
        family = "tasks/rewrite/" + ("over_budget" if limit else "in_budget")
        case = raw(kind, rtl, family, inputs(data), "q")
        # Preserve the original short/long pair names for comparisons.
        case.notice = task, kind, None
        yield case

    for family, samples in (("control_flow", check_flow.cases()), ("loop", check_flow.loop_cases()),
                            ("counted", check_flow.counted_cases()), ("counter_index", counter_index.cases()),
                            ("two_state", check_flow.two_state_cases())):
        for sample in samples:
            graph = [(src, "q", role) for src, role in sample.roles.items()]
            alerts = [(s, d, "absent" if sample.local or r == "absent" else "raw") for s, d, r in graph]
            yield Case("tasks/bindings/" + family, sample.name, sample.rtl, alerts, graph)

    for name, samples in (("branch_effects", branch_effects.cases()),
                          ("branch_effects_lanes", branch_effects.lane_cases()),
                          ("branch_effects_split", split.cases()), ("branch_effects_gaps", split.gaps()),
                          ("branch_effects_overlap", overlap.cases()),
                          ("branch_effects_indexed", dynamic_index.cases()),
                          ("branch_effects_bounds", dynamic_index.range_cases()),
                          ("branch_effects_shared", dynamic_index.shared_cases()),
                          ("branch_effects_overlay", overlay.cases()),
                          ("branch_effects_address_overlay", address_overlay.cases()),
                          ("branch_effects_local_index", local_index.cases()),
                          ("branch_effects_constant_index", constant_index.cases()),
                          ("branch_effects_shared_updates", shared_updates.cases()),
                          ("branch_effects_correlated", correlated.cases()),
                          ("branch_effects_words", words.cases()),
                          ("branch_effects_copyout", copyout.cases()),
                          ("branch_effects_mixed", mixed.cases())):
        for sample in samples:
            alerts = [(s, d, rule) for _, s, d, _, _, _, rule in sample.labels]
            graph = [(s, d, role) for _, s, d, _, _, role, _ in sample.labels]
            yield Case("tasks/bindings/" + name, sample.name, sample.rtl, alerts, graph)

    for call in chain(
        bindings(), binding_boundaries(), binding_branches(), binding_actuals(), binding_effects(), predecessors(),
        references.cases(), references.controls(),
    ):
        # Preserve mux arms that disappear when tied selectors settle.
        case = task_case("tasks/bindings/" + call.family, call.name, call.rtl, call.pin_roles)
        stages = getattr(call, "stage_roles", None)
        if stages is not None:
            case.stages = {"settled": call.roles, **stages}
        yield case

    for base, samples in (("bounded", bounded()), ("bounded", bounded(boundaries=True)), ("priority", priority())):
        for work in samples:
            expected = ("logic" if work.logic else "copy") if work.second else "raw"
            group = "pressure" if work.limit else "folded" if base == "bounded" else "writes"
            graph = [(src, dst, role) for dst, reads in work.roles.items() for src, role in reads.items()]
            alerts = [(s, d, "absent" if role == "absent" else expected) for s, d, role in graph]
            if work.second:
                graph.append(("q", "qq", "data"))
            notice = (work.task, *(work.limit or (None, None)))
            yield Case(f"tasks/{base}/{group}", work.name, work.rtl, alerts, graph, notice)


def empty():
    fields = (
        "missing",
        "extra",
        "duplicates",
        "partial",
        "wrong_role",
        "wrong_bits",
        "unverified",
        "unbound",
        "graph_only",
        "no_bit_info",
    )
    return {
        "unit": "directed_ff_pair",
        "labels": 0,
        "tp": 0,
        "fn": 0,
        "fp": 0,
        "tn": 0,
        "verified": 0,
        "roles": Counter(),
        "verified_roles": Counter(),
        **{key: [] for key in fields},
        "evidence": {},
    }


def observe(net: Network):
    if len(set(net.names)) != len(net.names):
        raise ValueError("Ambiguous network FF names")
    pairs = defaultdict(list)
    for (src, dst), _, i in net.pairs(None):
        _, flags, bits, path, _ = net.evidence(i)
        role = "both" if flags & 32 else "control" if flags & 16 else "data"
        mapping = json.loads(bits) if bits else {}
        lanes = [mapping[k] for k in ("primary", "alternate") if k in mapping]
        lanes.extend(mapping.get("more", []))
        if any(lane["kind"] not in ("aligned", "control", "dependency", "broadcast") for lane in lanes):
            raise ValueError("Unknown route kind")
        complete = len(lanes) == mapping.get("count", len(lanes))
        pairs[src, dst].append({"flags": flags, "role": role, "lanes": lanes, "path": bool(path), "complete": complete})
    return pairs


def add(result, case, rows, net):
    expected = {("top." + s, "top." + d): role for s, d, role in case.graph}
    if not expected or len(expected) != len(case.graph):
        raise ValueError(f"{case.name}: empty or duplicate graph labels")
    actual = observe(net)
    notices = defaultdict(list)
    for row in rows:
        if row["rule"].startswith("Ac_cdc"):
            notices[row["source"], row["dest"]].append(row)
    for pair, role in sorted(expected.items()):
        key = f"{case.name}:{pair[0]}->{pair[1]}"
        seen = actual[pair]
        active = role != "absent"
        result["labels"] += 1
        result["roles"][role] += 1
        outcome = ("tp" if seen else "fn") if active else ("fp" if seen else "tn")
        result[outcome] += 1
        issues = []
        if any(name not in net.names for name in pair):
            issues.append("unbound")
        if len(seen) > 1:
            issues.append("duplicates")
        if active and not seen:
            issues.append("missing")
        if not active and seen:
            issues.append("extra")
            if all(row["category"] == "INFO" for row in notices[pair]):
                issues.append("graph_only")
                if any(
                    check.get("path_exclusion") or check.get("reason", "").startswith("No bit of ")
                    for check in (row.get("hold_check") or {} for row in notices[pair])
                ):
                    issues.append("no_bit_info")
        if active and len(seen) == 1:
            hit = seen[0]
            kinds = {"control" if lane["kind"] == "control" else "data" for lane in hit["lanes"]}
            if not hit["path"] or not kinds or not hit["complete"]:
                issues.append("unverified")
            elif (
                hit["role"] != role
                or kinds != ({"data", "control"} if role == "both" else {role})
                or hit["flags"] & 48 == 48
            ):
                issues.append("wrong_role")
            else:
                for lane in hit["lanes"]:
                    offset = (
                        0 if case.offset is None else case.offset + (2 if lane["kind"] == "control" else 1)
                    )
                    if lane["source"] != [0, 1] or lane["dest"] != [offset, offset + 1]:
                        issues.append("wrong_bits")
                        break
        if not issues:
            result["verified"] += 1
            result["verified_roles"][role] += 1
        # A partial cone can still witness all roles of this specific pair.
        if any(hit["flags"] & 64 for hit in seen):
            issues.append("partial")
        if issues:
            result["evidence"][key] = {"expected": role, "observed": seen}
            for field in issues:
                result[field].append(key)
