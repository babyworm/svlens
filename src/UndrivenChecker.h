#pragma once
#include "Checker.h"
namespace connect {
class UndrivenChecker : public IChecker {
public:
    explicit UndrivenChecker(bool inputs = true, bool nets = false) : inputs_(inputs), nets_(nets) {}
    std::vector<Issue> check(const ConnectionGraph& graph) const override;

private:
    bool inputs_;
    bool nets_;
};
} // namespace connect
