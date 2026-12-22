#pragma once

#include "GUIFile.h"

#include <algorithm>
#include <functional>
#include <span>
#include <string>
#include <string_view>

// Everything in a .gui file that refers to something else by ID. Only says what refers to what, whether the target exists is the
// business of the caller. "None" (-1) isn't a reference and never reported.
//
// Measured over the 303 .gui files of MHW, the params that hold references (all of them -1 for none):
//  TEXTURE         -> texture             GUIRESOURCE  -> GUI resource           GENERALRESOURCE -> general resource
//  FONT_FILTER     -> font filter of the file, or filter n of ui/font/common_filter_world.gui if the ID is 0x01000000 + n
//  ANIMATION       -> animation of the file, or of the .gui file ResourceId (the param next to it) stands for
//  SEQUENCE        -> sequence of the animation the instance / child animation root plays
//  INT             -> the instances / objects listed in ReferenceScan.cpp, by name of the param
//  extend data of cGUIObjChildAnimationRoot -> GUI resource, animation
//  EndConditionParam of flow processes that wait for an animation -> instance
// Not references: Font (0-5, fonts of the game), FontStyleId, EffectCursor, ColSortID / RowSortID, and the ParentID of params
// (part of the structure, not of the content).

namespace cli {

// An animation, ResourceId -1 = of the same file
struct AnimationReference {
    s32 ResourceId = -1;
    s32 AnimationId = -1;
};

struct GUIReference {
    enum class Kind {
        Texture,
        FontFilter,
        Resource,
        GeneralResource,
        Animation,  // Owner is the animation, Id its AnimationId
        Sequence,   // of the animation Owner
        Instance,
        Object,     // of the animation Owner
    };

    Kind Target;
    s64 Id;
    std::string Place;      // "object:12.Texture", "param:7"
    std::string Param;      // name of the param / member
    AnimationReference Owner;

    // Files of the game have dangling references of this kind (a few), so the game can live with them
    bool Tolerated = false;
};

inline constexpr s64 COMMON_FONT_FILTER = 0x01000000;

void for_each_reference(const GUIFile& file, const std::function<void(const GUIReference&)>& callback);

// The animation an instance plays, AnimationId -1 if it plays none
[[nodiscard]] AnimationReference get_played_animation(const GUIFile& file, const GUIInstance& instance);

// Init params / params of an entry. Unlike GUIFile::get_init_params() these stop at the end of the table if the file is broken.
template<class T>
[[nodiscard]] std::span<const GUIInitParam> init_params_of(const GUIFile& file, const T& owner) {
    const std::span all(file.init_params());
    const auto first = std::min<size_t>(owner.InitParamIndex, all.size());
    return all.subspan(first, std::min<size_t>(owner.InitParamNum, all.size() - first));
}

template<class T>
[[nodiscard]] std::span<const GUIParam> params_of(const GUIFile& file, const T& owner) {
    const std::span all(file.params());
    const auto first = std::min<size_t>(owner.ParamIndex, all.size());
    return all.subspan(first, std::min<size_t>(owner.ParamNum, all.size() - first));
}

template<class T>
[[nodiscard]] const GUIInitParam* find_init_param_of(const GUIFile& file, const T& owner, std::string_view name) {
    for (const auto& param : init_params_of(file, owner)) {
        if (param.Name == name) {
            return &param;
        }
    }

    return nullptr;
}

} // namespace cli
