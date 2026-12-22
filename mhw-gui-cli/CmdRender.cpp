#include "pch.h"
#include "Commands.h"
#include "Json.h"
#include "Offscreen.h"

#include "GUIPreview.h"

#include <algorithm>
#include <charconv>
#include <cmath>

namespace cli {

namespace {

// One picture
struct RenderTarget {
    const GUIAnimation* Animation = nullptr; // null = the window
    const GUIInstance* Instance = nullptr;   // null if an animation was asked for directly, the only instance to draw of a window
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

const char* to_string(PreviewView view) {
    switch (view) {
    case PreviewView::Flat: return "2d";
    case PreviewView::Camera3D: return "3d";
    case PreviewView::Pixels3D: return "3d-pixels";
    }

    return "2d";
}

json bounds_to_json(const PreviewStats::Bounds& bounds) {
    if (!bounds.Valid) {
        return nullptr;
    }

    return {
        { "min", json::array({ float_to_json(bounds.Min.x), float_to_json(bounds.Min.y) }) },
        { "max", json::array({ float_to_json(bounds.Max.x), float_to_json(bounds.Max.y) }) },
    };
}

json stats_to_json(const PreviewStats& stats, const PreviewLibrary& library) {
    json missing = json::array();
    for (const auto& [owner, id] : stats.MissingTextures) {
        const auto it = std::ranges::find(owner->textures(), id, &GUITexture::ID);
        json entry = { { "id", id }, { "path", it != owner->textures().end() ? it->Path : std::string{} } };
        if (const auto path = library.find_gui_path(owner)) {
            entry["file"] = *path; // the texture belongs to another .gui file
        }

        missing.push_back(std::move(entry));
    }

    json unsupported = json::object();
    for (const auto& [type, count] : stats.UnsupportedObjects) {
        unsupported[enum_to_string(type)] = count;
    }

    json approximations = json::object();
    for (const auto& [what, count] : stats.Approximations) {
        approximations[what] = count;
    }

    json missing_animations = json::object();
    for (const auto& [what, count] : stats.MissingAnimations) {
        missing_animations[what] = count;
    }

    json missing_files = json::array();
    for (const auto& path : stats.MissingFiles) {
        missing_files.push_back({ { "path", path }, { "reason", library.get_error(path) } });
    }

    return {
        { "objectsVisited", stats.ObjectsVisited },
        { "quads", stats.Quads },
        { "bounds", bounds_to_json(stats.Area) }, // of everything that was drawn, in image pixels (before clipping)
        { "missingTextures", std::move(missing) },
        { "missingFiles", std::move(missing_files) }, // other .gui files whose animations are used
        { "missingAnimations", std::move(missing_animations) }, // references to animations that don't exist
        { "unsupportedObjects", std::move(unsupported) }, // visible, but the preview can't draw them yet
        { "approximations", std::move(approximations) }, // drawn, but not exactly like in the game
    };
}

// How much of a drawing is inside of the image when it is moved by `offset`, 0 .. 1
float get_visible_part(const PreviewStats::Bounds& area, ImVec2 offset, u32 width, u32 height) {
    const auto overlap = [](float min, float max, float size) { return std::max(0.0f, std::min(max, size) - std::max(min, 0.0f)); };
    const float total = (area.Max.x - area.Min.x) * (area.Max.y - area.Min.y);
    const float visible = overlap(area.Min.x + offset.x, area.Max.x + offset.x, static_cast<float>(width))
        * overlap(area.Min.y + offset.y, area.Max.y + offset.y, static_cast<float>(height));

    return total > 0.0f ? visible / total : 1.0f;
}

json texts_to_json(const GUIFile& file, const PreviewStats& stats, const PreviewLibrary& library) {
    json result = json::array();
    for (const auto& text : stats.Texts) {
        json entry = {
            { "object", { { "index", text.Object->Index }, { "id", text.Object->ID }, { "name", text.Object->Name } } },
        };

        if (const auto path = library.find_gui_path(text.File)) {
            entry["file"] = *path; // the object belongs to another .gui file
        }

        if (text.Instance) {
            entry["instance"] = { { "index", *text.Instance }, { "name", file.instances()[*text.Instance].Name } };
        }

        const auto channel = [](float value) { return static_cast<int>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f)); };

        entry["shown"] = text.Shown;
        entry["source"] = text.IsPlaceholder ? "runtime" : "option"; // runtime = the game sets it, a placeholder is drawn
        entry["font"] = { { "slot", text.Font }, { "path", PreviewText::get_slot_name(text.Font) } };
        entry["fontSize"] = json::array({ float_to_json(text.FontSize.x), float_to_json(text.FontSize.y) });
        entry["color"] = json::array({ channel(text.Color.x), channel(text.Color.y), channel(text.Color.z), channel(text.Color.w) });
        entry["bounds"] = bounds_to_json(text.Area);
        result.push_back(std::move(entry));
    }

    return result;
}

const char* get_sequence_name(const GUIFile& file, const GUIAnimation& animation, u32 id) {
    const auto sequence = playback::find_sequence(file, animation, id);
    return sequence ? file.sequences()[animation.SequenceIndex + *sequence].Name.c_str() : "";
}

json instances_to_json(const GUIFile& file, const PreviewStats& stats, const PreviewLibrary& library) {
    json result = json::array();
    for (const auto& info : stats.Instances) {
        json entry = {
            { "index", info.Index },
            { "name", file.instances()[info.Index].Name },
            { "animation", { { "id", info.Animation->ID }, { "name", info.Animation->Name } } },
        };

        if (const auto path = library.find_gui_path(info.File)) {
            entry["file"] = *path; // the animation belongs to another .gui file
        }

        if (info.SequenceId) {
            entry["sequence"] = { { "id", *info.SequenceId }, { "name", get_sequence_name(*info.File, *info.Animation, *info.SequenceId) } };
            entry["frame"] = float_to_json(info.Frame);
        }

        if (info.Copies > 1) {
            entry["copies"] = info.Copies;
        }

        entry["bounds"] = bounds_to_json(info.Area);
        result.push_back(std::move(entry));
    }

    return result;
}

// Position of a sequence (ID or name) in an animation
u32 find_sequence(const GUIFile& file, const GUIAnimation& animation, const std::string& id_or_name) {
    std::string candidates;
    std::optional<u32> named;

    for (u32 i = 0; i < animation.SequenceNum; ++i) {
        const auto& sequence = file.sequences()[animation.SequenceIndex + i];
        if (std::to_string(sequence.ID) == id_or_name) {
            return i;
        }

        if (!named && sequence.Name == id_or_name) {
            named = i;
        }

        candidates += (candidates.empty() ? "" : ", ") + std::to_string(sequence.ID) + " " + sequence.Name;
    }

    if (!named) {
        throw std::runtime_error("Animation '" + animation.Name + "' has no sequence '" + id_or_name + "', it has: " + candidates);
    }

    return *named;
}

// Index of a PROCESS flow (ID or name)
u32 find_process_flow(const GUIFile& file, const std::string& id_or_name) {
    std::string candidates;
    std::optional<u32> named;

    for (u32 i = 0; i < file.flows().size(); ++i) {
        const auto& flow = file.flows()[i];
        if (flow.Type != FlowType::PROCESS) {
            continue;
        }

        if (std::to_string(flow.ID) == id_or_name) {
            return i;
        }

        if (!named && flow.Name == id_or_name) {
            named = i;
        }

        candidates += (candidates.empty() ? "" : ", ") + std::to_string(flow.ID) + " " + flow.Name;
    }

    if (!named) {
        throw std::runtime_error("There is no PROCESS flow '" + id_or_name + "', " + (candidates.empty() ? "the file has none" : "the file has: " + candidates));
    }

    return *named;
}

// "a, b, c", cut off after the first few
std::string join(const std::vector<std::string>& names) {
    constexpr size_t MAX_NAMES = 12;

    std::string result;
    for (size_t i = 0; i < std::min(names.size(), MAX_NAMES); ++i) {
        result += (i == 0 ? "" : ", ") + names[i];
    }

    return names.size() > MAX_NAMES ? result + ", ..." : result;
}

std::string list_animations(const GUIFile& file) {
    std::vector<std::string> names;
    for (const auto& animation : file.animations()) {
        names.push_back(animation.Name);
    }

    return join(names);
}

// The other states of a window that shows nothing
std::string list_states(const GUIFile& file, const PreviewStats& stats) {
    std::vector<std::string> flows, sequences;
    for (const auto& flow : file.flows()) {
        if (flow.Type == FlowType::PROCESS) {
            flows.push_back(flow.Name);
        }
    }

    for (const auto& info : stats.Instances) {
        for (u32 i = 0; info.File == &file && i < info.Animation->SequenceNum; ++i) {
            const auto& sequence = file.sequences()[info.Animation->SequenceIndex + i];
            if (sequence.ID != info.SequenceId) {
                sequences.push_back(file.instances()[info.Index].Name + "=" + sequence.Name);
            }
        }
    }

    return "flows " + join(flows) + "; sequences " + (sequences.empty() ? "none" : join(sequences));
}

PreviewWindowOptions get_window_options(const argparse::ArgumentParser& command, GUIFile& file) {
    PreviewWindowOptions options;

    if (command.is_used("--flow")) {
        // A single flow is played after the one that leads to it, a list says exactly what is played
        const auto text = command.get<std::string>("--flow");
        for (size_t start = 0; start <= text.size();) {
            const auto end = std::min(text.find(',', start), text.size());
            options.Flows.push_back(find_process_flow(file, text.substr(start, end - start)));
            start = end + 1;
        }

        if (options.Flows.size() == 1) {
            if (const auto intro = playback::find_intro_flow(file, options.Flows.front())) {
                options.Flows.insert(options.Flows.begin(), *intro);
            }
        }
    }

    for (const auto& text : command.get<std::vector<std::string>>("--sequence")) {
        const auto separator = text.rfind('=');
        if (separator == std::string::npos) {
            throw std::runtime_error("--sequence needs INSTANCE=SEQUENCE when a window is rendered (got '" + text + "'), or --instance / --animation");
        }

        const auto& instance = find_instance(file, text.substr(0, separator));
        const auto animation = GUIPreviewRenderer::find_instance_animation(file, instance);
        const auto name = text.substr(separator + 1);

        if (!animation) {
            throw std::runtime_error("Instance '" + instance.Name + "' doesn't play an animation of this file, its sequence can't be chosen");
        }

        options.Sequences[instance.Index] = file.sequences()[animation->SequenceIndex + find_sequence(file, *animation, name)].ID;
    }

    for (const auto& text : command.get<std::vector<std::string>>("--fix-frame")) {
        const auto separator = text.rfind('=');
        if (separator == std::string::npos) {
            throw std::runtime_error("--fix-frame needs INSTANCE=FRAME (got '" + text + "')");
        }

        float value = 0.0f;
        const auto* const end = text.data() + text.size();
        if (const auto [rest, error] = std::from_chars(text.data() + separator + 1, end, value); error != std::errc{} || rest != end) {
            throw std::runtime_error("'" + text.substr(separator + 1) + "' is not a frame (--fix-frame INSTANCE=FRAME)");
        }

        options.FixFrames[find_instance(file, text.substr(0, separator)).Index] = value;
    }

    return options;
}

int run_render(const argparse::ArgumentParser& command) {
    const auto settings = get_settings(command);
    const auto file = load_gui_file(command.get<std::string>("file"));

    if (file->is_mhgu()) {
        throw std::runtime_error("Rendering MHGU files is not supported (only the editor's own MHGU preview exists)");
    }

    // ---- what to render
    std::vector<RenderTarget> targets;
    const bool all = command.get<bool>("--all");
    const bool window = command.get<bool>("--window") || (!all && !command.is_used("--instance") && !command.is_used("--animation")
        && !file->instances().empty());

    if (command.get<bool>("--window") && (all || command.is_used("--animation"))) {
        throw std::runtime_error("--window can only be combined with --instance, not with --animation or --all");
    }

    if (window && file->instances().empty()) {
        throw std::runtime_error("The file has no instances, use --animation instead of --window");
    }

    if (window) {
        targets.push_back({ nullptr, command.is_used("--instance") ? &find_instance(*file, command.get<std::string>("--instance")) : nullptr });
    } else if (all) {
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
        // Without instances there is no window
        if (file->animations().empty()) {
            throw std::runtime_error("The file has no animations to render");
        }

        targets.push_back({ &file->animations().front(), nullptr });
    }

    // ---- which state
    std::optional<float> frame;
    if (command.is_used("--frame")) {
        frame = static_cast<float>(command.get<double>("--frame"));
        if (!(*frame >= 0.0f)) {
            throw std::runtime_error("--frame can't be negative");
        }
    }

    const auto sequences = command.get<std::vector<std::string>>("--sequence");
    PreviewWindowOptions window_options;

    if (window) {
        window_options = get_window_options(command, *file);
        window_options.Frame = frame;
        if (const auto* instance = targets.front().Instance) {
            window_options.OnlyInstance = instance->Index;
        }
    } else {
        if (command.is_used("--flow") || command.is_used("--fix-frame")) {
            throw std::runtime_error("--flow and --fix-frame are for windows, animations have sequences (--sequence)");
        }

        if (sequences.size() > 1) {
            throw std::runtime_error("An animation plays one sequence, --sequence can't be repeated here");
        }

        if (frame && sequences.empty()) {
            throw std::runtime_error("--frame needs --sequence when an animation is rendered, its rest state has no frames");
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

    PreviewLibrary library(settings, [](const auto& path) { return load_gui_file(path); }, gfx.get_device(), gfx.get_context());
    GUIPreviewRenderer renderer(*file, gfx.get_device(), gfx.get_context());
    renderer.set_library(&library);

    PreviewText text(library, gfx.get_device(), gfx.get_context());
    if (!command.get<bool>("--no-text")) {
        renderer.set_text(&text);
    }

    std::map<std::string, std::string> texts;
    for (const auto& assignment : command.get<std::vector<std::string>>("--text")) {
        const auto separator = assignment.find('=');
        if (separator == std::string::npos) {
            throw std::runtime_error("--text needs OBJECT=TEXT (got '" + assignment + "')");
        }

        auto value = assignment.substr(separator + 1);
        for (size_t i = 0; (i = value.find("\\n", i)) != std::string::npos; ++i) {
            value.replace(i, 2, "\n");
        }

        texts[assignment.substr(0, separator)] = std::move(value);
    }

    renderer.set_texts(texts);

    const auto output = std::filesystem::path(command.get<std::string>("--output"));

    json renders = json::array();
    for (auto target : targets) {
        const auto draw = [&](ImVec2 draw_offset, float draw_scale) {
            return gfx.render(clear_color, [&](ImDrawList* draw_list) {
                if (checker) {
                    draw_checkerboard(draw_list, width, height);
                }

                if (!target.Animation) {
                    renderer.draw_window(draw_list, window_options, { 0, 0 }, draw_offset, draw_scale);
                } else if (!sequences.empty()) {
                    renderer.draw_animation(draw_list, *target.Animation, find_sequence(*file, *target.Animation, sequences.front()), frame,
                        { 0, 0 }, draw_offset, draw_scale);
                } else {
                    renderer.draw_animation(draw_list, *target.Animation, { 0, 0 }, draw_offset, draw_scale);
                }
            });
        };

        // Some files are only collections of animations for others, their window is empty. Unless it was asked for, the first animation
        // says more about such a file.
        const bool is_default = window && !command.get<bool>("--window") && !target.Instance && window_options.Flows.empty()
            && window_options.Sequences.empty() && window_options.FixFrames.empty() && !frame;

        if (is_default && !file->animations().empty()) {
            (void)draw(offset, scale);
            if (renderer.get_stats().Instances.empty()) {
                target.Animation = &file->animations().front();
                warnings.push_back("No instance of this window plays an animation, so the first animation was rendered. Use --window for the "
                    "(empty) window or --animation for the others: " + list_animations(*file));
            }
        }

        ImVec2 final_offset = offset;
        float final_scale = scale;
        bool fitted = false, centered = false;

        if (fit) {
            // Draw once to measure, then move (and shrink, if needed) the drawing into the middle of the image
            (void)draw({ 0, 0 }, 1.0f);

            if (const auto& area = renderer.get_stats().Area; area.Valid) {
                constexpr float MARGIN = 0.04f;
                const float bounds_width = std::max(area.Max.x - area.Min.x, 1.0f);
                const float bounds_height = std::max(area.Max.y - area.Min.y, 1.0f);

                final_scale = std::min({ 1.0f, static_cast<float>(width) * (1 - 2 * MARGIN) / bounds_width,
                    static_cast<float>(height) * (1 - 2 * MARGIN) / bounds_height });

                const ImVec2 center = { (area.Min.x + area.Max.x) * 0.5f, (area.Min.y + area.Max.y) * 0.5f };
                final_offset = { static_cast<float>(width) * 0.5f - final_scale * center.x, static_cast<float>(height) * 0.5f - final_scale * center.y };
                fitted = true;
            }
        }

        auto image = draw(final_offset, final_scale);

        // Windows that the game puts somewhere itself (dialogs, menus) are built around the origin and would be cut off
        if (!target.Animation && !fit && !command.is_used("--offset")) {
            const auto area = renderer.get_stats().Area;
            const ImVec2 center = { static_cast<float>(file->get_width()) * 0.5f, static_cast<float>(file->get_height()) * 0.5f };
            const float visible = area.Valid ? get_visible_part(area, { 0, 0 }, width, height) : 1.0f;

            if (visible < 0.5f && get_visible_part(area, center, width, height) > visible) {
                final_offset = center;
                centered = true;
                image = draw(final_offset, final_scale);
            }
        }

        auto path = output;
        if (all) {
            char index[16];
            std::snprintf(index, sizeof index, "%03u", target.Instance->Index);
            path = output / (std::string(index) + "_" + safe_file_name(target.Instance->Name) + ".png");
        }

        write_png(path, image);

        json entry = {
            { "output", std::filesystem::absolute(path).generic_string() },
            { "mode", target.Animation ? "animation" : "window" },
            { "view", to_string(renderer.get_view()) },
            { "offset", json::array({ float_to_json(final_offset.x), float_to_json(final_offset.y) }) },
            { "scale", float_to_json(final_scale) },
        };

        if (target.Animation) {
            entry["animation"] = { { "id", target.Animation->ID }, { "name", target.Animation->Name } };
            if (sequences.empty()) {
                entry["sequence"] = nullptr; // the rest state
            } else {
                const auto index = find_sequence(*file, *target.Animation, sequences.front());
                const auto& sequence = file->sequences()[target.Animation->SequenceIndex + index];
                entry["sequence"] = { { "id", sequence.ID }, { "name", sequence.Name } };
                entry["frame"] = float_to_json(renderer.get_frame());
            }
        } else {
            entry["flows"] = json::array();
            for (const auto& flow : renderer.get_flows()) {
                entry["flows"].push_back({
                    { "id", file->flows()[flow.FlowIndex].ID },
                    { "name", file->flows()[flow.FlowIndex].Name },
                    { "frames", float_to_json(flow.Duration) },
                });
            }

            entry["frame"] = float_to_json(renderer.get_frame());
        }

        entry["texts"] = texts_to_json(*file, renderer.get_stats(), library);

        for (const auto& [name, value] : texts) {
            if (std::ranges::none_of(renderer.get_stats().Texts, [&](const auto& t) { return t.Object->Name == name; })) {
                warnings.push_back("--text " + name + ": no text object with this name was drawn");
            }
        }

        if (renderer.get_stats().Quads == 0) {
            warnings.push_back(target.Animation
                ? "Animation '" + target.Animation->Name + "' shows nothing in this state. Try --sequence (see the info command)."
                : "The window shows nothing in this state, the game changes it when it is needed. Try --frame, --flow or --sequence: "
                    + list_states(*file, renderer.get_stats()));
        }

        entry["stats"] = stats_to_json(renderer.get_stats(), library);

        if (fitted) {
            entry["fitted"] = true;
        }

        if (centered) {
            entry["centered"] = true; // the origin of the window was moved to the middle of the view
        }

        if (target.Instance) {
            entry["instance"] = { { "index", target.Instance->Index }, { "name", target.Instance->Name } };
        }

        if (window && command.get<bool>("--details")) {
            entry["instances"] = instances_to_json(*file, renderer.get_stats(), library);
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
        "Renders the window a file describes to a PNG: all instances at their positions, in the state the main flow leaves them in.\n"
        "With --instance / --animation / --all single animations are rendered instead, in their rest state unless --sequence is given. "
        "Prints JSON that says what was drawn and what could not be (missing textures, object types the preview doesn't support yet). "
        "Only MHW files are supported.");
    parser->add_argument("file").help("The .gui file");
    parser->add_argument("-o", "--output").metavar("PNG").required().help("Output file, a directory with --all");
    parser->add_argument("-i", "--instance").metavar("INDEX|NAME").help("Render the animation this instance plays, with --window: only this instance and its children");
    parser->add_argument("-a", "--animation").metavar("ID|NAME").help("Render this animation");
    parser->add_argument("--all").help("Render every instance that plays an animation of this file, to <output>/<index>_<name>.png").flag();
    parser->add_argument("--window").help("Render the window. This is the default, needed to combine it with --instance").flag();
    parser->add_argument("--flow").metavar("ID|NAME[,...]").help("Window: the flow to show instead of the main one, or a list of flows to play one after the other");
    parser->add_argument("--sequence").metavar("ID|NAME").help("Animation: the sequence to play. Window: INSTANCE=SEQUENCE, can be repeated").append().default_value(std::vector<std::string>{});
    parser->add_argument("--frame").metavar("N").help("Frame of the (last) flow / the sequence. Without it the state after everything that ends has ended").scan<'g', double>();
    parser->add_argument("--fix-frame").metavar("INSTANCE=N").help("Window: frame of the objects the game moves itself (FixFrame), e.g. how full a gauge is. "
        "Scroll bars and gauges are full by default, others are at frame 0. Can be repeated").append().default_value(std::vector<std::string>{});
    parser->add_argument("--text").metavar("OBJECT=TEXT").help("Text of the message objects with this name (\\n = new line). The files have no texts, "
        "without this the name of the object is drawn. Can be repeated").append().default_value(std::vector<std::string>{});
    parser->add_argument("--no-text").help("Don't draw texts").flag();
    parser->add_argument("--details").help("Window: list the instances that were drawn").flag();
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
