#include "pch.h"
#include "GUIParamTemplates.h"
#include "crc32.h"

#include <algorithm>
#include <string_view>

namespace {

template<class T>
auto find_param(T& params, std::string_view name) {
    return std::ranges::find_if(params, [&](const auto& p) { return p.Name == name; });
}

} // namespace

GUIInitParam make_init_param(const GUIParamTemplate& t) {
    GUIInitParam param{};
    param.Name = t.Name;
    param.Type = t.Type;
    param.NameCRC = crc::crc32(param.Name.c_str(), param.Name.size());
    param.ValueVector = {};

    if (t.Type == ParamType::VECTOR) {
        // Like GUIInitParam::read(), which keeps colors as 0-1
        param.IsColorParam = (param.Name.contains("Color") && param.Name != "ColorScale") || param.Name == "RGB";
        param.ValueVector = t.Vector;
        if (param.IsColorParam) {
            param.ValueVector /= 255.0f;
        }
    } else if (t.Type == ParamType::FLOAT) {
        param.ValueFloat = t.Vector.x;
    } else {
        param.Value32 = t.Value;
    }

    return param;
}

std::vector<GUIInitParam> make_init_params(ObjectType type, bool is_3d) {
    std::vector<GUIInitParam> params;
    const auto templates = get_param_templates(type);
    if (!templates) {
        return params;
    }

    for (const auto& t : *templates) {
        if (t.is_in(is_3d) && t.Group == GUIParamGroup::None) {
            params.push_back(make_init_param(t));
        }
    }

    for (const auto group : { GUIParamGroup::VertexColor, GUIParamGroup::TextColor }) {
        set_param_variant(type, is_3d, params, group, 0);
    }

    for (const auto group : { GUIParamGroup::ColorControl, GUIParamGroup::Mask }) {
        if (const auto variant = get_param_variant(type, is_3d, params, group)) {
            set_param_variant(type, is_3d, params, group, *variant);
        }
    }

    return params;
}

std::optional<u32> get_param_variant(ObjectType type, bool is_3d, const std::vector<GUIInitParam>& params, GUIParamGroup group) {
    if (group == GUIParamGroup::ColorControl || group == GUIParamGroup::Mask) {
        const auto it = find_param(params, group == GUIParamGroup::Mask ? "Mask" : "ColorControl");
        return it == params.end() ? std::nullopt : std::optional(it->Value32);
    }

    // The variant that has the most of the params: FontStyleId + Alpha and RGB + Alpha share one
    const auto templates = get_param_templates(type);
    std::optional<u32> best;
    ptrdiff_t best_count = 0;
    for (u32 variant = 0; templates && variant < 5; ++variant) {
        const auto count = std::ranges::count_if(*templates, [&](const GUIParamTemplate& t) {
            return t.Group == group && t.is_in(is_3d) && t.is_in_variant(variant) && find_param(params, t.Name) != params.end();
        });

        if (count > best_count) {
            best = variant;
            best_count = count;
        }
    }

    return best;
}

void set_param_variant(ObjectType type, bool is_3d, std::vector<GUIInitParam>& params, GUIParamGroup group, u32 variant) {
    const auto templates = get_param_templates(type);
    if (!templates) {
        return;
    }

    std::optional<GUIInitParam> old_color;
    if (const auto it = find_param(params, "VertexColor"); it != params.end()) {
        old_color = *it;
    }

    for (size_t i = 0; i < templates->size(); ++i) {
        const auto& t = (*templates)[i];
        if (t.Group != group || !t.is_in(is_3d)) {
            continue;
        }

        const auto existing = find_param(params, t.Name);
        if (!t.is_in_variant(variant)) {
            if (existing != params.end()) {
                params.erase(existing);
            }

            continue;
        }

        if (existing != params.end()) {
            continue;
        }

        auto param = make_init_param(t);
        if (group == GUIParamGroup::VertexColor && old_color && param.Type == ParamType::VECTOR) {
            param.ValueVector = old_color->ValueVector;
            if (!param.IsColorParam) {
                param.ValueVector *= 255.0f; // VertexRGB
            }
        }

        // In front of the first param that comes later in the template
        const auto position = std::ranges::find_if(params, [&](const GUIInitParam& p) {
            return std::ranges::any_of(templates->subspan(i + 1), [&](const GUIParamTemplate& later) { return p.Name == later.Name; });
        });

        params.insert(position, std::move(param));
    }
}
