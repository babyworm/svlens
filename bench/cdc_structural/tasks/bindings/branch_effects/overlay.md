# Partial writes before packed concatenation

A function that updates a field can be lowered to a whole-word
concatenation. These circuits use that concatenation directly so the
test can isolate which earlier assignments still reach the sampled bit.

Each of the 96 designs has three independent source FFs (`p`, `t`, `u`)
and two destination FFs (`q`, `snapshot`). The 576 labels in
`overlay_labels.csv` cover every source and destination pair. There
are 224 data links, 80 control links and 272 absent links. Both clocks
are positive-edge triggered. Every live pair crosses from `src_clk` to
`dst_clk`, giving 304 expected raw alerts.

## Write order

The destination block initializes all four bits of `saved` from `u`.
A blocking write replaces one lane. The block then reassembles the word
in declaration order and captures the observed lane in `snapshot`.
The independent capture `q` always samples `u`.

The ranges are `[3:0]`, `[0:3]`, `[7:4]` and `[-3:0]`. Each lane
is observed twice per mode. The write targets that lane or its next
neighbor in declaration order, wrapping at the end. All indices are
fixed. The table shows which inputs affect `snapshot`. A listed `t`
is a control. The other listed inputs supply data.

| Mode | First write | Sampled lane when reassembled | Same lane | Neighbor |
| --- | --- | --- | --- | --- |
| clear | zero | `p` if `t` is one, otherwise the saved lane | p, t | p, t, u |
| payload | `p` | zero if `t` is one, otherwise the saved lane | p, t | t, u |
| guard | `p` only if `t` is one | saved lane | p, t, u | u |

In the same-lane clear and payload cases, other lanes still read the
old word. Their dependence on `u` must stay out of the observed lane.
In a neighboring guard case, neither the data nor the condition of the
write can affect the observed lane.

## Independent checks

Run from this directory with Python 3, Icarus (`iverilog` and `vvp`),
and Yosys with its Slang plugin on the search path.

```sh
python3 -B check_overlay.py --save out
```

Omit `--save out` to discard the temporary files. The checker compares
the generated labels with the CSV, replays all 6,144 four-state RTL
captures, and checks the FF clocks and data and control pins in both
Yosys frontends. Each frontend proves all 768 binary launch states
with SAT. It also replays the process and synthesized netlists.
Flipping one launch bit at a time across every binary input checks
both presence and absence. Netlist X/Z differences are counted
separately. No svlens results enter these labels.

To inspect a same-lane clear case separately, use the saved files.

```sh
cd out/overlay_clear_3_0_w3_r3
iverilog -g2012 -s tb -o sim top.sv tb.sv
vvp sim
yosys -m slang slang.ys
yosys native.ys
```

With `p,t,u = 0,0,1`, the two captured bits `q,snapshot` must be
`10`. Changing just the earlier write to lane 2 gives `11`.
