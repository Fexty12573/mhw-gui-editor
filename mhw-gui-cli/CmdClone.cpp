#include "pch.h"
#include "Commands.h"
#include "ReferenceScan.h"
#include "Structure.h"

#include <algorithm>
#include <functional>
#include <map>

namespace cli {

namespace {

// What the commands of all kinds have in common
struct CloneOptions {
    std::string Name;                       // empty = the old one with a number
    std::vector<ParamAssignment> Assignments;
};

template<class T>
u32 count_entries(const T& data) {
    u32 count = 1;
    for (const auto& child : data.Children) {
        count += count_entries(child);
    }

    return count;
}

// Names the topmost entry like the user wants and gives the others a number if their name is taken. Returns what changed.
template<class T>
json rename_entries(T& data, std::set<std::string>& used, const std::string& name, const char* what, auto get_name) {
    json renamed = json::array();
    const auto rename = [&](auto& self, T& entry, const std::string& wanted) -> void {
        auto& entry_name = get_name(entry);
        auto new_name = make_unique_name(used, wanted.empty() ? entry_name : wanted);
        if (new_name != entry_name) {
            renamed.push_back({ { "old", entry_name }, { "new", new_name } });
            entry_name = std::move(new_name);
        }

        for (auto& child : entry.Children) {
            self(self, child, "");
        }
    };

    if (used.contains(name)) {
        throw std::runtime_error("There already is " + std::string(what) + " '" + name + "', names have to be unique");
    }

    rename(rename, data, name);
    return renamed;
}

// Assignments can remove params (ColorScale if ColorControl changes, ...). That would leave `animated` ones without a value.
void assign_to_clone(ObjectType type, bool is_3d, std::vector<GUIInitParam>& params, const std::vector<ParamAssignment>& assignments,
    const std::set<std::string>& animated) {
    const auto old = params;
    assign_params(type, is_3d, params, assignments);

    for (const auto& p : old) {
        if (animated.contains(p.Name) && !find_param(params, p.Name)) {
            throw std::runtime_error("These assignments remove the param " + p.Name + ", but it is animated");
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// object
// ---------------------------------------------------------------------------------------------------------------------

// Fits the object sequences to another animation of the file. An ID means the same sequence in all animations of a file.
json fit_sequences(const GUIFile& file, GUIObjectData& data, const GUIAnimation& source, const GUIAnimation& target) {
    const auto& sequences = file.sequences();
    std::vector<s32> sources; // for every sequence of the target the one of the source

    json matched = json::array(), empty = json::array(), dropped = json::array();
    for (u32 t = 0; t < target.SequenceNum; ++t) {
        const auto& wanted = sequences.at(static_cast<size_t>(target.SequenceIndex) + t);
        const auto find = [&](auto predicate) {
            for (u32 s = 0; s < source.SequenceNum; ++s) {
                if (std::ranges::find(sources, static_cast<s32>(s)) == sources.end() && predicate(sequences.at(static_cast<size_t>(source.SequenceIndex) + s))) {
                    return static_cast<s32>(s);
                }
            }

            return -1;
        };

        auto match = find([&](const GUISequence& s) { return s.ID == wanted.ID; });
        if (match < 0) {
            match = find([&](const GUISequence& s) { return s.Name == wanted.Name; });
        }

        sources.push_back(match);
        (match < 0 ? empty : matched).push_back(wanted.Name);
    }

    for (u32 s = 0; s < source.SequenceNum; ++s) {
        if (std::ranges::find(sources, static_cast<s32>(s)) == sources.end()) {
            dropped.push_back(sequences.at(static_cast<size_t>(source.SequenceIndex) + s).Name);
        }
    }

    const auto fit = [&](auto& self, GUIObjectData& object) -> void {
        std::vector<GUIObjectSequenceData> fitted;
        for (const auto s : sources) {
            fitted.push_back(s < 0 ? GUIObjectSequenceData{} : object.Sequences.at(s));
        }

        object.Sequences = std::move(fitted);
        for (auto& child : object.Children) {
            self(self, child);
        }
    };

    fit(fit, data);
    return { { "matched", std::move(matched) }, { "empty", std::move(empty) }, { "dropped", std::move(dropped) } };
}

void check_child_animations(const GUIFile& file, const GUIObjectData& data, const GUIAnimation& target) {
    const auto& extend = data.Object.ExtendData.ChildAnimationRoot;
    if (data.Object.Type == ObjectType::cGUIObjChildAnimationRoot && data.Object.ExtendDataOffset != -1 && extend.GUIResourceId == -1 &&
        animation_contains(file, static_cast<u32>(extend.AnimationId), target.ID)) {
        throw std::runtime_error("Object '" + data.Object.Name + "' shows an animation that contains '" + target.Name + "', which would contain itself");
    }

    for (const auto& child : data.Children) {
        check_child_animations(file, child, target);
    }
}

void clone_object(GUIFile& file, const argparse::ArgumentParser& command, const std::string& index_text, const CloneOptions& options, json& result) {
    const auto source_index = static_cast<u32>(parse_index(index_text, file.objects().size(), "object"));
    const auto source_parent = file.find_parent_object(source_index);
    const auto source_animation = file.find_object_animation(source_index);
    if (source_parent < 0 || source_animation < 0) {
        throw std::runtime_error("Object " + index_text + " is the root of an animation, clone the animation instead (animation:" +
            std::to_string(source_animation) + ")");
    }

    auto parent = source_parent;
    if (command.is_used("--parent")) {
        parent = parse_index(command.get<std::string>("--parent"), file.objects().size(), "object");
    } else if (command.is_used("--animation")) {
        const auto& animation = find_animation(file, command.get<std::string>("--animation"));
        if (&animation != &file.animations()[source_animation]) {
            parent = static_cast<s32>(animation.RootObjectIndex);
        }
    }

    const auto target_animation = file.find_object_animation(static_cast<u32>(parent));
    if (target_animation < 0) {
        throw std::runtime_error("Object " + std::to_string(parent) + " doesn't belong to an animation (corrupt file?)");
    }

    const auto source = file.animations()[source_animation];
    const auto target = file.animations()[target_animation];
    if (command.is_used("--animation") && find_animation(file, command.get<std::string>("--animation")).ID != target.ID) {
        throw std::runtime_error("Object " + std::to_string(parent) + " (--parent) isn't part of the animation given with --animation");
    }

    // Right behind the original if it stays with the same parent
    const auto before = command.is_used("--before")
        ? parse_index(command.get<std::string>("--before"), file.objects().size(), "object", true)
        : parent == source_parent ? file.objects()[source_index].NextIndex : -1;

    auto data = file.extract_object(source_index);
    if (source_animation != target_animation) {
        check_child_animations(file, data, target);
        result["sequences"] = fit_sequences(file, data, source, target);
    }

    std::set<std::string> animated;
    for (const auto& sequence : data.Sequences) {
        for (const auto& p : sequence.InitParams) animated.insert(p.Name);
        for (const auto& p : sequence.Params) animated.insert(p.Param.Name);
    }

    assign_to_clone(data.Object.Type, file.is_3d(), data.InitParams, options.Assignments, animated);

    auto names = object_names(file, target);
    auto renamed = rename_entries(data, names, options.Name, "an object in this animation called", [](GUIObjectData& d) -> std::string& { return d.Object.Name; });

    const auto index = file.insert_object_tree(static_cast<u32>(parent), before, data).Index;
    result.update(entry_to_json(file.objects(), index));
    result["type"] = enum_to_string(data.Object.Type);
    result["animation"] = entry_to_json(file.animations(), static_cast<size_t>(target_animation));
    result["parent"] = file.find_parent_object(index);
    result["count"] = count_entries(data);
    result["renamed"] = std::move(renamed);
}

// ---------------------------------------------------------------------------------------------------------------------
// animation
// ---------------------------------------------------------------------------------------------------------------------

void clone_animation(GUIFile& file, const std::string& index_text, const CloneOptions& options, json& result) {
    const auto source_index = static_cast<u32>(parse_index(index_text, file.animations().size(), "animation"));
    auto data = file.extract_animation(source_index);
    if (!options.Name.empty()) {
        check_new_name(file.animations(), options.Name, "animation");
        data.Animation.Name = options.Name;
    } else {
        auto names = names_of(file.animations());
        data.Animation.Name = make_unique_name(names, data.Animation.Name);
    }

    data.Root.Object.Name = data.Animation.Name; // the game's files have no exception from this
    const auto index = file.insert_animation_tree(data).Index;
    const auto& anim = file.animations()[index];
    result.update(entry_to_json(file.animations(), index));
    result["rootObject"] = entry_to_json(file.objects(), anim.RootObjectIndex);
    result["count"] = anim.ObjectNum;
}

// ---------------------------------------------------------------------------------------------------------------------
// instance
// ---------------------------------------------------------------------------------------------------------------------

void clone_instance(GUIFile& file, const argparse::ArgumentParser& command, const std::string& index_text, const CloneOptions& options, json& result) {
    const auto source_index = static_cast<u32>(parse_index(index_text, file.instances().size(), "instance"));
    const auto source_parent = file.find_parent_instance(source_index);
    const auto parent = command.is_used("--parent")
        ? parse_index(command.get<std::string>("--parent"), file.instances().size(), "instance", true) : source_parent;
    const auto before = command.is_used("--before")
        ? parse_index(command.get<std::string>("--before"), file.instances().size(), "instance", true)
        : parent == source_parent ? file.instances()[source_index].NextIndex : -1;

    auto data = file.extract_instance(source_index);

    std::set<std::string> animated;
    for (const auto& [flow, param] : data.FlowParams) {
        animated.insert(param.Param.Name);
    }

    assign_to_clone(data.Instance.Type, file.is_3d(), data.InitParams, options.Assignments, animated);

    auto names = names_of(file.instances());
    auto renamed = rename_entries(data, names, options.Name, "an instance called", [](GUIInstanceData& d) -> std::string& { return d.Instance.Name; });

    const auto inserted = file.insert_instance_tree(parent, before, data);

    // Instances that refer to each other (list and cursor, ...) refer to the clones now if both were cloned
    struct Remap {
        size_t Instance;
        std::string Param;
    };

    std::vector<Remap> remaps;
    std::map<std::string, size_t> clones; // "instance:12." -> 12
    for (size_t i = 0; i < file.instances().size(); ++i) {
        if (std::ranges::any_of(inserted.Ids, [&](const auto& ids) { return ids.second == file.instances()[i].ID; })) {
            clones.emplace("instance:" + std::to_string(i) + ".", i);
        }
    }

    for_each_reference(file, [&](const GUIReference& reference) {
        const auto clone = clones.find(reference.Place.substr(0, reference.Place.find('.') + 1));
        if (reference.Target == GUIReference::Kind::Instance && clone != clones.end() && inserted.Ids.contains(static_cast<u32>(reference.Id)) &&
            !(clone->second == inserted.Index && is_assigned(options.Assignments, reference.Param))) {
            remaps.push_back({ clone->second, reference.Param });
        }
    });

    json remapped = json::array();
    for (const auto& [instance, name] : remaps) {
        auto& param = *file.find_init_param(file.instances()[instance], name);
        const auto old_id = param.Value32;
        param.Value32 = inserted.Ids.at(old_id);
        remapped.push_back({ { "target", "instance:" + std::to_string(instance) }, { "param", name }, { "old", old_id }, { "new", param.Value32 } });
    }

    result.update(entry_to_json(file.instances(), inserted.Index));
    result["type"] = enum_to_string(data.Instance.Type);
    result["parent"] = file.find_parent_instance(inserted.Index);
    result["count"] = count_entries(data);
    result["renamed"] = std::move(renamed);
    if (!remapped.empty()) {
        result["remappedReferences"] = std::move(remapped);
    }
}

int run_clone(const argparse::ArgumentParser& command) {
    check_save_arguments(command);

    const auto input = std::filesystem::path(command.get<std::string>("file"));
    const auto target = parse_target(command.get<std::string>("target"), { "object", "animation", "instance" });

    CloneOptions options;
    if (command.is_used("--name")) {
        options.Name = command.get<std::string>("--name");
        if (options.Name.empty()) {
            throw std::runtime_error("--name can't be empty");
        }
    }

    if (command.is_used("assignments")) {
        options.Assignments = parse_param_assignments(command.get<std::vector<std::string>>("assignments"));
    }

    if (target.Kind == "animation" && (command.is_used("--parent") || command.is_used("--before") || !options.Assignments.empty())) {
        throw std::runtime_error("An animation has no parent and no init params, only --name applies to it");
    }

    if (target.Kind != "object" && command.is_used("--animation")) {
        throw std::runtime_error("--animation is where the clone of an object goes, use AnimationId=<ID> for what an instance plays");
    }

    const auto file = load_gui_file(input);
    require_mhw(*file);

    json result = { { "kind", target.Kind }, { "source", target.Text } };
    const auto old_references = find_dangling_references(*file);
    if (target.Kind == "object") {
        clone_object(*file, command, target.Index, options, result);
    } else if (target.Kind == "animation") {
        clone_animation(*file, target.Index, options, result);
    } else {
        clone_instance(*file, command, target.Index, options, result);
    }

    add_warnings(result, new_dangling_references(old_references, *file));
    save_result(*file, command, input, result);
    print_json(result, command.get<bool>("--compact"));
    return 0;
}

} // namespace

Command make_clone_command() {
    auto parser = std::make_unique<argparse::ArgumentParser>("clone");
    parser->add_description(
        "Duplicates an object or instance with everything below it, or an animation, within a MHW .gui file and prints the index and "
        "ID of the clone. Init params, object sequences with their key frames, and what flows animate on instances are duplicated "
        "too. The clone is placed right behind the original unless --parent, --before or --animation say otherwise.\n"
        "  clone <file> object:12 [PosX=100 ...]\n"
        "  clone <file> object:12 --animation other   (its sequences are fitted to the ones of that animation)\n"
        "  clone <file> animation:3 --name window2\n"
        "  clone <file> instance:5 --name list2 [PosY=80 ...]");
    parser->add_argument("file").help("The .gui file");
    parser->add_argument("target").help("object:<index>, animation:<index> or instance:<index>");
    parser->add_argument("assignments").help("<param>=<value> for the init params of the clone (not of what is below it)")
        .nargs(argparse::nargs_pattern::any);
    parser->add_argument("--name").metavar("NAME").help("Name of the clone. Without it, and for everything below, a number is added if the name is taken");
    parser->add_argument("--parent").metavar("INDEX").help("Another parent, for objects also one of another animation. Instances: -1 for none");
    parser->add_argument("--animation").metavar("ID|NAME").help("Objects: place the clone below the root object of this animation");
    parser->add_argument("--before").metavar("INDEX").help("Place it in front of this child of the parent, -1 = as the last one");
    add_save_arguments(*parser);
    add_resource_arguments(*parser);
    add_output_arguments(*parser);

    return { std::move(parser), run_clone };
}

} // namespace cli
