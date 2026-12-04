#include "pch.h"
#include "Commands.h"
#include "Json.h"

#include "GUIPreview.h"

#include <format>
#include <iostream>

namespace cli {

void add_output_arguments(argparse::ArgumentParser& command) {
    command.add_argument("--compact")
        .help("Print JSON on a single line")
        .flag();
}

// ---------------------------------------------------------------------------------------------------------------------
// info
// ---------------------------------------------------------------------------------------------------------------------

namespace {

int run_info(const argparse::ArgumentParser& command) {
    const auto path = std::filesystem::path(command.get<std::string>("file"));
    const auto settings = get_settings(command);
    const auto file = load_gui_file(path);

    json result = header_to_json(*file);
    result["file"] = path.generic_string();

    DumpOptions options;
    options.Sections = { "animations", "textures", "resources", "general-resources" };
    for (auto& [key, value] : dump_file(*file, options, settings).items()) {
        result[key] = std::move(value);
    }

    // Instances with the animation they play: these are what the preview / render commands take
    json instances = json::array();
    for (const auto& inst : file->instances()) {
        json entry = { { "index", inst.Index }, { "name", inst.Name }, { "type", enum_to_string(inst.Type) } };

        if (!file->is_mhgu()) {
            if (const auto anim = GUIPreviewRenderer::find_instance_animation(*file, inst)) {
                entry["animation"] = { { "id", anim->ID }, { "name", anim->Name } };
            } else if (const auto resource = file->find_init_param(inst, "ResourceId"); resource && resource->Value32 != 0xFFFFFFFF) {
                entry["externalResourceId"] = static_cast<s32>(resource->Value32); // plays an animation of another file
            }
        }

        instances.push_back(std::move(entry));
    }

    result["instances"] = std::move(instances);

    json warnings = json::array();
    if (!file->textures().empty() && !std::ranges::any_of(file->textures(), [&](const GUITexture& tex) {
        return !resolve_texture_path(*file, tex, settings).empty();
    })) {
        warnings.push_back("None of the textures was found: set the chunk / nativePC directory (--chunk, --native or Config.toml)");
    }

    if (!warnings.empty()) {
        result["warnings"] = std::move(warnings);
    }

    print_json(result, command.get<bool>("--compact"));
    return 0;
}

// ---------------------------------------------------------------------------------------------------------------------
// tree
// ---------------------------------------------------------------------------------------------------------------------

std::string number(float value) {
    return std::format("{:g}", value);
}

// The handful of init params that tell what an object is (and where it is) at a glance
std::string describe_object(GUIFile& file, const GUIObject& obj) {
    std::string text;
    const auto add = [&text](const std::string& part) {
        text += ' ';
        text += part;
    };

    if (const auto x = file.find_init_param(obj, "PosX")) {
        const auto y = file.find_init_param(obj, "PosY");
        add("pos=(" + number(x->ValueFloat) + "," + number(y ? y->ValueFloat : 0.0f) + ")");
    }

    if (const auto size = file.find_init_param(obj, "Size"); size && size->Type == ParamType::VECTOR) {
        add("size=(" + number(size->ValueVector.x) + "," + number(size->ValueVector.y) + ")");
    }

    for (const auto* name : { "Rotation", "RotationZ" }) {
        if (const auto rotation = file.find_init_param(obj, name); rotation && rotation->ValueFloat != 0.0f) {
            add("rot=" + number(rotation->ValueFloat));
            break;
        }
    }

    const auto scale_x = file.find_init_param(obj, "SclX");
    const auto scale_y = file.find_init_param(obj, "SclY");
    if ((scale_x && scale_x->ValueFloat != 1.0f) || (scale_y && scale_y->ValueFloat != 1.0f)) {
        add("scl=(" + number(scale_x ? scale_x->ValueFloat : 1.0f) + "," + number(scale_y ? scale_y->ValueFloat : 1.0f) + ")");
    }

    if (const auto texture = file.find_init_param(obj, "Texture"); texture && texture->Value32 != 0xFFFFFFFF) {
        const auto it = std::ranges::find_if(file.textures(), [&](const GUITexture& t) { return t.ID == texture->Value32; });
        add("texture=" + std::to_string(texture->Value32) + (it != file.textures().end() ? " (" + it->Path + ")" : " (missing)"));
    }

    if (const auto blend = file.find_init_param(obj, "BlendState"); blend && blend->Value32 != 0) {
        add(std::string("blend=") + (blend->Value32 < BlendStateNames.size() ? BlendStateNames[blend->Value32] : "?"));
    }

    for (const auto* name : { "Visible", "ForceVisibleOff" }) {
        if (const auto visible = file.find_init_param(obj, name)) {
            const bool value = visible->Type == ParamType::BOOL ? visible->ValueBool : visible->Value32 != 0;
            if (std::string_view(name) == "Visible" ? !value : value) {
                add(std::string(name) + "=" + (value ? "true" : "false"));
            }
        }
    }

    if (obj.ExtendDataOffset != -1) {
        if (obj.Type == ObjectType::cGUIObjChildAnimationRoot) {
            const auto& data = obj.ExtendData.ChildAnimationRoot;
            add("animation=" + std::to_string(data.AnimationId) + (data.GUIResourceId != -1 ? " resource=" + std::to_string(data.GUIResourceId) : ""));
        } else if (obj.Type == ObjectType::cGUIObjTextureSet) {
            add("quads=" + std::to_string(obj.ExtendData.TextureSet.DataNum));
        }
    }

    return text;
}

void print_object_tree(GUIFile& file, s32 first_index, int depth, int max_depth, bool all_params, std::vector<bool>& seen) {
    for (auto index = first_index; index >= 0 && static_cast<size_t>(index) < file.objects().size() && !seen[index]; ) {
        seen[index] = true;
        const auto& obj = file.objects()[index];

        std::cout << std::string(static_cast<size_t>(depth) * 2, ' ') << '[' << index << "] " << enum_to_string(obj.Type)
            << " \"" << obj.Name << '"' << describe_object(file, obj) << '\n';

        if (all_params) {
            for (const auto& param : file.get_init_params(obj)) {
                std::cout << std::string(static_cast<size_t>(depth) * 2 + 4, ' ') << param.Name << " ("
                    << enum_to_string(param.Type) << ") = " << init_param_value_to_json(param).dump() << '\n';
            }
        }

        if (obj.ChildIndex != -1 && (max_depth < 0 || depth < max_depth)) {
            print_object_tree(file, obj.ChildIndex, depth + 1, max_depth, all_params, seen);
        }

        index = obj.NextIndex;
    }
}

int run_tree(const argparse::ArgumentParser& command) {
    const auto file = load_gui_file(command.get<std::string>("file"));

    std::vector<const GUIAnimation*> animations;
    if (command.is_used("--animation")) {
        animations.push_back(&find_animation(*file, command.get<std::string>("--animation")));
    } else {
        for (const auto& anim : file->animations()) {
            animations.push_back(&anim);
        }
    }

    const bool all_params = command.get<bool>("--params");
    const int max_depth = command.get<int>("--depth");

    for (const auto* anim : animations) {
        std::cout << "animation " << anim->ID << " \"" << anim->Name << "\" (" << anim->ObjectNum << " objects, "
            << anim->SequenceNum << " sequences)\n";

        std::vector<bool> seen(file->objects().size(), false);
        print_object_tree(*file, static_cast<s32>(anim->RootObjectIndex), 1, max_depth, all_params, seen);
    }

    return 0;
}

} // namespace

Command make_info_command() {
    auto parser = std::make_unique<argparse::ArgumentParser>("info");
    parser->add_description("Prints a summary of a .gui file as JSON: header, animations, instances (and which animation they play), "
        "textures (and where they were found), resources.");
    parser->add_argument("file").help("The .gui file");
    add_resource_arguments(*parser);
    add_output_arguments(*parser);

    return { std::move(parser), run_info };
}

Command make_tree_command() {
    auto parser = std::make_unique<argparse::ArgumentParser>("tree");
    parser->add_description("Prints the object tree of the animations of a .gui file, one object per line: [index] type \"name\" "
        "followed by position, size, texture, ... The indices are the ones the dump / set commands use.");
    parser->add_argument("file").help("The .gui file");
    parser->add_argument("--animation").metavar("ID|NAME").help("Only this animation");
    parser->add_argument("--depth").metavar("N").help("Don't descend deeper than N levels (-1 = no limit)").scan<'i', int>().default_value(-1);
    parser->add_argument("--params").help("Also print every init param of every object").flag();

    return { std::move(parser), run_tree };
}

} // namespace cli
