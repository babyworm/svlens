# Distinct FF mappings with the same examples

[top.sv](top.sv) drives four 8-bit registers from one launch word.
`first` and `second` agree on the routes from source bits 0 and 1.
They differ at receiver bits 3 and 5. `again` repeats the entire
mapping of `second`. These three outputs check that sharing metadata
does not discard a connection. The fourth receiver, `mixed`, uses two
selectors, a replicated bit and several data slices.

[check_maps.py](check_maps.py) lists the expected dependencies from
least to most significant destination bit. It follows the data and
select pins of Yosys muxes from each destination D back to its launch Q.
It checks both `proc` and `proc; opt` and simulates all 256 inputs on the
original RTL and both netlists using Icarus. Varying each launch bit
individually checks the presence or absence of every candidate path.

Run `python3 bench/cdc_structural/routes/bit_maps/check_maps.py` from the
project root. There are 35 live data paths, three live selector paths
and 218 absent pin pairs. These are bit-level dependencies. Multiple
dependencies can share an RTL path or a packed range in the viewer.

The `with_wires()` variant routes each bit through a named intermediate
signal and adds `choose_2` and `choose_7` on the mux controls. Its two
identical permutations must traverse different names. The checker
repeats the pin and simulation checks for both designs, giving 1,536
capture samples across the two RTL sources and four netlists. Compare
names against the source RTL because synthesis may remove aliases.
