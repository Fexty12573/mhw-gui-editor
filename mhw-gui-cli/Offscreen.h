#pragma once

#include "Common.h"

#include <imgui.h>

#include <d3d11.h>
#include <wrl.h>

#include <functional>
#include <vector>

namespace cli {

struct Image {
    u32 Width = 0;
    u32 Height = 0;
    std::vector<u8> Rgba; // straight (not premultiplied) alpha, Width * Height * 4 bytes
};

// A D3D11 device without a window plus a headless ImGui context, so the editor's ImDrawList based rendering code can
// draw into an image. The textures of a GUIFile have to be loaded with this device (get_device()).
class OffscreenRenderer {
public:
    // Uses the GPU unless force_software is set or no GPU is available (then the WARP software rasterizer)
    OffscreenRenderer(u32 width, u32 height, bool force_software);
    ~OffscreenRenderer();

    OffscreenRenderer(const OffscreenRenderer&) = delete;
    OffscreenRenderer& operator=(const OffscreenRenderer&) = delete;

    [[nodiscard]] ID3D11Device* get_device() const { return m_device.Get(); }
    [[nodiscard]] ID3D11DeviceContext* get_context() const { return m_context.Get(); }
    [[nodiscard]] bool is_software() const { return m_software; }

    // Runs `draw` inside a new ImGui frame, it gets the background draw list (pixel coordinates, origin top left).
    // `clear_color` is straight RGBA, alpha 0 gives a transparent image.
    [[nodiscard]] Image render(ImVec4 clear_color, const std::function<void(ImDrawList*)>& draw);

private:
    Microsoft::WRL::ComPtr<ID3D11Device> m_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_context;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_target;
    Microsoft::WRL::ComPtr<ID3D11RenderTargetView> m_target_view;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_staging;

    ImGuiContext* m_imgui = nullptr;
    u32 m_width;
    u32 m_height;
    bool m_software = false;
};

void write_png(const std::filesystem::path& path, const Image& image);

// "#RRGGBB", "#RRGGBBAA" (the # is optional) or "transparent". Throws std::runtime_error on anything else.
[[nodiscard]] ImVec4 parse_color(const std::string& text);

} // namespace cli
