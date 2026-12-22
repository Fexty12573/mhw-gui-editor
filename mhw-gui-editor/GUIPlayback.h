#pragma once

#include "GUIFile.h"

#include <optional>
#include <span>
#include <string_view>
#include <vector>


// Evaluates what the engine does over time: the params of object sequences and flow processes, which sequence an animation plays
// and for how long, which instances run in a flow. No rendering in here, GUIPreviewRenderer draws the result.
// Where the rules come from is written down in docs/mhw-gui-preview-notes.md. MHW only.

// The state of an object / instance: init params in file order, followed by everything that overrode them later on. Assignments are
// kept in order instead of being merged, because some properties write to the same thing (VertexColor, VertexColorUp, ...).
class PropertyList {
public:
	struct Entry {
		std::string_view Name; // points into the GUIFile
		ParamType Type = ParamType::UNKNOWN;
		u32 Value32 = 0;
		f32 ValueFloat = 0.0f;
		vector4 ValueVector = {};
	};

	void add(const Entry& entry) { m_entries.push_back(entry); }
	void add(const GUIInitParam& param);

	// The last assignment counts
	[[nodiscard]] const Entry* find(std::string_view name) const;
	[[nodiscard]] float get_float(std::string_view name, float default_value) const;
	[[nodiscard]] u32 get_u32(std::string_view name, u32 default_value) const;
	[[nodiscard]] bool get_bool(std::string_view name, bool default_value) const;
	[[nodiscard]] const vector4* get_vector(std::string_view name) const;

	[[nodiscard]] const std::vector<Entry>& entries() const { return m_entries; }

private:
	std::vector<Entry> m_entries;
};

// Which sequences an animation has played and for how many frames. An empty history is the rest state: only the init params of the
// objects count, no sequence was ever set.
struct AnimationPlayback {
	struct Item {
		u32 Sequence = 0;		// position in the animation, not the ID
		float Elapsed = 0.0f;	// frames since it was set
	};

	std::vector<Item> History; // the last one is the current one

	// Objects with FixFrame aren't animated over time. The game sets their frame, e.g. to the length of a scroll bar.
	float FixFrame = 0.0f;

	[[nodiscard]] bool is_rest() const { return History.empty(); }
};

// What an instance does at the end of the simulated flows
struct InstancePlayback {
	PropertyList Properties;
	bool Executing = false;
	std::vector<std::pair<u32, float>> Sequences; // sequence ID, elapsed frames
};

// One flow of the timeline
struct FlowPhase {
	u32 FlowIndex = 0;
	float Duration = 0.0f;
};

namespace playback {

// Animations are evaluated at this frame to find out how they end. Larger than any frame count (s16), but floats still have a
// precision of 1/128 there.
inline constexpr float END_OF_TIME = 100000.0f;

// Value of an animated param at a frame, nothing if no key was reached yet
[[nodiscard]] std::optional<PropertyList::Entry> evaluate_param(const GUIFile& file, const GUIParam& param, float frame);

// Frame inside a sequence / flow process after `elapsed` frames
[[nodiscard]] float wrap_frame(float elapsed, bool loop, float loop_start, float frame_count);

// Position of a sequence in the animation, nothing if the animation doesn't have it
[[nodiscard]] std::optional<u32> find_sequence(const GUIFile& file, const GUIAnimation& animation, u32 sequence_id);

[[nodiscard]] const GUIObjectSequence* get_object_sequence(const GUIFile& file, const GUIObject& object, u32 sequence);

[[nodiscard]] PropertyList evaluate_object(GUIFile& file, const GUIObject& object, const AnimationPlayback& playback);

// What the child animation of a cGUIObjChildAnimationRoot does while its parent plays `playback`
[[nodiscard]] AnimationPlayback evaluate_child_animation(GUIFile& file, const GUIObject& object, const AnimationPlayback& playback,
	const GUIFile& child_file, const GUIAnimation& child_animation);

// Runs the flows one after the other. The result is parallel to file.instances(). Without flows every instance is executing.
[[nodiscard]] std::vector<InstancePlayback> evaluate_instances(GUIFile& file, std::span<const FlowPhase> flows);

[[nodiscard]] const GUIFlowProcess* get_flow_process(const GUIFile& file, u32 flow_index);

// The flow that shows the finished window, nothing if the file has no PROCESS flow
[[nodiscard]] std::optional<u32> find_main_flow(const GUIFile& file);

// The flow that leads to `flow_index` (main -> in, quest_main -> quest_in), nothing if there is none
[[nodiscard]] std::optional<u32> find_intro_flow(const GUIFile& file, u32 flow_index);

} // namespace playback
