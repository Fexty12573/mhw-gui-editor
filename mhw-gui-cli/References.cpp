#include "pch.h"
#include "References.h"

#include <algorithm>
#include <array>
#include <span>
#include <string_view>

namespace cli {

namespace {

constexpr s32 NONE = -1;

constexpr std::array INSTANCE_ID_PARAMS = {
    "CursorInstID", "MsgInstID", "NextArrowInstID", "PrevArrowInstID", "SyncCursorID", "SyncListID",
};
constexpr std::array OBJECT_ID_PARAMS = { "ChildAnimCursorEffectID", "ChildItemGridId", "CursorID", "GaugeID" };
constexpr std::array MESSAGE_OBJECT_ID_PARAMS = { "MsgNumObjID", "MsgMaxNumObjID" };

bool contains(const auto& names, std::string_view name) {
    return std::ranges::find(names, name) != names.end();
}

std::optional<ReferenceKind> kind_of(ParamType type) {
    switch (type) {
    case ParamType::TEXTURE: return ReferenceKind::Texture;
    case ParamType::GUIRESOURCE: return ReferenceKind::GuiResource;
    case ParamType::GENERALRESOURCE: return ReferenceKind::GeneralResource;
    case ParamType::FONT_FILTER: return ReferenceKind::FontFilter;
    case ParamType::ANIMATION: return ReferenceKind::Animation;
    case ParamType::SEQUENCE: return ReferenceKind::Sequence;
    default: return std::nullopt;
    }
}

s32 int_param(std::span<const GUIInitParam> params, std::string_view name) {
    const auto it = std::ranges::find_if(params, [name](const GUIInitParam& p) { return p.Name == name; });
    return it == params.end() ? NONE : static_cast<s32>(it->Value32);
}

std::span<const GUIInitParam> init_params_of(const GUIFile& file, const GUIInstance& instance) {
    return { file.init_params().data() + instance.InitParamIndex, instance.InitParamNum };
}

// Collects the references of one object / instance, everything in it plays or belongs to the same animation
struct Collector {
    std::vector<Reference> Result;
    s32 ResourceId = NONE;
    s32 AnimationId = NONE;

    void add(ReferenceKind kind, std::string where, u32* slot) {
        Result.push_back({ .Kind = kind, .Where = std::move(where), .Slot = slot, .ResourceId = ResourceId, .AnimationId = AnimationId });
    }

    void init_params(std::span<GUIInitParam> params, const std::string& suffix = {}) {
        for (auto& param : params) {
            if (const auto kind = kind_of(param.Type)) {
                add(*kind, param.Name + suffix, &param.Value32);
            }
        }
    }

    void param(GUIParam& param, const std::string& suffix) {
        const auto kind = kind_of(param.Type);
        const auto values = std::get_if<std::vector<u32>>(&param.Values);
        if (!kind || !values) {
            return;
        }

        for (size_t i = 0; i < values->size(); ++i) {
            add(*kind, param.Name + suffix + ", key " + std::to_string(i), &(*values)[i]);
        }
    }

    void extend_data(GUIObject& object) {
        if (object.Type != ObjectType::cGUIObjChildAnimationRoot || object.ExtendDataOffset == -1) {
            return;
        }

        auto& data = object.ExtendData.ChildAnimationRoot;
        ResourceId = data.GUIResourceId;
        AnimationId = data.AnimationId;
        add(ReferenceKind::GuiResource, "extend data GUIResourceId", reinterpret_cast<u32*>(&data.GUIResourceId));
        add(ReferenceKind::Animation, "extend data AnimationId", reinterpret_cast<u32*>(&data.AnimationId));
    }

    void instance_init_params(std::span<GUIInitParam> params) {
        ResourceId = int_param(params, "ResourceId");
        AnimationId = int_param(params, "AnimationId");
        init_params(params);

        for (auto& param : params) {
            if (param.Type != ParamType::INT) {
                continue;
            }

            if (contains(INSTANCE_ID_PARAMS, param.Name) || param.Name.starts_with("GridInstID[")) {
                add(ReferenceKind::Instance, param.Name, &param.Value32);
            } else if (contains(OBJECT_ID_PARAMS, param.Name)) {
                add(ReferenceKind::Object, param.Name, &param.Value32);
            } else if (contains(MESSAGE_OBJECT_ID_PARAMS, param.Name)) {
                // Without a MsgInstID (one file) there is nothing to look it up in
                if (const auto message = int_param(params, "MsgInstID"); message != NONE) {
                    add(ReferenceKind::Object, param.Name, &param.Value32);
                    Result.back().InstanceId = message;
                }
            }
        }
    }
};

std::string in_sequence(size_t index) {
    return " in sequence " + std::to_string(index);
}

} // namespace

const char* to_string(ReferenceKind kind) {
    switch (kind) {
    case ReferenceKind::Texture: return "texture";
    case ReferenceKind::GuiResource: return "resource";
    case ReferenceKind::GeneralResource: return "generalResource";
    case ReferenceKind::FontFilter: return "fontFilter";
    case ReferenceKind::Animation: return "animation";
    case ReferenceKind::Sequence: return "sequence";
    case ReferenceKind::Object: return "object";
    case ReferenceKind::Instance: return "instance";
    }

    return "?";
}

std::vector<Reference> object_references(GUIFile& file, u32 object_index) {
    auto& object = file.objects().at(object_index);

    Collector collector;
    collector.extend_data(object);
    collector.init_params(file.get_init_params(object));

    const auto animation = file.find_object_animation(object_index);
    const u32 sequence_count = animation < 0 ? 0 : file.animations()[animation].SequenceNum;
    for (u32 i = 0; i < sequence_count; ++i) {
        const auto& sequence = file.object_sequences().at(object.ObjectSequenceIndex + i);
        collector.init_params(file.get_init_params(sequence), in_sequence(i));
        for (auto& param : file.get_params(sequence)) {
            collector.param(param, in_sequence(i));
        }
    }

    return std::move(collector.Result);
}

std::vector<Reference> object_references(GUIObjectData& object) {
    Collector collector;
    collector.extend_data(object.Object);
    collector.init_params(object.InitParams);

    for (size_t i = 0; i < object.Sequences.size(); ++i) {
        collector.init_params(object.Sequences[i].InitParams, in_sequence(i));
        for (auto& param : object.Sequences[i].Params) {
            collector.param(param.Param, in_sequence(i));
        }
    }

    return std::move(collector.Result);
}

std::vector<Reference> instance_references(GUIFile& file, u32 instance_index) {
    Collector collector;
    collector.instance_init_params(file.get_init_params(file.instances().at(instance_index)));
    return std::move(collector.Result);
}

std::vector<Reference> instance_references(GUIInstanceData& instance) {
    Collector collector;
    collector.instance_init_params(instance.InitParams);
    for (auto& [flow_id, param] : instance.FlowParams) {
        collector.param(param.Param, " in flow " + std::to_string(flow_id));
    }

    return std::move(collector.Result);
}

std::vector<Reference> flow_process_references(GUIFile& file, u32 flow_process_index) {
    auto& process = file.flow_processes().at(flow_process_index);

    std::vector<Reference> result;
    if (process.EndCondition == EndConditionType::ANIMATION_END) {
        result.push_back({ .Kind = ReferenceKind::Instance, .Where = "EndConditionParam", .Slot = &process.EndConditionParam });
    }

    for (u32 i = 0; i < process.ParamNum; ++i) {
        auto& param = file.params().at(process.ParamIndex + i);
        result.push_back({ .Kind = ReferenceKind::Instance, .Where = param.Name + " (ParentID)", .Slot = &param.ParentID });

        Collector collector;
        if (const auto instance = find_id(file.instances(), param.ParentID); instance >= 0) {
            const auto init_params = init_params_of(file, file.instances()[instance]);
            collector.ResourceId = int_param(init_params, "ResourceId");
            collector.AnimationId = int_param(init_params, "AnimationId");
        }

        collector.param(param, {});
        result.insert(result.end(), collector.Result.begin(), collector.Result.end());
    }

    return result;
}

s32 find_id(const std::vector<std::shared_ptr<GUIFontFilter>>& table, u32 id) {
    const auto it = std::ranges::find_if(table, [id](const auto& filter) { return filter && filter->ID == id; });
    return it == table.end() ? NONE : static_cast<s32>(it - table.begin());
}

ResolvedReference resolve(const GUIFile& file, const Reference& reference) {
    if (reference.is_none()) {
        return { ReferenceState::None };
    }

    const auto id = reference.id();
    const auto found = [](s32 index) {
        return index < 0 ? ResolvedReference{ ReferenceState::Missing } : ResolvedReference{ ReferenceState::Found, static_cast<u32>(index) };
    };

    auto resource_id = reference.ResourceId;
    auto animation_id = reference.AnimationId;

    switch (reference.Kind) {
    case ReferenceKind::Texture: return found(find_id(file.textures(), id));
    case ReferenceKind::GuiResource: return found(find_id(file.resources(), id));
    case ReferenceKind::GeneralResource: return found(find_id(file.general_resources(), id));
    case ReferenceKind::FontFilter: return id >> 24 == 1 ? ResolvedReference{ ReferenceState::Global } : found(find_id(file.font_filters(), id));
    case ReferenceKind::Instance: return found(find_id(file.instances(), id));
    case ReferenceKind::Animation:
        return resource_id != NONE ? ResolvedReference{ ReferenceState::External } : found(find_id(file.animations(), id));
    case ReferenceKind::Object:
        if (reference.InstanceId != NONE) {
            const auto instance = find_id(file.instances(), static_cast<u32>(reference.InstanceId));
            if (instance < 0) {
                return { ReferenceState::Missing };
            }

            const auto init_params = init_params_of(file, file.instances()[instance]);
            resource_id = int_param(init_params, "ResourceId");
            animation_id = int_param(init_params, "AnimationId");
        }

        break;
    case ReferenceKind::Sequence:
        break;
    }

    // Sequence or object of an animation
    if (resource_id != NONE) {
        return { ReferenceState::External };
    }

    const auto index = find_id(file.animations(), static_cast<u32>(animation_id));
    if (index < 0) {
        return { ReferenceState::Missing };
    }

    const auto& animation = file.animations()[index];
    const bool is_object = reference.Kind == ReferenceKind::Object;
    const u32 first = is_object ? animation.RootObjectIndex : animation.SequenceIndex;
    const u32 count = is_object ? animation.ObjectNum : animation.SequenceNum;
    for (auto i = first; i < first + count; ++i) {
        if ((is_object ? file.objects().at(i).ID : file.sequences().at(i).ID) == id) {
            return { ReferenceState::Found, i };
        }
    }

    return { ReferenceState::Missing };
}

} // namespace cli
