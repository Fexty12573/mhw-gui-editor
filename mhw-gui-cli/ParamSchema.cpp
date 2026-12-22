#include "pch.h"
#include "ParamSchema.h"

#include <map>

namespace cli {

namespace {

// The types get_param_templates() knows
constexpr ObjectType KNOWN_TYPES[] = {
    ObjectType::cGUIInstAnimation, ObjectType::cGUIInstAutoAnimation, ObjectType::cGUIInstButtonGrid,
    ObjectType::cGUIInstButtonGridLink, ObjectType::cGUIInstButtonList, ObjectType::cGUIInstButtonTree,
    ObjectType::cGUIInstChangeNumInput, ObjectType::cGUIInstColorPallet, ObjectType::cGUIInstCursor,
    ObjectType::cGUIInstFreeCursor, ObjectType::cGUIInstGauge, ObjectType::cGUIInstInput, ObjectType::cGUIInstItemGrid,
    ObjectType::cGUIInstNull, ObjectType::cGUIInstScissorMask, ObjectType::cGUIInstScrollBar, ObjectType::cGUIInstSlider,
    ObjectType::cGUIObjChildAnimationRoot, ObjectType::cGUIObjColorAdjust, ObjectType::cGUIObjEffect, ObjectType::cGUIObjHitRect,
    ObjectType::cGUIObjMaterial, ObjectType::cGUIObjMessage, ObjectType::cGUIObjNull, ObjectType::cGUIObjPolygon,
    ObjectType::cGUIObjRoot, ObjectType::cGUIObjScissorMask, ObjectType::cGUIObjSizeAdjustMessage, ObjectType::cGUIObjText,
    ObjectType::cGUIObjTexture, ObjectType::cGUIObjTextureSet,
};

// "ColNum[3]" -> "ColNum"
std::string_view strip_array_index(std::string_view name) {
    const auto n = name.size();
    return n > 3 && name[n - 3] == '[' && name[n - 2] >= '0' && name[n - 2] <= '7' && name[n - 1] == ']' ? name.substr(0, n - 3) : name;
}

// "Event00" ... "Event31", keys of the root object or a flow that tell the game's code about a point in time
bool is_event_name(std::string_view name) {
    return name.size() == 7 && name.starts_with("Event") && name[5] >= '0' && name[5] <= '3' && name[6] >= '0' && name[6] <= '9';
}

bool is_instance_type(ObjectType type) {
    return std::string_view(enum_to_string(type)).starts_with("cGUIInst");
}

} // namespace

bool is_known_object_type(ObjectType type) {
    return get_param_templates(type).has_value() && !is_instance_type(type);
}

bool is_known_instance_type(ObjectType type) {
    return get_param_templates(type).has_value() && is_instance_type(type);
}

std::optional<ParamType> get_param_type(std::string_view name, bool instance) {
    static const auto types = [] {
        std::map<std::pair<std::string_view, bool>, ParamType> result;
        for (const auto type : KNOWN_TYPES) {
            for (const auto& t : *get_param_templates(type)) {
                result.emplace(std::pair(t.Name, is_instance_type(type)), t.Type);
            }
        }

        return result;
    }();

    if (is_event_name(name)) {
        return ParamType::ANIMEVENT;
    }

    if (name == "ChildAnimFrame") {
        return ParamType::EVENT; // only exists animated
    }

    // A param of objects on an instance (or the other way around) has the wrong place, not the wrong name
    for (const bool kind : { instance, !instance }) {
        if (const auto it = types.find({ name, kind }); it != types.end()) {
            return it->second;
        }
    }

    return std::nullopt;
}

std::optional<EnumRange> get_enum_range(std::string_view name) {
    static const std::map<std::string_view, EnumRange> ranges = {
        { "Alignment", { 0, 9, true } },
        { "AutoWrap", { 0, 2, true } },
        { "Billboard", { 0, 2, true } },
        { "BlendState", { 0, 21, true } }, // 21 isn't in the enum of GUITypes.h, but two objects of the game have it
        { "ColorControl", { 0, 2, true } },
        { "DepthState", { 0, 4, true } },
        { "FontStyleId", { -1, 82, true } },
        { "IconColorType", { 0, 2, true } },
        { "LetterHAlign", { 0, 2, true } },
        { "LetterVAlign", { 0, 3, true } },
        { "Mask", { 0, 6, true } },
        { "ReferenceScaleX", { 0, 3, true } },
        { "ReferenceScaleY", { 0, 3, true } },
        { "ReferenceScaleZ", { 0, 3, true } },
        { "ResolutionAdjust", { 0, 10, true } },
        { "SamplerState", { 0, 3, true } },
        { "Tiling", { 0, 2, true } },
        { "ColorAdjustType", { 0, 2, false } },
        { "CtrlState", { 0, 2, false } },
        { "DrawPass", { 0, 4, false } }, // USER_OFFSET 0x10 exists, but nothing uses it
        { "EffectCursor", { 0, 2, false } },
        { "Font", { -1, 5, false } },
        { "MoveType", { 0, 1, false } },
        { "ScrollType", { 0, 1, false } },
        { "ShaderType", { 2, 4, false } },
        { "TextDirection", { 0, 0, false } },
        { "Type", { 0, 1, false } },
    };

    const auto it = ranges.find(strip_array_index(name));
    return it == ranges.end() ? std::nullopt : std::optional(it->second);
}

} // namespace cli
