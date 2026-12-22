#include "pch.h"
#include "GUIPreviewText.h"

#include <spdlog/spdlog.h>

// ImGui has its own copy of stb_truetype, but doesn't export it
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include <stb_truetype.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>

namespace {

constexpr int ATLAS_SIZE = 2048;
constexpr int MAX_GLYPH_PIXELS = 400;
constexpr int BORDER_OVERSAMPLING = 3;

enum class FontFileType : u32 {
    Textured = 0,
    ImageBased = 1,
    MergeTexture = 2,
    Outlined = 3,
    Merge = 4, // a list of other fonts
};

// Slots of sMhGUI (+0x58) in the running game with English text, 0x1422ab540 looks them up
constexpr std::array FONT_SLOTS = {
    "ui\\font\\other\\font_world_TsukugoD",
    "ui\\font\\fontset_world_other_sub",
    "ui\\font\\other\\font_world_TsukugoB",
    "ui\\font\\other\\font_world_TsukuminD",
    "ui\\font\\fontset_world_other",
    "ui\\font\\fontset_world_other_title",
};

std::vector<u8> read_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return { std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
}

class ByteReader {
public:
    explicit ByteReader(std::span<const u8> data, size_t position = 0) : m_data(data), m_position(position) {}

    template<class T>
    T read() {
        T value;
        std::memcpy(&value, take(sizeof(T)).data(), sizeof(T));
        return value;
    }

    std::span<const u8> take(size_t size) {
        if (size > m_data.size() || m_position > m_data.size() - size) {
            throw std::runtime_error("The font file ends too early");
        }

        m_position += size;
        return m_data.subspan(m_position - size, size);
    }

private:
    std::span<const u8> m_data;
    size_t m_position;
};

struct FontHeader {
    char Magic[4];
    u32 Version;
    u32 Attr;
    u32 Suffix;
    FontFileType Type;
    u32 Size; // pixels per em the metrics below are for, 32 in all fonts
    u32 TextureCount;
    u32 CharCount;
    u32 Unknown0;
    u32 DescentCount;
    float Unknown1;
    float Ascent; // lines are Ascent + Descent high, for merged fonts the header of the list counts
    float Descent;
};

static_assert(sizeof(FontHeader) == 0x34);

FontHeader read_font_header(ByteReader& reader) {
    const auto header = reader.read<FontHeader>();
    if (std::memcmp(header.Magic, "GFD", 4) != 0) {
        throw std::runtime_error("Not a GFD file");
    }

    return header;
}

// The key depends on the size of the font, it repeats after 8 bytes
void decrypt_font(std::span<u8> data) {
    constexpr u64 SEED = 0xae6e39b58a355f45;
    const u32 shift = data.size() & 0x3F;
    const u64 mask = (u64{ 2 } << shift) - 1; // shift + 1 bits
    const u64 key = shift == 0 ? SEED : (SEED & mask) << (64 - shift) | SEED >> shift;

    for (size_t i = 0; i < data.size(); ++i) {
        data[i] ^= static_cast<u8>(key >> (i % 8 * 8));
    }
}

// Fonts of a merged font (type 4): strings with their length in front
std::vector<std::string> read_merged_fonts(std::span<const u8> file) {
    ByteReader reader(file);
    (void)read_font_header(reader);
    (void)reader.read<u32>();

    std::vector<std::string> paths;
    try {
        while (true) {
            (void)reader.take(1);
            const auto length = reader.read<u32>();
            if (length == 0 || length > 260) {
                break;
            }

            const auto text = reader.take(length);
            paths.emplace_back(text.begin(), text.end());
        }
    } catch (const std::runtime_error&) {
        // the end of the list
    }

    return paths;
}

std::vector<u32> decode_utf8(const std::string& text) {
    std::vector<u32> result;
    for (size_t i = 0; i < text.size();) {
        const auto lead = static_cast<u8>(text[i++]);
        int more = lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : lead >= 0xC0 ? 1 : 0;
        u32 codepoint = more == 3 ? lead & 0x07 : more == 2 ? lead & 0x0F : more == 1 ? lead & 0x1F : lead;

        for (; more > 0 && i < text.size(); --more) {
            codepoint = codepoint << 6 | (static_cast<u8>(text[i++]) & 0x3F);
        }

        result.push_back(codepoint);
    }

    return result;
}

// Squared distance to the closest zero for one row / column (Felzenszwalb & Huttenlocher)
void transform_distances(std::vector<float>& f, std::vector<float>& result, std::vector<int>& v, std::vector<float>& z, int n) {
    int k = 0;
    v[0] = 0;
    z[0] = -std::numeric_limits<float>::infinity();
    z[1] = std::numeric_limits<float>::infinity();

    const auto intersect = [&](int q, int p) {
        return (f[q] + static_cast<float>(q * q) - f[p] - static_cast<float>(p * p)) / static_cast<float>(2 * q - 2 * p);
    };

    for (int q = 1; q < n; ++q) {
        float s = intersect(q, v[k]);
        while (k > 0 && s <= z[k]) {
            s = intersect(q, v[--k]);
        }

        v[++k] = q;
        z[k] = s;
        z[k + 1] = std::numeric_limits<float>::infinity();
    }

    k = 0;
    for (int q = 0; q < n; ++q) {
        while (z[k + 1] < static_cast<float>(q)) {
            ++k;
        }

        const auto distance = static_cast<float>(q - v[k]);
        result[q] = distance * distance + f[v[k]];
    }
}

// The letter grown by style.Border pixels. `source` is BORDER_OVERSAMPLING times as large as the result.
PreviewFont::Bitmap grow(const PreviewFont::Bitmap& source, const PreviewTextStyle& style) {
    constexpr int S = BORDER_OVERSAMPLING;
    const int padding = static_cast<int>(std::ceil(style.Border + style.Softness)) + 1;
    const auto floor_div = [](int a, int b) { return a >= 0 ? a / b : -((b - 1 - a) / b); };

    PreviewFont::Bitmap result;
    result.X = floor_div(source.X, S) - padding;
    result.Y = floor_div(source.Y, S) - padding;
    result.Width = floor_div(source.X + source.Width + S - 1, S) + padding - result.X;
    result.Height = floor_div(source.Y + source.Height + S - 1, S) + padding - result.Y;
    result.Coverage.resize(static_cast<size_t>(result.Width) * result.Height);

    const int w = result.Width * S, h = result.Height * S;
    std::vector<float> distances(static_cast<size_t>(w) * h, 1e12f);

    for (int y = 0; y < source.Height; ++y) {
        for (int x = 0; x < source.Width; ++x) {
            if (source.Coverage[static_cast<size_t>(y) * source.Width + x] >= 128) {
                distances[static_cast<size_t>(y + source.Y - result.Y * S) * w + (x + source.X - result.X * S)] = 0.0f;
            }
        }
    }

    const int longest = std::max(w, h);
    std::vector<float> line(longest), transformed(longest), z(longest + 1);
    std::vector<int> v(longest);

    for (int x = 0; x < w; ++x) {
        for (int y = 0; y < h; ++y) line[y] = distances[static_cast<size_t>(y) * w + x];
        transform_distances(line, transformed, v, z, h);
        for (int y = 0; y < h; ++y) distances[static_cast<size_t>(y) * w + x] = transformed[y];
    }

    for (int y = 0; y < h; ++y) {
        std::copy_n(distances.begin() + static_cast<ptrdiff_t>(y) * w, w, line.begin());
        transform_distances(line, transformed, v, z, w);
        std::copy_n(transformed.begin(), w, distances.begin() + static_cast<ptrdiff_t>(y) * w);
    }

    const float fade = std::max(style.Softness, 1.0f / S);
    for (int y = 0; y < result.Height; ++y) {
        for (int x = 0; x < result.Width; ++x) {
            float sum = 0.0f;
            for (int sy = 0; sy < S; ++sy) {
                for (int sx = 0; sx < S; ++sx) {
                    const float distance = std::sqrt(distances[static_cast<size_t>(y * S + sy) * w + (x * S + sx)]) / S;
                    sum += std::clamp((style.Border - distance) / fade + 0.5f, 0.0f, 1.0f);
                }
            }

            result.Coverage[static_cast<size_t>(y) * result.Width + x] = static_cast<u8>(std::lround(sum / (S * S) * 255.0f));
        }
    }

    return result;
}

} // namespace

struct PreviewFont::Data {
    std::vector<u8> File;
    stbtt_fontinfo Info{};
    float Scale = 0.0f; // font units -> 1
    float Size = 32.0f;
};

PreviewFont::PreviewFont(std::vector<u8> gfd) : m_data(std::make_unique<Data>()) {
    ByteReader reader(gfd);
    const auto header = read_font_header(reader);

    if (header.Type != FontFileType::Outlined) {
        throw std::runtime_error("Not an outline font");
    }

    (void)reader.take(header.DescentCount * sizeof(float));

    if (header.TextureCount != 0) {
        throw std::runtime_error("The font has textures");
    }

    (void)reader.take(static_cast<size_t>(reader.read<u32>()) + 1); // path of the textures
    (void)reader.take((static_cast<size_t>(header.CharCount) + header.Unknown0) * 0x14);
    (void)reader.read<u32>();
    (void)reader.read<u32>();

    const auto font = reader.take(reader.read<u32>());
    m_data->File.assign(font.begin(), font.end());
    decrypt_font(m_data->File);

    const int offset = stbtt_GetFontOffsetForIndex(m_data->File.data(), 0);
    if (offset < 0 || !stbtt_InitFont(&m_data->Info, m_data->File.data(), offset)) {
        throw std::runtime_error("The font inside of the file can't be read");
    }

    m_data->Size = header.Size != 0 ? static_cast<float>(header.Size) : 32.0f;
    m_data->Scale = stbtt_ScaleForMappingEmToPixels(&m_data->Info, 1.0f);
}

PreviewFont::~PreviewFont() = default;

int PreviewFont::find_glyph(u32 codepoint) const {
    return stbtt_FindGlyphIndex(&m_data->Info, static_cast<int>(codepoint));
}

float PreviewFont::get_advance(int glyph) const {
    int advance = 0, bearing = 0;
    stbtt_GetGlyphHMetrics(&m_data->Info, glyph, &advance, &bearing);
    return std::ceil(static_cast<float>(advance) * m_data->Scale * m_data->Size - 0.001f) / m_data->Size;
}

PreviewFont::Bitmap PreviewFont::rasterize(int glyph, float pixels) const {
    Bitmap result;
    const float scale = m_data->Scale * pixels;
    auto* const bitmap = stbtt_GetGlyphBitmap(&m_data->Info, scale, scale, glyph, &result.Width, &result.Height, &result.X, &result.Y);

    if (bitmap) {
        result.Coverage.assign(bitmap, bitmap + static_cast<size_t>(result.Width) * result.Height);
        stbtt_FreeBitmap(bitmap, nullptr);
    } else {
        result.Width = result.Height = 0;
    }

    return result;
}

PreviewText::PreviewText(PreviewLibrary& library, ID3D11Device* device, ID3D11DeviceContext* context)
    : m_library(library), m_device(device), m_context(context) {
}

const char* PreviewText::get_slot_name(s32 font_slot) {
    // -1 (no font) is only used by a few objects, they get the default one
    return FONT_SLOTS[font_slot >= 0 && static_cast<size_t>(font_slot) < FONT_SLOTS.size() ? font_slot : 0];
}

const PreviewText::Slot& PreviewText::get_slot(s32 font_slot) {
    if (const auto it = m_slots.find(font_slot); it != m_slots.end()) {
        return it->second;
    }

    auto& slot = m_slots[font_slot];
    const std::string path = get_slot_name(font_slot);
    const auto full_path = m_library.find_file(path + ".gfd");

    if (full_path.empty()) {
        spdlog::error("Could not find font: {}", path);
        return slot;
    }

    try {
        const auto file = read_file(full_path);
        ByteReader reader(file);
        const auto header = read_font_header(reader);
        slot.Paths = header.Type == FontFileType::Merge ? read_merged_fonts(file) : std::vector{ path };

        if (header.Size != 0 && header.Ascent > 0.0f && header.Descent >= 0.0f) {
            slot.Ascent = header.Ascent / static_cast<float>(header.Size);
            slot.Descent = header.Descent / static_cast<float>(header.Size);
        }
    } catch (const std::exception& e) {
        spdlog::error("Could not load font {}: {}", path, e.what());
    }

    return slot;
}

PreviewFont* PreviewText::get_font(const std::string& path) {
    if (const auto it = m_fonts.find(path); it != m_fonts.end()) {
        return it->second.get();
    }

    auto& font = m_fonts[path];
    try {
        const auto full_path = m_library.find_file(path + ".gfd");
        if (full_path.empty()) {
            throw std::runtime_error("there is no such file");
        }

        font = std::make_unique<PreviewFont>(read_file(full_path));
    } catch (const std::exception& e) {
        spdlog::error("Could not load font {}: {}", path, e.what());
    }

    return font.get();
}

std::optional<PreviewText::Layout> PreviewText::layout(const std::string& utf8, s32 font_slot, float letter_space) {
    const auto& slot = get_slot(font_slot);
    Layout result{ .Lines = std::vector<Line>(1), .Ascent = slot.Ascent, .Descent = slot.Descent };
    auto& lines = result.Lines;
    bool found_font = false;

    for (const auto codepoint : decode_utf8(utf8)) {
        if (codepoint == '\n') {
            lines.emplace_back();
            continue;
        }

        Letter letter;
        for (const auto& path : slot.Paths) {
            const auto font = get_font(path);
            if (!font) {
                continue;
            }

            found_font = true;
            if (const int glyph = font->find_glyph(codepoint); glyph != 0 || !letter.Font) {
                letter.Font = font;
                letter.Glyph = glyph;

                if (glyph != 0) {
                    break; // later fonts only fill the gaps
                }
            }
        }

        if (!letter.Font) {
            continue;
        }

        auto& line = lines.back();
        letter.X = line.Width;
        line.Width += letter.Font->get_advance(letter.Glyph) + letter_space;
        line.Letters.push_back(letter);
    }

    if (!found_font && !utf8.empty()) {
        return std::nullopt;
    }

    return result;
}

const PreviewGlyph& PreviewText::get_glyph(const PreviewFont& font, int glyph, int pixels, const PreviewTextStyle& style) {
    pixels = std::clamp(pixels, 1, MAX_GLYPH_PIXELS);

    const auto [it, is_new] = m_glyphs.try_emplace({ &font, glyph, pixels, style });
    auto& result = it->second;
    if (!is_new) {
        return result;
    }

    const bool grows = style.Border > 0.0f || style.Softness > 0.0f;
    auto bitmap = font.rasterize(glyph, static_cast<float>(pixels * (grows ? BORDER_OVERSAMPLING : 1)));
    if (bitmap.Width == 0 || bitmap.Height == 0) {
        return result;
    }

    if (grows) {
        bitmap = grow(bitmap, style);
    }

    // Letters are put next to each other in rows, with a transparent pixel around them
    const int width = bitmap.Width + 2, height = bitmap.Height + 2;
    if (width > ATLAS_SIZE || height > ATLAS_SIZE) {
        return result;
    }

    if (!m_pages.empty() && m_pages.back().X + width > ATLAS_SIZE) {
        m_pages.back().Y += m_pages.back().RowHeight;
        m_pages.back().X = m_pages.back().RowHeight = 0;
    }

    if (m_pages.empty() || m_pages.back().Y + height > ATLAS_SIZE) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = desc.Height = ATLAS_SIZE;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        Page page;
        if (FAILED(m_device->CreateTexture2D(&desc, nullptr, &page.Texture))
            || FAILED(m_device->CreateShaderResourceView(page.Texture.Get(), nullptr, &page.View))) {
            throw std::runtime_error("Could not create the texture for the letters");
        }

        m_pages.push_back(std::move(page));
    }

    auto& page = m_pages.back();
    std::vector<u32> pixels_rgba(static_cast<size_t>(width) * height, 0x00FFFFFF);
    for (int y = 0; y < bitmap.Height; ++y) {
        for (int x = 0; x < bitmap.Width; ++x) {
            pixels_rgba[static_cast<size_t>(y + 1) * width + x + 1] |= static_cast<u32>(bitmap.Coverage[static_cast<size_t>(y) * bitmap.Width + x]) << 24;
        }
    }

    const D3D11_BOX box = {
        static_cast<UINT>(page.X), static_cast<UINT>(page.Y), 0,
        static_cast<UINT>(page.X + width), static_cast<UINT>(page.Y + height), 1
    };
    m_context->UpdateSubresource(page.Texture.Get(), 0, &box, pixels_rgba.data(), width * sizeof(u32), 0);

    result.Texture = page.View.Get();
    result.Min = { static_cast<float>(bitmap.X - 1), static_cast<float>(bitmap.Y - 1) };
    result.Max = { result.Min.x + static_cast<float>(width), result.Min.y + static_cast<float>(height) };
    result.UVMin = { static_cast<float>(page.X) / ATLAS_SIZE, static_cast<float>(page.Y) / ATLAS_SIZE };
    result.UVMax = { static_cast<float>(page.X + width) / ATLAS_SIZE, static_cast<float>(page.Y + height) / ATLAS_SIZE };

    page.X += width;
    page.RowHeight = std::max(page.RowHeight, height);
    return result;
}

std::optional<ImVec4> PreviewText::find_style_color(u32 id) {
    if (!m_style_colors) {
        m_style_colors.emplace();

        // GST: the number of styles is at 0x18, from 0x30 on there are 24 bytes per style: ID, hash of the name, RGBA, ...
        const auto file = read_file(m_library.find_file("ui\\font\\world_font_style.gst"));
        try {
            const auto count = ByteReader(file, 0x18).read<u32>();
            for (u32 i = 0; i < count; ++i) {
                ByteReader reader(file, 0x30 + static_cast<size_t>(i) * 24);
                const auto style = reader.read<u32>();
                (void)reader.read<u32>();
                const auto color = reader.read<std::array<u8, 4>>();
                (*m_style_colors)[style] = { color[0] / 255.0f, color[1] / 255.0f, color[2] / 255.0f, color[3] / 255.0f };
            }
        } catch (const std::runtime_error&) {
            spdlog::error("Could not read the font styles (ui\\font\\world_font_style.gst)");
        }
    }

    const auto it = m_style_colors->find(id);
    return it != m_style_colors->end() ? std::optional(it->second) : std::nullopt;
}
