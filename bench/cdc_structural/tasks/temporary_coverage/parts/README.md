# Reading part of a packed temporary

A receiver can read two fully assigned bits without reading the third
bit of the word. These 12 cases test whether that third bit actually
carries state between rising edges of dst_clk.

The source FFs p, t and u use src_clk. In the destination process,
blocking assignments seed selected bits of a. Then q samples the parity
of the specified pair and snapshot samples t. Finally a takes {p,t,u}.
The high bit of a thus receives p for the next destination edge.
There are no external readers of a.

## Reference labels

* In whole, split, upper, reverse, concat, gap and reverse_gap both
  sampled bits have already been assigned. The result is q = t XOR u.
  No destination FF needs p. In the gap cases the missing middle bit
  is outside the read.
* In held and reverse_held the read moves to include the old high bit.
  The result is q = previous_p XOR t. In early the missing assignment
  comes after the read, with the same result.
* In held_concat and reverse_held_concat the concatenation includes
  the old high bit and q = previous_p XOR u.

The CSV records which of the 12 candidate words requires a prior bit.
Five do. Their high bit is a[2] in [2:0] or a[0] in [0:2]. The q_sources
column names the immediate FF sources, where a denotes that high bit.
The three drivers listed in a_d_lsb_first apply to the retained word
after proc and opt. Only its high bit is needed after synth. The other
seven cases have no a endpoint. These labels cover 51 source and
destination pairs at word granularity.

## Verification

Run here with Python 3.10 or newer, Icarus and Yosys with Slang.

```sh
python3 -B test_parts.py
python3 -B check_labels.py --save out
cd out/held
iverilog -g2012 -s tb -o sim top.sv rtl_tb.sv
vvp sim
yosys native.ys
yosys -m slang slang.ys
```

The [parent history experiment](../README.md) holds the five visible FFs
equal before testing each destination edge. Of 96 binary history pairs,
40 produce different captures. The RTL replay covers 3,072 four-state
histories. For three matched pairs the unit tests check that changing
only the read switches sensitivity from zero to all eight binary launches.

Each frontend checks 376 SAT cases and replays 192 binary histories
after synthesis. The SAT checks leave a initially free for covered
reads and enumerate all eight prior words for the others. The verifier
also checks the parity inputs, snapshot D and retained high bit at
proc, opt and synth. Stage-specific FF counts are in inventory.json.

## Exhaustive three-bit reads

Run `python3 -B sweep.py --save masks` for a separate set of 546 cases.
Each generated SV file is a standalone top module. The CSV marks which
bits q reads from the previous and current words. Bit 0 of a mask always
means the rightmost declared bit, including in ascending ranges.

The sweep takes every nonempty read and write mask, both directions and
right bounds 0, -2 and 5. Each read uses a concatenation. The two
adjacent two-bit masks also use a fixed range and both indexed forms.
Of these designs 360 need prior state and 186 do not.

The combined Icarus replay launches all eight previous words followed
by all eight current words in each design. After 34,944 captures the
script requires the parity of the selected old and new bits to match
the RTL. Run `python3 -B test_sweep.py` for the mask and replay tests.
Many forms describe the same circuit. Keep this sweep separate from
the 12 manually paired designs and from real-design detection rates.
