#pragma once

#include "GUIParamTemplates.h"

#include <optional>
#include <string_view>

// What can be said about a param by its name alone. Which params a type has is in GUIParamTemplates.h.

namespace cli {

// Types the game's files use for objects / instances (every other type is unknown territory)
[[nodiscard]] bool is_known_object_type(ObjectType type);
[[nodiscard]] bool is_known_instance_type(ObjectType type);

// The type of a param with this name (init params and animated ones), nullopt if no file has a param like that. The name decides it,
// with one exception: ResolutionAdjust is INT for objects and INIT_INT for instances.
[[nodiscard]] std::optional<ParamType> get_param_type(std::string_view name, bool instance);

// Smallest and largest value of the params that are enums, measured over the 303 files of MHW. `Certain`: the enum is known
// (GUITypes.h), otherwise it is only what the files use.
struct EnumRange {
    s64 Min;
    s64 Max;
    bool Certain;
};

[[nodiscard]] std::optional<EnumRange> get_enum_range(std::string_view name);

} // namespace cli
