#include "pch.h"
#include "GUIPreview.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>

#include <imgui_internal.h>

#pragma comment(lib, "d3dcompiler")

// ---------------------------------------------------------------------------------------------------------------------
// MHW preview
//
// Where every rule below comes from (Ghidra addresses, corpus statistics) is written down in
// docs/mhw-gui-preview-notes.md. In short: objects form a tree (ChildIndex = first child, NextIndex = next sibling),
// every cGUIObj2D has a world matrix built from its parent's (ReferencePosition / ReferenceRotation / ReferenceScale*),
// Texture / Polygon draw one quad (corner colours, control point, Size), TextureSet draws a triangle strip from the
// file's vertex buffer, ChildAnimationRoot embeds another animation. Instances form a tree of the same kind, each of them
// plays an animation. What changes over time (sequences, flows) is evaluated in GUIPlayback.cpp.
// ---------------------------------------------------------------------------------------------------------------------

namespace {

constexpr float DEG_TO_RAD = 0.017453292519943295f;
constexpr float F32_EPSILON = 1.1920929e-07f;
constexpr int MAX_OBJECT_DEPTH = 128; // the deepest file needs far less, and every level takes a few KB of the stack
constexpr size_t MAX_QUADS_PER_BATCH = 8192; // keeps a batch below 64K vertices
constexpr size_t MAX_TILES = 16384;
constexpr u32 MAX_BUTTON_COPIES = 256;

// The camera of the quest counter, measured in the running game at 1920x1080: a GUI unit is 28.6 pixels large, the origin of the
// GUI is at (1014, 62) and the camera is 107 units away
constexpr float CAMERA_PIXELS_PER_UNIT = 28.6f;
constexpr float CAMERA_DISTANCE = 107.0f;
constexpr ImVec2 CAMERA_ORIGIN = { 1014.0f / 1920.0f, 62.0f / 1080.0f }; // relative to the view

// One unit of Size / Softness of a font filter relative to the font size, compared with screenshots of the game
constexpr float FILTER_STEP = 0.0025f;

// 3D files whose content reaches further than this (in units) aren't made for that camera, their units are pixels
constexpr float MAX_WORLD_SIZE = 100.0f;

// ImGui's own pixel shader with the parts of the engine's ones that it lacks (GUI2D, GUI2DNoiseAndFade and GUI2DIcon in
// system/shader/ShaderPackage.sdf). The engine calculates in linear space, but the picture and the textures here are sRGB.
constexpr char PIXEL_SHADER[] = R"(
cbuffer Constants : register(b0) {
    float3 Scale;
    float Saturation;
    float3 Ambient;
    float UseMask;

    float4 UV;              // left, top, right, bottom. Materials get the position in the quad (0 .. 1) as texture coordinates.
    float4 UV2;
    float4 NoiseOffset;     // NAF Noise UV, NAF Noise UV Bias
    float4 NoiseAndFade;    // NAF Noise Brightness, NAF Noise Alpha, NAF Fade Blend Rate, NAF Fade Alpha
    float4 FadeColor;
    float4 NoiseColor;      // Icon ...
    float4 EmissiveColor;
    float4 SpecularColor;
    float4 LightColor;
    float3 LightDir;
    float Material;         // 0 = none, otherwise ShaderType
};

struct Input {
    float4 Position : SV_POSITION;
    float4 Color : COLOR0;
    float2 UV : TEXCOORD0;
};

SamplerState Sampler0 : register(s0);
Texture2D Texture0 : register(t0);
Texture2D Mask : register(t1);
Texture2D FadeMap : register(t2);
Texture2D NoiseMap : register(t3);
Texture2D NormalMap : register(t4);
Texture2D EmissiveMap : register(t5);
Texture2D EdgeMap : register(t6);

float3 to_linear(float3 c) { return pow(max(c, 0), 2.2); }
float3 to_srgb(float3 c) { return pow(max(c, 0), 1.0 / 2.2); }

// Simplex noise, the well-known one by Ian McEwan and Stefan Gustavson without its factor of 42
float4 permute(float4 x) { x = (x * 34 + 1) * x; return x - floor(x / 289) * 289; }

float get_noise(float3 v) {
    float3 i = floor(v + dot(v, 1.0 / 3));
    float3 x0 = v - i + dot(i, 1.0 / 6);
    float3 g = step(x0.yzx, x0.xyz);
    float3 l = 1 - g;
    float3 i1 = min(g.xyz, l.zxy);
    float3 i2 = max(g.xyz, l.zxy);
    float3 x1 = x0 - i1 + 1.0 / 6;
    float3 x2 = x0 - i2 + 1.0 / 3;
    float3 x3 = x0 - 0.5;

    i -= floor(i / 289) * 289;
    float4 p = permute(permute(permute(i.z + float4(0, i1.z, i2.z, 1)) + i.y + float4(0, i1.y, i2.y, 1)) + i.x + float4(0, i1.x, i2.x, 1));

    float4 j = p - 49 * floor(p / 49);
    float4 x_ = floor(j / 7);
    float4 y_ = j - 7 * x_;
    float4 x = x_ * (2.0 / 7) - 13.0 / 14;
    float4 y = y_ * (2.0 / 7) - 13.0 / 14;
    float4 h = 1 - abs(x) - abs(y);

    float4 b0 = float4(x.xy, y.xy);
    float4 b1 = float4(x.zw, y.zw);
    float4 s0 = floor(b0) * 2 + 1;
    float4 s1 = floor(b1) * 2 + 1;
    float4 sh = -step(h, 0);
    float4 a0 = b0.xzyw + s0.xzyw * sh.xxyy;
    float4 a1 = b1.xzyw + s1.xzyw * sh.zzww;

    float3 p0 = float3(a0.xy, h.x), p1 = float3(a0.zw, h.y), p2 = float3(a1.xy, h.z), p3 = float3(a1.zw, h.w);
    float4 norm = 1.79284291400159 - 0.85373472095314 * float4(dot(p0, p0), dot(p1, p1), dot(p2, p2), dot(p3, p3));
    float4 m = max(0.6 - float4(dot(x0, x0), dot(x1, x1), dot(x2, x2), dot(x3, x3)), 0);
    m *= m;
    return dot(m * m, float4(dot(p0 * norm.x, x0), dot(p1 * norm.y, x1), dot(p2 * norm.z, x2), dot(p3 * norm.w, x3)));
}

float4 main(Input input) : SV_Target {
    float2 uv = input.UV;
    float2 uv2 = 0;
    if (Material > 0) {
        uv = lerp(UV.xy, UV.zw, input.UV);
        uv2 = lerp(UV2.xy, UV2.zw, input.UV);
    }

    float4 color = input.Color * Texture0.Sample(Sampler0, uv);
    float3 result = to_linear(color.rgb);

    if (Material == 2) {
        // Noise and fade: visible where the fade texture is below NAF Fade Alpha, glowing at the border
        result *= 1 + NoiseAndFade.y * (NoiseAndFade.x * get_noise(float3(uv + NoiseOffset.xy, NoiseOffset.z) * NoiseOffset.w) - 1);

        float fade = to_linear(FadeMap.Sample(Sampler0, uv2).rgb).r;
        if (NoiseAndFade.z > 0) {
            result += FadeColor.rgb * (1 - smoothstep(0, 1, (NoiseAndFade.w - fade) / NoiseAndFade.z));
        }

        color.a *= (fade <= NoiseAndFade.w ? 1 : 0) * FadeColor.a;
    } else if (Material == 3) {
        // Icon: the edge texture replaces the shared noise / emissive / normal textures where it is opaque
        float4 edge = EdgeMap.Sample(Sampler0, uv);
        edge.rgb = to_linear(edge.rgb);
        float3 noise = lerp(to_linear(NoiseMap.Sample(Sampler0, uv2).rgb) * NoiseColor.rgb * NoiseColor.a, edge.rgb, edge.a);
        float3 emissive = lerp(to_linear(EmissiveMap.Sample(Sampler0, uv2).rgb) * EmissiveColor.rgb * EmissiveColor.a, edge.rgb, edge.a);
        float3 normal = lerp(NormalMap.Sample(Sampler0, uv2).xyz, edge.rgb, edge.a);

        float diffuse = saturate(dot(normal, LightDir));
        float specular = pow(saturate(dot(normal, normalize(LightDir + float3(0, 0, 1)))), 20) * diffuse;
        result = result * noise * diffuse * LightColor.rgb + specular * SpecularColor.rgb * LightColor.rgb + emissive;
    }

    result = result * Scale + to_linear(Ambient);
    result = lerp(result, dot(result, float3(0.2989, 0.5866, 0.1145)), Saturation);
    color.rgb = to_srgb(result);

    if (UseMask > 0) {
        color.a *= Mask.Load(int3(input.Position.xy, 0)).a;
    }

    return saturate(color);
}
)";

// "Icon", "NAF" and "GBuffer" params of a cGUIObjMaterial belong to one of these each, see 0x14233d980
enum class MaterialShader : u32 {
    NOISE_AND_FADE = 2,
    ICON = 3,
    GBUFFER = 4,
};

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

float length(const vector3& v) {
    return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
}

vector3 rotate(const PreviewTransform& m, const vector3& v) {
    return m.X * v.x + m.Y * v.y + m.Z * v.z;
}

// Row-vector convention: `a` is applied first, then `b`
PreviewTransform concat(const PreviewTransform& a, const PreviewTransform& b) {
    PreviewTransform r;
    r.X = rotate(b, a.X);
    r.Y = rotate(b, a.Y);
    r.Z = rotate(b, a.Z);
    r.T = rotate(b, a.T) + b.T;
    return r;
}

ImVec4 to_vec4(const vector4& v) {
    return { v.x, v.y, v.z, v.w };
}

// Only the alpha of the tint, its RGB (which can be above 1) is up to the shader
ImU32 to_color(const ImVec4& color, const ImVec4& tint) {
    return ImGui::ColorConvertFloat4ToU32({ color.x, color.y, color.z, color.w * tint.w });
}

// "Rotation" and "RotationZ" are the same property, in degrees (3D objects only have the latter)
float get_rotation_z(const PropertyList& props) {
    const auto entry = props.find("Rotation");
    return entry ? entry->ValueFloat : props.get_float("RotationZ", 0.0f);
}

// Builds the object -> view transform from the parent's one, see cGUIObj2D world matrix update (0x142335eb0), instances
// (0x142348d80) use the same formula:
//   ref   = (ReferencePosition ? parent translation : 0), (ReferenceRotation ? parent axes / parent scale : identity)
//   local = diag(sizeScale) * Rot(Rotation), translation = Pos * positionScale
//   world = local * ref
// where per axis ReferenceScale* selects whether the parent's scale (length of its axis) applies to the position
// (POSITION), the size (SIZE), both (FULL) or neither (NONE).
// Objects without a position (Root, ColorAdjust, ...) are not cGUIObj2D and pass the parent's transform on.
// `anchor` replaces the position of the parent, for instances with an Alignment.
PreviewTransform compose_transform(const PropertyList& props, const PreviewTransform& parent, const vector3* anchor = nullptr) {
    if (!props.find("PosX")) {
        return parent;
    }

    const vector3 pos = { props.get_float("PosX", 0.0f), props.get_float("PosY", 0.0f), props.get_float("PosZ", 0.0f) };

    // Only Null / ChildAnimationRoot objects and instances have their own scale (Texture etc. are sized through `Size`)
    const vector3 own_scale = { props.get_float("SclX", 1.0f), props.get_float("SclY", 1.0f), props.get_float("SclZ", 1.0f) };
    const vector3 parent_scale = { length(parent.X), length(parent.Y), length(parent.Z) };

    PreviewTransform reference;
    if (props.get_bool("ReferencePosition", true)) {
        reference.T = anchor ? *anchor : parent.T;
    }

    if (props.get_bool("ReferenceRotation", true)) {
        reference.X = parent_scale.x >= F32_EPSILON ? parent.X * (1.0f / parent_scale.x) : parent.X;
        reference.Y = parent_scale.y >= F32_EPSILON ? parent.Y * (1.0f / parent_scale.y) : parent.Y;
        reference.Z = parent_scale.z >= F32_EPSILON ? parent.Z * (1.0f / parent_scale.z) : parent.Z;
    }

    const auto get_scaling = [&](std::string_view name) {
        return static_cast<ScalingType>(props.get_u32(name, static_cast<u32>(ScalingType::FULL)));
    };

    const auto size_scale = [](ScalingType type, float parent_scale, float own) {
        return (type == ScalingType::SIZE || type == ScalingType::FULL ? parent_scale : 1.0f) * own;
    };

    const auto position_scale = [](ScalingType type, float parent_scale) {
        return type == ScalingType::POSITION || type == ScalingType::FULL ? parent_scale : 1.0f;
    };

    const auto scaling_x = get_scaling("ReferenceScaleX");
    const auto scaling_y = get_scaling("ReferenceScaleY");
    const auto scaling_z = get_scaling("ReferenceScaleZ");

    // MtMatrix::setRotTransXYZ. With only RotationZ: row 0 = (cos, sin), row 1 = (-sin, cos). Y points down in 2D files, so a
    // positive angle turns clockwise on screen.
    const float radians = get_rotation_z(props) * DEG_TO_RAD;
    const float c = std::cos(radians);
    const float s = std::sin(radians);

    PreviewTransform local;
    local.X = { c, s, 0 };
    local.Y = { -s, c, 0 };

    const float rotation_x = props.get_float("RotationX", 0.0f) * DEG_TO_RAD;
    const float rotation_y = props.get_float("RotationY", 0.0f) * DEG_TO_RAD;

    if (rotation_x != 0.0f || rotation_y != 0.0f) {
        PreviewTransform rot_x, rot_y;
        rot_x.Y = { 0, std::cos(rotation_x), std::sin(rotation_x) };
        rot_x.Z = { 0, -std::sin(rotation_x), std::cos(rotation_x) };
        rot_y.X = { std::cos(rotation_y), 0, -std::sin(rotation_y) };
        rot_y.Z = { std::sin(rotation_y), 0, std::cos(rotation_y) };
        local = concat(concat(rot_x, rot_y), local);
    }

    local.X *= size_scale(scaling_x, parent_scale.x, own_scale.x);
    local.Y *= size_scale(scaling_y, parent_scale.y, own_scale.y);
    local.Z *= size_scale(scaling_z, parent_scale.z, own_scale.z);

    local.T = {
        pos.x * position_scale(scaling_x, parent_scale.x),
        pos.y * position_scale(scaling_y, parent_scale.y),
        pos.z * position_scale(scaling_z, parent_scale.z)
    };

    return concat(local, reference);
}

// See uGUI::updateAlignment (0x1423559b0): the point of the view an aligned instance is placed at instead of its parent's position
std::optional<vector3> get_alignment_anchor(const PropertyList& props, float width, float height) {
    const u32 alignment = props.get_u32("Alignment", 0);
    if (alignment < 1 || alignment > 9) {
        return std::nullopt;
    }

    const auto column = static_cast<float>((alignment - 1) % 3);
    const auto row = static_cast<float>((alignment - 1) / 3);
    return vector3{ width * column * 0.5f, height * row * 0.5f, 0.0f };
}

// cGUIObj2D::getControlPointRect (0x142341400): bits 0-1 = horizontal anchor, bits 2-3 = vertical anchor
LocalRect get_control_point_rect(u32 control_point, ImVec2 size) {
    const u32 horizontal = control_point & 3;
    const u32 vertical = (control_point >> 2) & 3;

    const float x0 = horizontal == 1 ? -size.x * 0.5f : horizontal == 2 ? -size.x : 0.0f;
    const float y0 = vertical == 1 ? -size.y * 0.5f : vertical == 2 ? -size.y : 0.0f;

    return { x0, y0, x0 + size.x, y0 + size.y };
}

// Texture rects are in texels, the vertex shader multiplies them with InvSize. That is 1 / size of the .tex file, while Width and Height
// are the size of a part of it in a few files (common_menu\tex\menu00_ID: 512 of 1024).
ImVec2 get_texture_scale(const GUITexture* texture) {
    if (!texture) {
        return { 1, 1 };
    }

    return {
        texture->InvSize.x > 0.0f ? 1.0f / texture->InvSize.x : std::max(static_cast<float>(texture->Width), 1.0f),
        texture->InvSize.y > 0.0f ? 1.0f / texture->InvSize.y : std::max(static_cast<float>(texture->Height), 1.0f)
    };
}

// The corner colours are set by the params in file order (cGUIObjPolygon::setVertexColor*, 0x142345590 and friends)
CornerColors read_corner_colors(const PropertyList& props) {
    CornerColors colors;

    for (const auto& param : props.entries()) {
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
                // Not normalized when reading (the name has no "Color" in it), 0..255 like the alpha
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

// Appends one quad in triangle strip order (LT, RT, LB, RB). Rectangles of objects always grow downwards on the screen.
void add_rect_quad(std::vector<PreviewVertex>& out, const PreviewProjection& projection, const PreviewContext& ctx,
    float x0, float y0, float x1, float y1, ImVec2 uv_lt, ImVec2 uv_rb, const CornerColors& colors) {
    const float down = projection.View == PreviewView::Flat ? 1.0f : -1.0f;
    const vector3 corners[4] = { { x0, y0 * down, 0 }, { x1, y0 * down, 0 }, { x0, y1 * down, 0 }, { x1, y1 * down, 0 } };
    const ImVec2 uvs[4] = { uv_lt, { uv_rb.x, uv_lt.y }, { uv_lt.x, uv_rb.y }, uv_rb };
    const ImVec4* cols[4] = { &colors.LT, &colors.RT, &colors.LB, &colors.RB };

    for (auto i = 0; i < 4; ++i) {
        out.push_back({ projection.project(ctx.World.apply(corners[i])), uvs[i], to_color(*cols[i], ctx.Tint) });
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

// Colour modifiers of a cGUIObjColorAdjust or an instance, see the colour stacks 0x1425a53d0 (SCALING) and 0x1425a5350 (ATTRIBUTE)
void apply_color_control(const PropertyList& props, PreviewContext& ctx) {
    switch (static_cast<ColorControl>(props.get_u32("ColorControl", static_cast<u32>(ColorControl::NONE)))) {
    case ColorControl::SCALING:
        if (const auto ambient = props.get_vector("AmbientColor")) {
            ctx.Ambient = ctx.Ambient + ctx.Tint * to_vec4(*ambient);
        }

        // ColorScale is a multiplier in linear space (it is excluded from the 0..255 colour normalization)
        if (const auto scale = props.get_vector("ColorScale")) {
            ctx.Tint = ctx.Tint * to_vec4(*scale);
        }
        break;
    case ColorControl::ATTRIBUTE:
        ctx.Saturation = std::clamp(ctx.Saturation + props.get_float("Saturation", 0.0f), -1.0f, 1.0f);
        break;
    default:
        break;
    }
}

bool is_alpha_mask(const PropertyList& props) {
    const auto mask = static_cast<MaskType>(props.get_u32("Mask", 0));
    return mask == MaskType::ALPHA || mask == MaskType::ALPHA_ADD;
}

bool is_visible(const PropertyList& props) {
    return props.get_bool("Visible", true) && !props.get_bool("ForceVisibleOff", false);
}

s32 get_priority(const PropertyList& props) {
    return static_cast<s32>(props.get_u32("Priority", 0));
}

// The colour of a text is set by FontStyleId (the colour of a style), Color or RGB, and Alpha
ImVec4 read_text_color(const PropertyList& props, PreviewText& text) {
    ImVec4 color = { 1, 1, 1, 1 };
    const auto set_rgb = [&color](const ImVec4& rgb) { color = { rgb.x, rgb.y, rgb.z, color.w }; };

    for (const auto& param : props.entries()) {
        if (param.Name == "FontStyleId") {
            if (const auto style = text.find_style_color(param.Value32)) {
                set_rgb(*style);
            }
        } else if (param.Name == "Color") {
            color = to_vec4(param.ValueVector);
        } else if (param.Name == "RGB") {
            set_rgb(to_vec4(param.ValueVector));
        } else if (param.Name == "Alpha") {
            color.w = static_cast<float>(static_cast<s32>(param.Value32)) / 255.0f;
        }
    }

    return color;
}

// The frame of the objects with FixFrame is up to the game, it depends on how much there is to scroll or how full a gauge is.
// Bars and gauges are drawn in full, everything else stays at the first frame.
float get_default_fix_frame(const GUIInstance& instance, const PropertyList& props) {
    switch (instance.Type) {
    case ObjectType::cGUIInstScrollBar: return props.get_float("MaxFixFrame", 0.0f);
    case ObjectType::cGUIInstGauge: return static_cast<float>(static_cast<s32>(props.get_u32("MaxFrame", 0)));
    default: return 0.0f;
    }
}

// Masks only leave what is inside of `area`
void clip_bounds(PreviewContext& ctx, const PreviewStats::Bounds& area) {
    const ImVec2 min = area.Min, max = area.Max;
    ctx.ClipMin = ctx.HasClip ? ImMax(ctx.ClipMin, min) : min;
    ctx.ClipMax = ImMax(ctx.HasClip ? ImMin(ctx.ClipMax, max) : max, ctx.ClipMin);
    ctx.HasClip = true;
}

// The indices of a chain of siblings. Corrupt files could contain a loop, so the walk is bounded by the size of the table.
template<class T>
std::vector<u32> get_siblings(const std::vector<T>& table, s32 first) {
    std::vector<u32> result;
    for (auto index = first; index >= 0 && static_cast<size_t>(index) < table.size() && result.size() < table.size(); index = table[index].NextIndex) {
        result.push_back(static_cast<u32>(index));
    }

    return result;
}

} // namespace

void PreviewRenderState::apply() {
    if (Sampler) {
        Context->PSGetSamplers(0, 1, SavedSampler.ReleaseAndGetAddressOf());
        Context->PSSetSamplers(0, 1, Sampler.GetAddressOf());
    }

    if (Blend) {
        const FLOAT factor[4] = { 1, 1, 1, 1 };
        Context->OMGetBlendState(SavedBlend.ReleaseAndGetAddressOf(), SavedBlendFactor, &SavedSampleMask);
        Context->OMSetBlendState(Blend.Get(), factor, 0xFFFFFFFF);
    }

    if (Shader) {
        Context->PSGetShader(SavedShader.ReleaseAndGetAddressOf(), nullptr, nullptr);
        Context->PSGetConstantBuffers(0, 1, SavedConstants.ReleaseAndGetAddressOf());
        Context->PSSetShader(Shader.Get(), nullptr, 0);
        Context->PSSetConstantBuffers(0, 1, Constants.GetAddressOf());

        if (Mask) {
            Context->PSSetShaderResources(1, 1, Mask->GetAddressOf());
        }

        if (!Textures.empty()) {
            Context->PSSetShaderResources(2, static_cast<UINT>(Textures.size()), Textures.data());
        }
    }
}

void PreviewRenderState::restore() {
    if (Sampler) {
        Context->PSSetSamplers(0, 1, SavedSampler.GetAddressOf());
        SavedSampler.Reset();
    }

    if (Blend) {
        Context->OMSetBlendState(SavedBlend.Get(), SavedBlendFactor, SavedSampleMask);
        SavedBlend.Reset();
    }

    if (Shader) {
        Context->PSSetShader(SavedShader.Get(), nullptr, 0);
        Context->PSSetConstantBuffers(0, 1, SavedConstants.GetAddressOf());
        SavedShader.Reset();
        SavedConstants.Reset();

        if (Mask) {
            // It can't stay bound, the next mask is drawn into the same texture
            ID3D11ShaderResourceView* const none = nullptr;
            Context->PSSetShaderResources(1, 1, &none);
        }
    }
}

void PreviewMask::begin(const PreviewMask* add_to) {
    Context->OMGetRenderTargets(1, SavedTarget.ReleaseAndGetAddressOf(), SavedDepth.ReleaseAndGetAddressOf());
    if (!SavedTarget) {
        return;
    }

    // As large as the target, so a mask pixel is at the same position as the pixel it is for
    Microsoft::WRL::ComPtr<ID3D11Resource> resource;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> target;
    SavedTarget->GetResource(resource.GetAddressOf());

    D3D11_TEXTURE2D_DESC desc{}, current{};
    if (SUCCEEDED(resource.As(&target))) {
        target->GetDesc(&desc);
    }

    if (Texture) {
        Texture->GetDesc(&current);
    }

    if (!Texture || current.Width != desc.Width || current.Height != desc.Height) {
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc = { 1, 0 };
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        desc.CPUAccessFlags = 0;
        desc.MiscFlags = 0;

        Texture.Reset();
        Target.Reset();
        View.Reset();

        if (FAILED(Device->CreateTexture2D(&desc, nullptr, &Texture))
            || FAILED(Device->CreateRenderTargetView(Texture.Get(), nullptr, &Target))
            || FAILED(Device->CreateShaderResourceView(Texture.Get(), nullptr, &View))) {
            Target.Reset();
            return;
        }
    }

    if (add_to && add_to->Texture) {
        Context->CopyResource(Texture.Get(), add_to->Texture.Get());
    } else {
        constexpr FLOAT empty[4] = {};
        Context->ClearRenderTargetView(Target.Get(), empty);
    }

    Context->OMSetRenderTargets(1, Target.GetAddressOf(), nullptr);
}

void PreviewMask::end() {
    if (SavedTarget) {
        Context->OMSetRenderTargets(1, SavedTarget.GetAddressOf(), SavedDepth.Get());
    }

    SavedTarget.Reset();
    SavedDepth.Reset();
}

ImVec2 PreviewProjection::project(const vector3& p) const {
    if (View == PreviewView::Flat) {
        return Offset + ImVec2{ p.x, p.y };
    }

    const ImVec2 center = ViewSize * 0.5f;
    if (View == PreviewView::Pixels3D) {
        return Offset + (center + ImVec2{ p.x, -p.y }) * Scale;
    }

    const float perspective = CAMERA_DISTANCE / std::max(CAMERA_DISTANCE - p.z, 1.0f);
    const float unit = CAMERA_PIXELS_PER_UNIT * ViewSize.y / 1080.0f;
    const ImVec2 position = CAMERA_ORIGIN * ViewSize + ImVec2{ p.x, -p.y } * unit;
    return Offset + (center + (position - center) * perspective) * Scale;
}

float PreviewProjection::get_pixels_per_unit() const {
    switch (View) {
    case PreviewView::Camera3D: return CAMERA_PIXELS_PER_UNIT * ViewSize.y / 1080.0f * Scale;
    case PreviewView::Pixels3D: return Scale;
    default: return 1.0f;
    }
}

GUIPreviewRenderer::GUIPreviewRenderer(GUIFile& file, ID3D11Device* device, ID3D11DeviceContext* context)
    : m_file(file), m_device(device), m_context(context) {
}

// An empty texture for materials that lack one, color is 0xAABBGGRR
ID3D11ShaderResourceView* GUIPreviewRenderer::get_color_texture(u32 color) {
    auto& view = m_color_textures[color];
    if (!view) {
        const CD3D11_TEXTURE2D_DESC desc(DXGI_FORMAT_R8G8B8A8_UNORM, 1, 1, 1, 1, D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_IMMUTABLE);
        const D3D11_SUBRESOURCE_DATA data = { .pSysMem = &color, .SysMemPitch = sizeof color };

        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        if (FAILED(m_device->CreateTexture2D(&desc, &data, &texture)) || FAILED(m_device->CreateShaderResourceView(texture.Get(), nullptr, &view))) {
            throw std::runtime_error("Could not create a texture for the preview");
        }
    }

    return view.Get();
}

PreviewRenderState* GUIPreviewRenderer::get_render_state(SamplerMode sampler, BlendState blend, const PreviewContext& ctx, const PreviewMaterial* material) {
    D3D11_BLEND_DESC blend_desc{};
    const bool override_blend = make_blend_desc(blend, blend_desc);
    const bool override_sampler = sampler != SamplerMode::WrapLinear; // ImGui's own sampler is linear + wrap

    const bool has_ambient = ctx.Ambient.x != 0.0f || ctx.Ambient.y != 0.0f || ctx.Ambient.z != 0.0f;
    const bool has_scale = ctx.Tint.x != 1.0f || ctx.Tint.y != 1.0f || ctx.Tint.z != 1.0f;
    const bool override_shader = has_ambient || has_scale || ctx.Saturation != 0.0f || ctx.Mask >= 0 || material;

    if (!override_blend && !override_sampler && !override_shader) {
        return nullptr;
    }

    const RenderStateKey key = {
        .Sampler = sampler,
        .Blend = override_blend ? static_cast<u32>(blend) : 0u,
        .Color = { ctx.Tint.x, ctx.Tint.y, ctx.Tint.z, ctx.Saturation, ctx.Ambient.x, ctx.Ambient.y, ctx.Ambient.z, ctx.Mask >= 0 ? 1.0f : 0.0f },
        .Material = material ? *material : PreviewMaterial{},
        .Mask = ctx.Mask,
    };

    if (const auto it = m_render_states.find(key); it != m_render_states.end()) {
        return it->second.get();
    }

    auto state = std::make_unique<PreviewRenderState>();
    state->Context = m_context;

    if (override_sampler) {
        auto& owned = m_samplers[sampler];
        if (!owned) {
            owned = std::make_unique<Sampler>(m_device, sampler);
        }

        state->Sampler = owned->get();
    }

    if (override_blend) {
        m_device->CreateBlendState(&blend_desc, state->Blend.GetAddressOf());
    }

    if (override_shader) {
        if (!m_shader) {
            Microsoft::WRL::ComPtr<ID3DBlob> code, errors;
            if (FAILED(D3DCompile(PIXEL_SHADER, sizeof PIXEL_SHADER - 1, nullptr, nullptr, nullptr, "main", "ps_4_0", 0, 0, &code, &errors))
                || FAILED(m_device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &m_shader))) {
                throw std::runtime_error("Could not create the pixel shader of the preview");
            }
        }

        std::array<float, std::tuple_size_v<decltype(key.Color)> + std::tuple_size_v<decltype(key.Material.Constants)>> constants;
        std::ranges::copy(key.Material.Constants, std::ranges::copy(key.Color, constants.begin()).out);

        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = sizeof constants;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;

        const D3D11_SUBRESOURCE_DATA data = { .pSysMem = constants.data() };
        if (FAILED(m_device->CreateBuffer(&desc, &data, &state->Constants))) {
            throw std::runtime_error("Could not create a constant buffer for the preview");
        }

        state->Shader = m_shader;
        if (material) {
            state->Textures.assign(material->Textures.begin(), material->Textures.end());
        }

        state->Mask = ctx.Mask >= 0 ? std::addressof(get_mask(ctx.Mask).View) : nullptr;
    }

    return m_render_states.emplace(key, std::move(state)).first->second.get();
}

PreviewMask& GUIPreviewRenderer::get_mask(int index) {
    while (static_cast<size_t>(index) >= m_masks.size()) {
        auto mask = std::make_unique<PreviewMask>();
        mask->Device = m_device;
        mask->Context = m_context;
        m_masks.push_back(std::move(mask));
    }

    return *m_masks[index];
}

// Everything that is drawn until end_mask() goes into the next free mask
void GUIPreviewRenderer::begin_mask(const PreviewContext& ctx, bool add) {
    struct Arguments {
        PreviewMask* Mask;
        const PreviewMask* AddTo;
    };

    Arguments arguments = {
        .Mask = &get_mask(ctx.MaskCount),
        .AddTo = add && ctx.Mask >= 0 ? &get_mask(ctx.Mask) : nullptr,
    };

    // ImGui keeps a copy of the arguments
    m_draw_list->AddCallback([](const ImDrawList*, const ImDrawCmd* cmd) {
        const auto* args = static_cast<const Arguments*>(cmd->UserCallbackData);
        args->Mask->begin(args->AddTo);
    }, &arguments, sizeof arguments);
}

void GUIPreviewRenderer::end_mask(const PreviewContext& ctx) {
    m_draw_list->AddCallback([](const ImDrawList*, const ImDrawCmd* cmd) {
        static_cast<PreviewMask*>(cmd->UserCallbackData)->end();
    }, &get_mask(ctx.MaskCount));
}

// Makes the mask that was just drawn count for everything that uses the context
void GUIPreviewRenderer::enter_mask(PreviewContext& ctx, const PreviewStats::Bounds& bounds, bool add) {
    ctx.Mask = ctx.MaskCount++;

    auto area = bounds;
    if (add && ctx.HasClip) {
        area.extend(ctx.ClipMin);
        area.extend(ctx.ClipMax);
        ctx.HasClip = false;
    }

    clip_bounds(ctx, area);
}

void GUIPreviewRenderer::extend_bounds(const PreviewContext& ctx, ImVec2 p) {
    if (ctx.HasClip) {
        if (ctx.ClipMin.x >= ctx.ClipMax.x || ctx.ClipMin.y >= ctx.ClipMax.y) {
            return; // nothing is left
        }

        p = ImClamp(p, ctx.ClipMin, ctx.ClipMax);
    }

    m_stats.Area.extend(p);
    if (m_instance_bounds) {
        m_instance_bounds->extend(p);
    }
}

GUIPreviewRenderer::AnimationRef GUIPreviewRenderer::find_animation(GUIFile& file, u32 resource_id, u32 animation_id) {
    GUIFile* source = &file;

    if (resource_id != 0xFFFFFFFF) {
        if (!m_library) {
            return {};
        }

        const auto resource = std::ranges::find(file.resources(), resource_id, &GUIResource::ID);
        if (resource == file.resources().end()) {
            ++m_stats.MissingAnimations["resource " + std::to_string(resource_id) + ", animation " + std::to_string(animation_id)];
            return { &file, nullptr };
        }

        source = m_library->get_gui(resource->Path);
        if (!source) {
            m_stats.MissingFiles.insert(resource->Path);
            return { &file, nullptr };
        }
    }

    const auto it = std::ranges::find(source->animations(), animation_id, &GUIAnimation::ID);
    if (it == source->animations().end()) {
        const auto* path = m_library ? m_library->find_gui_path(source) : nullptr;
        ++m_stats.MissingAnimations[(path ? *path + ", " : "") + "animation " + std::to_string(animation_id)];
        return { source, nullptr };
    }

    return { source, &*it };
}

void GUIPreviewRenderer::measure_sequence(const GUIFile& file, const GUIObject& obj, const PropertyList& props, const AnimationPlayback& playback, float speed) {
    if (playback.is_rest() || speed <= 0.0f || props.get_bool("FixFrame", false)) {
        return;
    }

    const auto& item = playback.History.back();
    const auto* sequence = playback::get_object_sequence(file, obj, item.Sequence);
    if (!sequence || sequence->ParamNum == 0) {
        return;
    }

    // A loop never ends, but it can have an intro
    const auto frames = static_cast<float>((sequence->Attr & 1) != 0 ? sequence->LoopStart : sequence->FrameCount);
    m_measured_end = std::max(m_measured_end, playback::END_OF_TIME - (item.Elapsed - frames) / speed);
}

void GUIPreviewRenderer::draw_object_chain(const Scope& scope, s32 first_object_index, const PreviewContext& parent_ctx, AnimationStack& anim_stack) {
    if (parent_ctx.Depth > MAX_OBJECT_DEPTH) {
        return;
    }

    // Siblings are drawn by Priority, those with the same one in the order of the file
    std::vector<std::pair<const GUIObject*, PropertyList>> objects;
    for (const auto index : get_siblings(scope.File->objects(), first_object_index)) {
        const auto& obj = scope.File->objects()[index];
        objects.emplace_back(&obj, playback::evaluate_object(*scope.File, obj, *scope.Playback));
    }

    std::ranges::stable_sort(objects, {}, [](const auto& entry) { return get_priority(entry.second); });

    for (const auto& [obj, props] : objects) {
        draw_object(scope, *obj, props, parent_ctx, anim_stack);
    }
}

void GUIPreviewRenderer::draw_object(const Scope& scope, const GUIObject& obj, const PropertyList& props, const PreviewContext& parent_ctx, AnimationStack& anim_stack) {
    // An invisible object hides its whole subtree (but not its siblings)
    if (!is_visible(props)) {
        return;
    }

    ++m_stats.ObjectsVisited;

    if (m_measuring) {
        measure_sequence(*scope.File, obj, props, *scope.Playback, parent_ctx.Speed);
    }

    PreviewContext ctx = parent_ctx;
    ctx.Depth = parent_ctx.Depth + 1;
    ctx.World = compose_transform(props, parent_ctx.World);

    ImDrawList* const draw_list = m_draw_list;
    GUIFile& file = *scope.File;

    const auto find_texture = [&](std::string_view name) -> const GUITexture* {
        const auto it = std::ranges::find(file.textures(), props.get_u32(name, 0xFFFFFFFF), &GUITexture::ID);
        if (it == file.textures().end()) {
            return nullptr;
        }

        if (!m_measuring && m_library && &file != &m_file && !it->RenderTexture.is_valid()) {
            m_library->load_texture(*it);
        }

        return &*it;
    };

    // Children of a mask are only visible inside of it, the mask itself isn't
    const bool adds_to_mask = static_cast<MaskType>(props.get_u32("Mask", 0)) == MaskType::ALPHA_ADD;
    bool is_mask = is_alpha_mask(props);
    PreviewStats::Bounds mask_bounds;

    // Draws the vertices with the object's sampler / blend state. A missing texture is outlined instead.
    const auto submit = [&](const std::vector<PreviewVertex>& vertices, const GUITexture* texture, const PreviewMaterial* material = nullptr) {
        if (vertices.size() < 4) {
            return;
        }

        const auto blend = static_cast<BlendState>(props.get_u32("BlendState", 0));
        const auto sampler = static_cast<SamplerMode>(props.get_u32("SamplerState", 0));

        // Fully transparent quads count neither for the picture nor for its bounds
        const bool transparent = blend != BlendState::Add && blend != BlendState::Mul
            && std::ranges::all_of(vertices, [](const PreviewVertex& v) { return (v.Col & IM_COL32_A_MASK) == 0; });

        if (transparent && !is_mask) {
            return;
        }

        if (texture && !texture->RenderTexture.is_valid()) {
            m_stats.MissingTextures.emplace(&file, texture->ID);
            is_mask = false; // better show too much than nothing at all

            for (const auto& vertex : vertices) {
                extend_bounds(ctx, vertex.Pos);
            }

            draw_list->AddQuad(vertices[0].Pos, vertices[1].Pos, vertices[3].Pos, vertices[2].Pos, IM_COL32(255, 80, 80, 110));
            return;
        }

        if (blend > BlendState::BlendInvAlpha && blend != BlendState::Add && blend != BlendState::Mul
            && blend != BlendState::AddAlpha && blend != BlendState::AddInvAlpha) {
            ++m_stats.Approximations["BlendState " + std::string(enum_to_string(blend)) + " (drawn as BlendAlpha)"];
        }

        PreviewContext state_ctx = ctx;

        if (is_mask) {
            for (const auto& vertex : vertices) {
                mask_bounds.extend(vertex.Pos);
            }

            // A mask inside of another one is cut off by it, unless it adds to it
            begin_mask(ctx, adds_to_mask);
            if (adds_to_mask) {
                state_ctx.Mask = -1;
            }
        } else {
            for (const auto& vertex : vertices) {
                extend_bounds(ctx, vertex.Pos);
            }
        }

        const auto state = get_render_state(sampler, blend, state_ctx, material);

        if (state) {
            draw_list->AddCallback([](const ImDrawList*, const ImDrawCmd* cmd) {
                static_cast<PreviewRenderState*>(cmd->UserCallbackData)->apply();
            }, state);
        }

        submit_quads(draw_list, texture != nullptr, texture ? to_imgui_texture(texture->RenderTexture) : ImTextureID{}, vertices);
        m_stats.Quads += static_cast<u32>(vertices.size() / 4);

        if (state) {
            draw_list->AddCallback([](const ImDrawList*, const ImDrawCmd* cmd) {
                static_cast<PreviewRenderState*>(cmd->UserCallbackData)->restore();
            }, state);
        }

        if (is_mask) {
            end_mask(ctx);
        }
    };

    std::vector<PreviewVertex> vertices;
    bool pop_clip_rect = false;

    // The rectangles are only needed to find out how large the content of a 3D file is
    const auto measure_rect = [&](const LocalRect& rect) {
        for (const auto& corner : { vector3{ rect.X0, rect.Y0, 0 }, vector3{ rect.X1, rect.Y1, 0 } }) {
            const auto p = ctx.World.apply(corner);
            m_measured_size = std::max({ m_measured_size, std::abs(p.x), std::abs(p.y) });
        }
    };

    switch (obj.Type) {
    case ObjectType::cGUIObjColorAdjust:
        apply_color_control(props, ctx);
        if (ctx.Tint.w <= 0.0f) {
            return; // nothing below is visible, the engine doesn't draw it either
        }
        break;

    case ObjectType::cGUIObjPolygon: [[fallthrough]];
    case ObjectType::cGUIObjTexture: {
        const bool is_texture = obj.Type == ObjectType::cGUIObjTexture;
        const auto p_size = props.get_vector("Size");
        const auto p_rect = props.get_vector("mTextureRect");
        const GUITexture* texture = nullptr;

        if (is_texture) {
            texture = find_texture("Texture");
            if (!texture || texture->Width == 0 || texture->Height == 0) {
                break;
            }
        }

        const auto [texture_width, texture_height] = get_texture_scale(texture);

        // mTextureRect = (left, top, right, bottom) in texture pixels
        float rect_l = 0.0f, rect_t = 0.0f, rect_r = texture_width, rect_b = texture_height;
        if (p_rect) {
            rect_l = p_rect->x;
            rect_t = p_rect->y;
            rect_r = p_rect->z;
            rect_b = p_rect->w;
        }

        ImVec2 size = { 0, 0 };
        if (p_size) {
            size = { p_size->x, p_size->y };
        } else if (is_texture) {
            size = { std::abs(rect_r - rect_l), std::abs(rect_b - rect_t) };
        }

        if (size.x == 0.0f || size.y == 0.0f) {
            break;
        }

        const auto rect = get_control_point_rect(props.get_u32("ControlPoint", 0), size);
        if (m_measuring) {
            measure_rect(rect);
            break;
        }

        if (props.get_bool("Reverse", false)) {
            ++m_stats.Approximations["Reverse (ignored)"];
        }

        const auto colors = read_corner_colors(props);

        // With a linear sampler the engine insets the UV rect by half a texel (cGUIObjTexture::drawQuad)
        float uv_l = rect_l, uv_t = rect_t, uv_r = rect_r, uv_b = rect_b;
        if (is_texture && props.get_u32("SamplerState", 0) < 2) {
            const float inset_x = rect_r < rect_l ? -0.5f : 0.5f;
            const float inset_y = rect_b < rect_t ? -0.5f : 0.5f;
            uv_l += inset_x;
            uv_r -= inset_x;
            uv_t += inset_y;
            uv_b -= inset_y;
        }

        const auto tiling = static_cast<TilingMode>(props.get_u32("Tiling", 0));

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

                        add_rect_quad(vertices, m_projection, ctx, x0, y0, x1, y1,
                            { uv_l / texture_width, uv_t / texture_height },
                            { u1 / texture_width, v1 / texture_height },
                            colors);
                    }
                }

                submit(vertices, texture);
                break;
            }
        }

        add_rect_quad(vertices, m_projection, ctx, rect.X0, rect.Y0, rect.X1, rect.Y1,
            { uv_l / texture_width, uv_t / texture_height },
            { uv_r / texture_width, uv_b / texture_height },
            colors);

        submit(vertices, texture);
    } break;

    case ObjectType::cGUIObjMaterial: {
        // See 0x14233d980: one quad with two texture rects, the shader decides which of the params are used
        const auto shader = static_cast<MaterialShader>(props.get_u32("ShaderType", 2));
        const char* const main_texture = shader == MaterialShader::ICON ? "Icon Albedo Texture"
            : shader == MaterialShader::GBUFFER ? "GBuffer Albedo Texture" : "NAF Albedo Texture";

        const auto size = props.get_vector("Size");
        const auto texture = find_texture(main_texture);
        if (!size || size->x == 0.0f || size->y == 0.0f || !texture || texture->Width == 0 || texture->Height == 0) {
            break;
        }

        const auto rect = get_control_point_rect(props.get_u32("ControlPoint", 0), { size->x, size->y });
        if (m_measuring) {
            measure_rect(rect);
            break;
        }

        const auto find_material_texture = [&](std::string_view name, u32 default_color) -> ID3D11ShaderResourceView* {
            const auto other = find_texture(name);
            if (other && !other->RenderTexture.is_valid()) {
                m_stats.MissingTextures.emplace(&file, other->ID);
            }

            return other && other->RenderTexture.is_valid() ? other->RenderTexture.get_view().Get() : get_color_texture(default_color);
        };

        const auto read = [&](std::string_view name, const ImVec4& default_value) {
            const auto value = props.get_vector(name);
            return value ? to_vec4(*value) : default_value;
        };

        // These are factors in linear space, 1 = white. They were divided by 255 when reading because of their name.
        const auto read_color = [&](std::string_view name) {
            const auto value = props.get_vector(name);
            return value ? to_vec4(*value) * ImVec4{ 255, 255, 255, 255 } : ImVec4{ 1, 1, 1, 1 };
        };

        // Texture rects in pixels of their texture, linear samplers get half a texel of distance
        const auto read_uv = [&](std::string_view name, const GUITexture* source) {
            auto uv = read(name, {});
            if (props.get_u32("SamplerState", 0) < 2) {
                const float inset_x = uv.z < uv.x ? -0.5f : 0.5f;
                const float inset_y = uv.w < uv.y ? -0.5f : 0.5f;
                uv = { uv.x + inset_x, uv.y + inset_y, uv.z - inset_x, uv.w - inset_y };
            }

            const auto [width, height] = get_texture_scale(source);
            return ImVec4{ uv.x / width, uv.y / height, uv.z / width, uv.w / height };
        };

        PreviewMaterial material;
        size_t position = 0;
        const auto add = [&](const ImVec4& value) {
            for (const float component : { value.x, value.y, value.z, value.w }) {
                material.Constants[position++] = component;
            }
        };

        const auto noise_offset = read("NAF Noise UV", {});
        const auto light = read("Icon Light Dir", { 0.707107f, 0.707107f, 0, 0 });

        add(read_uv("UV", texture));
        add(read_uv("UV2", find_texture(shader == MaterialShader::ICON ? "Icon Noise Texture" : "NAF Fade Texture")));
        add({ noise_offset.x, noise_offset.y, noise_offset.z, props.get_float("NAF Noise UV Bias", 5.0f) });
        add({ props.get_float("NAF Noise Brightness", 42.0f), props.get_float("NAF Noise Alpha", 0.5f),
            props.get_float("NAF Fade Blend Rate", 0.1f), props.get_float("NAF Fade Alpha", 1.0f) });
        add(read_color("NAF Fade Color"));
        add(read_color("Icon Noise Color"));
        add(read_color("Icon Emissive Color"));
        add(read_color("Icon Specular Color"));
        add(read_color("Icon Light Color"));
        add({ light.x, light.y, light.z, static_cast<float>(shader) });

        // The defaults are the ones of 0x1425a57c0 and 0x1425a56f0
        constexpr u32 WHITE = 0xFFFFFFFF, BLACK = 0, FLAT_NORMAL = 0xFFFF8080;
        material.Textures.fill(get_color_texture(BLACK));
        if (shader == MaterialShader::NOISE_AND_FADE) {
            material.Textures[0] = find_material_texture("NAF Fade Texture", WHITE);
        } else if (shader == MaterialShader::ICON) {
            material.Textures[1] = find_material_texture("Icon Noise Texture", WHITE);
            material.Textures[2] = find_material_texture("Icon Normal Texture", FLAT_NORMAL);
            material.Textures[3] = find_material_texture("Icon Emissive Texture", BLACK);
            material.Textures[4] = find_material_texture("Icon Edge Texture", BLACK);
        } else {
            ++m_stats.Approximations["Material lit by the scene (drawn without lighting)"];
        }

        add_rect_quad(vertices, m_projection, ctx, rect.X0, rect.Y0, rect.X1, rect.Y1, { 0, 0 }, { 1, 1 }, read_corner_colors(props));
        submit(vertices, texture, &material);
    } break;

    case ObjectType::cGUIObjTextureSet: {
        // The geometry lives in the file's vertex buffer, see "cGUIObjTextureSet" in docs/mhw-gui-preview-notes.md:
        // the engine vertex is 2 x vector4 (position, texel), a quad is 4 strip vertices followed by 2 degenerate ones
        // and the whole set is `DataNum * 6 - 2` vertices starting at `VertexIndex`.
        const auto texture = find_texture("Texture");
        const auto quad_count = static_cast<size_t>(obj.ExtendData.TextureSet.DataNum);
        const auto first_vertex = static_cast<size_t>(obj.ExtendData.TextureSet.VertexIndex);

        if (!texture || texture->Width == 0 || texture->Height == 0 || quad_count == 0 || obj.ExtendDataOffset == -1) {
            break;
        }

        if ((first_vertex + quad_count * 6 - 2) * 2 > file.vertices().size()) {
            break; // corrupt / unexpected data
        }

        const auto [texture_width, texture_height] = get_texture_scale(texture);
        const auto colors = read_corner_colors(props); // a single tint, all corners are equal for this type
        const auto color = to_color(colors.LT, ctx.Tint);

        vertices.reserve(quad_count * 4);

        for (size_t q = 0; q < quad_count; ++q) {
            for (size_t i = 0; i < 4; ++i) {
                const size_t vertex = first_vertex + q * 6 + i;
                const auto& position = file.vertices()[vertex * 2].V;
                const auto& texel = file.vertices()[vertex * 2 + 1].V;

                if (m_measuring) {
                    measure_rect({ position.x, position.y, position.x, position.y });
                    continue;
                }

                vertices.push_back({
                    m_projection.project(ctx.World.apply({ position.x, position.y, 0.0f })),
                    { texel.x / texture_width, texel.y / texture_height },
                    color
                });
            }
        }

        submit(vertices, texture);
    } break;

    case ObjectType::cGUIObjChildAnimationRoot: {
        const auto& data = obj.ExtendData.ChildAnimationRoot;
        if (obj.ExtendDataOffset == -1 || data.AnimationId == -1) {
            break;
        }

        const auto [child_file, child_animation] = find_animation(file, static_cast<u32>(data.GUIResourceId), static_cast<u32>(data.AnimationId));
        if (!child_file) {
            ++m_stats.UnsupportedObjects[obj.Type]; // refers to an animation of another file that isn't available
            break;
        }

        const std::pair<const GUIFile*, u32> key = { child_file, static_cast<u32>(data.AnimationId) };
        if (!child_animation || std::ranges::find(anim_stack, key) != anim_stack.end()) {
            break; // unknown animation or a cycle
        }

        // It is drawn in this object's space
        const auto child_playback = playback::evaluate_child_animation(file, obj, *scope.Playback, *child_file, *child_animation);
        anim_stack.push_back(key);
        draw_object_chain({ child_file, &child_playback }, static_cast<s32>(child_animation->RootObjectIndex), ctx, anim_stack);
        anim_stack.pop_back();
    } break;

    case ObjectType::cGUIObjScissorMask: {
        const auto size = props.get_vector("Size");
        if (m_measuring || !size || !props.get_bool("Enable", true)) {
            break;
        }

        // Children are cut off at the rectangle. ImGui can only clip to an upright one, that is what all files have.
        const auto rect = get_control_point_rect(props.get_u32("ControlPoint", 0), { size->x, size->y });
        add_rect_quad(vertices, m_projection, ctx, rect.X0, rect.Y0, rect.X1, rect.Y1, {}, {}, {});
        PreviewStats::Bounds area;
        for (const auto& vertex : vertices) {
            area.extend(vertex.Pos);
        }

        clip_bounds(ctx, area);
        draw_list->PushClipRect(area.Min, area.Max, true);
        pop_clip_rect = true;
    } break;

    case ObjectType::cGUIObjMessage: [[fallthrough]];
    case ObjectType::cGUIObjSizeAdjustMessage: [[fallthrough]];
    case ObjectType::cGUIObjText:
        if (m_measuring) {
            if (const auto size = props.get_vector("Size")) {
                measure_rect(get_control_point_rect(props.get_u32("ControlPoint", 0), { size->x, size->y }));
            }
        } else if (m_text) {
            // The game switches between two more sets of these (Normal..., Adjust...), what it goes by isn't known
            if (obj.Type == ObjectType::cGUIObjSizeAdjustMessage) {
                ++m_stats.Approximations["cGUIObjSizeAdjustMessage (Normal... / Adjust... ignored)"];
            }

            draw_text(file, obj, props, ctx);
        } else {
            ++m_stats.UnsupportedObjects[obj.Type];
        }
        break;

    case ObjectType::cGUIObjRoot: [[fallthrough]];
    case ObjectType::cGUIObjNull: [[fallthrough]];
    case ObjectType::cGUIObjHitRect:
        break; // nothing to see

    default:
        // Effects are particles (.efx), which aren't drawn. They can still have children.
        is_mask = false;
        ++m_stats.UnsupportedObjects[obj.Type];
        break;
    }

    if (is_mask && !m_measuring) {
        if (mask_bounds.Valid) {
            enter_mask(ctx, mask_bounds, adds_to_mask);
        } else if (!adds_to_mask) {
            return; // an empty mask, e.g. of a gauge at 0%
        }
    }

    if (obj.ChildIndex != -1) {
        draw_object_chain(scope, obj.ChildIndex, ctx, anim_stack);
    }

    if (pop_clip_rect) {
        draw_list->PopClipRect();
    }
}

// See 0x14233e5d0: the font filters are drawn behind the letters, slot 1 below slot 0
void GUIPreviewRenderer::draw_text(const GUIFile& file, const GUIObject& obj, const PropertyList& props, const PreviewContext& ctx) {
    const auto box = props.get_vector("Size");
    const auto font_size = props.get_vector("FontSize");
    if (!box || !font_size || font_size->x <= 0.0f || font_size->y <= 0.0f) {
        return;
    }

    PreviewStats::Text info{ .File = &file, .Object = &obj, .Instance = m_current_instance };
    info.Font = static_cast<s32>(props.get_u32("Font", 0));
    info.FontSize = { font_size->x, font_size->y };
    info.Color = read_text_color(props, *m_text);

    if (const auto it = m_texts.find(obj.Name); it != m_texts.end()) {
        info.Shown = it->second;
        info.IsPlaceholder = false;
    } else {
        // Nearly all of them are called msg_something
        info.Shown = obj.Name.starts_with("msg_") && obj.Name.size() > 4 ? obj.Name.substr(4) : obj.Name;
    }

    const auto letter_space = static_cast<float>(static_cast<s32>(props.get_u32("LetterSpace", 0)));
    const auto text = m_text->layout(info.Shown, info.Font, letter_space / font_size->x);
    if (!text) {
        ++m_stats.UnsupportedObjects[obj.Type]; // no fonts
        return;
    }

    // ---- place the lines in the box
    const u32 layout = props.get_u32("Layout", 0);
    const u32 horizontal = layout & 0xF; // 0 left, 1 centre, 2 right
    const u32 vertical = layout >> 4;    // 0 top, 1 middle, 2 bottom

    const auto rect = get_control_point_rect(props.get_u32("ControlPoint", 0), { box->x, box->y });
    const auto& lines = text->Lines;
    const float letter_height = font_size->y * (text->Ascent + text->Descent);
    const float line_height = letter_height + static_cast<float>(static_cast<s32>(props.get_u32("LineSpace", 0)));
    const float height = letter_height + line_height * static_cast<float>(lines.size() - 1);
    const float top = vertical == 1 ? (rect.Y0 + rect.Y1 - height) * 0.5f : vertical == 2 ? rect.Y1 - height : rect.Y0;

    float longest = 0.0f;
    for (const auto& line : lines) {
        longest = std::max(longest, line.Width * font_size->x);
    }

    // AutoScale squeezes text that is too long into the box
    const float squeeze = props.get_bool("AutoScale", false) && longest > box->x && box->x > 0.0f ? box->x / longest : 1.0f;

    // ---- the letters are rasterized in the size they have on the screen
    const float down = m_projection.View == PreviewView::Flat ? 1.0f : -1.0f;
    const float screen_scale = length(ctx.World.Y) * m_projection.get_pixels_per_unit();
    const int pixels = static_cast<int>(std::lround(std::clamp(font_size->y * screen_scale, 1.0f, 400.0f)));
    const ImVec2 unit = { font_size->x / static_cast<float>(pixels) * squeeze, font_size->y / static_cast<float>(pixels) }; // of a pixel of a letter

    const auto blend = static_cast<BlendState>(props.get_u32("BlendState", 0));
    const auto state = get_render_state(SamplerMode::ClampLinear, blend, ctx, nullptr);

    const auto draw_layer = [&](const PreviewTextStyle& style, const ImVec4& color, ImVec2 offset) {
        const auto packed_color = to_color(color, ctx.Tint);
        if ((packed_color & IM_COL32_A_MASK) == 0) {
            return;
        }

        std::map<ID3D11ShaderResourceView*, std::vector<PreviewVertex>> batches; // by page of the atlas

        for (size_t i = 0; i < lines.size(); ++i) {
            const auto& line = lines[i];
            const float width = line.Width * font_size->x * squeeze;
            const float left = horizontal == 1 ? (rect.X0 + rect.X1 - width) * 0.5f : horizontal == 2 ? rect.X1 - width : rect.X0;
            const float baseline = top + font_size->y * text->Ascent + line_height * static_cast<float>(i);

            for (const auto& letter : line.Letters) {
                const auto& glyph = m_text->get_glyph(*letter.Font, letter.Glyph, pixels, style);
                if (!glyph.Texture) {
                    continue;
                }

                const ImVec2 pen = { left + letter.X * font_size->x * squeeze + offset.x, baseline + offset.y };
                const ImVec2 min = pen + glyph.Min * unit, max = pen + glyph.Max * unit;
                const ImVec2 corners[4] = { min, { max.x, min.y }, { min.x, max.y }, max };
                const ImVec2 uvs[4] = { glyph.UVMin, { glyph.UVMax.x, glyph.UVMin.y }, { glyph.UVMin.x, glyph.UVMax.y }, glyph.UVMax };

                for (int c = 0; c < 4; ++c) {
                    const auto position = m_projection.project(ctx.World.apply({ corners[c].x, corners[c].y * down, 0.0f }));
                    batches[glyph.Texture].push_back({ position, uvs[c], packed_color });
                    info.Area.extend(position);
                }
            }
        }

        for (const auto& [texture, vertices] : batches) {
            if (state) {
                m_draw_list->AddCallback([](const ImDrawList*, const ImDrawCmd* cmd) {
                    static_cast<PreviewRenderState*>(cmd->UserCallbackData)->apply();
                }, state);
            }

            submit_quads(m_draw_list, true, reinterpret_cast<ImTextureID>(texture), vertices);
            m_stats.Quads += static_cast<u32>(vertices.size() / 4);

            if (state) {
                m_draw_list->AddCallback([](const ImDrawList*, const ImDrawCmd* cmd) {
                    static_cast<PreviewRenderState*>(cmd->UserCallbackData)->restore();
                }, state);
            }
        }
    };

    for (const auto* slot : { "FontFilter1", "FontFilter0" }) {
        const auto* filter = find_font_filter(file, props.get_u32(slot, 0xFFFFFFFF));
        if (!filter) {
            continue;
        }

        const auto* field = dynamic_cast<const GUIFontFilterDistanceField*>(filter);
        if (!field) {
            ++m_stats.Approximations["Font filter " + std::string(enum_to_string(filter->Type)) + " (not drawn)"];
            continue;
        }

        const float pixels_per_step = static_cast<float>(pixels) * FILTER_STEP;
        const float radians = static_cast<float>(field->OffsetAngle) * DEG_TO_RAD;
        const float distance = static_cast<float>(field->Offset) * font_size->y / 32.0f;

        for (u32 i = std::min(field->ParamNum, 2u); i-- > 0;) {
            const auto& layer = field->Params[i];
            const PreviewTextStyle style = {
                .Border = static_cast<float>(layer.Size) * pixels_per_step,
                .Softness = std::max(static_cast<float>(layer.Softness) * pixels_per_step, 0.5f)
            };

            auto color = to_vec4(GUIFontFilter::color_to_vector4(layer.Color));
            color.w *= info.Color.w;
            draw_layer(style, color, { std::cos(radians) * distance, std::sin(radians) * distance });
        }
    }

    draw_layer({}, info.Color, { 0, 0 });

    if (info.Area.Valid) {
        extend_bounds(ctx, info.Area.Min);
        extend_bounds(ctx, info.Area.Max);
        // ColorScale is linear
        const auto scale = [](float value, float factor) { return value * std::pow(std::max(factor, 0.0f), 1.0f / 2.2f); };
        info.Color = { scale(info.Color.x, ctx.Tint.x), scale(info.Color.y, ctx.Tint.y), scale(info.Color.z, ctx.Tint.z), info.Color.w * ctx.Tint.w };
        m_stats.Texts.push_back(std::move(info));
    }
}

// Filters with 0x01000000 in their ID are the ones of ui\font\common_filter_world, all files share them
const GUIFontFilter* GUIPreviewRenderer::find_font_filter(const GUIFile& file, u32 id) {
    if (id == 0xFFFFFFFF) {
        return nullptr;
    }

    const GUIFile* source = &file;
    if ((id & 0xFF000000) == 0x01000000) {
        source = m_library ? m_library->get_gui("ui\\font\\common_filter_world") : nullptr;
        id &= 0x00FFFFFF;
    }

    if (!source) {
        return nullptr;
    }

    const auto it = std::ranges::find_if(source->font_filters(), [id](const auto& filter) { return filter && filter->ID == id; });
    return it != source->font_filters().end() ? it->get() : nullptr;
}

void GUIPreviewRenderer::draw_instance_chain(s32 first_instance_index, const PreviewContext& parent_ctx, bool visible) {
    if (parent_ctx.Depth > MAX_OBJECT_DEPTH) {
        return;
    }

    auto instances = get_siblings(m_file.instances(), first_instance_index);
    std::ranges::stable_sort(instances, {}, [&](u32 index) { return get_priority(m_instances[index].Properties); });

    for (const auto index : instances) {
        draw_instance(index, m_instances[index].Properties, parent_ctx, visible, false);
    }
}

// `visible` is false on the way to the instance that is the only one to draw, `copy` for the second and later copies of a button
void GUIPreviewRenderer::draw_instance(u32 index, const PropertyList& props, const PreviewContext& parent_ctx, bool visible, bool copy) {
    const auto& instance = m_file.instances()[index];
    const auto& state = m_instances[index];

    // Instances that don't run or are invisible hide everything below them, see 0x14234dd60
    if (!state.Executing || !is_visible(props)) {
        return;
    }

    if (m_only_instance == index) {
        visible = true;
    }

    PreviewContext ctx = parent_ctx;
    ctx.Depth = parent_ctx.Depth + 1;

    // Aligned instances keep their distance to a corner / side of the view
    std::optional<vector3> anchor;
    if (!m_file.is_3d()) {
        anchor = get_alignment_anchor(props, m_projection.ViewSize.x, m_projection.ViewSize.y);
        if (anchor) {
            anchor = m_root_transform.apply(*anchor);
        }
    }

    ctx.World = compose_transform(props, parent_ctx.World, anchor ? &*anchor : nullptr);

    apply_color_control(props, ctx);
    if (ctx.Tint.w <= 0.0f) {
        return;
    }

    if (instance.Type == ObjectType::cGUIInstScissorMask && !m_measuring) {
        if (const auto size = props.get_vector("Size"); size && props.get_bool("Enable", true)) {
            const auto rect = get_control_point_rect(props.get_u32("ControlPoint", 0), { size->x, size->y });
            std::vector<PreviewVertex> vertices;
            add_rect_quad(vertices, m_projection, ctx, rect.X0, rect.Y0, rect.X1, rect.Y1, {}, {}, {});

            PreviewStats::Bounds bounds;
            for (const auto& vertex : vertices) {
                bounds.extend(vertex.Pos);
            }

            clip_bounds(ctx, bounds);
            m_draw_list->PushClipRect(bounds.Min, bounds.Max, true);
        }
    }

    // The animation
    const auto animation_id = props.get_u32("AnimationId", 0xFFFFFFFF);
    const auto resource_id = props.get_u32("ResourceId", 0xFFFFFFFF);

    if (visible && animation_id != 0xFFFFFFFF) {
        PreviewStats::Instance info{ .Index = index };
        const auto [file, animation] = find_animation(m_file, resource_id, animation_id);

        if (!file) {
            ++m_stats.UnsupportedObjects[instance.Type]; // the animation is in another file that isn't available
        } else if (animation) {
            AnimationPlayback playback{ .FixFrame = get_default_fix_frame(instance, props) };
            if (const auto it = m_fix_frames.find(index); it != m_fix_frames.end()) {
                playback.FixFrame = it->second;
            }

            for (const auto& [sequence_id, elapsed] : state.Sequences) {
                if (const auto sequence = playback::find_sequence(*file, *animation, sequence_id)) {
                    playback.History.push_back({ *sequence, elapsed });
                    info.SequenceId = sequence_id;
                    info.Frame = elapsed;
                }
            }

            PreviewContext animation_ctx = ctx;
            animation_ctx.Speed = props.get_float("Speed", 1.0f);

            // The animation of a masking instance isn't drawn, child instances are only visible where it is
            const bool adds_to_mask = static_cast<MaskType>(props.get_u32("Mask", 0)) == MaskType::ALPHA_ADD;
            const bool is_mask = is_alpha_mask(props) && !m_measuring;
            const auto saved_area = m_stats.Area;

            if (is_mask) {
                begin_mask(ctx, adds_to_mask);
                ++animation_ctx.MaskCount;
                if (adds_to_mask) {
                    animation_ctx.Mask = -1;
                }
            }

            m_instance_bounds = &info.Area;
            m_current_instance = index;

            AnimationStack anim_stack = { { file, animation->ID } };
            draw_object_chain({ file, &playback }, static_cast<s32>(animation->RootObjectIndex), animation_ctx, anim_stack);

            m_instance_bounds = nullptr;
            m_current_instance.reset();
            info.File = file;
            info.Animation = animation;

            if (is_mask) {
                end_mask(ctx);
                m_stats.Area = saved_area;
                enter_mask(ctx, info.Area, adds_to_mask);
            }

            if (!copy) {
                m_stats.Instances.push_back(info);
            } else if (const auto it = std::ranges::find(m_stats.Instances, index, &PreviewStats::Instance::Index); it != m_stats.Instances.end()) {
                ++it->Copies;
            }
        }
    }

    // The children
    if (instance.Type == ObjectType::cGUIInstButtonList && props.get_u32("DuplicateNum", 0) > 0) {
        draw_button_list(index, props, ctx, visible);
    } else {
        draw_instance_chain(instance.ChildIndex, ctx, visible);
    }

    if (instance.Type == ObjectType::cGUIInstScissorMask && !m_measuring && props.get_vector("Size") && props.get_bool("Enable", true)) {
        m_draw_list->PopClipRect();
    }
}

// The engine fills a list by copying its first button (0x140b7fef0), the original ones are hidden
void GUIPreviewRenderer::draw_button_list(u32 index, const PropertyList& props, const PreviewContext& ctx, bool visible) {
    const auto count = std::min(props.get_u32("DuplicateNum", 0), MAX_BUTTON_COPIES);
    const float distance = props.get_float("DuplicateSpace", 0.0f) + props.get_float("DuplicateButtonSize", 0.0f);
    const char* const axis = props.get_u32("Type", 0) == 1 ? "PosX" : "PosY";

    auto children = get_siblings(m_file.instances(), m_file.instances()[index].ChildIndex);
    std::ranges::stable_sort(children, {}, [&](u32 child) { return get_priority(m_instances[child].Properties); });

    std::optional<u32> button;
    for (const auto child : get_siblings(m_file.instances(), m_file.instances()[index].ChildIndex)) {
        if (!button && m_file.instances()[child].Type == ObjectType::cGUIInstAutoAnimation) {
            button = child;
        }
    }

    for (const auto child : children) {
        if (m_file.instances()[child].Type != ObjectType::cGUIInstAutoAnimation) {
            draw_instance(child, m_instances[child].Properties, ctx, visible, false);
            continue;
        }

        if (child != button) {
            continue;
        }

        for (u32 i = 0; i < count; ++i) {
            PropertyList copy = m_instances[child].Properties;
            copy.add(PropertyList::Entry{
                .Name = axis,
                .Type = ParamType::FLOAT,
                .ValueFloat = copy.get_float(axis, 0.0f) + static_cast<float>(i) * distance
            });

            draw_instance(child, copy, ctx, visible, i > 0);
        }
    }
}

const GUIAnimation* GUIPreviewRenderer::find_instance_animation(GUIFile& file, const GUIInstance& instance) {
    const auto resource_param = file.find_init_param(instance, "ResourceId");
    if (resource_param && resource_param->Value32 != 0xFFFFFFFF) {
        return nullptr; // plays an animation of another file
    }

    const auto animation_param = file.find_init_param(instance, "AnimationId");
    if (!animation_param || animation_param->Value32 == 0xFFFFFFFF) {
        return nullptr;
    }

    const auto it = std::ranges::find_if(file.animations(), [animation_param](const GUIAnimation& anim) {
        return anim.ID == animation_param->Value32;
    });

    return it != file.animations().end() ? &*it : nullptr;
}

void GUIPreviewRenderer::begin_drawing(ImDrawList* draw_list, ImVec2 origin, ImVec2 offset, float scale) {
    m_draw_list = draw_list;
    m_stats = {};
    m_projection.ViewSize = { static_cast<float>(m_file.get_width()), static_cast<float>(m_file.get_height()) };
    m_root_transform = {};

    if (!m_file.is_3d()) {
        m_projection.View = PreviewView::Flat;
        m_projection.Offset = origin;
        m_root_transform.X = { scale, 0, 0 };
        m_root_transform.Y = { 0, scale, 0 };
        m_root_transform.T = { offset.x, offset.y, 0 };
    } else {
        m_projection.View = m_measured_size > MAX_WORLD_SIZE ? PreviewView::Pixels3D : PreviewView::Camera3D;
        m_projection.Offset = origin + offset;
        m_projection.Scale = scale;
    }
}

template<class F>
float GUIPreviewRenderer::measure(F&& draw) {
    m_measuring = true;
    m_measured_end = 0.0f;
    m_measured_size = 0.0f;
    m_root_transform = {};
    m_projection.ViewSize = { static_cast<float>(m_file.get_width()), static_cast<float>(m_file.get_height()) };

    PreviewContext ctx;
    draw(ctx);

    m_measuring = false;
    return std::ceil(m_measured_end);
}

void GUIPreviewRenderer::draw_animation(ImDrawList* draw_list, const GUIAnimation& animation, ImVec2 origin, ImVec2 offset, float scale) {
    const AnimationPlayback rest;
    m_flows.clear();
    m_frame = 0.0f;

    const auto draw = [&](const PreviewContext& ctx) {
        AnimationStack anim_stack = { { &m_file, animation.ID } };
        draw_object_chain({ &m_file, &rest }, static_cast<s32>(animation.RootObjectIndex), ctx, anim_stack);
    };

    if (m_file.is_3d()) {
        (void)measure(draw);
    }

    begin_drawing(draw_list, origin, offset, scale);
    draw({ .World = m_root_transform });
    m_draw_list = nullptr;
}

void GUIPreviewRenderer::draw_animation(ImDrawList* draw_list, const GUIAnimation& animation, u32 sequence, std::optional<float> frame,
    ImVec2 origin, ImVec2 offset, float scale) {
    AnimationPlayback playback{ .History = { { sequence, playback::END_OF_TIME } } };
    m_flows.clear();

    const auto draw = [&](const PreviewContext& ctx) {
        AnimationStack anim_stack = { { &m_file, animation.ID } };
        draw_object_chain({ &m_file, &playback }, static_cast<s32>(animation.RootObjectIndex), ctx, anim_stack);
    };

    const float end = measure(draw);
    m_frame = frame.value_or(end);
    playback.History.back().Elapsed = m_frame;

    begin_drawing(draw_list, origin, offset, scale);
    draw({ .World = m_root_transform });
    m_draw_list = nullptr;
}

void GUIPreviewRenderer::draw_window(ImDrawList* draw_list, const PreviewWindowOptions& options, ImVec2 origin, ImVec2 offset, float scale) {
    // ---- which flows
    std::vector<u32> flows = options.Flows;
    if (flows.empty()) {
        if (const auto main = playback::find_main_flow(m_file)) {
            if (const auto intro = playback::find_intro_flow(m_file, *main)) {
                flows.push_back(*intro);
            }

            flows.push_back(*main);
        }
    }

    m_only_instance = options.OnlyInstance;
    m_fix_frames = options.FixFrames;

    const auto evaluate = [&] {
        m_instances = playback::evaluate_instances(m_file, m_flows);

        // A sequence that was asked for starts with the last flow
        for (const auto& [index, sequence] : options.Sequences) {
            if (index < m_instances.size()) {
                const float speed = m_instances[index].Properties.get_float("Speed", 1.0f);
                m_instances[index].Sequences = { { sequence, (m_flows.empty() ? m_frame : m_flows.back().Duration) * speed } };
            }
        }

        // Without flows there is no timeline, everything just started with its own sequence
        if (m_flows.empty()) {
            for (auto& instance : m_instances) {
                if (!instance.Sequences.empty()) {
                    instance.Sequences.back().second = m_frame * instance.Properties.get_float("Speed", 1.0f);
                }
            }
        }
    };

    const auto draw = [&](const PreviewContext& ctx) {
        // Files have a single root instance, or a few next to each other
        const auto start = m_file.get_start_instance_index();
        draw_instance_chain(start < m_file.instances().size() ? static_cast<s32>(start) : 0, ctx, !options.OnlyInstance);
    };

    // Plays the last flow until nothing but loops moves any more
    const auto measure_end = [&] {
        m_frame = playback::END_OF_TIME;
        evaluate();
        return measure(draw);
    };

    // ---- how long. Flows that wait for their animations end with them, those that wait for the game just have to be finished
    m_flows.clear();

    for (const auto flow : flows) {
        const auto* process = playback::get_flow_process(m_file, flow);
        if (!process) {
            continue;
        }

        const auto total = static_cast<float>(process->TotalFrameCount);
        const bool is_last = flow == flows.back();

        m_flows.push_back({ flow, playback::END_OF_TIME });
        float duration = total;

        if (is_last || process->EndCondition != EndConditionType::FLOW_ANIMATION_END) {
            duration = std::max(measure_end(), total);
        }

        if (process->EndCondition == EndConditionType::FRAME_COUNT && !is_last) {
            duration = static_cast<float>(process->EndConditionParam);
        }

        if (is_last && options.Frame) {
            duration = *options.Frame;
        }

        m_flows.back().Duration = duration;
    }

    if (m_flows.empty()) {
        const float end = measure_end();
        m_frame = options.Frame.value_or(end);
    } else {
        m_frame = m_flows.back().Duration;
    }

    evaluate();

    // ---- draw
    begin_drawing(draw_list, origin, offset, scale);
    draw({ .World = m_root_transform });
    m_draw_list = nullptr;
}
