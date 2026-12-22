#pragma once

#include "GUIFile.h"
#include "GUIPlayback.h"
#include "GUIPreviewLibrary.h"
#include "GUIPreviewText.h"
#include "Sampler.h"

#include <imgui.h>

#include <d3d11.h>
#include <wrl.h>

#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>


// ImGui's ImTextureID is an integer (ImU64) by default, the renderer backend casts it back to the shader resource view
[[nodiscard]] inline ImTextureID to_imgui_texture(const Texture& texture) {
	return reinterpret_cast<ImTextureID>(texture.get_view().Get());
}

// Affine transform in the engine's row-vector convention: p' = p * M.
// X / Y / Z are the images of the local axes (rows 0 to 2 of the engine's 4x4 matrix), T is the translation (row 3).
// 2D files stay in the plane z = 0, there y points down. In 3D files it points up.
struct PreviewTransform {
	vector3 X = { 1, 0, 0 };
	vector3 Y = { 0, 1, 0 };
	vector3 Z = { 0, 0, 1 };
	vector3 T = { 0, 0, 0 };

	[[nodiscard]] vector3 apply(const vector3& p) const {
		return {
			p.x * X.x + p.y * Y.x + p.z * Z.x + T.x,
			p.x * X.y + p.y * Y.y + p.z * Z.y + T.y,
			p.x * X.z + p.y * Y.z + p.z * Z.z + T.z
		};
	}
};

// How a file is looked at
enum class PreviewView {
	Flat,		// 2D file: units are pixels, y points down
	Camera3D,	// 3D file in world units: the camera of the quest counter
	Pixels3D,	// 3D file whose units are pixels (they are placed by other files, with a small scale): straight from the front
};

struct PreviewProjection {
	PreviewView View = PreviewView::Flat;
	ImVec2 Offset = { 0, 0 };	// screen position of the view's top left corner
	float Scale = 1.0f;			// 3D only, the zoom of 2D files is part of the transform of the root
	ImVec2 ViewSize = { 1920, 1080 };

	[[nodiscard]] ImVec2 project(const vector3& p) const;

	// Size of a unit on the screen, without the transform of the object and perspective
	[[nodiscard]] float get_pixels_per_unit() const;
};

// State handed down from an object to its children, and from an instance to its animation and its children
struct PreviewContext {
	PreviewTransform World = {};		// object -> view space
	ImVec4 Tint = { 1, 1, 1, 1 };		// accumulated ColorScale, RGB is for linear colours
	ImVec4 Ambient = { 0, 0, 0, 0 };	// accumulated AmbientColor, added after the tint
	float Saturation = 0.0f;			// -1 .. 1, 0 = unchanged, 1 = grey
	int Depth = 0;						// nesting depth, guards against corrupt (looping) object trees
	int Mask = -1;						// index of the mask it is only visible in, -1 = none
	int MaskCount = 0;					// masks that are in use, the next one must not overwrite them
	float Speed = 1.0f;					// of the instance
	bool HasClip = false;				// everything outside of ClipMin / ClipMax is cut off by a mask
	ImVec2 ClipMin = { 0, 0 };
	ImVec2 ClipMax = { 0, 0 };
};

// What the shader of a cGUIObjMaterial needs besides the main texture, in the order of the shader in GUIPreview.cpp
struct PreviewMaterial {
	std::array<float, 40> Constants = {};
	std::array<ID3D11ShaderResourceView*, 5> Textures = {};

	auto operator<=>(const PreviewMaterial&) const = default;
};

// Pipeline state override for a run of preview draw calls. Instances are owned by the GUIPreviewRenderer and live as
// long as it does, so ImDrawList callbacks can safely point at them. apply() / restore() are executed from ImDrawList callbacks.
struct PreviewRenderState {
	ID3D11DeviceContext* Context = nullptr;
	Microsoft::WRL::ComPtr<ID3D11SamplerState> Sampler;	// override, null = keep current
	Microsoft::WRL::ComPtr<ID3D11BlendState> Blend;		// override, null = keep current
	Microsoft::WRL::ComPtr<ID3D11PixelShader> Shader;	// override, null = keep current. For colour control, masks and materials
	Microsoft::WRL::ComPtr<ID3D11Buffer> Constants;		// of the shader
	const Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>* Mask = nullptr; // the mask only exists once it was drawn
	std::vector<ID3D11ShaderResourceView*> Textures;	// of materials, from slot 2 on

	Microsoft::WRL::ComPtr<ID3D11SamplerState> SavedSampler;
	Microsoft::WRL::ComPtr<ID3D11BlendState> SavedBlend;
	FLOAT SavedBlendFactor[4] = {};
	UINT SavedSampleMask = 0xFFFFFFFF;
	Microsoft::WRL::ComPtr<ID3D11PixelShader> SavedShader;
	Microsoft::WRL::ComPtr<ID3D11Buffer> SavedConstants;

	void apply();
	void restore();
};

// Render target for the shape of a mask object (Mask = ALPHA). Its children are only drawn where it is opaque.
struct PreviewMask {
	ID3D11Device* Device = nullptr;
	ID3D11DeviceContext* Context = nullptr;

	Microsoft::WRL::ComPtr<ID3D11Texture2D> Texture;
	Microsoft::WRL::ComPtr<ID3D11RenderTargetView> Target;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> View;

	Microsoft::WRL::ComPtr<ID3D11RenderTargetView> SavedTarget;
	Microsoft::WRL::ComPtr<ID3D11DepthStencilView> SavedDepth;

	void begin(const PreviewMask* add_to); // starts with a copy of another mask, null = empty
	void end();
};

// What the last draw call did. Lets callers (the CLI) tell what is missing from the picture.
struct PreviewStats {
	struct Bounds {
		bool Valid = false;
		ImVec2 Min = { 0, 0 };
		ImVec2 Max = { 0, 0 };

		void extend(ImVec2 p) {
			Min = Valid ? ImVec2{ std::min(Min.x, p.x), std::min(Min.y, p.y) } : p;
			Max = Valid ? ImVec2{ std::max(Max.x, p.x), std::max(Max.y, p.y) } : p;
			Valid = true;
		}
	};

	// An instance that was drawn, window mode only
	struct Instance {
		u32 Index = 0;
		const GUIFile* File = nullptr;				// of the animation, null if it has none
		const GUIAnimation* Animation = nullptr;
		std::optional<u32> SequenceId;
		float Frame = 0.0f;							// since the sequence started
		u32 Copies = 1;								// > 1 for the buttons of a cGUIInstButtonList
		Bounds Area;								// of its own animation, without child instances
	};

	// A text object (cGUIObjMessage, cGUIObjSizeAdjustMessage, cGUIObjText)
	struct Text {
		const GUIFile* File = nullptr;
		const GUIObject* Object = nullptr;
		std::optional<u32> Instance;	// whose animation it is in, window mode only
		std::string Shown;
		bool IsPlaceholder = true;		// false if set_texts() has the text
		s32 Font = 0;
		ImVec2 FontSize = {};
		ImVec4 Color = {};				// final colour, 0 .. 1
		Bounds Area;					// of the letters
	};

	u32 ObjectsVisited = 0;
	u32 Quads = 0;
	std::map<ObjectType, u32> UnsupportedObjects;	// visible objects of a type the preview doesn't draw (yet)
	std::map<std::string, u32> Approximations;		// things that are drawn, but not exactly like the game does
	std::set<std::pair<const GUIFile*, u32>> MissingTextures; // GUITexture IDs used by drawn objects whose texture isn't loaded
	std::set<std::string> MissingFiles;				// other .gui files that could not be loaded
	std::map<std::string, u32> MissingAnimations;	// references to animations that their file doesn't have
	std::vector<Instance> Instances;
	std::vector<Text> Texts;

	// Bounding box of everything that was drawn, in the coordinates of the draw list (screen space)
	Bounds Area;
};

struct PreviewWindowOptions {
	std::vector<u32> Flows;				// indices of the flows to play one after the other, empty = the main flow with its intro
	std::optional<float> Frame;			// frame of the last flow, nothing = when every animation that ends has ended
	std::map<u32, u32> Sequences;		// instance index -> ID of the sequence to play instead of its own one
	std::map<u32, float> FixFrames;		// instance index -> frame of the objects with FixFrame, instead of the default
	std::optional<u32> OnlyInstance;	// draw nothing but this instance and its children
};

// Draws the MHW preview of an animation or a whole window into an ImDrawList. It is independent of the editor UI, so both the
// editor window and the command line tool use it (the rules are documented in docs/mhw-gui-preview-notes.md).
// MHGU files are not supported.
class GUIPreviewRenderer {
public:
	GUIPreviewRenderer(GUIFile& file, ID3D11Device* device, ID3D11DeviceContext* context);

	// Animations of other files are only drawn with a library. It has to outlive the renderer.
	void set_library(PreviewLibrary* library) { m_library = library; }

	// Texts are only drawn with this, it has to outlive the renderer
	void set_text(PreviewText* text) { m_text = text; }

	// The game sets all texts at run time, the files don't have any. Text objects show what is in here for their name, or their name.
	void set_texts(std::map<std::string, std::string> texts) { m_texts = std::move(texts); }

	// The animation an instance plays (ResourceId == -1 and AnimationId set), null if it points somewhere else
	[[nodiscard]] static const GUIAnimation* find_instance_animation(GUIFile& file, const GUIInstance& instance);

	// `origin` is the screen position of the view origin, `offset` moves the animation inside the view (in view pixels,
	// i.e. after `scale`), `scale` zooms the whole animation around the view origin.
	// Draws the rest state (only the init params) of the animation
	void draw_animation(ImDrawList* draw_list, const GUIAnimation& animation, ImVec2 origin, ImVec2 offset = { 0, 0 }, float scale = 1.0f);

	// The same while the animation plays a sequence (position in the animation), nothing for `frame` = when it has ended
	void draw_animation(ImDrawList* draw_list, const GUIAnimation& animation, u32 sequence, std::optional<float> frame,
		ImVec2 origin, ImVec2 offset = { 0, 0 }, float scale = 1.0f);

	// Draws all instances where the window has them, in the state the flows leave them in
	void draw_window(ImDrawList* draw_list, const PreviewWindowOptions& options, ImVec2 origin, ImVec2 offset = { 0, 0 }, float scale = 1.0f);

	[[nodiscard]] const PreviewStats& get_stats() const { return m_stats; }

	// The flows / the frame that the last call has drawn
	[[nodiscard]] const std::vector<FlowPhase>& get_flows() const { return m_flows; }
	[[nodiscard]] float get_frame() const { return m_frame; }
	[[nodiscard]] PreviewView get_view() const { return m_projection.View; }

private:
	// The animation an object belongs to
	struct Scope {
		GUIFile* File;
		const AnimationPlayback* Playback;
	};

	using AnimationStack = std::vector<std::pair<const GUIFile*, u32>>;

	struct AnimationRef {
		GUIFile* File = nullptr;
		const GUIAnimation* Animation = nullptr;
	};

	void draw_object_chain(const Scope& scope, s32 first_object_index, const PreviewContext& parent_ctx, AnimationStack& anim_stack);
	void draw_object(const Scope& scope, const GUIObject& obj, const PropertyList& props, const PreviewContext& parent_ctx, AnimationStack& anim_stack);

	void draw_text(const GUIFile& file, const GUIObject& obj, const PropertyList& props, const PreviewContext& ctx);
	[[nodiscard]] const GUIFontFilter* find_font_filter(const GUIFile& file, u32 id);

	void draw_instance_chain(s32 first_instance_index, const PreviewContext& parent_ctx, bool visible);
	void draw_instance(u32 index, const PropertyList& props, const PreviewContext& parent_ctx, bool visible, bool copy);
	void draw_button_list(u32 index, const PropertyList& props, const PreviewContext& ctx, bool visible);

	// Resolves ResourceId + AnimationId. The file is null if it isn't available without a library, the animation is null if there is
	// no such animation or its file couldn't be loaded.
	[[nodiscard]] AnimationRef find_animation(GUIFile& file, u32 resource_id, u32 animation_id);

	void begin_drawing(ImDrawList* draw_list, ImVec2 origin, ImVec2 offset, float scale);

	// Runs `draw` without drawing anything, to find the frame where everything that ends has ended. Chooses the view of 3D files as well.
	template<class F> [[nodiscard]] float measure(F&& draw);
	void measure_sequence(const GUIFile& file, const GUIObject& obj, const PropertyList& props, const AnimationPlayback& playback, float speed);

	[[nodiscard]] PreviewRenderState* get_render_state(SamplerMode sampler, BlendState blend, const PreviewContext& ctx, const PreviewMaterial* material);
	[[nodiscard]] ID3D11ShaderResourceView* get_color_texture(u32 color);
	[[nodiscard]] PreviewMask& get_mask(int index);
	void begin_mask(const PreviewContext& ctx, bool add);
	void end_mask(const PreviewContext& ctx);
	static void enter_mask(PreviewContext& ctx, const PreviewStats::Bounds& bounds, bool add);
	void extend_bounds(const PreviewContext& ctx, ImVec2 p);

private:
	struct RenderStateKey {
		SamplerMode Sampler;
		u32 Blend; // 0 = ImGui's default
		std::array<float, 8> Color; // the first constants of the shader
		PreviewMaterial Material;
		int Mask;

		auto operator<=>(const RenderStateKey&) const = default;
	};

	GUIFile& m_file;
	ID3D11Device* m_device;
	ID3D11DeviceContext* m_context;
	PreviewLibrary* m_library = nullptr;
	PreviewText* m_text = nullptr;
	std::map<std::string, std::string> m_texts;

	ImDrawList* m_draw_list = nullptr;
	PreviewStats m_stats;
	PreviewStats::Bounds* m_instance_bounds = nullptr; // of the instance that is drawn right now
	std::optional<u32> m_current_instance;
	PreviewProjection m_projection;
	PreviewTransform m_root_transform; // offset and zoom of 2D files

	std::vector<InstancePlayback> m_instances; // parallel to the instances of the file
	std::vector<FlowPhase> m_flows;
	std::optional<u32> m_only_instance;
	std::map<u32, float> m_fix_frames;
	float m_frame = 0.0f;

	bool m_measuring = false;
	float m_measured_end = 0.0f;	// last frame where something that ends still moves
	float m_measured_size = 0.0f;	// largest distance from the origin, for 3D files

	Microsoft::WRL::ComPtr<ID3D11PixelShader> m_shader;
	std::map<u32, Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>> m_color_textures;
	std::map<SamplerMode, std::unique_ptr<Sampler>> m_samplers;
	std::map<RenderStateKey, std::unique_ptr<PreviewRenderState>> m_render_states;
	std::vector<std::unique_ptr<PreviewMask>> m_masks; // by nesting level
};
