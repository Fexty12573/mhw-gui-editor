#pragma once

#include "GUIInitParam.h"
#include "GUITypes.h"

#include <initializer_list>
#include <optional>
#include <span>
#include <vector>

// The init params the types of objects / instances have, with default values. The tables (GUIParamTemplatesData.cpp) are generated
// from the files of the game by data/generate_param_templates.py, which also explains the rules. MHW only.

// Some params only exist in combination with others: a param with a group exists if the entry has one of its variants of the group.
enum class GUIParamGroup : u8 {
    None,
    ColorControl,   // variant = value of ColorControl: 0 has ColorScale + AmbientColor, 1 has Saturation
    Mask,           // variant = value of Mask: 3 (ALPHA) and 6 (ALPHA_ADD) have ScissorSize
    VertexColor,    // 0: VertexColor, 1: Left + Right, 2: Up + Down, 3: LB + LT + RB + RT, 4: VertexRGB + VertexAlpha
    TextColor,      // 0: FontStyleId + Alpha, 1: Color, 2: RGB + Alpha
};

struct GUIParamTemplate {
    const char* Name;
    ParamType Type;
    u32 Value = 0;                                  // all types but the next two
    vector4 Vector = { 0.0f, 0.0f, 0.0f, 0.0f };    // VECTOR (the values of the file, colors are 0-255), FLOAT (x)
    bool In2D = true;                               // 3D files (GUIFile::is_3d()) have other params than the rest
    bool In3D = true;
    GUIParamGroup Group = GUIParamGroup::None;
    u32 Variants = 0;                               // bit n: variant n of the group has the param

    [[nodiscard]] constexpr GUIParamTemplate only_2d() const { auto t = *this; t.In3D = false; return t; }
    [[nodiscard]] constexpr GUIParamTemplate only_3d() const { auto t = *this; t.In2D = false; return t; }
    [[nodiscard]] constexpr GUIParamTemplate when(GUIParamGroup group, std::initializer_list<u32> variants) const {
        auto t = *this;
        t.Group = group;
        for (const auto v : variants) t.Variants |= 1u << v;
        return t;
    }

    [[nodiscard]] constexpr bool is_in(bool is_3d) const { return is_3d ? In3D : In2D; }
    [[nodiscard]] constexpr bool is_in_variant(u32 variant) const {
        return Group == GUIParamGroup::None || (variant < 32 && (Variants >> variant & 1) != 0);
    }
};

// Shorthands for the generated tables
namespace gui_param_templates {
constexpr GUIParamTemplate value(ParamType type, const char* name, s32 v) { return { .Name = name, .Type = type, .Value = static_cast<u32>(v) }; }
constexpr GUIParamTemplate number(const char* name, f32 v) { return { .Name = name, .Type = ParamType::FLOAT, .Vector = { v, 0.0f, 0.0f, 0.0f } }; }
constexpr GUIParamTemplate vector(const char* name, f32 x, f32 y, f32 z, f32 w) { return { .Name = name, .Type = ParamType::VECTOR, .Vector = { x, y, z, w } }; }
}

// All params a type can have, in the order the files have them. Nothing if the game's files have no object / instance of that type.
[[nodiscard]] std::optional<std::span<const GUIParamTemplate>> get_param_templates(ObjectType type);

// The types get_param_templates() knows
[[nodiscard]] std::span<const ObjectType> get_template_types();

[[nodiscard]] GUIInitParam make_init_param(const GUIParamTemplate& t);

// The init params of a new object / instance: the defaults, variant 0 of the vertex / text colors
[[nodiscard]] std::vector<GUIInitParam> make_init_params(ObjectType type, bool is_3d);

// The variant that the params of an entry have, nothing if they have none of the group
[[nodiscard]] std::optional<u32> get_param_variant(ObjectType type, bool is_3d, const std::vector<GUIInitParam>& params, GUIParamGroup group);

// Adds and removes params so that they fit the variant. The value of ColorControl / Mask itself is the business of the caller.
// New vertex colors take over the value of VertexColor if there was one.
void set_param_variant(ObjectType type, bool is_3d, std::vector<GUIInitParam>& params, GUIParamGroup group, u32 variant);
