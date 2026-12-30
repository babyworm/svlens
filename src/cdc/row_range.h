#pragma once

#include "sv-cdccheck/types.h"
#include <algorithm>

namespace sv_cdccheck {

// The first half-open slice and any copies at the same word offset.
struct RowRange {
    int lo, hi;
    int stride = 0, count = 1;

    int end() const { return hi + (count - 1) * stride; }

    static RowRange source(const BitRoute& route) {
        return {route.src_lo, route.src_lo + route.sourceColumns(), route.source_stride, route.sourceWords()};
    }

    static RowRange destination(const BitRoute& route, int srcLo, int srcHi) {
        const bool aligned = route.positional || route.word_aligned;
        const int start = route.dst_lo + (aligned ? srcLo - route.src_lo : 0);
        return {start, start + (aligned ? srcHi - srcLo : route.columns()), route.word_stride, route.words()};
    }

    // Only the first and last words can be cut. Keep all interior
    // copies together and report the offset into the original slice.
    void clip(int start, int stop, auto&& visit) const {
        if (start >= stop || stop <= lo || start >= end())
            return;
        int first = stride ? std::max(0, (start - lo) / stride) : 0;
        const int last = stride ? std::min(count - 1, (stop - 1 - lo) / stride) : 0;
        auto part = [&](int row) {
            const int base = lo + row * stride;
            const int left = std::max(start, base), right = std::min(stop, hi + row * stride);
            if (left < right)
                visit(RowRange{left, right}, left - base);
        };
        if (first == last) {
            part(first);
            return;
        }
        if (start > lo + first * stride)
            part(first++);
        const int limit = last + (stop >= hi + last * stride);
        if (first < limit)
            visit(RowRange{lo + first * stride, hi + first * stride, stride, limit - first}, 0);
        if (last == limit)
            part(last);
    }
};

} // namespace sv_cdccheck
