#include "pch.h"
#include "Commands.h"
#include "Edit.h"
#include "Json.h"
#include "Values.h"
#include "Offscreen.h"

#include "BinaryReader.h"
#include "BinaryWriter.h"
#include "Texture.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <map>
#include <set>
#include <span>

#include <process.h>

namespace cli {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// set
// ---------------------------------------------------------------------------------------------------------------------

// "object:12.PosX=100", "texture:3.Path=ui\road\coin", "object:12.quad:3.Pixels=0,0,64,64"
struct Assignment {
    std::string Text;
    std::string Kind;   // one of KINDS
    u32 Index = 0;
    std::string Param;
    std::string Value;
};

constexpr std::array KINDS = {
    "object", "instance", "objseq", "texture", "animation", "sequence", "resource", "general-resource", "key", "vertex",
};

// `needs_value`: false for what --remove takes, "object:12.PosX"
Assignment parse_assignment(const std::string& text, bool needs_value = true) {
    const auto fail = [&]() {
        std::string kinds;
        for (const auto kind : KINDS) {
            kinds += (kinds.empty() ? "" : "|") + std::string(kind);
        }

        return std::runtime_error("Invalid " + std::string(needs_value ? "assignment" : "target") + " '" + text + "', expected <" + kinds + ">:<index>.<param>" +
            (needs_value ? "=<value>, e.g. object:12.PosX=100 or texture:3.Path=ui\\road\\coin" : ", e.g. object:12.quad:3 or objseq:40.PosX"));
    };

    const auto colon = text.find(':');
    const auto dot = colon == std::string::npos ? std::string::npos : text.find('.', colon);
    const auto equals = !needs_value ? text.size() : dot == std::string::npos ? std::string::npos : text.find('=', dot);
    if (dot == std::string::npos || equals == std::string::npos) {
        throw fail();
    }

    Assignment result;
    result.Text = text;
    result.Kind = text.substr(0, colon);
    result.Param = text.substr(dot + 1, equals - dot - 1);
    result.Value = equals < text.size() ? text.substr(equals + 1) : std::string{};

    if (result.Param.empty() || std::ranges::none_of(KINDS, [&](const char* kind) { return result.Kind == kind; })) {
        throw fail();
    }

    result.Index = parse_index(text.substr(colon + 1, dot - colon - 1), text);
    return result;
}

template<class T>
std::span<GUIInitParam> params_of(GUIFile& file, const std::vector<T>& table, const Assignment& a) {
    if (a.Index >= table.size()) {
        throw std::runtime_error(a.Text + ": there are only " + std::to_string(table.size()) + " " + a.Kind + " entries");
    }

    const auto& thing = table[a.Index];
    if (static_cast<size_t>(thing.InitParamIndex) + thing.InitParamNum > file.init_params().size()) {
        throw std::runtime_error(a.Text + ": the init params of this entry are out of range (corrupt file?)");
    }

    return file.get_init_params(thing);
}

// The fields of a texture table entry (GUITexture) that set can change, with the type the changes report
struct TextureField {
    const char* Name;
    const char* Type;
};

constexpr std::array TEXTURE_FIELDS = {
    TextureField{ "Path", "STRING" }, TextureField{ "Name", "STRING" },
    TextureField{ "Left", "U16" }, TextureField{ "Top", "U16" }, TextureField{ "Width", "U16" }, TextureField{ "Height", "U16" },
    TextureField{ "InvSize", "FLOAT2" }, TextureField{ "Clamp", "FLOAT4" },
};

const TextureField& texture_field(const Assignment& a) {
    const auto it = std::ranges::find_if(TEXTURE_FIELDS, [&](const TextureField& f) { return a.Param == f.Name; });
    if (it == TEXTURE_FIELDS.end()) {
        std::string names;
        for (const auto& f : TEXTURE_FIELDS) {
            names += (names.empty() ? "" : ", ") + std::string(f.Name);
        }

        throw std::runtime_error(a.Text + ": textures have no field '" + a.Param + "'. Fields: " + names);
    }

    return *it;
}

GUITexture& texture_of(GUIFile& file, const Assignment& a) {
    if (a.Index >= file.textures().size()) {
        throw std::runtime_error(a.Text + ": there are only " + std::to_string(file.textures().size()) + " texture entries");
    }

    return file.textures()[a.Index];
}

json texture_field_to_json(const GUITexture& tex, std::string_view field) {
    if (field == "Path") return tex.Path;
    if (field == "Name") return tex.Name;
    if (field == "Left") return tex.Left;
    if (field == "Top") return tex.Top;
    if (field == "Width") return tex.Width;
    if (field == "Height") return tex.Height;
    if (field == "InvSize") return json::array({ float_to_json(tex.InvSize.x), float_to_json(tex.InvSize.y) });
    return json::array({ float_to_json(tex.Clamp[0]), float_to_json(tex.Clamp[1]), float_to_json(tex.Clamp[2]), float_to_json(tex.Clamp[3]) });
}

u16 parse_u16(const std::string& text, const Assignment& a) {
    try {
        size_t used = 0;
        const auto value = std::stoll(text, &used, 0);
        if (used == text.size() && value >= 0 && value <= UINT16_MAX) {
            return static_cast<u16>(value);
        }
    } catch (const std::exception&) {
    }

    throw std::runtime_error(a.Text + ": '" + text + "' is not a 16 bit unsigned integer (0-65535)");
}

void assign_texture_field(GUITexture& tex, const Assignment& a) {
    const auto& text = a.Value;
    const auto& field = a.Param;

    if (field == "Path") {
        const auto extension = std::filesystem::path(text).extension();
        if (extension == ".tex" || extension == ".rtex") {
            throw std::runtime_error(a.Text + ": the path is without the extension, e.g. ui/road/coin");
        }

        tex.Path = text;
    } else if (field == "Name") {
        tex.Name = text;
    } else if (field == "Left") {
        tex.Left = parse_u16(text, a);
    } else if (field == "Top") {
        tex.Top = parse_u16(text, a);
    } else if (field == "Width") {
        tex.Width = parse_u16(text, a);
    } else if (field == "Height") {
        tex.Height = parse_u16(text, a);
    } else if (field == "InvSize") {
        const auto numbers = parse_floats(text, a.Text);
        if (numbers.size() != 2) {
            throw std::runtime_error(a.Text + ": InvSize needs 2 comma separated numbers (1/Width, 1/Height), e.g. 0.015625,0.015625");
        }

        tex.InvSize = { numbers[0], numbers[1] };
    } else {
        const auto numbers = parse_floats(text, a.Text);
        if (numbers.size() != 4) {
            throw std::runtime_error(a.Text + ": Clamp needs 4 comma separated numbers, e.g. 0,0,1,1");
        }

        std::ranges::copy(numbers, tex.Clamp);
    }
}

// Size of the texture file the entry points at, loaded with the editor's texture loader from where dump / render find it
std::pair<u32, u32> texture_file_size(const GUIFile& file, const GUITexture& tex, const Settings& settings,
    std::unique_ptr<OffscreenRenderer>& gfx, const std::string& target) {
    const auto path = resolve_texture_path(file, tex, settings);
    if (path.empty()) {
        const auto where = file.is_mhgu()
            ? "arcfs '" + settings.ArcfsPath + "'"
            : "nativePC '" + settings.NativePath + "', chunk '" + settings.ChunkPath + "'";
        throw std::runtime_error(target + ": --fit-textures found no texture file for '" + tex.Path + "' (" + where +
            "; set --native / --chunk / --arcfs or Config.toml)");
    }

    if (!gfx) {
        gfx = std::make_unique<OffscreenRenderer>(1, 1, false); // the loader creates D3D11 textures
    }

    Texture texture;
    try {
        BinaryReader reader(path);
        texture.load_from(reader, file.is_mhgu(), gfx->get_device(), gfx->get_context());
    } catch (const std::exception& e) {
        throw std::runtime_error(target + ": could not load " + path.generic_string() + ": " + e.what());
    }

    if (!texture.is_valid()) {
        throw std::runtime_error(target + ": could not load " + path.generic_string() + " (not a texture or an unknown format)");
    }

    if (texture.get_width() > UINT16_MAX || texture.get_height() > UINT16_MAX) {
        throw std::runtime_error(target + ": " + path.generic_string() + " is too large for the texture table");
    }

    return { texture.get_width(), texture.get_height() };
}

// What follows from the texture assignments: --fit-textures sizes and InvSize. Reported as changes with "auto": true.
void derive_texture_fields(GUIFile& file, u32 index, const std::set<std::string>& assigned, bool fit, const Settings& settings,
    std::unique_ptr<OffscreenRenderer>& gfx, json& changes) {
    auto& tex = file.textures()[index];
    const auto target = "texture:" + std::to_string(index);

    const auto derive = [&](const char* field, const auto& change) {
        auto old_value = texture_field_to_json(tex, field);
        change();
        auto new_value = texture_field_to_json(tex, field);
        if (new_value != old_value) {
            const auto type = std::ranges::find_if(TEXTURE_FIELDS, [&](const TextureField& f) { return std::string_view(f.Name) == field; })->Type;
            changes.push_back({
                { "target", target },
                { "param", field },
                { "type", type },
                { "old", std::move(old_value) },
                { "new", std::move(new_value) },
                { "auto", true },
            });
        }
    };

    bool resized = assigned.contains("Width") || assigned.contains("Height");

    // Like the editor's "Populate dimensions from Texture", fields assigned in the same call win
    if (fit && assigned.contains("Path")) {
        const auto [width, height] = texture_file_size(file, tex, settings, gfx, target);
        if (!assigned.contains("Left")) derive("Left", [&] { tex.Left = 0; });
        if (!assigned.contains("Top")) derive("Top", [&] { tex.Top = 0; });
        if (!assigned.contains("Width")) derive("Width", [&] { tex.Width = static_cast<u16>(width); });
        if (!assigned.contains("Height")) derive("Height", [&] { tex.Height = static_cast<u16>(height); });
        resized = true;
    }

    if (resized && !assigned.contains("InvSize")) {
        if (tex.Width == 0 || tex.Height == 0) {
            throw std::runtime_error(target + ": a Width or Height of 0 has no InvSize, assign InvSize as well");
        }

        derive("InvSize", [&] { tex.InvSize = { 1.0f / tex.Width, 1.0f / tex.Height }; });
    }
}

// Everything the assignments have in common. What follows from them (lengths, warnings) is done once, at the end.
struct Edit {
    GUIFile& File;
    json Changes = json::array();
    json Warnings = json::array();

    std::map<u32, std::set<std::string>> Textures;      // index -> fields assigned
    std::map<u32, std::optional<u32>> ObjectSequences;  // with changed key frames -> last frame before
    std::set<u32> KeyParams;                            // params with changed key frames
    std::set<u32> ChildRoots;                           // objects with changed references to an animation
    std::set<std::pair<bool, u32>> Rules;               // (is instance, index): got or lost init params

    json& add(const std::string& target, const std::string& param, const char* type, json old_value, json new_value, const char* flag = nullptr) {
        json change = { { "target", target }, { "param", param }, { "type", type }, { "old", std::move(old_value) }, { "new", std::move(new_value) } };
        if (flag) {
            change[flag] = true;
        }

        Changes.push_back(std::move(change));
        return Changes.back();
    }
};

std::string target_of(const Assignment& a) {
    return a.Kind + ":" + std::to_string(a.Index);
}

template<class T>
T& entry_of(std::vector<T>& table, const Assignment& a) {
    if (a.Index >= table.size()) {
        throw std::runtime_error(a.Text + ": there are only " + std::to_string(table.size()) + " " + a.Kind + " entries");
    }

    return table[a.Index];
}

[[noreturn]] void throw_unknown_field(const Assignment& a, const std::string& fields) {
    throw std::runtime_error(a.Text + ": " + a.Kind + " entries have no field '" + a.Param + "'. Fields: " + fields);
}

template<class T>
void assign_int(Edit& edit, T& field, const Assignment& a, const char* type) {
    std::optional<T> value;
    try {
        size_t used = 0;
        const auto number = std::stoll(a.Value, &used, 0);
        if (used == a.Value.size() && std::in_range<T>(number)) {
            value = static_cast<T>(number);
        }
    } catch (const std::exception&) {
    }

    if (!value) {
        throw std::runtime_error(a.Text + ": '" + a.Value + "' is not an integer from " + std::to_string(std::numeric_limits<T>::min()) + " to " +
            std::to_string(std::numeric_limits<T>::max()));
    }

    edit.add(target_of(a), a.Param, type, field, *value);
    field = *value;
}

void assign_string(Edit& edit, std::string& field, const Assignment& a, const std::string& value) {
    if (value.empty()) {
        throw std::runtime_error(a.Text + ": " + a.Param + " can't be empty");
    }

    edit.add(target_of(a), a.Param, "STRING", field, value);
    field = value;
}

// `siblings` are the entries among which names are unique in the game's files
template<class T>
void assign_name(Edit& edit, T& entry, std::span<T> siblings, const Assignment& a) {
    if (std::ranges::any_of(siblings, [&](const T& other) { return &other != &entry && other.Name == a.Value; })) {
        edit.Warnings.push_back(a.Text + ": another " + a.Kind + " already has that name");
    }

    assign_string(edit, entry.Name, a, a.Value);
}

// Paths of the game are without the extension and never contain a slash
std::string resource_path(const Assignment& a) {
    if (!std::filesystem::path(a.Value).extension().empty()) {
        throw std::runtime_error(a.Text + ": the path is without the extension, e.g. ui\\common\\cursor");
    }

    auto path = a.Value;
    std::ranges::replace(path, '/', '\\');
    return path;
}

// ---- quads of cGUIObjTextureSet ----

std::array<float, 4> parse_four(const std::string& text, const std::string& context, const char* what) {
    const auto numbers = parse_floats(text, context);
    if (numbers.size() != 4) {
        throw std::runtime_error(context + ": " + what);
    }

    return { numbers[0], numbers[1], numbers[2], numbers[3] };
}

GUIRect parse_rect(const std::string& text, const std::string& context) {
    const auto n = parse_four(text, context, "a rect needs 4 comma separated numbers: left,top,right,bottom");
    return { n[0], n[1], n[2], n[3] };
}

// Pixels x, y, width, height -> centers of the outermost texels. A negative size mirrors the picture.
GUIRect parse_pixels(const std::string& text, const std::string& context) {
    const auto [x, y, w, h] = parse_four(text, context, "the pixels need 4 comma separated numbers: x,y,width,height (negative size = mirrored)");
    if (w == 0.0f || h == 0.0f) {
        throw std::runtime_error(context + ": width and height of the pixels can't be 0");
    }

    const auto edges = [](float start, float size) {
        const auto first = start + 0.5f;
        const auto last = start + std::abs(size) - 0.5f;
        return size > 0.0f ? std::pair(first, last) : std::pair(last, first);
    };

    const auto [left, right] = edges(x, w);
    const auto [top, bottom] = edges(y, h);
    return { left, top, right, bottom };
}

std::vector<GUIQuad> quads_of(const GUIFile& file, const Assignment& a) {
    if (a.Index >= file.objects().size()) {
        throw std::runtime_error(a.Text + ": there are only " + std::to_string(file.objects().size()) + " object entries");
    }

    return file.get_quads(a.Index);
}

// "quad:3.Position" -> {3, "Position"}, "quad:3" -> {3, ""}
std::pair<u32, std::string> parse_quad(const Assignment& a, size_t count) {
    const auto rest = a.Param.substr(std::string_view("quad:").size());
    const auto dot = rest.find('.');
    const auto index = parse_index(rest.substr(0, dot), a.Text);
    if (index >= count) {
        throw std::runtime_error(a.Text + ": there is no quad " + std::to_string(index) + " (the last one possible here is " +
            (count == 0 ? std::string("none") : std::to_string(count - 1)) + ")");
    }

    return { index, dot == std::string::npos ? std::string{} : rest.substr(dot + 1) };
}

void assign_quad(Edit& edit, const Assignment& a) {
    require_mhw(edit.File, "Changing quads");

    auto quads = quads_of(edit.File, a);
    const auto [index, field] = parse_quad(a, quads.size());
    auto& quad = quads[index];

    if (field == "Position") {
        const auto rect = parse_rect(a.Value, a.Text);
        edit.add(target_of(a), a.Param, "RECT", rect_to_json(quad.Position), rect_to_json(rect));
        quad.Position = rect;
    } else if (field == "Texel" || field == "Pixels") {
        const auto rect = field == "Texel" ? parse_rect(a.Value, a.Text) : parse_pixels(a.Value, a.Text);
        edit.add(target_of(a), "quad:" + std::to_string(index) + ".Texel", "RECT", rect_to_json(quad.Texel), rect_to_json(rect));
        quad.Texel = rect;
    } else {
        throw std::runtime_error(a.Text + ": quads have no field '" + field + "'. Fields: Position (left,top,right,bottom), "
            "Texel (left,top,right,bottom as stored), Pixels (x,y,width,height)");
    }

    edit.File.set_quads(a.Index, quads);
}

// --add object:12.quad=0,0,64,64@128,0,64,64 or quad:3=... to insert it in front of quad 3
void add_quad(Edit& edit, const Assignment& a) {
    const auto usage = a.Text + ": a new quad is <left,top,right,bottom>@<x,y,width,height of the pixels>, e.g. object:9.quad=0,0,64,64@128,0,64,64";

    auto quads = quads_of(edit.File, a);
    auto index = static_cast<u32>(quads.size());
    if (a.Param != "quad") {
        const auto [position, field] = parse_quad(a, quads.size() + 1);
        if (!field.empty()) {
            throw std::runtime_error(usage);
        }

        index = position;
    }

    const auto at = a.Value.find('@');
    if (at == std::string::npos) {
        throw std::runtime_error(usage);
    }

    const GUIQuad quad = { parse_rect(a.Value.substr(0, at), a.Text), parse_pixels(a.Value.substr(at + 1), a.Text) };
    quads.insert(quads.begin() + index, quad);
    edit.File.set_quads(a.Index, quads);
    edit.add(target_of(a), "quad:" + std::to_string(index), "QUAD", nullptr, quad_to_json(quad), "added");
}

// A single vector of the vertex buffer. The rects in the extend data and the copies that join the quads follow.
void assign_vertex(Edit& edit, const Assignment& a) {
    require_mhw(edit.File, "Changing vertices");

    auto& vertices = edit.File.vertices();
    auto& vertex = entry_of(vertices, a);
    if (a.Param != "Value") {
        throw_unknown_field(a, "Value (4 numbers)");
    }

    const auto n = parse_four(a.Value, a.Text, "a vertex needs 4 comma separated numbers");
    const vector4 value = { n[0], n[1], n[2], n[3] };

    for (auto& object : edit.File.objects()) {
        if (object.Type != ObjectType::cGUIObjTextureSet || object.ExtendData.TextureSet.DataNum == 0) {
            continue;
        }

        const auto first = object.ExtendData.TextureSet.VertexIndex * 2;
        const auto count = object.ExtendData.TextureSet.DataNum;
        if (a.Index < first || a.Index >= first + (count * 6 - 2) * 2) {
            continue;
        }

        const auto quad = (a.Index - first) / 12;
        const auto part = (a.Index - first) % 12; // 0-7: position and texel of the 4 corners, 8-11: copies
        if (part >= 8) {
            throw std::runtime_error(a.Text + ": this is a copy that joins two quads, change vertex " +
                std::to_string(part < 10 ? a.Index - 2 : a.Index + 2) + " instead");
        }

        if (part >= 6 && quad + 1 < count) {
            vertices[a.Index + 2].V = value;
        } else if (part < 2 && quad > 0) {
            vertices[a.Index - 2].V = value;
        }

        if (part == 0 || part == 6) {
            auto rects = object.ExtendData.get_quad_rects();
            (part == 0 ? rects[quad].Left : rects[quad].Right) = value.x;
            (part == 0 ? rects[quad].Top : rects[quad].Bottom) = edit.File.is_3d() ? -value.y : value.y;
            object.ExtendData.set_quad_rects(rects);
        }

        break;
    }

    const auto to_json = [](const vector4& v) { return json::array({ float_to_json(v.x), float_to_json(v.y), float_to_json(v.z), float_to_json(v.w) }); };
    edit.add(target_of(a), a.Param, "VECTOR", to_json(vertex.V), to_json(value));
    vertex.V = value;
}

// ---- keys ----

void assign_key(Edit& edit, const Assignment& a) {
    auto& file = edit.File;
    require_mhw(file, "Changing keys");

    auto& key = entry_of(file.keys(), a);
    const auto it = std::ranges::find_if(file.params(), [&](const GUIParam& p) { return p.KeyIndex <= a.Index && a.Index - p.KeyIndex < p.ValueCount; });
    if (it == file.params().end()) {
        throw std::runtime_error(a.Text + ": the key doesn't belong to a param (corrupt file?)");
    }

    auto& param = *it;
    const auto index_in_param = a.Index - param.KeyIndex;
    const auto current = [&](const char* field) -> json {
        const auto keys = param_to_json(file, param)["keys"];
        return keys[index_in_param].contains(field) ? keys[index_in_param][field] : json(nullptr);
    };

    const bool execution = !file.instances().empty() && param.Index >= file.get_execution_param_start();
    if (execution && a.Param != "Value") {
        throw std::runtime_error(a.Text + ": this key tells whether an instance runs in the flow " + std::to_string(key.Data.Bitfield.Frame) + ", only its Value can be changed");
    }

    if (a.Param == "Frame") {
        auto old_value = current("frame");
        const auto frame = parse_index(a.Value, a.Text);
        if (frame > INT16_MAX) {
            throw std::runtime_error(a.Text + ": the frame is too large (32767)");
        }

        const auto owner = std::ranges::find_if(file.object_sequences(), [&](const GUIObjectSequence& s) { return s.ParamIndex <= param.Index && param.Index - s.ParamIndex < s.ParamNum; });
        if (owner != file.object_sequences().end()) {
            edit.ObjectSequences.try_emplace(owner->Index, last_frame(file, owner->ParamIndex, owner->ParamNum));
        }

        edit.KeyParams.insert(param.Index);
        key.Data.Bitfield.Frame = frame;
        edit.add(target_of(a), a.Param, "U24", std::move(old_value), current("frame"));
    } else if (a.Param == "Mode") {
        auto old_value = current("mode");
        const auto mode = parse_key_mode(a.Value, param.Type, a.Text);
        key.Data.Bitfield.Mode_ = static_cast<u32>(mode);
        if (mode != KeyMode::HERMITE2) {
            parse_curve(key, "none", a.Text);
        }

        edit.add(target_of(a), a.Param, "KEYMODE", std::move(old_value), current("mode"));
    } else if (a.Param == "Value") {
        auto old_value = current("value");
        assign_param_value(param, index_in_param, a.Value, a.Text);
        edit.add(target_of(a), a.Param, enum_to_string(param.Type), std::move(old_value), current("value"));
    } else if (a.Param == "Curve") {
        if (static_cast<KeyMode>(key.Data.Bitfield.Mode_) != KeyMode::HERMITE2) {
            throw std::runtime_error(a.Text + ": only keys with the mode HERMITE2 have a curve, assign the Mode first");
        }

        auto old_value = current("curve");
        parse_curve(key, a.Value, a.Text);
        edit.add(target_of(a), a.Param, "CURVE", std::move(old_value), current("curve"));
    } else {
        throw_unknown_field(a, "Frame, Mode, Value, Curve");
    }
}

// ---- init params that depend on others ----

std::span<GUIInitParam> init_params_of(GUIFile& file, const Assignment& a) {
    if (a.Kind == "object") return params_of(file, file.objects(), a);
    if (a.Kind == "instance") return params_of(file, file.instances(), a);
    return params_of(file, file.object_sequences(), a);
}

// Replaces `erase` init params of the entry at `position` and updates what depends on them
void splice_init_params(Edit& edit, const Assignment& a, u32 position, u32 erase, std::vector<GUIInitParam> items) {
    auto& file = edit.File;
    if (a.Kind == "object") {
        file.splice_init_params(file.objects()[a.Index], position, erase, std::move(items));
        file.update_animated_params(a.Index);
        edit.Rules.emplace(false, a.Index);
    } else if (a.Kind == "instance") {
        file.splice_init_params(file.instances()[a.Index], position, erase, std::move(items));
        edit.Rules.emplace(true, a.Index);
    } else {
        file.splice_init_params(file.object_sequences()[a.Index], position, erase, std::move(items));
        file.update_animated_params(find_object_sequence(file, a.Index).Object);
    }
}

// Throws if a sequence or flow changes the param of the object / instance
void check_not_animated(GUIFile& file, const Assignment& a, const std::string& name) {
    if (a.Kind == "object") {
        const auto anim_index = file.find_object_animation(a.Index);
        if (anim_index < 0) {
            return;
        }

        const auto& anim = file.animations()[anim_index];
        const auto first = file.objects()[a.Index].ObjectSequenceIndex;
        for (u32 i = 0; i < anim.SequenceNum; ++i) {
            const auto& sequence = file.object_sequences().at(first + i);
            const bool animated = file.find_param(sequence, name) != nullptr;
            if (animated || file.find_init_param(sequence, name)) {
                const auto& sequence_name = file.sequences().at(anim.SequenceIndex + i).Name;
                throw std::runtime_error(a.Text + ": that removes " + target_of(a) + "." + name + ", but the sequence '" + sequence_name + "' changes it. Remove that first: " +
                    (animated ? "animate " + target_of(a) + "." + name + " --sequence " + sequence_name + " --remove" : "set --remove objseq:" + std::to_string(first + i) + "." + name));
            }
        }
    } else if (a.Kind == "instance") {
        const auto id = file.instances()[a.Index].ID;
        for (const auto& flow : file.flows()) {
            if (flow.Type == FlowType::PROCESS && flow.FlowProcessIndex < file.flow_processes().size() &&
                std::ranges::any_of(file.get_params(file.flow_processes()[flow.FlowProcessIndex]), [&](const GUIParam& p) { return p.ParentID == id && p.Name == name; })) {
                throw std::runtime_error(a.Text + ": that removes " + target_of(a) + "." + name + ", but the flow '" + flow.Name + "' changes it. Remove that first: animate " +
                    target_of(a) + "." + name + " --flow " + flow.Name + " --remove");
            }
        }
    }
}

ObjectType type_of(const GUIFile& file, const Assignment& a) {
    return a.Kind == "object" ? file.objects()[a.Index].Type : file.instances()[a.Index].Type;
}

// Adds and removes init params so that the entry has the ones of the variant. Reported as "auto".
void change_variant(Edit& edit, const Assignment& a, GUIParamGroup group, u32 variant) {
    const auto params = init_params_of(edit.File, a);
    const std::vector<GUIInitParam> before(params.begin(), params.end());
    auto after = before;
    set_param_variant(type_of(edit.File, a), edit.File.is_3d(), after, group, variant);

    const auto report_missing = [&](const std::vector<GUIInitParam>& from, const std::vector<GUIInitParam>& to, bool added) {
        for (const auto& param : from) {
            if (std::ranges::none_of(to, [&](const GUIInitParam& p) { return p.Name == param.Name; })) {
                if (!added) {
                    check_not_animated(edit.File, a, param.Name);
                }

                auto value = init_param_value_to_json(param);
                edit.add(target_of(a), param.Name, enum_to_string(param.Type), added ? json(nullptr) : value, added ? value : json(nullptr), added ? "added" : "removed")["auto"] = true;
            }
        }
    };

    report_missing(before, after, false);
    report_missing(after, before, true);
    if (before.size() != after.size() || !std::ranges::equal(before, after, {}, &GUIInitParam::Name, &GUIInitParam::Name)) {
        splice_init_params(edit, a, 0, static_cast<u32>(before.size()), std::move(after));
    }
}

// ---- fields ----

// Returns false if it isn't a field, i.e. has to be an init param
bool assign_field(Edit& edit, const Assignment& a) {
    auto& file = edit.File;

    if (a.Kind == "texture") {
        auto& tex = texture_of(file, a);
        const auto& field = texture_field(a);

        auto old_value = texture_field_to_json(tex, field.Name);
        assign_texture_field(tex, a);
        if (a.Param == "Path" && !file.is_mhgu()) {
            std::ranges::replace(tex.Path, '/', '\\'); // like in the game's files
        }

        edit.add(target_of(a), a.Param, field.Type, std::move(old_value), texture_field_to_json(tex, field.Name));
        edit.Textures[a.Index].insert(a.Param);
        return true;
    }

    if (a.Kind == "key") {
        assign_key(edit, a);
        return true;
    }

    if (a.Kind == "vertex") {
        assign_vertex(edit, a);
        return true;
    }

    if (a.Kind == "animation") {
        require_mhw(file, "Changing names");
        auto& anim = entry_of(file.animations(), a);
        if (a.Param != "Name") {
            throw_unknown_field(a, "Name");
        }

        assign_name(edit, anim, std::span(file.animations()), a);
        return true;
    }

    if (a.Kind == "sequence") {
        require_mhw(file, "Changing sequences");
        auto& sequence = entry_of(file.sequences(), a);
        if (a.Param == "Name") {
            const auto anim = std::ranges::find_if(file.animations(), [&](const GUIAnimation& x) { return x.SequenceIndex <= a.Index && a.Index - x.SequenceIndex < x.SequenceNum; });
            assign_name(edit, sequence, anim == file.animations().end() ? std::span<GUISequence>{} : std::span(file.sequences()).subspan(anim->SequenceIndex, anim->SequenceNum), a);
        } else if (a.Param == "FrameCount") {
            assign_int(edit, sequence.FrameCount, a, "U32");
        } else {
            throw_unknown_field(a, "Name, FrameCount");
        }

        return true;
    }

    if (a.Kind == "resource" || a.Kind == "general-resource") {
        require_mhw(file, "Changing resources");
        auto& path = a.Kind == "resource" ? entry_of(file.resources(), a).Path : entry_of(file.general_resources(), a).Path;
        if (a.Param != "Path") {
            throw_unknown_field(a, "Path");
        }

        assign_string(edit, path, a, resource_path(a));
        return true;
    }

    // Objects, instances and object sequences have init params as well. None of the game's has the name of one of these fields.
    if (a.Kind == "objseq" && (a.Param == "FrameCount" || a.Param == "LoopStart" || a.Param == "Attr")) {
        require_mhw(file, "Changing object sequences");
        auto& sequence = entry_of(file.object_sequences(), a);
        if (a.Param == "Attr") {
            assign_int(edit, sequence.Attr, a, "U16");
            return true;
        }

        auto& field = a.Param == "FrameCount" ? sequence.FrameCount : sequence.LoopStart;
        assign_int(edit, field, a, "S16");
        if (field < 0) {
            throw std::runtime_error(a.Text + ": can't be negative");
        }

        return true;
    }

    if (a.Kind == "instance" && a.Param == "Name") {
        require_mhw(file, "Changing names");
        assign_name(edit, entry_of(file.instances(), a), std::span(file.instances()), a);
        return true;
    }

    if (a.Kind != "object") {
        return false;
    }

    auto& object = entry_of(file.objects(), a);
    if (a.Param == "Name") {
        require_mhw(file, "Changing names");
        const auto anim = file.find_object_animation(a.Index);
        assign_name(edit, object, anim < 0 ? std::span<GUIObject>{} :
            std::span(file.objects()).subspan(file.animations()[anim].RootObjectIndex, file.animations()[anim].ObjectNum), a);
        return true;
    }

    if (a.Param.starts_with("quad:")) {
        assign_quad(edit, a);
        return true;
    }

    if (object.Type == ObjectType::cGUIObjChildAnimationRoot && (a.Param == "AnimationId" || a.Param == "GUIResourceId")) {
        require_mhw(file, "Changing extend data");
        auto& child = object.ExtendData.ChildAnimationRoot;
        assign_int(edit, a.Param == "AnimationId" ? child.AnimationId : child.GUIResourceId, a, "S32");
        edit.ChildRoots.insert(a.Index);
        return true;
    }

    return false;
}

void assign(Edit& edit, const Assignment& a) {
    if (assign_field(edit, a)) {
        return;
    }

    const auto params = init_params_of(edit.File, a);
    const auto it = std::ranges::find_if(params, [&](const GUIInitParam& p) { return p.Name == a.Param; });
    if (it == params.end()) {
        std::string names;
        for (const auto& p : params) {
            names += (names.empty() ? "" : ", ") + p.Name;
        }

        throw std::runtime_error(a.Text + ": " + a.Kind + " " + std::to_string(a.Index) + " has no init param '" + a.Param +
            "' (see --add). It has: " + (names.empty() ? "none" : names));
    }

    const auto old_value = init_param_value_to_json(*it);
    assign_init_param(*it, a.Value, a.Text);
    edit.add(target_of(a), a.Param, enum_to_string(it->Type), old_value, init_param_value_to_json(*it));

    // The value decides about other params
    if (a.Kind != "objseq" && !edit.File.is_mhgu() && (a.Param == "ColorControl" || a.Param == "Mask")) {
        change_variant(edit, a, a.Param == "Mask" ? GUIParamGroup::Mask : GUIParamGroup::ColorControl, it->Value32);
    }
}

// ---- --add / --remove ----

void require_init_params(const Assignment& a) {
    if (a.Kind != "object" && a.Kind != "instance" && a.Kind != "objseq") {
        throw std::runtime_error(a.Text + ": only objects, instances and object sequences (objseq) have params to add or remove");
    }
}

// Which params an entry has to have follows from its type and other params, so this only does something for the ones of a group
bool add_param_of_group(Edit& edit, const Assignment& a, const GUIParamTemplate& t) {
    switch (t.Group) {
    case GUIParamGroup::None:
        return false;
    case GUIParamGroup::ColorControl:
    case GUIParamGroup::Mask: {
        const auto control = t.Group == GUIParamGroup::Mask ? "Mask" : "ColorControl";
        const auto params = init_params_of(edit.File, a);
        const auto it = std::ranges::find_if(params, [&](const GUIInitParam& p) { return p.Name == control; });
        if (it != params.end() && t.is_in_variant(it->Value32)) {
            return false; // it was missing
        }

        std::string values;
        for (u32 v = 0; v < 32; ++v) {
            if (t.is_in_variant(v)) {
                auto param = make_typed_param(ParamType::INIT_INT, control);
                param.Value32 = v;
                const auto name = init_param_enum_name(param);
                values += (values.empty() ? "" : " or ") + (name ? std::string(name) : std::to_string(v));
            }
        }

        throw std::runtime_error(a.Text + ": " + a.Param + " only exists if " + control + " is " + values + ". Assign that (" + target_of(a) + "." + control +
            "=...), it adds the param");
    }
    default:
        break;
    }

    // One of several sets of color params
    std::vector<u32> variants;
    std::string partners;
    for (const auto& other : *get_param_templates(type_of(edit.File, a))) {
        if (other.Group == t.Group && (other.Variants & t.Variants) != 0 && std::string_view(other.Name) != t.Name) {
            partners += (partners.empty() ? "" : " or ") + std::string(other.Name);
        }
    }

    for (u32 v = 0; v < 32; ++v) {
        if (t.is_in_variant(v)) {
            variants.push_back(v);
        }
    }

    if (variants.size() != 1) {
        throw std::runtime_error(a.Text + ": " + a.Param + " exists together with " + partners + ", add one of those instead");
    }

    change_variant(edit, a, t.Group, variants.front());

    const auto params = init_params_of(edit.File, a);
    const auto it = std::ranges::find_if(params, [&](const GUIInitParam& p) { return p.Name == a.Param; });
    assign_init_param(*it, a.Value, a.Text);
    for (auto& change : edit.Changes) {
        if (change["target"] == target_of(a) && change["param"] == a.Param && change.contains("added")) {
            change["new"] = init_param_value_to_json(*it);
            change.erase("auto");
        }
    }

    return true;
}

void add_entry(Edit& edit, const Assignment& a) {
    auto& file = edit.File;
    require_mhw(file, "--add");

    if (a.Kind == "object" && (a.Param == "quad" || a.Param.starts_with("quad:"))) {
        add_quad(edit, a);
        return;
    }

    require_init_params(a);

    // object:12.PosX or, with the type, object:12.PosX:FLOAT
    auto name = a.Param;
    std::optional<ParamType> type;
    if (const auto colon = name.rfind(':'); colon != std::string::npos) {
        type = parse_param_type(name.substr(colon + 1));
        if (!type) {
            throw std::runtime_error(a.Text + ": unknown param type '" + name.substr(colon + 1) + "', use the type names of dump (FLOAT, VECTOR, INIT_INT, ...)");
        }

        name = name.substr(0, colon);
    }

    const auto params = init_params_of(file, a);
    if (std::ranges::any_of(params, [&](const GUIInitParam& p) { return p.Name == name; })) {
        throw std::runtime_error(a.Text + ": " + a.Kind + " " + std::to_string(a.Index) + " already has the init param '" + name + "', assign it without --add");
    }

    std::optional<ParamType> known;
    u32 position = 0;
    if (a.Kind == "objseq") {
        // Gives a param of the object another value while the sequence plays
        const auto place = find_object_sequence(file, a.Index);
        const auto param = file.find_init_param(file.objects()[place.Object], name);
        if (!param) {
            throw std::runtime_error(a.Text + ": the object it belongs to (object:" + std::to_string(place.Object) + ") has no init param '" + name + "'");
        }

        if (!is_animatable(param->Type)) {
            throw std::runtime_error(a.Text + ": " + enum_to_string(param->Type) + " params can't be changed by a sequence");
        }

        if (file.find_param(file.object_sequences()[a.Index], name)) {
            throw std::runtime_error(a.Text + ": the object sequence animates '" + name + "' already, use animate to change or remove that");
        }

        known = param->Type;
        position = static_cast<u32>(std::ranges::find_if(params, [&](const GUIInitParam& p) { return p.Name > name; }) - params.begin()); // sorted by name
    } else {
        const auto entry_type = type_of(file, a);
        if (const auto t = find_param_template(entry_type, name)) {
            if (!t->is_in(file.is_3d())) {
                throw std::runtime_error(a.Text + ": " + enum_to_string(entry_type) + " only has '" + name + "' in " + (file.is_3d() ? "files that aren't 3D" : "3D files") + " (header attr & 2)");
            }

            auto untyped = a;
            untyped.Param = name;
            if (add_param_of_group(edit, untyped, *t)) {
                return;
            }

            known = t->Type;
        }

        position = init_param_position(params, entry_type, name);
    }

    if (type && known && *type != *known) {
        throw std::runtime_error(a.Text + ": '" + name + "' has the type " + enum_to_string(*known));
    }

    if (!type && !known) {
        throw std::runtime_error(a.Text + ": no " + enum_to_string(type_of(file, a)) + " in the game's files has a param '" + name +
            "'. If you are sure that it exists, give its type: " + target_of(a) + "." + name + ":FLOAT=" + a.Value);
    }

    auto param = make_typed_param(known ? *known : *type, name);
    assign_init_param(param, a.Value, a.Text);
    edit.add(target_of(a), name, enum_to_string(param.Type), nullptr, init_param_value_to_json(param), "added");
    splice_init_params(edit, a, position, 0, { param });
}

void remove_init_param(Edit& edit, const Assignment& a) {
    auto& file = edit.File;
    require_mhw(file, "--remove");
    require_init_params(a);

    const auto params = init_params_of(file, a);
    const auto it = std::ranges::find_if(params, [&](const GUIInitParam& p) { return p.Name == a.Param; });
    if (it == params.end()) {
        throw std::runtime_error(a.Text + ": " + a.Kind + " " + std::to_string(a.Index) + " has no init param '" + a.Param + "'" +
            (a.Kind == "objseq" ? " (key frames are removed with animate --remove)" : ""));
    }

    if (a.Kind != "objseq") {
        if (const auto t = find_param_template(type_of(file, a), a.Param); t && t->Group != GUIParamGroup::None && t->is_in(file.is_3d())) {
            const std::vector<GUIInitParam> all(params.begin(), params.end());
            if (const auto variant = get_param_variant(type_of(file, a), file.is_3d(), all, t->Group); variant && t->is_in_variant(*variant)) {
                throw std::runtime_error(a.Text + ": " + a.Param + " can't be removed on its own. " +
                    (t->Group == GUIParamGroup::ColorControl ? "It belongs to the value of ColorControl, assign another one"
                        : t->Group == GUIParamGroup::Mask ? "It belongs to the value of Mask, assign another one"
                        : "The entry needs one set of color params, --add of a param of another set replaces them"));
            }
        }

        check_not_animated(file, a, a.Param);
    }

    edit.add(target_of(a), a.Param, enum_to_string(it->Type), init_param_value_to_json(*it), nullptr, "removed");
    splice_init_params(edit, a, static_cast<u32>(it - params.begin()), 1, {});
}

// The quads of all --remove together, so that every index is the one before removing any
void remove_quads(Edit& edit, const std::vector<Assignment>& removed) {
    std::map<u32, std::set<u32, std::greater<>>> indices;
    for (const auto& a : removed) {
        require_mhw(edit.File, "--remove");
        const auto [index, field] = parse_quad(a, quads_of(edit.File, a).size());
        if (!field.empty()) {
            throw std::runtime_error(a.Text + ": quads are removed as a whole, object:<index>.quad:<index>");
        }

        indices[a.Index].insert(index);
    }

    for (const auto& [object, quad_indices] : indices) {
        auto quads = edit.File.get_quads(object);
        for (const auto index : quad_indices) {
            edit.add("object:" + std::to_string(object), "quad:" + std::to_string(index), "QUAD", quad_to_json(quads[index]), nullptr, "removed");
            quads.erase(quads.begin() + index);
        }

        edit.File.set_quads(object, quads);
    }
}

// ---- what follows from the changes ----

void check_child_root(const GUIFile& file, u32 index) {
    const auto& child = file.objects()[index].ExtendData.ChildAnimationRoot;
    const auto target = "object:" + std::to_string(index);

    std::string ids;
    if (child.GUIResourceId == -1) {
        if (child.AnimationId == -1 || std::ranges::any_of(file.animations(), [&](const GUIAnimation& a) { return a.ID == static_cast<u32>(child.AnimationId); })) {
            return;
        }

        for (const auto& a : file.animations()) {
            ids += (ids.empty() ? "" : ", ") + std::to_string(a.ID) + " (" + a.Name + ")";
        }

        throw std::runtime_error(target + ".AnimationId: the file has no animation with the ID " + std::to_string(child.AnimationId) + ". IDs: " + ids +
            ". For an animation of another file assign GUIResourceId as well");
    }

    if (std::ranges::none_of(file.resources(), [&](const GUIResource& r) { return r.ID == static_cast<u32>(child.GUIResourceId); })) {
        for (const auto& r : file.resources()) {
            ids += ", " + std::to_string(r.ID) + " (" + r.Path + ")";
        }

        throw std::runtime_error(target + ".GUIResourceId: the file has no resource with the ID " + std::to_string(child.GUIResourceId) +
            ". IDs: -1 (an animation of this file)" + ids);
    }
}

void finish(Edit& edit) {
    auto& file = edit.File;

    for (const auto index : edit.KeyParams) {
        const auto& param = file.params()[index];
        for (u32 k = param.KeyIndex + 1; k < param.KeyIndex + param.ValueCount; ++k) {
            const u32 previous = file.keys()[k - 1].Data.Bitfield.Frame;
            const u32 frame = file.keys()[k].Data.Bitfield.Frame;
            if (frame < previous) {
                throw std::runtime_error("The frames of " + param.Name + " have to be ascending, key:" + std::to_string(k) + " has frame " +
                    std::to_string(frame) + " and the key in front of it " + std::to_string(previous));
            }
        }
    }

    // An explicitly assigned FrameCount wins
    for (const auto& [index, old_last] : edit.ObjectSequences) {
        const auto target = "objseq:" + std::to_string(index);
        if (std::ranges::none_of(edit.Changes, [&](const json& c) { return c["target"] == target && c["param"] == "FrameCount"; })) {
            update_object_sequence_length(file, index, old_last, edit.Changes);
        }
    }

    if (!edit.KeyParams.empty()) {
        update_flow_lengths(file, edit.Changes);
    }

    for (const auto index : edit.ChildRoots) {
        check_child_root(file, index);
    }

    for (const auto& [instance, index] : edit.Rules) {
        for (auto& problem : check_init_param_rules(file, index, instance)) {
            edit.Warnings.push_back(std::move(problem));
        }
    }
}

int run_set(const argparse::ArgumentParser& command) {
    const auto input = std::filesystem::path(command.get<std::string>("file"));
    const auto settings = get_save_settings(command);

    check_save_arguments(command);

    const auto list = [&](const char* name) { return command.present<std::vector<std::string>>(name).value_or(std::vector<std::string>{}); };
    const auto assignments = list("assignments");
    const auto added = list("--add");
    const auto removed = list("--remove");
    if (assignments.empty() && added.empty() && removed.empty()) {
        throw std::runtime_error("Say what to change: <assignment>..., --add <assignment> or --remove <target>");
    }

    const auto file = load_gui_file(input);
    Edit edit{ *file };

    for (const auto& text : added) {
        add_entry(edit, parse_assignment(text));
    }

    for (const auto& text : assignments) {
        assign(edit, parse_assignment(text));
    }

    std::vector<Assignment> removed_quads;
    for (const auto& text : removed) {
        const auto a = parse_assignment(text, false);
        if (a.Kind == "object" && a.Param.starts_with("quad:")) {
            removed_quads.push_back(a);
        } else {
            remove_init_param(edit, a);
        }
    }

    remove_quads(edit, removed_quads);

    const bool fit = command.get<bool>("--fit-textures");
    std::unique_ptr<OffscreenRenderer> gfx; // created when --fit-textures has to load a texture
    for (const auto& [index, fields] : edit.Textures) {
        derive_texture_fields(*file, index, fields, fit, settings, gfx, edit.Changes);
    }

    finish(edit);

    json result = { { "changes", std::move(edit.Changes) } };
    if (!edit.Warnings.empty()) {
        result["warnings"] = std::move(edit.Warnings);
    }

    save_result(*file, command, input, result);

    print_json(result, command.get<bool>("--compact"));
    return 0;
}

// ---------------------------------------------------------------------------------------------------------------------
// roundtrip
// ---------------------------------------------------------------------------------------------------------------------

std::vector<char> read_bytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

json dump_everything(const GUIFile& file, const Settings& settings) {
    DumpOptions options;
    options.Sections.insert(DUMP_SECTIONS.begin(), DUMP_SECTIONS.end());

    auto result = dump_file(file, options, settings);
    result["header"].erase("revisionTime"); // the writer stamps the time of saving
    return result;
}

int run_roundtrip(const argparse::ArgumentParser& command) {
    const auto input = std::filesystem::path(command.get<std::string>("file"));
    const auto settings = get_save_settings(command);

    const auto file = load_gui_file(input);

    const bool keep = command.is_used("--output");
    const auto output = keep
        ? std::filesystem::path(command.get<std::string>("--output"))
        : std::filesystem::temp_directory_path() / ("mhw-gui-cli-roundtrip-" + std::to_string(_getpid()) + ".gui");

    {
        BinaryWriter writer(output);
        file->save_to(writer, settings);
    }

    struct Cleanup {
        std::filesystem::path Path;
        bool Keep;
        ~Cleanup() {
            if (!Keep) {
                std::error_code ignored;
                std::filesystem::remove(Path, ignored);
            }
        }
    } cleanup{ output, keep };

    const auto reloaded = load_gui_file(output);

    // Same content after writing and reading again?
    const auto before = dump_everything(*file, settings);
    const auto after = dump_everything(*reloaded, settings);
    const bool same_content = before == after;

    json differences = json::array();
    if (!same_content) {
        for (const auto& op : json::diff(before, after)) {
            if (differences.size() >= 20) {
                break;
            }

            differences.push_back(op);
        }
    }

    // Same bytes?
    const auto original_bytes = read_bytes(input);
    const auto written_bytes = read_bytes(output);

    size_t different_bytes = 0;
    std::optional<size_t> first_difference;
    bool only_revision_time = true;
    for (size_t i = 0; i < std::max(original_bytes.size(), written_bytes.size()); ++i) {
        const bool equal = i < original_bytes.size() && i < written_bytes.size() && original_bytes[i] == written_bytes[i];
        if (!equal) {
            ++different_bytes;
            first_difference = first_difference.value_or(i);
            only_revision_time &= !file->is_mhgu() && i >= 16 && i < 24; // MHW: time_t revisionDate at 0x10
        }
    }

    json result = {
        { "format", format_name(*file) },
        { "originalSize", original_bytes.size() },
        { "writtenSize", written_bytes.size() },
        { "identicalBytes", different_bytes == 0 },
        { "identicalExceptRevisionTime", different_bytes != 0 && only_revision_time },
        { "differentBytes", different_bytes },
        { "firstDifferentByte", first_difference ? json(*first_difference) : json(nullptr) },
        { "sameContentAfterReload", same_content },
    };

    if (!differences.empty()) {
        result["contentDifferences"] = std::move(differences); // JSON patch, original -> reloaded
    }

    if (keep) {
        result["output"] = std::filesystem::absolute(output).generic_string();
    }

    print_json(result, command.get<bool>("--compact"));
    return same_content ? 0 : 3;
}

} // namespace

Command make_set_command() {
    auto parser = std::make_unique<argparse::ArgumentParser>("set");
    parser->add_description(
        "Changes what the entries of a file consist of and saves the file. An assignment is <kind>:<index>.<param>=<value>:\n"
        "  object:12.PosX=100   object:12.VertexColor=255,128,0,255   object:12.BlendState=Add   instance:0.Visible=false\n"
        "  texture:17.Path=ui\\road\\coin   object:12.Name=title   sequence:4.FrameCount=30   object:9.quad:2.Pixels=0,0,64,64\n"
        "object / instance / objseq: init params, object / instance: Name, objseq: Attr, LoopStart, FrameCount. object: "
        "quad:<n>.Position|Texel|Pixels of texture sets, AnimationId and GUIResourceId of child animations. animation: Name. "
        "sequence: Name, FrameCount. resource / general-resource: Path. key: Frame, Mode, Value, Curve. vertex: Value.\n"
        "Floats and integers are plain numbers (integers can be hex, references like Texture use -1 for none), booleans are "
        "true / false, vectors are 4 comma separated numbers (colors 0-255), enums take their number or name. "
        "Indices come from the tree / dump commands.\n"
        "Texture fields: Path and Name (strings, the path without extension), Left, Top, Width, Height (0-65535), InvSize (2 "
        "numbers) and Clamp (4 numbers). The texture index is the position in dump --section textures. Assigning Width or "
        "Height sets InvSize to 1/Width, 1/Height unless InvSize is assigned too.\n"
        "--add happens before the assignments, --remove after them.");
    parser->add_argument("file").help("The .gui file");
    parser->add_argument("assignments").help("What to change").nargs(argparse::nargs_pattern::any);
    parser->add_argument("--add").metavar("ASSIGNMENT").append()
        .help("objseq:40.PosX=5 gives a param of the object another value while that sequence plays. object:12.VertexColorLeft=255,0,0,255 "
            "replaces the color params by the set this one belongs to. object:9.quad=<left,top,right,bottom>@<x,y,width,height of the pixels> "
            "adds a quad to a texture set, quad:2=... inserts it in front of quad 2. Can be repeated");
    parser->add_argument("--remove").metavar("TARGET").append()
        .help("Removes an init param (objseq:40.PosX) or a quad (object:9.quad:2). Can be repeated");
    add_save_arguments(*parser);
    parser->add_argument("--fit-textures")
        .help("For every texture whose Path is assigned: load the file (--native / --chunk / Config.toml) and set Left/Top to 0, "
            "Width/Height and InvSize from it, like the editor's Populate dimensions. Fields assigned explicitly win. "
            "A missing file is an error")
        .flag();
    add_resource_arguments(*parser);
    add_output_arguments(*parser);

    return { std::move(parser), run_set };
}

Command make_roundtrip_command() {
    auto parser = std::make_unique<argparse::ArgumentParser>("roundtrip");
    parser->add_description(
        "Loads a .gui file, saves it again, loads the result and compares: the bytes (the writer doesn't reproduce every file "
        "byte for byte) and the parsed content. Exit code 3 if the content differs, i.e. saving would lose or change something. "
        "Use it to check that the editor's writer handles a file before relying on the set command.");
    parser->add_argument("file").help("The .gui file");
    parser->add_argument("-o", "--output").metavar("GUI").help("Keep the written file here");
    parser->add_argument("--no-dedupe").help("Write one key value entry per reference instead of sharing identical values").flag();
    add_resource_arguments(*parser);
    add_output_arguments(*parser);

    return { std::move(parser), run_roundtrip };
}

} // namespace cli
