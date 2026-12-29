# Opposite unpacked array directions

[directions.sv](directions.sv) contains seven receiver pins, including one with a missing word. [labels.json](labels.json) maps each whole producer to inclusive destination offsets `[low, high]` relative to the rightmost bit. The five producers and seven receivers define 14 present and 21 absent port pairs. Four bits of `missing.d[0]` float, at offsets 4 through 7. The other 60 receiver bits must connect to the indicated producer bits in order.

The fixture follows declaration order in each dimension. Actual `words[6:7]` connects to formal `direct.d[3:2]` with index 6 feeding index 3. The `copied` case first assigns the entire array to a wire declared in reverse direction. Only `manual` explicitly swaps the words. The output case binds `pair_tx.q[6:7]` to `relay[3:2]`. The nested case maps `grid[8][7]` to `nested.d[3][4]` and `grid[9][6]` to `nested.d[2][5]`.

Run in this directory with Python 3.10 or later and Yosys with the Slang plugin. An optional first argument selects the Yosys executable.

```sh
python3 check_oracle.py
svlens conn directions.sv --top array_directions --format json -o out
```

The oracle uses the Yosys netlist before cleanup, follows buffer connections back to independent top inputs and checks the actual pin and the flattened output. It accepts floating wires only where the labels require gaps. Three temporary RTL mutations change the copy, the driven word and a nested lane pair. Each must fail at exactly its affected receiver.

## Tool disagreement

Yosys 0.72+34 with `read_slang` and inspection of Verilator 5.032's generated assignments agreed on word order. Only Yosys was used to identify floating bits. Verilator's two-state handling cannot establish Z. The two frontends' agreement is the basis for these scoped labels.

```sh
verilator --cc --Mdir generated --top-module array_directions directions.sv
iverilog -g2012 -s direction_sample -o sample directions.sv sample.sv
vvp sample
```

For [sample.sv](sample.sv), the labeled hexadecimal sequence is `12 12 12 21 56 z2 1234`. Icarus Verilog 12.0 instead produced `21 12 21 21 65 2z 4321`. Keep these opposite-direction fixtures separate from the Icarus-checked parent suite. Both suites count the rightmost declared word from offset zero.
