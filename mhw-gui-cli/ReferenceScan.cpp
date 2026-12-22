#include "pch.h"
#include "ReferenceScan.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>

namespace cli {

namespace {

using Kind = GUIReference::Kind;

// INT params of instances that are the ID of an instance (GridInstID[0] - [7] without the index)
struct InstanceParam {
    std::string_view Name;
    bool Tolerated;
};

constexpr InstanceParam INSTANCE_PARAMS[] = {
    { "CursorInstID", false },
    { "GridInstID", false },
    { "MsgInstID", false },
    { "NextArrowInstID", false },
    { "PrevArrowInstID", false },
    { "SyncCursorID", false },
    { "SyncListID", false },
};

// INT params of instances that are the ID of an object in the animation the instance `Player` (another param) plays, itself if empty
// (ChildNewMarkId looks like one of them, but none of its 5 values is an object of that animation. What it is is unknown)
struct ObjectParam {
    std::string_view Name;
    std::string_view Player;
    bool Tolerated;
};

constexpr ObjectParam OBJECT_PARAMS[] = {
    { "ChildAnimCursorEffectID", "", false },
    { "ChildItemGridId", "", false },
    { "CursorID", "", true }, // 1 of 61 dangles
    { "GaugeID", "", true }, // 1 of 5 dangles (ui/hud/hud_gauge.gui)
    { "MsgMaxNumObjID", "MsgInstID", false },
    { "MsgNumObjID", "MsgInstID", false },
};

constexpr s32 as_id(const GUIInitParam* param) {
    return param ? static_cast<s32>(param->Value32) : -1;
}

std::string_view without_index(std::string_view name) {
    return name.substr(0, name.find('['));
}

std::optional<Kind> kind_of_type(ParamType type) {
    switch (type) {
    case ParamType::TEXTURE: return Kind::Texture;
    case ParamType::FONT_FILTER: return Kind::FontFilter;
    case ParamType::GUIRESOURCE: return Kind::Resource;
    case ParamType::GENERALRESOURCE: return Kind::GeneralResource;
    case ParamType::ANIMATION: return Kind::Animation;
    case ParamType::SEQUENCE: return Kind::Sequence;
    default: return std::nullopt;
    }
}

class Scanner {
public:
    Scanner(const GUIFile& file, const std::function<void(const GUIReference&)>& callback) : m_file(file), m_callback(callback) {}

    void run() {
        for (size_t i = 0; i < m_file.instances().size(); ++i) {
            m_instances.emplace(m_file.instances()[i].ID, i);
        }

        scan_animations();
        scan_instances();
        scan_flows();
    }

private:
    void report(Kind kind, s64 id, std::string place, std::string param, AnimationReference owner = {}, bool tolerated = false) const {
        if (id != -1) {
            m_callback({ kind, id, std::move(place), std::move(param), owner, tolerated });
        }
    }

    // References the type of the param tells, `played` is the animation SEQUENCE params are about
    void scan_init_params(std::span<const GUIInitParam> params, const std::string& place, AnimationReference played, bool tolerated) const {
        for (const auto& param : params) {
            if (const auto kind = kind_of_type(param.Type)) {
                const auto target = *kind == Kind::Sequence || *kind == Kind::Animation ? played : AnimationReference{};
                report(*kind, static_cast<s32>(param.Value32), place + "." + param.Name, param.Name, target, tolerated && *kind == Kind::Sequence);
            }
        }
    }

    void scan_params(std::span<const GUIParam> params, AnimationReference played) const {
        for (const auto& param : params) {
            const auto kind = kind_of_type(param.Type);
            const auto* values = std::get_if<std::vector<u32>>(&param.Values);
            if (!kind || !values) {
                continue;
            }

            for (const auto value : std::set<u32>(values->begin(), values->end())) {
                // ChildSequenceId / SequenceId in key frames: 6 of 3000 are sequences the animation doesn't have
                report(*kind, static_cast<s32>(value), "param:" + std::to_string(&param - m_file.params().data()), param.Name,
                    *kind == Kind::Sequence || *kind == Kind::Animation ? played : AnimationReference{}, *kind == Kind::Sequence);
            }
        }
    }

    void scan_animations() const {
        // The object sequences say nothing about their object, so this goes through the animations
        const auto& objects = m_file.objects();
        const auto& sequences = m_file.object_sequences();
        std::vector seen(objects.size(), false);

        for (const auto& anim : m_file.animations()) {
            for (size_t i = anim.RootObjectIndex; i < static_cast<size_t>(anim.RootObjectIndex) + anim.ObjectNum && i < objects.size(); ++i) {
                if (seen[i]) {
                    continue; // broken file
                }

                seen[i] = true;
                const auto& object = objects[i];
                const auto place = "object:" + std::to_string(i);

                AnimationReference child;
                if (object.Type == ObjectType::cGUIObjChildAnimationRoot && object.ExtendDataOffset != -1) {
                    child = { object.ExtendData.ChildAnimationRoot.GUIResourceId, object.ExtendData.ChildAnimationRoot.AnimationId };
                    report(Kind::Resource, child.ResourceId, place, "extend data GUIResourceId");
                    report(Kind::Animation, child.AnimationId, place, "extend data AnimationId", child);
                }

                scan_init_params(init_params_of(m_file, object), place, child, false);

                for (size_t s = object.ObjectSequenceIndex; s < static_cast<size_t>(object.ObjectSequenceIndex) + anim.SequenceNum && s < sequences.size(); ++s) {
                    scan_init_params(init_params_of(m_file, sequences[s]), "objseq:" + std::to_string(s), child, false);
                    scan_params(params_of(m_file, sequences[s]), child);
                }
            }
        }
    }

    void scan_instances() const {
        for (size_t i = 0; i < m_file.instances().size(); ++i) {
            const auto& instance = m_file.instances()[i];
            const auto place = "instance:" + std::to_string(i);
            const auto played = get_played_animation(m_file, instance);

            // SequenceId: 5 of 5600 are sequences the animation doesn't have
            scan_init_params(init_params_of(m_file, instance), place, played, true);

            for (const auto& param : init_params_of(m_file, instance)) {
                if (param.Type != ParamType::INT) {
                    continue;
                }

                const auto id = static_cast<s32>(param.Value32);
                const auto name = without_index(param.Name);

                if (const auto it = std::ranges::find(INSTANCE_PARAMS, name, &InstanceParam::Name); it != std::end(INSTANCE_PARAMS)) {
                    report(Kind::Instance, id, place + "." + param.Name, param.Name, {}, it->Tolerated);
                }

                if (const auto it = std::ranges::find(OBJECT_PARAMS, name, &ObjectParam::Name); it != std::end(OBJECT_PARAMS)) {
                    auto owner = played;
                    if (!it->Player.empty()) {
                        const auto player = m_instances.find(static_cast<u32>(as_id(find_init_param_of(m_file, instance, it->Player))));
                        owner = player == m_instances.end() ? AnimationReference{} : get_played_animation(m_file, m_file.instances()[player->second]);
                    }

                    report(Kind::Object, id, place + "." + param.Name, param.Name, owner, it->Tolerated);
                }
            }
        }
    }

    void scan_flows() const {
        for (size_t i = 0; i < m_file.flow_processes().size(); ++i) {
            const auto& process = m_file.flow_processes()[i];
            if (process.EndCondition == EndConditionType::ANIMATION_END) {
                report(Kind::Instance, static_cast<s32>(process.EndConditionParam), "flowprocess:" + std::to_string(i), "EndConditionParam");
            }

            const auto params = params_of(m_file, process);
            for (size_t p = 0; p < params.size(); ++p) {
                const auto it = m_instances.find(params[p].ParentID);
                scan_params(params.subspan(p, 1), it == m_instances.end() ? AnimationReference{} : get_played_animation(m_file, m_file.instances()[it->second]));
            }
        }
    }

    const GUIFile& m_file;
    const std::function<void(const GUIReference&)>& m_callback;
    std::map<u32, size_t> m_instances; // ID -> index
};

} // namespace

void for_each_reference(const GUIFile& file, const std::function<void(const GUIReference&)>& callback) {
    Scanner(file, callback).run();
}

AnimationReference get_played_animation(const GUIFile& file, const GUIInstance& instance) {
    return { as_id(find_init_param_of(file, instance, "ResourceId")), as_id(find_init_param_of(file, instance, "AnimationId")) };
}

} // namespace cli
