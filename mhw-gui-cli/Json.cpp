#include "pch.h"
#include "Json.h"

#include <algorithm>
#include <ctime>

namespace cli {

namespace {

template<size_t N>
const char* name_of(const std::array<const char*, N>& names, u32 value) {
    return value < N ? names[value] : nullptr;
}

bool is_reference_type(ParamType type) {
    switch (type) {
    case ParamType::INT: case ParamType::RESOURCE: case ParamType::TEXTURE: case ParamType::FONT:
    case ParamType::MESSAGE: case ParamType::VARIABLE: case ParamType::ANIMATION: case ParamType::EVENT:
    case ParamType::GUIRESOURCE: case ParamType::FONT_FILTER: case ParamType::SEQUENCE:
    case ParamType::GENERALRESOURCE:
        return true;
    default:
        return false;
    }
}

json vector_to_json(const vector4& v, bool color) {
    const float scale = color ? 255.0f : 1.0f;
    return json::array({ float_to_json(v.x * scale), float_to_json(v.y * scale), float_to_json(v.z * scale), float_to_json(v.w * scale) });
}

json value_to_json(const GUIParam& param, size_t index) {
    return std::visit([&](const auto& values) -> json {
        using T = typename std::decay_t<decltype(values)>::value_type;

        if (index >= values.size()) {
            return nullptr;
        }

        if constexpr (std::is_same_v<T, u8>) {
            if (param.Type == ParamType::BOOL || param.Type == ParamType::INIT_BOOL) {
                return values[index] != 0;
            }

            return values[index];
        } else if constexpr (std::is_same_v<T, u32>) {
            return is_reference_type(param.Type) ? json(static_cast<s32>(values[index])) : json(values[index]);
        } else if constexpr (std::is_same_v<T, vector4>) {
            return vector_to_json(values[index], param.IsColorParam);
        } else if constexpr (std::is_same_v<T, f32>) {
            return float_to_json(values[index]);
        } else {
            return values[index]; // std::string
        }
    }, param.Values);
}

} // namespace

json rect_to_json(const GUIRect& rect) {
    return json::array({ float_to_json(rect.Left), float_to_json(rect.Top), float_to_json(rect.Right), float_to_json(rect.Bottom) });
}

json quad_to_json(const GUIQuad& quad) {
    return { { "position", rect_to_json(quad.Position) }, { "texel", rect_to_json(quad.Texel) } };
}

json param_to_json(const GUIFile& file, const GUIParam& param) {
    json j = {
        { "index", param.Index },
        { "name", param.Name },
        { "type", enum_to_string(param.Type) },
        { "parentId", param.ParentID },
    };

    // One key per value: frame, interpolation mode and the value at that frame
    json keys = json::array();
    for (size_t i = 0; i < param.ValueCount; ++i) {
        json key = { { "value", value_to_json(param, i) } };

        if (const size_t key_index = static_cast<size_t>(param.KeyIndex) + i; key_index < file.keys().size()) {
            const auto& k = file.keys()[key_index];
            const auto mode = static_cast<KeyMode>(k.Data.Bitfield.Mode_);

            key["index"] = key_index;
            key["frame"] = k.Data.Bitfield.Frame;
            key["mode"] = enum_to_string(mode);

            if (k.CurveOffset != 0) {
                json points = json::array();
                for (int p = 0; p < k.Curve.effective_point_count(); ++p) {
                    points.push_back(json::array({ float_to_json(k.Curve.x[p]), float_to_json(k.Curve.y[p]) }));
                }

                key["curve"] = std::move(points);
            }
        }

        keys.push_back(std::move(key));
    }

    j["keys"] = std::move(keys);
    return j;
}

namespace {

json object_sequence_to_json(const GUIFile& file, const GUIObjectSequence& seq) {
    json params = json::array();
    for (size_t i = 0; i < seq.ParamNum && seq.ParamIndex + i < file.params().size(); ++i) {
        params.push_back(param_to_json(file, file.params()[seq.ParamIndex + i]));
    }

    return {
        { "index", seq.Index },
        { "attr", seq.Attr },
        { "loopStart", seq.LoopStart },
        { "frameCount", seq.FrameCount },
        { "initParams", init_params_to_json(file, seq.InitParamIndex, seq.InitParamNum) },
        { "params", std::move(params) },
    };
}

json extend_data_to_json(const GUIFile& file, const GUIObject& obj) {
    if (obj.ExtendDataOffset == -1) {
        return nullptr;
    }

    switch (obj.Type) {
    case ObjectType::cGUIObjChildAnimationRoot:
        return {
            { "guiResourceId", obj.ExtendData.ChildAnimationRoot.GUIResourceId },
            { "animationId", obj.ExtendData.ChildAnimationRoot.AnimationId },
        };
    case ObjectType::cGUIObjTextureSet: {
        json j = {
            { "dataNum", obj.ExtendData.TextureSet.DataNum },
            { "vertexIndex", obj.ExtendData.TextureSet.VertexIndex },
        };

        if (!file.is_mhgu()) {
            json quads = json::array();
            for (const auto& quad : file.get_quads(obj.Index)) {
                quads.push_back(quad_to_json(quad));
            }

            j["quads"] = std::move(quads);
        }

        return j;
    }
    default:
        return nullptr;
    }
}

json object_to_json(const GUIFile& file, const GUIObject& obj) {
    json j = {
        { "index", obj.Index },
        { "id", obj.ID },
        { "name", obj.Name },
        { "type", enum_to_string(obj.Type) },
        { "next", obj.NextIndex },
        { "child", obj.ChildIndex },
        { "objectSequenceIndex", static_cast<s32>(obj.ObjectSequenceIndex) },
        { "initParams", init_params_to_json(file, obj.InitParamIndex, obj.InitParamNum) },
    };

    if (auto extend = extend_data_to_json(file, obj); !extend.is_null()) {
        j["extendData"] = std::move(extend);
    }

    return j;
}

json instance_to_json(const GUIFile& file, const GUIInstance& inst) {
    json j = {
        { "index", inst.Index },
        { "id", inst.ID },
        { "name", inst.Name },
        { "type", enum_to_string(inst.Type) },
        { "attr", inst.Attr },
        { "next", inst.NextIndex },
        { "child", inst.ChildIndex },
        { "initParams", init_params_to_json(file, inst.InitParamIndex, inst.InitParamNum) },
    };

    return j;
}

json color_to_json(color c) {
    return json::array({ c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF, (c >> 24) & 0xFF });
}

json font_filter_to_json(const GUIFontFilter& filter) {
    json j = { { "id", filter.ID }, { "type", enum_to_string(filter.Type) } };

    if (const auto shadow = dynamic_cast<const GUIFontFilterShadow*>(&filter)) {
        j["distance"] = shadow->Distance;
        j["rotation"] = shadow->Rotation;
        j["color"] = color_to_json(shadow->Color);
    } else if (const auto border = dynamic_cast<const GUIFontFilterBorder*>(&filter)) {
        j["borderType"] = border->BorderType;
        j["distance"] = border->Distance;
        j["color"] = color_to_json(border->Color);
    } else if (const auto gradation = dynamic_cast<const GUIFontFilterGradationOverlay*>(&filter)) {
        j["textureIndex"] = gradation->TextureIndex;
        j["name"] = gradation->Name;
    } else if (const auto distance_field = dynamic_cast<const GUIFontFilterDistanceField*>(&filter)) {
        j["blending"] = enum_to_string(distance_field->Blending);
        j["offset"] = distance_field->Offset;
        j["offsetAngle"] = distance_field->OffsetAngle;

        json layers = json::array();
        for (u32 i = 0; i < distance_field->ParamNum && i < 2; ++i) {
            const auto& p = distance_field->Params[i];
            layers.push_back({
                { "color", color_to_json(p.Color) },
                { "size", p.Size },
                { "softness", p.Softness },
                { "range", p.Range },
                { "strength", p.Strength },
            });
        }

        j["layers"] = std::move(layers);
    }

    return j;
}

json animation_to_json(const GUIAnimation& anim) {
    return {
        { "index", anim.Index },
        { "id", anim.ID },
        { "name", anim.Name },
        { "rootObjectIndex", anim.RootObjectIndex },
        { "objectCount", anim.ObjectNum },
        { "drawableObjectCount", anim.DrawableObjectNum },
        { "animateParamCount", anim.AnimateParamNum },
        { "sequenceIndex", anim.SequenceIndex },
        { "sequenceCount", anim.SequenceNum },
    };
}

json texture_to_json(const GUIFile& file, const GUITexture& tex, const Settings& settings) {
    const auto resolved = resolve_texture_path(file, tex, settings);

    return {
        { "id", tex.ID },
        { "name", tex.Name },
        { "path", tex.Path },
        { "renderTarget", tex.Meta.RenderTargetType == 1 },
        { "left", tex.Left },
        { "top", tex.Top },
        { "width", tex.Width },
        { "height", tex.Height },
        { "invSize", json::array({ float_to_json(tex.InvSize.x), float_to_json(tex.InvSize.y) }) },
        { "clamp", json::array({ float_to_json(tex.Clamp[0]), float_to_json(tex.Clamp[1]), float_to_json(tex.Clamp[2]), float_to_json(tex.Clamp[3]) }) },
        { "file", resolved.empty() ? json(nullptr) : json(resolved.generic_string()) },
    };
}

} // namespace

// The init params that are really enums (the editor shows combo boxes for them)
const char* init_param_enum_name(const GUIInitParam& param) {
    const auto& name = param.Name;

    if (param.Type == ParamType::INIT_INT32 && name == "FontStyleId") {
        return name_of(FontStyleNames, param.Value32);
    }

    if (param.Type != ParamType::INIT_INT) {
        return nullptr;
    }

    const u32 value = param.Value32;
    if (name == "SamplerState") return name_of(SamplerStateNames, value);
    if (name == "BlendState") return name_of(BlendStateNames, value);
    if (name == "Alignment") return name_of(AlignmentNames, value);
    if (name == "ResolutionAdjust") return name_of(ResolutionAdjustNames, value);
    if (name == "AutoWrap") return name_of(AutoWrapNames, value);
    if (name == "ColorControl") return name_of(ColorControlNames, value);
    if (name == "LetterHAlign") return name_of(LetterHAlignNames, value);
    if (name == "LetterVAlign") return name_of(LetterVAlignNames, value);
    if (name == "DepthState") return name_of(DepthStateNames, value);
    if (name == "Billboard") return name_of(BillboardNames, value);
    if (name == "DrawPass") return name_of(DrawPassNames, value);
    if (name == "Mask") return name_of(MaskTypeNames, value);
    if (name == "Tiling") return name_of(TilingModeNames, value);

    if (name == "ControlPoint") {
        // bits 0-1: horizontal anchor (left, center, right), bits 2-3: vertical anchor (top, center, bottom)
        static constexpr const char* names[3][3] = { { "TL", "TC", "TR" }, { "CL", "CC", "CR" }, { "BL", "BC", "BR" } };
        const u32 horizontal = value & 3;
        const u32 vertical = (value >> 2) & 3;
        return horizontal < 3 && vertical < 3 ? names[vertical][horizontal] : nullptr;
    }

    return nullptr;
}

json init_param_value_to_json(const GUIInitParam& param) {
    switch (param.Type) {
    case ParamType::BOOL:
        return param.ValueBool;
    case ParamType::INIT_BOOL:
        return param.Value32 != 0;
    case ParamType::FLOAT:
    case ParamType::ANIMEVENT:
        return float_to_json(param.ValueFloat);
    case ParamType::VECTOR:
        return vector_to_json(param.ValueVector, param.IsColorParam);
    case ParamType::STRING:
        return param.ValueString;
    default:
        return is_reference_type(param.Type) ? json(static_cast<s32>(param.Value32)) : json(param.Value32);
    }
}

json init_param_to_json(const GUIInitParam& param) {
    json j = {
        { "name", param.Name },
        { "type", enum_to_string(param.Type) },
        { "value", init_param_value_to_json(param) },
    };

    if (const auto enum_name = init_param_enum_name(param)) {
        j["enum"] = enum_name;
    }

    if (!param.Use) {
        j["use"] = false; // the engine applies the value anyway when the object is created
    }

    return j;
}

json init_params_to_json(const GUIFile& file, u32 first, u32 count) {
    json result = json::array();

    for (size_t i = first; i < static_cast<size_t>(first) + count && i < file.init_params().size(); ++i) {
        result.push_back(init_param_to_json(file.init_params()[i]));
    }

    return result;
}

json header_to_json(const GUIFile& file) {
    char time_text[32] = {};
    const std::time_t revision = file.get_revision_time();
    std::tm tm{};
    if (gmtime_s(&tm, &revision) == 0) {
        std::strftime(time_text, sizeof time_text, "%Y-%m-%dT%H:%M:%SZ", &tm);
    }

    return {
        { "format", format_name(file) },
        { "version", static_cast<u32>(file.get_version()) },
        { "attr", file.get_attr() },
        { "revisionTime", time_text },
        { "viewSize", json::array({ file.get_width(), file.get_height() }) },
        { "startInstanceIndex", file.get_start_instance_index() },
        { "counts", {
            { "animations", file.animations().size() },
            { "sequences", file.sequences().size() },
            { "objects", file.objects().size() },
            { "objectSequences", file.object_sequences().size() },
            { "initParams", file.init_params().size() },
            { "params", file.params().size() },
            { "keys", file.keys().size() },
            { "instances", file.instances().size() },
            { "flows", file.flows().size() },
            { "flowProcesses", file.flow_processes().size() },
            { "textures", file.textures().size() },
            { "fontFilters", file.font_filters().size() },
            { "messages", file.messages().size() },
            { "resources", file.resources().size() },
            { "generalResources", file.general_resources().size() },
            { "vertices", file.vertices().size() },
        } },
    };
}

std::vector<u32> collect_animation_objects(const GUIFile& file, const GUIAnimation& animation) {
    std::vector<u32> result;
    std::vector<bool> seen(file.objects().size(), false);
    std::vector<s32> stack = { static_cast<s32>(animation.RootObjectIndex) };

    // depth first, siblings in file order
    while (!stack.empty()) {
        const s32 index = stack.back();
        stack.pop_back();

        if (index < 0 || static_cast<size_t>(index) >= file.objects().size() || seen[index]) {
            continue;
        }

        seen[index] = true;
        result.push_back(static_cast<u32>(index));

        const auto& obj = file.objects()[index];
        stack.push_back(obj.NextIndex);
        stack.push_back(obj.ChildIndex);
    }

    return result;
}

json dump_file(const GUIFile& file, const DumpOptions& options, const Settings& settings) {
    const auto wants = [&](const std::string& section) {
        if (options.Sections.empty()) {
            return section != "vertices";
        }

        return options.Sections.contains(section);
    };

    // Which entries of the tables an animation filter keeps
    std::vector<u32> object_indices;
    std::vector<u32> sequence_indices;
    std::vector<u32> object_sequence_indices;

    const GUIAnimation* animation = nullptr;
    if (options.AnimationId) {
        const auto it = std::ranges::find_if(file.animations(), [&](const GUIAnimation& a) { return a.ID == *options.AnimationId; });
        if (it == file.animations().end()) {
            throw std::runtime_error("No animation with the ID " + std::to_string(*options.AnimationId));
        }

        animation = &*it;
        object_indices = collect_animation_objects(file, *animation);

        for (u32 i = 0; i < animation->SequenceNum; ++i) {
            sequence_indices.push_back(animation->SequenceIndex + i);
        }

        // Every object has one object sequence per sequence of its animation, starting at its ObjectSequenceIndex
        for (const auto object_index : object_indices) {
            const auto first = static_cast<s32>(file.objects()[object_index].ObjectSequenceIndex);
            if (first < 0) {
                continue;
            }

            for (u32 i = 0; i < animation->SequenceNum; ++i) {
                object_sequence_indices.push_back(static_cast<u32>(first) + i);
            }
        }
    }

    const auto select = [&](size_t table_size, const std::vector<u32>& filtered) {
        std::vector<u32> indices;

        if (animation) {
            for (const auto index : filtered) {
                if (index < table_size) {
                    indices.push_back(index);
                }
            }
        } else {
            indices.resize(table_size);
            for (size_t i = 0; i < table_size; ++i) {
                indices[i] = static_cast<u32>(i);
            }
        }

        return indices;
    };

    json result = json::object();

    if (wants("header")) {
        result["header"] = header_to_json(file);
    }

    if (wants("animations")) {
        json list = json::array();
        for (const auto& anim : file.animations()) {
            if (!animation || anim.ID == animation->ID) {
                list.push_back(animation_to_json(anim));
            }
        }

        result["animations"] = std::move(list);
    }

    if (wants("sequences")) {
        json list = json::array();
        for (const auto index : select(file.sequences().size(), sequence_indices)) {
            const auto& seq = file.sequences()[index];
            list.push_back({ { "index", seq.Index }, { "id", seq.ID }, { "name", seq.Name }, { "frameCount", seq.FrameCount } });
        }

        result["sequences"] = std::move(list);
    }

    if (wants("objects")) {
        json list = json::array();
        for (const auto index : select(file.objects().size(), object_indices)) {
            list.push_back(object_to_json(file, file.objects()[index]));
        }

        result["objects"] = std::move(list);
    }

    if (wants("object-sequences")) {
        json list = json::array();
        for (const auto index : select(file.object_sequences().size(), object_sequence_indices)) {
            list.push_back(object_sequence_to_json(file, file.object_sequences()[index]));
        }

        result["objectSequences"] = std::move(list);
    }

    if (wants("instances")) {
        json list = json::array();
        for (const auto& inst : file.instances()) {
            list.push_back(instance_to_json(file, inst));
        }

        result["instances"] = std::move(list);
    }

    if (wants("textures")) {
        json list = json::array();
        for (const auto& tex : file.textures()) {
            list.push_back(texture_to_json(file, tex, settings));
        }

        result["textures"] = std::move(list);
    }

    if (wants("resources")) {
        json list = json::array();
        for (const auto& res : file.resources()) {
            list.push_back({ { "id", res.ID }, { "path", res.Path } });
        }

        result["resources"] = std::move(list);
    }

    if (wants("general-resources")) {
        json list = json::array();
        for (const auto& res : file.general_resources()) {
            list.push_back({ { "id", res.ID }, { "type", enum_to_string(res.Type) }, { "path", res.Path } });
        }

        result["generalResources"] = std::move(list);
    }

    if (wants("flows")) {
        json list = json::array();
        for (const auto& flow : file.flows()) {
            list.push_back({
                { "id", flow.ID }, { "name", flow.Name }, { "type", enum_to_string(flow.Type) },
                { "attr", flow.Attr }, { "flowProcessIndex", flow.FlowProcessIndex },
            });
        }

        result["flows"] = std::move(list);
    }

    if (wants("flow-processes")) {
        json list = json::array();
        for (const auto& process : file.flow_processes()) {
            json params = json::array(); // they animate instances, parentId is the instance ID
            for (size_t i = 0; i < process.ParamNum && process.ParamIndex + i < file.params().size(); ++i) {
                params.push_back(param_to_json(file, file.params()[process.ParamIndex + i]));
            }

            list.push_back({
                { "isLoop", process.LoopData.IsLoop != 0 },
                { "loopStart", process.LoopData.LoopStart },
                { "totalFrameCount", process.TotalFrameCount },
                { "paramNum", process.ParamNum },
                { "paramIndex", process.ParamIndex },
                { "actionNum", process.ActionNum },
                { "endCondition", enum_to_string(process.EndCondition) },
                { "endConditionParam", process.EndConditionParam },
                { "flowIndex", process.FlowIndex },
                { "actionIndex", process.ActionIndex },
                { "params", std::move(params) },
            });
        }

        result["flowProcesses"] = std::move(list);
    }

    if (wants("font-filters")) {
        json list = json::array();
        for (const auto& filter : file.font_filters()) {
            if (filter) {
                list.push_back(font_filter_to_json(*filter));
            }
        }

        result["fontFilters"] = std::move(list);
    }

    if (wants("messages")) {
        json list = json::array();
        for (const auto& message : file.messages()) {
            list.push_back({ { "id", message.ID }, { "path", message.Path } });
        }

        result["messages"] = std::move(list);
    }

    if (wants("vertices")) {
        json list = json::array();
        for (const auto& vertex : file.vertices()) {
            list.push_back(json::array({ vertex.V.x, vertex.V.y, vertex.V.z, vertex.V.w }));
        }

        result["vertices"] = std::move(list);
    }

    return result;
}

} // namespace cli
