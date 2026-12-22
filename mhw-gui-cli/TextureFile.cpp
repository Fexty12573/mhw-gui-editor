#include "pch.h"
#include "TextureFile.h"

#include "BinaryReader.h"
#include "Texture.h"

namespace cli {

std::pair<u32, u32> texture_file_size(const GUIFile& file, const GUITexture& tex, const Settings& settings,
    std::unique_ptr<OffscreenRenderer>& gfx, const std::string& target) {
    const auto path = resolve_texture_path(file, tex, settings);
    if (path.empty()) {
        const auto where = file.is_mhgu()
            ? "arcfs '" + settings.ArcfsPath + "'"
            : "nativePC '" + settings.NativePath + "', chunk '" + settings.ChunkPath + "'";
        throw std::runtime_error(target + ": --fit-textures found no texture file for '" + tex.Path + "' (" + where +
            "; set --native / --chunk / --arcfs or Config.toml)");
    }

    if (!gfx) {
        gfx = std::make_unique<OffscreenRenderer>(1, 1, false); // the loader creates D3D11 textures
    }

    Texture texture;
    try {
        BinaryReader reader(path);
        texture.load_from(reader, file.is_mhgu(), gfx->get_device(), gfx->get_context());
    } catch (const std::exception& e) {
        throw std::runtime_error(target + ": could not load " + path.generic_string() + ": " + e.what());
    }

    if (!texture.is_valid()) {
        throw std::runtime_error(target + ": could not load " + path.generic_string() + " (not a texture or an unknown format)");
    }

    if (texture.get_width() > UINT16_MAX || texture.get_height() > UINT16_MAX) {
        throw std::runtime_error(target + ": " + path.generic_string() + " is too large for the texture table");
    }

    return { texture.get_width(), texture.get_height() };
}

} // namespace cli
