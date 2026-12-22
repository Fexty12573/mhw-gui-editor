#pragma once

#include "GUIPreviewLibrary.h"

#include <imgui.h>

#include <d3d11.h>
#include <wrl.h>

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>


// An outline font of the game. A .gfd file of this kind is a small header in front of an encrypted TTF / OTF font, it is only
// decrypted in memory. The format is the one of https://github.com/Fexty12573/mhw-font.
class PreviewFont {
public:
	// Throws std::runtime_error if the file is something else
	explicit PreviewFont(std::vector<u8> gfd);
	~PreviewFont();

	PreviewFont(const PreviewFont&) = delete;
	PreviewFont& operator=(const PreviewFont&) = delete;

	// 0 = the font doesn't have the character
	[[nodiscard]] int find_glyph(u32 codepoint) const;

	// Horizontal advance, relative to the font size. The game rounds them up to whole pixels of the size in the .gfd file (32).
	[[nodiscard]] float get_advance(int glyph) const;

	struct Bitmap {
		int Width = 0, Height = 0;
		int X = 0, Y = 0; // of the top left corner, relative to the pen position on the baseline (y points down)
		std::vector<u8> Coverage;
	};

	[[nodiscard]] Bitmap rasterize(int glyph, float pixels) const;

private:
	struct Data;
	std::unique_ptr<Data> m_data;
};

// How the letters are drawn: 0 = as they are, otherwise what a font filter draws behind them
struct PreviewTextStyle {
	float Border = 0.0f;	// pixels the letters are grown by
	float Softness = 0.0f;	// pixels the edge fades out over

	auto operator<=>(const PreviewTextStyle&) const = default;
};

// A letter in the atlas. Positions are in pixels, relative to the pen position on the baseline.
struct PreviewGlyph {
	ID3D11ShaderResourceView* Texture = nullptr; // null = nothing to draw (space)
	ImVec2 Min = {}, Max = {};
	ImVec2 UVMin = {}, UVMax = {};
};

// The fonts of the game, found through the slots that the Font param of messages refers to
class PreviewText {
public:
	PreviewText(PreviewLibrary& library, ID3D11Device* device, ID3D11DeviceContext* context);

	struct Letter {
		const PreviewFont* Font = nullptr;
		int Glyph = 0;
		float X = 0.0f; // pen position, relative to the font size
	};

	struct Line {
		std::vector<Letter> Letters;
		float Width = 0.0f; // relative to the font size
	};

	struct Layout {
		std::vector<Line> Lines;
		float Ascent = 1.0f;	// top of a line to its baseline, relative to the font size
		float Descent = 0.25f;	// baseline to the bottom of the line
	};

	// `letter_space` is relative to the font size. Nothing if the font can't be loaded.
	[[nodiscard]] std::optional<Layout> layout(const std::string& utf8, s32 font_slot, float letter_space);

	// Draws the letter into the atlas if it isn't there yet
	[[nodiscard]] const PreviewGlyph& get_glyph(const PreviewFont& font, int glyph, int pixels, const PreviewTextStyle& style);

	// Colour of a FontStyleId (world_font_style.gst), 0 .. 1
	[[nodiscard]] std::optional<ImVec4> find_style_color(u32 id);

	[[nodiscard]] static const char* get_slot_name(s32 font_slot);

private:
	struct Slot {
		std::vector<std::string> Paths; // the outline fonts, tried in this order
		float Ascent = 1.0f, Descent = 0.25f;
	};

	[[nodiscard]] const Slot& get_slot(s32 font_slot);
	[[nodiscard]] PreviewFont* get_font(const std::string& path);

	struct Page {
		Microsoft::WRL::ComPtr<ID3D11Texture2D> Texture;
		Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> View;
		int X = 0, Y = 0, RowHeight = 0;
	};

	PreviewLibrary& m_library;
	ID3D11Device* m_device;
	ID3D11DeviceContext* m_context;

	std::map<s32, Slot> m_slots;
	std::map<std::string, std::unique_ptr<PreviewFont>> m_fonts; // null = couldn't be loaded
	std::map<std::tuple<const PreviewFont*, int, int, PreviewTextStyle>, PreviewGlyph> m_glyphs;
	std::vector<Page> m_pages;
	std::optional<std::map<u32, ImVec4>> m_style_colors;
};
