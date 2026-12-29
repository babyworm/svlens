"""Enumerate every single-bit collision and a disjoint word for each layout."""

from itertools import product


def indices(left, right):
    # Count from the rightmost word regardless of the declaration direction.
    step = 1 if left > right else -1
    return range(right, left + step, step)


def nested_drivers():
    banks = [(1, 0), (0, 1), (7, 6), (6, 7), (-3, -4), (-4, -3)]
    rows = [(2, 1), (1, 2)]
    words = [(7, 0), (0, 7), (9, 2), (2, 9), (-1, -8), (-8, -1)]
    lines = ["module top(input wire clk, input wire [7:0] a, b);"]
    expected = {}
    for case, (bank, row, word) in enumerate(product(banks, rows, words)):
        shape = f"[{bank[0]}:{bank[1]}][{row[0]}:{row[1]}]"
        coords = product(indices(*bank), indices(*row), indices(*word))
        for offset, (i, j, bit) in enumerate(coords):
            for name, target in (("hit", j), ("miss", sum(row) - j)):
                wire = f"{name}_{case}_{offset}"
                lines.append(f"wire [{word[0]}:{word[1]}] {wire} {shape};")
                lines.append(f"assign {wire}[{i}][{j}] = a;")
                lines.append(f"assign {wire}[{i}][{target}][{bit}] = b[0];")
                if target == j:
                    expected["top." + wire] = [(offset, offset)]
    lines.append("endmodule")
    return "\n".join(lines), expected
