#include "pch.h"
#include "Commands.h"
#include "Edit.h"
#include "Json.h"

#include <algorithm>
#include <map>

namespace cli {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// animate
// ---------------------------------------------------------------------------------------------------------------------

struct Target {
    std::string Text;   // "object:12"
    bool Instance = false;
    u32 Index = 0;
    std::string Param;

    [[nodiscard]] std::string full() const { return Text + "." + Param; }
};

Target parse_target(const std::string& text) {
    const auto colon = text.find(':');
    const auto dot = colon == std::string::npos ? std::string::npos : text.find('.', colon);
    const auto kind = text.substr(0, colon);
    if (dot == std::string::npos || dot + 1 == text.size() || (kind != "object" && kind != "instance")) {
        throw std::runtime_error("Invalid target '" + text + "', expected object:<index>.<param> or instance:<index>.<param>, e.g. object:12.PosX");
    }

    return { text.substr(0, dot), kind == "instance", parse_index(text.substr(colon + 1, dot - colon - 1), text), text.substr(dot + 1) };
}

// Animated params have the type of the init param with the same name. Events are the only ones without an init param.
template<class T>
ParamType type_of_param(const GUIFile& file, const T& entry, const Target& target) {
    std::string names;
    for (u32 i = 0; i < entry.InitParamNum; ++i) {
        const auto& param = file.init_params().at(entry.InitParamIndex + i);
        if (param.Name == target.Param) {
            if (!is_animatable(param.Type)) {
                throw std::runtime_error(target.full() + ": " + enum_to_string(param.Type) + " params can't be animated");
            }

            return param.Type;
        }

        if (is_animatable(param.Type)) {
            names += (names.empty() ? "" : ", ") + param.Name;
        }
    }

    const auto& name = target.Param;
    if (entry.Type == ObjectType::cGUIObjChildAnimationRoot) {
        if (name == "ChildAnimFrame") {
            return ParamType::EVENT;
        }

        names += ", ChildAnimFrame";
    } else if (entry.Type == ObjectType::cGUIObjRoot) {
        if (name.size() == 7 && name.starts_with("Event") && std::isdigit(static_cast<u8>(name[5])) && std::isdigit(static_cast<u8>(name[6]))) {
            return ParamType::ANIMEVENT;
        }

        names += "Event00, Event01, ...";
    }

    const auto known = find_param_template(entry.Type, name);
    throw std::runtime_error(target.Text + " has no init param '" + name + "'" +
        (known && known->is_in(file.is_3d()) ? ", a param needs one to be animated. See ColorControl, Mask and --add of the set command" : ". It can animate: " + names));
}

json keys_to_json(const GUIFile& file, const GUIParam& param) {
    return param_to_json(file, param)["keys"];
}

// Adds / replaces / removes the param of an object sequence or flow process. `position` is where a new one goes.
template<class T>
void edit_param(GUIFile& file, T& owner, std::optional<u32> existing, u32 position, u32 parent_id, const Target& target, ParamType type,
    std::optional<Keys> keys, json& result) {
    result["old"] = existing ? keys_to_json(file, file.params()[owner.ParamIndex + *existing]) : json(nullptr);

    if (!keys) {
        if (!existing) {
            throw std::runtime_error(target.full() + " is not animated there");
        }

        file.splice_params(owner, *existing, 1, {});
        result["new"] = nullptr;
        return;
    }

    if (existing) {
        file.set_keys(owner.ParamIndex + *existing, std::move(keys->Frames), std::move(keys->Values));
        position = *existing;
    } else {
        const auto init_param = make_typed_param(type, target.Param);

        GUIParamData data{};
        data.Param.Type = type;
        data.Param.Name = target.Param;
        data.Param.NameCRC = init_param.NameCRC;
        data.Param.IsColorParam = init_param.IsColorParam;
        data.Param.ParentID = parent_id;
        data.Param.Values = std::move(keys->Values);
        data.Keys = std::move(keys->Frames);
        file.splice_params(owner, position, 0, { std::move(data) });
    }

    const auto& param = file.params()[owner.ParamIndex + position];
    result["paramIndex"] = param.Index;
    result["new"] = keys_to_json(file, param);
}

void animate_object(GUIFile& file, const Target& target, const std::string& sequence_name, const std::optional<std::string>& keys_text, json& result) {
    if (target.Index >= file.objects().size()) {
        throw std::runtime_error(target.full() + ": there are only " + std::to_string(file.objects().size()) + " objects");
    }

    const auto anim_index = file.find_object_animation(target.Index);
    if (anim_index < 0) {
        throw std::runtime_error(target.Text + " doesn't belong to an animation (corrupt file?)");
    }

    const auto& object = file.objects()[target.Index];
    const auto& anim = file.animations()[anim_index];
    const auto position = find_sequence(file, anim, sequence_name);
    const auto& sequence = file.sequences()[anim.SequenceIndex + position];
    const auto index = object.ObjectSequenceIndex + position;
    auto& owner = file.object_sequences().at(index);

    const auto params = file.get_params(owner);
    const auto found = std::ranges::find_if(params, [&](const GUIParam& p) { return p.Name == target.Param; });
    const auto existing = found == params.end() ? std::nullopt : std::optional(static_cast<u32>(found - params.begin()));
    const auto type = existing ? found->Type : type_of_param(file, object, target);
    const auto place = static_cast<u32>(std::ranges::find_if(params, [&](const GUIParam& p) { return p.Name > target.Param; }) - params.begin());

    result["type"] = enum_to_string(type);
    result["sequence"] = { { "index", sequence.Index }, { "id", sequence.ID }, { "name", sequence.Name } };
    result["objectSequence"] = index;

    std::optional<Keys> keys;
    if (keys_text) {
        keys = parse_keys(*keys_text, type, target.Param, target.full());
    }

    json changes = json::array();

    // A sequence either animates a param or gives it another constant value, never both
    const auto overrides = file.get_init_params(owner);
    const auto constant = std::ranges::find_if(overrides, [&](const GUIInitParam& p) { return p.Name == target.Param; });
    if (keys && constant != overrides.end()) {
        changes.push_back(auto_change("objseq:" + std::to_string(index), target.Param.c_str(), enum_to_string(type), init_param_value_to_json(*constant), nullptr));
        file.splice_init_params(owner, static_cast<u32>(constant - overrides.begin()), 1, {});
    }

    const auto old_last = last_frame(file, owner.ParamIndex, owner.ParamNum);
    edit_param(file, owner, existing, place, object.ID, target, type, std::move(keys), result);

    file.update_animated_params(target.Index);
    update_object_sequence_length(file, index, old_last, changes);
    result["changes"] = std::move(changes);
}

const GUIFlow& find_flow(const GUIFile& file, const std::string& id_or_name) {
    const auto& flows = file.flows();
    auto it = std::ranges::find_if(flows, [&](const GUIFlow& f) { return f.Type == FlowType::PROCESS && std::to_string(f.ID) == id_or_name; });
    if (it == flows.end()) {
        it = std::ranges::find_if(flows, [&](const GUIFlow& f) { return f.Type == FlowType::PROCESS && f.Name == id_or_name; });
    }

    if (it != flows.end() && it->FlowProcessIndex < file.flow_processes().size()) {
        return *it;
    }

    std::string message = "No PROCESS flow with the ID or name '" + id_or_name + "' (the others don't animate anything). Flows (ID: name):";
    for (const auto& flow : flows) {
        if (flow.Type == FlowType::PROCESS) {
            message += "\n  " + std::to_string(flow.ID) + ": " + flow.Name;
        }
    }

    throw std::runtime_error(message);
}

void animate_instance(GUIFile& file, const Target& target, const std::string& flow_name, const std::optional<std::string>& keys_text, json& result) {
    if (target.Index >= file.instances().size()) {
        throw std::runtime_error(target.full() + ": there are only " + std::to_string(file.instances().size()) + " instances");
    }

    const auto& instance = file.instances()[target.Index];
    const auto& flow = find_flow(file, flow_name);
    auto& owner = file.flow_processes()[flow.FlowProcessIndex];

    // The params are sorted by instance index, then name. The ones of unknown instances (events) come first.
    std::map<u32, s64> instance_index;
    for (const auto& i : file.instances()) {
        instance_index[i.ID] = i.Index;
    }

    const auto key_of = [&](const GUIParam& p) {
        const auto it = instance_index.find(p.ParentID);
        return std::pair<s64, std::string>(it == instance_index.end() ? -1 : it->second, p.Name);
    };

    const std::pair<s64, std::string> wanted(target.Index, target.Param);
    const auto params = file.get_params(owner);
    const auto found = std::ranges::find_if(params, [&](const GUIParam& p) { return key_of(p) == wanted; });
    const auto existing = found == params.end() ? std::nullopt : std::optional(static_cast<u32>(found - params.begin()));
    const auto type = existing ? found->Type : type_of_param(file, instance, target);
    const auto place = static_cast<u32>(std::ranges::find_if(params, [&](const GUIParam& p) { return key_of(p) > wanted; }) - params.begin());

    result["type"] = enum_to_string(type);
    result["flow"] = { { "id", flow.ID }, { "name", flow.Name }, { "process", flow.FlowProcessIndex } };

    std::optional<Keys> keys;
    if (keys_text) {
        keys = parse_keys(*keys_text, type, target.Param, target.full());
    }

    edit_param(file, owner, existing, place, instance.ID, target, type, std::move(keys), result);

    json changes = json::array();
    update_flow_lengths(file, changes);

    // An instance runs in every flow that animates it
    const auto execution = file.find_execution_param(instance);
    if (keys_text && execution) {
        auto& param = file.params()[execution->Index];
        const auto values = std::get_if<std::vector<u8>>(&param.Values);
        for (u32 i = 0; values && i < values->size(); ++i) {
            const auto key = param.KeyIndex + i;
            if (file.keys().at(key).Data.Bitfield.Frame == flow.ID && (*values)[i] == 0) {
                (*values)[i] = 1;
                changes.push_back(auto_change("key:" + std::to_string(key), "Value", "BOOL", false, true));
            }
        }
    }

    result["changes"] = std::move(changes);
}

int run_animate(const argparse::ArgumentParser& command) {
    const auto input = std::filesystem::path(command.get<std::string>("file"));
    check_save_arguments(command);

    const auto target = parse_target(command.get<std::string>("target"));
    const auto keys = command.present<std::string>("--keys");
    if (keys.has_value() == command.get<bool>("--remove")) {
        throw std::runtime_error("Say what to do: --keys <keys> or --remove");
    }

    const auto wanted = target.Instance ? "--flow" : "--sequence";
    const auto other = target.Instance ? "--sequence" : "--flow";
    if (!command.is_used(wanted) || command.is_used(other)) {
        throw std::runtime_error(target.Instance
            ? "Instances are animated by flows, use --flow <name|id>"
            : "Objects are animated by the sequences of their animation, use --sequence <name|id>");
    }

    const auto file = load_gui_file(input);
    require_mhw(*file, "animate");

    json result = { { "target", target.Text }, { "param", target.Param } };
    (target.Instance ? animate_instance : animate_object)(*file, target, command.get<std::string>(wanted), keys, result);

    save_result(*file, command, input, result);
    print_json(result, command.get<bool>("--compact"));
    return 0;
}

// ---------------------------------------------------------------------------------------------------------------------
// sequence
// ---------------------------------------------------------------------------------------------------------------------

// These names always have the same ID in the game's files (OLD_SELECT nearly always), the others are numbered from 1000000 on
const std::map<std::string, u32> SEQUENCE_IDS = {
    { "DEFAULT", 1 }, { "FADE_IN", 2 }, { "FADE_OUT", 3 }, { "FOCUS", 4 }, { "SELECT", 5 }, { "UNFOCUS", 6 }, { "DISABLE", 7 },
    { "DECIDE", 10000 }, { "DISP_IN", 10001 }, { "DISP_OUT", 10002 }, { "HIDDEN", 10003 }, { "GROUP_IN", 10004 }, { "GROUP_OUT", 10005 },
    { "OLD_SELECT", 10006 },
};
constexpr u32 FIRST_CUSTOM_SEQUENCE_ID = 1000000;

// Everything in this file that plays the sequence by its ID
json find_sequence_references(const GUIFile& file, u32 animation_id, u32 sequence_id) {
    json result = json::array();

    const auto find_init_param = [&](const auto& entry, const char* name) -> const GUIInitParam* {
        for (u32 i = 0; i < entry.InitParamNum; ++i) {
            if (const auto& param = file.init_params().at(entry.InitParamIndex + i); param.Name == name) {
                return &param;
            }
        }

        return nullptr;
    };

    const auto check_init_param = [&](const auto& entry, const char* name, const std::string& target) {
        if (const auto param = find_init_param(entry, name); param && param->Value32 == sequence_id) {
            result.push_back(target + "." + name);
        }
    };

    const auto check_params = [&](const auto& owner, const char* name, u32 parent, const std::string& target) {
        for (u32 i = owner.ParamIndex; i < owner.ParamIndex + owner.ParamNum; ++i) {
            const auto& param = file.params().at(i);
            const auto values = std::get_if<std::vector<u32>>(&param.Values);
            if (values && param.ParentID == parent && param.Name == name && std::ranges::contains(*values, sequence_id)) {
                result.push_back(target + "." + name + " (keys)");
            }
        }
    };

    for (const auto& anim : file.animations()) {
        for (u32 o = anim.RootObjectIndex; o < anim.RootObjectIndex + anim.ObjectNum; ++o) {
            const auto& object = file.objects().at(o);
            const auto& child = object.ExtendData.ChildAnimationRoot;
            if (object.Type != ObjectType::cGUIObjChildAnimationRoot || child.GUIResourceId != -1 || static_cast<u32>(child.AnimationId) != animation_id) {
                continue;
            }

            check_init_param(object, "ChildSequenceId", "object:" + std::to_string(o));
            for (u32 s = object.ObjectSequenceIndex; s < object.ObjectSequenceIndex + anim.SequenceNum; ++s) {
                check_init_param(file.object_sequences().at(s), "ChildSequenceId", "objseq:" + std::to_string(s));
                check_params(file.object_sequences().at(s), "ChildSequenceId", object.ID, "objseq:" + std::to_string(s));
            }
        }
    }

    for (const auto& instance : file.instances()) {
        const auto animation = find_init_param(instance, "AnimationId");
        const auto resource = find_init_param(instance, "ResourceId");
        if (!animation || animation->Value32 != animation_id || (resource && static_cast<s32>(resource->Value32) != -1)) {
            continue;
        }

        const auto target = "instance:" + std::to_string(instance.Index);
        check_init_param(instance, "SequenceId", target);
        for (size_t f = 0; f < file.flow_processes().size(); ++f) {
            check_params(file.flow_processes()[f], "SequenceId", instance.ID, target + " in flow-process:" + std::to_string(f));
        }
    }

    return result;
}

int run_sequence(const argparse::ArgumentParser& command) {
    const auto input = std::filesystem::path(command.get<std::string>("file"));
    check_save_arguments(command);

    const auto add = command.present<std::string>("--add");
    const auto remove = command.present<std::string>("--remove");
    if (add.has_value() == remove.has_value()) {
        throw std::runtime_error("Say what to do: --add <name> or --remove <name|id>");
    }

    if (remove && (command.is_used("--id") || command.is_used("--copy") || command.is_used("--frames"))) {
        throw std::runtime_error("--id, --copy and --frames belong to --add");
    }

    const auto file = load_gui_file(input);
    require_mhw(*file, "sequence");

    const auto anim = find_animation(*file, command.get<std::string>("--animation"));
    const auto sequences = std::span<const GUISequence>(file->sequences()).subspan(anim.SequenceIndex, anim.SequenceNum);
    json result = { { "animation", { { "index", anim.Index }, { "id", anim.ID }, { "name", anim.Name } } } };

    const auto describe = [&](u32 index) -> json {
        const auto& sequence = file->sequences()[index];
        return { { "index", index }, { "id", sequence.ID }, { "name", sequence.Name }, { "frameCount", sequence.FrameCount } };
    };

    if (add) {
        if (add->empty()) {
            throw std::runtime_error("The sequence needs a name");
        }

        if (std::ranges::any_of(sequences, [&](const GUISequence& s) { return s.Name == *add; })) {
            throw std::runtime_error("Animation '" + anim.Name + "' already has a sequence named '" + *add + "'");
        }

        GUISequence sequence{};
        sequence.Name = *add;

        s32 copy_from = -1;
        if (const auto copy = command.present<std::string>("--copy")) {
            copy_from = static_cast<s32>(find_sequence(*file, anim, *copy));
            sequence.FrameCount = sequences[copy_from].FrameCount;
        }

        if (const auto frames = command.present<std::string>("--frames")) {
            sequence.FrameCount = parse_index(*frames, "--frames");
        }

        if (const auto id = command.present<std::string>("--id")) {
            sequence.ID = parse_index(*id, "--id");
            if (sequence.ID == 0 || sequence.ID == UINT32_MAX) {
                throw std::runtime_error("--id: 0 and 4294967295 aren't valid IDs");
            }
        } else if (const auto it = SEQUENCE_IDS.find(*add); it != SEQUENCE_IDS.end()) {
            sequence.ID = it->second;
        } else {
            sequence.ID = FIRST_CUSTOM_SEQUENCE_ID;
            for (const auto& s : sequences) {
                sequence.ID = std::max(sequence.ID, s.ID + 1);
            }
        }

        const auto index = file->add_animation_sequence(anim.Index, sequence, copy_from);
        result["added"] = describe(index);

        json object_sequences = json::array();
        for (u32 i = 0; i < anim.ObjectNum; ++i) {
            object_sequences.push_back(file->objects()[anim.RootObjectIndex + i].ObjectSequenceIndex + index - anim.SequenceIndex);
        }

        result["objectSequences"] = std::move(object_sequences); // one per object, in the order of the objects
    } else {
        const auto position = find_sequence(*file, anim, *remove);
        const auto id = sequences[position].ID;
        result["removed"] = describe(anim.SequenceIndex + position);

        auto references = find_sequence_references(*file, anim.ID, id);
        file->erase_animation_sequence(anim.Index, position);
        if (!references.empty()) {
            result["warnings"] = json::array({ "The params in \"references\" still play the removed sequence (the indices are the ones before the removal)" });
            result["references"] = std::move(references);
        }
    }

    save_result(*file, command, input, result);
    print_json(result, command.get<bool>("--compact"));
    return 0;
}

} // namespace

Command make_animate_command() {
    auto parser = std::make_unique<argparse::ArgumentParser>("animate");
    parser->add_description(
        "Creates, replaces or removes the key frames of a param of an object in one sequence of its animation, or of an instance in a flow.\n"
        "  animate menu.gui object:12.PosX --sequence DISP_IN --keys \"0=0, 10=100:EASEOUT, 30=200\" -o out.gui\n"
        "  animate menu.gui instance:3.ColorScale --flow OPEN --keys \"0=1,1,1,0, 8=1,1,1,1\" -o out.gui\n"
        "A key is <frame>=<value>[:<mode>], values are written like in the set command. The mode tells how the value gets from this key "
        "to the next one. Numbers and vectors: CONSTANT, LINEAR (default), EASEIN, EASEOUT, HERMITE and HERMITE2, which has a curve: "
        "10=5:HERMITE2(0/0 0.33/0.75 1/1), the points are time/progress. Events only have TRIGGER, everything else only CONSTANT. "
        "The \"keys\" array of a param as dump prints it works as well, also from a file: --keys @keys.json.\n"
        "The param needs an init param of the same name (set --add), except for the events ChildAnimFrame (child animations) and "
        "Event00, Event01, ... (root objects).");
    parser->add_argument("file").help("The .gui file");
    parser->add_argument("target").help("object:<index>.<param> or instance:<index>.<param>");
    parser->add_argument("--sequence").metavar("NAME|ID").help("Sequence of the object's animation");
    parser->add_argument("--flow").metavar("NAME|ID").help("Flow (type PROCESS) that animates the instance");
    parser->add_argument("--keys").metavar("KEYS").help("The new key frames, they replace all existing ones");
    parser->add_argument("--remove").help("Remove the animation of the param").flag();
    add_save_arguments(*parser);
    add_resource_arguments(*parser);
    add_output_arguments(*parser);

    return { std::move(parser), run_animate };
}

Command make_sequence_command() {
    auto parser = std::make_unique<argparse::ArgumentParser>("sequence");
    parser->add_description(
        "Adds a sequence to an animation or removes one, together with the object sequences of all objects of the animation.\n"
        "  sequence menu.gui --animation base --add DISP_OUT --copy DISP_IN -o out.gui\n"
        "  sequence menu.gui --animation base --remove DISP_OUT -o out.gui\n"
        "The object sequences of a new sequence are empty (the objects keep the values of their init params) unless --copy is given, "
        "fill them with animate and set --add objseq:... The sequences of an animation are sorted by ID, so the indices of the "
        "sequences, object sequences, params and keys behind the new ones change.");
    parser->add_argument("file").help("The .gui file");
    parser->add_argument("--animation").metavar("NAME|ID").help("The animation").required();
    parser->add_argument("--add").metavar("NAME").help("Name of the new sequence");
    parser->add_argument("--id").metavar("ID")
        .help("ID of the new sequence. Default: the one the name has in the game's files (DISP_IN is 10001, ...), for other names the next free one from 1000000 on");
    parser->add_argument("--copy").metavar("NAME|ID").help("Copy keys, constant values and lengths from this sequence of the animation");
    parser->add_argument("--frames").metavar("N").help("FrameCount of the new sequence");
    parser->add_argument("--remove").metavar("NAME|ID").help("The sequence to remove");
    add_save_arguments(*parser);
    add_resource_arguments(*parser);
    add_output_arguments(*parser);

    return { std::move(parser), run_sequence };
}

} // namespace cli
