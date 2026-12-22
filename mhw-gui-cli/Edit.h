#pragma once

#include "Common.h"

#include "GUIParamTemplates.h"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <vector>

// Helpers of the commands that edit what an entry consists of: init params, key frames, quads (set, animate, sequence).
// They change the loaded file only and throw std::runtime_error for anything that doesn't fit. `context` is the start of the
// error messages.

namespace cli {

// Throws for MHGU files, their writer loses content
void require_mhw(const GUIFile& file, const char* what);

[[nodiscard]] u32 parse_index(const std::string& text, const std::string& context);

// ---- init params ----

// An init param of a type with a value of 0
[[nodiscard]] GUIInitParam make_typed_param(ParamType type, const std::string& name);

[[nodiscard]] std::optional<ParamType> parse_param_type(const std::string& text);

// What objects / instances of a type have as `name`, null if there is no such param
[[nodiscard]] const GUIParamTemplate* find_param_template(ObjectType type, const std::string& name);

// Where a new init param of an object / instance goes: they have the order of the template
[[nodiscard]] u32 init_param_position(std::span<const GUIInitParam> params, ObjectType type, const std::string& name);

// The differences to the init params that the entries of the game's files have, as warnings
[[nodiscard]] std::vector<std::string> check_init_param_rules(const GUIFile& file, u32 object_or_instance, bool instance);

// ---- object sequences ----

struct ObjectSequencePlace {
    u32 Object = 0;     // index of the object it belongs to
    u32 Animation = 0;  // index
    u32 Position = 0;   // of its sequence in the animation
    u32 Sequence = 0;   // index of that sequence in the sequence table
};

[[nodiscard]] ObjectSequencePlace find_object_sequence(const GUIFile& file, u32 object_sequence);

// A sequence of an animation by ID or name: its position in the animation
[[nodiscard]] u32 find_sequence(const GUIFile& file, const GUIAnimation& animation, const std::string& id_or_name);

// ---- key frames ----

struct Keys {
    std::vector<GUIKey> Frames;
    GUIParam::ParamVariant Values; // one per key
};

// The modes that make sense for a param type: numbers and vectors can be interpolated, events have triggers, the rest is constant
[[nodiscard]] KeyMode parse_key_mode(const std::string& text, ParamType type, const std::string& context);
[[nodiscard]] KeyMode default_key_mode(ParamType type);

// "0/0 0.33/0.75 1/1": up to 8 points x/y, x from 0 to 1. Sets the curve of the key, "none" removes it.
void parse_curve(GUIKey& key, const std::string& text, const std::string& context);

// One value of a param as text, in the formats of init params -> replaces values[index]
void assign_param_value(GUIParam& param, size_t index, const std::string& text, const std::string& context);

// "0=0, 10=100:EASEOUT, 30=200", the "keys" array of dump, or @file with one of them. Frames have to be ascending.
[[nodiscard]] Keys parse_keys(const std::string& text, ParamType type, const std::string& name, const std::string& context);

// Whether params of this type are animated in the game's files
[[nodiscard]] bool is_animatable(ParamType type);

// ---- quads of cGUIObjTextureSet ----

[[nodiscard]] std::array<float, 4> parse_four(const std::string& text, const std::string& context, const char* what);
[[nodiscard]] GUIRect parse_rect(const std::string& text, const std::string& context); // left,top,right,bottom

// Pixels x, y, width, height -> centers of the outermost texels. A negative size mirrors the picture.
[[nodiscard]] GUIRect parse_pixels(const std::string& text, const std::string& context);

// "0,0,64,64@128,0,64,64": the position rect and the pixels
[[nodiscard]] GUIQuad parse_new_quad(const std::string& text, const std::string& context);

// ---- lengths ----

// Greatest frame of the keys of an object sequence / a flow process, none if it has no keys
[[nodiscard]] std::optional<u32> last_frame(const GUIFile& file, u32 first_param, u32 param_count);

// After changing keys: FrameCount of an object sequence is its last frame, unless it was greater before. `old_last` is
// last_frame() before the change. A sequence gets at least the length of its object sequences that don't loop.
// Appends to `changes`, marked as "auto".
void update_object_sequence_length(GUIFile& file, u32 object_sequence, std::optional<u32> old_last, json& changes);

// GUIFile::update_flow_frame_counts(), with the changes
void update_flow_lengths(GUIFile& file, json& changes);

// {target, param, type, old, new, auto: true}
[[nodiscard]] json auto_change(const std::string& target, const char* param, const char* type, json old_value, json new_value);

} // namespace cli
