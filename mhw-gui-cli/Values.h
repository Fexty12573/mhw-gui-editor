#pragma once

#include "Common.h"

#include <string>
#include <vector>

// Text of the command line -> values of the file. The formats are the ones dump prints. `context` is the start of the error
// messages, usually the argument the text comes from.

namespace cli {

[[nodiscard]] bool parse_bool(const std::string& text, const std::string& context);
[[nodiscard]] float parse_float(const std::string& text, const std::string& context);

// "1,2.5,3" -> {1, 2.5, 3}
[[nodiscard]] std::vector<float> parse_floats(const std::string& text, const std::string& context);

// A 32 bit integer (decimal, hex, negative) or the name of a value if `param` is an enum param
[[nodiscard]] s64 parse_integer(const std::string& text, const GUIInitParam& param, const std::string& context);

// Sets the value of an init param. Vectors are 4 comma separated numbers, colors are 0-255 like in dump.
void assign_init_param(GUIInitParam& param, const std::string& text, const std::string& context);

} // namespace cli
