#include "pch.h"
#include "GUIPreviewLibrary.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <stdexcept>

PreviewLibrary::PreviewLibrary(const Settings& settings, Loader loader, ID3D11Device* device, ID3D11DeviceContext* context)
    : m_settings(settings), m_loader(std::move(loader)), m_device(device), m_context(context) {
}

std::filesystem::path PreviewLibrary::find_file(const std::string& relative_path) const {
    for (const auto& root : { m_settings.NativePath, m_settings.ChunkPath }) {
        if (root.empty()) {
            continue;
        }

        std::error_code error;
        if (auto path = std::filesystem::path(root) / relative_path; std::filesystem::is_regular_file(path, error)) {
            return path;
        }
    }

    return {};
}

GUIFile* PreviewLibrary::get_gui(const std::string& path) {
    if (const auto it = m_files.find(path); it != m_files.end()) {
        return it->second.get();
    }

    auto& file = m_files[path];
    try {
        const auto full_path = find_file(path + ".gui");
        if (full_path.empty()) {
            throw std::runtime_error("there is no such file in the native / chunk directory");
        }

        auto loaded = m_loader(full_path);
        if (!loaded || loaded->get_version() != GUIFile::Version::MHW) {
            throw std::runtime_error("it is not an MHW file");
        }

        file = std::move(loaded);
    } catch (const std::exception& e) {
        spdlog::error("Could not load GUI file {}: {}", path, e.what());
        m_errors[path] = e.what();
    }

    return file.get();
}

std::string PreviewLibrary::get_error(const std::string& path) const {
    const auto it = m_errors.find(path);
    return it != m_errors.end() ? it->second : std::string{};
}

const std::string* PreviewLibrary::find_gui_path(const GUIFile* file) const {
    const auto it = std::ranges::find_if(m_files, [file](const auto& entry) { return entry.second.get() == file; });
    return it != m_files.end() ? &it->first : nullptr;
}

void PreviewLibrary::load_texture(GUITexture& texture) {
    const auto relative_path = texture.Path + (texture.Meta.RenderTargetType == 1 ? ".rtex" : ".tex");

    auto it = m_textures.find(relative_path);
    if (it == m_textures.end()) {
        it = m_textures.emplace(relative_path, Texture{}).first;

        const auto path = find_file(relative_path);
        if (path.empty()) {
            spdlog::error("Could not find texture: {}", texture.Path);
            return;
        }

        try {
            BinaryReader stream(path);
            it->second.load_from(stream, false, m_device, m_context);
        } catch (...) {
            spdlog::error("Could not load texture: {}", texture.Path);
        }
    }

    texture.RenderTexture = it->second;
}
