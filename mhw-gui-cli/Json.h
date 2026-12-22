#pragma once

#include "Common.h"

#include <optional>
#include <set>
#include <vector>

namespace cli {

// Everything dump_file() can emit, in the order it emits it. "header" and "animations" are always part of the default set.
inline const std::vector<std::string> DUMP_SECTIONS = {
    "header", "animations", "sequences", "objects", "object-sequences", "instances", "textures", "resources",
    "general-resources", "flows", "flow-processes", "font-filters", "messages", "vertices",
};

struct DumpOptions {
    std::set<std::string> Sections;     // empty = everything except the vertex buffer
    std::optional<u32> AnimationId;     // only objects / sequences / object sequences that belong to this animation
};

// Value of an init param the way it is stored in the file (colour params are 0..255 again, the editor keeps them as 0..1).
// Reference types (TEXTURE, RESOURCE, ...) and INT are signed so that "none" shows up as -1.
[[nodiscard]] json init_param_value_to_json(const GUIInitParam& param);

// Name of the enum value for the init params that are enums (BlendState, SamplerState, ControlPoint, ...), null otherwise
[[nodiscard]] const char* init_param_enum_name(const GUIInitParam& param);

// {name, type, value, enum?, use?}  (use is only there when the "Use" flag of the param is clear)
[[nodiscard]] json init_param_to_json(const GUIInitParam& param);
[[nodiscard]] json init_params_to_json(const GUIFile& file, u32 first, u32 count);

// An animated param with its key frames: {index, name, type, parentId, keys: [{value, index, frame, mode, curve?}]}
[[nodiscard]] json param_to_json(const GUIFile& file, const GUIParam& param);

// [left, top, right, bottom]
[[nodiscard]] json rect_to_json(const GUIRect& rect);
[[nodiscard]] json quad_to_json(const GUIQuad& quad);

// Header information and the number of entries of every table
[[nodiscard]] json header_to_json(const GUIFile& file);

// Indices of the objects of an animation's tree (root, then depth first), without following child animations
[[nodiscard]] std::vector<u32> collect_animation_objects(const GUIFile& file, const GUIAnimation& animation);

[[nodiscard]] json dump_file(const GUIFile& file, const DumpOptions& options, const Settings& settings);

} // namespace cli
