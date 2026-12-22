#include "pch.h"
#include "Commands.h"
#include "References.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>

namespace cli {

namespace {

constexpr u32 NONE = 0xFFFFFFFF;

// ---------------------------------------------------------------------------------------------------------------------
// Are two entries equal, apart from their ID?
// ---------------------------------------------------------------------------------------------------------------------

template<class T>
bool same_bytes(const T& a, const T& b) {
    return std::memcmp(&a, &b, sizeof(T)) == 0;
}

// Colors are divided by 255 when they are read and multiplied again when they are written, that isn't exact.
// Vectors aren't compared bit by bit: saving with shared values can turn 0 into -0, the two count as the same value there
bool same_vector(const vector4& a, const vector4& b, bool color) {
    const auto near_to = [color](float x, float y) {
        return x == y || same_bytes(x, y) || (color && std::abs(x - y) <= 1e-5f * std::max(std::abs(x), std::abs(y)));
    };

    return near_to(a.x, b.x) && near_to(a.y, b.y) && near_to(a.z, b.z) && near_to(a.w, b.w);
}

// The name doesn't count, files have textures that differ in nothing else
bool same_texture(const GUITexture& a, const GUITexture& b) {
    return a.Path == b.Path && a.Meta.Raw == b.Meta.Raw && a.Left == b.Left && a.Top == b.Top && a.Width == b.Width &&
        a.Height == b.Height && same_bytes(a.Clamp, b.Clamp) && same_bytes(a.InvSize, b.InvSize);
}

bool same_resource(const GUIResource& a, const GUIResource& b) {
    return a.Path == b.Path;
}

bool same_general_resource(const GUIGeneralResource& a, const GUIGeneralResource& b) {
    return a.Path == b.Path && a.Type == b.Type;
}

constexpr auto EMPTY_FONT_FILTER = static_cast<ObjectType>(0); // 4 files have one, there is only its ID

bool same_font_filter(const std::shared_ptr<GUIFontFilter>& pa, const std::shared_ptr<GUIFontFilter>& pb) {
    if (!pa || !pb || pa->Type != pb->Type) {
        return false;
    }

    switch (pa->Type) {
    case ObjectType::cGUIFontFilterDistanceField: {
        const auto& a = static_cast<const GUIFontFilterDistanceField&>(*pa);
        const auto& b = static_cast<const GUIFontFilterDistanceField&>(*pb);
        return a.ParamNum == b.ParamNum && same_bytes(a.Params, b.Params) && a.Offset == b.Offset && a.OffsetAngle == b.OffsetAngle && a.Blending == b.Blending;
    }
    case ObjectType::cGUIFontFilterGradationOverlay: {
        const auto& a = static_cast<const GUIFontFilterGradationOverlay&>(*pa);
        const auto& b = static_cast<const GUIFontFilterGradationOverlay&>(*pb);
        return a.TextureIndex == b.TextureIndex && a.Name == b.Name;
    }
    case ObjectType::cGUIFontFilterBorder: {
        const auto& a = static_cast<const GUIFontFilterBorder&>(*pa);
        const auto& b = static_cast<const GUIFontFilterBorder&>(*pb);
        return a.BorderType == b.BorderType && a.Distance == b.Distance && a.Color == b.Color;
    }
    case ObjectType::cGUIFontFilterShadow: {
        const auto& a = static_cast<const GUIFontFilterShadow&>(*pa);
        const auto& b = static_cast<const GUIFontFilterShadow&>(*pb);
        return a.Distance == b.Distance && a.Rotation == b.Rotation && a.Color == b.Color;
    }
    case EMPTY_FONT_FILTER:
        return true;
    default:
        return false; // of a type the reader doesn't know, there is no telling
    }
}

// The filters are shared pointers, a copy with another ID has to be an object of its own
std::shared_ptr<GUIFontFilter> clone_font_filter(const GUIFontFilter& filter) {
    switch (filter.Type) {
    case ObjectType::cGUIFontFilterDistanceField:
        return std::make_shared<GUIFontFilterDistanceField>(static_cast<const GUIFontFilterDistanceField&>(filter));
    case ObjectType::cGUIFontFilterGradationOverlay:
        return std::make_shared<GUIFontFilterGradationOverlay>(static_cast<const GUIFontFilterGradationOverlay&>(filter));
    case ObjectType::cGUIFontFilterBorder:
        return std::make_shared<GUIFontFilterBorder>(static_cast<const GUIFontFilterBorder&>(filter));
    case ObjectType::cGUIFontFilterShadow:
        return std::make_shared<GUIFontFilterShadow>(static_cast<const GUIFontFilterShadow&>(filter));
    case EMPTY_FONT_FILTER:
        return std::make_shared<GUIFontFilter>(filter);
    default:
        return nullptr;
    }
}

// The Use flag follows from the object sequences, it needs no comparison
bool same_init_param(const GUIInitParam& a, const GUIInitParam& b) {
    if (a.Type != b.Type || a.Name != b.Name) {
        return false;
    }

    switch (a.Type) {
    case ParamType::BOOL: return a.Value8 == b.Value8;
    case ParamType::VECTOR: return same_vector(a.ValueVector, b.ValueVector, a.IsColorParam);
    case ParamType::STRING: return a.ValueString == b.ValueString;
    default: return a.Value32 == b.Value32;
    }
}

bool same_param(const GUIParamData& a, const GUIParamData& b) {
    if (a.Param.Type != b.Param.Type || a.Param.Name != b.Param.Name || a.Param.Values.index() != b.Param.Values.index() || a.Keys.size() != b.Keys.size()) {
        return false;
    }

    const bool same_values = std::visit([&]<class T>(const std::vector<T>& values) {
        const auto& others = std::get<std::vector<T>>(b.Param.Values);
        return std::ranges::equal(values, others, [&](const T& x, const T& y) {
            if constexpr (std::is_same_v<T, vector4>) {
                return same_vector(x, y, a.Param.IsColorParam);
            } else {
                return x == y;
            }
        });
    }, a.Param.Values);

    return same_values && std::ranges::equal(a.Keys, b.Keys, [](const GUIKey& x, const GUIKey& y) {
        if (x.Data.Full != y.Data.Full) {
            return false;
        }

        const auto mode = x.Data.Named.Mode;
        return (mode != KeyMode::HERMITE_0 && mode != KeyMode::HERMITE2) || same_bytes(x.Curve, y.Curve);
    });
}

// Without the children and the values that are references
bool same_object(const GUIObjectData& a, const GUIObjectData& b, bool compare_name) {
    if (a.Object.ID != b.Object.ID || a.Object.Type != b.Object.Type || (compare_name && a.Object.Name != b.Object.Name) ||
        a.Children.size() != b.Children.size()) {
        return false;
    }

    if (a.Object.Type == ObjectType::cGUIObjTextureSet) {
        const auto& x = a.Object.ExtendData;
        const auto& y = b.Object.ExtendData;
        if (x.TextureSet.DataNum != y.TextureSet.DataNum || !same_bytes(x.TextureSet.Data, y.TextureSet.Data) || !std::ranges::equal(x.UVs, y.UVs, same_bytes<rectf>)) {
            return false;
        }
    }

    return std::ranges::equal(a.InitParams, b.InitParams, same_init_param) &&
        std::ranges::equal(a.Vertices, b.Vertices, same_bytes<GUIVertex>) &&
        std::ranges::equal(a.Sequences, b.Sequences, [](const GUIObjectSequenceData& x, const GUIObjectSequenceData& y) {
            return x.Sequence.Attr == y.Sequence.Attr && x.Sequence.LoopStart == y.Sequence.LoopStart && x.Sequence.FrameCount == y.Sequence.FrameCount &&
                std::ranges::equal(x.InitParams, y.InitParams, same_init_param) && std::ranges::equal(x.Params, y.Params, same_param);
        });
}

// ---------------------------------------------------------------------------------------------------------------------
// Names and IDs
// ---------------------------------------------------------------------------------------------------------------------

// Animations and instances have unique names in every file of the game, objects in their animation (all but 3)
std::string unique_name(const std::set<std::string>& used, const std::string& wanted) {
    auto name = wanted;
    for (u32 i = 2; used.contains(name); ++i) {
        name = wanted + "_" + std::to_string(i);
    }

    return name;
}

// `name` or what unique_name() could have made of it
bool is_name_of(const std::string& candidate, const std::string& name) {
    if (!candidate.starts_with(name)) {
        return false;
    }

    const auto rest = std::string_view(candidate).substr(name.size());
    return rest.empty() || (rest.size() > 1 && rest[0] == '_' && std::ranges::all_of(rest.substr(1), [](unsigned char c) { return std::isdigit(c) != 0; }));
}

template<class T>
std::set<std::string> names_of(const std::vector<T>& table) {
    std::set<std::string> names;
    for (const auto& entry : table) {
        names.insert(entry.Name);
    }

    return names;
}

// Keeps the ID if it is free
u32 pick_id(const std::set<u32>& used, u32 wanted) {
    return wanted != 0 && wanted != NONE && !used.contains(wanted) ? wanted : (used.empty() ? 1 : *used.rbegin() + 1);
}

void for_each_object(GUIObjectData& data, const std::function<void(GUIObjectData&)>& function) {
    function(data);
    for (auto& child : data.Children) {
        for_each_object(child, function);
    }
}

void for_each_instance(GUIInstanceData& data, const std::function<void(GUIInstanceData&)>& function) {
    function(data);
    for (auto& child : data.Children) {
        for_each_instance(child, function);
    }
}

bool has_content(const GUIObjectSequenceData& sequence) {
    return !sequence.InitParams.empty() || !sequence.Params.empty();
}

bool is_process(const GUIFile& file, const GUIFlow& flow) {
    return flow.Type == FlowType::PROCESS && flow.FlowProcessIndex < file.flow_processes().size();
}

const GUIFlow* find_process_flow(const GUIFile& file, const std::string& name) {
    const auto it = std::ranges::find_if(file.flows(), [&](const GUIFlow& f) { return is_process(file, f) && f.Name == name; });
    return it == file.flows().end() ? nullptr : &*it;
}

// ---------------------------------------------------------------------------------------------------------------------
// The parts to copy
// ---------------------------------------------------------------------------------------------------------------------

enum class PartKind { Animation, Object, Instance };

struct Part {
    std::string Text;
    PartKind Kind;
    u32 Index; // position in the source file
};

u32 parse_index(const std::string& text, size_t size, const std::string& context, const char* what) {
    if (text.empty() || text.size() > 9 || !std::ranges::all_of(text, [](unsigned char c) { return std::isdigit(c) != 0; })) {
        throw std::runtime_error(context + ": '" + text + "' is not an index");
    }

    const auto index = static_cast<u32>(std::stoul(text));
    if (index >= size) {
        throw std::runtime_error(context + ": there is no " + what + " " + text + ", the file has " + std::to_string(size));
    }

    return index;
}

Part parse_part(const GUIFile& file, const std::string& text) {
    const auto colon = text.find(':');
    const auto kind = text.substr(0, colon);
    if (colon == std::string::npos || (kind != "object" && kind != "animation" && kind != "instance")) {
        throw std::runtime_error("Invalid part '" + text + "', expected object:<index>, animation:<id or name> or instance:<index or name>");
    }

    const auto value = text.substr(colon + 1);
    if (kind == "animation") {
        return { text, PartKind::Animation, find_animation(file, value).Index };
    }

    if (kind == "instance") {
        return { text, PartKind::Instance, find_instance(file, value).Index };
    }

    const auto index = parse_index(value, file.objects().size(), text, "object");
    if (file.objects()[index].Type == ObjectType::cGUIObjRoot) {
        throw std::runtime_error(text + " is the root of an animation, copy the animation (animation:<id or name>) or the objects below it");
    }

    return { text, PartKind::Object, index };
}

struct CopyOptions {
    std::optional<u32> Parent;
    std::optional<u32> Before;
    std::string Name;
    bool Animations = true;     // copy referenced animations
    bool AddSequences = false;  // add missing sequences to the animation an object goes into
    bool AddFlows = false;      // add missing flows that animate a copied instance
    bool SameFile = false;
};

// ---------------------------------------------------------------------------------------------------------------------
// Copier
//
// Copies parts of one file into another one, together with everything they refer to. The order matters: the references of a
// tree are translated in the self contained copy, which first adds what they refer to, then the tree is added. References
// between instances come last, when the IDs of all new instances are known.
// ---------------------------------------------------------------------------------------------------------------------

class Copier {
public:
    Copier(GUIFile& source, GUIFile& target, CopyOptions options)
        : m_source(source), m_target(target), m_options(std::move(options)) {}

    void copy(const std::vector<Part>& parts);
    [[nodiscard]] json result() const;

private:
    struct Created {
        json Info;      // everything but the index
        PartKind Kind;
        u32 Index = 0;  // in the target, kept up to date
    };

    using IdMap = std::map<u32, u32>;
    using AnimationPairs = std::set<std::pair<u32, u32>>; // positions in source and target

    void warn(const std::string& message) {
        if (std::ranges::find(m_warnings, message) == m_warnings.end()) {
            m_warnings.push_back(message);
        }
    }

    template<class T, class Same, class Describe>
    u32 map_entry(ReferenceKind kind, u32 id, IdMap& ids, const std::vector<T>& from, std::vector<T>& to, Same&& same, Describe&& describe);
    u32 map_font_filter(u32 id);
    u32 map_reference(const Reference& reference);
    u32 map_animation(u32 id);
    void translate(const std::vector<Reference>& references, const std::string& owner);

    [[nodiscard]] s32 find_identical_animation(u32 source_index);
    [[nodiscard]] bool same_animation(u32 source_index, u32 target_index, AnimationPairs& assumed);
    [[nodiscard]] bool same_reference(const Reference& source, const Reference& target, AnimationPairs& assumed);

    json create_animation(u32 source_index, u32 id);
    Created copy_object(const Part& part);
    Created copy_instance(const Part& part);
    std::vector<GUISequence> sequences_of(const GUIFile& file, u32 animation) const;
    void add_sequences(const Part& part);
    json match_sequences(GUIObjectData& data, u32 source_animation, u32 target_animation);
    void add_flows(const GUIInstanceData& data);
    void link_flows();
    void translate_flows(GUIInstanceData& data, const std::map<u32, bool>& parent_runs, std::map<std::string, u32>& dropped);
    void link_instances();
    void check_nesting(u32 target_animation) const;
    void check_references();

    GUIFile& m_source;
    GUIFile& m_target;
    CopyOptions m_options;

    IdMap m_textures;
    IdMap m_resources;
    IdMap m_general_resources;
    IdMap m_font_filters;
    IdMap m_animations;
    IdMap m_instances;

    std::set<u32> m_requested_animations;       // source IDs, these are copied even if there is an identical one
    std::set<u32> m_reserved_animation_ids;     // target IDs of animations that are being copied
    std::map<u32, json> m_animation_info;       // source ID -> description of the copy
    AnimationPairs m_different;                 // animations that were compared already
    std::set<std::pair<ReferenceKind, u32>> m_dangling; // kept although they refer to nothing (sensible), reported already

    std::vector<Created> m_parts;
    std::vector<std::pair<u32, u32>> m_new_objects;     // position and number in the target
    std::vector<u32> m_new_animations;                  // positions in the target
    std::vector<u32> m_new_instances;                   // positions in the target
    std::set<u32> m_new_flows;                          // positions of their flow processes in the target
    std::map<u32, json> m_added_sequences;              // position of the object in the source -> what --add-sequences added for it
    json m_created = json::array();
    json m_reused = json::array();
    json m_changed_flows = json::array();
    std::vector<std::string> m_warnings;
};

// --- textures, resources, font filters

template<class T, class Same, class Describe>
u32 Copier::map_entry(ReferenceKind kind, u32 id, IdMap& ids, const std::vector<T>& from, std::vector<T>& to, Same&& same, Describe&& describe) {
    if (const auto it = ids.find(id); it != ids.end()) {
        return it->second;
    }

    const auto& entry = from[find_id(from, id)];

    // An equal one, best with the same name / ID as well
    const T* match = nullptr;
    int match_score = -1;
    std::set<u32> used;
    for (const auto& candidate : to) {
        used.insert(candidate.ID);
        if (same(entry, candidate)) {
            int score = candidate.ID == id;
            if constexpr (requires { entry.Name; }) {
                score += 2 * (candidate.Name == entry.Name);
            }

            if (score > match_score) {
                match = &candidate;
                match_score = score;
            }
        }
    }

    const auto info = [&](const T& e) {
        json j = { { "kind", to_string(kind) }, { "index", &e - to.data() }, { "id", e.ID }, { "oldId", id } };
        describe(j, e);
        return j;
    };

    if (match) {
        m_reused.push_back(info(*match));
        return ids[id] = match->ID;
    }

    auto copy = entry;
    copy.ID = pick_id(used, id);
    if constexpr (requires { copy.Name; }) {
        copy.Name = unique_name(names_of(to), entry.Name);
    }

    to.push_back(std::move(copy));
    auto created = info(to.back());
    if constexpr (requires { entry.Name; }) {
        if (to.back().Name != entry.Name) {
            created["oldName"] = entry.Name;
        }
    }

    m_created.push_back(std::move(created));
    return ids[id] = to.back().ID;
}

u32 Copier::map_font_filter(u32 id) {
    if (const auto it = m_font_filters.find(id); it != m_font_filters.end()) {
        return it->second;
    }

    auto& to = m_target.font_filters();
    const auto entry = m_source.font_filters()[find_id(m_source.font_filters(), id)];

    std::set<u32> used;
    for (const auto& filter : to) {
        if (filter) {
            used.insert(filter->ID);
        }
    }

    const auto info = [&](size_t index) {
        return json{ { "kind", to_string(ReferenceKind::FontFilter) }, { "index", index }, { "id", to[index]->ID }, { "oldId", id }, { "type", enum_to_string(entry->Type) } };
    };

    auto match = std::ranges::find_if(to, [&](const auto& f) { return same_font_filter(entry, f) && f->ID == id; });
    if (match == to.end()) {
        match = std::ranges::find_if(to, [&](const auto& f) { return same_font_filter(entry, f); });
    }

    if (match != to.end()) {
        m_reused.push_back(info(match - to.begin()));
        return m_font_filters[id] = (*match)->ID;
    }

    auto copy = clone_font_filter(*entry);
    if (!copy) {
        warn("Font filter " + std::to_string(id) + " has a type that isn't supported and can't be copied, the ID is kept");
        m_dangling.emplace(ReferenceKind::FontFilter, id);
        return m_font_filters[id] = id;
    }

    copy->ID = pick_id(used, id);
    to.push_back(std::move(copy));
    m_created.push_back(info(to.size() - 1));
    return m_font_filters[id] = to.back()->ID;
}

// The ID in the target for something that exists in the source
u32 Copier::map_reference(const Reference& reference) {
    const auto id = reference.id();
    switch (reference.Kind) {
    case ReferenceKind::Texture:
        return map_entry(reference.Kind, id, m_textures, m_source.textures(), m_target.textures(), same_texture,
            [](json& j, const GUITexture& t) { j["name"] = t.Name; j["path"] = t.Path; });
    case ReferenceKind::GuiResource:
        return map_entry(reference.Kind, id, m_resources, m_source.resources(), m_target.resources(), same_resource,
            [](json& j, const GUIResource& r) { j["path"] = r.Path; });
    case ReferenceKind::GeneralResource:
        return map_entry(reference.Kind, id, m_general_resources, m_source.general_resources(), m_target.general_resources(), same_general_resource,
            [](json& j, const GUIGeneralResource& r) { j["type"] = enum_to_string(r.Type); j["path"] = r.Path; });
    case ReferenceKind::FontFilter:
        return map_font_filter(id);
    case ReferenceKind::Animation:
        return map_animation(id);
    case ReferenceKind::Sequence:   // of an animation that comes along with its IDs
    case ReferenceKind::Object:
    case ReferenceKind::Instance:   // see link_instances()
        break;
    }

    return id;
}

void Copier::translate(const std::vector<Reference>& references, const std::string& owner) {
    for (const auto& reference : references) {
        switch (resolve(m_source, reference).State) {
        case ReferenceState::Found:
            reference.set(map_reference(reference));
            break;
        case ReferenceState::Missing:
            if (reference.Kind != ReferenceKind::Instance) {
                m_dangling.emplace(reference.Kind, reference.id());
                warn(owner + ": " + reference.Where + " is " + to_string(reference.Kind) + " " + std::to_string(reference.id()) +
                    ", which doesn't exist in the source file either. The value is kept");
            }

            break;
        default:
            break;
        }
    }
}

// --- animations

bool Copier::same_reference(const Reference& source, const Reference& target, AnimationPairs& assumed) {
    if (source.Kind != target.Kind) {
        return false;
    }

    const auto a = resolve(m_source, source);
    const auto b = resolve(m_target, target);
    if (a.State != b.State) {
        return false;
    }

    if (a.State == ReferenceState::Found) {
        switch (source.Kind) {
        case ReferenceKind::Texture: return same_texture(m_source.textures()[a.Index], m_target.textures()[b.Index]);
        case ReferenceKind::GuiResource: return same_resource(m_source.resources()[a.Index], m_target.resources()[b.Index]);
        case ReferenceKind::GeneralResource: return same_general_resource(m_source.general_resources()[a.Index], m_target.general_resources()[b.Index]);
        case ReferenceKind::FontFilter: return same_font_filter(m_source.font_filters()[a.Index], m_target.font_filters()[b.Index]);
        case ReferenceKind::Animation: return same_animation(a.Index, b.Index, assumed);
        default: break;
        }
    }

    return source.id() == target.id();
}

// `assumed` are the pairs that are being compared further up, they are equal unless something else differs
bool Copier::same_animation(u32 source_index, u32 target_index, AnimationPairs& assumed) {
    const auto pair = std::pair(source_index, target_index);
    if (assumed.contains(pair)) {
        return true;
    }

    const auto& a = m_source.animations()[source_index];
    const auto& b = m_target.animations()[target_index];
    if (m_different.contains(pair) || a.ObjectNum != b.ObjectNum || a.SequenceNum != b.SequenceNum || !is_name_of(b.Name, a.Name)) {
        return false;
    }

    assumed.insert(pair);

    auto x = m_source.extract_animation(source_index);
    auto y = m_target.extract_animation(target_index);

    const std::function<bool(GUIObjectData&, GUIObjectData&)> same_tree = [&](GUIObjectData& p, GUIObjectData& q) {
        const auto references = object_references(p);
        const auto others = object_references(q);
        if (!std::ranges::equal(references, others, [&](const Reference& r, const Reference& s) { return same_reference(r, s, assumed); })) {
            return false;
        }

        // What is left are the other values
        for (const auto& r : references) r.set(0);
        for (const auto& r : others) r.set(0);
        return same_object(p, q, &p != &x.Root) && std::ranges::equal(p.Children, q.Children, same_tree);
    };

    const bool same = std::ranges::equal(x.Sequences, y.Sequences, [](const GUISequence& s, const GUISequence& t) {
        return s.ID == t.ID && s.FrameCount == t.FrameCount && s.Name == t.Name;
    }) && same_tree(x.Root, y.Root);

    if (!same) {
        m_different.insert(pair);
    }

    return same;
}

s32 Copier::find_identical_animation(u32 source_index) {
    const auto& name = m_source.animations()[source_index].Name;
    for (const bool exact : { true, false }) {
        for (u32 i = 0; i < m_target.animations().size(); ++i) {
            if (AnimationPairs assumed; (m_target.animations()[i].Name == name) == exact && same_animation(source_index, i, assumed)) {
                return static_cast<s32>(i);
            }
        }
    }

    return -1;
}

u32 Copier::map_animation(u32 id) {
    if (const auto it = m_animations.find(id); it != m_animations.end()) {
        return it->second;
    }

    const auto source_index = static_cast<u32>(find_id(m_source.animations(), id));
    const auto& name = m_source.animations()[source_index].Name;
    const auto reuse = [&](const GUIAnimation& a) {
        m_reused.push_back({ { "kind", "animation" }, { "index", a.Index }, { "id", a.ID }, { "oldId", id }, { "name", a.Name } });
        return m_animations[id] = a.ID;
    };

    const bool requested = m_requested_animations.contains(id);
    if (!requested) {
        if (const auto identical = find_identical_animation(source_index); identical >= 0) {
            return reuse(m_target.animations()[identical]);
        }

        if (!m_options.Animations) {
            const auto it = std::ranges::find_if(m_target.animations(), [&](const GUIAnimation& a) { return a.Name == name; });
            if (it != m_target.animations().end()) {
                warn("Animation " + std::to_string(id) + " '" + name + "' wasn't copied (--no-animations), the target's animation with that name is used, which isn't identical");
                return reuse(*it);
            }

            const auto taken = find_id(m_target.animations(), id);
            warn("Animation " + std::to_string(id) + " '" + name + "' wasn't copied (--no-animations), the references to it are kept. In the target " +
                (taken < 0 ? "there is no animation with that ID" : "that ID is animation '" + m_target.animations()[taken].Name + "'"));
            m_dangling.emplace(ReferenceKind::Animation, id);
            return m_animations[id] = id;
        }
    } else if (const auto identical = find_identical_animation(source_index); identical >= 0) {
        const auto& a = m_target.animations()[identical];
        warn("Animation " + std::to_string(id) + " '" + name + "' is copied although the target has an identical one (" + std::to_string(a.ID) + " '" + a.Name + "')");
    }

    // The ID is known before the animation is added, so that animations can refer to each other
    std::set<u32> used = m_reserved_animation_ids;
    for (const auto& a : m_target.animations()) {
        used.insert(a.ID);
    }

    const auto new_id = pick_id(used, id);
    m_reserved_animation_ids.insert(new_id);
    m_animations[id] = new_id;

    auto info = create_animation(source_index, new_id);
    if (!requested) {
        m_created.push_back(info);
    }

    m_animation_info[id] = std::move(info);
    return new_id;
}

json Copier::create_animation(u32 source_index, u32 id) {
    auto data = m_source.extract_animation(source_index);
    const auto old_id = data.Animation.ID;
    const auto old_name = data.Animation.Name;

    for_each_object(data.Root, [&](GUIObjectData& object) {
        translate(object_references(object), "object '" + object.Object.Name + "' of animation '" + old_name + "'");
    });

    const bool named = !m_options.Name.empty() && m_requested_animations.contains(old_id);
    data.Animation.ID = id;
    data.Animation.Name = named ? m_options.Name : unique_name(names_of(m_target.animations()), old_name);
    data.Root.Object.Name = data.Animation.Name; // always the same in the files of the game

    const auto index = m_target.insert_animation_tree(data).Index;
    m_new_animations.push_back(index);

    const auto& animation = m_target.animations()[index];
    json info = { { "kind", "animation" }, { "index", index }, { "id", animation.ID }, { "oldId", old_id }, { "name", animation.Name } };
    if (animation.Name != old_name) {
        info["oldName"] = old_name;
    }

    info["objects"] = animation.ObjectNum;
    return info;
}

// --- objects

std::vector<GUISequence> Copier::sequences_of(const GUIFile& file, u32 animation) const {
    const auto& a = file.animations().at(animation);
    const auto first = file.sequences().begin() + a.SequenceIndex;
    return { first, first + a.SequenceNum };
}

// The sequences that animate the objects of the part and that the animation it goes into doesn't have
void Copier::add_sequences(const Part& part) {
    const auto source_animation = m_source.find_object_animation(part.Index);
    const auto target_animation = m_target.find_object_animation(m_options.Parent ? *m_options.Parent : *m_options.Before);
    if (source_animation < 0 || target_animation < 0) {
        return; // copy_object() reports it
    }

    auto data = m_source.extract_object(part.Index);
    const auto from = sequences_of(m_source, static_cast<u32>(source_animation));
    for (size_t i = 0; i < from.size(); ++i) {
        bool animated = false;
        for_each_object(data, [&](GUIObjectData& object) { animated |= has_content(object.Sequences.at(i)); });

        const auto to = sequences_of(m_target, static_cast<u32>(target_animation));
        if (!animated || std::ranges::find(to, from[i].Name, &GUISequence::Name) != to.end()) {
            continue;
        }

        auto sequence = from[i];
        std::set<u32> used;
        for (const auto& s : to) {
            used.insert(s.ID);
        }

        if (used.contains(sequence.ID)) {
            sequence.ID = std::max(1000000u, *used.rbegin() + 1); // the range of the animation's own sequences
        }

        m_target.add_animation_sequence(static_cast<u32>(target_animation), sequence);
        m_added_sequences[part.Index].push_back({ { "name", sequence.Name }, { "id", sequence.ID }, { "oldId", from[i].ID } });
    }
}

// Object sequences belong to the sequences of the animation by position. The IDs below 1000000 always have the same name, those
// from there on are numbered per animation, so the name tells which sequence is the same one.
json Copier::match_sequences(GUIObjectData& data, u32 source_animation, u32 target_animation) {
    const auto from = sequences_of(m_source, source_animation);
    const auto to = sequences_of(m_target, target_animation);
    const auto position = [](const std::vector<GUISequence>& sequences, const std::string& name) {
        return static_cast<size_t>(std::ranges::find(sequences, name, &GUISequence::Name) - sequences.begin());
    };

    json dropped = json::array();
    std::string dropped_names;
    for (size_t i = 0; i < from.size(); ++i) {
        if (position(to, from[i].Name) < to.size()) {
            continue;
        }

        u32 animated = 0;
        for_each_object(data, [&](GUIObjectData& object) { animated += has_content(object.Sequences.at(i)); });
        dropped.push_back({ { "name", from[i].Name }, { "oldId", from[i].ID }, { "animatedObjects", animated } });
        if (animated > 0) {
            dropped_names += (dropped_names.empty() ? "" : ", ") + from[i].Name;
        }
    }

    if (!dropped_names.empty()) {
        warn("Animation '" + m_target.animations()[target_animation].Name + "' doesn't have the sequences " + dropped_names +
            ", what they animate on the copied objects is dropped. --add-sequences adds them");
    }

    json matched = json::array();
    json empty = json::array();
    std::vector<size_t> positions; // in the source, per sequence of the target
    for (const auto& s : to) {
        const auto i = position(from, s.Name);
        positions.push_back(i);
        (i < from.size() ? matched : empty).push_back(s.Name);
    }

    for_each_object(data, [&](GUIObjectData& object) {
        std::vector<GUIObjectSequenceData> sequences;
        for (const auto i : positions) {
            sequences.push_back(i < from.size() ? object.Sequences.at(i) : GUIObjectSequenceData{});
        }

        object.Sequences = std::move(sequences);
    });

    return { { "matched", std::move(matched) }, { "dropped", std::move(dropped) }, { "empty", std::move(empty) } };
}

// An animation that plays itself, directly or through others, never ends. No file of the game has one.
void Copier::check_nesting(u32 target_animation) const {
    std::set<u32> visited;
    const std::function<void(u32)> visit = [&](u32 index) {
        const auto& animation = m_target.animations()[index];
        for (u32 i = 0; i < animation.ObjectNum; ++i) {
            const auto& object = m_target.objects().at(animation.RootObjectIndex + i);
            if (object.Type != ObjectType::cGUIObjChildAnimationRoot || object.ExtendDataOffset == -1 || object.ExtendData.ChildAnimationRoot.GUIResourceId != -1) {
                continue;
            }

            const auto child = find_id(m_target.animations(), static_cast<u32>(object.ExtendData.ChildAnimationRoot.AnimationId));
            if (child == static_cast<s32>(target_animation)) {
                throw std::runtime_error("The copied objects play animation '" + m_target.animations()[target_animation].Name + "', they can't be part of it");
            }

            if (child >= 0 && visited.insert(static_cast<u32>(child)).second) {
                visit(static_cast<u32>(child));
            }
        }
    };

    visit(target_animation);
}

Copier::Created Copier::copy_object(const Part& part) {
    const auto parent = m_options.Parent ? static_cast<s32>(*m_options.Parent) : m_target.find_parent_object(*m_options.Before);
    if (parent < 0) {
        throw std::runtime_error("Object " + std::to_string(*m_options.Before) + " has no parent, nothing can be next to it");
    }

    const auto source_animation = m_source.find_object_animation(part.Index);
    const auto target_animation = m_target.find_object_animation(static_cast<u32>(parent));
    if (source_animation < 0 || target_animation < 0) {
        throw std::runtime_error("The object to copy or its new parent doesn't belong to an animation (corrupt file?)");
    }

    auto data = m_source.extract_object(part.Index);
    const auto old_id = data.Object.ID;
    const auto old_name = data.Object.Name;

    auto sequences = match_sequences(data, static_cast<u32>(source_animation), static_cast<u32>(target_animation));
    if (const auto it = m_added_sequences.find(part.Index); it != m_added_sequences.end()) {
        sequences["added"] = it->second;
    }

    for_each_object(data, [&](GUIObjectData& object) {
        translate(object_references(object), "object '" + object.Object.Name + "'");
    });

    const auto& animation = m_target.animations()[target_animation];
    std::set<std::string> names;
    for (u32 i = 0; i < animation.ObjectNum; ++i) {
        names.insert(m_target.objects().at(animation.RootObjectIndex + i).Name);
    }

    if (!m_options.Name.empty()) {
        if (names.contains(m_options.Name)) {
            throw std::runtime_error("--name: animation '" + animation.Name + "' has an object '" + m_options.Name + "' already");
        }

        data.Object.Name = m_options.Name;
    }

    json renamed = json::array();
    for_each_object(data, [&](GUIObjectData& object) {
        if (auto name = unique_name(names, object.Object.Name); name != object.Object.Name) {
            renamed.push_back({ { "name", name }, { "oldName", object.Object.Name } });
            object.Object.Name = std::move(name);
        }

        names.insert(object.Object.Name);
    });

    const auto old_size = m_target.objects().size();
    const auto inserted = m_target.insert_object_tree(static_cast<u32>(parent), m_options.Before ? static_cast<s32>(*m_options.Before) : -1, data);
    const auto count = static_cast<u32>(m_target.objects().size() - old_size);
    m_different.clear(); // the animation isn't what it was

    // Everything behind it moved
    const auto shift = [&](u32& index) { index += index >= inserted.Index ? count : 0; };
    for (auto& p : m_parts) {
        if (p.Kind == PartKind::Object) shift(p.Index);
    }

    for (auto& [first, number] : m_new_objects) shift(first);
    if (m_options.Parent) shift(*m_options.Parent);
    if (m_options.Before) shift(*m_options.Before);

    m_new_objects.emplace_back(inserted.Index, count);
    check_nesting(static_cast<u32>(target_animation));

    json ids = json::object();
    for (const auto& [from, to] : inserted.Ids) {
        if (from != to) {
            ids[std::to_string(from)] = to;
        }
    }

    const auto& object = m_target.objects()[inserted.Index];
    json info = { { "id", object.ID }, { "oldId", old_id }, { "name", object.Name } };
    if (object.Name != old_name) {
        info["oldName"] = old_name;
    }

    info["animation"] = { { "id", m_target.animations()[target_animation].ID }, { "name", m_target.animations()[target_animation].Name } };
    info["objects"] = count;
    info["changedIds"] = std::move(ids);
    if (!renamed.empty()) {
        info["renamed"] = std::move(renamed);
    }

    info["sequences"] = std::move(sequences);
    return { std::move(info), PartKind::Object, inserted.Index };
}

// --- instances

// Adds the flows that animate the instances. What is in the target already runs in them as well, else it would disappear.
void Copier::add_flows(const GUIInstanceData& data) {
    for (const auto& [flow_id, param] : data.FlowParams) {
        const auto& flow = m_source.flows()[find_id(m_source.flows(), flow_id)];
        if (find_process_flow(m_target, flow.Name)) {
            continue;
        }

        auto process = m_source.flow_processes()[flow.FlowProcessIndex];
        if (process.FlowIndex != NONE) {
            warn("Flow '" + flow.Name + "' continues with another flow in the source (flowIndex " + std::to_string(process.FlowIndex) + "), the copy doesn't");
            process.FlowIndex = NONE;
        }

        const auto index = m_target.insert_process_flow(flow, process);
        const auto& added = m_target.flows()[index];
        m_new_flows.insert(added.FlowProcessIndex);
        m_created.push_back({ { "kind", "flow" }, { "index", index }, { "id", added.ID }, { "oldId", flow_id }, { "name", added.Name } });
    }

    for (const auto& child : data.Children) {
        add_flows(child);
    }
}

// The end of a flow can depend on an instance
void Copier::link_flows() {
    for (const auto index : m_new_flows) {
        auto& process = m_target.flow_processes()[index];
        if (process.EndCondition != EndConditionType::ANIMATION_END || process.EndConditionParam == NONE) {
            continue;
        }

        if (const auto it = m_instances.find(process.EndConditionParam); it != m_instances.end()) {
            process.EndConditionParam = it->second;
        } else if (!m_options.SameFile) {
            warn("A copied flow ends with the animation of instance " + std::to_string(process.EndConditionParam) + ", which wasn't copied. It ends with its own animation instead");
            process.EndCondition = EndConditionType::FLOW_ANIMATION_END;
            process.EndConditionParam = NONE;
        }
    }
}

// Flow IDs mean nothing in another file, the names do ("in", "main" and "out" in most of them). In flows that the source doesn't
// have the instance does what its parent does. In all files of the game an instance only runs in a flow if its parent does, and a
// flow only animates instances that run in it.
void Copier::translate_flows(GUIInstanceData& data, const std::map<u32, bool>& parent_runs, std::map<std::string, u32>& dropped) {
    std::map<u32, bool> execution;
    std::multimap<u32, GUIParamData> params;

    for (const auto& flow : m_target.flows()) {
        if (!is_process(m_target, flow)) {
            continue;
        }

        const auto parent = parent_runs.find(flow.ID);
        bool runs = parent == parent_runs.end() || parent->second;
        if (const auto from = find_process_flow(m_source, flow.Name)) {
            const auto value = data.FlowExecution.find(from->ID);
            runs = runs && (value == data.FlowExecution.end() || value->second);

            const auto [first, last] = data.FlowParams.equal_range(from->ID);
            for (auto it = first; runs && it != last; ++it) {
                params.emplace(flow.ID, it->second);
            }
        }

        execution[flow.ID] = runs;
    }

    for (const auto& [flow_id, param] : data.FlowParams) {
        const auto& name = m_source.flows()[find_id(m_source.flows(), flow_id)].Name;
        if (const auto target = find_process_flow(m_target, name); !target || !execution[target->ID]) {
            ++dropped[name];
        }
    }

    data.FlowExecution = std::move(execution);
    data.FlowParams = std::move(params);
    for (auto& child : data.Children) {
        translate_flows(child, data.FlowExecution, dropped);
    }
}

Copier::Created Copier::copy_instance(const Part& part) {
    s32 parent = -1;
    if (m_options.Parent) {
        parent = static_cast<s32>(*m_options.Parent);
    } else if (m_options.Before) {
        parent = m_target.find_parent_instance(*m_options.Before);
    }

    auto data = m_source.extract_instance(part.Index);
    const auto old_id = data.Instance.ID;
    const auto old_name = data.Instance.Name;

    for_each_instance(data, [&](GUIInstanceData& instance) {
        translate(instance_references(instance), "instance '" + instance.Instance.Name + "'");
    });

    std::map<std::string, u32> dropped;
    const auto parent_runs = parent < 0 ? std::map<u32, bool>{} : m_target.extract_instance(static_cast<u32>(parent), false).FlowExecution;
    translate_flows(data, parent_runs, dropped);
    if (!dropped.empty()) {
        std::string names;
        for (const auto& [name, count] : dropped) {
            names += (names.empty() ? "" : ", ") + name;
        }

        warn(part.Text + ": what the flows " + names + " animate is dropped, the target has no flow with that name (--add-flows adds them) or the parent instance doesn't run in it");
    }

    auto names = names_of(m_target.instances());
    if (!m_options.Name.empty()) {
        if (names.contains(m_options.Name)) {
            throw std::runtime_error("--name: the target has an instance '" + m_options.Name + "' already");
        }

        data.Instance.Name = m_options.Name;
    }

    json renamed = json::array();
    std::vector<u32> old_ids; // in the order the instances are added
    for_each_instance(data, [&](GUIInstanceData& instance) {
        old_ids.push_back(instance.Instance.ID);
        if (auto name = unique_name(names, instance.Instance.Name); name != instance.Instance.Name) {
            renamed.push_back({ { "name", name }, { "oldName", instance.Instance.Name } });
            instance.Instance.Name = std::move(name);
        }

        names.insert(instance.Instance.Name);
    });

    const auto inserted = m_target.insert_instance_tree(parent, m_options.Before ? static_cast<s32>(*m_options.Before) : -1, data);
    json ids = json::object();
    for (u32 i = 0; i < old_ids.size(); ++i) {
        const auto id = m_target.instances().at(inserted.Index + i).ID;
        m_new_instances.push_back(inserted.Index + i);
        m_instances[old_ids[i]] = id;
        if (id != old_ids[i]) {
            ids[std::to_string(old_ids[i])] = id;
        }
    }

    json inherited = json::array();
    for (const auto& flow : m_target.flows()) {
        if (is_process(m_target, flow) && !find_process_flow(m_source, flow.Name)) {
            inherited.push_back(flow.Name);
        }
    }

    const auto& instance = m_target.instances()[inserted.Index];
    json info = { { "id", instance.ID }, { "oldId", old_id }, { "name", instance.Name } };
    if (instance.Name != old_name) {
        info["oldName"] = old_name;
    }

    info["instances"] = old_ids.size();
    info["changedIds"] = std::move(ids);
    if (!renamed.empty()) {
        info["renamed"] = std::move(renamed);
    }

    json dropped_params = json::object();
    for (const auto& [name, count] : dropped) {
        dropped_params[name] = count;
    }

    info["flows"] = { { "droppedParams", std::move(dropped_params) }, { "asParent", std::move(inherited) } };
    return { std::move(info), PartKind::Instance, inserted.Index };
}

// References of the new instances to other instances
void Copier::link_instances() {
    for (const auto index : m_new_instances) {
        for (const auto& reference : instance_references(m_target, index)) {
            if (reference.Kind != ReferenceKind::Instance || reference.is_none()) {
                continue;
            }

            const auto id = reference.id();
            if (const auto it = m_instances.find(id); it != m_instances.end()) {
                reference.set(it->second);
                continue;
            }

            if (m_options.SameFile) {
                continue;
            }

            const auto owner = "instance '" + m_target.instances()[index].Name + "': " + reference.Where;
            const auto other = find_id(m_source.instances(), id);
            if (other < 0) {
                m_dangling.emplace(reference.Kind, id);
                warn(owner + " is instance " + std::to_string(id) + ", which doesn't exist in the source file either. The value is kept");
                continue;
            }

            // Not copied. The names are unique, so an instance with the same name and type is probably meant for the same thing.
            const auto& instance = m_source.instances()[other];
            const auto match = std::ranges::find_if(m_target.instances(), [&](const GUIInstance& i) { return i.Name == instance.Name && i.Type == instance.Type; });
            if (match != m_target.instances().end()) {
                reference.set(match->ID);

                json info = { { "kind", "instance" }, { "index", match->Index }, { "id", match->ID }, { "oldId", id }, { "name", match->Name } };
                if (std::ranges::find(m_reused, info) == m_reused.end()) {
                    m_reused.push_back(std::move(info));
                }

                continue;
            }

            // The ID is nobody's in the target, or that of an instance that has nothing to do with it
            reference.set(NONE);
            warn(owner + " is instance " + std::to_string(id) + " '" + instance.Name + "', which wasn't copied and has no counterpart in the target. It is set to -1 (none)");
        }

        if (m_options.SameFile) {
            continue;
        }

        // Objects of the animation that another instance plays (MsgNumObjID). An instance that was found by name can play a different one
        for (const auto& reference : instance_references(m_target, index)) {
            if (reference.Kind == ReferenceKind::Object && reference.InstanceId != -1 && resolve(m_target, reference).State == ReferenceState::Missing &&
                !std::ranges::any_of(m_instances, [&](const auto& ids) { return ids.second == static_cast<u32>(reference.InstanceId); })) {
                warn("instance '" + m_target.instances()[index].Name + "': " + reference.Where + " is object " + std::to_string(reference.id()) +
                    ", which the animation of instance " + std::to_string(reference.InstanceId) + " doesn't have in the target. It is set to -1 (none)");
                reference.set(NONE);
            }
        }
    }
}

// Everything that is new has to refer to something that exists
void Copier::check_references() {
    const auto check = [&](const std::vector<Reference>& references, const std::string& owner) {
        for (const auto& r : references) {
            if (resolve(m_target, r).State == ReferenceState::Missing && !m_dangling.contains({ r.Kind, r.id() })) {
                warn(owner + ": " + r.Where + " is " + to_string(r.Kind) + " " + std::to_string(r.id()) + ", which doesn't exist in the target");
            }
        }
    };

    const auto check_objects = [&](u32 first, u32 count) {
        for (auto i = first; i < first + count; ++i) {
            check(object_references(m_target, i), "object " + std::to_string(i) + " '" + m_target.objects()[i].Name + "'");
        }
    };

    for (const auto index : m_new_animations) {
        check_objects(m_target.animations()[index].RootObjectIndex, m_target.animations()[index].ObjectNum);
    }

    for (const auto& [first, count] : m_new_objects) {
        check_objects(first, count);
    }

    for (const auto index : m_new_instances) {
        auto data = m_target.extract_instance(index, false); // with what the flows animate
        check(instance_references(data), "instance " + std::to_string(index) + " '" + data.Instance.Name + "'");
    }
}

void Copier::copy(const std::vector<Part>& parts) {
    if (m_source.get_width() != m_target.get_width() || m_source.get_height() != m_target.get_height()) {
        warn("The files have different view sizes, " + std::to_string(m_source.get_width()) + "x" + std::to_string(m_source.get_height()) + " and " +
            std::to_string(m_target.get_width()) + "x" + std::to_string(m_target.get_height()));
    }

    std::vector<u32> flow_lengths;
    for (const auto& process : m_target.flow_processes()) {
        flow_lengths.push_back(process.TotalFrameCount);
    }

    // Animations first, the other parts then refer to these copies
    for (const auto& part : parts) {
        if (part.Kind == PartKind::Animation) {
            m_requested_animations.insert(m_source.animations()[part.Index].ID);
        }
    }

    if (!m_options.Name.empty() && !m_requested_animations.empty() && names_of(m_target.animations()).contains(m_options.Name)) {
        throw std::runtime_error("--name: the target has an animation '" + m_options.Name + "' already");
    }

    for (const auto id : m_requested_animations) {
        map_animation(id);
    }

    // Sequences before the first object, so that the objects keep what they have in those that another part needs.
    // Flows before the first instance, a new flow runs everything that is there
    for (const auto& part : parts) {
        if (part.Kind == PartKind::Object && m_options.AddSequences) {
            add_sequences(part);
        }

        if (part.Kind == PartKind::Instance && m_options.AddFlows) {
            add_flows(m_source.extract_instance(part.Index));
        }
    }

    for (const auto& part : parts) {
        switch (part.Kind) {
        case PartKind::Animation: {
            auto info = m_animation_info.at(m_source.animations()[part.Index].ID);
            const auto index = info["index"].get<u32>();
            info.erase("kind");
            info.erase("index");
            m_parts.push_back({ std::move(info), part.Kind, index });
            break;
        }
        case PartKind::Object:
            m_parts.push_back(copy_object(part));
            break;
        case PartKind::Instance:
            m_parts.push_back(copy_instance(part));
            break;
        }
    }

    link_instances();
    link_flows();

    // insert_instance_tree() makes flows longer if the copied instances are animated for longer than the others
    for (const auto& flow : m_target.flows()) {
        if (is_process(m_target, flow) && !m_new_flows.contains(flow.FlowProcessIndex)) {
            const auto length = m_target.flow_processes()[flow.FlowProcessIndex].TotalFrameCount;
            if (const auto old = flow_lengths[flow.FlowProcessIndex]; length != old) {
                m_changed_flows.push_back({ { "name", flow.Name }, { "id", flow.ID }, { "totalFrameCount", length }, { "oldTotalFrameCount", old } });
            }
        }
    }

    check_references();
}

json Copier::result() const {
    json parts = json::array();
    for (const auto& part : m_parts) {
        json j = {
            { "kind", part.Kind == PartKind::Animation ? "animation" : part.Kind == PartKind::Object ? "object" : "instance" },
            { "index", part.Index },
        };
        j.update(part.Info);
        parts.push_back(std::move(j));
    }

    json result = { { "parts", std::move(parts) }, { "created", m_created }, { "reused", m_reused } };
    if (!m_changed_flows.empty()) {
        result["changedFlows"] = m_changed_flows;
    }

    result["warnings"] = m_warnings;
    return result;
}

// ---------------------------------------------------------------------------------------------------------------------

int run_copy(const argparse::ArgumentParser& command) {
    const auto source_path = std::filesystem::path(command.get<std::string>("source"));
    const auto target_path = std::filesystem::path(command.get<std::string>("--into"));

    check_save_arguments(command);

    const auto source = load_gui_file(source_path);
    const auto target = load_gui_file(target_path);
    for (const auto& [file, path] : { std::pair(source.get(), source_path), std::pair(target.get(), target_path) }) {
        if (file->is_mhgu()) {
            throw std::runtime_error(path.string() + " is an MHGU file, copy only supports MHW: saving MHGU files loses content (see roundtrip)");
        }
    }

    // Not only the params differ (Rotation or RotationX / Y / Z, SclZ, Mask, Alignment, ...): y points up instead of down and the
    // units are other ones, so a conversion would have to change nearly every number and still lose the masks
    if (source->is_3d() != target->is_3d()) {
        const auto name = [](const GUIFile& file) { return std::string(file.is_3d() ? "3D" : "2D"); };
        throw std::runtime_error("The source is a " + name(*source) + " file and the target a " + name(*target) +
            " file (header attr & 2). Their objects and instances have different params and coordinates, parts can only be copied between files of the same kind");
    }

    std::vector<Part> parts;
    for (const auto& text : command.get<std::vector<std::string>>("parts")) {
        auto part = parse_part(*source, text);
        if (std::ranges::any_of(parts, [&](const Part& p) { return p.Kind == part.Kind && p.Index == part.Index; })) {
            throw std::runtime_error(text + " is given twice");
        }

        parts.push_back(std::move(part));
    }

    const auto any = [&](PartKind kind) { return std::ranges::any_of(parts, [kind](const Part& p) { return p.Kind == kind; }); };
    const bool objects = any(PartKind::Object);
    const bool instances = any(PartKind::Instance);
    if (objects && instances) {
        throw std::runtime_error("Objects and instances can't be copied in the same call, --parent can only be one of the two");
    }

    CopyOptions options;
    options.Animations = !command.get<bool>("--no-animations");
    options.AddSequences = command.get<bool>("--add-sequences");
    options.AddFlows = command.get<bool>("--add-flows");
    options.SameFile = std::filesystem::equivalent(source_path, target_path);

    const auto place = [&](const char* argument) -> std::optional<u32> {
        if (!command.is_used(argument)) {
            return std::nullopt;
        }

        if (!objects && !instances) {
            throw std::runtime_error(std::string(argument) + " is for objects and instances, animations have no parent");
        }

        return parse_index(command.get<std::string>(argument), objects ? target->objects().size() : target->instances().size(), argument, objects ? "object" : "instance");
    };

    options.Parent = place("--parent");
    options.Before = place("--before");

    if (objects && !options.Parent && !options.Before) {
        std::string message = "Say where the objects go: --parent <index of an object of the target>. The roots of its animations:";
        for (const auto& a : target->animations()) {
            message += "\n  " + std::to_string(a.RootObjectIndex) + ": " + a.Name;
        }

        throw std::runtime_error(message);
    }

    if (command.is_used("--name")) {
        options.Name = command.get<std::string>("--name");
        if (parts.size() != 1 || options.Name.empty()) {
            throw std::runtime_error(options.Name.empty() ? "--name: the name is empty" : "--name needs exactly one part to copy");
        }
    }

    Copier copier(*source, *target, options);
    copier.copy(parts);

    auto result = copier.result();
    save_result(*target, command, target_path, result);
    print_json(result, command.get<bool>("--compact"));
    return 0;
}

} // namespace

Command make_copy_command() {
    auto parser = std::make_unique<argparse::ArgumentParser>("copy");
    parser->add_description(
        "Copies parts of a .gui file into another one (or the same), with everything they refer to.\n"
        "A part is object:<index> (with its children), animation:<id or name> or instance:<index or name> (with its children), "
        "for example\n"
        "  copy a.gui animation:cursor --into b.gui -o out.gui\n"
        "  copy a.gui object:12 object:20 --into b.gui --parent 3 -o out.gui\n"
        "  copy a.gui instance:a_title --into b.gui --parent 0 --in-place\n"
        "Textures, resources, font filters and animations the parts refer to are copied as well unless the target has an equal one, "
        "and all IDs are adjusted. -o / --in-place / --dry-run are about the target. The result lists the copies (parts), what came "
        "along (created), what the target had already (reused), each with its old and new ID, and warnings about what couldn't be kept.");
    parser->add_argument("source").help("The .gui file to copy from, it isn't changed");
    parser->add_argument("parts").help("What to copy").nargs(argparse::nargs_pattern::at_least_one);
    parser->add_argument("--into").metavar("GUI").help("The .gui file to copy to").required();
    parser->add_argument("--parent").metavar("INDEX")
        .help("Object / instance of the target that gets the copies as its last children. Needed for objects, instances go next to the "
            "root instance without it");
    parser->add_argument("--before").metavar("INDEX").help("Put the copies in front of this child of the parent (implies --parent)");
    parser->add_argument("--name").metavar("NAME").help("Name of the copy. By default the old name, with _2, _3, ... if it is taken");
    parser->add_argument("--no-animations")
        .help("Don't copy the animations the parts play. The target's animation that is identical or has the same name is used instead, "
            "references to others are kept as they are")
        .flag();
    parser->add_argument("--add-sequences")
        .help("Add the sequences that animate the copied objects to the animation they go into if it doesn't have them")
        .flag();
    parser->add_argument("--add-flows")
        .help("Add the flows that animate the copied instances to the target if it doesn't have them")
        .flag();
    add_save_arguments(*parser);
    add_resource_arguments(*parser);
    add_output_arguments(*parser);

    return { std::move(parser), run_copy };
}

} // namespace cli
