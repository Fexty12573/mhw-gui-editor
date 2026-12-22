#include "pch.h"
#include "Commands.h"
#include "Structure.h"

#include <algorithm>
#include <functional>
#include <map>

namespace cli {

namespace {

const std::vector<std::string> KINDS = { "object", "animation", "instance", "texture", "resource", "general-resource", "flow" };

// The entry and everything below it
template<class T>
std::vector<u32> collect(const std::vector<T>& table, u32 index) {
    std::vector<u32> result = { index };
    const auto visit = [&](auto& self, s32 child) -> void {
        for (; child >= 0; child = table.at(child).NextIndex) {
            if (result.size() > table.size()) {
                throw std::runtime_error("The children of an entry form a loop (corrupt file)");
            }

            result.push_back(static_cast<u32>(child));
            self(self, table[child].ChildIndex);
        }
    };

    visit(visit, table.at(index).ChildIndex);
    return result;
}

template<class T>
json describe(const std::vector<T>& table, u32 index, const std::string& kind) {
    json result = { { "target", kind + ":" + std::to_string(index) }, { "id", table[index].ID } };
    if constexpr (requires { table[index].Name; }) {
        result["name"] = table[index].Name;
    }

    if constexpr (requires { table[index].Path; }) {
        result["path"] = table[index].Path;
    }

    if constexpr (requires { enum_to_string(table[index].Type); }) {
        result["type"] = enum_to_string(table[index].Type);
    }

    return result;
}

// Removes objects / instances with everything below them. `indices` are the ones before the call.
template<class T>
void erase_trees(const std::vector<T>& table, const std::set<u32>& indices, const std::string& kind, json& removed, const std::function<void(u32)>& erase) {
    std::map<u32, std::vector<u32>> trees;
    for (const auto index : indices) {
        trees[index] = collect(table, index);
    }

    // What is below another target goes with it
    for (const auto index : indices) {
        if (std::ranges::any_of(trees, [&](const auto& tree) { return tree.first != index && std::ranges::find(tree.second, index) != tree.second.end(); })) {
            trees.erase(index);
        }
    }

    for (const auto& [index, tree] : trees) {
        auto entry = describe(table, index, kind);
        if (tree.size() > 1) {
            auto& below = entry["below"] = json::array();
            for (const auto i : tree | std::views::drop(1)) {
                below.push_back(describe(table, i, kind));
            }
        }

        removed.push_back(std::move(entry));
    }

    // Every tree that is gone moves the indices of what follows
    std::vector<u32> gone;
    for (const auto& [index, tree] : trees) {
        erase(index - static_cast<u32>(std::ranges::count_if(gone, [&](u32 g) { return g < index; })));
        gone.insert(gone.end(), tree.begin(), tree.end());
    }
}

template<class T>
void erase_entries(std::vector<T>& table, const std::set<u32>& indices, const std::string& kind, json& removed, const std::function<void(u32)>& erase = {}) {
    for (const auto index : indices) {
        removed.push_back(describe(table, index, kind));
    }

    for (const auto index : std::views::reverse(indices)) {
        if (erase) {
            erase(index);
        } else {
            table.erase(table.begin() + index);
        }
    }
}

u32 count_process_flows(const GUIFile& file) {
    return static_cast<u32>(std::ranges::count_if(file.flows(), [](const GUIFlow& f) { return f.Type == FlowType::PROCESS; }));
}

int run_delete(const argparse::ArgumentParser& command) {
    check_save_arguments(command);

    std::vector<Target> parsed;
    for (const auto& text : command.get<std::vector<std::string>>("targets")) {
        parsed.push_back(parse_target(text, KINDS));
    }

    const auto input = std::filesystem::path(command.get<std::string>("file"));
    const auto file_ptr = load_gui_file(input);
    auto& file = *file_ptr;
    require_mhw(file);

    // Everything is checked before the first change, all indices are the ones of the file as it is now
    std::map<std::string, std::set<u32>> targets;
    const std::map<std::string, size_t> sizes = {
        { "object", file.objects().size() }, { "animation", file.animations().size() }, { "instance", file.instances().size() },
        { "texture", file.textures().size() }, { "resource", file.resources().size() },
        { "general-resource", file.general_resources().size() }, { "flow", file.flows().size() },
    };

    for (const auto& target : parsed) {
        targets[target.Kind].insert(static_cast<u32>(parse_index(target.Index, sizes.at(target.Kind), target.Kind.c_str())));
    }

    std::set<u32> objects;
    for (const auto index : targets["object"]) {
        const auto animation = file.find_object_animation(index);
        if (animation < 0) {
            throw std::runtime_error("Object " + std::to_string(index) + " doesn't belong to an animation (corrupt file?)");
        }

        if (file.animations()[animation].RootObjectIndex == index) {
            throw std::runtime_error("object:" + std::to_string(index) + " is the root of animation '" + file.animations()[animation].Name +
                "' and can only be deleted with it (animation:" + std::to_string(animation) + ")");
        }

        if (!targets["animation"].contains(static_cast<u32>(animation))) {
            objects.insert(index);
        }
    }

    std::set<std::string> start_flows; // names of deleted flows that others continue with
    for (const auto index : targets["flow"]) {
        const auto& flow = file.flows()[index];
        if (flow.Type != FlowType::PROCESS) {
            throw std::runtime_error("flow:" + std::to_string(index) + " '" + flow.Name + "' is a " + enum_to_string(flow.Type) +
                " flow, every file has one of those. Only PROCESS flows can be deleted");
        }

        const bool followed = std::ranges::any_of(file.flows(), [&](const GUIFlow& f) { return f.Type == FlowType::START && f.FlowProcessIndex == index; }) ||
            std::ranges::any_of(file.flow_processes(), [&](const GUIFlowProcess& p) { return p.FlowIndex == index; });
        if (followed) {
            start_flows.insert(flow.Name);
        }
    }

    const auto old_references = find_dangling_references(file);
    const auto start_instance = file.get_start_instance_index() < file.instances().size() ? file.instances()[file.get_start_instance_index()].ID : 0;
    const bool had_instances = !file.instances().empty();

    json removed = json::array();
    erase_trees(file.objects(), objects, "object", removed, [&](u32 i) { file.erase_object_tree(i); });
    erase_entries(file.animations(), targets["animation"], "animation", removed, [&](u32 i) { file.erase_animation_tree(i); });
    erase_trees(file.instances(), targets["instance"], "instance", removed, [&](u32 i) { file.erase_instance_tree(i); });

    // The files of the game have both or neither
    const auto flows_left = count_process_flows(file) - targets["flow"].size();
    if (file.instances().empty() && had_instances && flows_left > 0) {
        throw std::runtime_error("This would delete all instances, a file with PROCESS flows needs one (a cGUIInstNull is enough)");
    }

    if (!file.instances().empty() && flows_left == 0 && !targets["flow"].empty()) {
        throw std::runtime_error("This would delete all PROCESS flows, a file with instances needs one");
    }

    erase_entries(file.flows(), targets["flow"], "flow", removed, [&](u32 i) { file.erase_process_flow(i); });
    erase_entries(file.textures(), targets["texture"], "texture", removed);
    erase_entries(file.resources(), targets["resource"], "resource", removed);
    erase_entries(file.general_resources(), targets["general-resource"], "general-resource", removed);

    auto warnings = new_dangling_references(old_references, file);
    for (const auto& name : start_flows) {
        warnings.push_back("The flow '" + name + "' was the one that another flow leads to, that one leads nowhere now");
    }

    json result = { { "removed", std::move(removed) } };
    if (const auto start = file.get_start_instance_index(); start < file.instances().size() && file.instances()[start].ID != start_instance) {
        result["startInstance"] = entry_to_json(file.instances(), start); // the old one was deleted
    }

    add_warnings(result, warnings);
    save_result(file, command, input, result);
    print_json(result, command.get<bool>("--compact"));
    return 0;
}

} // namespace

Command make_delete_command() {
    auto parser = std::make_unique<argparse::ArgumentParser>("delete");
    parser->add_description(
        "Deletes parts of a MHW .gui file: object:<index> and instance:<index> with everything below them, animation:<index> with its "
        "objects, texture:<index>, resource:<index>, general-resource:<index> and flow:<index>. All indices are the ones before the "
        "call (the indices of what follows change). References that lead nowhere afterwards are left as they are and "
        "reported as warnings. The root object of an animation and the START / END flows can't be deleted, nor the last instance or "
        "PROCESS flow while the file has the other.");
    parser->add_argument("file").help("The .gui file");
    parser->add_argument("targets").help("What to delete, e.g. object:12 texture:3").nargs(argparse::nargs_pattern::at_least_one);
    add_save_arguments(*parser);
    add_resource_arguments(*parser);
    add_output_arguments(*parser);

    return { std::move(parser), run_delete };
}

} // namespace cli
