#include "pch.h"
#include "Offscreen.h"

#include <imgui_impl_dx11.h>

#include <algorithm>
#include <fstream>
#include <stdexcept>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include <stb_image_write.h>

namespace cli {

namespace {

constexpr u32 MAX_IMAGE_SIZE = 16384; // limit of feature level 11_0 textures

void throw_if_failed(HRESULT hr, const char* what) {
    if (FAILED(hr)) {
        char text[32];
        std::snprintf(text, sizeof text, "0x%08X", static_cast<unsigned>(hr));
        throw std::runtime_error(std::string(what) + " failed (HRESULT " + text + ")");
    }
}

} // namespace

OffscreenRenderer::OffscreenRenderer(u32 width, u32 height, bool force_software) : m_width(width), m_height(height) {
    if (width == 0 || height == 0 || width > MAX_IMAGE_SIZE || height > MAX_IMAGE_SIZE) {
        throw std::runtime_error("The image size has to be between 1x1 and " + std::to_string(MAX_IMAGE_SIZE) + "x" + std::to_string(MAX_IMAGE_SIZE));
    }

    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL level{};

    HRESULT hr = E_FAIL;
    if (!force_software) {
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
            &m_device, &level, &m_context);
    }

    if (FAILED(hr)) {
        m_software = true;
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
            &m_device, &level, &m_context);
    }

    throw_if_failed(hr, "Creating the D3D11 device");

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; // same as the editor's swap chain
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    throw_if_failed(m_device->CreateTexture2D(&desc, nullptr, &m_target), "Creating the render target");
    throw_if_failed(m_device->CreateRenderTargetView(m_target.Get(), nullptr, &m_target_view), "Creating the render target view");

    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    throw_if_failed(m_device->CreateTexture2D(&desc, nullptr, &m_staging), "Creating the staging texture");

    IMGUI_CHECKVERSION();
    m_imgui = ImGui::CreateContext();

    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.DisplaySize = { static_cast<float>(width), static_cast<float>(height) };
    io.DeltaTime = 1.0f / 60.0f;

    ImGui_ImplDX11_Init(m_device.Get(), m_context.Get());
}

OffscreenRenderer::~OffscreenRenderer() {
    if (m_imgui) {
        ImGui::SetCurrentContext(m_imgui);
        ImGui_ImplDX11_Shutdown();
        ImGui::DestroyContext(m_imgui);
    }
}

Image OffscreenRenderer::render(ImVec4 clear_color, const std::function<void(ImDrawList*)>& draw) {
    ImGui::SetCurrentContext(m_imgui);

    ImGui_ImplDX11_NewFrame();
    ImGui::NewFrame();
    draw(ImGui::GetBackgroundDrawList());
    ImGui::Render();

    // The target is premultiplied while rendering (ImGui blends with alpha, the alpha channel accumulates)
    const float clear[4] = {
        clear_color.x * clear_color.w, clear_color.y * clear_color.w, clear_color.z * clear_color.w, clear_color.w
    };

    ID3D11RenderTargetView* targets[] = { m_target_view.Get() };
    m_context->OMSetRenderTargets(1, targets, nullptr);
    m_context->ClearRenderTargetView(m_target_view.Get(), clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

    m_context->CopyResource(m_staging.Get(), m_target.Get());

    D3D11_MAPPED_SUBRESOURCE mapped{};
    throw_if_failed(m_context->Map(m_staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Reading back the image");

    Image image;
    image.Width = m_width;
    image.Height = m_height;
    image.Rgba.resize(static_cast<size_t>(m_width) * m_height * 4);

    for (u32 y = 0; y < m_height; ++y) {
        const auto* src = static_cast<const u8*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch;
        auto* dst = image.Rgba.data() + static_cast<size_t>(y) * m_width * 4;

        for (u32 x = 0; x < m_width; ++x) {
            const u32 alpha = src[x * 4 + 3];

            if (alpha == 0 || alpha == 255) {
                std::copy_n(src + x * 4, 4, dst + x * 4);
                continue;
            }

            for (int c = 0; c < 3; ++c) { // premultiplied -> straight
                dst[x * 4 + c] = static_cast<u8>(std::min(255u, (src[x * 4 + c] * 255u + alpha / 2) / alpha));
            }

            dst[x * 4 + 3] = static_cast<u8>(alpha);
        }
    }

    m_context->Unmap(m_staging.Get(), 0);
    return image;
}

void write_png(const std::filesystem::path& path, const Image& image) {
    if (const auto parent = path.parent_path(); !parent.empty()) {
        std::filesystem::create_directories(parent);
    }

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        throw std::runtime_error("Could not open " + path.string() + " for writing");
    }

    const auto write = [](void* context, void* data, int size) {
        static_cast<std::ofstream*>(context)->write(static_cast<const char*>(data), size);
    };

    if (!stbi_write_png_to_func(write, &out, static_cast<int>(image.Width), static_cast<int>(image.Height), 4,
        image.Rgba.data(), static_cast<int>(image.Width * 4)) || !out) {
        throw std::runtime_error("Could not write " + path.string());
    }
}

ImVec4 parse_color(const std::string& text) {
    if (text == "transparent") {
        return { 0, 0, 0, 0 };
    }

    std::string hex = text.starts_with('#') ? text.substr(1) : text;
    if ((hex.size() != 6 && hex.size() != 8) || !std::ranges::all_of(hex, [](unsigned char c) { return std::isxdigit(c) != 0; })) {
        throw std::runtime_error("Invalid color '" + text + "', expected #RRGGBB, #RRGGBBAA or transparent");
    }

    const auto byte = [&](size_t i) { return static_cast<float>(std::stoi(hex.substr(i * 2, 2), nullptr, 16)) / 255.0f; };
    return { byte(0), byte(1), byte(2), hex.size() == 8 ? byte(3) : 1.0f };
}

} // namespace cli
