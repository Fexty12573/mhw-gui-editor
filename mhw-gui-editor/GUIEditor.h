#pragma once

#include "Editor.h"
#include "GUIFile.h"
#include "Settings.h"

#include "imgui-notify/imgui_notify.h"

#include <any>
#include <filesystem>
#include <functional>
#include <map>
#include <queue>
#include <vector>

#include <ShObjIdl.h>


struct GenericPopup {
    std::string Title;
    std::function<bool(std::any&)> DrawCallback; // return true if the popup should close
    std::any UserData;
};

struct ParamValidationResult {
	bool InvalidName = false;
    bool InvalidType = false;
    ParamType CorrectType = ParamType::UNKNOWN;

    operator bool() const {
        return !(InvalidName || InvalidType);
    }
};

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

struct AnimationPreviewContext {
	// MHGU preview only (accumulated position / scale)
	ImVec2 Offset;
	ImVec2 Scale;
	ImVec4 Tint;

	// MHW preview only
	PreviewTransform World = {};	// object -> view space (view origin = top left of the preview)
	ImVec2 Origin = { 0, 0 };		// screen position of the view origin
	int Depth = 0;					// nesting depth, guards against corrupt (looping) object trees
};

// Sampler / blend state override for a run of preview draw calls. Instances are owned by the GUIEditor and live as long as
// it does, so ImDrawList callbacks can safely point at them. apply() / restore() are executed from ImDrawList callbacks.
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

inline bool operator&(PopupType a, PopupType b) {
    return static_cast<int>(a) & static_cast<int>(b);
}

class GUIEditor {
public:
    GUIEditor(Editor* owner, const std::filesystem::path& file);

	void render(u32 dockspace_id = 0);
	void save_file();
	void save_file_as(const std::filesystem::path& path);

	[[nodiscard]] GUIFile& get_file() { return m_file; }

	[[nodiscard]] std::string get_name() const {
		return m_file_path.filename().string();
	}
    [[nodiscard]] const std::filesystem::path& get_path() const {
        return m_file_path;
    }

	void render_tree_viewer();
	void render_overview() const;
	void render_resource_manager();
	void render_texture_viewer() const;
	void render_object_editor();
	void render_preview();

private:
	void render_animation(GUIAnimation& anim);
    void render_texture_preview(const GUIInitParam* texture, const GUIInitParam* rect, const GUIInitParam* size,
	    const GUIInitParam* sampler, const GUIInitParam* vertexColor);
    void render_texture_preview(const GUIObject& obj);
	void render_object(GUIObject& obj, u32 seq_count = 0, GUIAnimation* parent_anim = nullptr);
    void render_texture_set_preview(const GUIObject& obj, const GUIInitParam* texture, const GUIInitParam* size,
		const GUIInitParam* sampler, const GUIInitParam* vertexColor);
    void render_sequence(GUISequence& seq) const;
	void render_obj_sequence(GUIObjectSequence& objseq, ObjectType source_object = ObjectType::None, u32 object_id = -1, const GUISequence* seq = nullptr);
	void render_init_param(GUIInitParam& param, ObjectType source_object = ObjectType::None) const;
	void render_param(GUIParam& param, ObjectType source_object = ObjectType::None);
	void render_instance(GUIInstance& inst);
	void render_key(GUIKey& key, ParamType type = ParamType::UNKNOWN) const;
    void render_font_filter(const std::shared_ptr<GUIFontFilter>& filter) const;
    void render_font_filter_shadow(const std::shared_ptr<GUIFontFilterShadow>& filter) const;
    void render_font_filter_border(const std::shared_ptr<GUIFontFilterBorder>& filter) const;
    void render_font_filter_gradation_overlay(const std::shared_ptr<GUIFontFilterGradationOverlay>& filter) const;
    void render_font_filter_distance_field(const std::shared_ptr<GUIFontFilterDistanceField>& filter) const;

	// MHGU preview (accumulates position / scale). Draws `obj` and, recursively, its siblings and children.
	void render_object_preview(const GUIObject& obj, AnimationPreviewContext ctx);

	// MHW preview (full 2D transform stack, see docs/mhw-gui-preview-notes.md). Draws the object chain starting at
	// `first_object_index` (that object, then its siblings), recursing into children and same-file child animations.
	// `anim_stack` holds the IDs of the animations currently being drawn and prevents ChildAnimationRoot cycles.
	void render_object_chain_preview_mhw(s32 first_object_index, const AnimationPreviewContext& parent_ctx, std::vector<u32>& anim_stack);
	void render_object_preview_mhw(const GUIObject& obj, const AnimationPreviewContext& parent_ctx, std::vector<u32>& anim_stack);

	[[nodiscard]] PreviewRenderState* get_preview_render_state(SamplerMode sampler, BlendState blend);

    [[nodiscard]] ParamValidationResult is_valid_param(ParamType type, const std::string& name, ObjectType source_object) const;
	void update_indices();

	void open_animation_editor();

	struct DrawCallbackData {
		ID3D11DeviceContext* Context;
		Sampler* Sampler = nullptr;
		ID3D11SamplerState* OriginalState;
	};

private:
    Editor* m_owner;
    App* m_app;

	GUIFile m_file;
    std::filesystem::path m_file_path;

    std::vector<std::unique_ptr<DrawCallbackData>> m_draw_callback_data;
    std::map<u32, std::unique_ptr<PreviewRenderState>> m_preview_render_states;

	bool m_first_render = true;
	bool m_animation_editor_first = true;
	bool m_animation_editor_visible = false;
	bool m_object_editor_visible = false;

    // Generic popup
    std::queue<GenericPopup> m_generic_popup_queue;

	int m_selected_object = -1;
    int m_selected_texture = -1;
	int m_preview_instance = -1;

    ImVec2 m_preview_offset = { 0, 0 };
};

///	TODO: Add an 'About' window and a 'Help' window
///		- About: Show version, credits, etc.
///		- Help: Show hotkeys, object info, etc.
/// DONE: Add a way to add new params to an objsequence
///	TODO: Add a way to add all missing InitParams to an object
///	TODO: Add a way to display GUIResources and GeneralResources
///	TODO: Add a flow editor (Low priority)
///
