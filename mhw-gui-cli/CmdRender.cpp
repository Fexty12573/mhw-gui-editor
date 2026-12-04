#include "pch.h"
#include "Commands.h"
#include "Json.h"
#include "Offscreen.h"

#include "GUIPreview.h"

#include <algorithm>

namespace cli {

namespace {

struct RenderTarget {
    const GUIAnimation* Animation = nullptr;
    const GUIInstance* Instance = nullptr; // null if an animation was asked for directly
};

std::string safe_file_name(const std::string& name) {
    std::string result = name;
    for (auto& c : result) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_') {
            c = '_';
        }
    }

    return result.empty() ? "unnamed" : result;
}

// Draws light / dark squares, to tell transparent pixels from black or white ones
void draw_checkerboard(ImDrawList* draw_list, u32 width, u32 height) {
    constexpr float SQUARE = 16.0f;
    const ImU32 dark = IM_COL32(150, 150, 150, 255);

    for (float y = 0; y < static_cast<float>(height); y += SQUARE) {
        for (float x = 0; x < static_cast<float>(width); x += SQUARE) {
            if ((static_cast<int>(x / SQUARE) + static_cast<int>(y / SQUARE)) % 2 == 0) {
                draw_list->AddRectFilled({ x, y }, { x + SQUARE, y + SQUARE }, dark);
            }
        }
    }
}

json stats_to_json(const GUIFile& file, const PreviewStats& stats) {
    json missing = json::array();
    for (const auto id : stats.MissingTextureIds) {
        const auto it = std::ranges::find_if(file.textures(), [id](const GUITexture& t) { return t.ID == id; });
        missing.push_back({ { "id", id }, { "path", it != file.textures().end() ? it->Path : std::string{} } });
    }

    json unsupported = json::object();
    for (const auto& [type, count] : stats.UnsupportedObjects) {
        unsupported[enum_to_string(type)] = count;
    }

    json bounds = nullptr;
    if (stats.HasBounds) {
        bounds = {
            { "min", json::array({ float_to_json(stats.BoundsMin.x), float_to_json(stats.BoundsMin.y) }) },
            { "max", json::array({ float_to_json(stats.BoundsMax.x), float_to_json(stats.BoundsMax.y) }) },
        };
    }

    return {
        { "objectsVisited", stats.ObjectsVisited },
        { "quads", stats.Quads },
        { "bounds", std::move(bounds) }, // of everything that was drawn, in image pixels (before clipping)
        { "missingTextures", std::move(missing) },
        { "unsupportedObjects", std::move(unsupported) }, // visible, but the preview can't draw them yet
    };
}

int run_render(const argparse::ArgumentParser& command) {
    const auto settings = get_settings(command);
    const auto file = load_gui_file(command.get<std::string>("file"));

    if (file->is_mhgu()) {
        throw std::runtime_error("Rendering MHGU files is not supported (only the editor's own MHGU preview exists)");
    }

    // ---- what to render
    std::vector<RenderTarget> targets;

    if (command.get<bool>("--all")) {
        for (const auto& inst : file->instances()) {
            if (const auto anim = GUIPreviewRenderer::find_instance_animation(*file, inst)) {
                targets.push_back({ anim, &inst });
            }
        }

        if (targets.empty()) {
            throw std::runtime_error("None of the instances of this file plays an animation of this file");
        }
    } else if (command.is_used("--instance")) {
        const auto& inst = find_instance(*file, command.get<std::string>("--instance"));
        const auto anim = GUIPreviewRenderer::find_instance_animation(*file, inst);
        if (!anim) {
            throw std::runtime_error("Instance '" + inst.Name + "' doesn't play an animation of this file (see the info command)");
        }

        targets.push_back({ anim, &inst });
    } else if (command.is_used("--animation")) {
        targets.push_back({ &find_animation(*file, command.get<std::string>("--animation")), nullptr });
    } else {
        // Like the game: the start instance, otherwise the first instance that has something to show
        const auto start = file->get_start_instance_index();
        if (start < file->instances().size()) {
            if (const auto anim = GUIPreviewRenderer::find_instance_animation(*file, file->instances()[start])) {
                targets.push_back({ anim, &file->instances()[start] });
            }
        }

        for (const auto& inst : file->instances()) {
            if (!targets.empty()) {
                break;
            }

            if (const auto anim = GUIPreviewRenderer::find_instance_animation(*file, inst)) {
                targets.push_back({ anim, &inst });
            }
        }

        if (targets.empty() && !file->animations().empty()) {
            targets.push_back({ &file->animations().front(), nullptr });
        }

        if (targets.empty()) {
            throw std::runtime_error("The file has no animations to render");
        }
    }

    // ---- image
    u32 width = file->get_width();
    u32 height = file->get_height();
    if (command.is_used("--size")) {
        const auto [w, h] = parse_pair(command.get<std::string>("--size"), 'x', "size");
        width = static_cast<u32>(w);
        height = static_cast<u32>(h);
    }

    const auto [offset_x, offset_y] = parse_pair(command.get<std::string>("--offset"), ',', "offset");
    const ImVec2 offset = { static_cast<float>(offset_x), static_cast<float>(offset_y) };
    const auto scale = static_cast<float>(command.get<double>("--scale"));
    const bool fit = command.get<bool>("--fit");

    const auto background = command.get<std::string>("--background");
    const bool checker = background == "checker";
    const ImVec4 clear_color = checker ? ImVec4{ 0.8f, 0.8f, 0.8f, 1.0f } : parse_color(background);

    OffscreenRenderer gfx(width, height, command.get<bool>("--software"));

    // Textures need the renderer's device
    file->load_resources(settings.ChunkPath, settings.NativePath, settings.ArcfsPath, gfx.get_device(), gfx.get_context());

    json warnings = json::array();
    const auto loaded = std::ranges::count_if(file->textures(), [](const GUITexture& t) { return t.RenderTexture.is_valid(); });
    if (loaded < static_cast<std::ptrdiff_t>(file->textures().size())) {
        warnings.push_back(std::to_string(file->textures().size() - loaded) + " of " + std::to_string(file->textures().size()) +
            " textures could not be loaded, their objects are drawn as red outlines. Check --chunk / --native / Config.toml.");
    }

    GUIPreviewRenderer renderer(*file, gfx.get_device(), gfx.get_context());

    const bool all = command.get<bool>("--all");
    const auto output = std::filesystem::path(command.get<std::string>("--output"));

    json renders = json::array();
    for (const auto& target : targets) {
        const auto draw = [&](ImVec2 draw_offset, float draw_scale) {
            return gfx.render(clear_color, [&](ImDrawList* draw_list) {
                if (checker) {
                    draw_checkerboard(draw_list, width, height);
                }

                renderer.draw_animation(draw_list, *target.Animation, { 0, 0 }, draw_offset, draw_scale);
            });
        };

        ImVec2 final_offset = offset;
        float final_scale = scale;
        json fit_info = nullptr;

        if (fit) {
            // Draw once to measure, then move (and shrink, if needed) the drawing into the middle of the image
            (void)draw({ 0, 0 }, 1.0f);

            if (const auto& stats = renderer.get_stats(); stats.HasBounds) {
                constexpr float MARGIN = 0.04f;
                const float bounds_width = std::max(stats.BoundsMax.x - stats.BoundsMin.x, 1.0f);
                const float bounds_height = std::max(stats.BoundsMax.y - stats.BoundsMin.y, 1.0f);

                final_scale = std::min({ 1.0f, static_cast<float>(width) * (1 - 2 * MARGIN) / bounds_width,
                    static_cast<float>(height) * (1 - 2 * MARGIN) / bounds_height });

                const ImVec2 center = { (stats.BoundsMin.x + stats.BoundsMax.x) * 0.5f, (stats.BoundsMin.y + stats.BoundsMax.y) * 0.5f };
                final_offset = { static_cast<float>(width) * 0.5f - final_scale * center.x, static_cast<float>(height) * 0.5f - final_scale * center.y };
                fit_info = true;
            }
        }

        const auto image = draw(final_offset, final_scale);

        auto path = output;
        if (all) {
            char index[16];
            std::snprintf(index, sizeof index, "%03u", target.Instance->Index);
            path = output / (std::string(index) + "_" + safe_file_name(target.Instance->Name) + ".png");
        }

        write_png(path, image);

        json entry = {
            { "output", std::filesystem::absolute(path).generic_string() },
            { "animation", { { "id", target.Animation->ID }, { "name", target.Animation->Name } } },
            { "offset", json::array({ float_to_json(final_offset.x), float_to_json(final_offset.y) }) },
            { "scale", float_to_json(final_scale) },
            { "stats", stats_to_json(*file, renderer.get_stats()) },
        };

        if (!fit_info.is_null()) {
            entry["fitted"] = true;
        }

        if (target.Instance) {
            entry["instance"] = { { "index", target.Instance->Index }, { "name", target.Instance->Name } };
        }

        renders.push_back(std::move(entry));
    }

    json result = {
        { "size", json::array({ width, height }) },
        { "device", gfx.is_software() ? "software (WARP)" : "gpu" },
        { "texturesLoaded", loaded },
        { "texturesTotal", file->textures().size() },
    };

    if (!warnings.empty()) {
        result["warnings"] = std::move(warnings);
    }

    if (all) {
        result["renders"] = std::move(renders);
    } else {
        for (auto& [key, value] : renders.front().items()) {
            result[key] = std::move(value);
        }
    }

    print_json(result, command.get<bool>("--compact"));
    return 0;
}

} // namespace

Command make_render_command() {
    auto parser = std::make_unique<argparse::ArgumentParser>("render");
    parser->add_description(
        "Renders the preview of an animation (what the editor's Preview window shows) to a PNG, no window needed.\n"
        "Without --instance / --animation / --all the start instance is rendered. Prints JSON that says what was drawn and "
        "what could not be (missing textures, object types the preview doesn't support yet). Only MHW files are supported.");
    parser->add_argument("file").help("The .gui file");
    parser->add_argument("-o", "--output").metavar("PNG").required().help("Output file, a directory with --all");
    parser->add_argument("-i", "--instance").metavar("INDEX|NAME").help("Render the animation this instance plays");
    parser->add_argument("-a", "--animation").metavar("ID|NAME").help("Render this animation");
    parser->add_argument("--all").help("Render every instance that plays an animation of this file, to <output>/<index>_<name>.png").flag();
    parser->add_argument("--size").metavar("WxH").help("Image size, defaults to the view size of the file (usually 1920x1080)");
    parser->add_argument("--offset").metavar("X,Y").help("Moves the animation inside the view (the editor's Offset X / Y sliders)").default_value(std::string("0,0"));
    parser->add_argument("--scale").metavar("S").help("Zooms the animation around the view origin").scan<'g', double>().default_value(1.0);
    parser->add_argument("--fit").help("Move the drawing into the middle of the image, and shrink it if it doesn't fit (ignores --offset / --scale)").flag();
    parser->add_argument("--background").metavar("COLOR").help("#RRGGBB, #RRGGBBAA, transparent or checker").default_value(std::string("#202020"));
    parser->add_argument("--software").help("Use the WARP software rasterizer instead of the GPU").flag();
    add_resource_arguments(*parser);
    add_output_arguments(*parser);

    return { std::move(parser), run_render };
}

} // namespace cli
