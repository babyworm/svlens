#pragma once

// Answers questions about pointers and synchronizers from the logic itself, however its RTL is written.

#include "bit_model.h"

#include <functional>
#include <optional>
#include <unordered_set>

namespace sv_cdccheck {

struct Effort;
constexpr size_t MaxGrayEffort = size_t(1) << 20; // of one question, a fraction of a second

/// Whether an input bit is a reset at a level.
using ResetPins = std::function<bool(const slang::ast::ValueSymbol&, uint32_t, bool)>;

/// The register that counts for `code`, the bits of one register, if `code` always holds the Gray code of a count
/// that stays or goes up by one at each clock edge, except in a reset. That is another register, which `code` follows
/// at once or one edge later, or `code` itself. A fixed permutation of the Gray bits is allowed when the register
/// loads only from the counter and asynchronous controls. Empty when this is not proven.
Word countOf(BitModel& model, const Word& code, const ResetPins& is_reset, Effort& effort);

/// Number of slots in a proven cyclic single-bit encoding, or zero without a proof.
size_t grayRingSlots(BitModel& model, const Word& code, const ResetPins& is_reset, Effort& effort);

/// Whether the registers of a write pointer can wait for the registers `other_side`, or for logic that is not modelled,
/// while `memory` is written. A FIFO that does so when it is full overwrites an entry, unless it always leaves that one
/// free or its inputs prevent the write. Empty when this is not known, as for a write that reads what the pointer waits
/// for in another way, or that something else holds back.
std::optional<bool> writesWhenFull(BitModel& model, const Word& pointer, const Word& memory, const Word& other_side,
                                   Effort& effort);

/// Whether the second stage of a synchronizer reads one of the bits `own` of the first `stage` more than once: two of
/// its bits load it, or logic that is not modelled reads it and decides about a load. Empty when this is not known.
std::optional<bool> readsTwice(BitModel& model, const Word& stage, const std::unordered_set<Bit>& own,
                               const Word& second, Effort& effort);

/// The position in `from` of the one bit that each bit of `to` loads, inverted or not. It is -1 if the load is another
/// function of `from`, and -2 if it does not read them. An enable can hold the bit, and a set or a clear that does not
/// read `from` can come before the load.
std::vector<int> copiesOf(BitModel& model, const Word& from, const Word& to, Effort& effort);

} // namespace sv_cdccheck
