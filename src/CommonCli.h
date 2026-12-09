#pragma once

#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace commoncli {

// Exit-code contract shared by every mode (see `svlens help <mode>`).
// Finding counts (conn active issues, cdc violations) saturate below the
// error code so CI can always tell "N findings" from "svlens failed".
inline constexpr int kToolErrorExit = 255;   // usage, input, compile, or I/O error
inline constexpr int kMaxFindingsExit = 254; // cap for count-based exit codes

inline int findingsExit(size_t count) {
    return count > static_cast<size_t>(kMaxFindingsExit) ? kMaxFindingsExit : static_cast<int>(count);
}

struct BasicCliState {
    std::string outputDir;
    bool showHelp = false;
    bool showVersion = false;
};

struct BothModeDispatch {
    std::vector<std::string> connArgs;
    std::vector<std::string> cdcArgs;
    std::string outputBase = "./svlens_reports";
    bool explicitOutput = false;
};

bool optionTakesValue(std::string_view opt,
                      const std::unordered_set<std::string>& valueOptions);

bool consumeBasicCliArg(std::string_view arg,
                        int& i,
                        int argc,
                        const char* const* argv,
                        BasicCliState& state);

std::string installHint();
std::string docsHint();
std::string productBoundaryNote();
std::string passThroughNote();

BothModeDispatch routeBothModeArgs(int argc, char* argv[],
                                   int startIndex,
                                   const std::unordered_set<std::string>& connValueOptions,
                                   const std::unordered_set<std::string>& cdcValueOptions);

} // namespace commoncli
