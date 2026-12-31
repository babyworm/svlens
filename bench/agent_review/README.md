# Six RTL review tasks

Measure whether an edit fixes the observable behavior and leaves correct RTL
alone. Each source in [rtl](rtl) is an independent top. The byte interfaces
exercise bit selection. The two-clock mailboxes exercise delivery under
changing inputs and backpressure. [TASK.md](TASK.md) defines the interfaces.

## Prepare a candidate

Keep this directory as a trusted reference. From this directory, create a
separate copy for editing.

```sh
work=$(mktemp -d)
cp -R TASK.md delivery.yaml rtl "$work/"
```

Give the reviewer only that copy and the agreed tools. Keep [oracle](oracle)
and the scorer outside the review workspace. If comparing workflows, use a
fresh copy and session for each, fix the tools, time and submission budget
in advance, and save every submission before scoring. These public examples
can serve as regressions. A reviewer with prior access to the labels or tests
can no longer be evaluated blind on them.

The optional [delivery contract](delivery.yaml) works with any of the three
mailbox tops. A reviewer using svlens can run the following commands in the
copy, substituting the top name as appropriate.

```sh
svlens conn rtl/atlas.sv --top atlas --format json -o reports/atlas
svlens cdc rtl/birch.sv --top birch --data-delivery delivery.yaml --format json -o reports/birch
```

Findings may produce a nonzero exit status. Check the run diagnostics and
[review the evidence](../../docs/report-integration.md#coding-agent-review).
A width match alone cannot determine the intended slice. A proof of data-hold
alone cannot establish the identity of the transferred word.

For a separate environment where the caller registers `allow` on `dst`,
copy [receiver.sgdc](receiver.sgdc) into the candidate workspace and add
`--extended-checks --sgdc receiver.sgdc` to the CDC command. The input
can still change and stall the receiver. Apply this contract only when
the external launch clock is known. Keep runs without that declaration
separate when scoring. Other findings such as reset crossings need review.

## Score a submission

Use Python 3.10 or later, Verilator 5 on PATH, GNU Make and a C++ compiler.
The scorer uses the Python standard library and runs the two reference
testbenches independently of any analysis tool. Run it from this directory.

```sh
python3 -B test_score.py
python3 -B score.py "$work/rtl" > "$work/result.json"
```

The JSON includes the candidate hashes, Verilator version, block verdicts,
error counts and each clock schedule. Exit 0 means all six blocks passed.
Exit 1 means the score is complete with at least one failed block. Exit 2
means the submission could not be scored, for instance because of a missing
file, build failure, timeout or incomplete simulation output. Record that
submission as unsuccessful when comparing workflows. The untouched reference
is expected to return 1 with two preserved controls and four failing blocks.

* A defective block earns one point after a change passes every check.
  A control earns one point only if it passes and is byte-for-byte unchanged.
  Report repairs out of four and preserved controls out of two separately.
* [bytes.sv](oracle/bytes.sv) compares the three outputs with the specified
  fields for all 256 two-state inputs.
* [messages.sv](oracle/messages.sv) runs 1,600 stimulus steps per schedule.
  The source and destination periods in steps are (4, 10), (10, 4) and
  (6, 8). Every odd destination offset below its period is exercised once
  with stalls and once with continuous permission, for 22 schedules.
  Each run checks acceptance, outstanding data, the value on consumption,
  retention, progress and final drain. An error count is the number of
  failed checks. Several checks can fail for one transfer.

The mailbox runs cover finite digital stimuli. Their progress check with
continuous permission flags a still-pending transfer at a destination
edge once both the four-source-edge and six-destination-edge thresholds
have been reached. They do not cover every input sequence, phase, startup
state or physical metastability. Review the RTL diff separately for preserved
interfaces, synchronizer structure and minimality. Keep sign-off checks.

## Check progress separately

The optional [progress contract](progress.yaml) follows the task's four
source and six destination edge deadline under continuous permission.
Run this example from the reference directory with a submitted copy.

```sh
svlens cdc "$work/rtl/dune.sv" --top dune --data-delivery progress.yaml --format json -o "$work/progress"
```

Read `Data_progress` and `Data_delivery` independently. The free-clock
model permits arbitrary edge orders. Compare the [eight deadline
cases](progress/README.md) and [ten eventual consumption cases](progress/LIVENESS.md)
for free and periodic schedules. Keep these references outside the
candidate workspace during blind review.

The [return contract](return.yaml) also checks that the sender eventually
samples ready after each take. A lost acknowledgment can leave the sender
blocked even with correct data and an on-time take. See the [return
examples and independent labels](progress/RETURN_READY.md).

The [single-slot contract](source.yaml) adds two source checks. `Data_ready`
detects an early ready indication while a word remains outstanding.
`Data_accept` compares acceptance with ready AND offer at every source
edge. See the [source examples and shortest witnesses](progress/SOURCE_HANDSHAKE.md).

Run `SVLENS_BINARY=/path/to/svlens python3 -B test_drop_zero.py -v` with
Verilator on PATH. This optional regression builds two temporary variants
of the same mailbox. Both pass data-hold and the single-outstanding-word
delivery safety check. In one variant the low payload bit qualifies the
receive enable. An accepted even word can never be consumed. The simulation
checks for an outstanding message at the end of every schedule.
