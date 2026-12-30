"""Decode one CDC network bit range without filling gaps between RAM columns."""

from typing import NamedTuple


class PinRange(NamedTuple):
    lo: int
    hi: int
    start: int
    span: int
    stride: int
    copies: int
    aligned: bool
    control: bool

    def pairs(self):
        for row in range(self.copies):
            base = self.start + row * self.stride
            for i in range(self.lo, self.hi):
                if self.aligned:
                    yield i, base + i - self.lo
                else:
                    for j in range(base, base + self.span):
                        yield i, j

    def bitsets(self):
        # A geometric series gives the same column in every word.
        pattern = 1
        if self.copies > 1:
            pattern = ((1 << (self.copies * self.stride)) - 1) // ((1 << self.stride) - 1)
        if self.aligned:
            for i in range(self.lo, self.hi):
                yield i, i + 1, pattern << (self.start + i - self.lo)
        else:
            yield self.lo, self.hi, (pattern * ((1 << self.span) - 1)) << self.start


def decode_lane(lane, source_width, dest_width):
    lo, hi = lane["source"]
    a, b = lane["dest"]
    kind = lane["kind"]
    if (kind not in ("aligned", "control", "dependency", "broadcast")
            or any(type(v) is not int for v in (lo, hi, a, b))
            or not (0 <= lo < hi <= source_width and 0 <= a < b <= dest_width)
            or (kind == "broadcast" and hi != lo + 1)):
        raise ValueError("Invalid pin range")
    if "repeat" in lane:
        rep = lane["repeat"]
        if not isinstance(rep, dict):
            raise ValueError("Invalid repeat descriptor")
        stride, count, aligned = rep.get("stride"), rep.get("count"), rep.get("aligned")
        if (kind == "aligned" or "aligned" in lane or type(count) is not int or count < 1
                or type(stride) is not int or stride <= 0):
            raise ValueError("Invalid repeat geometry")
        span = b - a - (count - 1) * stride
        if not 0 < span <= stride:
            raise ValueError("Invalid repeated column span")
    else:
        count, stride, span = 1, b - a, b - a
        aligned = lane.get("aligned", kind == "aligned")
        if (kind == "aligned" and not aligned) or (aligned and kind in ("broadcast", "dependency")):
            raise ValueError("Invalid alignment flag")
    if type(aligned) is not bool or (aligned and span != hi - lo):
        raise ValueError("Invalid aligned column count")
    return PinRange(lo, hi, a, span, stride, count, aligned, kind == "control")
