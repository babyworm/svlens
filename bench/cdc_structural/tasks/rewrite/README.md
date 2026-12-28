# Sequential assignments to a task-local value

An automatic task copies two arguments into an expression, then schedules
one nonblocking write to `q`. [labels.csv](labels.csv) fixes eight variants
of the blocking assignments and the expression reaching that final write.
The `data` column names the surviving source (`p` or `t`) or their XOR.

* `direct`, `update`, `reverse` and `compound` compute the same XOR. The
  temporary can appear on either side of the XOR or as the target of `^=`.
* `copy_p` and `copy_t` overwrite the first assignment with a plain copy.
* `drop_p` and `drop_t` overwrite a computed XOR. The discarded input must
  disappear from the data dependency of `q`.

[check_labels.py](check_labels.py) renders each case in two configurations
from [top.sv](top.sv). The clocks are unrelated. Use `--top top --extended-checks`
and score the two launch registers separately in each configuration.
The original template is `update_raw`.

| Configuration | Role | Pairs | Expected result |
|---|---|---:|---|
| raw | raw | 12 | Ac_cdc01 VIOLATION, unsynchronized launch to `q` |
| raw | absent | 4 | No launch to `q` crossing for the overwritten input |
| sync | join | 8 | Ac_cdc03 CAUTION, two separate two-FF chains meet at the XOR feeding `q` |
| sync | clean | 8 | Ac_cdc01 INFO for both synchronized inputs, no shared XOR at `q` |

In raw mode the pairs are `top.p` and `top.t` to `top.q`. In sync mode
they are `top.p` to `top.f` and `top.t` to `top.g`. The second stages are
`p_sync` and `t_sync`. A clean copy can extend one chain by another FF.
A missing raw violation and a missed reconvergence are different failure
modes. Report them separately.

Run `python3 -B check_labels.py` here with Yosys on PATH. The checker runs
`proc` without removing unused chains, verifies the clock and data pins,
then follows the D input of `q`. A discarded XOR may still exist in the
netlist. Only an XOR that drives that D pin establishes the join.
The script reads no CDC reports. Its `designs()` iterator yields an ID,
the generated RTL and the expected role for each launch.

These original cases cover structural dependencies. Whether a protocol
allows the two synchronized bits to change together is outside their scope.

## Limits and coverage

[limits.csv](limits.csv) pairs an in-budget control with a call that
exceeds one expansion limit. Run `python3 -B limits.py` here with
Icarus Verilog to confirm that both circuits still transfer the same
value to `q` for all four input combinations. The expression cases use
repeated OR with the same value. This preserves data but doubles the
number of reads in a fully substituted expression on each update.

Run `python3 -B tests/test_cdc_routes.py build-release/svlens -k task_expansion`
at the repository root. The controls must retain their real crossings.
Over-budget calls must report one `Setup_task` coverage notice per call
with the caller, the stopping location and the applicable limit. Score
these separately from CDC detections.
