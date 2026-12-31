"""Decode CDC network bit ranges without filling gaps between RAM columns."""

from typing import NamedTuple


class Slice(NamedTuple):
    start: int
    span: int
    stride: int
    copies: int

    def bases(self):
        for row in range(self.copies):
            yield self.start + row * self.stride


class PinRange(NamedTuple):
    source: Slice
    dest: Slice
    aligned: bool
    control: bool

    def pairs(self):
        for src in self.source.bases():
            for offset in range(self.source.span):
                for dst in self.dest.bases():
                    if self.aligned:
                        yield src + offset, dst + offset
                    else:
                        for j in range(dst, dst + self.dest.span):
                            yield src + offset, j

    def bitsets(self):
        # A geometric series gives the same column in every word.
        start, span, stride, copies = self.dest
        pattern = 1
        if copies > 1:
            pattern = ((1 << (copies * stride)) - 1) // ((1 << stride) - 1)
        mask = (pattern if self.aligned else pattern * ((1 << span) - 1)) << start
        for base in self.source.bases():
            if self.aligned:
                for i in range(self.source.span):
                    yield base + i, base + i + 1, mask << i
            else:
                yield base, base + self.source.span, mask


def endpoint(lane, name, width):
    a, b = lane[name]
    if type(a) is not int or type(b) is not int or not 0 <= a < b <= width:
        raise ValueError("Invalid pin range")
    key = "source_repeat" if name == "source" else "repeat"
    if key not in lane:
        return Slice(a, b - a, b - a, 1), None
    rep = lane[key]
    if not isinstance(rep, dict) or not {"stride", "count", "aligned"} <= rep.keys():
        raise ValueError("Invalid repeat descriptor")
    stride, count, aligned = rep["stride"], rep["count"], rep["aligned"]
    if (type(count) is not int or count < 1 or type(stride) is not int or stride <= 0
            or type(aligned) is not bool):
        raise ValueError("Invalid repeat geometry")
    span = b - a - (count - 1) * stride
    if not 0 < span <= stride:
        raise ValueError("Invalid repeated column span")
    return Slice(a, span, stride, count), aligned


def decode_lane(lane, source_width, dest_width):
    source, read = endpoint(lane, "source", source_width)
    dest, write = endpoint(lane, "dest", dest_width)
    kind = lane["kind"]
    if (kind not in ("aligned", "control", "dependency", "broadcast")
            or (kind == "broadcast" and source.span * source.copies != 1)):
        raise ValueError("Invalid pin range")
    if read is not None or write is not None:
        if (kind == "aligned" or "aligned" in lane
                or (read is not None and write is not None and read != write)):
            raise ValueError("Inconsistent repeat alignment")
        aligned = read if read is not None else write
    else:
        aligned = lane.get("aligned", kind == "aligned")
        if (kind == "aligned" and not aligned) or (aligned and kind in ("broadcast", "dependency")):
            raise ValueError("Invalid alignment flag")
    if type(aligned) is not bool or (aligned and dest.span != source.span):
        raise ValueError("Invalid aligned column count")
    return PinRange(source, dest, aligned, kind == "control")
