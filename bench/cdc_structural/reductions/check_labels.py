"""Match replay.sv's capture order to labels.csv."""

import sys
from pathlib import Path

if __name__ == "__main__":
    here = Path(__file__).resolve().parent
    sys.path.insert(0, str(here.parent))
    from check_lanes import check

    check(here, ("lo_any", "hi_any", "lo_all", "hi_all", "lo_odd", "hi_odd", "blocked", "both"))
