#include "pch.h"
#include "Commands.h"
#include "Json.h"
#include "Structure.h"
#include "TextureFile.h"
#include "Values.h"

#include "GUIParamTemplates.h"

#include <algorithm>
#include <map>

namespace cli {

namespace {

// Options that only some kinds have. Unknown combinations are refused instead of ignored.
const std::map<std::string, std::vector<const char*>> KIND_OPTIONS = {
    { "object", { "--type", "--name", "--id", "--parent", "--animation", "--before", "--child-animation", "--resource", "--quad" } },
    { "animation", { "--name", "--id" } },
    { "instance", { "--type", "--name", "--id", "--parent", "--before", "--animation", "--flows" } },
    { "texture", { "--path", "--name", "--id", "--size", "--fit-textures", "--render-target" } },
    { "resource", { "--path", "--id" } },
    { "general-resource", { "--path", "--id", "--type" } },
    { "flow", { "--name", "--id", "--end", "--end-param" } },
};

void check_options(const argparse::ArgumentParser& command, const std::string& kind) {
    const auto it = KIND_OPTIONS.find(kind);
    if (it == KIND_OPTIONS.end()) {
        std::string kinds;
        for (const auto& [name, options] : KIND_OPTIONS) {
            kinds += (kinds.empty() ? "" : ", ") + name;
        }

        throw std::runtime_error("Can't add a '" + kind + "', the kinds are: " + kinds);
    }

    for (const auto& [other, options] : KIND_OPTIONS) {
        for (const auto option : options) {
            const bool known = std::ranges::any_of(it->second, [&](const char* o) { return std::string_view(o) == option; });
            if (!known && command.is_used(option)) {
                std::string names;
                for (const auto name : it->second) {
                    names += (names.empty() ? "" : ", ") + std::string(name);
                }

                throw std::runtime_error(std::string(option) + " doesn't apply to " + kind + ", its options are: " + names);
            }
        }
    }

    if (kind != "object" && kind != "instance" && command.is_used("assignments")) {
        throw std::runtime_error("Only objects and instances have init params to assign, not a " + kind);
    }
}

std::string text_of(const argparse::ArgumentParser& command, const char* option) {
    return command.is_used(option) ? command.get<std::string>(option) : std::string();
}

std::optional<u32> id_of(const argparse::ArgumentParser& command) {
    return command.is_used("--id") ? std::optional(parse_id(command.get<std::string>("--id"))) : std::nullopt;
}

std::vector<ParamAssignment> assignments_of(const argparse::ArgumentParser& command) {
    return parse_param_assignments(command.is_used("assignments") ? command.get<std::vector<std::string>>("assignments") : std::vector<std::string>{});
}

// The files of the game separate folders with backslashes and leave out the extension
std::string parse_path(const argparse::ArgumentParser& command, const char* example) {
    auto path = text_of(command, "--path");
    std::ranges::replace(path, '/', '\\');
    if (path.empty() || path.ends_with('\\')) {
        throw std::runtime_error(std::string("--path is needed: the path below nativePC / chunk without extension, e.g. ") + example);
    }

    const auto name = path.substr(path.rfind('\\') + 1);
    if (path.contains(':') || path.starts_with('\\')) {
        throw std::runtime_error("The path '" + path + "' has to be relative to nativePC / chunk, e.g. " + example);
    }

    if (const auto dot = name.rfind('.'); dot != std::string::npos) {
        throw std::runtime_error("The path '" + path + "' has to be without the extension (" + name.substr(dot) + "), e.g. " + example);
    }

    return path;
}

void warn_about_missing(std::vector<std::string>& warnings, const std::vector<DanglingReference>& before, const GUIFile& file, const std::string& entry) {
    for (auto& text : new_dangling_references(before, file, entry)) {
        warnings.push_back(std::move(text));
    }
}

// What the new entry ended up with, so that nobody has to look up the defaults
json params_to_json(const std::vector<GUIInitParam>& params) {
    json result = json::object();
    for (const auto& p : params) {
        result[p.Name] = init_param_value_to_json(p);
    }

    return result;
}

// ---------------------------------------------------------------------------------------------------------------------
// object
// ---------------------------------------------------------------------------------------------------------------------

struct Quad {
    float X0, Y0, X1, Y1; // position of the corners in the object
    float U0, V0, U1, V1; // texels
};

Quad parse_quad(const std::string& text) {
    const auto n = parse_floats(text, "--quad " + text);
    if (n.size() != 8) {
        throw std::runtime_error("--quad " + text + ": expected 8 comma separated numbers: left,top,right,bottom of the quad, then "
            "left,top,right,bottom of the texture in texels");
    }

    return { n[0], n[1], n[2], n[3], n[4], n[5], n[6], n[7] };
}

// The extend data of a cGUIObjTextureSet: the vertices of its quads as one triangle strip and once more their corners
void set_quads(GUIObjectData& data, const std::vector<Quad>& quads, const GUITexture* texture, bool is_3d) {
    const float width = texture && texture->Width > 0 ? texture->Width : 1.0f;
    const float height = texture && texture->Height > 0 ? texture->Height : 1.0f;

    const auto add_vertex = [&](float x, float y, float u, float v, float corner_u, float corner_v) {
        data.Vertices.push_back({ { x, is_3d ? -y : y, 0.0f, 0.0f } });
        data.Vertices.push_back({ { u / width, v / height, corner_u, corner_v } });
    };

    const auto repeat_vertex = [&](size_t vertex) {
        const auto position = data.Vertices[vertex * 2];
        const auto uv = data.Vertices[vertex * 2 + 1];
        data.Vertices.push_back(position);
        data.Vertices.push_back(uv);
    };

    auto& extend = data.Object.ExtendData;
    extend.TextureSet.DataNum = static_cast<u32>(quads.size());
    extend.TextureSet.Data[0] = quads.front().X0;
    extend.TextureSet.Data[1] = quads.front().Y0;

    for (size_t i = 0; i < quads.size(); ++i) {
        const auto& q = quads[i];
        if (i > 0) {
            // Two degenerate vertices between the quads: the last one again and the next one in advance
            repeat_vertex(data.Vertices.size() / 2 - 1);
        }

        // Half a texel is left out at every edge, whatever direction the texture has in the quad
        const float du = q.U1 >= q.U0 ? 0.5f : -0.5f;
        const float dv = q.V1 >= q.V0 ? 0.5f : -0.5f;
        const float u0 = q.U0 + du, u1 = q.U1 - du, v0 = q.V0 + dv, v1 = q.V1 - dv;
        if (i > 0) {
            add_vertex(q.X0, q.Y0, u0, v0, 0.0f, 0.0f);
        }

        add_vertex(q.X0, q.Y0, u0, v0, 0.0f, 0.0f);
        add_vertex(q.X1, q.Y0, u1, v0, 1.0f, 0.0f);
        add_vertex(q.X0, q.Y1, u0, v1, 0.0f, 1.0f);
        add_vertex(q.X1, q.Y1, u1, v1, 1.0f, 1.0f);

        // Right and bottom, then left and top of the next one
        const bool last = i + 1 == quads.size();
        extend.UVs.push_back({ q.X1, q.Y1, last ? 0.0f : quads[i + 1].X0, last ? 0.0f : quads[i + 1].Y0 });
    }
}

const GUITexture* find_texture(const GUIFile& file, std::vector<GUIInitParam>& params) {
    const auto param = find_param(params, "Texture");
    const auto it = std::ranges::find_if(file.textures(), [&](const GUITexture& t) { return param && t.ID == param->Value32; });
    return it == file.textures().end() ? nullptr : &*it;
}

void add_object(GUIFile& file, const argparse::ArgumentParser& command, json& result, std::vector<std::string>& warnings) {
    const auto type = parse_type(text_of(command, "--type"), "cGUIObj");
    const auto assignments = assignments_of(command);

    s32 parent = -1;
    if (command.is_used("--parent")) {
        parent = parse_index(command.get<std::string>("--parent"), file.objects().size(), "object");
    } else if (command.is_used("--animation")) {
        parent = static_cast<s32>(find_animation(file, command.get<std::string>("--animation")).RootObjectIndex);
    } else {
        throw std::runtime_error("Say where to add the object: --parent <object index> or --animation <ID|name> (below its root object)");
    }

    const auto animation_index = file.find_object_animation(static_cast<u32>(parent));
    if (animation_index < 0) {
        throw std::runtime_error("Object " + std::to_string(parent) + " doesn't belong to an animation (corrupt file?)");
    }

    if (command.is_used("--parent") && command.is_used("--animation") &&
        find_animation(file, command.get<std::string>("--animation")).ID != file.animations()[animation_index].ID) {
        throw std::runtime_error("Object " + std::to_string(parent) + " (--parent) isn't part of the animation given with --animation");
    }

    const auto anim = file.animations()[animation_index];
    const auto before = command.is_used("--before")
        ? parse_index(command.get<std::string>("--before"), file.objects().size(), "object", true) : -1;

    GUIObjectData data{};
    data.Object.Type = type;
    data.Object.Name = text_of(command, "--name");
    data.Object.ExtendDataOffset = -1;
    if (data.Object.Name.empty()) {
        throw std::runtime_error("A new object needs a name (--name)");
    }

    if (object_names(file, anim).contains(data.Object.Name)) {
        throw std::runtime_error("Animation '" + anim.Name + "' already has an object '" + data.Object.Name + "', names have to be unique");
    }

    const auto first_object = file.objects().begin() + anim.RootObjectIndex;
    data.Object.ID = pick_new_id(std::vector<GUIObject>(first_object, first_object + anim.ObjectNum), id_of(command), "object of the animation");

    data.InitParams = make_init_params(type, file.is_3d());
    assign_params(type, file.is_3d(), data.InitParams, assignments);

    // Objects do what their init params say in every sequence until they are animated
    data.Sequences.resize(anim.SequenceNum);

    json derived = json::object();
    const auto texture = find_texture(file, data.InitParams);
    if (type == ObjectType::cGUIObjTexture && texture) {
        // The whole texture in its size, that is what one usually wants to begin with
        const auto rect = find_param(data.InitParams, "mTextureRect");
        const auto size = find_param(data.InitParams, "Size");
        if (rect && !is_assigned(assignments, "mTextureRect")) {
            rect->ValueVector = { 0.0f, 0.0f, static_cast<float>(texture->Width), static_cast<float>(texture->Height) };
            derived["mTextureRect"] = init_param_value_to_json(*rect);
        }

        if (rect && size && !is_assigned(assignments, "Size")) {
            const auto& r = rect->ValueVector;
            size->ValueVector = { std::abs(r.z - r.x), std::abs(r.w - r.y), 0.0f, 0.0f };
            derived["Size"] = init_param_value_to_json(*size);
        }
    }

    // Extend data
    const auto quads = command.get<std::vector<std::string>>("--quad");
    if (type == ObjectType::cGUIObjTextureSet) {
        if (quads.empty()) {
            throw std::runtime_error("A cGUIObjTextureSet needs at least one --quad left,top,right,bottom,texLeft,texTop,texRight,texBottom");
        }

        if (!texture) {
            throw std::runtime_error("A cGUIObjTextureSet needs a texture (Texture=<ID>), the vertices depend on its size");
        }

        std::vector<Quad> parsed;
        for (const auto& text : quads) {
            parsed.push_back(parse_quad(text));
        }

        data.Object.ExtendDataOffset = 0; // "has extend data", the writer sets the real one
        set_quads(data, parsed, texture, file.is_3d());
    } else if (!quads.empty()) {
        throw std::runtime_error("Only a cGUIObjTextureSet has quads (--quad)");
    }

    if (type == ObjectType::cGUIObjChildAnimationRoot) {
        if (!command.is_used("--child-animation")) {
            throw std::runtime_error("A cGUIObjChildAnimationRoot needs --child-animation <ID|name>, the animation that it shows");
        }

        const auto child_text = command.get<std::string>("--child-animation");
        auto& extend = data.Object.ExtendData.ChildAnimationRoot;
        data.Object.ExtendDataOffset = 0;
        if (command.is_used("--resource")) {
            extend.GUIResourceId = static_cast<s32>(parse_id(command.get<std::string>("--resource")));
            extend.AnimationId = static_cast<s32>(parse_id(child_text)); // of a file that isn't loaded here, only the ID works
        } else {
            const auto& child = find_animation(file, child_text);
            if (animation_contains(file, child.ID, anim.ID)) {
                throw std::runtime_error("Animation '" + child.Name + "' can't be a child of '" + anim.Name + "', it would contain itself");
            }

            extend.GUIResourceId = -1;
            extend.AnimationId = static_cast<s32>(child.ID);

            const auto sequence = find_param(data.InitParams, "ChildSequenceId");
            const auto first = file.sequences().begin() + child.SequenceIndex;
            const bool exists = sequence && std::any_of(first, first + child.SequenceNum, [&](const GUISequence& s) { return s.ID == sequence->Value32; });
            if (sequence && !exists && child.SequenceNum > 0) {
                if (is_assigned(assignments, "ChildSequenceId")) {
                    warnings.push_back("ChildSequenceId: animation '" + child.Name + "' has no sequence with the ID " + std::to_string(static_cast<s32>(sequence->Value32)));
                } else {
                    sequence->Value32 = first->ID;
                    derived["ChildSequenceId"] = first->ID;
                }
            }
        }
    } else if (command.is_used("--child-animation") || command.is_used("--resource")) {
        throw std::runtime_error("Only a cGUIObjChildAnimationRoot has a child animation (--child-animation, --resource)");
    }

    // The types that have children in the files of the game
    const auto parent_type = file.objects()[parent].Type;
    switch (parent_type) {
    case ObjectType::cGUIObjRoot:
    case ObjectType::cGUIObjNull:
    case ObjectType::cGUIObjColorAdjust:
    case ObjectType::cGUIObjTexture:
    case ObjectType::cGUIObjTextureSet:
    case ObjectType::cGUIObjMessage:
    case ObjectType::cGUIObjPolygon:
    case ObjectType::cGUIObjMaterial:
    case ObjectType::cGUIObjScissorMask:
        break;
    default:
        warnings.push_back(std::string("No ") + enum_to_string(parent_type) + " has children in the files of the game, the parent might not work");
        break;
    }

    const auto old_references = find_dangling_references(file);
    const auto index = file.insert_object_tree(static_cast<u32>(parent), before, data).Index;
    warn_about_missing(warnings, old_references, file, "object:" + std::to_string(index));

    result.update(entry_to_json(file.objects(), index));
    result["type"] = enum_to_string(type);
    result["animation"] = entry_to_json(file.animations(), static_cast<size_t>(animation_index));
    result["parent"] = file.find_parent_object(index);
    if (!derived.empty()) {
        result["derived"] = std::move(derived);
    }

    result["params"] = params_to_json(data.InitParams);
}

// ---------------------------------------------------------------------------------------------------------------------
// instance
// ---------------------------------------------------------------------------------------------------------------------

void add_instance(GUIFile& file, const argparse::ArgumentParser& command, json& result, std::vector<std::string>& warnings) {
    const auto type = parse_type(text_of(command, "--type"), "cGUIInst");
    const auto assignments = assignments_of(command);

    std::vector<const GUIFlow*> flows;
    for (const auto& flow : file.flows()) {
        if (flow.Type == FlowType::PROCESS) {
            flows.push_back(&flow);
        }
    }

    if (flows.empty()) {
        throw std::runtime_error("The file has no PROCESS flow, instances need one. Add it first: add <file> flow --name main");
    }

    auto parent = file.instances().empty() ? -1 : static_cast<s32>(file.get_start_instance_index());
    if (command.is_used("--parent")) {
        parent = parse_index(command.get<std::string>("--parent"), file.instances().size(), "instance", true);
    }

    const auto before = command.is_used("--before")
        ? parse_index(command.get<std::string>("--before"), file.instances().size(), "instance", true) : -1;

    GUIInstanceData data{};
    data.Instance.Type = type;
    data.Instance.Name = text_of(command, "--name");
    data.Instance.ExtendDataOffset = -1;
    check_new_name(file.instances(), data.Instance.Name, "instance");
    if (const auto id = id_of(command)) {
        data.Instance.ID = pick_new_id(file.instances(), id, "instance");
    }

    data.InitParams = make_init_params(type, file.is_3d());
    assign_params(type, file.is_3d(), data.InitParams, assignments);

    json derived = json::object();
    const auto animation = find_param(data.InitParams, "AnimationId");
    if (command.is_used("--animation")) {
        if (!animation) {
            throw std::runtime_error(std::string("A ") + enum_to_string(type) + " doesn't play an animation (--animation)");
        }

        if (is_assigned(assignments, "AnimationId")) {
            throw std::runtime_error("Use either --animation or AnimationId=");
        }

        if (is_assigned(assignments, "ResourceId")) {
            throw std::runtime_error("--animation is for animations of this file, use AnimationId=<ID> for the one of a resource (ResourceId)");
        }

        const auto& anim = find_animation(file, command.get<std::string>("--animation"));
        animation->Value32 = anim.ID;
        derived["AnimationId"] = anim.ID;

        const auto sequence = find_param(data.InitParams, "SequenceId");
        const auto first = file.sequences().begin() + anim.SequenceIndex;
        if (sequence && !is_assigned(assignments, "SequenceId") && anim.SequenceNum > 0 &&
            std::none_of(first, first + anim.SequenceNum, [&](const GUISequence& s) { return s.ID == sequence->Value32; })) {
            sequence->Value32 = first->ID;
            derived["SequenceId"] = first->ID;
        }
    } else if (animation && animation->Value32 == UINT32_MAX) {
        warnings.push_back("The instance has no animation to play, use --animation <ID|name> or AnimationId=<ID>");
    }

    if (command.is_used("--flows")) {
        std::set<std::string> names;
        std::istringstream list(command.get<std::string>("--flows"));
        for (std::string name; std::getline(list, name, ',');) {
            names.insert(name);
        }

        std::string known;
        for (const auto flow : flows) {
            data.FlowExecution[flow->ID] = names.erase(flow->Name) > 0;
            known += (known.empty() ? "" : ", ") + flow->Name;
        }

        if (!names.empty()) {
            throw std::runtime_error("There is no PROCESS flow '" + *names.begin() + "', the file has: " + known);
        }
    }

    const auto old_references = find_dangling_references(file);
    const auto index = file.insert_instance_tree(parent, before, data).Index;
    warn_about_missing(warnings, old_references, file, "instance:" + std::to_string(index));

    result.update(entry_to_json(file.instances(), index));
    result["type"] = enum_to_string(type);
    result["parent"] = parent;

    json runs = json::array();
    const auto execution = file.extract_instance(index, false).FlowExecution;
    for (const auto& flow : file.flows()) {
        if (const auto it = execution.find(flow.ID); it != execution.end() && it->second) {
            runs.push_back(flow.Name);
        }
    }

    result["runsInFlows"] = std::move(runs);
    if (!derived.empty()) {
        result["derived"] = std::move(derived);
    }

    result["params"] = params_to_json(data.InitParams);
}

// ---------------------------------------------------------------------------------------------------------------------
// tables
// ---------------------------------------------------------------------------------------------------------------------

void add_texture(GUIFile& file, const argparse::ArgumentParser& command, json& result) {
    GUITexture texture{};
    texture.Path = parse_path(command, "ui/road/coin");
    texture.Name = command.is_used("--name") ? command.get<std::string>("--name") : texture.Path.substr(texture.Path.rfind('\\') + 1);
    check_new_name(file.textures(), texture.Name, "texture");
    texture.ID = pick_new_id(file.textures(), id_of(command), "texture");
    texture.Meta.RenderTargetType = command.get<bool>("--render-target") ? 1 : 0;
    texture.Clamp[2] = texture.Clamp[3] = 1.0f; // 0, 0, 1, 1

    const bool fit = command.get<bool>("--fit-textures");
    if (fit == command.is_used("--size")) {
        throw std::runtime_error("The entry needs the size of the texture: either --size <width>x<height> or --fit-textures, which reads "
            "it from the file");
    }

    if (fit) {
        std::unique_ptr<OffscreenRenderer> gfx;
        const auto [width, height] = texture_file_size(file, texture, get_settings(command), gfx, "texture '" + texture.Path + "'");
        texture.Width = static_cast<u16>(width);
        texture.Height = static_cast<u16>(height);
    } else {
        const auto text = command.get<std::string>("--size");
        const auto [width, height] = parse_pair(text, 'x', "size");
        const auto valid = [](double v) { return v >= 1 && v <= UINT16_MAX && v == std::floor(v); };
        if (!valid(width) || !valid(height)) {
            throw std::runtime_error("Invalid size '" + text + "', expected two whole numbers from 1 to 65535, e.g. 512x256");
        }

        texture.Width = static_cast<u16>(width);
        texture.Height = static_cast<u16>(height);
    }

    texture.InvSize = { 1.0f / texture.Width, 1.0f / texture.Height };
    file.textures().push_back(std::move(texture));

    result.update(entry_to_json(file.textures(), file.textures().size() - 1));
    result["path"] = file.textures().back().Path;
    result["size"] = { file.textures().back().Width, file.textures().back().Height };
}

template<class T>
void check_new_path(const std::vector<T>& table, const std::string& path, const char* what) {
    const auto it = std::ranges::find_if(table, [&](const T& r) { return r.Path == path; });
    if (it != table.end()) {
        throw std::runtime_error("The file already has the " + std::string(what) + " '" + path + "', its ID is " + std::to_string(it->ID));
    }
}

void add_resource(GUIFile& file, const argparse::ArgumentParser& command, json& result) {
    GUIResource resource{};
    resource.Path = parse_path(command, "ui/common/common_parts");
    check_new_path(file.resources(), resource.Path, "resource");
    resource.ID = pick_new_id(file.resources(), id_of(command), "resource");
    file.resources().push_back(resource);

    result["index"] = file.resources().size() - 1;
    result["id"] = resource.ID;
    result["path"] = resource.Path;
}

void add_general_resource(GUIFile& file, const argparse::ArgumentParser& command, json& result) {
    GUIGeneralResource resource{};
    resource.Path = parse_path(command, "ui/effect/epv/ui_cursor");
    check_new_path(file.general_resources(), resource.Path, "general resource");
    resource.ID = pick_new_id(file.general_resources(), id_of(command), "general resource");
    resource.Type = ObjectType::rEffectAsset;
    if (command.is_used("--type") && command.get<std::string>("--type") != enum_to_string(resource.Type)) {
        throw std::runtime_error("Unknown type '" + command.get<std::string>("--type") + "', the only known one is " + enum_to_string(resource.Type));
    }

    file.general_resources().push_back(resource);

    result["index"] = file.general_resources().size() - 1;
    result["id"] = resource.ID;
    result["type"] = enum_to_string(resource.Type);
    result["path"] = resource.Path;
}

int run_add(const argparse::ArgumentParser& command) {
    const auto kind = command.get<std::string>("kind");
    check_options(command, kind);
    check_save_arguments(command);

    const auto input = std::filesystem::path(command.get<std::string>("file"));
    const auto file = load_gui_file(input);
    require_mhw(*file);

    json result = { { "kind", kind } };
    std::vector<std::string> warnings;
    if (kind == "object") {
        add_object(*file, command, result, warnings);
    } else if (kind == "instance") {
        add_instance(*file, command, result, warnings);
    } else if (kind == "animation") {
        const auto index = add_animation(*file, text_of(command, "--name"), id_of(command));
        result.update(entry_to_json(file->animations(), index));
        result["rootObject"] = entry_to_json(file->objects(), file->animations()[index].RootObjectIndex);
        result["sequences"] = json::array({ entry_to_json(file->sequences(), file->animations()[index].SequenceIndex) });
    } else if (kind == "texture") {
        add_texture(*file, command, result);
    } else if (kind == "resource") {
        add_resource(*file, command, result);
    } else if (kind == "general-resource") {
        add_general_resource(*file, command, result);
    } else {
        const auto old_references = find_dangling_references(*file);
        const auto index = add_flow(*file, text_of(command, "--name"), id_of(command), text_of(command, "--end"),
            command.is_used("--end-param") ? std::optional(parse_id(command.get<std::string>("--end-param"))) : std::nullopt);
        result.update(entry_to_json(file->flows(), index));
        result["flowProcess"] = file->flows()[index].FlowProcessIndex;
        for (auto& text : new_dangling_references(old_references, *file)) {
            warnings.push_back(std::move(text)); // --end-param
        }

        result["endCondition"] = enum_to_string(file->flow_processes()[file->flows()[index].FlowProcessIndex].EndCondition);
    }

    add_warnings(result, warnings);
    save_result(*file, command, input, result);
    print_json(result, command.get<bool>("--compact"));
    return 0;
}

} // namespace

Command make_add_command() {
    auto parser = std::make_unique<argparse::ArgumentParser>("add");
    parser->add_description(
        "Adds something to a MHW .gui file and prints its index and ID. New objects and instances have the init params that their "
        "type has in the game's files with default values, assignments (<param>=<value> like in the set command) change them.\n"
        "  add <file> object    --type cGUIObjTexture --name x (--parent INDEX | --animation ID|NAME) [--before INDEX] [PosX=10 ...]\n"
        "  add <file> animation --name x\n"
        "  add <file> instance  --type cGUIInstAnimation --name x --animation ID|NAME [--parent INDEX] [--before INDEX] [PosX=10 ...]\n"
        "  add <file> texture   --path ui/road/coin (--size WxH | --fit-textures) [--name x]\n"
        "  add <file> resource | general-resource  --path ui/...\n"
        "  add <file> flow      --name x [--end CONDITION [--end-param N]]\n"
        "The assignments have to be the last arguments or follow the kind directly.");
    parser->add_argument("file").help("The .gui file");
    parser->add_argument("kind").help("object, animation, instance, texture, resource, general-resource or flow");
    parser->add_argument("assignments").help("<param>=<value> for the init params of the new object or instance").nargs(argparse::nargs_pattern::any);
    parser->add_argument("--type").metavar("TYPE").help("Object or instance type, an unknown one prints the list");
    parser->add_argument("--name").metavar("NAME").help("Has to be unique. Textures: the last part of the path if not given");
    parser->add_argument("--id").metavar("ID").help("ID instead of the next free one");
    parser->add_argument("--parent").metavar("INDEX")
        .help("Parent object / instance. Instances: the start instance if not given, -1 for one without a parent");
    parser->add_argument("--before").metavar("INDEX").help("Place it in front of this child of the parent instead of at the end");
    parser->add_argument("--animation").metavar("ID|NAME")
        .help("Objects: add to the root object of this animation. Instances: the animation to play");
    parser->add_argument("--child-animation").metavar("ID|NAME").help("cGUIObjChildAnimationRoot: the animation to show");
    parser->add_argument("--resource").metavar("ID").help("cGUIObjChildAnimationRoot: the child animation is the one of this resource (another .gui file)");
    // remaining() lets the values start with a minus, nargs(1) makes it take only one
    parser->add_argument("--quad").metavar("X0,Y0,X1,Y1,U0,V0,U1,V1")
        .help("cGUIObjTextureSet: a quad with its texture rect in texels, can be repeated")
        .remaining().nargs(1).append().default_value(std::vector<std::string>{});
    parser->add_argument("--flows").metavar("NAMES")
        .help("Instances: the PROCESS flows they run in, comma separated. Without it the same as the parent");
    parser->add_argument("--path").metavar("PATH").help("Path of a texture / resource below nativePC without extension");
    parser->add_argument("--size").metavar("WxH").help("Textures: size of the texture");
    parser->add_argument("--fit-textures").help("Textures: read the size from the file (--native / --chunk / Config.toml)").flag();
    parser->add_argument("--render-target").help("Textures: a render target (.rtex)").flag();
    parser->add_argument("--end").metavar("CONDITION")
        .help("Flows: FLOW_ANIMATION_END, FRAME_COUNT, INFINITE, CHANGE_VARIABLE or ANIMATION_END. INFINITE for main if not given, "
            "else FLOW_ANIMATION_END");
    parser->add_argument("--end-param").metavar("N")
        .help("Flows: the number of frames for FRAME_COUNT, the ID of the instance whose animation ends for ANIMATION_END");
    add_save_arguments(*parser);
    add_resource_arguments(*parser);
    add_output_arguments(*parser);

    return { std::move(parser), run_add };
}

} // namespace cli
