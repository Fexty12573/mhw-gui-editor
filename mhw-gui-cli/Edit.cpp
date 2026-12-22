#include "pch.h"
#include "Edit.h"
#include "Json.h"
#include "Values.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace cli {

void require_mhw(const GUIFile& file, const char* what) {
    if (file.is_mhgu()) {
        throw std::runtime_error(std::string(what) + " is only supported for MHW files: writing a MHGU file loses content (see roundtrip)");
    }
}

u32 parse_index(const std::string& text, const std::string& context) {
    u32 value = 0;
    const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || ec != std::errc{} || ptr != text.data() + text.size()) {
        throw std::runtime_error(context + ": '" + text + "' is not an index");
    }

    return value;
}

// ---------------------------------------------------------------------------------------------------------------------
// Init params
// ---------------------------------------------------------------------------------------------------------------------

namespace {

constexpr std::array PARAM_TYPES = {
    ParamType::INT, ParamType::FLOAT, ParamType::BOOL, ParamType::VECTOR, ParamType::RESOURCE, ParamType::STRING, ParamType::TEXTURE,
    ParamType::FONT, ParamType::MESSAGE, ParamType::VARIABLE, ParamType::ANIMATION, ParamType::EVENT, ParamType::GUIRESOURCE,
    ParamType::FONT_FILTER, ParamType::ANIMEVENT, ParamType::SEQUENCE, ParamType::INIT_BOOL, ParamType::INIT_INT,
    ParamType::GENERALRESOURCE, ParamType::INIT_INT32,
};

template<class T>
std::vector<std::string> check_rules(const GUIFile& file, const T& entry, const std::string& target) {
    const auto templates = get_param_templates(entry.Type);
    if (!templates) {
        return {};
    }

    const auto first = file.init_params().begin() + entry.InitParamIndex;
    const std::vector<GUIInitParam> params(first, first + entry.InitParamNum);
    const std::string type = enum_to_string(entry.Type);

    std::vector<std::string> problems;
    for (const auto& t : *templates) {
        const bool exists = std::ranges::any_of(params, [&](const GUIInitParam& p) { return p.Name == t.Name; });
        const auto variant = get_param_variant(entry.Type, file.is_3d(), params, t.Group);
        const bool wanted = t.is_in(file.is_3d()) && (t.Group == GUIParamGroup::None || (variant && t.is_in_variant(*variant)));
        if (exists != wanted) {
            problems.push_back(target + (wanted ? " has no " : " has a ") + t.Name + ", unlike every " + type + " in the game's files. Use --" +
                (wanted ? "add " : "remove ") + target + "." + t.Name + (wanted ? "=<value>" : ""));
        }
    }

    for (const auto& param : params) {
        if (std::ranges::none_of(*templates, [&](const GUIParamTemplate& t) { return param.Name == t.Name; })) {
            problems.push_back(target + " has a " + param.Name + ", no " + type + " in the game's files does");
        }
    }

    return problems;
}

} // namespace

GUIInitParam make_typed_param(ParamType type, const std::string& name) {
    return make_init_param(GUIParamTemplate{ .Name = name.c_str(), .Type = type });
}

std::optional<ParamType> parse_param_type(const std::string& text) {
    const auto it = std::ranges::find_if(PARAM_TYPES, [&](ParamType type) { return text == enum_to_string(type); });
    return it == PARAM_TYPES.end() ? std::nullopt : std::optional(*it);
}

const GUIParamTemplate* find_param_template(ObjectType type, const std::string& name) {
    const auto templates = get_param_templates(type);
    if (!templates) {
        return nullptr;
    }

    const auto it = std::ranges::find_if(*templates, [&](const GUIParamTemplate& t) { return name == t.Name; });
    return it == templates->end() ? nullptr : &*it;
}

u32 init_param_position(std::span<const GUIInitParam> params, ObjectType type, const std::string& name) {
    const auto rank = [&](const std::string& n) { // params that aren't in the template go last
        const auto templates = get_param_templates(type);
        return templates ? std::ranges::find_if(*templates, [&](const GUIParamTemplate& t) { return n == t.Name; }) - templates->begin() : 0;
    };

    const auto position = rank(name);
    return static_cast<u32>(std::ranges::find_if(params, [&](const GUIInitParam& p) { return rank(p.Name) > position; }) - params.begin());
}

std::vector<std::string> check_init_param_rules(const GUIFile& file, u32 index, bool instance) {
    return instance ? check_rules(file, file.instances().at(index), "instance:" + std::to_string(index))
                    : check_rules(file, file.objects().at(index), "object:" + std::to_string(index));
}

// ---------------------------------------------------------------------------------------------------------------------
// Object sequences
// ---------------------------------------------------------------------------------------------------------------------

ObjectSequencePlace find_object_sequence(const GUIFile& file, u32 object_sequence) {
    for (const auto& anim : file.animations()) {
        for (u32 i = anim.RootObjectIndex; i < anim.RootObjectIndex + anim.ObjectNum && i < file.objects().size(); ++i) {
            const auto first = file.objects()[i].ObjectSequenceIndex;
            if (first <= object_sequence && object_sequence - first < anim.SequenceNum) {
                const auto position = object_sequence - first;
                return { i, static_cast<u32>(&anim - file.animations().data()), position, anim.SequenceIndex + position };
            }
        }
    }

    throw std::runtime_error("Object sequence " + std::to_string(object_sequence) + " doesn't belong to an object (corrupt file?)");
}

u32 find_sequence(const GUIFile& file, const GUIAnimation& animation, const std::string& id_or_name) {
    const auto find = [&](const auto& matches) -> std::optional<u32> {
        for (u32 i = 0; i < animation.SequenceNum; ++i) {
            if (matches(file.sequences().at(animation.SequenceIndex + i))) {
                return i;
            }
        }

        return std::nullopt;
    };

    auto position = find([&](const GUISequence& s) { return std::to_string(s.ID) == id_or_name; });
    if (!position) {
        position = find([&](const GUISequence& s) { return s.Name == id_or_name; });
    }

    if (position) {
        return *position;
    }

    std::string message = "Animation '" + animation.Name + "' has no sequence with the ID or name '" + id_or_name + "'. Sequences (ID: name):";
    for (u32 i = 0; i < animation.SequenceNum; ++i) {
        const auto& sequence = file.sequences().at(animation.SequenceIndex + i);
        message += "\n  " + std::to_string(sequence.ID) + ": " + sequence.Name;
    }

    throw std::runtime_error(message);
}

// ---------------------------------------------------------------------------------------------------------------------
// Key frames
// ---------------------------------------------------------------------------------------------------------------------

namespace {

bool is_event(ParamType type) {
    return type == ParamType::EVENT || type == ParamType::ANIMEVENT;
}

bool is_interpolated(ParamType type) {
    return type == ParamType::FLOAT || type == ParamType::VECTOR || type == ParamType::INT;
}

// The modes that exist in the game's files, per kind of value
std::vector<KeyMode> modes_of(ParamType type) {
    if (is_event(type)) {
        return { KeyMode::TRIGGER_0 };
    }

    if (is_interpolated(type)) {
        return { KeyMode::CONSTANT_0, KeyMode::LINEAR_0, KeyMode::EASEIN, KeyMode::EASEOUT, KeyMode::HERMITE_0, KeyMode::HERMITE2 };
    }

    return { KeyMode::CONSTANT_0 };
}

std::string trim(const std::string& text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    return first == std::string::npos ? std::string{} : text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

// Name without the _0 some of the modes have
std::string mode_name(KeyMode mode) {
    std::string name = enum_to_string(mode);
    return name.ends_with("_0") ? name.substr(0, name.size() - 2) : name;
}

struct KeyText {
    std::string Frame;
    std::string Value;
    std::string Mode;   // empty = default
    std::string Curve;  // empty = none
};

// "0=255,255,255,0, 10=255,255,255,255:EASEOUT": a new key starts where there is a "frame=" behind a comma
std::vector<KeyText> split_keys(const std::string& text, const std::string& context) {
    std::vector<std::string> parts;
    std::stringstream stream(text);
    for (std::string part; std::getline(stream, part, ',');) {
        if (parts.empty() || part.contains('=')) {
            parts.push_back(part);
        } else {
            parts.back() += "," + part;
        }
    }

    std::vector<KeyText> keys;
    for (const auto& part : parts) {
        const auto equals = part.find('=');
        if (equals == std::string::npos) {
            throw std::runtime_error(context + ": '" + trim(part) + "' is not a key, expected <frame>=<value>[:<mode>], e.g. 0=0, 10=100:EASEOUT, 30=200");
        }

        KeyText key;
        key.Frame = trim(part.substr(0, equals));
        key.Value = trim(part.substr(equals + 1));
        if (const auto colon = key.Value.find(':'); colon != std::string::npos) {
            key.Mode = trim(key.Value.substr(colon + 1));
            key.Value = trim(key.Value.substr(0, colon));

            // HERMITE2(0/0 0.33/0.75 1/1)
            if (const auto open = key.Mode.find('('); open != std::string::npos && key.Mode.back() == ')') {
                key.Curve = trim(key.Mode.substr(open + 1, key.Mode.size() - open - 2));
                key.Mode = trim(key.Mode.substr(0, open));
            }
        }

        // Vectors are "a, b, c, d" as well
        std::erase(key.Value, ' ');
        keys.push_back(std::move(key));
    }

    return keys;
}

std::string json_to_text(const json& value) {
    if (value.is_string()) {
        return value.get<std::string>();
    }

    if (value.is_array()) {
        std::string result;
        for (const auto& item : value) {
            result += (result.empty() ? "" : ",") + item.dump();
        }

        return result;
    }

    return value.dump();
}

// The way dump prints them
std::vector<KeyText> json_keys(const std::string& text, const std::string& context) {
    std::vector<KeyText> keys;
    try {
        for (const auto& item : json::parse(text)) {
            auto& key = keys.emplace_back();
            key.Frame = item.at("frame").dump();
            key.Value = json_to_text(item.at("value"));
            if (item.contains("mode")) {
                key.Mode = item.at("mode").get<std::string>();
            }

            if (item.contains("curve")) {
                for (const auto& point : item.at("curve")) {
                    key.Curve += (key.Curve.empty() ? "" : " ") + point.at(0).dump() + "/" + point.at(1).dump();
                }
            }
        }
    } catch (const json::exception& e) {
        throw std::runtime_error(context + ": these are not the \"keys\" of a param as dump prints them: " + e.what());
    }

    return keys;
}

} // namespace

bool is_animatable(ParamType type) {
    switch (type) {
    case ParamType::INT: case ParamType::FLOAT: case ParamType::BOOL: case ParamType::VECTOR: case ParamType::TEXTURE:
    case ParamType::EVENT: case ParamType::ANIMEVENT: case ParamType::FONT_FILTER: case ParamType::SEQUENCE: case ParamType::INIT_INT32:
        return true;
    default:
        return false;
    }
}

KeyMode default_key_mode(ParamType type) {
    return is_event(type) ? KeyMode::TRIGGER_0 : is_interpolated(type) ? KeyMode::LINEAR_0 : KeyMode::CONSTANT_0;
}

KeyMode parse_key_mode(const std::string& text, ParamType type, const std::string& context) {
    std::string names;
    for (const auto mode : modes_of(type)) {
        if (text == enum_to_string(mode) || text == mode_name(mode)) {
            return mode;
        }

        names += (names.empty() ? "" : ", ") + mode_name(mode);
    }

    throw std::runtime_error(context + ": '" + text + "' is not a key mode for " + enum_to_string(type) + " params. Modes: " + names);
}

void parse_curve(GUIKey& key, const std::string& text, const std::string& context) {
    // Points that aren't used are (1, 1)
    std::ranges::fill(key.Curve.x, 1.0f);
    std::ranges::fill(key.Curve.y, 1.0f);
    key.CurveOffset = 0;

    if (text == "none") {
        key.Curve.x[0] = key.Curve.y[0] = 0.0f;
        return;
    }

    std::vector<std::pair<float, float>> points;
    std::stringstream stream(text);
    for (std::string point; stream >> point;) {
        const auto slash = point.find('/');
        if (slash == std::string::npos) {
            throw std::runtime_error(context + ": '" + point + "' is not a point of a curve, expected x/y, e.g. 0/0 0.33/0.75 1/1");
        }

        points.emplace_back(parse_float(point.substr(0, slash), context), parse_float(point.substr(slash + 1), context));
    }

    const bool ascending = std::ranges::adjacent_find(points, [](const auto& a, const auto& b) { return a.first >= b.first; }) == points.end();
    if (points.size() < 2 || points.size() > 8 || !ascending || points.front().first != 0.0f || points.back().first != 1.0f) {
        throw std::runtime_error(context + ": a curve needs 2 to 8 points with x ascending from 0 to 1, e.g. 0/0 0.33/0.75 1/1");
    }

    for (size_t i = 0; i < points.size(); ++i) {
        key.Curve.x[i] = points[i].first;
        key.Curve.y[i] = points[i].second;
    }

    key.CurveOffset = 1; // there is one, the writer calculates the offset
}

void assign_param_value(GUIParam& param, size_t index, const std::string& text, const std::string& context) {
    // An init param takes the same values
    auto parsed = make_typed_param(param.Type, param.Name);
    assign_init_param(parsed, text, context);

    std::visit([&](auto& values) {
        using T = typename std::decay_t<decltype(values)>::value_type;
        auto& value = values.at(index);

        if constexpr (std::is_same_v<T, u8>) {
            if (param.Type == ParamType::INIT_INT && parsed.Value32 > UINT8_MAX) {
                throw std::runtime_error(context + ": key values of INIT_INT params are 0-255");
            }

            value = static_cast<u8>(parsed.Value32);
        } else if constexpr (std::is_same_v<T, u32>) {
            value = parsed.Value32;
        } else if constexpr (std::is_same_v<T, f32>) {
            value = parsed.ValueFloat;
        } else if constexpr (std::is_same_v<T, vector4>) {
            value = parsed.ValueVector;
        } else {
            value = parsed.ValueString;
        }
    }, param.Values);
}

Keys parse_keys(const std::string& argument, ParamType type, const std::string& name, const std::string& context) {
    auto text = trim(argument);
    if (text.starts_with('@')) {
        const auto path = std::filesystem::path(text.substr(1));
        std::ifstream in(path, std::ios::binary);
        if (!in) {
            throw std::runtime_error(context + ": can't read the keys from " + path.string());
        }

        text = trim({ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() });
    }

    const auto parts = text.starts_with('[') ? json_keys(text, context) : split_keys(text, context);
    if (parts.empty()) {
        throw std::runtime_error(context + ": there are no keys (use --remove to remove the animation of the param)");
    }

    if (parts.size() > 255) {
        throw std::runtime_error(context + ": " + std::to_string(parts.size()) + " keys, a param can have 255");
    }

    GUIParam param{};
    param.Type = type;
    param.Name = name;
    switch (type) {
    case ParamType::FLOAT: case ParamType::ANIMEVENT: param.Values = std::vector<f32>(parts.size()); break;
    case ParamType::VECTOR: param.Values = std::vector<vector4>(parts.size()); break;
    case ParamType::BOOL: param.Values = std::vector<u8>(parts.size()); break;
    default: param.Values = std::vector<u32>(parts.size()); break;
    }

    Keys result;
    for (size_t i = 0; i < parts.size(); ++i) {
        const auto& part = parts[i];
        const auto key_context = context + ": key " + part.Frame + "=" + part.Value;

        const auto frame = parse_index(part.Frame, key_context + ": the frame");
        if (frame > INT16_MAX) {
            throw std::runtime_error(key_context + ": the frame is too large (32767)");
        }

        if (i > 0 && frame < result.Frames.back().Data.Bitfield.Frame) {
            throw std::runtime_error(key_context + ": the frames have to be ascending");
        }

        auto& key = result.Frames.emplace_back();
        parse_curve(key, "none", key_context);

        const auto mode = part.Mode.empty() ? default_key_mode(type) : parse_key_mode(part.Mode, type, key_context);
        key.Data.Bitfield.Frame = frame;
        key.Data.Bitfield.Mode_ = static_cast<u32>(mode);

        if (!part.Curve.empty()) {
            if (mode != KeyMode::HERMITE2) {
                throw std::runtime_error(key_context + ": only keys with the mode HERMITE2 have a curve");
            }

            parse_curve(key, part.Curve, key_context);
        }

        assign_param_value(param, i, part.Value, key_context);
    }

    result.Values = std::move(param.Values);
    return result;
}

// ---------------------------------------------------------------------------------------------------------------------
// Lengths
// ---------------------------------------------------------------------------------------------------------------------

std::optional<u32> last_frame(const GUIFile& file, u32 first_param, u32 param_count) {
    std::optional<u32> last;
    for (u32 p = first_param; p < first_param + param_count; ++p) {
        const auto& param = file.params().at(p);
        for (u32 k = param.KeyIndex; k < param.KeyIndex + param.ValueCount; ++k) {
            last = std::max(last.value_or(0), static_cast<u32>(file.keys().at(k).Data.Bitfield.Frame));
        }
    }

    return last;
}

json auto_change(const std::string& target, const char* param, const char* type, json old_value, json new_value) {
    return {
        { "target", target }, { "param", param }, { "type", type },
        { "old", std::move(old_value) }, { "new", std::move(new_value) }, { "auto", true },
    };
}

void update_object_sequence_length(GUIFile& file, u32 index, std::optional<u32> old_last, json& changes) {
    auto& sequence = file.object_sequences().at(index);
    const auto new_last = static_cast<s32>(last_frame(file, sequence.ParamIndex, sequence.ParamNum).value_or(0));
    if (new_last > INT16_MAX) {
        throw std::runtime_error("objseq:" + std::to_string(index) + ": the frame of the last key is too large (32767)");
    }

    const s32 old_count = sequence.FrameCount;
    const bool follows_keys = old_last && static_cast<s32>(*old_last) == old_count;
    const auto count = follows_keys ? new_last : std::max(old_count, new_last);
    if (count == old_count) {
        return;
    }

    sequence.FrameCount = static_cast<s16>(count);
    changes.push_back(auto_change("objseq:" + std::to_string(index), "FrameCount", "S16", old_count, count));

    // A loop can't start behind the end, the whole sequence loops then
    if (sequence.LoopStart > count && sequence.LoopStart <= old_count) {
        changes.push_back(auto_change("objseq:" + std::to_string(index), "LoopStart", "S16", sequence.LoopStart, 0));
        sequence.LoopStart = 0;
    }

    if (const bool loops = (sequence.Attr & 1) != 0; !loops && count > old_count) {
        const auto place = find_object_sequence(file, index);
        auto& parent = file.sequences().at(place.Sequence);
        if (parent.FrameCount < static_cast<u32>(count)) {
            changes.push_back(auto_change("sequence:" + std::to_string(place.Sequence), "FrameCount", "U32", parent.FrameCount, count));
            parent.FrameCount = static_cast<u32>(count);
        }
    }
}

void update_flow_lengths(GUIFile& file, json& changes) {
    std::vector<u32> old_counts;
    for (const auto& process : file.flow_processes()) {
        old_counts.push_back(process.TotalFrameCount);
    }

    file.update_flow_frame_counts();
    for (size_t i = 0; i < old_counts.size(); ++i) {
        auto& process = file.flow_processes()[i];
        const auto count = process.TotalFrameCount;
        if (count == old_counts[i]) {
            continue;
        }

        const auto target = "flowprocess:" + std::to_string(i);
        changes.push_back(auto_change(target, "TotalFrameCount", "U32", old_counts[i], count));
        if (const u32 loop_start = process.LoopData.LoopStart; loop_start > count && loop_start <= old_counts[i]) {
            changes.push_back(auto_change(target, "LoopStart", "U32", loop_start, 0));
            process.LoopData.LoopStart = 0;
        }
    }
}

// ---- quads ----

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

GUIQuad parse_new_quad(const std::string& text, const std::string& context) {
    const auto at = text.find('@');
    if (at == std::string::npos) {
        throw std::runtime_error(context + ": a new quad is <left,top,right,bottom>@<x,y,width,height of the pixels>, e.g. 0,0,64,64@128,0,64,64");
    }

    return { parse_rect(text.substr(0, at), context), parse_pixels(text.substr(at + 1), context) };
}

} // namespace cli
