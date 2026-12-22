#include "pch.h"
#include "Commands.h"
#include "Validate.h"

#include <algorithm>
#include <atomic>
#include <iostream>
#include <map>
#include <thread>

namespace cli {

namespace {

constexpr int EXIT_PROBLEMS = 4; // 1 is "the command itself failed", 3 is used by roundtrip

const char* severity_name(Severity severity) {
    switch (severity) {
    case Severity::Error: return "error";
    case Severity::Warning: return "warning";
    default: return "info";
    }
}

struct FileResult {
    std::filesystem::path Path;
    ProblemList Problems;
};

void check_file(FileResult& result, const Settings& settings, ExternalFiles& external) {
    auto& problems = result.Problems;
    check_layout(read_file_bytes(result.Path), problems);
    if (problems.count(Severity::Error) > 0) {
        problems.add("not-checked", "file", "The content wasn't checked: fix the errors first, they keep the file from being read");
        return;
    }

    try {
        const auto file = load_gui_file(result.Path, false);
        check_content(*file, settings, external, problems);
    } catch (const std::exception& e) {
        // Not supposed to happen after check_layout(), but one file must not take the others down
        problems.add("value-out-of-file", "file", std::string("The file can't be read: ") + e.what());
    }
}

// The files to check, directories stand for all .gui files below them
std::vector<std::filesystem::path> collect_files(const std::vector<std::string>& arguments) {
    std::vector<std::filesystem::path> files;
    for (const auto& argument : arguments) {
        if (std::filesystem::is_regular_file(argument)) {
            files.emplace_back(argument);
        } else if (std::filesystem::is_directory(argument)) {
            const auto first = static_cast<ptrdiff_t>(files.size());
            for (const auto& entry : std::filesystem::recursive_directory_iterator(argument)) {
                if (entry.is_regular_file() && entry.path().extension() == ".gui") {
                    files.push_back(entry.path());
                }
            }

            std::sort(files.begin() + first, files.end());
            if (static_cast<ptrdiff_t>(files.size()) == first) {
                throw std::runtime_error("No .gui files in " + argument);
            }
        } else {
            throw std::runtime_error("No such file or directory: " + argument);
        }
    }

    return files;
}

json counts_to_json(const ProblemList& problems) {
    return {
        { "errors", problems.count(Severity::Error) },
        { "warnings", problems.count(Severity::Warning) },
        { "infos", problems.count(Severity::Info) },
    };
}

json to_json(const FileResult& result, bool strict, size_t limit) {
    const auto& problems = result.Problems;
    const auto counts = counts_to_json(problems);

    // Errors first, the place in the file second (that is the order they were found in)
    std::vector<const Problem*> sorted;
    for (const auto& problem : problems.all()) {
        sorted.push_back(&problem);
    }

    std::ranges::stable_sort(sorted, {}, [](const Problem* p) { return p->Kind->Level; });

    json codes = json::object();
    json list = json::array();
    size_t omitted = 0;
    for (const auto* problem : sorted) {
        auto& count = codes[std::string(problem->Kind->Code)];
        count = count.is_null() ? size_t{ 1 } : count.get<size_t>() + 1;
        if (limit != 0 && count.get<size_t>() > limit) {
            ++omitted;
            continue;
        }

        list.push_back({
            { "severity", severity_name(problem->Kind->Level) },
            { "code", problem->Kind->Code },
            { "place", problem->Place },
            { "message", problem->Message },
        });
    }

    json out = {
        { "file", result.Path.generic_string() },
        { "ok", problems.count(Severity::Error) == 0 && (!strict || problems.count(Severity::Warning) == 0) },
    };

    out.update(counts);
    out["codes"] = std::move(codes);
    out["problems"] = std::move(list);
    if (omitted > 0) {
        out["omitted"] = omitted;
    }

    return out;
}

int run_validate(const argparse::ArgumentParser& command) {
    const bool compact = command.get<bool>("--compact");

    if (command.get<bool>("--list-checks")) {
        json checks = json::array();
        for (const auto& check : get_checks()) {
            checks.push_back({ { "code", check.Code }, { "severity", severity_name(check.Level) }, { "description", check.Description } });
        }

        print_json({ { "checks", std::move(checks) } }, compact);
        return 0;
    }

    if (!command.is_used("files")) {
        throw std::runtime_error("Say which files to check (.gui files or directories with such files)");
    }

    const int limit = command.get<int>("--limit");
    if (limit < 0) {
        throw std::runtime_error("--limit has to be 0 (no limit) or greater");
    }

    const auto settings = get_settings(command);
    for (const auto& directory : { settings.ChunkPath, settings.NativePath }) {
        if (!directory.empty() && !std::filesystem::is_directory(directory)) {
            throw std::runtime_error("No such directory: " + directory + " (--chunk / --native, or Config.toml)");
        }
    }

    std::vector<FileResult> results;
    for (auto& path : collect_files(command.get<std::vector<std::string>>("files"))) {
        results.push_back({ std::move(path), {} });
    }

    ExternalFiles external;
    std::atomic<size_t> next = 0;
    std::vector<std::exception_ptr> failures(results.size());
    {
        std::vector<std::jthread> threads;
        const auto thread_count = std::min<size_t>(results.size(), std::clamp(std::thread::hardware_concurrency(), 1u, 8u));
        for (size_t t = 0; t < thread_count; ++t) {
            threads.emplace_back([&] {
                for (size_t i; (i = next++) < results.size();) {
                    try {
                        check_file(results[i], settings, external);
                    } catch (...) {
                        failures[i] = std::current_exception();
                    }
                }
            });
        }
    }

    for (const auto& failure : failures) {
        if (failure) {
            std::rethrow_exception(failure);
        }
    }

    const bool strict = command.get<bool>("--strict");
    size_t errors = 0, warnings = 0, infos = 0;
    json files = json::array();
    for (const auto& result : results) {
        errors += result.Problems.count(Severity::Error);
        warnings += result.Problems.count(Severity::Warning);
        infos += result.Problems.count(Severity::Info);
        files.push_back(to_json(result, strict, static_cast<size_t>(limit)));
    }

    const bool ok = errors == 0 && (!strict || warnings == 0);
    print_json({ { "ok", ok }, { "errors", errors }, { "warnings", warnings }, { "infos", infos }, { "files", std::move(files) } }, compact);
    return ok ? 0 : EXIT_PROBLEMS;
}

} // namespace

Command make_validate_command() {
    auto parser = std::make_unique<argparse::ArgumentParser>("validate");
    parser->add_description(
        "Checks whether MHW .gui files are sound and says what is wrong where: structure, IDs, params, values, and with --chunk / --native\n"
        "the textures and .gui files they refer to. The rules were measured over the files of the game, none of which has an error.");
    parser->add_epilog("Exit code: 0 no errors, 4 errors (with --strict: or warnings), 1 the check itself failed.");
    parser->add_argument("files").metavar("GUI").help(".gui files, or directories that are searched for .gui files").nargs(argparse::nargs_pattern::any);
    parser->add_argument("--strict").help("Warnings count like errors for \"ok\" and the exit code").flag();
    parser->add_argument("--limit").metavar("N").help("Problems to print per file and code, 0 for all (\"codes\" always has the full counts)").scan<'i', int>().default_value(20);
    parser->add_argument("--list-checks").help("Print all checks with their severity instead of checking files").flag();
    add_resource_arguments(*parser);
    add_output_arguments(*parser);
    return { std::move(parser), run_validate };
}

} // namespace cli
