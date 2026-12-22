#include "pch.h"
#include "Common.h"
#include "Validate.h"

#include "BinaryReader.h"
#include "BinaryWriter.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <iostream>
#include <stdexcept>

namespace cli {

void add_resource_arguments(argparse::ArgumentParser& command) {
    command.add_argument("--config")
        .metavar("TOML")
        .help("Settings file, defaults to ./Config.toml if that exists (only used for the directories below)")
        .default_value(std::string{});
    command.add_argument("--chunk")
        .metavar("DIR")
        .help("Directory the MHW chunks were extracted to (textures are loaded from <DIR>/<texture path>.tex)")
        .default_value(std::string{});
    command.add_argument("--native")
        .metavar("DIR")
        .help("MHW nativePC directory, takes precedence over --chunk")
        .default_value(std::string{});
    command.add_argument("--arcfs")
        .metavar("DIR")
        .help("MHGU arcfs directory")
        .default_value(std::string{});
}

Settings get_settings(const argparse::ArgumentParser& command) {
    Settings settings(false);

    if (const auto config = command.get<std::string>("--config"); !config.empty()) {
        if (!settings.load(config)) {
            throw std::runtime_error("Could not read the settings file " + config);
        }
    } else if (std::filesystem::exists(Settings::DEFAULT_SETTINGS_FILE)) {
        settings.load(Settings::DEFAULT_SETTINGS_FILE);
    }

    if (const auto chunk = command.get<std::string>("--chunk"); !chunk.empty()) {
        settings.ChunkPath = chunk;
    }

    if (const auto native = command.get<std::string>("--native"); !native.empty()) {
        settings.NativePath = native;
    }

    if (const auto arcfs = command.get<std::string>("--arcfs"); !arcfs.empty()) {
        settings.ArcfsPath = arcfs;
    }

    return settings;
}

std::unique_ptr<GUIFile> load_gui_file(const std::filesystem::path& path, bool check_indices) {
    if (!std::filesystem::is_regular_file(path)) {
        throw std::runtime_error("No such file: " + path.string());
    }

    // The loader trusts all offsets and counts
    if (const auto bytes = read_file_bytes(path); is_mhw_file(bytes)) {
        require_loadable(bytes, path);
    }

    auto file = std::make_unique<GUIFile>();

    try {
        BinaryReader reader(path);
        file->load_from(reader);
    } catch (const std::exception& e) {
        throw std::runtime_error("Could not read " + path.string() + ": " + e.what());
    }

    if (file->get_version() != GUIFile::Version::MHW && file->get_version() != GUIFile::Version::MHGU) {
        throw std::runtime_error(path.string() + " is not a GUI file (or has an unknown version)");
    }

    file->update_indices();
    if (check_indices && !file->is_mhgu()) {
        require_sane_indices(*file, path);
    }

    return file;
}

void add_save_arguments(argparse::ArgumentParser& command) {
    command.add_argument("-o", "--output").metavar("GUI").help("Where to save the modified file");
    command.add_argument("--in-place").help("Overwrite the input file").flag();
    command.add_argument("--dry-run").help("Only print what would change").flag();
    command.add_argument("--no-dedupe").help("Write one key value entry per reference instead of sharing identical values").flag();
}

void check_save_arguments(const argparse::ArgumentParser& command) {
    if (!command.get<bool>("--dry-run") && !command.get<bool>("--in-place") && !command.is_used("--output")) {
        throw std::runtime_error("Say where to write the result: --output <file>, --in-place or --dry-run");
    }
}

// Identical values share one key value entry unless --no-dedupe is given. The result is closer to the size of the original files
// than with one entry per reference (what the editor's AllowMultipleReferences = false does).
Settings get_save_settings(const argparse::ArgumentParser& command) {
    auto settings = get_settings(command);
    const bool dedupe = !command.get<bool>("--no-dedupe");

    settings.AllowMultipleKV8References = dedupe;
    settings.AllowMultipleKV32References = dedupe;
    settings.AllowMultipleKV128References = dedupe;
    return settings;
}

void save_result(const GUIFile& file, const argparse::ArgumentParser& command, const std::filesystem::path& input, json& result) {
    if (command.get<bool>("--dry-run")) {
        return;
    }

    const auto output = command.get<bool>("--in-place") ? input : std::filesystem::path(command.get<std::string>("--output"));
    if (const auto parent = output.parent_path(); !parent.empty()) {
        std::filesystem::create_directories(parent);
    }

    {
        BinaryWriter writer(output);
        file.save_to(writer, get_save_settings(command));
        writer.finish();
    }

    result["output"] = std::filesystem::absolute(output).generic_string();
}

std::filesystem::path resolve_texture_path(const GUIFile& file, const GUITexture& texture, const Settings& settings) {
    const char* extension = texture.Meta.RenderTargetType == 1 ? ".rtex" : ".tex";
    const auto relative = texture.Path + extension;

    if (file.is_mhgu()) {
        const auto path = std::filesystem::path(settings.ArcfsPath) / relative;
        return !settings.ArcfsPath.empty() && std::filesystem::exists(path) ? path : std::filesystem::path{};
    }

    for (const auto& root : { settings.NativePath, settings.ChunkPath }) {
        if (root.empty()) {
            continue;
        }

        if (const auto path = std::filesystem::path(root) / relative; std::filesystem::exists(path)) {
            return path;
        }
    }

    return {};
}

json float_to_json(float value) {
    if (!std::isfinite(value)) {
        return nullptr;
    }

    return std::stod(std::format("{}", value));
}

void print_json(const json& value, bool compact) {
    std::cout << value.dump(compact ? -1 : 2, ' ', false, json::error_handler_t::replace) << '\n';
}

const char* format_name(const GUIFile& file) {
    return file.is_mhgu() ? "MHGU" : "MHW";
}

namespace {

bool parse_unsigned(const std::string& text, u32& out) {
    if (text.empty()) {
        return false;
    }

    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), out);
    return ec == std::errc{} && ptr == text.data() + text.size();
}

} // namespace

const GUIAnimation& find_animation(const GUIFile& file, const std::string& id_or_name) {
    u32 id = 0;
    if (parse_unsigned(id_or_name, id)) {
        const auto it = std::ranges::find_if(file.animations(), [id](const GUIAnimation& a) { return a.ID == id; });
        if (it != file.animations().end()) {
            return *it;
        }
    }

    const auto it = std::ranges::find_if(file.animations(), [&](const GUIAnimation& a) { return a.Name == id_or_name; });
    if (it != file.animations().end()) {
        return *it;
    }

    std::string message = "No animation with the ID or name '" + id_or_name + "'. Animations (ID: name):";
    for (const auto& anim : file.animations()) {
        message += "\n  " + std::to_string(anim.ID) + ": " + anim.Name;
    }

    throw std::runtime_error(message);
}

const GUIInstance& find_instance(const GUIFile& file, const std::string& index_or_name) {
    u32 index = 0;
    if (parse_unsigned(index_or_name, index) && index < file.instances().size()) {
        return file.instances()[index];
    }

    const auto it = std::ranges::find_if(file.instances(), [&](const GUIInstance& i) { return i.Name == index_or_name; });
    if (it != file.instances().end()) {
        return *it;
    }

    std::string message = "No instance with the index or name '" + index_or_name + "'. Instances (index: name):";
    for (const auto& inst : file.instances()) {
        message += "\n  " + std::to_string(inst.Index) + ": " + inst.Name;
    }

    throw std::runtime_error(message);
}

std::pair<double, double> parse_pair(const std::string& text, char separator, const char* what) {
    const auto pos = text.find(separator);
    if (pos == std::string::npos) {
        throw std::runtime_error(std::string("Invalid ") + what + " '" + text + "', expected <a>" + separator + "<b>");
    }

    try {
        size_t used_a = 0, used_b = 0;
        const auto a = std::stod(text.substr(0, pos), &used_a);
        const auto b = std::stod(text.substr(pos + 1), &used_b);
        if (used_a != pos || used_b != text.size() - pos - 1) {
            throw std::invalid_argument("trailing characters");
        }

        return { a, b };
    } catch (const std::exception&) {
        throw std::runtime_error(std::string("Invalid ") + what + " '" + text + "', expected <a>" + separator + "<b>");
    }
}

} // namespace cli
