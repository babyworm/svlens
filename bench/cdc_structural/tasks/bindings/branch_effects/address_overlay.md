# Indexed and fixed writes before packed concatenation

These 32 circuits combine two writes to a four-bit word declared
`[3:0]` or `[0:3]`. Six source FFs launch the fixed payload `p`,
indexed payload `d`, guard `t`, initial value `u` and address bits
`a1` and `a0`. The destination block initializes every lane from `u`,
performs both blocking writes, then rebuilds the word in declaration
order. The two destination FFs capture `u` in `q` and lane 0 or 3 in
`snapshot`. The fixed write targets the observed lane or the next
numeric index modulo four.

| Mode | First write | Last write | Indexed address |
| --- | --- | --- | --- |
| dynamic_first | indexed if t | fixed | a1, a0 |
| dynamic_last | fixed | indexed if t | a1, a0 |
| fixed_guard | indexed | fixed if t | a1, a0 |
| narrow | fixed | indexed if t | 0, a0 |

A final unconditional write to the observed lane removes all previous
data and address dependencies there. A final guarded write can retain
the previous value. A guard on a different fixed lane cannot affect the
sampled bit. In the narrow cases only lane 0 or 1 is addressable.
The independent launch `a1` still toggles.

The CSV labels all 384 source and destination pairs. The graph expects
92 data links, 64 controls and 228 absent pairs. Every live pair
crosses from `src_clk` to `dst_clk`. The indexed write uses the actual
address value even in ascending declarations.

## Replay

Run from this directory with Python 3, Icarus and Yosys with Slang.

```sh
python3 -B check_address_overlay.py --save out
```

Icarus checks 131,072 four-state RTL captures. An unknown index
leaves the prior lane intact. Only a known one enables an if branch.
Both Yosys frontends check clock pins and path roles, prove all 2,048
binary states with SAT and replay the process and synthesized netlists.
Every binary launch bit is flipped independently. Netlist X/Z differences
are counted separately.

A process decoder can retain paths from `a0`, `d` and `t` to observed
bit 3 when only 0 and 1 can be selected. The checker records these
paths in `proc_only`. The labels require an observable binary effect.
For example, the following two captures differ only in the wiring of
the high address bit. The launch order is `p,d,t,u,a1,a0`.

```sh
grep '^011011 ' out/address_dynamic_last_3_0_w3_r3/top.txt
grep '^011011 ' out/address_narrow_3_0_w3_r3/top.txt
```

The first captures `q,snapshot = 01` at address 3. The second captures
`00` at address 1. The earlier fixed write remains visible in lane 3.
