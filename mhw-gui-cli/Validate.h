#pragma once

#include "GUIFile.h"
#include "ReferenceScan.h"
#include "Settings.h"

#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Checks of .gui files. The rules were measured over the 303 files of the game, which are correct by definition: a rule only is an
// error if none of them breaks it. See docs/cli.md for the list, `validate --list-checks` prints it.

namespace cli {

enum class Severity {
    Error,      // the file is broken, or the game will not do what the file says
    Warning,    // suspicious: no or hardly any file of the game is like that
    Info,
};

struct Check {
    std::string_view Code;
    Severity Level;
    std::string_view Description;
};

// All checks, a problem is one of these
[[nodiscard]] std::span<const Check> get_checks();

struct Problem {
    const Check* Kind;
    std::string Place;      // as the other commands address it: "object:12.PosX", "param:7", "header", ...
    std::string Message;
};

class ProblemList {
public:
    // `code` has to be one of get_checks()
    void add(std::string_view code, std::string place, std::string message);

    [[nodiscard]] const std::vector<Problem>& all() const { return m_problems; }
    [[nodiscard]] size_t count(Severity severity) const;

private:
    std::vector<Problem> m_problems;
};

// Other .gui files that the checked ones refer to, each is loaded once. Can be used by several threads.
class ExternalFiles {
public:
    struct Entry {
        std::unique_ptr<GUIFile> File;                                  // null if it couldn't be read
        std::map<u32, std::vector<AnimationReference>> ChildAnimations; // animation ID -> the animations its objects play
    };

    // `path` is an existing file
    [[nodiscard]] const Entry& get(const std::filesystem::path& path);

private:
    std::mutex m_mutex;
    std::map<std::filesystem::path, std::unique_ptr<std::pair<std::once_flag, Entry>>> m_entries;
};

// Checks the bytes of an MHW file before anything is parsed: whether the tables, strings and values are inside of the file. The
// loader relies on that, a file with errors here must not be loaded (it would read garbage or allocate without end).
void check_layout(std::span<const u8> bytes, ProblemList& problems);

// Checks the content of a (MHW) file. Works for files that were just edited in memory, too. Files the content refers to are only
// looked for if `settings` has a chunk or nativePC directory.
void check_content(const GUIFile& file, const Settings& settings, ExternalFiles& external, ProblemList& problems);

// The parts of the above that every command relies on: these throw std::runtime_error with the first problem. The other commands
// follow indices and trees without checking them.
void require_loadable(std::span<const u8> bytes, const std::filesystem::path& path);
void require_sane_indices(const GUIFile& file, const std::filesystem::path& path);

[[nodiscard]] std::vector<u8> read_file_bytes(const std::filesystem::path& path);

// Whether these are the bytes of an MHW file (the only ones the checks are for)
[[nodiscard]] bool is_mhw_file(std::span<const u8> bytes);

} // namespace cli
