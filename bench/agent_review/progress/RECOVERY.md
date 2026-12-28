# Recovery from receiver starvation

[Twelve labels](recovery.json) cover six variants of the repaired Birch
mailbox under free and periodic clocks. They use the [same reset, permission
and clock assumptions](LIVENESS.md) as the eventual consumption reference.
Two cases reuse `birch_starve`. All variants share the same handshake.

Every variant can wait indefinitely with both clocks advancing under the
free model. Each waiting state has a path to a take. The following changes
add a condition to the receiver while keeping the stored word intact.

* `birch_starve` requires a high live `msg[0]`. `birch_invert` requires a low one.
* `birch_joint` requires both message bits high. From a sample of `00`,
  changing either bit alone leaves the receiver waiting.
* `birch_choice` requires `msg[0] || (msg[1] && offer)`. With all three
  inputs low, changing just `msg[0]` is sufficient.
* `birch_registered` requires the value of `msg[0]` sampled at the previous
  destination edge. A held-low grant needs a change before the take edge.
* `birch_order` toggles a bit at each source edge and samples it at each
  destination edge. The receiver requires the current bit to match its
  previous sample. Alternation can keep them unequal. Consecutive destination
  edges can restore equality. At 10 ns and 13 ns, some destination intervals
  necessarily contain two source edges, so consumption is guaranteed.
  This is the only periodic case without starvation.

## Reproduce the labels

The [generator](liveness.py) synthesizes the RTL with Yosys and enumerates
reachable states and fair cycles independently of any candidate tool. Run
from this directory with Python 3.10 or later and Yosys on PATH.

```sh
work=$(mktemp -d)
python3 -B liveness.py --recovery > "$work/results.json"
diff -u recovery.json "$work/results.json"
python3 -B -c 'import liveness; print(liveness.design("birch_joint"))' > "$work/design.sv"
```

## Check an individual witness

The [witness checker](recovery.py) accepts a complete `progress_check.liveness`
object with a starvation loop and a nonempty recovery trace. For example,
run the following Python code on the JSON for `birch_joint` in free mode.

```python
import json
from pathlib import Path
from recovery import check_recovery

report = json.loads(Path("cdc_report.json").read_text())
row, = [r for r in report["crossings"] if r["rule"] == "Data_progress"]
print(check_recovery("birch_joint", "free", row["progress_check"]["liveness"]))
```

The checker replays the prefix from reset and verifies that the waiting
loop restores every FF and the clock phase. It enumerates alternative
inputs at each destination edge, leaving all earlier samples unchanged.
At the first edge allowing a take, it checks the minimum number of changed
input bits and the exact reported changes. If no such edge exists, it checks
the shortest permitted path from loop entry by breadth-first search.
The returned `steps` counts recovery events including the take. `min_changes`
is `None` for the latter search. Both values depend on the candidate loop.
Check delivered data and deadlines separately.

## Exhaustive input guards

Use `design("birch_live128")` or any decimal suffix from `000` to `255`.
The suffix encodes a truth table for the live inputs. Index it by
`4 * offer + 2 * msg[1] + msg[0]`. Bit 1 at the selected position enables
the receiver when the request has arrived and permission is high.
The stored message stays fixed throughout the wait.

Mask 0 blocks all takes. Mask 255 guarantees eventual consumption. In
every other case the inputs can keep the guard low or enable it on a
ready destination edge. For each witness, enumerate the enabled indices
and count how many bits differ from the waiting sample. The smallest
count is the expected number of changes on that edge. Ties are allowed.

The [CLI regression](../../../tests/test_cdc_mailbox_controls.py) checks
all 256 masks in both clock models. It uses only Python and a built svlens.
These generated conditions share a circuit and overlap the named variants.
Run from the repository root.

```sh
python3 -B tests/test_cdc_mailbox_controls.py build-release/svlens -k minimum_recovery
```
