#pragma once

#include "Common.h"

#include <functional>
#include <memory>

namespace cli {

struct Command {
    std::unique_ptr<argparse::ArgumentParser> Parser;
    std::function<int(const argparse::ArgumentParser&)> Run; // returns the process exit code
};

[[nodiscard]] Command make_info_command();
[[nodiscard]] Command make_tree_command();
[[nodiscard]] Command make_dump_command();
[[nodiscard]] Command make_render_command();
[[nodiscard]] Command make_set_command();
[[nodiscard]] Command make_animate_command();
[[nodiscard]] Command make_sequence_command();
[[nodiscard]] Command make_copy_command();
[[nodiscard]] Command make_new_command();
[[nodiscard]] Command make_add_command();
[[nodiscard]] Command make_clone_command();
[[nodiscard]] Command make_delete_command();
[[nodiscard]] Command make_header_command();
[[nodiscard]] Command make_roundtrip_command();
[[nodiscard]] Command make_validate_command();

// Adds --compact, for the commands that print JSON
void add_output_arguments(argparse::ArgumentParser& command);

} // namespace cli
