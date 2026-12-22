#pragma once

#include "GUIFile.h"
#include "Settings.h"

#include <argparse/argparse.hpp>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <memory>
#include <string>

namespace cli {

using json = nlohmann::ordered_json;

// Adds --config / --chunk / --native / --arcfs, the places textures are loaded from
void add_resource_arguments(argparse::ArgumentParser& command);

// Settings for the command: Config.toml of the working directory (or --config) overridden by the command line.
// Nothing is ever written, unlike the editor the CLI doesn't create a Config.toml.
[[nodiscard]] Settings get_settings(const argparse::ArgumentParser& command);

// Reads a .gui file. Throws std::runtime_error if it can't be read or isn't a GUI file. MHW files whose indices lead nowhere (or in
// circles) are refused as well, following these would crash, unless `check_indices` is false.
[[nodiscard]] std::unique_ptr<GUIFile> load_gui_file(const std::filesystem::path& path, bool check_indices = true);

// Adds --output / --in-place / --dry-run / --no-dedupe, for the commands that change a file
void add_save_arguments(argparse::ArgumentParser& command);

// Throws unless the command line says where the result goes (call it before doing any work)
void check_save_arguments(const argparse::ArgumentParser& command);

// get_settings() with the optimizations of --no-dedupe. The command needs add_resource_arguments() and --no-dedupe.
[[nodiscard]] Settings get_save_settings(const argparse::ArgumentParser& command);

// Writes the file to where the save arguments say and adds the path as "output" to `result`. Does nothing with --dry-run.
void save_result(const GUIFile& file, const argparse::ArgumentParser& command, const std::filesystem::path& input, json& result);

// Where the editor would load the texture from (nativePC first, then chunk), empty if there is no such file
[[nodiscard]] std::filesystem::path resolve_texture_path(const GUIFile& file, const GUITexture& texture, const Settings& settings);

// A float as the shortest number that reads back as the same float (0.35 instead of 0.3499999940395355), null if not finite
[[nodiscard]] json float_to_json(float value);

// Prints the JSON value followed by a newline to stdout
void print_json(const json& value, bool compact);

[[nodiscard]] const char* format_name(const GUIFile& file);

// Finds an animation by ID or, failing that, by name. Throws std::runtime_error with the candidates if there is none.
[[nodiscard]] const GUIAnimation& find_animation(const GUIFile& file, const std::string& id_or_name);

// Finds an instance by index or by name. Throws std::runtime_error if there is none.
[[nodiscard]] const GUIInstance& find_instance(const GUIFile& file, const std::string& index_or_name);

// "1920x1080" -> {1920, 1080}; "12.5,40" -> {12.5, 40}
[[nodiscard]] std::pair<double, double> parse_pair(const std::string& text, char separator, const char* what);

} // namespace cli
