#pragma once
#include "Checker.h"
namespace connect {
class DanglingChecker : public IChecker {
public:
    std::vector<Issue> check(const ConnectionGraph& graph) const override;
};

class UnreadInputChecker : public IChecker {
public:
    std::vector<Issue> check(const ConnectionGraph& graph) const override;
};

class UnreadOutputChecker : public IChecker {
public:
    std::vector<Issue> check(const ConnectionGraph& graph) const override;
};
} // namespace connect
