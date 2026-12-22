#include "pch.h"
#include "Structure.h"
#include "ReferenceScan.h"
#include "Values.h"

#include "GUIParamTemplates.h"

#include <algorithm>
#include <map>
#include <stdexcept>

namespace cli {

namespace {

constexpr u32 NONE = UINT32_MAX;

// The param whose value decides about the params of a group, null for the vertex / text colors
const char* group_owner(GUIParamGroup group) {
    switch (group) {
    case GUIParamGroup::ColorControl: return "ColorControl";
    case GUIParamGroup::Mask: return "Mask";
    default: return nullptr;
    }
}

const char* describe_group(GUIParamGroup group) {
    switch (group) {
    case GUIParamGroup::ColorControl: return "ColorScale and AmbientColor exist with ColorControl=SCALING, Saturation with ColorControl=ATTRIBUTE";
    case GUIParamGroup::Mask: return "ScissorSize exists with Mask=ALPHA and Mask=ALPHA_ADD";
    case GUIParamGroup::VertexColor: return "the alternatives are VertexColor / VertexColorLeft + VertexColorRight / VertexColorUp + "
        "VertexColorDown / VertexColorLB + VertexColorLT + VertexColorRB + VertexColorRT / VertexRGB + VertexAlpha";
    case GUIParamGroup::TextColor: return "the alternatives are FontStyleId + Alpha / Color / RGB + Alpha";
    default: return "";
    }
}

std::string join(const std::vector<std::string>& names) {
    std::string result;
    for (const auto& name : names) {
        result += (result.empty() ? "" : ", ") + name;
    }

    return result;
}

template<class T>
std::set<u32> ids_of(const std::vector<T>& table) {
    std::set<u32> ids;
    for (const auto& entry : table) {
        ids.insert(entry.ID);
    }

    return ids;
}

} // namespace

void require_mhw(const GUIFile& file) {
    if (file.is_mhgu()) {
        throw std::runtime_error("This is a MHGU file. Its structure can't be edited, only the one of MHW files: saving loses content "
            "of most MHGU files (see roundtrip) and what new parts need is only known for MHW");
    }
}

s32 parse_index(const std::string& text, size_t size, const char* what, bool none) {
    try {
        size_t used = 0;
        const auto value = std::stoll(text, &used);
        if (used == text.size() && ((value >= 0 && static_cast<size_t>(value) < size) || (none && value == -1))) {
            return static_cast<s32>(value);
        }
    } catch (const std::logic_error&) {
        // not a number
    }

    throw std::runtime_error("There is no " + std::string(what) + " '" + text + "', " + (size == 0
        ? "the file has none"
        : "the indices go from 0 to " + std::to_string(size - 1)));
}

u32 parse_id(const std::string& text) {
    try {
        size_t used = 0;
        const auto value = std::stoll(text, &used, 0);
        if (used == text.size() && value > 0 && value < NONE) {
            return static_cast<u32>(value);
        }
    } catch (const std::logic_error&) {
        // not a number
    }

    throw std::runtime_error("'" + text + "' is not an ID, it has to be a number above 0");
}

Target parse_target(const std::string& text, const std::vector<std::string>& kinds) {
    const auto colon = text.find(':');
    Target target{ text, text.substr(0, colon), colon == std::string::npos ? "" : text.substr(colon + 1) };
    if (target.Index.empty() || std::ranges::find(kinds, target.Kind) == kinds.end()) {
        throw std::runtime_error("Invalid target '" + text + "', expected <kind>:<index> with one of the kinds " + join(kinds));
    }

    return target;
}

ObjectType parse_type(const std::string& name, const std::string& prefix) {
    if (name == "cGUIObjRoot") {
        throw std::runtime_error("An animation has exactly one cGUIObjRoot, which is created with it (add <file> animation)");
    }

    std::vector<std::string> names;
    for (const auto type : get_template_types()) {
        const std::string candidate = enum_to_string(type);
        if (!candidate.starts_with(prefix) || type == ObjectType::cGUIObjRoot) {
            continue;
        }

        if (candidate == name) {
            return type;
        }

        names.push_back(candidate);
    }

    throw std::runtime_error((name.empty() ? "--type is needed" : "Unknown type '" + name + "'") + ", the types are: " + join(names));
}

std::vector<ParamAssignment> parse_param_assignments(const std::vector<std::string>& texts) {
    std::vector<ParamAssignment> result;
    for (const auto& text : texts) {
        const auto equals = text.find('=');
        if (equals == std::string::npos || equals == 0) {
            throw std::runtime_error("Invalid assignment '" + text + "', expected <param>=<value>, e.g. PosX=100");
        }

        ParamAssignment assignment{ text, text.substr(0, equals), text.substr(equals + 1) };
        if (is_assigned(result, assignment.Name)) {
            throw std::runtime_error(text + ": " + assignment.Name + " is assigned twice");
        }

        result.push_back(std::move(assignment));
    }

    return result;
}

bool is_assigned(const std::vector<ParamAssignment>& assignments, std::string_view name) {
    return std::ranges::any_of(assignments, [&](const ParamAssignment& a) { return a.Name == name; });
}

GUIInitParam* find_param(std::vector<GUIInitParam>& params, std::string_view name) {
    const auto it = std::ranges::find_if(params, [&](const GUIInitParam& p) { return p.Name == name; });
    return it == params.end() ? nullptr : &*it;
}

void assign_params(ObjectType type, bool is_3d, std::vector<GUIInitParam>& params, const std::vector<ParamAssignment>& assignments) {
    const auto templates = get_param_templates(type).value_or(std::span<const GUIParamTemplate>{});

    for (const auto group : { GUIParamGroup::ColorControl, GUIParamGroup::Mask, GUIParamGroup::VertexColor, GUIParamGroup::TextColor }) {
        const auto old_variant = get_param_variant(type, is_3d, params, group);
        if (!old_variant) {
            continue; // the type doesn't have the group
        }

        std::vector<const GUIParamTemplate*> assigned; // params that not every variant has
        for (const auto& t : templates) {
            if (t.Group == group && t.is_in(is_3d) && is_assigned(assignments, t.Name)) {
                assigned.push_back(&t);
            }
        }

        const auto fits = [&](u32 variant) {
            return std::ranges::all_of(assigned, [&](const GUIParamTemplate* t) { return t->is_in_variant(variant); });
        };

        auto variant = *old_variant;
        const auto owner_name = group_owner(group);
        const auto owner = owner_name ? find_param(params, owner_name) : nullptr;
        const bool owner_assigned = owner && is_assigned(assignments, owner_name);
        if (owner_assigned) {
            const auto& a = *std::ranges::find_if(assignments, [&](const ParamAssignment& x) { return x.Name == owner_name; });
            assign_init_param(*owner, a.Value, a.Text);
            variant = owner->Value32;
        }

        if (!fits(variant)) {
            // The assigned params imply another variant
            variant = 0;
            while (variant < 32 && !fits(variant)) {
                ++variant;
            }

            if (owner_assigned || variant == 32) {
                std::vector<std::string> names;
                for (const auto t : assigned) {
                    names.emplace_back(t->Name);
                }

                throw std::runtime_error("Can't assign " + join(names) + (owner_assigned ? " with this value of " + std::string(owner_name)
                    : " together") + ": " + describe_group(group));
            }

            if (owner) {
                owner->Value32 = variant;
            }
        }

        if (variant != *old_variant) {
            set_param_variant(type, is_3d, params, group, variant);
        }
    }

    for (const auto& a : assignments) {
        if (const auto param = find_param(params, a.Name)) {
            assign_init_param(*param, a.Value, a.Text);
            continue;
        }

        std::vector<std::string> names;
        for (const auto& p : params) {
            names.push_back(p.Name);
        }

        throw std::runtime_error(a.Text + ": a " + enum_to_string(type) + " in a " + (is_3d ? "3D" : "2D") + " file has no init param '" +
            a.Name + "'. It has: " + join(names));
    }
}

std::string make_unique_name(std::set<std::string>& used, const std::string& name) {
    auto result = name;
    for (u32 n = 2; used.contains(result); ++n) {
        result = name + "_" + std::to_string(n);
    }

    used.insert(result);
    return result;
}

std::set<std::string> object_names(const GUIFile& file, const GUIAnimation& animation) {
    std::set<std::string> names;
    for (u32 i = 0; i < animation.ObjectNum; ++i) {
        names.insert(file.objects().at(static_cast<size_t>(animation.RootObjectIndex) + i).Name);
    }

    return names;
}

bool animation_contains(const GUIFile& file, u32 animation_id, u32 contained_id) {
    std::set<u32> seen;
    std::vector<u32> open = { animation_id };
    while (!open.empty()) {
        const auto id = open.back();
        open.pop_back();
        if (id == contained_id) {
            return true;
        }

        const auto anim = std::ranges::find_if(file.animations(), [id](const GUIAnimation& a) { return a.ID == id; });
        if (!seen.insert(id).second || anim == file.animations().end()) {
            continue;
        }

        for (u32 i = 0; i < anim->ObjectNum; ++i) {
            const auto& object = file.objects().at(static_cast<size_t>(anim->RootObjectIndex) + i);
            const auto& data = object.ExtendData.ChildAnimationRoot;
            if (object.Type == ObjectType::cGUIObjChildAnimationRoot && object.ExtendDataOffset != -1 && data.GUIResourceId == -1) {
                open.push_back(static_cast<u32>(data.AnimationId));
            }
        }
    }

    return false;
}

std::vector<DanglingReference> find_dangling_references(const GUIFile& file) {
    const auto textures = ids_of(file.textures());
    const auto resources = ids_of(file.resources());
    const auto general_resources = ids_of(file.general_resources());
    const auto instances = ids_of(file.instances());

    std::set<u32> font_filters;
    for (const auto& filter : file.font_filters()) {
        if (filter) {
            font_filters.insert(filter->ID);
        }
    }

    std::map<s32, const GUIAnimation*> animations;
    for (const auto& anim : file.animations()) {
        animations.emplace(static_cast<s32>(anim.ID), &anim);
    }

    std::vector<DanglingReference> result;
    for_each_reference(file, [&](const GUIReference& reference) {
        using Kind = GUIReference::Kind;

        const auto id = static_cast<u32>(reference.Id);
        const auto it = reference.Owner.ResourceId == -1 ? animations.find(reference.Owner.AnimationId) : animations.end();
        const auto owner = it == animations.end() ? nullptr : it->second;

        // Null if the target exists or is in another file
        const char* missing = nullptr;
        std::string of;
        switch (reference.Target) {
        case Kind::Texture: missing = textures.contains(id) ? nullptr : "texture"; break;
        case Kind::FontFilter: missing = reference.Id >= COMMON_FONT_FILTER || font_filters.contains(id) ? nullptr : "font filter"; break;
        case Kind::Resource: missing = resources.contains(id) ? nullptr : "resource"; break;
        case Kind::GeneralResource: missing = general_resources.contains(id) ? nullptr : "general resource"; break;
        case Kind::Instance: missing = instances.contains(id) ? nullptr : "instance"; break;
        case Kind::Animation: missing = reference.Owner.ResourceId != -1 || animations.contains(static_cast<s32>(id)) ? nullptr : "animation"; break;
        case Kind::Sequence:
            if (owner) {
                const auto first = file.sequences().begin() + owner->SequenceIndex;
                missing = std::any_of(first, first + owner->SequenceNum, [&](const GUISequence& s) { return s.ID == id; }) ? nullptr : "sequence";
                of = " in animation '" + owner->Name + "'";
            }

            break;
        case Kind::Object:
            if (owner) {
                const auto first = file.objects().begin() + owner->RootObjectIndex;
                missing = std::any_of(first, first + owner->ObjectNum, [&](const GUIObject& o) { return o.ID == id; }) ? nullptr : "object";
                of = " in animation '" + owner->Name + "'";
            }

            break;
        }

        if (!missing) {
            return;
        }

        std::string name;
        const auto index_of = [&](std::string_view kind) {
            return reference.Place.starts_with(kind) ? std::strtoul(reference.Place.c_str() + kind.size(), nullptr, 10) : ULONG_MAX;
        };

        if (const auto object = index_of("object:"); object < file.objects().size()) {
            name = " (" + file.objects()[object].Name + ")";
        } else if (const auto instance = index_of("instance:"); instance < file.instances().size()) {
            name = " (" + file.instances()[instance].Name + ")";
        }

        const auto target = missing + (" " + std::to_string(reference.Id)) + of;
        result.push_back({ target, reference.Place, reference.Place + name + ": " + reference.Param + " is " + std::to_string(reference.Id) +
            ", there is no " + missing + " with that ID" + of });
    });

    return result;
}

std::vector<std::string> new_dangling_references(const std::vector<DanglingReference>& before, const GUIFile& after, const std::string& entry) {
    std::set<std::string> known;
    for (const auto& reference : before) {
        known.insert(reference.Target);
    }

    std::vector<std::string> result;
    for (const auto& reference : find_dangling_references(after)) {
        const bool in_entry = !entry.empty() && (reference.Place == entry || reference.Place.starts_with(entry + "."));
        if (in_entry || !known.contains(reference.Target)) {
            result.push_back(reference.Message);
        }
    }

    return result;
}

void add_warnings(json& result, const std::vector<std::string>& warnings) {
    if (!warnings.empty()) {
        result["warnings"] = warnings;
    }
}

u32 add_flow(GUIFile& file, const std::string& name, std::optional<u32> id, const std::string& end, std::optional<u32> end_param) {
    check_new_name(file.flows(), name, "flow");

    // What nearly all flows of the game with these names have
    auto condition = name == "main" ? EndConditionType::INFINITE_ : EndConditionType::FLOW_ANIMATION_END;
    if (!end.empty()) {
        const auto it = std::ranges::find_if(EndConditionTypeNames, [&](const char* n) { return end == n || end + "_" == n; });
        if (it == EndConditionTypeNames.end()) {
            throw std::runtime_error("Unknown end condition '" + end + "', the conditions are: " +
                join({ EndConditionTypeNames.begin(), EndConditionTypeNames.end() }));
        }

        condition = static_cast<EndConditionType>(it - EndConditionTypeNames.begin());
    }

    if (!end_param && (condition == EndConditionType::FRAME_COUNT || condition == EndConditionType::ANIMATION_END)) {
        throw std::runtime_error(end + " needs --end-param, " + (condition == EndConditionType::FRAME_COUNT
            ? "the number of frames" : "the ID of the instance whose animation it waits for"));
    }

    GUIFlowProcess process{};
    process.EndCondition = condition;
    process.EndConditionParam = end_param.value_or(condition == EndConditionType::FLOW_ANIMATION_END ? NONE : 0);
    process.FlowIndex = NONE;

    GUIFlow flow{};
    flow.ID = id ? pick_new_id(file.flows(), id, "flow") : 0; // 0: the next one of the header
    flow.Name = name;
    return file.insert_process_flow(std::move(flow), process);
}

u32 add_animation(GUIFile& file, const std::string& name, std::optional<u32> id) {
    check_new_name(file.animations(), name, "animation");

    GUIAnimationData data{};
    data.Animation.ID = pick_new_id(file.animations(), id, "animation");
    data.Animation.Name = name;
    data.Sequences.push_back({ .ID = 1, .FrameCount = 0, .Name = "DEFAULT" });

    // The root always has the ID 1 and the name of the animation
    data.Root.Object.ID = 1;
    data.Root.Object.Name = name;
    data.Root.Object.Type = ObjectType::cGUIObjRoot;
    data.Root.Object.ExtendDataOffset = -1;
    data.Root.Sequences.resize(1);
    return file.insert_animation_tree(data).Index;
}

} // namespace cli
