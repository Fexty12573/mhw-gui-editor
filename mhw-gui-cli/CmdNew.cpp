#include "pch.h"
#include "Commands.h"
#include "Structure.h"

#include "GUIParamTemplates.h"

#include <sstream>

namespace cli {

namespace {

// "1920x1080", the values are stored as integers
std::pair<u32, u32> parse_view_size(const std::string& text) {
    const auto [width, height] = parse_pair(text, 'x', "size");
    const auto valid = [](double v) { return v >= 1 && v <= 65535 && v == std::floor(v); };
    if (!valid(width) || !valid(height)) {
        throw std::runtime_error("Invalid size '" + text + "', expected two whole numbers from 1 to 65535, e.g. 1920x1080");
    }

    return { static_cast<u32>(width), static_cast<u32>(height) };
}

json view_size_to_json(const GUIFile& file) {
    return { file.get_width(), file.get_height() };
}

// ---------------------------------------------------------------------------------------------------------------------
// new
// ---------------------------------------------------------------------------------------------------------------------

int run_new(const argparse::ArgumentParser& command) {
    check_save_arguments(command);

    const auto [width, height] = parse_view_size(command.get<std::string>("--size"));
    const auto file = GUIFile::create(width, height, command.get<bool>("--3d"));

    json flows = json::array();
    std::istringstream names(command.get<std::string>("--flows"));
    for (std::string name; std::getline(names, name, ',');) {
        flows.push_back(entry_to_json(file->flows(), add_flow(*file, name, {}, "")));
    }

    if (flows.empty()) {
        throw std::runtime_error("--flows needs at least one name, instances only run in PROCESS flows");
    }

    const auto animation = add_animation(*file, command.get<std::string>("--animation"), {});

    // The usual root: an instance that does nothing but hold the others
    GUIInstanceData root{};
    root.Instance.ID = 2;
    root.Instance.Name = "null_all";
    root.Instance.Type = ObjectType::cGUIInstNull;
    root.Instance.ExtendDataOffset = -1;
    root.InitParams = make_init_params(root.Instance.Type, file->is_3d());
    const auto instance = file->insert_instance_tree(-1, -1, root).Index;

    json result = {
        { "viewSize", view_size_to_json(*file) },
        { "is3D", file->is_3d() },
        { "animation", entry_to_json(file->animations(), animation) },
        { "rootObject", entry_to_json(file->objects(), file->animations()[animation].RootObjectIndex) },
        { "startInstance", entry_to_json(file->instances(), instance) },
        { "flows", std::move(flows) },
    };

    save_result(*file, command, {}, result);
    print_json(result, command.get<bool>("--compact"));
    return 0;
}

// ---------------------------------------------------------------------------------------------------------------------
// header
// ---------------------------------------------------------------------------------------------------------------------

int run_header(const argparse::ArgumentParser& command) {
    check_save_arguments(command);

    const auto input = std::filesystem::path(command.get<std::string>("file"));
    const auto file = load_gui_file(input);
    require_mhw(*file);

    json changes = json::array();
    if (command.is_used("--size")) {
        auto old = view_size_to_json(*file);
        const auto [width, height] = parse_view_size(command.get<std::string>("--size"));
        file->set_view_size(width, height);
        changes.push_back({ { "target", "header" }, { "param", "viewSize" }, { "old", std::move(old) }, { "new", view_size_to_json(*file) } });
    }

    if (command.is_used("--start-instance")) {
        const auto start = [&]() {
            const auto index = file->get_start_instance_index();
            return index < file->instances().size() ? entry_to_json(file->instances(), index) : json(nullptr);
        };

        auto old = start();
        const auto& instance = find_instance(*file, command.get<std::string>("--start-instance"));
        file->set_start_instance(static_cast<u32>(&instance - file->instances().data()));
        changes.push_back({ { "target", "header" }, { "param", "startInstance" }, { "old", std::move(old) }, { "new", start() } });
    }

    if (changes.empty()) {
        throw std::runtime_error("Nothing to change, use --size and / or --start-instance");
    }

    json result = { { "changes", std::move(changes) } };
    save_result(*file, command, input, result);
    print_json(result, command.get<bool>("--compact"));
    return 0;
}

} // namespace

Command make_new_command() {
    auto parser = std::make_unique<argparse::ArgumentParser>("new");
    parser->add_description(
        "Creates a MHW .gui file with the least that a file needs: the flows Start, End and main, an animation with its root object "
        "and an instance (null_all) as the root of the instances. Nothing is visible yet: add objects to the animation and an "
        "instance that plays it, see the add command. An existing file is overwritten.");
    add_save_arguments(*parser);
    parser->add_argument("--size").metavar("WxH").help("View size, the coordinates that instances are placed in")
        .default_value(std::string("1920x1080"));
    parser->add_argument("--animation").metavar("NAME").help("Name of the animation (and its root object)").default_value(std::string("main"));
    parser->add_argument("--flows").metavar("NAMES").help("PROCESS flows, comma separated. The game's files have main or in,main,out")
        .default_value(std::string("main"));
    parser->add_argument("--3d").help("A file for GUIs in the 3D world: rotations around 3 axes, billboards, no masks").flag();
    add_resource_arguments(*parser);
    add_output_arguments(*parser);

    return { std::move(parser), run_new };
}

Command make_header_command() {
    auto parser = std::make_unique<argparse::ArgumentParser>("header");
    parser->add_description("Changes the view size and / or the start instance of a .gui file.");
    parser->add_argument("file").help("The .gui file");
    add_save_arguments(*parser);
    parser->add_argument("--size").metavar("WxH").help("View size, e.g. 1920x1080. Nothing is moved or scaled");
    parser->add_argument("--start-instance").metavar("INDEX|NAME").help("The root of the instances, one without a parent");
    add_resource_arguments(*parser);
    add_output_arguments(*parser);

    return { std::move(parser), run_header };
}

} // namespace cli
