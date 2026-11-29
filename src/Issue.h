#pragma once

#include "ConnectionGraph.h"

#include <optional>
#include <string>
#include <vector>

namespace connect {

struct Issue {
    enum class Type {
        WIDTH_MISMATCH,
        TYPE_MISMATCH,
        DANGLING_OUTPUT,
        UNDRIVEN_INPUT,
        PROTOCOL_INCOMPLETE,
        CONVENTION,
        EXPECT_MISSING,
        EXPECT_FORBIDDEN,
        SYNTH_RISK,
        LINT
    };

    enum class Severity {
        ERROR,
        WARN,
        INFO
    };

    Type type;
    Severity severity;
    PortInfo port;
    std::optional<Connection> connection;
    std::string detail;
    // Surface line/column from upstream StyleObservation through Issue
    // so JSON consumers don't need to regex-parse the detail string.
    // Zero means "not available".
    uint32_t lineNumber = 0;
    uint32_t columnNumber = 0;
    std::string ruleId; // optional user-defined checker ID
    // Source file for issues located outside the analyzed compilation's
    // source manager (e.g. lint findings); used with lineNumber/columnNumber.
    std::string file;

    static const char* typeToString(Type t) {
        switch (t) {
            case Type::WIDTH_MISMATCH:  return "WIDTH_MISMATCH";
            case Type::TYPE_MISMATCH:   return "TYPE_MISMATCH";
            case Type::DANGLING_OUTPUT: return "DANGLING_OUTPUT";
            case Type::UNDRIVEN_INPUT:  return "UNDRIVEN_INPUT";
            case Type::PROTOCOL_INCOMPLETE: return "PROTOCOL_INCOMPLETE";
            case Type::CONVENTION:       return "CONVENTION";
            case Type::EXPECT_MISSING:   return "EXPECT_MISSING";
            case Type::EXPECT_FORBIDDEN: return "EXPECT_FORBIDDEN";
            case Type::SYNTH_RISK:
                return "SYNTH_RISK";
            case Type::LINT:
                return "LINT";
            }
        return "UNKNOWN";
    }

    static const char* severityToString(Severity s) {
        switch (s) {
            case Severity::ERROR: return "ERROR";
            case Severity::WARN:  return "WARN";
            case Severity::INFO:  return "INFO";
        }
        return "UNKNOWN";
    }
};

} // namespace connect
