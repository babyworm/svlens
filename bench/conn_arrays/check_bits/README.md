# Packed command fields reaching a scalar error pin

[check_bits.sv](check_bits.sv) isolates the path from `top.tx.q[12:0]`
to `top.rx.d`. A function copies four fields of a packed request. The
eight-bit result widens to ten bits before two check bits are prepended.
A child module reduces alternating columns and the valid bit gates its
result. Neither the spare field nor the reserved field should affect
the receiver.

The source layout is valid at 12, operation at 11:10, spare at 9,
address at 8:6, mask at 5:4, kind at 3, check bits at 2:1 and reserved
at 0. The child sees the following word, most significant field first.

```systemverilog
{bus[2:1], 2'b0, bus[3], bus[8:6], bus[11:10], bus[5:4]}
```

[labels.csv](labels.csv) fixes the influential source offsets for each
configuration. [check_bits.py](check_bits.py) exposes `cases()` in the
same format as [gaps](../gaps/README.md). Each item contains the MODE
string, case name and a list of `(source, bit, destination, 0)` tuples.

| MODE | Purpose |
| --- | --- |
| 0, 1 | Use a width cast in a child port. Compare a field extractor with direct concatenation. |
| 2, 3 | Repeat the comparison with local reductions. |
| 4, 5 | Observe the even and odd masks individually. Their only shared dependency is valid. |
| 6, 7 | Observe just the command or just the two check bits, each gated by valid. |
| 8, 9 | Compare a width cast on a wire with explicit zero padding at the child port. |

## Verify the labels

Run from the repository root with Python 3.10+ and Yosys with Slang on PATH.

```sh
d=bench/conn_arrays/check_bits
python3 -B "$d/check_bits.py"
python3 -B "$d/check_bits.py" --svlens build-release/svlens --strict
```

The Yosys SAT check proves the source wiring, full child word and
both parity results for every configuration. It also proves modes
1, 2, 3, 8 and 9 equivalent to mode 0 at the observed pin. Two copies
receive the same request except for one input bit. A change at the
receiver for some binary request establishes dependence. The ten
configurations give 90 dependencies and 40 exclusions.

The optional svlens comparison uses the union of explicit source bits
and selector bits at the scalar destination. A port pair without bit
evidence earns no bit credit. `--strict` fails on missing or extra bits.
It does not grade duplicate rows or data versus control roles.

## Check the original command checker

Use the local OpenTitan revision
`ed044fc9760bdf9fc075d0015ba1db07fa075355`.

```sh
python3 -B "$d/check_bits.py" --opentitan bench/opentitan/.ot-src
python3 -B "$d/check_bits.py" --opentitan bench/opentitan/.ot-src \
    --svlens build-release/svlens --strict
```

The script verifies the relevant [source digests](../gaps/sources.sha256)
and stages only the packages, includes and RTL for the command checker.
It checks the word at `u_chk.data_i` after the field permutation and
16-bit zero extension. It then probes all 107 request bits at
`tlul_cmd_intg_chk.err_o`. The original module leaves the decoder's
data and syndrome outputs explicitly open. These warnings are expected.

* `hw/ip/tlul/rtl/tlul_pkg.sv` lines 64–83 and 145–154 define and extract
  the command fields.
* `hw/ip/tlul/rtl/tlul_cmd_intg_chk.sv` lines 19–32 connect the fields
  and gate the error pin with valid.

The local error pin has **49 dependencies** at offsets 8–16, 54–89
and 103–106 inclusive. The [separate GPIO check](../gaps/check_gpio.py)
also covers request size at offsets 98 and 99. The union matches its
51-bit write-enable label. This script verifies only the combinational
command stage. It makes no claim about reachable bus transactions,
sequential GPIO behavior or whole-chip coverage.
