"""Match replay.sv's capture order to labels.csv."""

import sys
from pathlib import Path

if __name__ == "__main__":
    here = Path(__file__).resolve().parent
    sys.path.insert(0, str(here.parent))
    from check_lanes import check

    check(here, ("single_req", "no_conflict", "both_set", "any_set", "zeros", "pair", "blocked", "total"))
