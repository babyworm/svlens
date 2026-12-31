# Task words read through a runtime index

A task reads one bit or two adjacent bits of a four-bit word, and a
launch FF supplies the index. The [8 circuits](designs.py) write the
word in the caller, in the task or in a task variable before that read.
The word is assigned on every capturing edge before it is read, so no
earlier value survives.

The [labels](labels.csv) cover each pair of five launch FFs and two
receiving FFs: 30 data paths, 17 control paths and 33 absent pairs. The
index bits are controls. All other labels follow from the lanes that
the index can reach.

* `entry` reads the word as the caller left it. `written` replaces one
  lane first, `cleared` ties one lane to zero, and `branch` replaces a
  lane only when `p` is high, which makes `p` a control.
* `local` and `store` write the selected bit back to the same word, in a
  task variable and in the module variable.
* `up` and `down` read two bits with `+:` and `-:`. One index bit is
  fixed, so one lane of the word can never reach each output.

## Reproduce

Use Python 3.10+, Icarus and Yosys with Slang. Run from the repository root.

```sh
b=bench/cdc_structural/tasks/bindings/branch_effects/words/runtime_read
python3 -B "$b/test_runtime_read.py"
python3 -B "$b/check_labels.py" --save build/runtime-read
```

The checker runs 8,192 four-state RTL vectors. For the 256 binary
vectors it checks that changing one input can affect exactly the labeled
outputs, proves 512 transitions with SAT across the two frontends, and
replays the lowered and synthesized netlists. It also checks FF clocks and
the data or control role of each labeled pin. The netlists for `up` and
`down` keep a pin for the unreachable lane, which the checker lists as
`proc_only`. The checks call no CDC tool.
