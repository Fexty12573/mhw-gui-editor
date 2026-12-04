#pragma once

#include "GUIFile.h"
#include "Sampler.h"

#include <imgui.h>

#include <d3d11.h>
#include <wrl.h>

#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <vector>


// ImGui's ImTextureID is an integer (ImU64) by default, the renderer backend casts it back to the shader resource view
[[nodiscard]] inline ImTextureID to_imgui_texture(const Texture& texture) {
	return reinterpret_cast<ImTextureID>(texture.get_view().Get());
}

// 2D affine transform in the engine's row-vector convention: p' = p * M.
// X / Y are the images of the local X / Y axes (rows 0 and 1 of the engine's 4x4 matrix), T is the translation (row 3).
struct PreviewTransform {
	ImVec2 X = { 1, 0 };
	ImVec2 Y = { 0, 1 };
	ImVec2 T = { 0, 0 };

	[[nodiscard]] ImVec2 apply(ImVec2 p) const {
		return { p.x * X.x + p.y * Y.x + T.x, p.x * X.y + p.y * Y.y + T.y };
	}
};

// State handed down from an object to its children
struct PreviewContext {
	PreviewTransform World = {};	// object -> view space (view origin = top left of the preview)
	ImVec2 Origin = { 0, 0 };		// screen position of the view origin
	ImVec4 Tint = { 1, 1, 1, 1 };	// accumulated ColorAdjust::ColorScale
	int Depth = 0;					// nesting depth, guards against corrupt (looping) object trees
};

// Sampler / blend state override for a run of preview draw calls. Instances are owned by the GUIPreviewRenderer and live as
// long as it does, so ImDrawList callbacks can safely point at them. apply() / restore() are executed from ImDrawList callbacks.
struct PreviewRenderState {
	ID3D11DeviceContext* Context = nullptr;
	Microsoft::WRL::ComPtr<ID3D11SamplerState> Sampler;	// override, null = keep current
	Microsoft::WRL::ComPtr<ID3D11BlendState> Blend;		// override, null = keep current

	Microsoft::WRL::ComPtr<ID3D11SamplerState> SavedSampler;
	Microsoft::WRL::ComPtr<ID3D11BlendState> SavedBlend;
	FLOAT SavedBlendFactor[4] = {};
	UINT SavedSampleMask = 0xFFFFFFFF;

	void apply() {
		if (Sampler) {
			Context->PSGetSamplers(0, 1, SavedSampler.ReleaseAndGetAddressOf());
			Context->PSSetSamplers(0, 1, Sampler.GetAddressOf());
		}

		if (Blend) {
			const FLOAT factor[4] = { 1, 1, 1, 1 };
			Context->OMGetBlendState(SavedBlend.ReleaseAndGetAddressOf(), SavedBlendFactor, &SavedSampleMask);
			Context->OMSetBlendState(Blend.Get(), factor, 0xFFFFFFFF);
		}
	}

	void restore() {
		if (Sampler) {
			Context->PSSetSamplers(0, 1, SavedSampler.GetAddressOf());
			SavedSampler.Reset();
		}

		if (Blend) {
			Context->OMSetBlendState(SavedBlend.Get(), SavedBlendFactor, SavedSampleMask);
			SavedBlend.Reset();
		}
	}
};

// What the last draw_animation() call did. Lets callers (the CLI) tell what is missing from the picture.
struct PreviewStats {
	u32 ObjectsVisited = 0;
	u32 Quads = 0;
	std::map<ObjectType, u32> UnsupportedObjects;	// visible objects of a type the preview doesn't draw (yet), e.g. text
	std::set<u32> MissingTextureIds;				// GUITexture IDs used by drawn objects whose texture isn't loaded

	// Bounding box of everything that was drawn, in the coordinates of the draw list (screen space)
	bool HasBounds = false;
	ImVec2 BoundsMin = { 0, 0 };
	ImVec2 BoundsMax = { 0, 0 };

	void extend_bounds(ImVec2 p) {
		BoundsMin = HasBounds ? ImVec2{ std::min(BoundsMin.x, p.x), std::min(BoundsMin.y, p.y) } : p;
		BoundsMax = HasBounds ? ImVec2{ std::max(BoundsMax.x, p.x), std::max(BoundsMax.y, p.y) } : p;
		HasBounds = true;
	}
};

// Draws the MHW preview of an animation into an ImDrawList. It is independent of the editor UI, so both the editor window
// and the command line tool use it (the rules are documented in docs/mhw-gui-preview-notes.md). MHGU files are not supported.
class GUIPreviewRenderer {
public:
	GUIPreviewRenderer(GUIFile& file, ID3D11Device* device, ID3D11DeviceContext* context);

	// The animation an instance plays (ResourceId == -1 and AnimationId set), null if it points somewhere else
	[[nodiscard]] static const GUIAnimation* find_instance_animation(GUIFile& file, const GUIInstance& instance);

	// `origin` is the screen position of the view origin, `offset` moves the animation inside the view (in view pixels,
	// i.e. after `scale`), `scale` zooms the whole animation around the view origin
	void draw_animation(ImDrawList* draw_list, const GUIAnimation& animation, ImVec2 origin, ImVec2 offset = { 0, 0 }, float scale = 1.0f);

	[[nodiscard]] const PreviewStats& get_stats() const { return m_stats; }

private:
	void draw_object_chain(s32 first_object_index, const PreviewContext& parent_ctx, std::vector<u32>& anim_stack);
	void draw_object(const GUIObject& obj, const PreviewContext& parent_ctx, std::vector<u32>& anim_stack);

	[[nodiscard]] PreviewRenderState* get_render_state(SamplerMode sampler, BlendState blend);

private:
	GUIFile& m_file;
	ID3D11Device* m_device;
	ID3D11DeviceContext* m_context;

	ImDrawList* m_draw_list = nullptr;
	PreviewStats m_stats;

	std::map<SamplerMode, std::unique_ptr<Sampler>> m_samplers;
	std::map<u32, std::unique_ptr<PreviewRenderState>> m_render_states;
};
