#pragma once

#include "GUIFile.h"
#include "Settings.h"
#include "Texture.h"

#include <d3d11.h>

#include <filesystem>
#include <map>
#include <memory>
#include <string>


// Game files that a GUI refers to: other .gui files (GUIResource) and their textures. Everything is looked up in the nativePC directory
// first, then in the chunk directory, and is only loaded once.
class PreviewLibrary {
public:
	PreviewLibrary(const Settings& settings, ID3D11Device* device, ID3D11DeviceContext* context);

	// `path` is the one of a GUIResource, e.g. ui\common\button. Null if there is no such file or it can't be read.
	[[nodiscard]] GUIFile* get_gui(const std::string& path);

	// The path get_gui() was called with, null if the file isn't from here
	[[nodiscard]] const std::string* find_gui_path(const GUIFile* file) const;

	// Loads a texture of a file from get_gui(). They aren't loaded together with the file, most of them are never needed.
	void load_texture(GUITexture& texture);

	// Empty if the file doesn't exist
	[[nodiscard]] std::filesystem::path find_file(const std::string& relative_path) const;

private:
	Settings m_settings;
	ID3D11Device* m_device;
	ID3D11DeviceContext* m_context;

	std::map<std::string, std::unique_ptr<GUIFile>> m_files; // null = couldn't be loaded
	std::map<std::string, Texture> m_textures;
};
