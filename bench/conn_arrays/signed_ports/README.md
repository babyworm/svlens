# Signed carriers and packed port fields

A four-bit sender feeds 21 input ports including implicit and explicit
extensions, field selections and signed or unsigned intermediate wires.
[labels.csv](labels.csv) declares the numeric source and the field consumed
at each receiver. The last column counts the input vectors that change
the decoded integer. A nonzero count calls for one `TYPE_MISMATCH` error
at that connection.

The consumer contract matters for fields. For example, the receiver
extracts the signed six-bit payload of `packet` below an independent tag.
The whole packet has no signed numeric interpretation. The full slice in
`all_bits` carries the original number and is consumed as unsigned.
An intentional slice can still violate a different consumer's contract.

Run the independent Icarus check and the svlens regression from the root.

```sh
python3 -B bench/conn_arrays/signed_ports/check_sign.py
python3 -B tests/test_conn_arrays.py build-release/svlens -k numeric_ports
```

The simulator reports expected padding warnings. It compares both ends
as separately converted integers on all 16 data words and both tag
values. This gives 672 comparisons. Ten receivers change the value on
16 vectors each. Eleven preserve it. For example, an unsigned 8 routed
through a signed four-bit carrier reaches a signed six-bit receiver as
−8 and an unsigned one as 56. Applying a four-bit sign to a different
field in the same packet would give the wrong reference.

These are binary input tests. They do not measure X/Z propagation,
behavior after the receiver, or whole-design false positive rates.
