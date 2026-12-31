#pragma once

#include "delivery_config.h"
#include "sv-cdccheck/types.h"

namespace slang::ast {
class Compilation;
}

namespace sv_cdccheck {

void reviewDelivery(slang::ast::Compilation& compilation, const ClockDatabase& clocks,
                    const std::vector<DeliveryContract>& contracts, const std::string& top, int maxDepth, int nodeLimit,
                    int maxSteps, bool missingMode, std::vector<CrossingReport>& crossings);

} // namespace sv_cdccheck
