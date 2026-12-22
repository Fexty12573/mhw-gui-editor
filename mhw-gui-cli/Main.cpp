#include "pch.h"
#include "Commands.h"
#include "Console.h"

#include <spdlog/spdlog.h>

#include <iostream>
#include <vector>

int main(int argc, char** argv) {
    // stdout is reserved for the result of the command (JSON), everything the file loading code logs goes to stderr
    Console::get()->initialize();

    argparse::ArgumentParser program("mhw-gui-cli", "1.0");
    program.add_description(
        "Command line tool for MHW / MHGU .gui files: inspect, dump, modify and render previews without the editor.\n"
        "Results are printed to stdout (JSON unless noted), problems to stderr with a non-zero exit code.\n\n"
        "Typical session:\n"
        "  mhw-gui-cli info    barter_menu.gui --chunk <extracted chunk dir>\n"
        "  mhw-gui-cli tree    barter_menu.gui --animation 0\n"
        "  mhw-gui-cli render  barter_menu.gui --instance auto_menu00 -o menu.png --chunk <chunk dir>\n"
        "  mhw-gui-cli set     barter_menu.gui object:12.PosX=100 -o modified.gui\n"
        "\nTextures are looked up in --native, then --chunk (or the same settings in ./Config.toml).");

    std::vector<std::string> names;
    std::vector<cli::Command> commands;
    const auto add = [&](const char* name, cli::Command command) {
        names.emplace_back(name);
        commands.push_back(std::move(command));
        program.add_subparser(*commands.back().Parser);
    };

    add("info", cli::make_info_command());
    add("tree", cli::make_tree_command());
    add("dump", cli::make_dump_command());
    add("render", cli::make_render_command());
    add("set", cli::make_set_command());
    add("animate", cli::make_animate_command());
    add("sequence", cli::make_sequence_command());
    add("copy", cli::make_copy_command());
    add("new", cli::make_new_command());
    add("add", cli::make_add_command());
    add("clone", cli::make_clone_command());
    add("delete", cli::make_delete_command());
    add("header", cli::make_header_command());
    add("roundtrip", cli::make_roundtrip_command());
    add("validate", cli::make_validate_command());

    try {
        program.parse_args(argc, argv);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n\n";

        // Show the usage of the command that was being parsed, if there was one
        const argparse::ArgumentParser* shown = &program;
        for (size_t i = 0; i < commands.size(); ++i) {
            if (argc > 1 && names[i] == argv[1]) {
                shown = commands[i].Parser.get();
            }
        }

        std::cerr << shown->usage() << "\nRun with --help for the list of options.\n";
        return 2;
    }

    for (const auto& command : commands) {
        if (program.is_subcommand_used(*command.Parser)) {
            try {
                return command.Run(*command.Parser);
            } catch (const std::exception& e) {
                std::cerr << "error: " << e.what() << '\n';
                return 1;
            }
        }
    }

    std::cerr << program;
    return 2;
}
