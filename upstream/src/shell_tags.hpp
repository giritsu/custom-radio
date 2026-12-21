// shell_tags.hpp  --  song title / artist as Windows reads them (what Explorer shows), for WMA files.
//
// Uses Windows' property system; the calling thread must have COM initialized. Needs a full path.
#pragma once

#include <string>

namespace fm {

bool shell_tags(const std::wstring& path, std::string& title, std::string& artist, double& seconds);

} // namespace fm
