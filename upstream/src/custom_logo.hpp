#pragma once

#include "radio_engine.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace fm {

// Custom's own logo picture. Custom borrows the logo slot of Thrillbilly Mud Club Radio, a hidden
// station that is not on the wheel (station_icon = -1). The game reads that logo's texture (256x256
// BC7) with DirectStorage; the plugin hands that read the user's picture instead.
// Nothing on disk is changed. The read is recognised by its place in ttdb_ui.ttpf (GTA VI 1.0.2.1); if
// it does not come, the wheel shows the Thrillbilly logo.
// An empty image_path selects the bundled CUSTOM artwork for both functions.
// An explicit blank custom_logo INI entry skips the image loader altogether.
bool custom_logo_start(LogFn log, const std::wstring& image_path);
void custom_logo_stop();

// The picture (any format Windows decodes: PNG, JPG, BMP, GIF, TIFF, ...) scaled to 256x256 and
// encoded as the game stores the texture: BC7, tiled. 65536 bytes; empty on failure (`error` says why).
std::vector<uint8_t> custom_logo_encode(const std::wstring& image_path, std::string& error);

} // namespace fm
