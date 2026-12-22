#pragma once

#include "Common.h"

#include <optional>
#include <set>
#include <string>
#include <vector>

// What the commands that add, clone and delete parts of a file share

namespace cli {

// Throws for MHGU files: saving one loses content of most of them, and the rules for new parts are only known for MHW
void require_mhw(const GUIFile& file);

// "12" -> 12, `none` allows -1. `what` names the table for the error message.
[[nodiscard]] s32 parse_index(const std::string& text, size_t size, const char* what, bool none = false);
[[nodiscard]] u32 parse_id(const std::string& text);

// "object:12"
struct Target {
    std::string Text;
    std::string Kind;
    std::string Index;
};

// `kinds` are the valid ones
[[nodiscard]] Target parse_target(const std::string& text, const std::vector<std::string>& kinds);

// Type of a new object (prefix "cGUIObj") or instance ("cGUIInst"). Only the types that the files of the game contain are valid.
[[nodiscard]] ObjectType parse_type(const std::string& name, const std::string& prefix);

// "PosX=100"
struct ParamAssignment {
    std::string Text;
    std::string Name;
    std::string Value;
};

[[nodiscard]] std::vector<ParamAssignment> parse_param_assignments(const std::vector<std::string>& texts);
[[nodiscard]] bool is_assigned(const std::vector<ParamAssignment>& assignments, std::string_view name);

// Assigns init params. Params that only exist in combination with others (ColorScale with ColorControl=SCALING, ScissorSize with
// Mask=ALPHA, VertexColorLeft / Right instead of VertexColor, ...) are added and removed as needed, see GUIParamTemplates.h.
void assign_params(ObjectType type, bool is_3d, std::vector<GUIInitParam>& params, const std::vector<ParamAssignment>& assignments);

[[nodiscard]] GUIInitParam* find_param(std::vector<GUIInitParam>& params, std::string_view name);

// The name, with a number behind it if it is taken ("window" -> "window_2"). Adds it to the names.
[[nodiscard]] std::string make_unique_name(std::set<std::string>& used, const std::string& name);

[[nodiscard]] std::set<std::string> object_names(const GUIFile& file, const GUIAnimation& animation);

template<class T>
[[nodiscard]] std::set<std::string> names_of(const std::vector<T>& table) {
    std::set<std::string> names;
    for (const auto& entry : table) {
        names.insert(entry.Name);
    }

    return names;
}

// Throws if the name is empty or taken: animations, instances and textures have unique names in all files of the game
template<class T>
void check_new_name(const std::vector<T>& table, const std::string& name, const char* what) {
    if (name.empty()) {
        throw std::runtime_error("A new " + std::string(what) + " needs a name (--name)");
    }

    if (names_of(table).contains(name)) {
        throw std::runtime_error("There already is a " + std::string(what) + " '" + name + "', names have to be unique");
    }
}

// ID for a new entry of a table: `wanted` (error if it is taken) or the one after the highest
template<class T>
[[nodiscard]] u32 pick_new_id(const std::vector<T>& table, std::optional<u32> wanted, const char* what) {
    u32 highest = 0;
    for (const auto& entry : table) {
        highest = std::max(highest, entry.ID);
        if (wanted && entry.ID == *wanted) {
            throw std::runtime_error("The ID " + std::to_string(*wanted) + " is already used by another " + what);
        }
    }

    return wanted.value_or(highest + 1);
}

// Whether an animation shows another one through its cGUIObjChildAnimationRoot objects (or is the same)
[[nodiscard]] bool animation_contains(const GUIFile& file, u32 animation_id, u32 contained_id);

// References to something in the file that doesn't exist (see ReferenceScan.h)
struct DanglingReference {
    std::string Target;     // what is missing, by IDs only: "texture 12"
    std::string Place;      // "object:3.Texture"
    std::string Message;
};

[[nodiscard]] std::vector<DanglingReference> find_dangling_references(const GUIFile& file);

// Messages of the references whose target is missing since `before`, and of all of the new `entry` ("object:12")
[[nodiscard]] std::vector<std::string> new_dangling_references(const std::vector<DanglingReference>& before, const GUIFile& after,
    const std::string& entry = "");

// {"index", "id", "name"}
template<class T>
[[nodiscard]] json entry_to_json(const std::vector<T>& table, size_t index) {
    return { { "index", index }, { "id", table.at(index).ID }, { "name", table.at(index).Name } };
}

// Adds "warnings" if there are any
void add_warnings(json& result, const std::vector<std::string>& warnings);

// Adds a PROCESS flow, `end` is empty for the usual condition: "main" never ends, others end with their animation. `end_param` is what
// the condition is about: a number of frames, the ID of an instance. Returns its index.
u32 add_flow(GUIFile& file, const std::string& name, std::optional<u32> id = {}, const std::string& end = "", std::optional<u32> end_param = {});

// Adds an animation that consists of the root object and the sequence DEFAULT
u32 add_animation(GUIFile& file, const std::string& name, std::optional<u32> id);

} // namespace cli
