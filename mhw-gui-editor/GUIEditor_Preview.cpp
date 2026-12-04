#include "pch.h"
#include "GUIEditor.h"
#include "App.h"
#include "RichText.h"

namespace utility {

static ImVec2 apply_control_point(ImVec2 pos, ImVec2 size, ControlPoint cp) {
    ImVec2 offset{ 0, 0 };

    switch (cp) {
    case ControlPoint::TL: break;
    case ControlPoint::TC: offset.x -= size.x * 0.5f; break;
    case ControlPoint::TR: offset.x -= size.x; break;
    case ControlPoint::CL: offset.y -= size.y * 0.5f; break;
    case ControlPoint::CC: offset.x -= size.x * 0.5f; offset.y -= size.y * 0.5f; break;
    case ControlPoint::CR: offset.x -= size.x; offset.y -= size.y * 0.5f; break;
    case ControlPoint::BL: offset.y -= size.y; break;
    case ControlPoint::BC: offset.x -= size.x * 0.5f; offset.y -= size.y; break;
    case ControlPoint::BR: offset.x -= size.x; offset.y -= size.y; break;
    default: break; // unknown values treated as TL
    }

    return pos + offset;
}

}


void GUIEditor::render_preview() {
    const auto text = m_preview_instance != -1
        ? m_file.m_instances[m_preview_instance].Name
        : "Select an instance to preview...";

    if (ImGui::BeginCombo("Instance", text.c_str())) {
        for (auto i = 0u; i < m_file.m_instances.size(); ++i) {
            ImGui::PushID(i);

            const auto& inst = m_file.m_instances[i];
            const bool selected = ImGui::Selectable("##Instance", m_preview_instance == i, ImGuiSelectableFlags_SpanAvailWidth);
            ImGui::SameLine();
            ImGui::RichText(inst.get_preview(i));

            if (selected) {
                m_preview_instance = i;
            }

            ImGui::PopID();
        }

        ImGui::EndCombo();
    }

    if (m_preview_instance == -1) {
        return;
    }

    const ImVec2 size = {
        (float)m_file.get_width(),
        (float)m_file.get_height()
    };

    ImGui::SliderFloat("Offset X", &m_preview_offset.x, 0.0f, size.x);
    ImGui::SliderFloat("Offset Y", &m_preview_offset.y, 0.0f, size.y);

    const auto& inst = m_file.m_instances[m_preview_instance];

    const auto resourceParam = m_file.find_init_param(inst, "ResourceId");
    if (resourceParam && resourceParam->Value32 != 0xFFFFFFFF) {
        ImGui::Text("Instance must point to an animation within this file");
        return;
    }

    const auto animParam = m_file.find_init_param(inst, "AnimationId");
    if (!animParam || animParam->Value32 == 0xFFFFFFFF) {
        ImGui::Text("Instance must point to an animation within this file");
        return;
    }

    AnimationPreviewContext ctx = {
        .Offset = m_preview_offset,
        .Scale = { 1, 1 },
        .Tint = { 1, 1, 1, 1 }
    };

    ImGui::BeginChild("Animation Preview", size, ImGuiChildFlags_FrameStyle);

    const auto& anim = std::ranges::find_if(m_file.m_animations, [animParam](const auto& anim) {
        return anim.ID == animParam->Value32;
    });

    if (anim == m_file.m_animations.end()) {
        ImGui::Text("Animation not found");
        ImGui::EndChild();
        return;
    }

    if (m_file.is_mhgu()) {
        const auto& object = m_file.m_objects[anim->RootObjectIndex];
        render_object_preview(object, ctx);
    } else {
        // The draw list is the child window's, the view origin is the top left of its content area
        AnimationPreviewContext mhw_ctx = ctx;
        mhw_ctx.Origin = ImGui::GetCursorScreenPos();
        mhw_ctx.World.T = m_preview_offset;

        std::vector<u32> anim_stack = { anim->ID };
        render_object_chain_preview_mhw(static_cast<s32>(anim->RootObjectIndex), mhw_ctx, anim_stack);
    }

    ImGui::EndChild();
}

void GUIEditor::render_object_preview(const GUIObject& obj, AnimationPreviewContext ctx) {
    const auto original_ctx = ctx;
    const auto draw_list = ImGui::GetWindowDrawList();

    switch (obj.Type) {
    default: [[fallthrough]];
    case ObjectType::None:
        return;

    case ObjectType::cGUIObjRoot:
        break;

    case ObjectType::cGUIObjColorAdjust: {
        const auto param = m_file.find_init_param(obj, "ColorScale");
        if (param) {
            ctx.Tint = ctx.Tint * ImVec4{
                param->ValueVector.x,
                param->ValueVector.y,
                param->ValueVector.z,
                param->ValueVector.w
            };
        }
    } break;

    case ObjectType::cGUIObjScissorMask:
        // TODO: Implement
        break;

    case ObjectType::cGUIObj2D: [[fallthrough]];
    case ObjectType::cGUIObjNull: { // Parent class
        const auto p_posx = m_file.find_init_param(obj, "PosX");
        const auto p_posy = m_file.find_init_param(obj, "PosY");
        const auto p_sclx = m_file.find_init_param(obj, "SclX");
        const auto p_scly = m_file.find_init_param(obj, "SclY");

        ctx.Offset.x += p_posx ? p_posx->ValueFloat : 0;
        ctx.Offset.y += p_posy ? p_posy->ValueFloat : 0;
        ctx.Scale.x *= p_sclx ? p_sclx->ValueFloat : 1;
        ctx.Scale.y *= p_scly ? p_scly->ValueFloat : 1;
    } break;

    case ObjectType::cGUIObjChildAnimationRoot:
        // TODO: Implement
        break;

    case ObjectType::cGUIObjPolygon: {
        const auto p_posx = m_file.find_init_param(obj, "PosX");
        const auto p_posy = m_file.find_init_param(obj, "PosY");
        const auto p_sclx = m_file.find_init_param(obj, "SclX");
        const auto p_scly = m_file.find_init_param(obj, "SclY");
        const auto p_size = m_file.find_init_param(obj, "Size");
        const auto p_color = m_file.find_init_param(obj, "VertexColor");
        const auto p_control_point = m_file.find_init_param(obj, "ControlPoint");

        if (!p_color || !p_size) {
            break;
        }

        ctx.Offset.x += p_posx ? p_posx->ValueFloat : 0;
        ctx.Offset.y += p_posy ? p_posy->ValueFloat : 0;
        ctx.Scale.x *= p_sclx ? p_sclx->ValueFloat : 1;
        ctx.Scale.y *= p_scly ? p_scly->ValueFloat : 1;

        if (p_color) {
            ctx.Tint.x *= p_color->ValueVector.x;
            ctx.Tint.y *= p_color->ValueVector.y;
            ctx.Tint.z *= p_color->ValueVector.z;
            ctx.Tint.w *= p_color->ValueVector.w;
        }

        const auto raw_pos = ImGui::GetCursorScreenPos() + ctx.Offset * ctx.Scale;
        const auto scaled_size = ImVec2{
            p_size->ValueVector.x * ctx.Scale.x,
            p_size->ValueVector.y * ctx.Scale.y
        };

        const auto control_point = p_control_point ? (ControlPoint)p_control_point->Value32 : ControlPoint::TL;
        const auto pos = utility::apply_control_point(raw_pos, scaled_size, control_point);

        const auto min = pos;
        const auto max = pos + scaled_size;

        draw_list->AddRectFilled(
            min, max,
            ImGui::ColorConvertFloat4ToU32(ctx.Tint)
        );
    } break;

    case ObjectType::cGUIObjTexWithParam: [[fallthrough]];
    case ObjectType::cGUIObjBlendTextureSample: [[fallthrough]];
    case ObjectType::cGUIObjTexture: {
        const auto p_texture = m_file.find_init_param(obj, "Texture");
        //const auto p_blend_texture = m_file.find_init_param(obj, "BlendTexture"); TODO: Implement
        const auto p_rect = m_file.find_init_param(obj, "mTextureRect");
        const auto p_color = m_file.find_init_param(obj, "VertexColor");
        const auto p_size = m_file.find_init_param(obj, "Size");
        const auto p_sampler = m_file.find_init_param(obj, "SamplerState");
        const auto p_posx = m_file.find_init_param(obj, "PosX");
        const auto p_posy = m_file.find_init_param(obj, "PosY");
        const auto p_sclx = m_file.find_init_param(obj, "SclX");
        const auto p_scly = m_file.find_init_param(obj, "SclY");
        const auto p_ctrl_point = m_file.find_init_param(obj, "ControlPoint");

        if (!p_texture || p_texture->Value32 == 0xFFFFFFFF) {
            break;
        }

        const auto texture = std::ranges::find_if(m_file.m_textures, [p_texture](const auto& tex) {
            return tex.ID == p_texture->Value32;
        });

        if (texture == m_file.m_textures.end()) {
            break;
        }

        const auto control_point = p_ctrl_point ? (ControlPoint)p_ctrl_point->Value32 : ControlPoint::TL;

        ctx.Offset.x += p_posx ? p_posx->ValueFloat : 0;
        ctx.Offset.y += p_posy ? p_posy->ValueFloat : 0;
        ctx.Scale.x *= p_sclx ? p_sclx->ValueFloat : 1;
        ctx.Scale.y *= p_scly ? p_scly->ValueFloat : 1;

        const ImVec2 uv0 = p_rect ? ImVec2{
            p_rect->ValueVector.x / texture->Width,
            p_rect->ValueVector.y / texture->Height
        } : ImVec2{ 0, 0 };

        const ImVec2 uv1 = p_rect ? ImVec2{
            p_rect->ValueVector.z / texture->Width,
            p_rect->ValueVector.w / texture->Height
        } : ImVec2{ 1, 1 };

        if (p_color) {
            ctx.Tint.x *= p_color->ValueVector.x;
            ctx.Tint.y *= p_color->ValueVector.y;
            ctx.Tint.z *= p_color->ValueVector.z;
            ctx.Tint.w *= p_color->ValueVector.w;
        }

        const auto raw_pos = ImGui::GetCursorScreenPos() + ctx.Offset * ctx.Scale;
        const auto scaled_size = p_size ? ImVec2{
            p_size->ValueVector.x * ctx.Scale.x,
            p_size->ValueVector.y * ctx.Scale.y
        } : p_rect ? ImVec2{
            (p_rect->ValueVector.z - p_rect->ValueVector.x) * ctx.Scale.x,
            (p_rect->ValueVector.w - p_rect->ValueVector.y) * ctx.Scale.y
        } : ImVec2{
            texture->Width * ctx.Scale.x,
            texture->Height * ctx.Scale.y
        };

        const auto pos = utility::apply_control_point(raw_pos, scaled_size, control_point);

        //const auto half_size = ImVec2{
        //    p_size->ValueVector.x * 0.5f * ctx.Scale.x,
        //    p_size->ValueVector.y * 0.5f * ctx.Scale.y
        //};

        const auto min = pos;
        const auto max = pos + scaled_size;

        if (p_sampler) {
            const auto& sampler = m_owner->get_samplers().at((SamplerMode)p_sampler->Value32);
            const auto& callback_data = m_draw_callback_data.emplace_back(
                std::make_unique<DrawCallbackData>(
                    m_app->get_context().Get(),
                    sampler.get(),
                    nullptr
                )
            );

            // Set custom sampler
            draw_list->AddCallback([](const ImDrawList*, const ImDrawCmd* cmd) {
                const auto data = (DrawCallbackData*)cmd->UserCallbackData;
                if (data) {
                    data->Context->PSGetSamplers(0, 1, &data->OriginalState);
                    data->Context->PSSetSamplers(0, 1, data->Sampler->get().GetAddressOf());
                }
            }, callback_data.get());

            draw_list->AddImage(
                to_imgui_texture(texture->RenderTexture),
                min, max,
                uv0, uv1,
                ImGui::ColorConvertFloat4ToU32(ctx.Tint)
            );

            draw_list->AddCallback([](const ImDrawList*, const ImDrawCmd* cmd) {
                const auto data = (DrawCallbackData*)cmd->UserCallbackData;
                if (data) {
                    data->Context->PSSetSamplers(0, 1, &data->OriginalState);
                }
            }, callback_data.get());
        } else {
            draw_list->AddImage(
                to_imgui_texture(texture->RenderTexture),
                min, max,
                uv0, uv1,
                ImGui::ColorConvertFloat4ToU32(ctx.Tint)
            );
        }
    } break;

    case ObjectType::cGUIObjTextureSet: {
        const auto p_texture = m_file.find_init_param(obj, "Texture");
        const auto p_size = m_file.find_init_param(obj, "Size");
        const auto p_color = m_file.find_init_param(obj, "VertexColor");
        const auto p_sampler = m_file.find_init_param(obj, "SamplerState");
        const auto p_posx = m_file.find_init_param(obj, "PosX");
        const auto p_posy = m_file.find_init_param(obj, "PosY");
        const auto p_sclx = m_file.find_init_param(obj, "SclX");
        const auto p_scly = m_file.find_init_param(obj, "SclY");
        const auto p_ctrl_point = m_file.find_init_param(obj, "ControlPoint");

        if (!p_texture || p_texture->Value32 == 0xFFFFFFFF) {
            break;
        }

        ctx.Offset.x += p_posx ? p_posx->ValueFloat : 0;
        ctx.Offset.y += p_posy ? p_posy->ValueFloat : 0;
        ctx.Scale.x *= p_sclx ? p_sclx->ValueFloat : 1;
        ctx.Scale.y *= p_scly ? p_scly->ValueFloat : 1;

        if (p_color) {
            ctx.Tint.x *= p_color->ValueVector.x;
            ctx.Tint.y *= p_color->ValueVector.y;
            ctx.Tint.z *= p_color->ValueVector.z;
            ctx.Tint.w *= p_color->ValueVector.w;
        }

        const auto texture = std::ranges::find_if(m_file.m_textures, [p_texture](const auto& tex) {
            return tex.ID == p_texture->Value32;
        });

        if (texture == m_file.m_textures.end()) {
            break;
        }

        const auto control_point = p_ctrl_point ? (ControlPoint)p_ctrl_point->Value32 : ControlPoint::TL;

        for (const auto& uv : obj.ExtendData.UVs) {
            const ImVec2 uv0 = { uv.x, uv.y };
            const ImVec2 uv1 = { uv.w, uv.h };

            const auto raw_pos = ImGui::GetCursorScreenPos() + ctx.Offset * ctx.Scale;
            const auto scaled_size = p_size ? ImVec2{
                p_size->ValueVector.x * ctx.Scale.x,
                p_size->ValueVector.y * ctx.Scale.y
            } : ImVec2{
                (uv.w - uv.x) * ctx.Scale.x,
                (uv.h - uv.y) * ctx.Scale.y
            };

            const auto pos = utility::apply_control_point(raw_pos, scaled_size, control_point);
            const auto min = pos;
            const auto max = pos + scaled_size;

            if (p_sampler) {
                const auto& sampler = m_owner->get_samplers().at((SamplerMode)p_sampler->Value32);
                const auto& callback_data = m_draw_callback_data.emplace_back(
                    std::make_unique<DrawCallbackData>(
                        m_app->get_context().Get(),
                        sampler.get(),
                        nullptr
                    )
                );

                // Set custom sampler
                draw_list->AddCallback([](const ImDrawList*, const ImDrawCmd* cmd) {
                    const auto data = (DrawCallbackData*)cmd->UserCallbackData;
                    if (data) {
                        data->Context->PSGetSamplers(0, 1, &data->OriginalState);
                        data->Context->PSSetSamplers(0, 1, data->Sampler->get().GetAddressOf());
                    }
                }, callback_data.get());

                draw_list->AddImage(
                    to_imgui_texture(texture->RenderTexture),
                    min, max,
                    uv0, uv1,
                    ImGui::ColorConvertFloat4ToU32(ctx.Tint)
                );

                draw_list->AddCallback([](const ImDrawList*, const ImDrawCmd* cmd) {
                    const auto data = (DrawCallbackData*)cmd->UserCallbackData;
                    if (data) {
                        data->Context->PSSetSamplers(0, 1, &data->OriginalState);
                    }
                }, callback_data.get());
            } else {
                draw_list->AddImage(
                    to_imgui_texture(texture->RenderTexture),
                    min, max,
                    uv0, uv1,
                    ImGui::ColorConvertFloat4ToU32(ctx.Tint)
                );
            }
        }
    } break;
    case ObjectType::cGUIObjMaterial:
        break;
    case ObjectType::cGUIObjMessage:
        break;
    case ObjectType::cGUIObjText:
        break;
    case ObjectType::cGUIObjFreePolygon:
        break;
    case ObjectType::cFestaGUIObjPolygon:
        break;
    case ObjectType::cFestaGUIObjTexture:
        break;
    }

    if (obj.NextIndex != -1) {
        // "Next" objects are not children of the current object, so they don't
        // inherit the context
        render_object_preview(m_file.m_objects[obj.NextIndex], original_ctx);
    }

    if (obj.ChildIndex != -1) {
        // Child objects inherit the context
        render_object_preview(m_file.m_objects[obj.ChildIndex], ctx);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// MHW preview
//
// Where every rule below comes from (Ghidra addresses, corpus statistics) is written down in
// docs/mhw-gui-preview-notes.md. In short: objects form a tree (ChildIndex = first child, NextIndex = next sibling),
// every cGUIObj2D has a world matrix built from its parent's (ReferencePosition / ReferenceRotation / ReferenceScale*),
// Texture / Polygon draw one quad (corner colours, control point, Size), TextureSet draws a triangle strip from the
// file's vertex buffer, ChildAnimationRoot embeds another animation.
// ---------------------------------------------------------------------------------------------------------------------

namespace {

constexpr float DEG_TO_RAD = 0.017453292519943295f;
constexpr float F32_EPSILON = 1.1920929e-07f;
constexpr int MAX_OBJECT_DEPTH = 256;
constexpr size_t MAX_QUADS_PER_BATCH = 8192; // keeps a batch below 64K vertices
constexpr size_t MAX_TILES = 16384;

struct CornerColors {
    ImVec4 LT = { 1, 1, 1, 1 };
    ImVec4 RT = { 1, 1, 1, 1 };
    ImVec4 LB = { 1, 1, 1, 1 };
    ImVec4 RB = { 1, 1, 1, 1 };
};

struct PreviewVertex {
    ImVec2 Pos;
    ImVec2 UV;
    ImU32 Col;
};

// Local rectangle of a Texture / Polygon, derived from ControlPoint and Size
struct LocalRect {
    float X0, Y0, X1, Y1;
};

float length(const ImVec2& v) {
    return std::sqrt(v.x * v.x + v.y * v.y);
}

// Row-vector convention: `a` is applied first, then `b`
PreviewTransform concat(const PreviewTransform& a, const PreviewTransform& b) {
    PreviewTransform r;
    r.X = b.X * a.X.x + b.Y * a.X.y;
    r.Y = b.X * a.Y.x + b.Y * a.Y.y;
    r.T = b.X * a.T.x + b.Y * a.T.y + b.T;
    return r;
}

ImVec4 to_vec4(const vector4& v) {
    return { v.x, v.y, v.z, v.w };
}

ImU32 to_color(const ImVec4& color, const ImVec4& tint) {
    return ImGui::ColorConvertFloat4ToU32({ color.x * tint.x, color.y * tint.y, color.z * tint.z, color.w * tint.w });
}

template<class T>
float get_float(GUIFile& file, const T& thing, std::string_view name, float default_value) {
    const auto p = file.find_init_param(thing, name);
    return p ? p->ValueFloat : default_value;
}

template<class T>
u32 get_u32(GUIFile& file, const T& thing, std::string_view name, u32 default_value) {
    const auto p = file.find_init_param(thing, name);
    return p ? p->Value32 : default_value;
}

// Booleans come both as BOOL (value in the key value buffer) and INIT_BOOL (value stored inline)
template<class T>
bool get_bool(GUIFile& file, const T& thing, std::string_view name, bool default_value) {
    const auto p = file.find_init_param(thing, name);
    if (!p) {
        return default_value;
    }

    return p->Type == ParamType::BOOL ? p->ValueBool : p->Value32 != 0;
}

// Builds the object -> view transform from the parent's one, see cGUIObj2D world matrix update (0x142335eb0):
//   ref   = (ReferencePosition ? parent translation : 0), (ReferenceRotation ? parent axes / parent scale : identity)
//   local = diag(sizeScale) * Rot(Rotation), translation = Pos * positionScale
//   world = local * ref
// where per axis ReferenceScale* selects whether the parent's scale (length of its axis) applies to the position
// (POSITION), the size (SIZE), both (FULL) or neither (NONE).
// Objects without a position (Root, ColorAdjust, ...) are not cGUIObj2D and pass the parent's transform on.
PreviewTransform compose_object_transform(GUIFile& file, const GUIObject& obj, const PreviewTransform& parent) {
    if (!file.find_init_param(obj, "PosX")) {
        return parent;
    }

    const auto pos = ImVec2{ get_float(file, obj, "PosX", 0.0f), get_float(file, obj, "PosY", 0.0f) };

    // "Rotation" and "RotationZ" are the same property, in degrees (3D objects only have the latter)
    float rotation = 0.0f;
    if (const auto p = file.find_init_param(obj, "Rotation")) {
        rotation = p->ValueFloat;
    } else if (const auto p_z = file.find_init_param(obj, "RotationZ")) {
        rotation = p_z->ValueFloat;
    }

    // Only Null / ChildAnimationRoot objects have their own scale (Texture etc. are sized through `Size`)
    const auto own_scale = ImVec2{ get_float(file, obj, "SclX", 1.0f), get_float(file, obj, "SclY", 1.0f) };

    const bool reference_position = get_bool(file, obj, "ReferencePosition", true);
    const bool reference_rotation = get_bool(file, obj, "ReferenceRotation", true);
    const auto reference_scale_x = static_cast<ScalingType>(get_u32(file, obj, "ReferenceScaleX", static_cast<u32>(ScalingType::FULL)));
    const auto reference_scale_y = static_cast<ScalingType>(get_u32(file, obj, "ReferenceScaleY", static_cast<u32>(ScalingType::FULL)));

    const float parent_scale_x = length(parent.X);
    const float parent_scale_y = length(parent.Y);

    PreviewTransform reference;
    if (reference_position) {
        reference.T = parent.T;
    }

    if (reference_rotation) {
        reference.X = parent_scale_x >= F32_EPSILON ? parent.X * (1.0f / parent_scale_x) : parent.X;
        reference.Y = parent_scale_y >= F32_EPSILON ? parent.Y * (1.0f / parent_scale_y) : parent.Y;
    }

    const auto applies_to_position = [](ScalingType type) { return type == ScalingType::POSITION || type == ScalingType::FULL; };
    const auto applies_to_size = [](ScalingType type) { return type == ScalingType::SIZE || type == ScalingType::FULL; };

    const float size_scale_x = (applies_to_size(reference_scale_x) ? parent_scale_x : 1.0f) * own_scale.x;
    const float size_scale_y = (applies_to_size(reference_scale_y) ? parent_scale_y : 1.0f) * own_scale.y;
    const float position_scale_x = applies_to_position(reference_scale_x) ? parent_scale_x : 1.0f;
    const float position_scale_y = applies_to_position(reference_scale_y) ? parent_scale_y : 1.0f;

    // MtMatrix::setRotTransXYZ with only RotationZ: row 0 = (cos, sin), row 1 = (-sin, cos). Y points down, so a
    // positive angle turns clockwise on screen.
    const float radians = rotation * DEG_TO_RAD;
    const float c = std::cos(radians);
    const float s = std::sin(radians);

    PreviewTransform local;
    local.X = { c * size_scale_x, s * size_scale_x };
    local.Y = { -s * size_scale_y, c * size_scale_y };
    local.T = { pos.x * position_scale_x, pos.y * position_scale_y };

    return concat(local, reference);
}

// cGUIObj2D::getControlPointRect (0x142341400): bits 0-1 = horizontal anchor, bits 2-3 = vertical anchor
LocalRect get_control_point_rect(u32 control_point, ImVec2 size) {
    const u32 horizontal = control_point & 3;
    const u32 vertical = (control_point >> 2) & 3;

    const float x0 = horizontal == 1 ? -size.x * 0.5f : horizontal == 2 ? -size.x : 0.0f;
    const float y0 = vertical == 1 ? -size.y * 0.5f : vertical == 2 ? -size.y : 0.0f;

    return { x0, y0, x0 + size.x, y0 + size.y };
}

// The corner colours are set by the init params in file order (cGUIObjPolygon::setVertexColor*, 0x142345590 and friends)
CornerColors read_corner_colors(GUIFile& file, const GUIObject& obj) {
    CornerColors colors;

    for (const auto& param : file.get_init_params(obj)) {
        const auto& name = param.Name;

        if (param.Type == ParamType::VECTOR) {
            const auto value = to_vec4(param.ValueVector); // the "*Color*" params were already normalized to 0..1 when reading

            if (name == "VertexColor") {
                colors.LT = colors.RT = colors.LB = colors.RB = value;
            } else if (name == "VertexColorUp") {
                colors.LT = colors.RT = value;
            } else if (name == "VertexColorDown") {
                colors.LB = colors.RB = value;
            } else if (name == "VertexColorLeft") {
                colors.LT = colors.LB = value;
            } else if (name == "VertexColorRight") {
                colors.RT = colors.RB = value;
            } else if (name == "VertexColorLT") {
                colors.LT = value;
            } else if (name == "VertexColorRT") {
                colors.RT = value;
            } else if (name == "VertexColorLB") {
                colors.LB = value;
            } else if (name == "VertexColorRB") {
                colors.RB = value;
            } else if (name == "VertexRGB") {
                // Not normalized by GUIInitParam::read (the name has no "Color" in it), 0..255 like the alpha
                for (auto* corner : { &colors.LT, &colors.RT, &colors.LB, &colors.RB }) {
                    corner->x = value.x / 255.0f;
                    corner->y = value.y / 255.0f;
                    corner->z = value.z / 255.0f;
                }
            }
        } else if (name == "VertexAlpha") {
            const float alpha = static_cast<float>(static_cast<s32>(param.Value32)) / 255.0f;
            colors.LT.w = colors.RT.w = colors.LB.w = colors.RB.w = alpha;
        }
    }

    return colors;
}

// Appends one quad in triangle strip order (LT, RT, LB, RB)
void add_rect_quad(std::vector<PreviewVertex>& out, const AnimationPreviewContext& ctx,
    float x0, float y0, float x1, float y1, ImVec2 uv_lt, ImVec2 uv_rb, const CornerColors& colors) {
    const ImVec2 corners[4] = { { x0, y0 }, { x1, y0 }, { x0, y1 }, { x1, y1 } };
    const ImVec2 uvs[4] = { uv_lt, { uv_rb.x, uv_lt.y }, { uv_lt.x, uv_rb.y }, uv_rb };
    const ImVec4* cols[4] = { &colors.LT, &colors.RT, &colors.LB, &colors.RB };

    for (auto i = 0; i < 4; ++i) {
        out.push_back({ ctx.Origin + ctx.World.apply(corners[i]), uvs[i], to_color(*cols[i], ctx.Tint) });
    }
}

// Emits groups of 4 vertices (triangle strip order) as quads. The engine draws them as a strip, which makes the
// diagonal go from RT to LB; keep that so gradients interpolate the same way.
void submit_quads(ImDrawList* draw_list, bool textured, ImTextureID texture, const std::vector<PreviewVertex>& vertices) {
    const bool push_texture = textured && texture != draw_list->_CmdHeader.TextureId;
    if (push_texture) {
        draw_list->PushTextureID(texture);
    }

    const auto white_uv = ImGui::GetFontTexUvWhitePixel();
    const size_t quad_count = vertices.size() / 4;

    for (size_t first = 0; first < quad_count; first += MAX_QUADS_PER_BATCH) {
        const size_t count = std::min(MAX_QUADS_PER_BATCH, quad_count - first);
        draw_list->PrimReserve(static_cast<int>(count * 6), static_cast<int>(count * 4));

        for (size_t q = first; q < first + count; ++q) {
            const auto base = static_cast<ImDrawIdx>(draw_list->_VtxCurrentIdx);
            const auto* v = &vertices[q * 4];

            for (const int offset : { 0, 1, 2, 1, 3, 2 }) {
                draw_list->PrimWriteIdx(static_cast<ImDrawIdx>(base + offset));
            }

            for (auto i = 0; i < 4; ++i) {
                draw_list->PrimWriteVtx(v[i].Pos, textured ? v[i].UV : white_uv, v[i].Col);
            }
        }
    }

    if (push_texture) {
        draw_list->PopTextureID();
    }
}

// Blend states of the engine's BlendState enum that ImGui's own alpha blending can't express
bool make_blend_desc(BlendState state, D3D11_BLEND_DESC& desc) {
    desc = {};

    auto& rt = desc.RenderTarget[0];
    rt.BlendEnable = TRUE;
    rt.BlendOp = D3D11_BLEND_OP_ADD;
    rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    rt.SrcBlendAlpha = D3D11_BLEND_ONE;
    rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;

    switch (state) {
    case BlendState::Add:
        rt.SrcBlend = D3D11_BLEND_ONE;
        rt.DestBlend = D3D11_BLEND_ONE;
        return true;
    case BlendState::Mul:
        rt.SrcBlend = D3D11_BLEND_ZERO;
        rt.DestBlend = D3D11_BLEND_SRC_COLOR;
        return true;
    case BlendState::AddAlpha:
        rt.SrcBlend = D3D11_BLEND_SRC_ALPHA;
        rt.DestBlend = D3D11_BLEND_ONE;
        return true;
    case BlendState::AddInvAlpha:
        rt.SrcBlend = D3D11_BLEND_INV_SRC_ALPHA;
        rt.DestBlend = D3D11_BLEND_ONE;
        return true;
    default:
        return false; // plain alpha blending (ImGui's default), unsupported modes fall back to it
    }
}

} // namespace

PreviewRenderState* GUIEditor::get_preview_render_state(SamplerMode sampler, BlendState blend) {
    D3D11_BLEND_DESC blend_desc{};
    const bool override_blend = make_blend_desc(blend, blend_desc);
    const bool override_sampler = sampler != SamplerMode::WrapLinear; // ImGui's own sampler is linear + wrap

    if (!override_blend && !override_sampler) {
        return nullptr;
    }

    const u32 key = (static_cast<u32>(sampler) << 8) | (override_blend ? static_cast<u32>(blend) : 0u);
    if (const auto it = m_preview_render_states.find(key); it != m_preview_render_states.end()) {
        return it->second.get();
    }

    auto state = std::make_unique<PreviewRenderState>();
    state->Context = m_app->get_context().Get();

    if (override_sampler) {
        const auto& samplers = m_owner->get_samplers();
        if (const auto it = samplers.find(sampler); it != samplers.end()) {
            state->Sampler = it->second->get();
        }
    }

    if (override_blend) {
        m_app->get_device()->CreateBlendState(&blend_desc, state->Blend.GetAddressOf());
    }

    return m_preview_render_states.emplace(key, std::move(state)).first->second.get();
}

void GUIEditor::render_object_chain_preview_mhw(s32 first_object_index, const AnimationPreviewContext& parent_ctx, std::vector<u32>& anim_stack) {
    // Corrupt files could contain a sibling loop, so the walk is bounded by the object count
    auto index = first_object_index;
    for (size_t steps = 0; index >= 0 && static_cast<size_t>(index) < m_file.m_objects.size() && steps <= m_file.m_objects.size(); ++steps) {
        const auto& obj = m_file.m_objects[index];
        render_object_preview_mhw(obj, parent_ctx, anim_stack);
        index = obj.NextIndex;
    }
}

void GUIEditor::render_object_preview_mhw(const GUIObject& obj, const AnimationPreviewContext& parent_ctx, std::vector<u32>& anim_stack) {
    if (parent_ctx.Depth > MAX_OBJECT_DEPTH) {
        return;
    }

    // An invisible object hides its whole subtree (but not its siblings)
    if (!get_bool(m_file, obj, "Visible", true) || get_bool(m_file, obj, "ForceVisibleOff", false)) {
        return;
    }

    AnimationPreviewContext ctx = parent_ctx;
    ctx.Depth = parent_ctx.Depth + 1;
    ctx.World = compose_object_transform(m_file, obj, parent_ctx.World);

    const auto draw_list = ImGui::GetWindowDrawList();

    const auto find_texture = [this](const GUIInitParam* param) -> const GUITexture* {
        if (!param || param->Value32 == 0xFFFFFFFF) {
            return nullptr;
        }

        const auto it = std::ranges::find_if(m_file.m_textures, [param](const GUITexture& tex) {
            return tex.ID == param->Value32;
        });

        return it != m_file.m_textures.end() ? &*it : nullptr;
    };

    // Draws the vertices with the object's sampler / blend state. A missing texture is outlined instead.
    const auto submit = [&](const std::vector<PreviewVertex>& vertices, const GUITexture* texture) {
        if (vertices.size() < 4) {
            return;
        }

        if (texture && !texture->RenderTexture.is_valid()) {
            draw_list->AddQuad(vertices[0].Pos, vertices[1].Pos, vertices[3].Pos, vertices[2].Pos, IM_COL32(255, 80, 80, 110));
            return;
        }

        const auto sampler = static_cast<SamplerMode>(get_u32(m_file, obj, "SamplerState", 0));
        const auto blend = static_cast<BlendState>(get_u32(m_file, obj, "BlendState", 0));
        const auto state = get_preview_render_state(sampler, blend);

        if (state) {
            draw_list->AddCallback([](const ImDrawList*, const ImDrawCmd* cmd) {
                static_cast<PreviewRenderState*>(cmd->UserCallbackData)->apply();
            }, state);
        }

        submit_quads(draw_list, texture != nullptr, texture ? to_imgui_texture(texture->RenderTexture) : ImTextureID{}, vertices);

        if (state) {
            draw_list->AddCallback([](const ImDrawList*, const ImDrawCmd* cmd) {
                static_cast<PreviewRenderState*>(cmd->UserCallbackData)->restore();
            }, state);
        }
    };

    std::vector<PreviewVertex> vertices;

    switch (obj.Type) {
    case ObjectType::cGUIObjColorAdjust: {
        // ColorScale is a 0..1 multiplier (it is excluded from the 0..255 colour normalization)
        if (const auto p_scale = m_file.find_init_param(obj, "ColorScale")) {
            ctx.Tint = ctx.Tint * to_vec4(p_scale->ValueVector);
        }
    } break;

    case ObjectType::cGUIObjPolygon: [[fallthrough]];
    case ObjectType::cGUIObjTexture: {
        const bool is_texture = obj.Type == ObjectType::cGUIObjTexture;
        const auto p_size = m_file.find_init_param(obj, "Size");
        const auto p_rect = m_file.find_init_param(obj, "mTextureRect");
        const GUITexture* texture = nullptr;

        if (is_texture) {
            texture = find_texture(m_file.find_init_param(obj, "Texture"));
            if (!texture || texture->Width == 0 || texture->Height == 0) {
                break;
            }
        }

        const float texture_width = texture ? static_cast<float>(texture->Width) : 1.0f;
        const float texture_height = texture ? static_cast<float>(texture->Height) : 1.0f;

        // mTextureRect = (left, top, right, bottom) in texture pixels
        float rect_l = 0.0f, rect_t = 0.0f, rect_r = texture_width, rect_b = texture_height;
        if (p_rect) {
            rect_l = p_rect->ValueVector.x;
            rect_t = p_rect->ValueVector.y;
            rect_r = p_rect->ValueVector.z;
            rect_b = p_rect->ValueVector.w;
        }

        ImVec2 size = { 0, 0 };
        if (p_size) {
            size = { p_size->ValueVector.x, p_size->ValueVector.y };
        } else if (is_texture) {
            size = { std::abs(rect_r - rect_l), std::abs(rect_b - rect_t) };
        }

        if (size.x == 0.0f || size.y == 0.0f) {
            break;
        }

        const auto colors = read_corner_colors(m_file, obj);
        const auto rect = get_control_point_rect(get_u32(m_file, obj, "ControlPoint", 0), size);

        // With a linear sampler the engine insets the UV rect by half a texel (cGUIObjTexture::drawQuad)
        float uv_l = rect_l, uv_t = rect_t, uv_r = rect_r, uv_b = rect_b;
        if (is_texture && get_u32(m_file, obj, "SamplerState", 0) < 2) {
            const float inset_x = rect_r < rect_l ? -0.5f : 0.5f;
            const float inset_y = rect_b < rect_t ? -0.5f : 0.5f;
            uv_l += inset_x;
            uv_r -= inset_x;
            uv_t += inset_y;
            uv_b -= inset_y;
        }

        const auto tiling = static_cast<TilingMode>(get_u32(m_file, obj, "Tiling", 0));

        if (is_texture && tiling != TilingMode::TILING_NONE) {
            // cGUIObjTexture::drawTiled: the texture rect is repeated over the object's size, starting at the top left
            // of the control point rect. TILING_SCALE tiles are `rect` sized in local space, TILING_NO_SCALE tiles keep
            // their pixel size on screen. The last row / column is cropped, not squashed.
            float tile_w = std::max(std::abs(rect_r - rect_l), 1.0f);
            float tile_h = std::max(std::abs(rect_b - rect_t), 1.0f);

            if (tiling == TilingMode::TILING_NO_SCALE) {
                tile_w = std::max(tile_w / std::max(length(ctx.World.X), F32_EPSILON), F32_EPSILON);
                tile_h = std::max(tile_h / std::max(length(ctx.World.Y), F32_EPSILON), F32_EPSILON);
            }

            const auto count = [](float extent, float tile) {
                const float tiles = std::abs(extent) / tile;
                const auto whole = static_cast<size_t>(tiles);
                return tiles - static_cast<float>(whole) > F32_EPSILON ? whole + 1 : whole;
            };

            const size_t tiles_x = count(size.x, tile_w);
            const size_t tiles_y = count(size.y, tile_h);

            if (tiles_x * tiles_y > 0 && tiles_x * tiles_y <= MAX_TILES) {
                const auto min_x = std::min(rect.X0, rect.X1);
                const auto max_x = std::max(rect.X0, rect.X1);
                const auto min_y = std::min(rect.Y0, rect.Y1);
                const auto max_y = std::max(rect.Y0, rect.Y1);

                vertices.reserve(tiles_x * tiles_y * 4);

                for (size_t iy = 0; iy < tiles_y; ++iy) {
                    const float y0 = min_y + static_cast<float>(iy) * tile_h;
                    const float y1 = std::min(y0 + tile_h, max_y);
                    const float v1 = (y1 - y0) / tile_h * (uv_b - uv_t) + uv_t;

                    for (size_t ix = 0; ix < tiles_x; ++ix) {
                        const float x0 = min_x + static_cast<float>(ix) * tile_w;
                        const float x1 = std::min(x0 + tile_w, max_x);
                        const float u1 = (x1 - x0) / tile_w * (uv_r - uv_l) + uv_l;

                        add_rect_quad(vertices, ctx, x0, y0, x1, y1,
                            { uv_l / texture_width, uv_t / texture_height },
                            { u1 / texture_width, v1 / texture_height },
                            colors);
                    }
                }

                submit(vertices, texture);
                break;
            }
        }

        add_rect_quad(vertices, ctx, rect.X0, rect.Y0, rect.X1, rect.Y1,
            { uv_l / texture_width, uv_t / texture_height },
            { uv_r / texture_width, uv_b / texture_height },
            colors);

        submit(vertices, texture);
    } break;

    case ObjectType::cGUIObjTextureSet: {
        // The geometry lives in the file's vertex buffer, see "cGUIObjTextureSet" in docs/mhw-gui-preview-notes.md:
        // the engine vertex is 2 x vector4 (position, texel), a quad is 4 strip vertices followed by 2 degenerate ones
        // and the whole set is `DataNum * 6 - 2` vertices starting at `VertexIndex`.
        const auto texture = find_texture(m_file.find_init_param(obj, "Texture"));
        const auto quad_count = static_cast<size_t>(obj.ExtendData.TextureSet.DataNum);
        const auto first_vertex = static_cast<size_t>(obj.ExtendData.TextureSet.VertexIndex);

        if (!texture || texture->Width == 0 || texture->Height == 0 || quad_count == 0 || obj.ExtendDataOffset == -1) {
            break;
        }

        if ((first_vertex + quad_count * 6 - 2) * 2 > m_file.m_vertices.size()) {
            break; // corrupt / unexpected data
        }

        const auto colors = read_corner_colors(m_file, obj); // a single tint, all corners are equal for this type
        const auto color = to_color(colors.LT, ctx.Tint);

        vertices.reserve(quad_count * 4);

        for (size_t q = 0; q < quad_count; ++q) {
            for (size_t i = 0; i < 4; ++i) {
                const size_t vertex = first_vertex + q * 6 + i;
                const auto& position = m_file.m_vertices[vertex * 2].V;
                const auto& texel = m_file.m_vertices[vertex * 2 + 1].V;

                vertices.push_back({
                    ctx.Origin + ctx.World.apply({ position.x, position.y }),
                    { texel.x / static_cast<float>(texture->Width), texel.y / static_cast<float>(texture->Height) },
                    color
                });
            }
        }

        submit(vertices, texture);
    } break;

    case ObjectType::cGUIObjChildAnimationRoot: {
        // Only animations of this file are supported (GUIResourceId == -1), they are drawn in this object's space
        const auto& data = obj.ExtendData.ChildAnimationRoot;
        if (obj.ExtendDataOffset == -1 || data.GUIResourceId != -1 || data.AnimationId == -1) {
            break;
        }

        const auto anim = std::ranges::find_if(m_file.m_animations, [&data](const GUIAnimation& a) {
            return a.ID == static_cast<u32>(data.AnimationId);
        });

        if (anim == m_file.m_animations.end() || std::ranges::find(anim_stack, anim->ID) != anim_stack.end()) {
            break; // unknown animation or a cycle
        }

        anim_stack.push_back(anim->ID);
        render_object_chain_preview_mhw(static_cast<s32>(anim->RootObjectIndex), ctx, anim_stack);
        anim_stack.pop_back();
    } break;

    default:
        // Null, Root, Message, Text, Effect, Material, HitRect, ScissorMask, ... draw nothing (yet) but still have children
        break;
    }

    if (obj.ChildIndex != -1) {
        render_object_chain_preview_mhw(obj.ChildIndex, ctx, anim_stack);
    }
}
