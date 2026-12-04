#include "pch.h"
#include "Commands.h"
#include "Json.h"

#include <fstream>
#include <iostream>

namespace cli {

namespace {

int run_dump(const argparse::ArgumentParser& command) {
    const auto settings = get_settings(command);
    const auto file = load_gui_file(command.get<std::string>("file"));

    DumpOptions options;
    for (const auto& section : command.get<std::vector<std::string>>("--section")) {
        if (std::ranges::find(DUMP_SECTIONS, section) == DUMP_SECTIONS.end()) {
            std::string valid;
            for (const auto& name : DUMP_SECTIONS) {
                valid += (valid.empty() ? "" : ", ") + name;
            }

            throw std::runtime_error("Unknown section '" + section + "', the sections are: " + valid);
        }

        options.Sections.insert(section);
    }

    if (command.is_used("--animation")) {
        options.AnimationId = find_animation(*file, command.get<std::string>("--animation")).ID;
    }

    const auto result = dump_file(*file, options, settings);

    if (command.is_used("--output")) {
        const auto path = std::filesystem::path(command.get<std::string>("--output"));
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw std::runtime_error("Could not open " + path.string() + " for writing");
        }

        out << result.dump(command.get<bool>("--compact") ? -1 : 2, ' ', false, json::error_handler_t::replace) << '\n';
        return 0;
    }

    print_json(result, command.get<bool>("--compact"));
    return 0;
}

} // namespace

Command make_dump_command() {
    auto parser = std::make_unique<argparse::ArgumentParser>("dump");

    std::string sections;
    for (const auto& name : DUMP_SECTIONS) {
        sections += (sections.empty() ? "" : ", ") + name;
    }

    parser->add_description(
        "Dumps the contents of a .gui file as JSON. Objects and instances carry their init params (the values are the ones stored "
        "in the file, colors are 0-255), object sequences carry their animated params with the key frames. Tables refer to "
        "each other by index. An object's sequences are the object sequences ObjectSequenceIndex + 0..sequenceCount-1 of the "
        "animation it belongs to.\n"
        "Sections: " + sections + " (the vertex buffer is only dumped when asked for).");
    parser->add_argument("file").help("The .gui file");
    parser->add_argument("-s", "--section").metavar("NAME").help("Only dump this section (can be repeated)").append()
        .default_value(std::vector<std::string>{});
    parser->add_argument("--animation").metavar("ID|NAME").help("Only the objects, sequences and object sequences of this animation");
    parser->add_argument("-o", "--output").metavar("JSON").help("Write to a file instead of stdout");
    add_resource_arguments(*parser);
    add_output_arguments(*parser);

    return { std::move(parser), run_dump };
}

} // namespace cli
