#pragma once

#include "Common.h"
#include "Offscreen.h"

namespace cli {

// Size of the texture file the entry points at, loaded with the editor's texture loader from where dump / render find it.
// `gfx` is created if it is needed (the loader creates D3D11 textures), `target` is the start of the error messages.
[[nodiscard]] std::pair<u32, u32> texture_file_size(const GUIFile& file, const GUITexture& tex, const Settings& settings,
    std::unique_ptr<OffscreenRenderer>& gfx, const std::string& target);

} // namespace cli
