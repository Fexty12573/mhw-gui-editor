#pragma once

#include <string>


struct Settings {
    static constexpr const char* const DEFAULT_SETTINGS_FILE = "Config.toml";

    // The editor creates a default Config.toml in the working directory if there is none, tools that only read the settings
    // pass false.
    explicit Settings(bool create_default_file = true);

    bool load(const std::string& file = DEFAULT_SETTINGS_FILE);
    bool save();

    std::string ChunkPath;
    std::string NativePath;
    std::string ArcfsPath;
    std::string Theme;

    bool AllowMultipleKV8References = false;
    bool AllowMultipleKV32References = false;
    bool AllowMultipleKV128References = false;

    bool AutoAdjustKeyFrames = false;
};

