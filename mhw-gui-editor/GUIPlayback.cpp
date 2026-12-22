#include "pch.h"
#include "GUIPlayback.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace {

constexpr float PI = 3.14159265358979323846f;
constexpr u32 LOOP_ATTR = 1; // GUIObjectSequence::Attr

struct KeyEvent {
    enum Kind { Sequence, Play, Frame };

    float Time;
    Kind What; // events of the same frame are applied in this order
    u32 Value;
};

std::span<const GUIKey> get_keys(const GUIFile& file, const GUIParam& param) {
    const auto& keys = file.keys();
    if (param.KeyIndex >= keys.size()) {
        return {};
    }

    return { keys.data() + param.KeyIndex, std::min<size_t>(param.ValueCount, keys.size() - param.KeyIndex) };
}

template<class T>
std::span<const GUIParam> get_params_of(const GUIFile& file, const T& owner) {
    const auto& params = file.params();
    if (owner.ParamIndex >= params.size()) {
        return {};
    }

    return { params.data() + owner.ParamIndex, std::min<size_t>(owner.ParamNum, params.size() - owner.ParamIndex) };
}

vector4 lerp(const vector4& a, const vector4& b, float t) {
    return { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t };
}

float lerp(float a, float b, float t) {
    return a + (b - a) * t;
}

float hermite(float p0, float p1, float m0, float m1, float t) {
    const float t2 = t * t;
    const float t3 = t2 * t;
    return (2 * t3 - 3 * t2 + 1) * p0 + (t3 - 2 * t2 + t) * m0 + (-2 * t3 + 3 * t2) * p1 + (t3 - t2) * m1;
}

// Calls `callback` with the time of every key frame that is reached within `elapsed` frames. Of a loop only the first and the last
// two rounds are reported: what an event starts is over or restarted by then.
template<class F>
void for_each_key_time(float key_frame, float elapsed, bool loop, float loop_start, float frame_count, F&& callback) {
    const float end = frame_count + 1.0f;
    if (key_frame <= elapsed) {
        callback(key_frame);
    }

    const float period = end - loop_start;
    if (!loop || period <= 0.0f || elapsed < end || key_frame < loop_start) {
        return;
    }

    const auto rounds = static_cast<int>((elapsed - end) / period);
    for (int round = std::max(0, rounds - 1); round <= rounds; ++round) {
        if (const float time = end + static_cast<float>(round) * period + (key_frame - loop_start); time <= elapsed) {
            callback(time);
        }
    }
}

void collect_events(const GUIFile& file, const GUIParam& param, KeyEvent::Kind kind, float elapsed, bool loop, float loop_start,
    float frame_count, std::vector<KeyEvent>& events) {
    const auto keys = get_keys(file, param);

    for (size_t i = 0; i < keys.size(); ++i) {
        u32 value = 0;
        if (const auto* v32 = std::get_if<std::vector<u32>>(&param.Values); v32 && i < v32->size()) {
            value = (*v32)[i];
        } else if (const auto* v8 = std::get_if<std::vector<u8>>(&param.Values); v8 && i < v8->size()) {
            value = (*v8)[i];
        } else {
            continue;
        }

        for_each_key_time(static_cast<float>(keys[i].Data.Bitfield.Frame), elapsed, loop, loop_start, frame_count, [&](float time) {
            events.push_back({ time, kind, value });
        });
    }
}

void sort_events(std::vector<KeyEvent>& events) {
    std::ranges::stable_sort(events, [](const KeyEvent& a, const KeyEvent& b) {
        return a.Time != b.Time ? a.Time < b.Time : a.What < b.What;
    });
}

void apply_params(const GUIFile& file, const GUIObjectSequence& sequence, float elapsed, PropertyList& properties) {
    const float frame = playback::wrap_frame(elapsed, (sequence.Attr & LOOP_ATTR) != 0, sequence.LoopStart, sequence.FrameCount);

    for (const auto& param : get_params_of(file, sequence)) {
        if (const auto value = playback::evaluate_param(file, param, frame)) {
            properties.add(*value);
        }
    }
}

// Splits "quest_list_main" into its parts, in lower case
std::vector<std::string> split_flow_name(const std::string& name) {
    std::vector<std::string> tokens(1);
    for (const char c : name) {
        if (c == '_') {
            tokens.emplace_back();
        } else {
            tokens.back() += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
    }

    return tokens;
}

} // namespace

void PropertyList::add(const GUIInitParam& param) {
    Entry entry{ .Name = param.Name, .Type = param.Type };

    switch (param.Type) {
    case ParamType::VECTOR:
        entry.ValueVector = param.ValueVector;
        break;
    case ParamType::BOOL:
        entry.Value32 = param.ValueBool ? 1 : 0;
        break;
    default:
        entry.Value32 = param.Value32;
        entry.ValueFloat = param.ValueFloat;
        break;
    }

    m_entries.push_back(entry);
}

const PropertyList::Entry* PropertyList::find(std::string_view name) const {
    for (auto it = m_entries.rbegin(); it != m_entries.rend(); ++it) {
        if (it->Name == name) {
            return &*it;
        }
    }

    return nullptr;
}

float PropertyList::get_float(std::string_view name, float default_value) const {
    const auto entry = find(name);
    return entry ? entry->ValueFloat : default_value;
}

u32 PropertyList::get_u32(std::string_view name, u32 default_value) const {
    const auto entry = find(name);
    return entry ? entry->Value32 : default_value;
}

bool PropertyList::get_bool(std::string_view name, bool default_value) const {
    const auto entry = find(name);
    return entry ? entry->Value32 != 0 : default_value;
}

const vector4* PropertyList::get_vector(std::string_view name) const {
    const auto entry = find(name);
    return entry && entry->Type == ParamType::VECTOR ? &entry->ValueVector : nullptr;
}

namespace playback {

// See 0x1422ee840. The key that counts is the last one at or before the (whole) frame, its mode says how to get to the next one.
std::optional<PropertyList::Entry> evaluate_param(const GUIFile& file, const GUIParam& param, float frame) {
    const auto keys = get_keys(file, param);
    const float whole_frame = std::floor(frame);

    size_t count = 0; // keys that were reached
    while (count < keys.size() && static_cast<float>(keys[count].Data.Bitfield.Frame) <= whole_frame) {
        ++count;
    }

    if (count == 0) {
        return std::nullopt;
    }

    const size_t i = count - 1;
    const bool has_next = i + 1 < keys.size();
    const auto mode = keys[i].Data.Named.Mode;
    const auto key_frame = static_cast<float>(keys[i].Data.Bitfield.Frame);

    float t = 0.0f;
    if (has_next) {
        const float length = static_cast<float>(keys[i + 1].Data.Bitfield.Frame) - key_frame;
        t = length > 0.0f ? (frame - key_frame) / length : 0.0f;
    }

    // Position between the two keys, for the modes that are a plain interpolation
    std::optional<float> ratio;
    if (has_next) {
        switch (mode) {
        case KeyMode::LINEAR_0: ratio = t; break;
        case KeyMode::EASEIN: ratio = std::sin(t * PI * 0.5f - PI * 0.5f) + 1.0f; break;
        case KeyMode::EASEOUT: ratio = std::sin(t * PI * 0.5f); break;
        case KeyMode::HERMITE2: ratio = keys[i].Curve.get(t); break;
        default: break;
        }
    }

    const bool is_offset = mode == KeyMode::OFFSET_0 || mode == KeyMode::OFFSET_F_0;
    const bool is_spline = has_next && mode == KeyMode::HERMITE_0;

    // The neighbours of the segment for the spline, clamped to the first / last key
    const size_t previous = i > 0 ? i - 1 : i;
    const size_t next = has_next ? i + 1 : i;
    const size_t after_next = std::min(i + 2, keys.size() - 1);

    PropertyList::Entry result{ .Name = param.Name, .Type = param.Type };

    if (const auto* floats = std::get_if<std::vector<f32>>(&param.Values)) {
        if (floats->size() < keys.size()) {
            return std::nullopt;
        }

        const auto& v = *floats;
        result.ValueFloat = v[i];

        if (is_spline) {
            result.ValueFloat = hermite(v[i], v[next], (v[next] - v[previous]) * 0.5f, (v[after_next] - v[i]) * 0.5f, t);
        } else if (is_offset) {
            result.ValueFloat = v[i] + (frame - key_frame);
        } else if (ratio) {
            result.ValueFloat = lerp(v[i], v[next], *ratio);
        }

        result.Value32 = std::bit_cast<u32>(result.ValueFloat);
    } else if (const auto* vectors = std::get_if<std::vector<vector4>>(&param.Values)) {
        if (vectors->size() < keys.size()) {
            return std::nullopt;
        }

        const auto& v = *vectors;
        result.ValueVector = v[i];

        if (is_spline) {
            const auto component = [&](float vector4::*c) {
                return hermite(v[i].*c, v[next].*c, (v[next].*c - v[previous].*c) * 0.5f, (v[after_next].*c - v[i].*c) * 0.5f, t);
            };

            result.ValueVector = { component(&vector4::x), component(&vector4::y), component(&vector4::z), component(&vector4::w) };
        } else if (ratio) {
            result.ValueVector = lerp(v[i], v[next], *ratio);
        }
    } else if (const auto* ints = std::get_if<std::vector<u32>>(&param.Values)) {
        if (ints->size() < keys.size()) {
            return std::nullopt;
        }

        const auto& v = *ints;
        result.Value32 = v[i];

        // Everything else that is stored as an integer is an ID
        if (param.Type == ParamType::INT) {
            const auto from = static_cast<s32>(v[i]);

            if (is_offset) {
                result.Value32 = static_cast<u32>(from + static_cast<s32>(frame - key_frame));
            } else if (is_spline || (ratio && mode != KeyMode::HERMITE2)) {
                const float r = is_spline ? t : *ratio;
                result.Value32 = static_cast<u32>(static_cast<s32>(lerp(static_cast<float>(from), static_cast<float>(static_cast<s32>(v[next])), r)));
            }
        }

        result.ValueFloat = std::bit_cast<f32>(result.Value32);
    } else if (const auto* bytes = std::get_if<std::vector<u8>>(&param.Values)) {
        if (bytes->size() < keys.size()) {
            return std::nullopt;
        }

        result.Value32 = (*bytes)[i];
    } else {
        return std::nullopt;
    }

    return result;
}

float wrap_frame(float elapsed, bool loop, float loop_start, float frame_count) {
    const float end = frame_count + 1.0f;
    if (!loop || elapsed < end) {
        return elapsed;
    }

    const float period = end - loop_start;
    return period > 0.0f ? loop_start + std::fmod(elapsed - end, period) : frame_count;
}

std::optional<u32> find_sequence(const GUIFile& file, const GUIAnimation& animation, u32 sequence_id) {
    for (u32 i = 0; i < animation.SequenceNum && animation.SequenceIndex + i < file.sequences().size(); ++i) {
        if (file.sequences()[animation.SequenceIndex + i].ID == sequence_id) {
            return i;
        }
    }

    return std::nullopt;
}

const GUIObjectSequence* get_object_sequence(const GUIFile& file, const GUIObject& object, u32 sequence) {
    const auto index = static_cast<size_t>(object.ObjectSequenceIndex) + sequence;
    return index < file.object_sequences().size() ? &file.object_sequences()[index] : nullptr;
}

PropertyList evaluate_object(GUIFile& file, const GUIObject& object, const AnimationPlayback& playback) {
    PropertyList properties;
    for (const auto& param : file.get_init_params(object)) {
        properties.add(param);
    }

    if (playback.is_rest()) {
        return properties;
    }

    // Setting a sequence resets every object but the cGUIObjChildAnimationRoots, these keep what earlier sequences did (0x142344e10)
    const size_t first = object.Type == ObjectType::cGUIObjChildAnimationRoot ? 0 : playback.History.size() - 1;

    // Time doesn't pass for objects with FixFrame (cGUIObjRoot::msgPlay, 0x142341fd0)
    const bool fix_frame = properties.get_bool("FixFrame", false);

    for (size_t i = 0; i < playback.History.size(); ++i) {
        const auto& item = playback.History[i];

        const auto* sequence = i >= first ? get_object_sequence(file, object, item.Sequence) : nullptr;
        if (!sequence) {
            continue;
        }

        for (const auto& param : file.get_init_params(*sequence)) {
            properties.add(param);
        }

        apply_params(file, *sequence, fix_frame ? playback.FixFrame : item.Elapsed, properties);
    }

    return properties;
}

AnimationPlayback evaluate_child_animation(GUIFile& file, const GUIObject& object, const AnimationPlayback& playback,
    const GUIFile& child_file, const GUIAnimation& child_animation) {
    AnimationPlayback result;
    if (playback.is_rest()) {
        return result;
    }

    bool playing = true;
    const auto fix_param = file.find_init_param(object, "FixFrame");
    const bool fix_frame = fix_param && fix_param->Value32 != 0;

    const auto apply = [&](KeyEvent::Kind kind, u32 value) {
        switch (kind) {
        case KeyEvent::Sequence:
            // Setting the sequence that already plays does nothing
            if (const auto sequence = find_sequence(child_file, child_animation, value);
                sequence && (result.History.empty() || result.History.back().Sequence != *sequence)) {
                result.History.push_back({ *sequence, 0.0f });
            }
            break;
        case KeyEvent::Play:
            playing = value != 0;
            break;
        case KeyEvent::Frame:
            if (!result.History.empty()) {
                result.History.back().Elapsed = static_cast<float>(value);
            }
            break;
        }
    };

    const auto apply_init_params = [&](std::span<GUIInitParam> params) {
        for (const auto& param : params) {
            if (param.Name == "ChildSequenceId") {
                apply(KeyEvent::Sequence, param.Value32);
            } else if (param.Name == "ChildAnimPlay") {
                apply(KeyEvent::Play, param.ValueBool ? 1 : 0);
            }
        }
    };

    apply_init_params(file.get_init_params(object));

    for (const auto& item : playback.History) {
        const auto* sequence = get_object_sequence(file, object, item.Sequence);
        if (!sequence) {
            continue;
        }

        apply_init_params(file.get_init_params(*sequence));

        std::vector<KeyEvent> events;
        for (const auto& param : get_params_of(file, *sequence)) {
            const auto collect = [&](KeyEvent::Kind kind) {
                // The child animation of a FixFrame object still runs, but the object never gets to its later keys
                collect_events(file, param, kind, fix_frame ? playback.FixFrame : item.Elapsed, (sequence->Attr & LOOP_ATTR) != 0, sequence->LoopStart, sequence->FrameCount, events);
            };

            if (param.Name == "ChildSequenceId") {
                collect(KeyEvent::Sequence);
            } else if (param.Name == "ChildAnimPlay") {
                collect(KeyEvent::Play);
            } else if (param.Name == "ChildAnimFrame") {
                collect(KeyEvent::Frame);
            }
        }

        sort_events(events);
        if (fix_frame) {
            std::ranges::for_each(events, [](KeyEvent& event) { event.Time = 0.0f; });
        }

        float now = 0.0f;
        const auto advance = [&](float time) {
            if (playing && !result.History.empty()) {
                result.History.back().Elapsed += time - now;
            }

            now = time;
        };

        for (const auto& event : events) {
            advance(event.Time);
            apply(event.What, event.Value);
        }

        advance(item.Elapsed);
    }

    return result;
}

const GUIFlowProcess* get_flow_process(const GUIFile& file, u32 flow_index) {
    if (flow_index >= file.flows().size() || file.flows()[flow_index].Type != FlowType::PROCESS) {
        return nullptr;
    }

    const auto index = file.flows()[flow_index].FlowProcessIndex;
    return index < file.flow_processes().size() ? &file.flow_processes()[index] : nullptr;
}

std::vector<InstancePlayback> evaluate_instances(GUIFile& file, std::span<const FlowPhase> flows) {
    std::vector<InstancePlayback> result(file.instances().size());

    // The params of a flow process by the instance they animate
    std::vector<std::multimap<u32, const GUIParam*>> flow_params(flows.size());
    for (size_t i = 0; i < flows.size(); ++i) {
        if (const auto* process = get_flow_process(file, flows[i].FlowIndex)) {
            for (const auto& param : get_params_of(file, *process)) {
                flow_params[i].emplace(param.ParentID, &param);
            }
        }
    }

    for (size_t index = 0; index < result.size(); ++index) {
        const auto& instance = file.instances()[index];
        auto& state = result[index];

        for (const auto& param : file.get_init_params(instance)) {
            state.Properties.add(param);
        }

        const float speed = state.Properties.get_float("Speed", 1.0f);

        const auto set_sequence = [&](u32 id) {
            if (state.Sequences.empty() || state.Sequences.back().first != id) {
                state.Sequences.emplace_back(id, 0.0f);
            }
        };

        if (const auto sequence = state.Properties.find("SequenceId"); sequence && sequence->Value32 != 0xFFFFFFFF) {
            set_sequence(sequence->Value32);
        }

        if (flows.empty()) {
            state.Executing = true;
            continue;
        }

        const auto* execution = file.find_execution_param(instance);

        for (size_t i = 0; i < flows.size(); ++i) {
            const auto& flow = flows[i];
            const auto* process = get_flow_process(file, flow.FlowIndex);
            if (!process) {
                continue;
            }

            state.Executing = true;
            if (execution) {
                const auto keys = get_keys(file, *execution);
                const auto* values = std::get_if<std::vector<u8>>(&execution->Values);
                const u32 flow_id = file.flows()[flow.FlowIndex].ID;

                for (size_t k = 0; values && k < keys.size() && k < values->size(); ++k) {
                    if (keys[k].Data.Bitfield.Frame == flow_id) {
                        state.Executing = (*values)[k] != 0;
                    }
                }
            }

            const bool loop = process->LoopData.IsLoop != 0;
            const auto loop_start = static_cast<float>(process->LoopData.LoopStart);
            const auto frame_count = static_cast<float>(process->TotalFrameCount);

            std::vector<KeyEvent> events;
            const auto [begin, end] = flow_params[i].equal_range(instance.ID);

            for (auto it = begin; it != end; ++it) {
                const auto& param = *it->second;
                if (const auto value = evaluate_param(file, param, wrap_frame(flow.Duration, loop, loop_start, frame_count))) {
                    state.Properties.add(*value);
                }

                if (param.Name == "SequenceId") {
                    collect_events(file, param, KeyEvent::Sequence, flow.Duration, loop, loop_start, frame_count, events);
                }
            }

            sort_events(events);

            // The animation only advances while the instance is executing
            float now = 0.0f;
            const auto advance = [&](float time) {
                if (state.Executing && !state.Sequences.empty()) {
                    state.Sequences.back().second += (time - now) * speed;
                }

                now = time;
            };

            for (const auto& event : events) {
                advance(event.Time);
                set_sequence(event.Value);
            }

            advance(flow.Duration);
        }
    }

    return result;
}

std::optional<u32> find_main_flow(const GUIFile& file) {
    // In this order: a flow called "main", the first one (by ID) that has it in its name (quest_list_main), one that doesn't hide
    // the window again, any
    std::optional<u32> partial_match, visible, any;

    for (u32 i = 0; i < file.flows().size(); ++i) {
        if (!get_flow_process(file, i)) {
            continue;
        }

        const auto tokens = split_flow_name(file.flows()[i].Name);
        const auto has = [&](const char* token) { return std::ranges::find(tokens, token) != tokens.end(); };

        if (tokens.size() == 1 && has("main")) {
            return i;
        }

        if (has("main") && (!partial_match || file.flows()[i].ID < file.flows()[*partial_match].ID)) {
            partial_match = i;
        }

        if (!visible && !has("out") && !has("prev")) {
            visible = i;
        }

        if (!any) {
            any = i;
        }
    }

    return partial_match ? partial_match : visible ? visible : any;
}

std::optional<u32> find_intro_flow(const GUIFile& file, u32 flow_index) {
    auto tokens = split_flow_name(file.flows()[flow_index].Name);

    const auto main = std::ranges::find(tokens, "main");
    if (main == tokens.end()) {
        return std::nullopt;
    }

    *main = "in";

    for (u32 i = 0; i < file.flows().size(); ++i) {
        if (get_flow_process(file, i) && split_flow_name(file.flows()[i].Name) == tokens) {
            return i;
        }
    }

    return std::nullopt;
}

} // namespace playback
