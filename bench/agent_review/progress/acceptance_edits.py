"""Compare the reachable source acceptance errors on both sides of an RTL edit."""

from functools import cache
import json

if __package__:
    from . import acceptance_modes as ref
else:
    import acceptance_modes as ref


EDITS = (
    ("birch_source_mask016", "birch_source_mask020"),
    ("birch_source_mask020", "birch_source_mask016"),
    ("birch_source_mask016", "birch_source_second"),
    ("birch_source_second", "birch"),
    ("birch_source_mask020", "birch_source_mask084"),
    ("birch_source_mask084", "birch_source_mask020"),
    ("birch_source_mask020", "birch_source_mask021"),
    ("birch_source_mask084", "birch_modes_shortcut"),
    ("birch", "birch_source_mask196"),
    ("birch_source_mask196", "birch_source_mask016"),
    ("birch", "birch_source_mask192"),
)


def outcome(lengths):
    if lengths["edges"] is None:
        return "unreachable"
    return "first" if lengths["clean_edges"] is not None else "dependent"


@cache
def states(design):
    result = {}
    for case in ref.labels(design):
        modes = case["modes"]
        if not isinstance(modes, dict) or modes.keys() != set(ref.MODES):
            raise ValueError(f"Incomplete acceptance labels for {design}")
        result[case["clock_model"]] = {name: outcome(modes[name]) for name in ref.MODES}
    return result


def main():
    cases = []
    for before, after in EDITS:
        for model, old in states(before).items():
            new = states(after)[model]
            modes = {name: dict(before=old[name], after=new[name]) for name in ref.MODES}
            cases.append(dict(before=before, after=after, clock_model=model, modes=modes))
    print(json.dumps(dict(source_offer="offer", return_ready="ready",
                          periods_ns=dict(src=10, dst=13), cases=cases), indent=2))


if __name__ == "__main__":
    main()
