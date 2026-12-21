// shell_tags.hpp  --  title / artist / duration read by FFmpeg, used for WMA and incomplete M4A tags.
#pragma once

#include <string>

namespace fm {

bool shell_tags(const std::wstring& path, std::string& title, std::string& artist, double& seconds);

} // namespace fm
