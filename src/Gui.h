#pragma once

#include <string>

namespace svlens {

// Launch only after all requested reports have been closed successfully.
void openGuiReport(const std::string& directory, const char* filename);

} // namespace svlens
