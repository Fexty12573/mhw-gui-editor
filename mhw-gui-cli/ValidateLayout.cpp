#include "pch.h"
#include "Validate.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <fstream>

// ---------------------------------------------------------------------------------------------------------------------
// The bytes of a file: nothing in here trusts an offset or a count
// ---------------------------------------------------------------------------------------------------------------------

namespace cli {

namespace {

constexpr u32 NONE = 0xFFFFFFFF;
constexpr size_t MAX_STRING = 1024; // the longest one of the game has less than 60 characters

struct Section {
    std::string_view Name;
    u64 Offset;
    u64 Size;
};

class LayoutChecker {
public:
    LayoutChecker(std::span<const u8> bytes, ProblemList& problems) : m_bytes(bytes), m_problems(problems) {}

    void run() {
        if (!check_header() || !check_tables()) {
            return; // the entries would be garbage
        }

        check_values_order();
        check_entries();
    }

private:
    template<class T>
    [[nodiscard]] T read(u64 offset) const {
        T value;
        std::memcpy(&value, m_bytes.data() + offset, sizeof value);
        return value;
    }

    [[nodiscard]] bool fits(u64 offset, u64 size) const {
        return offset <= m_bytes.size() && size <= m_bytes.size() - offset;
    }

    bool check_header() {
        if (m_bytes.size() < 8 || std::memcmp(m_bytes.data(), "GUI", 4) != 0) {
            m_problems.add("not-a-gui-file", "file", "The file doesn't start with \"GUI\\0\"");
            return false;
        }

        if (const auto version = read<u32>(4); version != static_cast<u32>(GUIFile::Version::MHW)) {
            m_problems.add("unsupported-version", "header", version == static_cast<u32>(GUIFile::Version::MHGU)
                ? "This is a MHGU file, the checks are made for MHW files"
                : std::format("Unknown version {}, MHW files have {}", version, static_cast<u32>(GUIFile::Version::MHW)));
            return false;
        }

        if (m_bytes.size() < sizeof(GUIHeader)) {
            m_problems.add("file-truncated", "file", std::format("The file has {} bytes, the header alone has {}", m_bytes.size(), sizeof(GUIHeader)));
            return false;
        }

        m_header = read<GUIHeader>(0);
        if (m_header.fileSize > m_bytes.size()) {
            m_problems.add("file-truncated", "file", std::format("The file has {} bytes but should have {} (header.fileSize): it is cut off, get a complete copy",
                m_bytes.size(), m_header.fileSize));
        } else if (m_header.fileSize != m_bytes.size()) {
            m_problems.add("file-size", "header", std::format("header.fileSize is {}, the file has {} bytes", m_header.fileSize, m_bytes.size()));
        }

        return true;
    }

    bool check_tables() {
        const auto& h = m_header;
        const auto table = [](std::string_view name, u64 offset, u64 count, u64 size) { return Section{ name, offset, count * size }; };

        std::vector<Section> tables = {
            { "header", 0, sizeof(GUIHeader) },
            table("animation", h.animationOffset, h.animationNum, 32),
            table("sequence", h.sequenceOffset, h.sequenceNum, 16),
            table("object", h.objectOffset, h.objectNum, 56),
            table("object sequence", h.objSequenceOffset, h.objSequenceNum, 24),
            table("init param", h.initParamOffset, h.initParamNum, 32),
            table("param", h.paramOffset, h.paramNum, 48),
            table("instance", h.instanceOffset, h.instanceNum, 56),
            table("flow", h.flowOffset, h.flowNum, 32),
            table("flow process", h.flowProcessOffset, h.flowProcessNum, 48),
            table("texture", h.textureOffset, h.textureNum, 64),
            table("font filter", h.fontFilterOffset, h.fontFilterNum, 8), // at least
            table("message", h.messageOffset, h.messageNum, 24),
            table("GUI resource", h.guiResourceOffset, h.guiResourceNum, 24),
            table("general resource", h.generalResourceOffset, h.generalResourceNum, 24),
            table("key", h.keyOffset, h.keyNum, 16),
            table("vertex", h.vertexOffset, h.vertexBufferSize, 1),
        };

        bool ok = true;
        for (const auto& t : tables) {
            if (t.Size > 0 && !fits(t.Offset, t.Size)) {
                m_problems.add("table-out-of-file", "header", std::format("The {} table is at {:#x} and has {} bytes, the file ends at {:#x}", t.Name, t.Offset, t.Size, m_bytes.size()));
                ok = false;
            }
        }

        const std::pair<const char*, u64> value_tables[] = {
            { "8 bit value", h.keyValue8Offset }, { "32 bit value", h.keyValue32Offset }, { "vector value", h.keyValue128Offset },
            { "extend data", h.extendDataOffset }, { "string", h.stringOffset },
        };

        for (const auto& [name, offset] : value_tables) {
            if (offset > m_bytes.size()) {
                m_problems.add("table-out-of-file", "header", std::format("The {} table is at {:#x}, the file ends at {:#x}", name, offset, m_bytes.size()));
                ok = false;
            }
        }

        if (!ok) {
            return false;
        }

        // Every table with entries has its own place
        std::erase_if(tables, [](const Section& t) { return t.Size == 0; });
        std::ranges::sort(tables, {}, &Section::Offset);
        for (size_t i = 1; i < tables.size(); ++i) {
            const auto& a = tables[i - 1];
            const auto& b = tables[i];
            if (a.Offset + a.Size > b.Offset) {
                m_problems.add("table-overlap", "header", std::format("The {} table ({:#x} - {:#x}) overlaps with the {} table (from {:#x} on)", a.Name, a.Offset, a.Offset + a.Size, b.Name, b.Offset));
                ok = false;
            }
        }

        // The tables of values have no size of their own, but none of the others starts in front of them and ends behind
        for (const auto& [name, offset] : value_tables) {
            for (const auto& t : tables) {
                if (offset > t.Offset && offset < t.Offset + t.Size) {
                    m_problems.add("table-overlap", "header", std::format("The {} table starts at {:#x}, inside of the {} table", name, offset, t.Name));
                    ok = false;
                }
            }

            if (offset % 16 != 0) {
                m_problems.add("table-misaligned", "header", std::format("The {} table is at {:#x}, not at a multiple of 16", name, offset));
            }
        }

        for (const auto& t : tables) {
            if (t.Offset % 16 != 0) {
                m_problems.add("table-misaligned", "header", std::format("The {} table is at {:#x}, not at a multiple of 16", t.Name, t.Offset));
            }
        }

        if (h.vertexBufferSize % 16 != 0) {
            m_problems.add("table-out-of-file", "header", std::format("The size of the vertex buffer ({}) isn't a multiple of 16", h.vertexBufferSize));
        }

        // Tables that are empty in all files, the tools neither read nor write them
        const std::pair<const char*, u32> unsupported[] = {
            { "flowInput", h.flowInputNum }, { "flowSwitch", h.flowSwitchNum }, { "flowFunction", h.flowFunctionNum }, { "action", h.actionNum },
            { "inputCondition", h.inputConditionNum }, { "switchCondition", h.switchConditionNum }, { "switchOperator", h.switchOperatorNum },
            { "variable", h.variableNum }, { "font", h.fontNum }, { "message", h.messageNum }, { "cameraSetting", h.cameraSettingNum },
        };

        for (const auto& [name, count] : unsupported) {
            if (count != 0) {
                m_problems.add("unsupported-table", "header", std::format("header.{}Num is {}, it is 0 in every file of the game", name, count));
            }
        }

        if (h.instExeParamNum != h.instanceNum) {
            m_problems.add("execution-params", "header", std::format("header.instExeParamNum is {}, there has to be one per instance ({})", h.instExeParamNum, h.instanceNum));
        }

        return ok;
    }

    // Ends of the areas values are in: the start of whatever comes next
    void check_values_order() {
        const auto& h = m_header;
        const u64 starts[] = { h.keyOffset, h.keyValue8Offset, h.keyValue32Offset, h.keyValue128Offset, h.extendDataOffset, h.stringOffset, h.vertexOffset };
        const auto end_of = [&](u64 start) {
            u64 end = m_bytes.size();
            for (const auto s : starts) {
                if (s > start) {
                    end = std::min(end, s);
                }
            }

            return end;
        };

        m_values8 = { "8 bit value", h.keyValue8Offset, end_of(h.keyValue8Offset) - h.keyValue8Offset };
        m_values32 = { "32 bit value", h.keyValue32Offset, end_of(h.keyValue32Offset) - h.keyValue32Offset };
        m_values128 = { "vector value", h.keyValue128Offset, end_of(h.keyValue128Offset) - h.keyValue128Offset };
        m_extend = { "extend data", h.extendDataOffset, end_of(h.extendDataOffset) - h.extendDataOffset };
        m_strings = { "string", h.stringOffset, end_of(h.stringOffset) - h.stringOffset };
    }

    void check_string(const std::string& place, const char* what, u32 offset, bool optional = false) {
        if (offset == NONE && optional) {
            return;
        }

        if (offset >= m_strings.Size) {
            m_problems.add("string-out-of-file", place, std::format("The {} is at {:#x} of the string table, which has {} bytes", what, offset, m_strings.Size));
            return;
        }

        const auto* start = m_bytes.data() + m_strings.Offset + offset;
        const auto length = std::min<u64>(m_strings.Size - offset, MAX_STRING);
        const auto* end = std::find(start, start + length, u8{ 0 });
        if (end == start + length) {
            m_problems.add("string-out-of-file", place, std::format("The {} doesn't end inside of the string table (or within {} characters)", what, MAX_STRING));
        } else if (std::any_of(start, end, [](u8 c) { return c < 0x20 || c > 0x7E; })) {
            m_problems.add("string-characters", place, std::format("The {} contains bytes that aren't printable ASCII characters", what));
        }
    }

    // `count` values of `size` bytes in one of the value tables
    bool check_values(const std::string& place, const char* what, const Section& table, u32 offset, u64 count, u64 size, u64 alignment) {
        if (!fits(table.Offset + offset, count * size)) {
            m_problems.add("value-out-of-file", place, std::format("The {} is at {:#x} of the {} table, that is behind the end of the file", what, offset, table.Name));
            return false;
        }

        if (offset + count * size > table.Size) {
            m_problems.add("value-out-of-table", place, std::format("The {} is at {:#x} of the {} table, which has {:#x} bytes", what, offset, table.Name, table.Size));
        } else if (offset % alignment != 0) {
            m_problems.add("value-out-of-table", place, std::format("The {} is at {:#x} of the {} table, which isn't a multiple of {}", what, offset, table.Name, alignment));
        }

        return true;
    }

    void check_param_values(const std::string& place, u8 type, u32 offset, u32 count) {
        switch (static_cast<ParamType>(type)) {
        case ParamType::BOOL:
        case ParamType::INIT_BOOL:
        case ParamType::INIT_INT:
            check_values(place, "value", m_values8, offset, count, 1, 1);
            break;
        case ParamType::VECTOR:
            check_values(place, "value", m_values128, offset, count, 16, 16);
            break;
        case ParamType::STRING:
            if (check_values(place, "value", m_values32, offset, count, 8, 4)) {
                for (u32 i = 0; i < count; ++i) {
                    check_string(place, "text", read<u32>(m_values32.Offset + offset + i * 8ull));
                }
            }
            break;
        default:
            check_values(place, "value", m_values32, offset, count, 4, 4);
            break;
        }
    }

    void check_extend_data(const std::string& place, ObjectType type, u32 offset) {
        if (offset == NONE || !check_values(place, "extend data", m_extend, offset, 1, 16, 4) || type != ObjectType::cGUIObjTextureSet) {
            return;
        }

        const auto quads = read<u32>(m_extend.Offset + offset);
        if (check_values(place, "extend data (with its quads)", m_extend, offset, 1, 16 + quads * 16ull, 4)) {
            m_quad_bytes += quads * 16ull;
            if (m_quad_bytes > m_bytes.size()) {
                m_problems.add("value-out-of-file", place, "The extend data of the texture sets together is larger than the file");
            }
        }
    }

    void check_entries() {
        const auto& h = m_header;
        const auto each = [&](const char* place, u64 offset, u32 count, u32 size, auto&& check) {
            for (u32 i = 0; i < count; ++i) {
                check(std::string(place) + ":" + std::to_string(i), offset + static_cast<u64>(i) * size);
            }
        };

        const auto check_type = [&](const std::string& place, u8 type) {
            if (type == 0 || type > static_cast<u8>(ParamType::INIT_INT32)) {
                m_problems.add("param-type-invalid", place, std::format("There is no param type {}", type));
                return false;
            }

            return true;
        };

        each("animation", h.animationOffset, h.animationNum, 32, [&](const std::string& place, u64 at) { check_string(place, "name", read<u32>(at + 16)); });
        each("sequence", h.sequenceOffset, h.sequenceNum, 16, [&](const std::string& place, u64 at) { check_string(place, "name", read<u32>(at + 8)); });

        each("object", h.objectOffset, h.objectNum, 56, [&](const std::string& place, u64 at) {
            check_string(place, "name", read<u32>(at + 16));
            check_extend_data(place, read<ObjectType>(at + 24), read<u32>(at + 48));
        });

        each("instance", h.instanceOffset, h.instanceNum, 56, [&](const std::string& place, u64 at) {
            check_string(place, "name", read<u32>(at + 24));
            check_extend_data(place, read<ObjectType>(at + 32), read<u32>(at + 48));
        });

        each("initparam", h.initParamOffset, h.initParamNum, 32, [&](const std::string& place, u64 at) {
            const auto type = read<u8>(at);
            check_string(place, "name", read<u32>(at + 16));

            // INIT_BOOL and INIT_INT are the value itself
            if (check_type(place, type) && type != static_cast<u8>(ParamType::INIT_BOOL) && type != static_cast<u8>(ParamType::INIT_INT)) {
                check_param_values(place, type, read<u32>(at + 24), 1);
            }
        });

        each("param", h.paramOffset, h.paramNum, 48, [&](const std::string& place, u64 at) {
            const auto type = read<u8>(at);
            const auto count = read<u8>(at + 1);
            const auto offset = read<u32>(at + 40);
            check_string(place, "name", read<u32>(at + 24));
            if (!check_type(place, type) || count == 0) {
                return;
            }

            if (offset == NONE) {
                m_problems.add("value-count", place, std::format("The param has {} values but no place where they are", count));
            } else {
                check_param_values(place, type, offset, count);
            }
        });

        each("key", h.keyOffset, h.keyNum, 16, [&](const std::string& place, u64 at) {
            if (const auto curve = read<u32>(at + 8); curve != 0) {
                check_values(place, "curve", m_extend, curve, 1, 64, 4);
            }
        });

        each("flow", h.flowOffset, h.flowNum, 32, [&](const std::string& place, u64 at) { check_string(place, "name", read<u32>(at + 16)); });
        each("texture", h.textureOffset, h.textureNum, 64, [&](const std::string& place, u64 at) {
            check_string(place, "path", read<u32>(at + 48), true);
            check_string(place, "name", read<u32>(at + 56), true);
        });
        each("resource", h.guiResourceOffset, h.guiResourceNum, 24, [&](const std::string& place, u64 at) { check_string(place, "path", read<u32>(at + 16), true); });
        each("generalresource", h.generalResourceOffset, h.generalResourceNum, 24, [&](const std::string& place, u64 at) { check_string(place, "path", read<u32>(at + 16), true); });

        check_font_filters();
    }

    void check_font_filters() {
        auto at = m_header.fontFilterOffset;
        for (u32 i = 0; i < m_header.fontFilterNum; ++i) {
            const auto place = "fontfilter:" + std::to_string(i);
            u64 size = 8;
            if (fits(at, size)) {
                switch (read<ObjectType>(at)) {
                case ObjectType::cGUIFontFilterDistanceField: size = 64; break;
                case ObjectType::cGUIFontFilterGradationOverlay: size = 16; break;
                case ObjectType::cGUIFontFilterBorder:
                case ObjectType::cGUIFontFilterShadow: size = 20; break;
                case ObjectType{ 0 }: break; // four files have an empty one
                default:
                    m_problems.add("font-filter-type", place, std::format("Unknown type {:#x}. The filters behind it can't be read, their position depends on its size",
                        static_cast<u32>(read<ObjectType>(at))));
                    return;
                }
            }

            if (!fits(at, size)) {
                m_problems.add("table-out-of-file", place, "The font filter is behind the end of the file");
                return;
            }

            if (size == 16) {
                check_string(place, "texture path", read<u32>(at + 12));
            }

            at += size;
        }
    }

    std::span<const u8> m_bytes;
    ProblemList& m_problems;
    GUIHeader m_header{};
    Section m_values8{}, m_values32{}, m_values128{}, m_extend{}, m_strings{};
    u64 m_quad_bytes = 0;
};

} // namespace

void check_layout(std::span<const u8> bytes, ProblemList& problems) {
    LayoutChecker(bytes, problems).run();
}

bool is_mhw_file(std::span<const u8> bytes) {
    u32 version = 0;
    if (bytes.size() >= 8) {
        std::memcpy(&version, bytes.data() + 4, sizeof version);
    }

    return bytes.size() >= 8 && std::memcmp(bytes.data(), "GUI", 4) == 0 && version == static_cast<u32>(GUIFile::Version::MHW);
}

std::vector<u8> read_file_bytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("Could not open " + path.string());
    }

    std::vector<u8> bytes(std::filesystem::file_size(path));
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (static_cast<size_t>(in.gcount()) != bytes.size()) {
        throw std::runtime_error("Could not read " + path.string());
    }

    return bytes;
}

} // namespace cli
