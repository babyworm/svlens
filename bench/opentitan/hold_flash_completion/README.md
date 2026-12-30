# Flash RMA completion through the LC receiver

From the first MAIN edge in `StRmaWipe`, the pinned controller needs at
least **789,514 passed MAIN edges** to change ACK from Off to On. A replay
of all three entries attains that bound at the controller boundary. This
does not establish that the full SoC can issue the request, meet those
response times or violate a physical data-hold requirement.

The [terminal check](../hold_ack/README.md) starts near the response.
Here the extracted logic runs from reset through every page and word,
including both receiving FFs. The [idle proof](../hold_lc_token_idle/README.md)
constrains both LC write interfaces from reset. This experiment leaves
the Flash request free in the proof and drives it in the replay.

## Reproduce

Run the label and evidence tests from the repository root with Python 3.10+.
They need no RTL or EDA tools. Setting `HOLD_FLASH_NET` also runs the
extracted circuit in a temporary directory.

```sh
python3 -B -m unittest -v bench.opentitan.hold_flash_completion.test_completion
```

For the optional circuit run, prepare the [pinned checkout and file
list](../README.md#manual-steps) using `fetch.sh` and `gen_filelist.py`.
Use Yosys with Slang, CXXRTL runtime headers, `yosys-config` and a C++17
compiler. The run was tested with Yosys 0.72+34. Reuse a trusted JSON
from that checkout or generate one once with the following commands.

```sh
out=build/flash-completion
mkdir -p "$out"
export HOLD_FLASH_NET="$out/net.json"
yosys -m slang -p "read_slang --top top_earlgrey --single-unit --ignore-assertions -F bench/opentitan/filelists/top_earlgrey.f
flatten
write_json -noscopeinfo $HOLD_FLASH_NET"
python3 -B bench/opentitan/hold_flash_completion/check.py --net "$HOLD_FLASH_NET" --output "$out"
cmp "$out/observed.csv" bench/opentitan/hold_flash_completion/expected.csv
```

Use a dedicated output directory. [The checker](check.py) verifies
[selected source hashes](sources.sha256) and the [terminal check's
manifest](../hold_ack/sources.sha256). The hashes cannot authenticate a
prebuilt JSON. Keep generated artifacts local. To repeat just the solver
and simulation from that directory, run

```sh
cd "$out"
yosys -Q -s prove.ys
yosys -Q -s simulate.ys
c++ -std=c++17 -O2 -I"$(yosys-config --datdir)/include/backends/cxxrtl/runtime" walk.cpp -o walk
./walk
```

## Proof obligations and assumptions

The extractor checks the clock, positive edge, active-low asynchronous
load, reset value and next-state pin for ten FF banks (45 bits). It
checks the four ACK lanes through two IO stages and the two copies of
stage two. `registers.csv` records those banks. The initial state uses
both reset loads with no prior IO sample. Each later step advances MAIN,
IO, both or neither. There is no reset reassertion. A coincident IO edge
samples the old ACK. No clock ratio is required for the proof.

[The SAT harness](completion.sv) uses the extracted D inputs. Control
responses, observed and expected data, the synchronized request and
internal don't-care input bits are free binary values. The [five SAT
proofs](prove.ys) check reset, one-step closure of the controller and
receiver predicates, the latency bound and progress with fastest
responses. ACK stays On after a successful transition. Once the controller
records an error, ACK stays Off. Without a request On from startup, the
controller stays at or before `StWait`. The latter case has no successful
transfer and gives no evidence of data-hold during an active transfer.

Each of 513 pages needs page selection, erase, 256 words and page close.
Each word needs selection, two program beats, wait and two verification
beats. Start and end each cost one edge per entry. ACK takes one final
edge. Thus `513 * (3 + 256 * 6) + 3 * 2 + 1 = 789514`. The position
function starts at zero on entry and can increase by at most one per
MAIN edge. It can decrease if a verification beat wraps before completion.
The progress proof alone assumes a ready writer, immediate erase and
program-wait completion, valid reads with completion on beat two, and no
error indication. Stalls may prevent completion indefinitely.

Two expected `-falsify` results produce single-step VCD witnesses.
`coincident.vcd` allows a response with the request already Off.
`stale.vcd` starts outside the reset invariant with a stale On ACK and
bad status. The latter demonstrates the need for startup history.

## Replay and labels

[The CXXRTL driver](walk.cpp) updates Q from each extracted D without
using the proof's position function. It drives local startup responses,
uses zeros for don't-care bits and starts counting at the first MAIN
edge in `StRmaWipe` (tick 8 of this stimulus). A zero edge in
[expected.csv](expected.csv) means no observed transition. `walk.csv`
also records the counts, final codes and state. `events.csv` records
selected pre-edge values. `observed.csv` is written after all checks pass.

* `phase0` through `phase3` sample every fourth MAIN edge at each offset.
  `before` and `after` separate the otherwise coincident edges. In
  `phase2` ACK changes at 789514, FF1 at 789518 and FF2 at 789522.
* `pending_capture` counts IO edges seeing a pending ACK change. With
  a previous IO sample, `late` counts intervals including either a
  pending or simultaneous change and `changed` counts FF1 changes.
  `phase2` has two overlapping intervals for **one** ACK transition.
  `first_io_late` delays IO until after ACK, so the first capture has
  no previous interval. These counters measure digital events.
* `stall37` adds 37 erase waits. `extra_read` withholds one read completion
  and costs two edges. `request_ends` drops the request after `StWait`.
  All three complete 513 pages and 131,328 words.
* `early_error` and `last_error` inject an erase error or final read
  mismatch. Both end in state 8 with ACK Off. `no_request` stays in
  state 4 through 40 ticks. Successful cases end in state 7.

The stimuli exercise a controller boundary. LC request generation,
physical array latency, reset sequencing outside this epoch, skew and
metastability are outside the model. SGDC clock and reset declarations
alone establish neither this startup history nor permanent LC inactivity.

## RTL references

OpenTitan revision `ed044fc9760bdf9fc075d0015ba1db07fa075355`
(Apache-2.0) defines the three entries in
`hw/top_earlgrey/ip/flash_ctrl/rtl/autogen/flash_ctrl_pkg.sv:397-424`.
See `hw/ip/flash_ctrl/rtl/flash_ctrl_lcmgr.sv:372-423,464-533,570-647`
for the response, counters and verification steps. The [terminal
check](../hold_ack/README.md#rtl-references) lists the receiver wiring.
