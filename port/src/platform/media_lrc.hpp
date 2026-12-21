#pragma once

#include <string>
#include <vector>
#include "../lyrics.hpp"

namespace fm::platform {

// Parse ordinary and enhanced LRC. Metadata tags are ignored; [offset:n] shifts following lines.
bool parse_lrc_stamp(const std::string& tag, double& seconds);
std::vector<LyricLine> parse_lrc(const std::string& text);

} // namespace fm::platform
