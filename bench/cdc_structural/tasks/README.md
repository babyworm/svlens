# Automatic tasks and CDC

## Packed inputs

[lanes.sv](lanes.sv) passes two FFs from different clocks to a task.
Only one bit reaches `first` on `clk_b`. [labels.csv](labels.csv)
identifies its driver for each `MODE`. Each mode has two variants.

| Driver | STAGES | Expected structural result |
| --- | --- | --- |
| `src` on `clk_a` | 1 | Violation from `src` to `first` |
| `src` on `clk_a` | 2 | Two-FF synchronizer reported as information |
| `side` on `clk_b` | 1 or 2 | No cross-clock dependency |

The examples include a task that assigns a module FF, a task that
copies its output to a local temporary before an FF write, ascending
indices, opposite argument ranges and a nonzero-based part-select.

## Local copies

The [sequential updates](rewrite/README.md) exercise blocking updates
to a local before the final nonblocking write. They check raw crossings,
reconvergence after two independent synchronizers and overwritten inputs.

[locals.sv](locals.sv) adds 10 variants with a blocking assignment to a
task-local temporary, followed by nonblocking writes to destination FFs.
[locals.csv](locals.csv) names the two drivers independently. A `src`
connection to `first` is part of a two-stage chain ending in `q`. A
`src` connection to `raw` is always a violation, even if the same source
also feeds the chain.

Modes 0 and 1 isolate the extra tap. Modes 2 and 3 reuse the temporary
between writes. Modes 4 and 5 share its value. Modes 6 and 7 select
packed inputs. Modes 8 and 9 overwrite the temporary before the FF
samples it. A later blocking assignment cannot change an earlier
scheduled nonblocking write.

## Constant masks

[masks.sv](masks.sv) drives a direct assignment and a local copy
through constant AND and OR masks. [masks.csv](masks.csv) names every
destination FF's D input. `raw_and` and `raw_or` each read `src` across
clocks. The inputs to `blocked_and` and `blocked_or` are constants, so
neither should trigger a glitch warning on the path to the next FF.

## Nested calls

[nested.sv](nested.sv) forwards task inputs directly, in a different
order, through a temporary, across three calls, or in a packed pair.
[nested.csv](nested.csv) uses the same driver and stage labels as the
packed-input cases. [named.sv](named.sv) and [named.csv](named.csv)
exercise named arguments written out of declaration order.

The task model expands tasks and void functions of the same module, with
automatic or static storage ([routines](routines/README.md)).
An expansion can have up to eight active calls and 128 statement visits,
including the pass that substitutes each caller's arguments. Expression
substitution stops beyond depth eight. Recursive calls and side-effecting
arguments are outside this model. An unsupported call can leave a path
unreported.

## Nested output copies

[output.sv](output.sv) passes an input through a nested task's output
and a local temporary before the FF write. [output.csv](output.csv)
identifies the input that reaches the FF. Modes 2 and 3 put the output
first in both argument lists and copy the second input.

An automatic wrapper can forward one output when its only statement
calls an automatic task that copies one input with a blocking assignment.
Each argument must name a distinct whole signal with a type equivalent
to its formal parameter.
Aliases, side effects, conditional writes and conversions keep the full
call as a possible dependency, so an unused input may still cause a warning.

## Reproduce

From this directory run `python3 check_labels.py` with Yosys on PATH.
The checker synthesizes 59 variants with `read_verilog` and verifies
each positive-edge FF's clock and immediate D input independently of
svlens. Run `python3 check_labels.py --read-slang` if Yosys provides
`read_slang`. It adds the four named-argument variants, for 63 total.
That front end shares the slang parser with svlens. Yosys checks the
resulting FF connections. Both examples below should report one violation.

```sh
svlens cdc --top top lanes.sv -G MODE=0 -G STAGES=1 --sdc ../clocks.sdc --strict --format json -o reports
svlens cdc --top top locals.sv -G MODE=0 --sdc ../clocks.sdc --strict --format json -o taps
```

The structural labels assume asynchronous clocks. They do not establish
that a pulse is long enough to reach the receiver.
