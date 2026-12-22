#pragma once

#include "Common.h"

#include <string>
#include <vector>

// Which values of a .gui file are IDs of other entries, in one place for all commands that validate, rewrite or look for them.
//
// Measured over the 303 MHW files of the game (x of y = values that are not "none" (-1) and exist where they are looked up):
//  Init params, init params of object sequences and key frame values of animated params, by type:
//    TEXTURE          Texture of the file, by ID                                     12289 of 12289
//    GENERALRESOURCE  GeneralResource of the file (Resource of cGUIObjEffect)          298 of 298
//    GUIRESOURCE      GUIResource of the file (ResourceId of instances)               1849 of 1849
//    FONT_FILTER      Font filter of the file, 754 of 754, or, if the top byte is 1, filter `value & 0xFFFFFF` of the file
//                     ui/font/common_filter_world that all files share, 3863 of 3863
//    ANIMATION        AnimationId of instances: animation of the file, 3785 of 3785 with ResourceId -1, else of the file that
//                     the GUIResource ResourceId names, 1848 of 1849
//    SEQUENCE         SequenceId of instances, ChildSequenceId of cGUIObjChildAnimationRoot: sequence (ID) of the animation
//                     they play, 5627 of 5632 (+ 1153 of 1157 in flows) and 8096 of 8100
//  Extend data of cGUIObjChildAnimationRoot: GUIResourceId and AnimationId, like ResourceId and AnimationId. 1735 of 1735 are in
//    the file, 1511 of 1511 in another one. GUIResourceId is never a GeneralResource (the IDs of the two tables overlap).
//  INT params of instances that are IDs by name:
//    CursorInstID, GridInstID[n], MsgInstID, NextArrowInstID, PrevArrowInstID, SyncCursorID, SyncListID: instance   1133 of 1133
//    ChildAnimCursorEffectID, ChildItemGridId, CursorID, GaugeID: object of the animation the instance plays         116 of 118
//    MsgNumObjID, MsgMaxNumObjID: object of the animation that the instance MsgInstID plays                          290 of 290
//    ChildNewMarkId isn't one of them: 5 of 5 values aren't an object of that animation, what they are is unknown
//  Flow processes: ParentID of their params is an instance (12244 of 12264), EndConditionParam as well if EndCondition is ANIMATION_END (3 of 3)
//  Not references: FONT and FontStyleId (numbers the game knows, the files have no font table), EVENT (ChildAnimFrame is a frame).
//  RESOURCE, MESSAGE and VARIABLE params don't exist in any file.

namespace cli {

enum class ReferenceKind {
    Texture,
    GuiResource,
    GeneralResource,
    FontFilter,
    Animation,
    Sequence,
    Object,
    Instance,
};

[[nodiscard]] const char* to_string(ReferenceKind kind);

struct Reference {
    ReferenceKind Kind;
    std::string Where;  // e.g. "Texture", "Texture in sequence 2, key 0", "extend data AnimationId"
    u32* Slot;          // the ID. Valid as long as the tables / the data it was enumerated from don't change

    // Where to look the ID up, as it was when the reference was enumerated
    s32 ResourceId = -1;    // Animation, Sequence, Object: the GUIResource of the file the animation is in, -1 = this file
    s32 AnimationId = -1;   // Sequence, Object: the animation
    s32 InstanceId = -1;    // Object: if not -1, the animation is the one that this instance plays instead

    [[nodiscard]] u32 id() const { return *Slot; }
    [[nodiscard]] bool is_none() const { return *Slot == 0xFFFFFFFF; }
    void set(u32 id) const { *Slot = id; }
};

// References of one entry, without those of its children. The object includes its object sequences.
[[nodiscard]] std::vector<Reference> object_references(GUIFile& file, u32 object_index);
[[nodiscard]] std::vector<Reference> instance_references(GUIFile& file, u32 instance_index);
// What the flow animates: per param the instance (ParentID) and the values that are IDs, and the instance of the end condition
[[nodiscard]] std::vector<Reference> flow_process_references(GUIFile& file, u32 flow_process_index);

// The same for the self contained copies. The instance includes its FlowParams (but not their ParentID, inserting sets that).
[[nodiscard]] std::vector<Reference> object_references(GUIObjectData& object);
[[nodiscard]] std::vector<Reference> instance_references(GUIInstanceData& instance);

enum class ReferenceState {
    None,       // -1
    Found,
    Missing,    // no entry with that ID
    External,   // in another file (the GUIResource has its path), wasn't checked
    Global,     // font filter that all files share
};

struct ResolvedReference {
    ReferenceState State = ReferenceState::None;
    u32 Index = 0;  // Found: position in the table of its kind
};

[[nodiscard]] ResolvedReference resolve(const GUIFile& file, const Reference& reference);

// Position of the entry with that ID in its table, -1 if there is none
template<class T>
[[nodiscard]] s32 find_id(const std::vector<T>& table, u32 id) {
    const auto it = std::ranges::find_if(table, [id](const T& entry) { return entry.ID == id; });
    return it == table.end() ? -1 : static_cast<s32>(it - table.begin());
}

[[nodiscard]] s32 find_id(const std::vector<std::shared_ptr<GUIFontFilter>>& table, u32 id);

} // namespace cli
