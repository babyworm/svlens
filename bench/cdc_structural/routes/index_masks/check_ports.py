"""Follow the same FF pins across module boundaries with and without an alias."""

import tempfile
from collections import Counter
from pathlib import Path

if __package__:
    from .check_masks import examples, verify
else:
    from check_masks import examples, verify


def design(order, index, split, form):
    drivers = []
    for prefix, net, port, width in (("d", "data", "din", 4), ("a", "addr", "ain", 2)):
        if split:
            for i in range(width):
                j = 3 - i if prefix == "d" and order == "0:3" else i
                drivers.append(f"    ff {prefix}{i}(src_clk, {port}[{i}], {net}[{j}]);")
        else:
            drivers.append(f"    ff #({width}) {prefix}(src_clk, {port}, {net});")
    value = f"data[{index}]"
    if form == "assign":
        drivers.append(f"    wire chosen; assign chosen = {value};")
        value = "chosen"
    elif form == "bridge":
        drivers.append(f"    wire chosen; relay via({value}, chosen);")
        value = "chosen"
    elif form != "port":
        raise ValueError(form)
    return f"""module ff #(parameter W = 1)(input logic clk, input logic [W-1:0] d, output logic [W-1:0] q);
    always_ff @(posedge clk) q <= d;
endmodule
module relay(input wire i, output wire o);
    assign o = i;
endmodule
module top(input logic src_clk, dst_clk, input logic [3:0] din, input logic [1:0] ain, output logic q);
    wire [{order}] data;
    wire [1:0] addr;
{chr(10).join(drivers)}
    ff capture(dst_clk, {value}, q);
endmodule
"""


def cases():
    for name, order, index, offsets, labels in examples():
        for split in (False, True):
            for form in ("port", "assign", "bridge"):
                yield name, split, form, design(order, index, split, form), offsets, labels


if __name__ == "__main__":
    totals = Counter()
    with tempfile.TemporaryDirectory() as folder:
        for key, split, form, rtl, offsets, labels in cases():
            verify(f"{key} {split} {form}", rtl, offsets, labels, Path(folder), totals)
    print(dict(totals))
