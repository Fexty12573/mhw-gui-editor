#include "pch.h"
#include "GUIFile.h"
#include "crc32.h"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <utility>

// ---------------------------------------------------------------------------------------------------------------------
// Structural edits of a GUIFile
//
// How the tables of the 303 MHW files of the game are laid out, without exception (and what these functions preserve):
//  - The objects of an animation are contiguous, in animation order, in preorder (object, children, next sibling).
//    ObjectNum counts them, their IDs are unique in the animation.
//  - Every object has one object sequence per sequence of its animation, contiguous from ObjectSequenceIndex on.
//  - Every init param belongs to exactly one object, object sequence or instance, every param to exactly one object sequence,
//    flow process or instance (the execution params), every key to exactly one param. ParentID of a param is the ID of the
//    object (object sequences) or instance (flow processes, execution params) it animates.
//  - Object.AnimateParamNum is the sum of ParamNum of the object's sequences, the Use flag of an init param of an object is set
//    exactly if one of them overrides it (param or init param with the same name). All other init params have Use = 0.
//  - The sequences of an animation are sorted by ID, the init params and params of an entry by name (apart from init params that
//    were added to the format later), the params of a flow process by instance index and name.
//  - The execution params are the last params of the file, one per instance (in no particular order) from
//    header.instanceParamEntryStartIndex on. They have one key per PROCESS flow, Frame = flow ID, ascending.
//  - The instances are sorted by ID (MHW).
//  - TotalFrameCount of a flow process is the last key frame of its params (MHW).
//  - header.instanceID / flowID are greater than every instance / flow ID (the next ID to hand out).
//  - The vertices of a cGUIObjTextureSet are its own: DataNum * 6 - 2 pairs of vector4 from VertexIndex (in pairs) on.
// The same is true for MHGU files, except for the vertices.
// ---------------------------------------------------------------------------------------------------------------------

namespace {

constexpr u32 NONE = 0xFFFFFFFF;
constexpr size_t MAX_OWNED = 255; // InitParamNum, ParamNum and ValueCount are bytes

// Replaces table[index, index + erase) by items
template<class T>
void splice(std::vector<T>& table, u32 index, u32 erase, std::vector<T> items) {
    if (static_cast<size_t>(index) + erase > table.size()) {
        throw std::runtime_error("Edit is out of range (corrupt file?)");
    }

    const auto first = table.erase(table.begin() + index, table.begin() + index + erase);
    table.insert(first, std::make_move_iterator(items.begin()), std::make_move_iterator(items.end()));
}

// Moves an index into a table that got `insert` new entries in place of [index, index + erase). "None" (-1) stays none.
struct Shift {
    s64 End;
    s64 Delta;

    Shift(u32 index, u32 erase, size_t insert)
        : End(static_cast<s64>(index) + erase), Delta(static_cast<s64>(insert) - erase) {}

    template<class T>
    void operator()(T& ref) const {
        if (static_cast<u32>(ref) != NONE && static_cast<s64>(ref) >= End) {
            ref = static_cast<T>(static_cast<s64>(ref) + Delta);
        }
    }
};

void check_index(size_t index, size_t size, const char* what) {
    if (index >= size) {
        throw std::runtime_error(std::string("There is no ") + what + " " + std::to_string(index) + ", the file has " + std::to_string(size));
    }
}

// Entry `first_child` and its siblings, following NextIndex. Bounded, so that a loop in a corrupt file ends.
template<class T>
std::vector<u32> sibling_chain(const std::vector<T>& table, s32 first_child) {
    std::vector<u32> result;
    for (auto i = first_child; i >= 0 && static_cast<size_t>(i) < table.size(); i = table[i].NextIndex) {
        if (result.size() > table.size()) {
            throw std::runtime_error("The siblings of the entry form a loop (corrupt file)");
        }

        result.push_back(static_cast<u32>(i));
    }

    return result;
}

// The entry and everything below it in preorder
template<class T>
std::vector<u32> collect_tree(const std::vector<T>& table, u32 root) {
    std::vector<u32> result;
    std::vector<u32> stack = { root };
    while (!stack.empty()) {
        const auto index = stack.back();
        stack.pop_back();
        result.push_back(index);

        if (result.size() > table.size()) {
            throw std::runtime_error("The tree contains a loop (corrupt file)");
        }

        const auto children = sibling_chain(table, table[index].ChildIndex);
        stack.insert(stack.end(), children.rbegin(), children.rend());
    }

    return result;
}

template<class T>
s32 find_parent(const std::vector<T>& table, u32 index) {
    // First of the siblings, then the one that has it as its child
    auto first = index;
    for (size_t steps = 0; steps <= table.size(); ++steps) {
        const auto previous = std::ranges::find_if(table, [&](const T& t) { return t.NextIndex == static_cast<s32>(first); });
        if (previous == table.end()) {
            break;
        }

        first = static_cast<u32>(previous - table.begin());
    }

    const auto parent = std::ranges::find_if(table, [&](const T& t) { return t.ChildIndex == static_cast<s32>(first); });
    return parent == table.end() ? -1 : static_cast<s32>(parent - table.begin());
}

// Takes an entry out of the tree (it keeps its children)
template<class T>
void unlink(std::vector<T>& table, u32 index) {
    for (auto& t : table) {
        if (t.NextIndex == static_cast<s32>(index)) {
            t.NextIndex = table[index].NextIndex;
        }

        if (t.ChildIndex == static_cast<s32>(index)) {
            t.ChildIndex = table[index].NextIndex;
        }
    }

    table[index].NextIndex = -1;
}

// Adds an entry that isn't part of the tree yet. parent -1: it becomes a sibling of `before` / of the root entry 0 belongs to
template<class T>
void link(std::vector<T>& table, u32 index, s32 parent, s32 before) {
    if (before >= 0) {
        for (auto& t : table) {
            if (t.NextIndex == before) {
                t.NextIndex = static_cast<s32>(index);
            }

            if (t.ChildIndex == before) {
                t.ChildIndex = static_cast<s32>(index);
            }
        }

        table[index].NextIndex = before;
        return;
    }

    if (parent >= 0 && table[parent].ChildIndex == -1) {
        table[parent].ChildIndex = static_cast<s32>(index);
        return;
    }

    s32 first = parent >= 0 ? table[parent].ChildIndex : 0;
    if (parent < 0) {
        for (auto above = find_parent(table, 0); above != -1; above = find_parent(table, static_cast<u32>(above))) {
            first = above;
        }
    }

    const auto siblings = sibling_chain(table, first);
    if (!siblings.empty() && siblings.back() != index) {
        table[siblings.back()].NextIndex = static_cast<s32>(index);
    }
}

// Whether `position` is in the middle of the entries that one of the owners has
template<class T, class First, class Count>
bool splits_range(const std::vector<T>& owners, u32 position, First first, Count count) {
    return std::ranges::any_of(owners, [&](const T& owner) {
        return count(owner) > 0 && first(owner) < position && position < first(owner) + count(owner);
    });
}

size_t vertex_count(const GUIObject& object) {
    if (object.Type != ObjectType::cGUIObjTextureSet || object.ExtendDataOffset == -1 || object.ExtendData.TextureSet.DataNum == 0) {
        return 0;
    }

    return static_cast<size_t>(object.ExtendData.TextureSet.DataNum) * 6 - 2; // pairs of vector4
}

struct FlatObject {
    const GUIObjectData* Data;
    s32 Next = -1;
    s32 Child = -1;
};

s32 flatten(const GUIObjectData& data, std::vector<FlatObject>& out) {
    const auto index = static_cast<s32>(out.size());
    out.push_back({ &data });

    s32 previous = -1;
    for (const auto& child : data.Children) {
        const auto child_index = flatten(child, out);
        (previous == -1 ? out[index].Child : out[previous].Next) = child_index;
        previous = child_index;
    }

    return index;
}

// Keeps the ID if it is free
u32 pick_id(std::set<u32>& used, u32 wanted) {
    const auto id = wanted != 0 && wanted != NONE && !used.contains(wanted) ? wanted : (used.empty() ? 1 : *used.rbegin() + 1);
    used.insert(id);
    return id;
}

} // namespace

void GUIFile::set_execution_param_start(u32 index) {
    if (is_mhgu()) {
        m_header_mhgu.instExeParamOffset = index;
    } else {
        m_header.instanceParamEntryStartIndex = index;
    }
}

bool GUIFile::is_drawable(ObjectType type) {
    return type != ObjectType::cGUIObjRoot && type != ObjectType::cGUIObjNull && type != ObjectType::cGUIObjHitRect;
}

// ---------------------------------------------------------------------------------------------------------------------
// Init params, params, keys
// ---------------------------------------------------------------------------------------------------------------------

template<class T>
void GUIFile::splice_init_params_of(T& owner, u32 first, u32 erase, std::vector<GUIInitParam> items) {
    const u32 count = owner.InitParamNum;
    const auto new_count = static_cast<size_t>(count) - erase + items.size();
    if (static_cast<size_t>(first) + erase > count) {
        throw std::runtime_error("The init params to replace are out of range");
    }

    if (new_count > MAX_OWNED) {
        throw std::runtime_error("Too many init params, an entry can have 255");
    }

    auto start = owner.InitParamIndex;
    if (count == 0) {
        const auto splits = [&](const auto& owners) {
            return splits_range(owners, start, [](const auto& o) { return o.InitParamIndex; }, [](const auto& o) { return static_cast<u32>(o.InitParamNum); });
        };

        if (start > m_init_params.size() || splits(m_objects) || splits(m_instances) || splits(m_obj_sequences)) {
            start = static_cast<u32>(m_init_params.size());
        }
    }

    const Shift shift(start + first, erase, items.size());
    splice(m_init_params, start + first, erase, std::move(items));

    for (auto& o : m_objects) shift(o.InitParamIndex);
    for (auto& o : m_instances) shift(o.InitParamIndex);
    for (auto& o : m_obj_sequences) shift(o.InitParamIndex);

    owner.InitParamIndex = start;
    owner.InitParamNum = static_cast<decltype(owner.InitParamNum)>(new_count);
    update_indices();
}

void GUIFile::splice_init_params(GUIObject& owner, u32 first, u32 erase, std::vector<GUIInitParam> items) {
    splice_init_params_of(owner, first, erase, std::move(items));
}

void GUIFile::splice_init_params(GUIInstance& owner, u32 first, u32 erase, std::vector<GUIInitParam> items) {
    splice_init_params_of(owner, first, erase, std::move(items));
}

void GUIFile::splice_init_params(GUIObjectSequence& owner, u32 first, u32 erase, std::vector<GUIInitParam> items) {
    splice_init_params_of(owner, first, erase, std::move(items));
}

u32 GUIFile::get_params_end() const {
    return m_instances.empty() ? static_cast<u32>(m_params.size()) : std::min(get_execution_param_start(), static_cast<u32>(m_params.size()));
}

void GUIFile::set_keys(u32 param_index, std::vector<GUIKey> keys, GUIParam::ParamVariant values) {
    check_index(param_index, m_params.size(), "param");

    const auto value_count = std::visit([](const auto& v) { return v.size(); }, values);
    if (value_count != keys.size() && !(keys.empty() && value_count == 0)) {
        throw std::runtime_error("A param needs one value per key");
    }

    if (keys.size() > MAX_OWNED) {
        throw std::runtime_error("Too many keys, a param can have 255");
    }

    auto& param = m_params[param_index];
    auto start = param.KeyIndex;
    if (param.ValueCount == 0) {
        // Behind the keys of the param in front of it, the game's files have the keys in the order of the params
        start = param_index > 0 ? m_params[param_index - 1].KeyIndex + m_params[param_index - 1].ValueCount : 0;
        if (start > m_keys.size() || splits_range(m_params, start, [](const auto& p) { return p.KeyIndex; }, [](const auto& p) { return static_cast<u32>(p.ValueCount); })) {
            start = static_cast<u32>(m_keys.size());
        }
    }

    const auto count = keys.size();
    const Shift shift(start, param.ValueCount, count);
    splice(m_keys, start, param.ValueCount, std::move(keys));
    for (auto& p : m_params) shift(p.KeyIndex);

    param.KeyIndex = start;
    param.ValueCount = static_cast<u8>(count);
    param.Values = std::move(values);
    update_indices();
}

template<class T>
void GUIFile::splice_params_of(T& owner, u32 first, u32 erase, std::vector<GUIParamData> items) {
    const u32 count = owner.ParamNum;
    const auto new_count = static_cast<size_t>(count) - erase + items.size();
    if (static_cast<size_t>(first) + erase > count) {
        throw std::runtime_error("The params to replace are out of range");
    }

    if constexpr (sizeof(owner.ParamNum) == 1) {
        if (new_count > MAX_OWNED) {
            throw std::runtime_error("Too many params, an object sequence can have 255");
        }
    }

    auto start = owner.ParamIndex;
    const auto end = get_params_end();
    if (count == 0) {
        const auto splits = [&](const auto& owners) {
            return splits_range(owners, start, [](const auto& o) { return o.ParamIndex; }, [](const auto& o) { return static_cast<u32>(o.ParamNum); });
        };

        if (start > end || splits(m_obj_sequences) || splits(m_flow_processes)) {
            start = end;
        }
    }

    for (u32 i = 0; i < erase; ++i) {
        set_keys(start + first + i, {}, std::vector<u32>{});
    }

    std::vector<GUIParam> params;
    params.reserve(items.size());
    for (const auto& item : items) {
        auto& param = params.emplace_back(item.Param);
        param.ValueCount = 0; // set_keys() below
        param.KeyIndex = 0;
    }

    const Shift shift(start + first, erase, items.size());
    splice(m_params, start + first, erase, std::move(params));

    for (auto& o : m_obj_sequences) shift(o.ParamIndex);
    for (auto& o : m_flow_processes) shift(o.ParamIndex);

    auto execution_start = get_execution_param_start();
    shift(execution_start);
    set_execution_param_start(execution_start);

    owner.ParamIndex = start;
    owner.ParamNum = static_cast<decltype(owner.ParamNum)>(new_count);

    for (size_t i = 0; i < items.size(); ++i) {
        set_keys(start + first + static_cast<u32>(i), std::move(items[i].Keys), std::move(items[i].Param.Values));
    }

    update_indices();
}

void GUIFile::splice_params(GUIObjectSequence& owner, u32 first, u32 erase, std::vector<GUIParamData> items) {
    splice_params_of(owner, first, erase, std::move(items));
}

void GUIFile::splice_params(GUIFlowProcess& owner, u32 first, u32 erase, std::vector<GUIParamData> items) {
    splice_params_of(owner, first, erase, std::move(items));
}

GUIParamData GUIFile::extract_param(u32 param_index) const {
    check_index(param_index, m_params.size(), "param");

    const auto& param = m_params[param_index];
    if (static_cast<size_t>(param.KeyIndex) + param.ValueCount > m_keys.size()) {
        throw std::runtime_error("The keys of param " + std::to_string(param_index) + " are out of range (corrupt file?)");
    }

    return { param, { m_keys.begin() + param.KeyIndex, m_keys.begin() + param.KeyIndex + param.ValueCount } };
}

// ---------------------------------------------------------------------------------------------------------------------
// Objects
// ---------------------------------------------------------------------------------------------------------------------

void GUIFile::splice_object_sequences(u32 index, u32 erase, std::vector<GUIObjectSequence> items) {
    const Shift shift(index, erase, items.size());
    splice(m_obj_sequences, index, erase, std::move(items));
    for (auto& o : m_objects) shift(o.ObjectSequenceIndex);
}

void GUIFile::splice_objects(u32 index, u32 erase, std::vector<GUIObject> items) {
    const Shift shift(index, erase, items.size());

    for (auto& o : m_objects) {
        shift(o.NextIndex);
        shift(o.ChildIndex);
    }

    for (auto& a : m_animations) shift(a.RootObjectIndex);
    splice(m_objects, index, erase, std::move(items));
}

s32 GUIFile::find_object_animation(u32 object_index) const {
    const auto it = std::ranges::find_if(m_animations, [&](const GUIAnimation& a) {
        return a.RootObjectIndex <= object_index && object_index < a.RootObjectIndex + a.ObjectNum;
    });

    return it == m_animations.end() ? -1 : static_cast<s32>(it - m_animations.begin());
}

s32 GUIFile::find_parent_object(u32 object_index) const {
    return find_parent(m_objects, object_index);
}

s32 GUIFile::find_parent_instance(u32 instance_index) const {
    return find_parent(m_instances, instance_index);
}

void GUIFile::update_animation_counts(u32 animation_index) {
    auto& anim = m_animations.at(animation_index);
    const auto objects = collect_tree(m_objects, anim.RootObjectIndex);

    u32 drawable = 0;
    u32 animated = 0;
    for (const auto i : objects) {
        drawable += is_drawable(m_objects[i].Type);
        animated += m_objects[i].AnimateParamNum;
    }

    if (objects.size() > UINT16_MAX || animated > UINT16_MAX) {
        throw std::runtime_error("The animation has too many objects or animated params (65535)");
    }

    anim.ObjectNum = static_cast<u16>(objects.size());
    anim.DrawableObjectNum = static_cast<u16>(drawable);
    anim.AnimateParamNum = static_cast<u16>(animated);
}

void GUIFile::update_animated_params(u32 object_index) {
    check_index(object_index, m_objects.size(), "object");

    const auto anim = find_object_animation(object_index);
    if (anim < 0) {
        throw std::runtime_error("Object " + std::to_string(object_index) + " doesn't belong to an animation (corrupt file?)");
    }

    auto& object = m_objects[object_index];
    std::set<std::string> overridden;
    u32 count = 0;
    for (u32 i = 0; i < m_animations[anim].SequenceNum; ++i) {
        const auto& sequence = m_obj_sequences.at(object.ObjectSequenceIndex + i);
        count += sequence.ParamNum;

        for (const auto& param : get_params(sequence)) overridden.insert(param.Name);
        for (const auto& param : get_init_params(sequence)) overridden.insert(param.Name);
    }

    if (count > MAX_OWNED) {
        throw std::runtime_error("Object '" + object.Name + "' has too many animated params (255 in all sequences together)");
    }

    object.AnimateParamNum = static_cast<u8>(count);
    for (auto& param : get_init_params(object)) {
        param.Use = overridden.contains(param.Name);
    }

    update_animation_counts(static_cast<u32>(anim));
}

GUIObjectData GUIFile::extract_object(u32 object_index, bool children) const {
    check_index(object_index, m_objects.size(), "object");

    const auto anim = find_object_animation(object_index);
    if (anim < 0) {
        throw std::runtime_error("Object " + std::to_string(object_index) + " doesn't belong to an animation (corrupt file?)");
    }

    const auto& object = m_objects[object_index];
    const auto init_params_of = [this](const auto& owner) {
        if (static_cast<size_t>(owner.InitParamIndex) + owner.InitParamNum > m_init_params.size()) {
            throw std::runtime_error("Init params are out of range (corrupt file?)");
        }

        const auto first = m_init_params.begin() + owner.InitParamIndex;
        return std::vector<GUIInitParam>(first, first + owner.InitParamNum);
    };

    GUIObjectData data;
    data.Object = object;
    if (object.InitParamNum > 0) {
        data.InitParams = init_params_of(object);
    }

    for (u32 i = 0; i < m_animations[anim].SequenceNum; ++i) {
        const auto index = static_cast<size_t>(object.ObjectSequenceIndex) + i;
        check_index(index, m_obj_sequences.size(), "object sequence");

        auto& sequence = data.Sequences.emplace_back();
        sequence.Sequence = m_obj_sequences[index];
        if (sequence.Sequence.InitParamNum > 0) {
            sequence.InitParams = init_params_of(sequence.Sequence);
        }

        for (u32 p = 0; p < sequence.Sequence.ParamNum; ++p) {
            sequence.Params.push_back(extract_param(sequence.Sequence.ParamIndex + p));
        }
    }

    if (const auto count = vertex_count(object); count > 0) {
        if (is_mhgu()) {
            // TODO: the vertices of MHGU have another layout (stride and count per quad are unknown)
            throw std::runtime_error("Object " + std::to_string(object_index) + " is a cGUIObjTextureSet, copying those is not supported for MHGU files");
        }

        const auto first = static_cast<size_t>(object.ExtendData.TextureSet.VertexIndex) * 2;
        if (first + count * 2 > m_vertices.size()) {
            throw std::runtime_error("The vertices of object " + std::to_string(object_index) + " are out of range (corrupt file?)");
        }

        data.Vertices.assign(m_vertices.begin() + first, m_vertices.begin() + first + count * 2);
    }

    if (children) {
        (void)collect_tree(m_objects, object_index); // throws if there is a loop

        for (const auto child : sibling_chain(m_objects, object.ChildIndex)) {
            data.Children.push_back(extract_object(child));
        }
    }

    return data;
}

// Adds the objects at `position` of the object table, linked to each other but not to the rest of the tree
void GUIFile::place_objects(u32 position, u32 animation_index, const GUIObjectData& data, GUIInsertResult& result) {
    std::vector<FlatObject> flat;
    flatten(data, flat);

    const u32 sequence_count = m_animations[animation_index].SequenceNum;
    for (const auto& f : flat) {
        if (f.Data->Sequences.size() != sequence_count) {
            throw std::runtime_error("Object '" + f.Data->Object.Name + "' has " + std::to_string(f.Data->Sequences.size()) +
                " object sequences, the animation needs " + std::to_string(sequence_count));
        }

        if (f.Data->Vertices.size() != vertex_count(f.Data->Object) * 2) {
            throw std::runtime_error("Object '" + f.Data->Object.Name + "' needs " + std::to_string(vertex_count(f.Data->Object) * 2) +
                " vertices, it has " + std::to_string(f.Data->Vertices.size()));
        }
    }

    // IDs are unique in the animation
    std::set<u32> used_ids;
    const auto& anim = m_animations[animation_index];
    for (u32 i = 0; i < anim.ObjectNum; ++i) {
        used_ids.insert(m_objects.at(anim.RootObjectIndex + i).ID);
    }

    std::vector<GUIObject> objects;
    for (const auto& f : flat) {
        auto& object = objects.emplace_back(f.Data->Object);
        object.ID = pick_id(used_ids, object.ID);
        object.NextIndex = f.Next == -1 ? -1 : f.Next + static_cast<s32>(position);
        object.ChildIndex = f.Child == -1 ? -1 : f.Child + static_cast<s32>(position);
        object.InitParamNum = 0;
        object.InitParamIndex = 0;
        object.ObjectSequenceIndex = 0;
        result.Ids[f.Data->Object.ID] = object.ID;
    }

    const bool new_animation = anim.ObjectNum == 0;
    splice_objects(position, 0, std::move(objects));
    if (new_animation) {
        m_animations[animation_index].RootObjectIndex = position; // the root is one of the new objects, it didn't move
    }

    result.Index = position;

    for (u32 i = 0; i < flat.size(); ++i) {
        const auto& source = *flat[i].Data;
        const auto index = position + i;
        const auto id = m_objects[index].ID;

        // The data of an object is stored behind the data of the previous one
        const auto sequence_index = new_animation && i == 0
            ? static_cast<u32>(m_obj_sequences.size())
            : m_objects[index - 1].ObjectSequenceIndex + sequence_count;

        std::vector<GUIObjectSequence> sequences;
        for (const auto& s : source.Sequences) {
            auto& sequence = sequences.emplace_back(s.Sequence);
            sequence.InitParamNum = sequence.ParamNum = 0;
            sequence.InitParamIndex = sequence.ParamIndex = 0;
        }

        splice_object_sequences(sequence_index, 0, std::move(sequences));
        m_objects[index].ObjectSequenceIndex = sequence_index;

        m_objects[index].InitParamIndex = index > 0 ? m_objects[index - 1].InitParamIndex + m_objects[index - 1].InitParamNum : 0;
        splice_init_params(m_objects[index], 0, 0, source.InitParams);

        for (u32 s = 0; s < sequence_count; ++s) {
            auto& sequence = m_obj_sequences[sequence_index + s];
            if (sequence_index + s > 0) {
                const auto& previous = m_obj_sequences[sequence_index + s - 1];
                sequence.InitParamIndex = previous.InitParamIndex + previous.InitParamNum;
                sequence.ParamIndex = previous.ParamIndex + previous.ParamNum;
            }

            auto params = source.Sequences[s].Params;
            for (auto& param : params) {
                param.Param.ParentID = id;
            }

            splice_init_params(sequence, 0, 0, source.Sequences[s].InitParams);
            splice_params(sequence, 0, 0, std::move(params));
        }

        if (vertex_count(source.Object) > 0) {
            m_objects[index].ExtendData.TextureSet.VertexIndex = static_cast<u32>(m_vertices.size() / 2);
            m_vertices.insert(m_vertices.end(), source.Vertices.begin(), source.Vertices.end());
        }
    }
}

GUIInsertResult GUIFile::insert_object_tree(u32 parent, s32 before, const GUIObjectData& data) {
    check_index(parent, m_objects.size(), "object");

    const auto anim = find_object_animation(parent);
    if (anim < 0) {
        throw std::runtime_error("Object " + std::to_string(parent) + " doesn't belong to an animation (corrupt file?)");
    }

    u32 position = 0;
    if (before >= 0) {
        check_index(before, m_objects.size(), "object");
        if (find_parent_object(before) != static_cast<s32>(parent)) {
            throw std::runtime_error("Object " + std::to_string(before) + " is not a child of object " + std::to_string(parent));
        }

        position = static_cast<u32>(before);
    } else {
        position = std::ranges::max(collect_tree(m_objects, parent)) + 1;
    }

    const auto old_size = m_objects.size();
    GUIInsertResult result;
    place_objects(position, static_cast<u32>(anim), data, result);

    const auto count = static_cast<u32>(m_objects.size() - old_size);
    if (parent >= position) parent += count;
    if (before >= 0) before += static_cast<s32>(count);

    link(m_objects, position, static_cast<s32>(parent), before);
    update_animation_counts(static_cast<u32>(anim));
    for (u32 i = 0; i < count; ++i) {
        update_animated_params(position + i);
    }

    update_indices();
    return result;
}

void GUIFile::erase_object_data(u32 object_index, u32 sequence_count) {
    for (u32 s = 0; s < sequence_count; ++s) {
        auto& sequence = m_obj_sequences.at(m_objects[object_index].ObjectSequenceIndex + s);
        splice_params(sequence, 0, sequence.ParamNum, {});
        splice_init_params(sequence, 0, sequence.InitParamNum, {});
    }

    splice_object_sequences(m_objects[object_index].ObjectSequenceIndex, sequence_count, {});
    splice_init_params(m_objects[object_index], 0, m_objects[object_index].InitParamNum, {});

    // Vertices, unless another object uses some of them as well. They are left behind in MHGU files, see extract_object().
    if (const auto count = static_cast<u32>(vertex_count(m_objects[object_index])); count > 0 && !is_mhgu()) {
        const auto first = m_objects[object_index].ExtendData.TextureSet.VertexIndex;
        const bool shared = std::ranges::any_of(m_objects, [&](const GUIObject& o) {
            const auto o_first = o.ExtendData.TextureSet.VertexIndex;
            return &o != &m_objects[object_index] && vertex_count(o) > 0 && o_first < first + count && first < o_first + vertex_count(o);
        });

        if (!shared && (static_cast<size_t>(first) + count) * 2 <= m_vertices.size()) {
            splice(m_vertices, first * 2, count * 2, {});

            const Shift shift(first, count, 0);
            for (auto& o : m_objects) {
                if (o.Type == ObjectType::cGUIObjTextureSet && o.ExtendDataOffset != -1) {
                    shift(o.ExtendData.TextureSet.VertexIndex);
                }
            }
        }
    }

    splice_objects(object_index, 1, {});
}

void GUIFile::erase_object_tree(u32 object_index) {
    check_index(object_index, m_objects.size(), "object");

    const auto anim = find_object_animation(object_index);
    if (anim < 0) {
        throw std::runtime_error("Object " + std::to_string(object_index) + " doesn't belong to an animation (corrupt file?)");
    }

    if (m_animations[anim].RootObjectIndex == object_index) {
        throw std::runtime_error("Object " + std::to_string(object_index) + " is the root of animation '" + m_animations[anim].Name +
            "', it can only be removed together with the animation");
    }

    auto objects = collect_tree(m_objects, object_index);
    unlink(m_objects, object_index);

    std::ranges::sort(objects, std::greater{});
    for (const auto index : objects) {
        erase_object_data(index, m_animations[anim].SequenceNum);
    }

    update_animation_counts(static_cast<u32>(anim));
    update_indices();
}

// ---------------------------------------------------------------------------------------------------------------------
// Animations
// ---------------------------------------------------------------------------------------------------------------------

GUIAnimationData GUIFile::extract_animation(u32 animation_index) const {
    check_index(animation_index, m_animations.size(), "animation");

    const auto& anim = m_animations[animation_index];
    if (static_cast<size_t>(anim.SequenceIndex) + anim.SequenceNum > m_sequences.size()) {
        throw std::runtime_error("The sequences of animation '" + anim.Name + "' are out of range (corrupt file?)");
    }

    const auto first = m_sequences.begin() + anim.SequenceIndex;
    return { anim, { first, first + anim.SequenceNum }, extract_object(anim.RootObjectIndex) };
}

GUIInsertResult GUIFile::insert_animation_tree(const GUIAnimationData& data) {
    std::set<u32> used_ids;
    for (const auto& a : m_animations) {
        used_ids.insert(a.ID);
    }

    auto anim = data.Animation;
    anim.ID = pick_id(used_ids, anim.ID);
    anim.SequenceNum = static_cast<u16>(data.Sequences.size());
    anim.SequenceIndex = static_cast<u32>(m_sequences.size());
    anim.RootObjectIndex = static_cast<u32>(m_objects.size());
    anim.ObjectNum = 0;

    const auto index = static_cast<u32>(m_animations.size());
    m_animations.push_back(std::move(anim));
    m_sequences.insert(m_sequences.end(), data.Sequences.begin(), data.Sequences.end());

    GUIInsertResult objects;
    try {
        place_objects(m_animations[index].RootObjectIndex, index, data.Root, objects);
    } catch (...) {
        m_animations.pop_back();
        m_sequences.resize(m_sequences.size() - data.Sequences.size());
        throw;
    }

    update_animation_counts(index);
    for (u32 i = 0; i < m_animations[index].ObjectNum; ++i) {
        update_animated_params(m_animations[index].RootObjectIndex + i);
    }

    update_indices();

    return { index, { { data.Animation.ID, m_animations[index].ID } } };
}

void GUIFile::erase_animation_tree(u32 animation_index) {
    check_index(animation_index, m_animations.size(), "animation");

    const auto anim = m_animations[animation_index];
    auto objects = collect_tree(m_objects, anim.RootObjectIndex);
    std::ranges::sort(objects, std::greater{});
    for (const auto index : objects) {
        erase_object_data(index, anim.SequenceNum);
    }

    const Shift shift(anim.SequenceIndex, anim.SequenceNum, 0);
    splice(m_sequences, anim.SequenceIndex, anim.SequenceNum, {});
    m_animations.erase(m_animations.begin() + animation_index);
    for (auto& a : m_animations) shift(a.SequenceIndex);

    update_indices();
}

u32 GUIFile::add_animation_sequence(u32 animation_index, const GUISequence& sequence, s32 copy_from) {
    check_index(animation_index, m_animations.size(), "animation");

    const auto anim = m_animations[animation_index];
    const auto first = m_sequences.begin() + anim.SequenceIndex;
    if (copy_from >= 0) {
        check_index(copy_from, anim.SequenceNum, "sequence in the animation");
    }

    if (std::any_of(first, first + anim.SequenceNum, [&](const GUISequence& s) { return s.ID == sequence.ID; })) {
        throw std::runtime_error("Animation '" + anim.Name + "' already has a sequence with the ID " + std::to_string(sequence.ID));
    }

    if (anim.SequenceNum == UINT16_MAX) {
        throw std::runtime_error("The animation has too many sequences (65535)");
    }

    const auto position = static_cast<u32>(std::find_if(first, first + anim.SequenceNum, [&](const GUISequence& s) { return s.ID > sequence.ID; }) - first);

    // Everything that starts at the new entry moves, except for the ranges the entry is added to
    const Shift shift_sequences(anim.SequenceIndex + position, 0, 1);
    splice(m_sequences, anim.SequenceIndex + position, 0, { sequence });
    for (auto& a : m_animations) shift_sequences(a.SequenceIndex);
    m_animations[animation_index].SequenceIndex = anim.SequenceIndex;
    m_animations[animation_index].SequenceNum = static_cast<u16>(anim.SequenceNum + 1);

    for (u32 i = 0; i < anim.ObjectNum; ++i) {
        const auto object_index = anim.RootObjectIndex + i;
        const auto start = m_objects.at(object_index).ObjectSequenceIndex;

        GUIObjectSequence added{};
        std::vector<GUIInitParam> init_params;
        std::vector<GUIParamData> params;
        if (copy_from >= 0) {
            const auto& source = m_obj_sequences.at(start + copy_from);
            added = source;

            const auto source_init_params = get_init_params(source);
            init_params.assign(source_init_params.begin(), source_init_params.end());
            for (u32 p = 0; p < source.ParamNum; ++p) {
                params.push_back(extract_param(source.ParamIndex + p));
            }
        }

        // The data is stored behind the data of the object sequence in front of the new one
        added.InitParamNum = added.ParamNum = 0;
        added.InitParamIndex = added.ParamIndex = 0;
        if (start + position > 0) {
            const auto& previous = m_obj_sequences.at(start + position - 1);
            added.InitParamIndex = previous.InitParamIndex + previous.InitParamNum;
            added.ParamIndex = previous.ParamIndex + previous.ParamNum;
        }

        splice_object_sequences(start + position, 0, { added });
        m_objects[object_index].ObjectSequenceIndex = start;

        splice_init_params(m_obj_sequences[start + position], 0, 0, std::move(init_params));
        splice_params(m_obj_sequences[start + position], 0, 0, std::move(params));
        update_animated_params(object_index);
    }

    update_indices();
    return anim.SequenceIndex + position;
}

void GUIFile::erase_animation_sequence(u32 animation_index, u32 position) {
    check_index(animation_index, m_animations.size(), "animation");

    const auto anim = m_animations[animation_index];
    check_index(position, anim.SequenceNum, "sequence in the animation");
    if (anim.SequenceNum == 1) {
        throw std::runtime_error("It is the only sequence of animation '" + anim.Name + "', an animation needs one");
    }

    m_animations[animation_index].SequenceNum = static_cast<u16>(anim.SequenceNum - 1);
    for (u32 i = 0; i < anim.ObjectNum; ++i) {
        const auto object_index = anim.RootObjectIndex + i;
        const auto index = m_objects.at(object_index).ObjectSequenceIndex + position;

        auto& sequence = m_obj_sequences.at(index);
        splice_params(sequence, 0, sequence.ParamNum, {});
        splice_init_params(sequence, 0, sequence.InitParamNum, {});
        splice_object_sequences(index, 1, {});
        update_animated_params(object_index);
    }

    splice(m_sequences, anim.SequenceIndex + position, 1, {});
    const Shift shift(anim.SequenceIndex + position, 1, 0);
    for (auto& a : m_animations) shift(a.SequenceIndex);

    update_indices();
}

// ---------------------------------------------------------------------------------------------------------------------
// Quads of the texture sets
//
// Each quad has 4 vertices (left top, right top, left bottom, right bottom), a vertex is 2 vector4: the position (x, y, 0, 0) and
// (texel x, texel y, corner x 0 / 1, corner y 0 / 1). The quads are one triangle strip, joined by a copy of the last vertex of a
// quad and one of the first vertex of the next. The extend data has the position rects once more.
// ---------------------------------------------------------------------------------------------------------------------

std::vector<GUIQuad> GUIFile::get_quads(u32 object_index) const {
    check_index(object_index, m_objects.size(), "object");

    const auto& object = m_objects[object_index];
    if (is_mhgu() || object.Type != ObjectType::cGUIObjTextureSet) {
        throw std::runtime_error("Object " + std::to_string(object_index) + (is_mhgu() ? ": the vertices of MHGU files are not supported" : " is not a cGUIObjTextureSet, it has no quads"));
    }

    const auto first = static_cast<size_t>(object.ExtendData.TextureSet.VertexIndex) * 2;
    if (first + vertex_count(object) * 2 > m_vertices.size()) {
        throw std::runtime_error("The vertices of object " + std::to_string(object_index) + " are out of range (corrupt file?)");
    }

    std::vector<GUIQuad> quads;
    for (const auto& rect : object.ExtendData.get_quad_rects()) {
        const auto vertex = first + quads.size() * 12;
        const auto& left_top = m_vertices[vertex + 1].V;
        const auto& right_bottom = m_vertices[vertex + 7].V;
        quads.push_back({ rect, { left_top.x, left_top.y, right_bottom.x, right_bottom.y } });
    }

    return quads;
}

void GUIFile::set_quads(u32 object_index, const std::vector<GUIQuad>& quads) {
    (void)get_quads(object_index); // throws if the object has none

    std::vector<GUIRect> rects;
    std::vector<GUIVertex> vertices;
    for (const auto& [position, texel] : quads) {
        rects.push_back(position);

        const auto top = is_3d() ? -position.Top : position.Top;
        const auto bottom = is_3d() ? -position.Bottom : position.Bottom;
        const std::vector<GUIVertex> corners = {
            { { position.Left, top, 0.0f, 0.0f } }, { { texel.Left, texel.Top, 0.0f, 0.0f } },
            { { position.Right, top, 0.0f, 0.0f } }, { { texel.Right, texel.Top, 1.0f, 0.0f } },
            { { position.Left, bottom, 0.0f, 0.0f } }, { { texel.Left, texel.Bottom, 0.0f, 1.0f } },
            { { position.Right, bottom, 0.0f, 0.0f } }, { { texel.Right, texel.Bottom, 1.0f, 1.0f } },
        };

        if (!vertices.empty()) {
            const std::vector<GUIVertex> last(vertices.end() - 2, vertices.end());
            vertices.insert(vertices.end(), last.begin(), last.end());
            vertices.insert(vertices.end(), corners.begin(), corners.begin() + 2);
        }

        vertices.insert(vertices.end(), corners.begin(), corners.end());
    }

    const auto old_count = static_cast<u32>(vertex_count(m_objects[object_index]));
    const auto new_count = static_cast<u32>(vertices.size() / 2);
    auto start = m_objects[object_index].ExtendData.TextureSet.VertexIndex;
    if (old_count == 0) {
        // Behind the set in front of it. Sets without quads have VertexIndex 0.
        start = 0;
        for (u32 i = 0; i < object_index; ++i) {
            if (const auto count = vertex_count(m_objects[i]); count > 0) {
                start = m_objects[i].ExtendData.TextureSet.VertexIndex + static_cast<u32>(count);
            }
        }
    }

    splice(m_vertices, start * 2, old_count * 2, std::move(vertices));

    const Shift shift(start, old_count, new_count);
    for (auto& o : m_objects) {
        if (vertex_count(o) > 0) {
            shift(o.ExtendData.TextureSet.VertexIndex);
        }
    }

    auto& extend = m_objects[object_index].ExtendData;
    extend.set_quad_rects(rects);
    extend.TextureSet.VertexIndex = new_count > 0 ? start : 0;
}

// ---------------------------------------------------------------------------------------------------------------------
// Instances
// ---------------------------------------------------------------------------------------------------------------------

const GUIParam* GUIFile::find_execution_param(const GUIInstance& instance) const {
    const size_t start = get_execution_param_start();
    for (auto i = start; i < std::min(m_params.size(), start + m_instances.size()); ++i) {
        if (m_params[i].ParentID == instance.ID) {
            return &m_params[i];
        }
    }

    return nullptr;
}

GUIInstanceData GUIFile::extract_instance(u32 instance_index, bool children) const {
    check_index(instance_index, m_instances.size(), "instance");

    const auto& instance = m_instances[instance_index];
    if (static_cast<size_t>(instance.InitParamIndex) + instance.InitParamNum > m_init_params.size()) {
        throw std::runtime_error("The init params of instance " + std::to_string(instance_index) + " are out of range (corrupt file?)");
    }

    GUIInstanceData data;
    data.Instance = instance;
    data.InitParams.assign(m_init_params.begin() + instance.InitParamIndex, m_init_params.begin() + instance.InitParamIndex + instance.InitParamNum);

    for (const auto& flow : m_flows) {
        if (flow.Type != FlowType::PROCESS || flow.FlowProcessIndex >= m_flow_processes.size()) {
            continue;
        }

        const auto& process = m_flow_processes[flow.FlowProcessIndex];
        for (u32 p = 0; p < process.ParamNum; ++p) {
            check_index(static_cast<size_t>(process.ParamIndex) + p, m_params.size(), "param");
            if (m_params[process.ParamIndex + p].ParentID == instance.ID) {
                data.FlowParams.emplace(flow.ID, extract_param(process.ParamIndex + p));
            }
        }
    }

    if (const auto execution = find_execution_param(instance)) {
        const auto param = extract_param(static_cast<u32>(execution - m_params.data()));
        if (const auto values = std::get_if<std::vector<u8>>(&param.Param.Values)) {
            for (size_t i = 0; i < std::min(values->size(), param.Keys.size()); ++i) {
                data.FlowExecution[param.Keys[i].Data.Bitfield.Frame] = (*values)[i] != 0;
            }
        }
    }

    if (children) {
        (void)collect_tree(m_instances, instance_index); // throws if there is a loop

        for (const auto child : sibling_chain(m_instances, instance.ChildIndex)) {
            data.Children.push_back(extract_instance(child));
        }
    }

    return data;
}

GUIInsertResult GUIFile::insert_instance_tree(s32 parent, s32 before, const GUIInstanceData& data) {
    if (parent >= 0) {
        check_index(parent, m_instances.size(), "instance");
    }

    if (before >= 0) {
        check_index(before, m_instances.size(), "instance");
        if (find_parent_instance(before) != parent) {
            throw std::runtime_error("Instance " + std::to_string(before) + " is not a child of instance " + std::to_string(parent));
        }
    }

    // Instances are always added at the end, that way the indices of the others stay the same
    const auto index = static_cast<u32>(m_instances.size());
    const auto execution_index = m_instances.empty() ? static_cast<u32>(m_params.size()) : get_execution_param_start() + index;
    if (execution_index > m_params.size()) {
        throw std::runtime_error("The execution params of the instances are out of range (corrupt file?)");
    }

    if (m_instances.empty()) {
        set_execution_param_start(execution_index);
    }

    std::set<u32> used_ids;
    for (const auto& i : m_instances) {
        used_ids.insert(i.ID);
    }

    // The table is sorted by ID in all files of the game, new instances are at its end
    auto instance = data.Instance;
    if (instance.ID == 0 || instance.ID == NONE || (!used_ids.empty() && instance.ID <= *used_ids.rbegin())) {
        instance.ID = std::max(m_instance_id, used_ids.empty() ? 1 : *used_ids.rbegin() + 1);
    }

    m_instance_id = std::max(m_instance_id, instance.ID + 1);

    const auto id = instance.ID;
    instance.NextIndex = -1;
    instance.ChildIndex = -1;
    instance.InitParamNum = 0;
    instance.InitParamIndex = index > 0 ? m_instances[index - 1].InitParamIndex + m_instances[index - 1].InitParamNum : static_cast<u32>(m_init_params.size());

    // Execution param
    std::map<u32, bool> inherited;
    if (parent >= 0) {
        inherited = extract_instance(static_cast<u32>(parent), false).FlowExecution;
    }

    std::map<u32, bool> execution;
    for (const auto& flow : m_flows) {
        if (flow.Type == FlowType::PROCESS) {
            // A flow that animates an instance always runs it
            const auto& known = data.FlowExecution.contains(flow.ID) ? data.FlowExecution : inherited;
            const auto it = known.find(flow.ID);
            execution[flow.ID] = data.FlowParams.contains(flow.ID) || it == known.end() || it->second;
        }
    }

    GUIParam param{};
    param.Type = ParamType::BOOL;
    param.ParentID = id;
    param.NameCRC = crc::crc32("", 0);

    std::vector<GUIKey> keys;
    std::vector<u8> values;
    for (const auto& [flow, runs] : execution) {
        auto& key = keys.emplace_back();
        key.Data.Bitfield.Frame = flow;
        values.push_back(runs);
    }

    m_instances.push_back(std::move(instance));
    splice(m_params, execution_index, 0, { std::move(param) });
    set_keys(execution_index, std::move(keys), std::move(values));

    splice_init_params(m_instances[index], 0, 0, data.InitParams);

    for (const auto& [flow_id, flow_param] : data.FlowParams) {
        const auto flow = std::ranges::find_if(m_flows, [&](const GUIFlow& f) { return f.ID == flow_id && f.Type == FlowType::PROCESS; });
        if (flow == m_flows.end() || flow->FlowProcessIndex >= m_flow_processes.size()) {
            continue;
        }

        auto copy = flow_param;
        copy.Param.ParentID = id;

        auto& process = m_flow_processes[flow->FlowProcessIndex];
        splice_params(process, process.ParamNum, 0, { std::move(copy) });
    }

    if (index > 0) {
        link(m_instances, index, parent, before);
    } else {
        m_start_instance_index = 0;
    }

    GUIInsertResult result{ index, { { data.Instance.ID, id } } };
    for (const auto& child : data.Children) {
        result.Ids.merge(insert_instance_tree(static_cast<s32>(index), -1, child).Ids);
    }

    update_indices();
    update_flow_frame_counts();
    update_root_instances();
    return result;
}

void GUIFile::erase_instance_tree(u32 instance_index) {
    check_index(instance_index, m_instances.size(), "instance");

    auto indices = collect_tree(m_instances, instance_index);
    const auto next = m_instances[instance_index].NextIndex;
    if (std::ranges::find(indices, m_start_instance_index) != indices.end()) {
        m_start_instance_index = next >= 0 ? static_cast<u32>(next) : NONE;
    }

    unlink(m_instances, instance_index);
    std::ranges::sort(indices, std::greater{});

    for (const auto index : indices) {
        const auto id = m_instances[index].ID;

        for (auto& process : m_flow_processes) {
            for (auto p = process.ParamNum; p-- > 0;) {
                if (m_params.at(process.ParamIndex + p).ParentID == id) {
                    splice_params(process, p, 1, {});
                }
            }
        }

        if (const auto execution = find_execution_param(m_instances[index])) {
            const auto param_index = static_cast<u32>(execution - m_params.data());
            set_keys(param_index, {}, std::vector<u8>{});
            splice(m_params, param_index, 1, {}); // only other execution params are behind it
        }

        splice_init_params(m_instances[index], 0, m_instances[index].InitParamNum, {});

        const Shift shift(index, 1, 0);
        splice(m_instances, index, 1, {});
        for (auto& i : m_instances) {
            shift(i.NextIndex);
            shift(i.ChildIndex);
        }

        shift(m_start_instance_index);
    }

    if (m_instances.empty()) {
        set_execution_param_start(0);
    }

    update_indices();
    update_flow_frame_counts();
    update_root_instances();

    if (m_start_instance_index == NONE && !m_root_instances.empty()) {
        m_start_instance_index = static_cast<u32>(m_root_instances.front()); // it was the last of the instances without a parent
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Flows, header
// ---------------------------------------------------------------------------------------------------------------------

void GUIFile::update_flow_frame_counts() {
    if (is_mhgu()) {
        return; // not known to be true there
    }

    for (auto& process : m_flow_processes) {
        u32 last = 0;
        for (const auto& param : get_params(process)) {
            for (u32 k = 0; k < param.ValueCount; ++k) {
                last = std::max<u32>(last, m_keys.at(static_cast<size_t>(param.KeyIndex) + k).Data.Bitfield.Frame);
            }
        }

        process.TotalFrameCount = last;
    }
}

u32 GUIFile::insert_process_flow(GUIFlow flow, GUIFlowProcess process, bool runs) {
    std::set<u32> used_ids;
    for (const auto& f : m_flows) {
        used_ids.insert(f.ID);
    }

    if (flow.ID == 0 || flow.ID == NONE || used_ids.contains(flow.ID)) {
        flow.ID = std::max(m_flow_id, used_ids.empty() ? 1 : *used_ids.rbegin() + 1);
    }

    // One more key in every execution param, they are in the order of the flow IDs
    for (u32 i = 0; i < m_instances.size(); ++i) {
        const auto execution = find_execution_param(m_instances[i]);
        if (!execution) {
            throw std::runtime_error("Instance " + std::to_string(i) + " has no execution param (corrupt file?)");
        }

        const auto param_index = static_cast<u32>(execution - m_params.data());
        auto [param, keys] = extract_param(param_index);
        auto values = std::get<std::vector<u8>>(param.Values);

        const auto position = std::ranges::find_if(keys, [&](const GUIKey& k) { return k.Data.Bitfield.Frame > flow.ID; }) - keys.begin();
        GUIKey key{};
        key.Data.Bitfield.Frame = flow.ID;
        keys.insert(keys.begin() + position, key);
        values.insert(values.begin() + position, runs ? 1 : 0);
        set_keys(param_index, std::move(keys), std::move(values));
    }

    process.ParamNum = 0;
    process.ParamIndex = get_params_end();
    process.TotalFrameCount = 0;

    m_flow_id = std::max(m_flow_id, flow.ID + 1);
    flow.Type = FlowType::PROCESS;
    flow.FlowProcessIndex = static_cast<u32>(m_flow_processes.size());
    m_flow_processes.push_back(process);
    m_flows.push_back(std::move(flow));
    return static_cast<u32>(m_flows.size() - 1);
}

void GUIFile::erase_process_flow(u32 flow_index) {
    check_index(flow_index, m_flows.size(), "flow");

    const auto flow = m_flows[flow_index];
    if (flow.Type != FlowType::PROCESS) {
        throw std::runtime_error("Flow " + std::to_string(flow_index) + " '" + flow.Name + "' is a " + enum_to_string(flow.Type) +
            " flow, every file has one of those. Only PROCESS flows can be removed");
    }

    check_index(flow.FlowProcessIndex, m_flow_processes.size(), "flow process");
    if (m_flow_processes.size() == 1 && !m_instances.empty()) {
        throw std::runtime_error("Flow " + std::to_string(flow_index) + " '" + flow.Name + "' is the last PROCESS flow, a file with instances needs one");
    }

    for (const auto& instance : m_instances) {
        const auto execution = find_execution_param(instance);
        if (!execution) {
            continue;
        }

        const auto param_index = static_cast<u32>(execution - m_params.data());
        auto [param, keys] = extract_param(param_index);
        auto values = std::get<std::vector<u8>>(param.Values);
        for (auto k = keys.size(); k-- > 0;) {
            if (keys[k].Data.Bitfield.Frame == flow.ID) {
                keys.erase(keys.begin() + static_cast<ptrdiff_t>(k));
                values.erase(values.begin() + static_cast<ptrdiff_t>(k));
            }
        }

        set_keys(param_index, std::move(keys), std::move(values));
    }

    auto& process = m_flow_processes[flow.FlowProcessIndex];
    splice_params(process, 0, process.ParamNum, {});
    m_flow_processes.erase(m_flow_processes.begin() + flow.FlowProcessIndex);
    m_flows.erase(m_flows.begin() + flow_index);

    // FlowProcessIndex of the START flow and FlowIndex of a flow process are the index of another flow or -1
    const Shift flow_shift(flow_index, 1, 0);
    const Shift process_shift(flow.FlowProcessIndex, 1, 0);
    const auto shift_flow_reference = [&](u32& ref) {
        if (ref == flow_index) {
            ref = NONE;
        }

        flow_shift(ref);
    };

    for (auto& f : m_flows) {
        if (f.Type == FlowType::PROCESS) {
            process_shift(f.FlowProcessIndex);
        } else if (f.Type == FlowType::START) {
            shift_flow_reference(f.FlowProcessIndex);
        }
    }

    for (auto& p : m_flow_processes) {
        shift_flow_reference(p.FlowIndex);
    }

    if (is_mhgu()) {
        flow_shift(m_header_mhgu.startFlowIndex);
    } else {
        flow_shift(m_header.startFlowIndex);
    }
}

std::unique_ptr<GUIFile> GUIFile::create(u32 width, u32 height, bool is_3d) {
    auto file = std::make_unique<GUIFile>();

    // The values of the smallest files of the game
    file->m_magic = { 'G', 'U', 'I', '\0' };
    file->m_version = static_cast<u32>(Version::MHW);
    file->m_attr = is_3d ? ATTR_3D : 0;
    file->m_instance_id = 2;
    file->m_flow_id = 3;
    file->m_variable_id = 1;
    file->m_start_instance_index = NONE;
    file->m_header.guiVersion = file->m_version;
    file->m_header.optionBitFlag = 2; // baseZ
    file->set_view_size(width, height);

    file->m_flows.push_back({ .ID = 1, .Type = FlowType::START, .Attr = 0, .Name = "Start", .FlowProcessIndex = NONE });
    file->m_flows.push_back({ .ID = 2, .Type = FlowType::END_0, .Attr = 0, .Name = "End", .FlowProcessIndex = 0 });
    return file;
}

void GUIFile::set_view_size(u32 width, u32 height) {
    if (is_mhgu()) {
        m_header_mhgu.viewSize_Width = width;
        m_header_mhgu.viewSize_Height = height;
    } else {
        m_header.viewSize_Width = width;
        m_header.viewSize_Height = height;
    }
}

void GUIFile::set_start_instance(u32 instance_index) {
    check_index(instance_index, m_instances.size(), "instance");
    if (const auto parent = find_parent_instance(instance_index); parent != -1) {
        throw std::runtime_error("Instance " + std::to_string(instance_index) + " is a child of instance " + std::to_string(parent) +
            ", the start instance has to be one without a parent");
    }

    m_start_instance_index = instance_index;
}
