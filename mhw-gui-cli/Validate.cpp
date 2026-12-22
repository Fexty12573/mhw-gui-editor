#include "pch.h"
#include "Validate.h"
#include "Common.h"
#include "ParamSchema.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <functional>
#include <ranges>
#include <stdexcept>
#include <unordered_map>

namespace cli {

// ---------------------------------------------------------------------------------------------------------------------
// The checks
// ---------------------------------------------------------------------------------------------------------------------

namespace {

using enum Severity;

constexpr Check CHECKS[] = {
    // The bytes of the file (ValidateLayout.cpp). With an error among these the content isn't looked at.
    { "not-a-gui-file", Error, "the file doesn't start with the magic of .gui files" },
    { "unsupported-version", Error, "a MHGU file or an unknown version, the checks are for MHW files" },
    { "file-truncated", Error, "the file is shorter than its header says" },
    { "file-size", Warning, "the file is longer than its header says" },
    { "table-out-of-file", Error, "a table isn't inside of the file" },
    { "table-overlap", Error, "two tables share bytes" },
    { "table-misaligned", Warning, "a table doesn't start at a multiple of 16" },
    { "unsupported-table", Error, "entries in one of the tables that are always empty (flow inputs, actions, fonts, messages, ...)" },
    { "string-out-of-file", Error, "a name / path / text isn't inside of the string table" },
    { "string-characters", Warning, "a name / path / text has bytes that aren't printable ASCII" },
    { "value-out-of-file", Error, "values, a curve or extend data are behind the end of the file" },
    { "value-out-of-table", Warning, "values, a curve or extend data are outside of the table they belong to, or misaligned" },
    { "param-type-invalid", Error, "a param type that doesn't exist" },
    { "font-filter-type", Error, "a font filter type of unknown size" },
    { "not-checked", Info, "the content wasn't checked because of the errors above, or other files weren't looked for without --chunk / --native" },

    // Structure
    { "id-duplicate", Error, "two entries with the same ID (objects and sequences: in one animation)" },
    { "id-reserved", Warning, "an ID that never exists: 0, -1, and 1 for instances (stands for the root in the flows)" },
    { "name-duplicate", Warning, "two animations, instances or textures with the same name" },
    { "next-id", Warning, "header.instanceID / flowID isn't greater than all IDs in use" },
    { "view-size", Warning, "the view size is 0" },
    { "index-out-of-range", Error, "an index or count that goes beyond the table it is about" },
    { "entry-shared", Error, "an init param, param or key that belongs to several owners" },
    { "entry-orphaned", Error, "an init param, param or key that belongs to nobody" },
    { "animation-layout", Error, "the objects / sequences / object sequences of the animations don't follow each other without gaps" },
    { "animation-root", Error, "the root object of an animation isn't a cGUIObjRoot, or there is another one below it" },
    { "animation-counts", Error, "DrawableObjectNum / AnimateParamNum of an animation don't match its objects" },
    { "object-tree", Error, "loops, links to other animations or unreachable objects in the tree of an animation" },
    { "object-order", Warning, "the objects of an animation aren't stored in the order of the tree (object, children, next sibling)" },
    { "object-type", Error, "an object / instance type that doesn't exist (or an instance type on an object)" },
    { "object-type-unused", Warning, "an object / instance type that no file of the game has" },
    { "extend-data", Error, "a child animation root / texture set without extend data" },
    { "extend-data-unused", Warning, "extend data on a type that doesn't have any" },
    { "animated-param-count", Error, "AnimateParamNum of an object isn't the number of animated params in its object sequences" },
    { "use-flag", Warning, "the Use flag of an init param doesn't tell whether an object sequence has that param, too" },
    { "vertices", Error, "the vertices of the texture sets aren't one gapless range each" },
    { "texture-set-rect", Warning, "the rects of a texture set aren't the corners of its quads" },
    { "param-parent", Error, "ParentID of a param isn't the object / instance that it animates" },
    { "instance-tree", Error, "loops, or instances with several parents" },
    { "start-instance", Error, "the start instance doesn't exist or isn't a root" },
    { "execution-params", Error, "not one execution param per instance with one key per PROCESS flow" },
    { "flows", Error, "not exactly one START and one END, processes that don't belong to one PROCESS flow, wrong start flow" },
    { "flow-not-running", Warning, "a flow animates an instance that doesn't run in it" },
    { "flow-frame-count", Warning, "TotalFrameCount of a flow process isn't the highest key frame of its params" },
    { "value-count", Error, "a param doesn't have one value of the right kind per key" },
    { "key-order", Error, "the frames of a param's keys go down" },
    { "key-same-frame", Warning, "two keys of a param at the same frame" },
    { "key-first-frame", Info, "the first key of a param isn't at frame 0" },
    { "key-after-end", Warning, "a key behind the last frame of its object sequence" },
    { "key-mode", Error, "a key mode that doesn't exist" },
    { "key-mode-type", Warning, "a key mode that params of this type never have (interpolating a bool or an ID)" },
    { "key-curve", Warning, "a HERMITE2 key without a (sane) curve" },
    { "loop-start", Warning, "the loop of an object sequence / flow process starts behind its end" },

    // Params
    { "param-missing", Warning, "an object / instance lacks an init param that all others of its type have" },
    { "param-unexpected", Warning, "an init param that no other object / instance of the type (in a file of this kind) has" },
    { "param-unknown", Warning, "a param with a name that no file of the game has" },
    { "param-duplicate", Error, "the same param twice" },
    { "param-type", Error, "a param with another type than everywhere else" },
    { "param-not-on-owner", Warning, "an animated / overridden param that the object / instance doesn't have as init param" },
    { "enum-invalid", Error, "a value that isn't in the enum of the param" },
    { "enum-unused", Warning, "a value of a param that no file of the game has" },
    { "not-finite", Error, "a NaN or infinite number" },
    { "huge-value", Warning, "a number beyond +-1000000" },
    { "color-range", Warning, "a color outside of 0 - 255" },

    // References by ID
    { "texture-missing", Error, "a texture ID that the file doesn't have" },
    { "font-filter-missing", Error, "a font filter ID that neither the file nor common_filter_world.gui (0x01000000 + ID) has" },
    { "resource-missing", Error, "a GUI resource ID that the file doesn't have" },
    { "general-resource-missing", Error, "a general resource ID that the file doesn't have" },
    { "animation-missing", Error, "an animation ID that the file doesn't have" },
    { "sequence-missing", Error, "a sequence ID that the child animation of an object doesn't have" },
    { "instance-missing", Error, "an instance ID that the file doesn't have" },
    { "object-missing", Error, "an object ID that the animation doesn't have" },
    { "reference-dangling", Warning, "a missing sequence / instance / object where files of the game have missing ones, too" },
    { "animation-cycle", Error, "an animation that contains itself as child animation" },

    // Other files, with --chunk / --native
    { "texture-file-missing", Warning, "no .tex / .rtex file for a texture" },
    { "texture-size", Warning, "InvSize of a texture isn't 1 / size of the .tex file" },
    { "texture-header-size", Info, "Width / Height of a texture aren't the size of the .tex file, but InvSize is right" },
    { "texture-no-path", Warning, "a texture without a path" },
    { "path-slash", Warning, "a path with forward slashes" },
    { "texture-rect", Warning, "mTextureRect goes beyond the texture" },
    { "resource-file-missing", Error, "no .gui file for a GUI resource" },
    { "resource-file-broken", Error, "the .gui file of a GUI resource can't be read" },
    { "effect-file-missing", Warning, "no .efx file for an effect resource" },
    { "external-animation-missing", Warning, "an animation ID that the .gui file of the GUI resource doesn't have" },
};

const Check* find_check(std::string_view code) {
    const auto it = std::ranges::find(CHECKS, code, &Check::Code);
    if (it == std::end(CHECKS)) {
        throw std::logic_error("There is no check " + std::string(code));
    }

    return it;
}

} // namespace

std::span<const Check> get_checks() {
    return CHECKS;
}

void ProblemList::add(std::string_view code, std::string place, std::string message) {
    m_problems.push_back({ find_check(code), std::move(place), std::move(message) });
}

size_t ProblemList::count(Severity severity) const {
    return static_cast<size_t>(std::ranges::count_if(m_problems, [severity](const Problem& p) { return p.Kind->Level == severity; }));
}

// ---------------------------------------------------------------------------------------------------------------------
// Files the checked ones refer to
// ---------------------------------------------------------------------------------------------------------------------

const ExternalFiles::Entry& ExternalFiles::get(const std::filesystem::path& path) {
    std::pair<std::once_flag, Entry>* slot;
    {
        const std::scoped_lock lock(m_mutex);
        auto& entry = m_entries[path];
        if (!entry) {
            entry = std::make_unique<std::pair<std::once_flag, Entry>>();
        }

        slot = entry.get();
    }

    std::call_once(slot->first, [&] {
        try {
            auto file = load_gui_file(path); // throws if the layout is broken
            for (const auto& anim : file->animations()) {
                auto& children = slot->second.ChildAnimations[anim.ID];
                for (size_t i = anim.RootObjectIndex; i < static_cast<size_t>(anim.RootObjectIndex) + anim.ObjectNum && i < file->objects().size(); ++i) {
                    const auto& object = file->objects()[i];
                    if (object.Type == ObjectType::cGUIObjChildAnimationRoot && object.ExtendDataOffset != -1 && object.ExtendData.ChildAnimationRoot.AnimationId != -1) {
                        children.push_back({ object.ExtendData.ChildAnimationRoot.GUIResourceId, object.ExtendData.ChildAnimationRoot.AnimationId });
                    }
                }
            }

            slot->second.File = std::move(file);
        } catch (const std::exception&) {
            slot->second.ChildAnimations.clear();
        }
    });

    return slot->second;
}

// ---------------------------------------------------------------------------------------------------------------------
// The content of a file. Nothing in here relies on another check having passed: indices are checked before every use.
// ---------------------------------------------------------------------------------------------------------------------

namespace {

constexpr u32 NONE = 0xFFFFFFFF;
constexpr const char* PLACEHOLDER_TEXTURE = "system\\texture\\NullBlack"; // replaced by the game's code, its size means nothing

template<class T>
std::string at(const char* table, const T& index) {
    return std::string(table) + ":" + std::to_string(index);
}

std::string quoted(const std::string& name) {
    return "'" + name + "'";
}

bool is_finite(const vector4& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::isfinite(v.w);
}

bool is_huge(float value) {
    return std::abs(value) > 1e6f;
}

// First few IDs of a list for a message: "1, 2, 3, ..."
template<class R>
std::string some_ids(const R& ids) {
    std::string text;
    size_t n = 0;
    for (const auto id : ids) {
        if (++n > 12) {
            return text + ", ...";
        }

        text += (text.empty() ? "" : ", ") + std::to_string(id);
    }

    return text.empty() ? "none" : text;
}

std::string join(const std::set<std::string>& names, const char* separator) {
    std::string text;
    for (const auto& name : names) {
        text += (text.empty() ? "" : separator) + name;
    }

    return text;
}

void throw_first_error(const ProblemList& problems, const std::filesystem::path& path, bool (*matters)(const Problem&)) {
    for (const auto& problem : problems.all()) {
        if (problem.Kind->Level == Error && matters(problem)) {
            throw std::runtime_error(std::format("{} is broken, `validate` lists all problems. The first one: {}: {} ({})", path.string(), problem.Place, problem.Message, problem.Kind->Code));
        }
    }
}

class ContentChecker {
public:
    ContentChecker(const GUIFile& file, const Settings& settings, ExternalFiles& external, ProblemList& problems)
        : m_file(file), m_settings(settings), m_external(external), m_problems(problems)
        , m_has_directories(!settings.ChunkPath.empty() || !settings.NativePath.empty()) {}

    // What everybody who follows the indices of a file relies on
    void run_unsafe_only() {
        check_ownership();
        check_animations();
        check_vertices();
        check_instances();
        check_flows();
    }

    void run() {
        check_ids();
        check_ownership();
        check_animations();
        check_vertices();
        check_instances();
        check_flows();
        check_execution_params();
        check_params();

        for (size_t i = 0; i < m_file.objects().size(); ++i) {
            check_owner_params(m_file.objects()[i], at("object", i), false);
        }

        for (size_t i = 0; i < m_file.instances().size(); ++i) {
            check_owner_params(m_file.instances()[i], at("instance", i), true);
        }

        check_textures();
        check_texture_rects();
        check_resources();
        for_each_reference(m_file, [this](const GUIReference& r) { check_reference(r); });
        check_cycles();
    }

private:
    void add(std::string_view code, std::string place, std::string message) {
        m_problems.add(code, std::move(place), std::move(message));
    }

    [[nodiscard]] std::string param_place(const GUIParam& param) const {
        return at("param", &param - m_file.params().data());
    }

    [[nodiscard]] std::span<const GUIKey> keys_of(const GUIParam& param) const {
        const std::span all(m_file.keys());
        const auto first = std::min<size_t>(param.KeyIndex, all.size());
        return all.subspan(first, std::min<size_t>(param.ValueCount, all.size() - first));
    }

    // Object indices of an animation, as far as they exist
    [[nodiscard]] auto objects_of(const GUIAnimation& anim) const {
        const auto size = m_file.objects().size();
        const auto first = std::min<size_t>(anim.RootObjectIndex, size);
        return std::views::iota(first, std::min<size_t>(first + anim.ObjectNum, size));
    }

    [[nodiscard]] auto object_sequences_of(const GUIAnimation& anim, const GUIObject& object) const {
        const auto size = m_file.object_sequences().size();
        const auto first = std::min<size_t>(object.ObjectSequenceIndex, size);
        return std::views::iota(first, std::min<size_t>(first + anim.SequenceNum, size));
    }

    // -----------------------------------------------------------------------------------------------------------------
    // IDs, names, header
    // -----------------------------------------------------------------------------------------------------------------

    template<class R, class Id>
    std::set<u32> check_unique(R&& table, const char* place, size_t first, Id id_of, const std::string& where = "") {
        std::unordered_map<u32, size_t> used;
        std::set<u32> ids;
        size_t index = first;
        for (const auto& entry : table) {
            const u32 id = id_of(entry);
            if (const auto [it, inserted] = used.emplace(id, index); !inserted) {
                add("id-duplicate", at(place, index), std::format("ID {} is taken by {}:{} already{}, give one of them an unused ID", id, place, it->second, where));
            } else if (id == 0 || id == NONE) {
                add("id-reserved", at(place, index), std::format("ID {} is never used, IDs start with 1", static_cast<s32>(id)));
            }

            ids.insert(id);
            ++index;
        }

        return ids;
    }

    template<class R>
    void check_names(const R& table, const char* place) {
        std::unordered_map<std::string, size_t> used;
        for (size_t i = 0; i < table.size(); ++i) {
            if (const auto [it, inserted] = used.emplace(table[i].Name, i); !inserted) {
                add("name-duplicate", at(place, i), std::format("The name {} is used by {}:{} as well, looking it up finds only one of them", quoted(table[i].Name), place, it->second));
            }
        }
    }

    void check_ids() {
        const auto id = [](const auto& entry) { return entry.ID; };
        m_instance_ids = check_unique(m_file.instances(), "instance", 0, id);
        m_texture_ids = check_unique(m_file.textures(), "texture", 0, id);
        m_resource_ids = check_unique(m_file.resources(), "resource", 0, id);
        m_general_resource_ids = check_unique(m_file.general_resources(), "generalresource", 0, id);
        m_font_filter_ids = check_unique(m_file.font_filters(), "fontfilter", 0, [](const auto& f) { return f ? f->ID : 0; });
        const auto flow_ids = check_unique(m_file.flows(), "flow", 0, id);
        check_unique(m_file.animations(), "animation", 0, id);

        for (size_t i = 0; i < m_file.instances().size(); ++i) {
            m_instances.emplace(m_file.instances()[i].ID, i);
            if (m_file.instances()[i].ID == 1) {
                add("id-reserved", at("instance", i), "ID 1 stands for the (invisible) root of all instances in the params of the flows, use another one");
            }
        }

        check_names(m_file.animations(), "animation");
        check_names(m_file.instances(), "instance");
        check_names(m_file.textures(), "texture");

        if (!m_instance_ids.empty() && m_file.get_next_instance_id() <= *m_instance_ids.rbegin()) {
            add("next-id", "header", std::format("header.instanceID is {}, it has to be greater than all instance IDs (highest: {})", m_file.get_next_instance_id(), *m_instance_ids.rbegin()));
        }

        if (!flow_ids.empty() && m_file.get_next_flow_id() <= *flow_ids.rbegin()) {
            add("next-id", "header", std::format("header.flowID is {}, it has to be greater than all flow IDs (highest: {})", m_file.get_next_flow_id(), *flow_ids.rbegin()));
        }

        if (m_file.get_width() == 0 || m_file.get_height() == 0) {
            add("view-size", "header", std::format("The view size is {}x{}, the files of the game are made for 1920x1080", m_file.get_width(), m_file.get_height()));
        }
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Who owns which init params, params and keys
    // -----------------------------------------------------------------------------------------------------------------

    struct Range {
        std::string Owner;
        size_t First;
        size_t Count;
    };

    // Every entry of the table has to be in exactly one of the ranges
    void check_ranges(const char* entry, size_t size, const std::vector<Range>& ranges) {
        constexpr auto nobody = std::numeric_limits<size_t>::max();
        std::vector<size_t> owner(size, nobody);

        for (size_t r = 0; r < ranges.size(); ++r) {
            const auto& range = ranges[r];
            if (range.Count > 0 && range.First + range.Count > size) {
                add("index-out-of-range", range.Owner, std::format("Has {} {}s from {} on, the file has {}", range.Count, entry, range.First, size));
            }

            for (size_t i = range.First; i < std::min(range.First + range.Count, size); ++i) {
                if (owner[i] == nobody) {
                    owner[i] = r;
                } else {
                    add("entry-shared", at(entry, i), std::format("Belongs to {} and {}, every {} has one owner", ranges[owner[i]].Owner, range.Owner, entry));
                }
            }
        }

        for (size_t i = 0; i < size; ++i) {
            if (owner[i] == nobody) {
                const auto first = i;
                while (i + 1 < size && owner[i + 1] == nobody) {
                    ++i;
                }

                add("entry-orphaned", at(entry, first), first == i ? std::string("Belongs to nobody") : std::format("The {}s {} to {} belong to nobody", entry, first, i));
            }
        }
    }

    void check_ownership() {
        std::vector<Range> init_params, params, keys;
        const auto add_all = [](std::vector<Range>& out, const char* place, const auto& table, auto first, auto count) {
            for (size_t i = 0; i < table.size(); ++i) {
                out.push_back({ at(place, i), first(table[i]), count(table[i]) });
            }
        };

        const auto init_first = [](const auto& o) -> size_t { return o.InitParamIndex; };
        const auto init_count = [](const auto& o) -> size_t { return o.InitParamNum; };
        add_all(init_params, "object", m_file.objects(), init_first, init_count);
        add_all(init_params, "objseq", m_file.object_sequences(), init_first, init_count);
        add_all(init_params, "instance", m_file.instances(), init_first, init_count);
        check_ranges("initparam", m_file.init_params().size(), init_params);

        const auto param_first = [](const auto& o) -> size_t { return o.ParamIndex; };
        const auto param_count = [](const auto& o) -> size_t { return o.ParamNum; };
        add_all(params, "objseq", m_file.object_sequences(), param_first, param_count);
        add_all(params, "flowprocess", m_file.flow_processes(), param_first, param_count);
        params.push_back({ "header", m_file.get_execution_param_start(), m_file.instances().size() });
        check_ranges("param", m_file.params().size(), params);

        add_all(keys, "param", m_file.params(), [](const auto& p) -> size_t { return p.KeyIndex; }, [](const auto& p) -> size_t { return p.ValueCount; });
        check_ranges("key", m_file.keys().size(), keys);
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Animations and their objects
    // -----------------------------------------------------------------------------------------------------------------

    void check_animations() {
        size_t next_object = 0, next_sequence = 0, next_object_sequence = 0;
        const auto& animations = m_file.animations();

        for (size_t a = 0; a < animations.size(); ++a) {
            const auto& anim = animations[a];
            const auto place = at("animation", a);

            if (anim.ObjectNum == 0 || static_cast<size_t>(anim.RootObjectIndex) + anim.ObjectNum > m_file.objects().size()) {
                add("index-out-of-range", place, std::format("Has {} objects from object:{} on, the file has {}", anim.ObjectNum, anim.RootObjectIndex, m_file.objects().size()));
            } else if (anim.RootObjectIndex != next_object) {
                add("animation-layout", place, std::format("Its objects start with object:{}, but the ones of the animations in front of it end at {}", anim.RootObjectIndex, next_object));
            }

            if (anim.SequenceNum == 0) {
                add("animation-layout", place, "Has no sequence, every animation has at least one (DEFAULT, ID 1)");
            } else if (static_cast<size_t>(anim.SequenceIndex) + anim.SequenceNum > m_file.sequences().size()) {
                add("index-out-of-range", place, std::format("Has {} sequences from sequence:{} on, the file has {}", anim.SequenceNum, anim.SequenceIndex, m_file.sequences().size()));
            } else if (anim.SequenceIndex != next_sequence) {
                add("animation-layout", place, std::format("Its sequences start with sequence:{}, but the ones of the animations in front of it end at {}", anim.SequenceIndex, next_sequence));
            }

            next_object = static_cast<size_t>(anim.RootObjectIndex) + anim.ObjectNum;
            next_sequence = static_cast<size_t>(anim.SequenceIndex) + anim.SequenceNum;

            const auto objects = objects_of(anim);
            const std::string where = " (animation " + quoted(anim.Name) + ")";
            check_unique(std::span(m_file.objects()).subspan(*objects.begin(), objects.size()), "object", *objects.begin(), [](const GUIObject& o) { return o.ID; }, where);

            const auto first_sequence = std::min<size_t>(anim.SequenceIndex, m_file.sequences().size());
            check_unique(std::span(m_file.sequences()).subspan(first_sequence, std::min<size_t>(anim.SequenceNum, m_file.sequences().size() - first_sequence)),
                "sequence", first_sequence, [](const GUISequence& s) { return s.ID; }, where);

            u32 drawable = 0, animated = 0;
            for (const auto i : objects) {
                const auto& object = m_file.objects()[i];
                drawable += GUIFile::is_drawable(object.Type);
                animated += object.AnimateParamNum;
                check_object(anim, i, next_object_sequence);
            }

            if (drawable != anim.DrawableObjectNum) {
                add("animation-counts", place, std::format("DrawableObjectNum is {}, {} of the objects are drawable (all but Root, Null and HitRect)", anim.DrawableObjectNum, drawable));
            }

            if (animated != anim.AnimateParamNum) {
                add("animation-counts", place, std::format("AnimateParamNum is {}, the ones of its objects add up to {}", anim.AnimateParamNum, animated));
            }

            check_object_tree(anim, a);
        }

        const auto check_end = [&](const char* place, size_t end, size_t size) {
            if (end < size) {
                add("animation-layout", at(place, end), std::format("The last {} entries of the table don't belong to an animation", size - end));
            }
        };

        check_end("object", next_object, m_file.objects().size());
        check_end("sequence", next_sequence, m_file.sequences().size());
        check_end("objseq", next_object_sequence, m_file.object_sequences().size());
    }

    void check_object(const GUIAnimation& anim, size_t index, size_t& next_object_sequence) {
        const auto& object = m_file.objects()[index];
        const auto place = at("object", index);

        if (!is_known_object_type(object.Type)) {
            const bool exists = object.Type == ObjectType::cGUIObj2D || object.Type == ObjectType::cGUIObjBaseModel || object.Type == ObjectType::cGUIObjModel;
            add(exists ? "object-type-unused" : "object-type", place, exists
                ? std::format("No file of the game has a {}, whether it works is unknown", enum_to_string(object.Type))
                : std::format("{} isn't the type of an object", static_cast<u32>(object.Type)));
        }

        const bool is_root = index == anim.RootObjectIndex;
        if (is_root != (object.Type == ObjectType::cGUIObjRoot)) {
            add("animation-root", place, is_root
                ? std::format("The first object of the animation {} has to be a cGUIObjRoot, it is a {}", quoted(anim.Name), enum_to_string(object.Type))
                : std::format("Only the first object of the animation {} can be a cGUIObjRoot", quoted(anim.Name)));
        }

        const bool needs_data = object.Type == ObjectType::cGUIObjChildAnimationRoot || object.Type == ObjectType::cGUIObjTextureSet;
        if (needs_data != (object.ExtendDataOffset != -1)) {
            add(needs_data ? "extend-data" : "extend-data-unused", place, std::format("{} have {} extend data", enum_to_string(object.Type), needs_data ? "always" : "no"));
        }

        const auto end = static_cast<size_t>(object.ObjectSequenceIndex) + anim.SequenceNum;
        if (anim.SequenceNum > 0) {
            if (end > m_file.object_sequences().size()) {
                add("index-out-of-range", place, std::format("Has {} object sequences (one per sequence of the animation) from objseq:{} on, the file has {}",
                    anim.SequenceNum, object.ObjectSequenceIndex, m_file.object_sequences().size()));
            } else if (object.ObjectSequenceIndex != next_object_sequence) {
                add("animation-layout", place, std::format("Its object sequences start with objseq:{}, but the ones of the object in front of it end at {}", object.ObjectSequenceIndex, next_object_sequence));
            }

            next_object_sequence = end;
        }

        // What the object sequences change
        std::set<std::string_view> overridden;
        u32 animated = 0;
        for (const auto s : object_sequences_of(anim, object)) {
            const auto& sequence = m_file.object_sequences()[s];
            animated += sequence.ParamNum;
            check_object_sequence(object, index, s);

            for (const auto& param : params_of(m_file, sequence)) overridden.insert(param.Name);
            for (const auto& param : init_params_of(m_file, sequence)) overridden.insert(param.Name);
        }

        if (animated != object.AnimateParamNum) {
            add("animated-param-count", place, std::format("AnimateParamNum is {}, its object sequences have {} params", object.AnimateParamNum, animated));
        }

        for (const auto& param : init_params_of(m_file, object)) {
            if (param.Use != overridden.contains(param.Name)) {
                add("use-flag", place + "." + param.Name, param.Use ? "Use is set, but no object sequence of the object has the param"
                    : "Use isn't set, although an object sequence of the object has the param");
            }
        }
    }

    void check_object_sequence(const GUIObject& object, size_t object_index, size_t index) {
        const auto& sequence = m_file.object_sequences()[index];
        const auto place = at("objseq", index);
        const auto owner = at("object", object_index);

        // Negative frame counts exist and mean "nothing to play"
        if (sequence.FrameCount >= 0 && sequence.LoopStart > sequence.FrameCount) {
            add("loop-start", place, std::format("LoopStart is {}, FrameCount {}", sequence.LoopStart, sequence.FrameCount));
        }

        const auto check_owner = [&](const std::string& where, const std::string& name) {
            const bool event = (object.Type == ObjectType::cGUIObjRoot && get_param_type(name, false) == ParamType::ANIMEVENT)
                || (object.Type == ObjectType::cGUIObjChildAnimationRoot && name == "ChildAnimFrame");
            if (!event && !find_init_param_of(m_file, object, name)) {
                add("param-not-on-owner", where, std::format("{} ({} {}) has no init param {}, the game's files only change params that the object has",
                    owner, enum_to_string(object.Type), quoted(object.Name), quoted(name)));
            }
        };

        std::set<std::string_view> names;
        for (const auto& param : init_params_of(m_file, sequence)) {
            check_owner(place + "." + param.Name, param.Name);
            check_init_param(param, place, false);
            if (!names.insert(param.Name).second) {
                add("param-duplicate", place + "." + param.Name, "The object sequence has the init param twice");
            }

            if (param.Use) {
                add("use-flag", place + "." + param.Name, "Use is only set for init params of objects");
            }
        }

        for (const auto& param : params_of(m_file, sequence)) {
            const auto where = param_place(param);
            check_owner(where, param.Name);
            if (!names.insert(param.Name).second) {
                add("param-duplicate", where, std::format("{} has the param {} twice (as init param or animated)", place, quoted(param.Name)));
            }

            if (param.ParentID != object.ID) {
                add("param-parent", where, std::format("ParentID is {}, it has to be the ID of the object it animates: {} ({})", param.ParentID, object.ID, owner));
            }

            if (const auto keys = keys_of(param); !keys.empty() && static_cast<s64>(keys.back().Data.Bitfield.Frame) > sequence.FrameCount) {
                add("key-after-end", where, std::format("The last key of {} is at frame {}, but FrameCount of {} is {}", quoted(param.Name), +keys.back().Data.Bitfield.Frame, place, sequence.FrameCount));
            }
        }
    }

    void check_object_tree(const GUIAnimation& anim, size_t animation_index) {
        const auto range = objects_of(anim);
        if (range.empty()) {
            return;
        }

        const auto& objects = m_file.objects();
        const auto first = range.front();
        const auto end = range.back() + 1;
        std::vector seen(end - first, false);
        std::vector<size_t> stack = { first };
        size_t position = first;
        bool in_order = true;

        while (!stack.empty()) {
            const auto index = stack.back();
            stack.pop_back();

            if (seen[index - first]) {
                add("object-tree", at("object", index), std::format("Is reached twice in the tree of the animation {} (a loop, or the child / next object of several ones)", quoted(anim.Name)));
                continue;
            }

            seen[index - first] = true;
            in_order &= index == position++;

            for (const auto& [name, link] : { std::pair("NextIndex", objects[index].NextIndex), std::pair("ChildIndex", objects[index].ChildIndex) }) {
                if (link == -1) {
                    continue;
                }

                if (link < 0 || static_cast<size_t>(link) < first || static_cast<size_t>(link) >= end) {
                    add("object-tree", at("object", index), std::format("{} is {}, the objects of the animation {} are {} to {}", name, link, quoted(anim.Name), first, end - 1));
                } else {
                    stack.push_back(static_cast<size_t>(link));
                }
            }
        }

        bool complete = true;
        for (size_t i = first; i < end; ++i) {
            if (!seen[i - first]) {
                add("object-tree", at("object", i), std::format("Isn't part of the tree: neither ChildIndex nor NextIndex of an object of the animation {} lead to it", quoted(anim.Name)));
                complete = false;
            }
        }

        if (complete && !in_order) {
            add("object-order", at("animation", animation_index), "The objects aren't stored in the order of the tree (object, its children, next sibling)");
        }
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Vertices of the texture sets, in pairs of vectors (position, texel)
    // -----------------------------------------------------------------------------------------------------------------

    void check_vertices() {
        const auto& vertices = m_file.vertices();
        std::vector<Range> ranges;

        for (size_t i = 0; i < m_file.objects().size(); ++i) {
            const auto& object = m_file.objects()[i];
            if (object.Type != ObjectType::cGUIObjTextureSet || object.ExtendDataOffset == -1 || object.ExtendData.TextureSet.DataNum == 0) {
                continue;
            }

            const size_t quads = object.ExtendData.TextureSet.DataNum;
            ranges.push_back({ at("object", i), object.ExtendData.TextureSet.VertexIndex, quads * 6 - 2 });
            check_quads(object, i);
        }

        for (size_t i = 0; i < vertices.size(); ++i) {
            if (!is_finite(vertices[i].V)) {
                add("not-finite", at("vertex", i / 2), "The vertex isn't a finite number");
            }
        }

        std::ranges::stable_sort(ranges, {}, &Range::First);
        size_t next = 0;
        for (const auto& range : ranges) {
            if ((range.First + range.Count) * 2 > vertices.size()) {
                add("index-out-of-range", range.Owner, std::format("Needs the vertices {} to {} (6 per quad, 2 less for the last one), the file has {}", range.First, range.First + range.Count - 1, vertices.size() / 2));
            } else if (range.First != next) {
                add("vertices", range.Owner, std::format("Its vertices start at {} (VertexIndex), but the ones in front of them end at {}", range.First, next));
            }

            next = range.First + range.Count;
        }

        if (next * 2 < vertices.size()) {
            add("vertices", "file", std::format("The vertices from {} to {} belong to no texture set", next, vertices.size() / 2 - 1));
        }
    }

    // Behind DataNum and VertexIndex there is one rect per quad: x, y of its first and of its fourth vertex (y is negated in 3D files)
    void check_quads(const GUIObject& object, size_t index) {
        const auto& data = object.ExtendData;
        const auto& vertices = m_file.vertices();
        std::vector<float> rects = { data.TextureSet.Data[0], data.TextureSet.Data[1] };
        for (const auto& uv : data.UVs) {
            const auto* values = reinterpret_cast<const float*>(&uv);
            rects.insert(rects.end(), values, values + 4);
        }

        const float sign = m_file.is_3d() ? -1.0f : 1.0f;
        for (size_t q = 0; q < data.TextureSet.DataNum && q * 4 + 3 < rects.size(); ++q) {
            const auto first = (static_cast<size_t>(data.TextureSet.VertexIndex) + q * 6) * 2;
            if (first + 6 >= vertices.size()) {
                return;
            }

            const auto& a = vertices[first].V;
            const auto& b = vertices[first + 6].V;
            const float expected[] = { a.x, a.y * sign, b.x, b.y * sign };
            for (size_t k = 0; k < 4; ++k) {
                if (!(std::abs(rects[q * 4 + k] - expected[k]) <= 0.01f + std::abs(expected[k]) * 1e-4f)) {
                    add("texture-set-rect", at("object", index), std::format("The rect of quad {} in the extend data is ({:g}, {:g}, {:g}, {:g}), its corners are ({:g}, {:g}, {:g}, {:g})", q,
                        rects[q * 4], rects[q * 4 + 1], rects[q * 4 + 2], rects[q * 4 + 3], expected[0], expected[1], expected[2], expected[3]));
                    return; // one per object is enough
                }
            }
        }
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Instances
    // -----------------------------------------------------------------------------------------------------------------

    void check_instances() {
        const auto& instances = m_file.instances();
        const auto exists = [&](s32 link) { return link >= 0 && static_cast<size_t>(link) < instances.size(); };
        std::vector<s64> linked_by(instances.size(), -1);

        for (size_t i = 0; i < instances.size(); ++i) {
            const auto& instance = instances[i];
            const auto place = at("instance", i);

            if (!is_known_instance_type(instance.Type)) {
                const std::string_view name = enum_to_string(instance.Type);
                const bool is_type = name.starts_with("cGUIInst");
                add(is_type ? "object-type-unused" : "object-type", place, is_type
                    ? std::format("No file of the game has a {}, whether it works is unknown", name)
                    : std::format("{} isn't the type of an instance", static_cast<u32>(instance.Type)));
            }

            if (instance.ExtendDataOffset != -1) {
                add("extend-data-unused", place, "Instances have no extend data");
            }

            for (const auto& [name, link] : { std::pair("NextIndex", instance.NextIndex), std::pair("ChildIndex", instance.ChildIndex) }) {
                if (link == -1) {
                    continue;
                }

                if (!exists(link)) {
                    add("index-out-of-range", place, std::format("{} is {}, the file has {} instances", name, link, instances.size()));
                } else if (linked_by[link] != -1) {
                    add("instance-tree", at("instance", link), std::format("Is the child / next instance of both instance:{} and instance:{}", linked_by[link], i));
                } else {
                    linked_by[link] = static_cast<s64>(i);
                }
            }
        }

        // Every instance has to be reachable from one that nothing links to, otherwise it is in a loop. The siblings of these are roots.
        std::vector seen(instances.size(), false);
        std::vector is_root(instances.size(), false);
        for (size_t i = 0; i < instances.size(); ++i) {
            if (linked_by[i] != -1) {
                continue;
            }

            for (s64 root = static_cast<s64>(i); root != -1 && !is_root[root];) {
                is_root[root] = true;
                root = exists(instances[root].NextIndex) ? instances[root].NextIndex : -1;
            }

            std::vector<size_t> stack = { i };
            while (!stack.empty()) {
                const auto index = stack.back();
                stack.pop_back();
                if (seen[index]) {
                    continue;
                }

                seen[index] = true;
                for (const auto link : { instances[index].NextIndex, instances[index].ChildIndex }) {
                    if (exists(link)) {
                        stack.push_back(static_cast<size_t>(link));
                    }
                }
            }
        }

        for (size_t i = 0; i < instances.size(); ++i) {
            if (!seen[i]) {
                add("instance-tree", at("instance", i), "Is part of (or below) a loop: following NextIndex / ChildIndex leads back to it, no root leads to it");
            }
        }

        const auto start = m_file.get_start_instance_index();
        if (instances.empty() ? start != NONE : start >= instances.size()) {
            add("start-instance", "header", std::format("startInstanceIndex is {}, the file has {} instances{}", static_cast<s32>(start), instances.size(), instances.empty() ? " (has to be -1)" : ""));
        } else if (!instances.empty() && !is_root[start]) {
            add("start-instance", "header", std::format("startInstanceIndex is {}, but {} is below another instance. It has to be a root", start, quoted(instances[start].Name)));
        }
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Flows
    // -----------------------------------------------------------------------------------------------------------------

    void check_flows() {
        const auto& flows = m_file.flows();
        const auto& processes = m_file.flow_processes();
        std::vector<s64> flow_of(processes.size(), -1);
        size_t starts = 0, ends = 0;

        for (size_t i = 0; i < flows.size(); ++i) {
            const auto& flow = flows[i];
            const auto place = at("flow", i);
            switch (flow.Type) {
            case FlowType::START:
                ++starts;
                if (flow.FlowProcessIndex != NONE && flow.FlowProcessIndex >= flows.size()) {
                    add("index-out-of-range", place, std::format("The START flow continues with flow {} (FlowProcessIndex), the file has {}. -1 is none", flow.FlowProcessIndex, flows.size()));
                }
                break;
            case FlowType::END_0:
                ++ends;
                break;
            case FlowType::PROCESS:
                m_process_flows.insert(flow.ID);
                if (flow.FlowProcessIndex >= processes.size()) {
                    add("index-out-of-range", place, std::format("FlowProcessIndex is {}, the file has {} flow processes", flow.FlowProcessIndex, processes.size()));
                } else if (flow_of[flow.FlowProcessIndex] != -1) {
                    add("flows", place, std::format("flowprocess:{} belongs to flow:{} already, every PROCESS flow has its own", flow.FlowProcessIndex, flow_of[flow.FlowProcessIndex]));
                } else {
                    flow_of[flow.FlowProcessIndex] = static_cast<s64>(i);
                }
                break;
            default:
                add("flows", place, std::format("Flow type {}: the files of the game only have START, END_0 and PROCESS", static_cast<u32>(flow.Type)));
                break;
            }
        }

        if (starts != 1 || ends != 1) {
            add("flows", "file", std::format("The file has {} START and {} END_0 flows, there has to be one of each", starts, ends));
        }

        const auto start = m_file.get_start_flow_index();
        if (start >= flows.size() || flows[start].Type != FlowType::START) {
            add("flows", "header", std::format("startFlowIndex is {}, that isn't the START flow", start));
        }

        for (size_t i = 0; i < processes.size(); ++i) {
            check_flow_process(processes[i], at("flowprocess", i), flow_of[i]);
        }
    }

    void check_flow_process(const GUIFlowProcess& process, const std::string& place, s64 flow) {
        if (flow == -1) {
            add("flows", place, "No PROCESS flow uses the flow process");
        }

        if (process.FlowIndex != NONE && process.FlowIndex >= m_file.flows().size()) {
            add("index-out-of-range", place, std::format("Continues with flow {} (FlowIndex), the file has {}. -1 is none", process.FlowIndex, m_file.flows().size()));
        }

        if (process.ActionNum != 0) {
            add("unsupported-table", place, std::format("ActionNum is {}, no flow of the game has actions", process.ActionNum));
        }

        if (static_cast<u32>(process.EndCondition) > static_cast<u32>(EndConditionType::ANIMATION_END)) {
            add("enum-invalid", place, std::format("There is no EndCondition {}", static_cast<u32>(process.EndCondition)));
        }

        u32 last_frame = 0;
        std::set<std::pair<u32, std::string_view>> names;
        for (const auto& param : params_of(m_file, process)) {
            const auto where = param_place(param);
            m_flow_params.insert(&param);
            if (const auto keys = keys_of(param); !keys.empty()) {
                last_frame = std::max<u32>(last_frame, keys.back().Data.Bitfield.Frame);
            }

            if (!names.emplace(param.ParentID, param.Name).second) {
                add("param-duplicate", where, std::format("{} animates {} of the instance with the ID {} twice", place, quoted(param.Name), param.ParentID));
            }

            if (param.ParentID == 1 && param.Type == ParamType::ANIMEVENT) {
                continue; // an event of the flow itself
            }

            const auto it = m_instances.find(param.ParentID);
            if (it == m_instances.end()) {
                add("param-parent", where, std::format("ParentID is {}, there is no instance with that ID. {} animates {} of it", param.ParentID, place, quoted(param.Name)));
                continue;
            }

            const auto& instance = m_file.instances()[it->second];
            if (!find_init_param_of(m_file, instance, param.Name)) {
                add("param-not-on-owner", where, std::format("instance:{} ({} {}) has no init param {}, the game's files only animate params that the instance has",
                    it->second, enum_to_string(instance.Type), quoted(instance.Name), quoted(param.Name)));
            }

            if (flow != -1) {
                m_animated_in_flow.emplace(m_file.flows()[flow].ID, param.ParentID);
            }
        }

        if (last_frame != process.TotalFrameCount) {
            add("flow-frame-count", place, std::format("TotalFrameCount is {}, the last key of its params is at frame {}", process.TotalFrameCount, last_frame));
        }

        if (process.LoopData.LoopStart > process.TotalFrameCount) {
            add("loop-start", place, std::format("LoopStart is {}, TotalFrameCount {}", +process.LoopData.LoopStart, process.TotalFrameCount));
        }
    }

    void check_execution_params() {
        const auto& params = m_file.params();
        const auto& instances = m_file.instances();
        const size_t start = m_file.get_execution_param_start();
        if (instances.empty()) {
            return;
        }

        if (start + instances.size() != params.size()) {
            add("execution-params", "header", std::format("The last {} params have to be the execution params (one per instance), but header.instanceParamEntryStartIndex is {} and the file has {} params",
                instances.size(), start, params.size()));
            return;
        }

        std::map<u32, size_t> param_of;
        for (size_t i = start; i < params.size(); ++i) {
            const auto& param = params[i];
            const auto place = at("param", i);
            if (!m_instances.contains(param.ParentID)) {
                add("param-parent", place, std::format("The execution param belongs to the instance with the ID {} (ParentID), there is none", param.ParentID));
                continue;
            }

            if (!param_of.emplace(param.ParentID, i).second) {
                add("execution-params", place, std::format("The instance with the ID {} has another execution param already: param:{}", param.ParentID, param_of[param.ParentID]));
                continue;
            }

            if (param.Type != ParamType::BOOL || !param.Name.empty()) {
                add("execution-params", place, std::format("Execution params are BOOL params without a name, this one is {} {}", enum_to_string(param.Type), quoted(param.Name)));
            }

            std::vector<u32> frames;
            for (const auto& key : keys_of(param)) {
                frames.push_back(key.Data.Bitfield.Frame);
            }

            if (!std::ranges::equal(frames, m_process_flows)) {
                add("execution-params", place, std::format("Has keys at the frames {}, there has to be one per PROCESS flow with the ID of the flow as frame: {}", some_ids(frames), some_ids(m_process_flows)));
            } else if (const auto* values = std::get_if<std::vector<u8>>(&param.Values); values && values->size() == frames.size()) {
                for (size_t k = 0; k < frames.size(); ++k) {
                    if ((*values)[k] == 0 && m_animated_in_flow.contains({ frames[k], param.ParentID })) {
                        add("flow-not-running", place, std::format("The flow with the ID {} animates instance:{}, but the instance doesn't run in it (its execution param is false)",
                            frames[k], m_instances[param.ParentID]));
                    }
                }
            }
        }

        for (size_t i = 0; i < instances.size(); ++i) {
            if (!param_of.contains(instances[i].ID)) {
                add("execution-params", at("instance", i), "Has no execution param");
            }
        }
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Animated params: values and keys, whoever they belong to
    // -----------------------------------------------------------------------------------------------------------------

    void check_params() {
        const size_t execution_start = m_file.instances().empty() ? m_file.params().size() : m_file.get_execution_param_start();
        for (size_t i = 0; i < m_file.params().size(); ++i) {
            const auto& param = m_file.params()[i];
            const auto place = at("param", i);
            check_values(param, place);

            if (i < execution_start) {
                check_param_type(param.Name, param.Type, place, m_flow_params.contains(&param));
                check_keys(param, place);
            }
        }
    }

    void check_values(const GUIParam& param, const std::string& place) {
        const auto count = std::visit([](const auto& v) { return v.size(); }, param.Values);
        size_t expected_kind = 1; // u32
        switch (param.Type) {
        case ParamType::BOOL:
        case ParamType::INIT_BOOL:
        case ParamType::INIT_INT: expected_kind = 0; break;
        case ParamType::FLOAT:
        case ParamType::ANIMEVENT: expected_kind = 2; break;
        case ParamType::VECTOR: expected_kind = 3; break;
        case ParamType::STRING: expected_kind = 4; break;
        default: break;
        }

        if (param.ValueCount == 0 && count == 0) {
            return;
        }

        if (count != param.ValueCount || param.Values.index() != expected_kind) {
            add("value-count", place, std::format("ValueCount is {}, the param {} has {} values{}", param.ValueCount, quoted(param.Name), count,
                param.Values.index() != expected_kind ? " of another type" : ""));
            return;
        }

        if (const auto* floats = std::get_if<std::vector<f32>>(&param.Values)) {
            for (size_t k = 0; k < floats->size(); ++k) {
                check_number((*floats)[k], place, std::format("Value {} of {}", k, quoted(param.Name)));
            }
        } else if (const auto* vectors = std::get_if<std::vector<vector4>>(&param.Values)) {
            for (size_t k = 0; k < vectors->size(); ++k) {
                check_vector((*vectors)[k], param.IsColorParam, place, std::format("Value {} of {}", k, quoted(param.Name)));
            }
        } else if (const auto* integers = std::get_if<std::vector<u32>>(&param.Values)) {
            for (const auto value : std::set<u32>(integers->begin(), integers->end())) {
                check_enum(param.Name, param.Type, static_cast<s32>(value), place);
            }
        }
    }

    void check_keys(const GUIParam& param, const std::string& place) {
        const auto keys = keys_of(param);
        for (size_t k = 0; k < keys.size(); ++k) {
            const u32 frame = keys[k].Data.Bitfield.Frame;
            const auto mode = static_cast<KeyMode>(keys[k].Data.Bitfield.Mode_);

            if (k == 0 && frame != 0) {
                add("key-first-frame", place, std::format("The first key of {} is at frame {}", quoted(param.Name), frame));
            } else if (k > 0 && frame < keys[k - 1].Data.Bitfield.Frame) {
                add("key-order", place, std::format("Key {} of {} is at frame {}, the one before it at {}. Sort the keys by frame", k, quoted(param.Name), frame, +keys[k - 1].Data.Bitfield.Frame));
            } else if (k > 0 && frame == keys[k - 1].Data.Bitfield.Frame) {
                add("key-same-frame", place, std::format("Keys {} and {} of {} are both at frame {}", k - 1, k, quoted(param.Name), frame));
            }

            if (static_cast<u32>(mode) > static_cast<u32>(KeyMode::DEFAULT_10)) {
                add("key-mode", place, std::format("Key {} has the mode {}, the last one is {}", k, static_cast<u32>(mode), static_cast<u32>(KeyMode::DEFAULT_10)));
                continue;
            }

            // Numbers are interpolated, events fire once, everything else jumps
            const bool number = param.Type == ParamType::FLOAT || param.Type == ParamType::VECTOR || param.Type == ParamType::INT;
            const bool event = param.Type == ParamType::EVENT || param.Type == ParamType::ANIMEVENT;
            if (event ? mode != KeyMode::TRIGGER_0 : number ? mode == KeyMode::TRIGGER_0 : mode != KeyMode::CONSTANT_0) {
                add("key-mode-type", place, std::format("Key {} of the {} param {} is {}, params of this type have {}", k, enum_to_string(param.Type), quoted(param.Name), enum_to_string(mode),
                    event ? "TRIGGER_0" : number ? "CONSTANT_0, LINEAR_0, HERMITE_0, EASEIN, EASEOUT or HERMITE2" : "CONSTANT_0"));
            }

            check_curve(keys[k], mode, place, k);
        }
    }

    void check_curve(const GUIKey& key, KeyMode mode, const std::string& place, size_t index) {
        if (mode != KeyMode::HERMITE2) {
            return;
        }

        if (key.CurveOffset == 0) {
            add("key-curve", place, std::format("Key {} is HERMITE2 but has no curve", index));
            return;
        }

        // Points from x = 0 on, ascending up to x = 1
        const auto count = key.Curve.effective_point_count();
        bool sane = key.Curve.x[0] == 0.0f && key.Curve.x[count - 1] == 1.0f;
        for (int p = 0; p < count; ++p) {
            sane &= std::isfinite(key.Curve.x[p]) && std::isfinite(key.Curve.y[p]) && (p == 0 || key.Curve.x[p] >= key.Curve.x[p - 1]);
        }

        if (!sane) {
            add("key-curve", place, std::format("The curve of key {} doesn't go from x = 0 to x = 1 in ascending order", index));
        }
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Init params
    // -----------------------------------------------------------------------------------------------------------------

    void check_number(float value, const std::string& place, const std::string& what) {
        if (!std::isfinite(value)) {
            add("not-finite", place, std::format("{} isn't a finite number", what));
        } else if (is_huge(value)) {
            add("huge-value", place, std::format("{} is {:g}, is that meant?", what, value));
        }
    }

    void check_vector(const vector4& value, bool color, const std::string& place, const std::string& what) {
        if (!is_finite(value)) {
            add("not-finite", place, std::format("{} isn't finite", what));
            return;
        }

        const auto outside = [](float v) { return v < -0.0001f || v > 1.0001f; };
        if (color && (outside(value.x) || outside(value.y) || outside(value.z) || outside(value.w))) {
            add("color-range", place, std::format("{} is ({:g}, {:g}, {:g}, {:g}), colors go from 0 to 255", what, value.x * 255, value.y * 255, value.z * 255, value.w * 255));
        } else if (is_huge(value.x) || is_huge(value.y) || is_huge(value.z) || is_huge(value.w)) {
            add("huge-value", place, std::format("{} is ({:g}, {:g}, {:g}, {:g}), is that meant?", what, value.x, value.y, value.z, value.w));
        }
    }

    bool check_param_type(const std::string& name, ParamType type, const std::string& place, bool instance) {
        const auto expected = get_param_type(name, instance);
        if (!expected) {
            add("param-unknown", place, std::format("No file of the game has a param {}, is the name right? (upper and lower case matter)", quoted(name)));
            return false;
        }

        if (*expected != type) {
            add("param-type", place, std::format("{} is a {} param, here it is {}. Give it the right type, the value is stored differently", quoted(name), enum_to_string(*expected), enum_to_string(type)));
            return false;
        }

        return true;
    }

    void check_enum(const std::string& name, ParamType type, s64 value, const std::string& place) {
        if (type != ParamType::INT && type != ParamType::INIT_INT && type != ParamType::INIT_INT32 && type != ParamType::FONT) {
            return;
        }

        if (name == "ControlPoint" && (value < 0 || value > 10 || value % 4 == 3)) {
            add("enum-invalid", place, std::format("ControlPoint {} doesn't exist: horizontal (0 left, 1 center, 2 right) + 4 * vertical (0 top, 1 center, 2 bottom)", value));
        } else if (name == "Layout" && (value < 0 || value > 34 || value % 16 > 2)) {
            add("enum-unused", place, std::format("No file of the game has the Layout {}, only 0 to 2 + 16 * (0 to 2)", value));
        } else if (const auto range = get_enum_range(name); range && (value < range->Min || value > range->Max)) {
            add(range->Certain ? "enum-invalid" : "enum-unused", place, range->Certain
                ? std::format("{} goes from {} to {}, this is {}", name, range->Min, range->Max, value)
                : std::format("The files of the game only have {} from {} to {}, this is {}", name, range->Min, range->Max, value));
        } else if ((name == "Alpha" || name == "VertexAlpha") && (value < 0 || value > 255)) {
            add("color-range", place, std::format("{} is {}, it goes from 0 to 255", name, value));
        }
    }

    // The things that don't depend on the owner
    void check_init_param(const GUIInitParam& param, const std::string& owner, bool instance) {
        const auto place = owner + "." + param.Name;
        if (!check_param_type(param.Name, param.Type, place, instance)) {
            return;
        }

        switch (param.Type) {
        case ParamType::FLOAT:
        case ParamType::ANIMEVENT:
            check_number(param.ValueFloat, place, param.Name);
            break;
        case ParamType::VECTOR:
            check_vector(param.ValueVector, param.IsColorParam, place, param.Name);
            break;
        case ParamType::INIT_INT:
            check_enum(param.Name, param.Type, param.Value8, place);
            break;
        default:
            check_enum(param.Name, param.Type, static_cast<s32>(param.Value32), place);
            break;
        }
    }

    // Which params an object / instance has: GUIParamTemplates.h
    template<class T>
    void check_owner_params(const T& owner, const std::string& place, bool instance) {
        const auto params = init_params_of(m_file, owner);
        std::set<std::string> names;
        for (const auto& param : params) {
            check_init_param(param, place, instance);
            if (!names.insert(param.Name).second) {
                add("param-duplicate", place + "." + param.Name, "Has the init param twice");
            }

            if (instance && param.Use) {
                add("use-flag", place + "." + param.Name, "Use is only set for init params of objects");
            }
        }

        const auto templates = get_param_templates(owner.Type);
        if (!templates) {
            return;
        }

        const bool is_3d = m_file.is_3d();
        const std::vector param_list(params.begin(), params.end());
        const auto color_control = get_param_variant(owner.Type, is_3d, param_list, GUIParamGroup::ColorControl);
        const auto mask = get_param_variant(owner.Type, is_3d, param_list, GUIParamGroup::Mask);
        const std::string kind = std::string(enum_to_string(owner.Type)) + (is_3d ? " (3D file)" : "");

        std::set<std::string> allowed;
        std::map<GUIParamGroup, std::array<std::set<std::string>, 5>> forms; // the ways to store a color, one of them has to be there
        for (const auto& t : *templates) {
            if (!t.is_in(is_3d)) {
                continue;
            }

            if (t.Group == GUIParamGroup::VertexColor || t.Group == GUIParamGroup::TextColor) {
                allowed.insert(t.Name);
                for (u32 variant = 0; variant < 5; ++variant) {
                    if (t.is_in_variant(variant)) {
                        forms[t.Group][variant].insert(t.Name);
                    }
                }

                continue;
            }

            if (t.Group != GUIParamGroup::None) {
                const auto variant = t.Group == GUIParamGroup::Mask ? mask : color_control;
                if (!variant) { // the param that decides is missing, that is reported
                    allowed.insert(t.Name);
                    continue;
                }

                if (!t.is_in_variant(*variant)) {
                    continue;
                }
            }

            allowed.insert(t.Name);
            if (!names.contains(t.Name)) {
                add("param-missing", place, std::format("Has no init param {}, every {} of the game has it{}", quoted(t.Name), kind, get_reason(t.Name, *templates)));
            }
        }

        for (const auto& [group, variants] : forms) {
            check_color_form(variants, names, place, kind);
        }

        for (const auto& name : names) {
            if (!allowed.contains(name) && get_param_type(name, instance)) { // unknown names are reported already
                add("param-unexpected", place + "." + name, std::format("No {} of the game has this init param{}", kind, get_reason(name, *templates)));
            }
        }
    }

    // Why a param has to be / can't be there, if that depends on something
    [[nodiscard]] std::string get_reason(const std::string& name, std::span<const GUIParamTemplate> templates) const {
        const auto it = std::ranges::find_if(templates, [&](const GUIParamTemplate& t) { return t.Name == name; });
        if (it == templates.end()) {
            return "";
        }

        if (it->In2D != it->In3D) {
            return std::format(" in a {} file ({} files have it, header.attr & 2 says what the file is)", m_file.is_3d() ? "3D" : "2D", it->In2D ? "2D" : "3D");
        }

        switch (it->Group) {
        case GUIParamGroup::ColorControl: return " with this ColorControl (0 has ColorScale + AmbientColor, 1 has Saturation)";
        case GUIParamGroup::Mask: return " with this Mask (3 and 6 have ScissorSize)";
        default: return "";
        }
    }

    void check_color_form(const std::array<std::set<std::string>, 5>& forms, const std::set<std::string>& names, const std::string& place, const std::string& kind) {
        std::set<std::string> present;
        std::string choices;
        for (const auto& form : forms) {
            std::ranges::set_intersection(form, names, std::inserter(present, present.end()));
            if (!form.empty()) {
                choices += (choices.empty() ? "" : ", or ") + join(form, " + ");
            }
        }

        if (present.empty() || std::ranges::find(forms, present) == forms.end()) {
            const bool incomplete = std::ranges::any_of(forms, [&](const auto& form) { return std::ranges::includes(form, present); });
            add(incomplete ? "param-missing" : "param-unexpected", place, std::format("The color of a {} is stored as {}. This one has {}", kind, choices, present.empty() ? "none of them" : join(present, " + ")));
        }
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Textures, resources and their files
    // -----------------------------------------------------------------------------------------------------------------

    // nativePC first, then chunk. Empty if there is no such file.
    [[nodiscard]] std::filesystem::path find_file(const std::string& path_without_extension, const char* extension) const {
        for (const auto& root : { m_settings.NativePath, m_settings.ChunkPath }) {
            if (root.empty()) {
                continue;
            }

            std::error_code error;
            if (auto path = std::filesystem::path(root) / (path_without_extension + extension); std::filesystem::is_regular_file(path, error)) {
                return path;
            }
        }

        return {};
    }

    void check_path(const std::string& path, const std::string& place) {
        if (path.contains('/')) {
            add("path-slash", place, std::format("The paths in the game's files have backslashes, this one is {}", quoted(path)));
        }
    }

    // Width and height from the header of a .tex file
    static std::optional<std::pair<u32, u32>> read_texture_size(const std::filesystem::path& path) {
        std::ifstream in(path, std::ios::binary);
        u32 header[8] = {};
        in.read(reinterpret_cast<char*>(header), sizeof header);
        if (!in || header[0] != 0x00584554 || header[6] == 0 || header[7] == 0) { // "TEX\0"
            return std::nullopt;
        }

        return std::pair(header[6], header[7]);
    }

    void check_textures() {
        for (size_t i = 0; i < m_file.textures().size(); ++i) {
            const auto& texture = m_file.textures()[i];
            const auto place = at("texture", i);

            if (!std::isfinite(texture.InvSize.x) || !std::isfinite(texture.InvSize.y)) {
                add("not-finite", place, "InvSize isn't finite");
            }

            if (texture.Path.empty()) {
                add("texture-no-path", place, std::format("The texture {} has no path", quoted(texture.Name)));
                continue;
            }

            check_path(texture.Path, place);
            if (!m_has_directories || texture.Path == PLACEHOLDER_TEXTURE) {
                continue;
            }

            const bool render_target = texture.Meta.RenderTargetType == 1;
            const auto* extension = render_target ? ".rtex" : ".tex";
            const auto path = find_file(texture.Path, extension);
            if (path.empty()) {
                add("texture-file-missing", place, std::format("There is no {}{} in the directories given with --native / --chunk", texture.Path, extension));
                continue;
            }

            if (render_target) {
                continue;
            }

            const auto size = read_texture_size(path);
            if (!size) {
                add("texture-file-missing", place, std::format("{} isn't a texture", path.generic_string()));
                continue;
            }

            const auto [width, height] = *size;
            const auto close = [](float inverse, u32 pixels) { return std::abs(inverse * static_cast<float>(pixels) - 1.0f) < 0.001f; };
            if (!close(texture.InvSize.x, width) || !close(texture.InvSize.y, height)) {
                add("texture-size", place, std::format("{} is {}x{}, so InvSize should be {:g},{:g}. It is {:g},{:g}", texture.Path, width, height, 1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height),
                    texture.InvSize.x, texture.InvSize.y));
            } else if (texture.Width != width || texture.Height != height) {
                add("texture-header-size", place, std::format("{} is {}x{}, Width / Height say {}x{}", texture.Path, width, height, texture.Width, texture.Height));
            }
        }
    }

    void check_texture_rects() {
        std::unordered_map<u32, const GUITexture*> textures;
        for (const auto& texture : m_file.textures()) {
            textures.emplace(texture.ID, &texture);
        }

        const auto check = [&](const vector4& rect, u32 texture_id, const std::string& place) {
            const auto it = textures.find(texture_id);
            if (it == textures.end() || it->second->Path == PLACEHOLDER_TEXTURE || !is_finite(rect)) {
                return true;
            }

            // The rects are in pixels of the file, that is 1 / InvSize. Up to 8 pixels more are common, they keep the border soft
            const auto& texture = *it->second;
            const float width = texture.InvSize.x > 0.0f ? 1.0f / texture.InvSize.x : texture.Width;
            const float height = texture.InvSize.y > 0.0f ? 1.0f / texture.InvSize.y : texture.Height;
            constexpr float tolerance = 8.5f;
            if (std::min(rect.x, rect.z) >= -tolerance && std::max(rect.x, rect.z) <= width + tolerance && std::min(rect.y, rect.w) >= -tolerance && std::max(rect.y, rect.w) <= height + tolerance) {
                return true;
            }

            add("texture-rect", place, std::format("mTextureRect is ({:g}, {:g}, {:g}, {:g}) (left, top, right, bottom), the texture {} has {:g}x{:g} pixels",
                rect.x, rect.y, rect.z, rect.w, quoted(texture.Path), width, height));
            return false;
        };

        const auto rect_of = [](const GUIInitParam* param) { return param && param->Type == ParamType::VECTOR ? param : nullptr; };
        for (const auto& anim : m_file.animations()) {
            for (const auto i : objects_of(anim)) {
                const auto& object = m_file.objects()[i];
                const auto* own_texture = find_init_param_of(m_file, object, "Texture");
                if (!own_texture) {
                    continue;
                }

                if (const auto* rect = rect_of(find_init_param_of(m_file, object, "mTextureRect"))) {
                    check(rect->ValueVector, own_texture->Value32, at("object", i) + ".mTextureRect");
                }

                for (const auto s : object_sequences_of(anim, object)) {
                    const auto& sequence = m_file.object_sequences()[s];
                    const auto params = params_of(m_file, sequence);
                    if (std::ranges::any_of(params, [](const GUIParam& p) { return p.Name == "Texture"; })) {
                        continue; // which rect belongs to which texture depends on the frame
                    }

                    const auto* sequence_texture = find_init_param_of(m_file, sequence, "Texture");
                    const auto texture_id = (sequence_texture ? sequence_texture : own_texture)->Value32;
                    if (const auto* rect = rect_of(find_init_param_of(m_file, sequence, "mTextureRect"))) {
                        check(rect->ValueVector, texture_id, at("objseq", s) + ".mTextureRect");
                    }

                    for (const auto& param : params) {
                        const auto* values = std::get_if<std::vector<vector4>>(&param.Values);
                        if (param.Name != "mTextureRect" || !values) {
                            continue;
                        }

                        for (const auto& value : *values) {
                            if (!check(value, texture_id, param_place(param))) {
                                break;
                            }
                        }
                    }
                }
            }
        }
    }

    void check_resources() {
        for (size_t i = 0; i < m_file.resources().size(); ++i) {
            const auto& resource = m_file.resources()[i];
            const auto place = at("resource", i);
            check_path(resource.Path, place);
            if (!m_has_directories) {
                continue;
            }

            const auto path = find_file(resource.Path, ".gui");
            if (path.empty()) {
                add("resource-file-missing", place, std::format("There is no {}.gui in the directories given with --native / --chunk", resource.Path));
                continue;
            }

            const auto& entry = m_external.get(path);
            if (!entry.File) {
                add("resource-file-broken", place, std::format("{} can't be read, validate it for details", path.generic_string()));
                continue;
            }

            m_resource_files.emplace(static_cast<s32>(resource.ID), &entry);
            m_entry_of.emplace(entry.File.get(), &entry);
        }

        for (size_t i = 0; i < m_file.general_resources().size(); ++i) {
            const auto& resource = m_file.general_resources()[i];
            check_path(resource.Path, at("generalresource", i));
            if (m_has_directories && resource.Type == ObjectType::rEffectAsset && find_file(resource.Path, ".efx").empty()) {
                add("effect-file-missing", at("generalresource", i), std::format("There is no {}.efx in the directories given with --native / --chunk", resource.Path));
            }
        }

        for (size_t i = 0; i < m_file.font_filters().size(); ++i) {
            if (const auto gradation = std::dynamic_pointer_cast<GUIFontFilterGradationOverlay>(m_file.font_filters()[i])) {
                check_path(gradation->Name, at("fontfilter", i));
                if (m_has_directories && find_file(gradation->Name, ".tex").empty()) {
                    add("texture-file-missing", at("fontfilter", i), std::format("There is no {}.tex in the directories given with --native / --chunk", gradation->Name));
                }
            }
        }

        if (!m_has_directories && !(m_file.textures().empty() && m_file.resources().empty() && m_file.general_resources().empty())) {
            add("not-checked", "file", "Textures, resources and the animations of other files weren't looked for: give their directories with --chunk / --native");
        }
    }

    // -----------------------------------------------------------------------------------------------------------------
    // References
    // -----------------------------------------------------------------------------------------------------------------

    struct FoundAnimation {
        const GUIFile* File = nullptr;
        const GUIAnimation* Animation = nullptr;
    };

    // The file is null if it isn't known (no directories, or a problem that is reported elsewhere)
    [[nodiscard]] FoundAnimation find_animation_of(const AnimationReference& reference) const {
        FoundAnimation found;
        if (reference.ResourceId == -1) {
            found.File = &m_file;
        } else if (const auto it = m_resource_files.find(reference.ResourceId); it != m_resource_files.end()) {
            found.File = it->second->File.get();
        }

        if (found.File && reference.AnimationId != -1) {
            const auto it = std::ranges::find(found.File->animations(), static_cast<u32>(reference.AnimationId), &GUIAnimation::ID);
            found.Animation = it == found.File->animations().end() ? nullptr : &*it;
        }

        return found;
    }

    [[nodiscard]] std::string external_name(const AnimationReference& reference) const {
        for (const auto& resource : m_file.resources()) {
            if (static_cast<s32>(resource.ID) == reference.ResourceId) {
                return " of " + resource.Path + ".gui";
            }
        }

        return "";
    }

    // The entries first to first + count of a table, as far as they exist
    template<class T>
    static std::set<u32> ids_of(const std::vector<T>& table, size_t first, size_t count) {
        std::set<u32> ids;
        for (size_t i = first; i < std::min(first + count, table.size()); ++i) {
            ids.insert(table[i].ID);
        }

        return ids;
    }

    void check_reference(const GUIReference& r) {
        using Kind = GUIReference::Kind;

        const auto check_table = [&](const std::set<u32>& ids, std::string_view code, const std::string& what) {
            if (!ids.contains(static_cast<u32>(r.Id))) {
                add(r.Tolerated ? "reference-dangling" : code, r.Place, std::format("{} is {}, there is no {} with that ID. -1 is none, there are: {}", r.Param, r.Id, what, some_ids(ids)));
            }
        };

        const auto found = r.Target == Kind::Animation || r.Target == Kind::Sequence || r.Target == Kind::Object ? find_animation_of(r.Owner) : FoundAnimation{};
        const auto animation_name = [&] { return found.Animation ? "in the animation " + quoted(found.Animation->Name) + external_name(r.Owner) : ""; };

        switch (r.Target) {
        case Kind::Texture:
            check_table(m_texture_ids, "texture-missing", "texture");
            break;
        case Kind::Resource:
            check_table(m_resource_ids, "resource-missing", "GUI resource");
            break;
        case Kind::GeneralResource:
            check_table(m_general_resource_ids, "general-resource-missing", "general resource");
            break;
        case Kind::Instance:
            check_table(m_instance_ids, "instance-missing", "instance");
            break;
        case Kind::FontFilter: {
            static const std::set<s64> common = { 1, 2, 3, 4, 5, 6, 8, 9, 10 }; // ui/font/common_filter_world.gui
            if (!m_font_filter_ids.contains(static_cast<u32>(r.Id)) && !common.contains(r.Id - COMMON_FONT_FILTER)) {
                add("font-filter-missing", r.Place, std::format("{} is {}, there is no font filter with that ID. -1 is none, the file has: {}. The common filters are {} + 1 to 6, 8, 9, 10",
                    r.Param, r.Id, some_ids(m_font_filter_ids), COMMON_FONT_FILTER));
            }
            break;
        }
        case Kind::Animation:
            if (found.File) {
                check_table(ids_of(found.File->animations(), 0, found.File->animations().size()), r.Owner.ResourceId != -1 ? "external-animation-missing" : "animation-missing",
                    "animation" + external_name(r.Owner));
            }
            break;
        case Kind::Sequence:
            if (found.Animation) {
                check_table(ids_of(found.File->sequences(), found.Animation->SequenceIndex, found.Animation->SequenceNum), "sequence-missing", "sequence " + animation_name());
            }
            break;
        case Kind::Object:
            if (found.Animation) {
                check_table(ids_of(found.File->objects(), found.Animation->RootObjectIndex, found.Animation->ObjectNum), "object-missing", "object " + animation_name());
            }
            break;
        }
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Child animations that contain themselves, also by way of other files
    // -----------------------------------------------------------------------------------------------------------------

    using Node = std::pair<const GUIFile*, u32>; // file, animation ID

    // Depth first, without recursion: a broken file can have long chains
    void check_cycles() {
        struct Step {
            Node Animation;
            size_t Object; // of this file, the one that leads there
            std::vector<std::pair<Node, size_t>> Children;
            size_t Next = 0;
        };

        std::set<Node> open, done;
        std::vector<Step> path;
        const auto enter = [&](const Node& node, size_t object) {
            open.insert(node);
            path.push_back({ node, object, children_of(node, object) });
        };

        for (const auto& anim : m_file.animations()) {
            if (const Node node{ &m_file, anim.ID }; !done.contains(node)) {
                enter(node, anim.RootObjectIndex);
            }

            while (!path.empty()) {
                auto& step = path.back();
                if (step.Next == step.Children.size()) {
                    open.erase(step.Animation);
                    done.insert(step.Animation);
                    path.pop_back();
                    continue;
                }

                const auto [child, object] = step.Children[step.Next++];
                if (open.contains(child)) {
                    std::string names;
                    for (auto it = std::ranges::find(path, child, &Step::Animation); it != path.end(); ++it) {
                        names += std::to_string(it->Animation.second) + " -> ";
                    }

                    add("animation-cycle", at("object", object), std::format("The child animations contain each other without end, animation IDs: {}{}", names, child.second));
                } else if (!done.contains(child)) {
                    enter(child, object);
                }
            }
        }
    }

    // The animations played inside of an animation, with the object of this file that is responsible
    [[nodiscard]] std::vector<std::pair<Node, size_t>> children_of(const Node& node, size_t object_index) {
        std::vector<std::pair<Node, size_t>> result;

        if (node.first == &m_file) {
            const auto anim = std::ranges::find(m_file.animations(), node.second, &GUIAnimation::ID);
            for (const auto i : objects_of(*anim)) {
                const auto& object = m_file.objects()[i];
                if (object.Type == ObjectType::cGUIObjChildAnimationRoot && object.ExtendDataOffset != -1) {
                    const auto& data = object.ExtendData.ChildAnimationRoot;
                    if (const auto found = find_animation_of({ data.GUIResourceId, data.AnimationId }); found.Animation) {
                        result.push_back({ { found.File, found.Animation->ID }, i });
                    }
                }
            }

            return result;
        }

        // Of another file, it has its own resources
        const auto* entry = m_entry_of.at(node.first);
        const auto it = entry->ChildAnimations.find(node.second);
        if (it == entry->ChildAnimations.end()) {
            return result;
        }

        for (const auto& child : it->second) {
            const auto* target = entry;
            if (child.ResourceId != -1) {
                const auto resource = std::ranges::find(node.first->resources(), static_cast<u32>(child.ResourceId), &GUIResource::ID);
                const auto path = resource == node.first->resources().end() ? std::filesystem::path{} : find_file(resource->Path, ".gui");
                target = path.empty() ? nullptr : &m_external.get(path);
            }

            if (target && target->File) {
                m_entry_of.emplace(target->File.get(), target);
                result.push_back({ { target->File.get(), static_cast<u32>(child.AnimationId) }, object_index });
            }
        }

        return result;
    }

    const GUIFile& m_file;
    const Settings& m_settings;
    ExternalFiles& m_external;
    ProblemList& m_problems;
    bool m_has_directories;

    std::set<u32> m_instance_ids, m_texture_ids, m_resource_ids, m_general_resource_ids, m_font_filter_ids;
    std::map<u32, size_t> m_instances;                                      // ID -> index
    std::set<u32> m_process_flows;                                          // IDs of the PROCESS flows
    std::set<std::pair<u32, u32>> m_animated_in_flow;                       // flow ID, instance ID
    std::set<const GUIParam*> m_flow_params;                                // the params that belong to flow processes
    std::map<s32, const ExternalFiles::Entry*> m_resource_files;            // resource ID -> file, the ones that can be read
    std::map<const GUIFile*, const ExternalFiles::Entry*> m_entry_of;       // all other files that came up
};

} // namespace

void require_loadable(std::span<const u8> bytes, const std::filesystem::path& path) {
    ProblemList problems;
    check_layout(bytes, problems);
    throw_first_error(problems, path, [](const Problem&) { return true; });
}

void require_sane_indices(const GUIFile& file, const std::filesystem::path& path) {
    const Settings settings(false);
    ExternalFiles external;
    ProblemList problems;
    ContentChecker(file, settings, external, problems).run_unsafe_only();
    throw_first_error(problems, path, [](const Problem& p) {
        return p.Kind->Code == "index-out-of-range" || p.Kind->Code == "object-tree" || p.Kind->Code == "instance-tree";
    });
}

void check_content(const GUIFile& file, const Settings& settings, ExternalFiles& external, ProblemList& problems) {
    ContentChecker(file, settings, external, problems).run();
}

} // namespace cli
