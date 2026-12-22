#pragma once

#include "dti_types.h"
#include "BinaryReader.h"
#include "BinaryWriter.h"
#include "Settings.h"

#include "GUIAnimation.h"
#include "GUISequence.h"
#include "GUIObject.h"
#include "GUIObjectSequence.h"
#include "GUIInitParam.h"
#include "GUIParam.h"
#include "GUIKey.h"
#include "GUIInstance.h"
#include "GUIFlow.h"
#include "GUIFlowProcess.h"
#include "GUITexture.h"
#include "GUIFontFilter.h"
#include "GUIMessage.h"
#include "GUIResource.h"
#include "GUIGeneralResource.h"
#include "GUIVertex.h"
#include "GUIFileData.h"

#include <array>
#include <vector>


class GUIEditor;

class GUIFile {
public:
	GUIFile();

	// An empty MHW file: no animations or instances, only the START and END_0 flow. It takes a PROCESS flow, an animation and a root
	// instance to show something.
	[[nodiscard]] static std::unique_ptr<GUIFile> create(u32 width, u32 height, bool is_3d);

	void load_from(BinaryReader& stream);
    void load_resources(
		const std::string& chunk_path, 
		const std::string& native_path,
        const std::string& arcfs_path,
		ID3D11Device* device, 
		ID3D11DeviceContext* context
	);

	void run_data_usage_analysis(bool log_overlapping_offsets = false) const;

    void save_to(BinaryWriter& stream, const Settings& settings) const;

	enum class Version {
		MHW = 144150,
		MHGU = 141077,
	};

	Version get_version() const { return static_cast<Version>(m_header.guiVersion); }
    bool is_mhgu() const { return get_version() == Version::MHGU; }

	// Objects / instances of files with this bit in header.attr have 3D rotations, see GUIParamTemplates.h (MHW only)
	static constexpr u32 ATTR_3D = 2;
	bool is_3d() const { return !is_mhgu() && (m_attr & ATTR_3D) != 0; }

    void insert_animation(GUIAnimation anim, s32 index = -1, bool update_indices = true);
    void insert_sequence(GUISequence seq, s32 index = -1, bool update_indices = true);
    void insert_object(GUIObject obj, s32 index = -1, bool update_indices = true);
    void insert_object_sequence(GUIObjectSequence objseq, s32 index = -1, bool update_indices = true);
    void insert_init_param(GUIInitParam param, s32 index = -1, bool update_indices = true);
    void insert_param(GUIParam param, s32 index = -1, bool update_indices = true);
    void insert_key(GUIKey key, s32 index = -1, bool update_indices = true);
    void insert_instance(GUIInstance inst, s32 index = -1, bool update_indices = true);
    void insert_flow(GUIFlow flow, s32 index = -1, bool update_indices = true);
    void insert_flow_process(GUIFlowProcess flow, s32 index = -1, bool update_indices = true);
    void insert_texture(GUITexture tex, s32 index = -1, bool update_indices = true);
    void insert_font_filter(std::shared_ptr<GUIFontFilter> filter, s32 index = -1, bool update_indices = true);

	[[nodiscard]] u32 get_width() const {
        return is_mhgu() ? m_header_mhgu.viewSize_Width : m_header.viewSize_Width;
	}

	[[nodiscard]] u32 get_height() const {
		return is_mhgu() ? m_header_mhgu.viewSize_Height : m_header.viewSize_Height;
	}

    void erase_keys(u32 index, u32 count = 1, bool update_indices = true);

	// -----------------------------------------------------------------------------------------------------------------
	// Structural edits (GUIFileEdit.cpp). They keep every index between the tables valid, unlike the insert_* functions above
	// that only shift the most common ones. References by ID (textures, resources, animations, ...) are the caller's business.
	// They throw std::runtime_error for arguments that don't fit the file.
	// References / pointers into the tables are invalid afterwards.
	// -----------------------------------------------------------------------------------------------------------------

	// Replaces `erase` init params of an object / instance / object sequence, starting with its `first`th one, by `items`
	void splice_init_params(GUIObject& owner, u32 first, u32 erase, std::vector<GUIInitParam> items);
	void splice_init_params(GUIInstance& owner, u32 first, u32 erase, std::vector<GUIInitParam> items);
	void splice_init_params(GUIObjectSequence& owner, u32 first, u32 erase, std::vector<GUIInitParam> items);

	// The same for the animated params (with their keys) of an object sequence / flow process
	void splice_params(GUIObjectSequence& owner, u32 first, u32 erase, std::vector<GUIParamData> items);
	void splice_params(GUIFlowProcess& owner, u32 first, u32 erase, std::vector<GUIParamData> items);

	// Replaces all keys and values of a param, there has to be one value per key (at most 255)
	void set_keys(u32 param_index, std::vector<GUIKey> keys, GUIParam::ParamVariant values);

	[[nodiscard]] GUIParamData extract_param(u32 param_index) const;
	[[nodiscard]] GUIObjectData extract_object(u32 object_index, bool children = true) const;
	[[nodiscard]] GUIAnimationData extract_animation(u32 animation_index) const;
	[[nodiscard]] GUIInstanceData extract_instance(u32 instance_index, bool children = true) const;

	// Adds an object (with its children) below `parent`, in front of its child `before` (-1 = as the last child).
	// The data needs one object sequence per sequence of the parent's animation.
	GUIInsertResult insert_object_tree(u32 parent, s32 before, const GUIObjectData& data);
	GUIInsertResult insert_animation_tree(const GUIAnimationData& data);
	// parent -1 = next to the root instance. Flows of the data that don't exist in this file are skipped, for flows that the
	// data doesn't know the execution param is the one of the parent (true without a parent). It is always true for flows that
	// animate the instance.
	GUIInsertResult insert_instance_tree(s32 parent, s32 before, const GUIInstanceData& data);

	// These remove everything below as well. The root object of an animation can only be removed with the animation.
	void erase_object_tree(u32 object_index);
	void erase_animation_tree(u32 animation_index);
	void erase_instance_tree(u32 instance_index);

	// Adds a sequence to an animation, i.e. to the sequence table and one object sequence to every object of the animation. They are
	// empty or copies of the ones of the sequence at `copy_from` (its position in the animation, not in the table).
	// The sequences of an animation are sorted by ID, that decides about the position. Returns the index in the sequence table.
	u32 add_animation_sequence(u32 animation_index, const GUISequence& sequence, s32 copy_from = -1);
	// `position` is the one in the animation. The last sequence of an animation can't be removed.
	void erase_animation_sequence(u32 animation_index, u32 position);

	// The quads of a cGUIObjTextureSet. Setting them keeps vertices, extend data and the vertex index of the other sets in sync.
	// Not for MHGU files.
	[[nodiscard]] std::vector<GUIQuad> get_quads(u32 object_index) const;
	void set_quads(u32 object_index, const std::vector<GUIQuad>& quads);

	// Sets TotalFrameCount of the flow processes to the last key frame of their params. insert_instance_tree() / erase_instance_tree()
	// do it on their own, call it after splice_params() / set_keys() on a flow process.
	void update_flow_frame_counts();

	// Adds a PROCESS flow with its (still empty) flow process, `runs` is its value in the execution params of the instances.
	// The ID is replaced if it is taken. Returns the index of the flow.
	u32 insert_process_flow(GUIFlow flow, GUIFlowProcess process, bool runs = true);
	// A file with instances has to keep one PROCESS flow
	void erase_process_flow(u32 flow_index);

	void set_view_size(u32 width, u32 height);
	void set_start_instance(u32 instance_index); // has to be a root instance

	// Position of the animation an object belongs to, -1 if there is none
	[[nodiscard]] s32 find_object_animation(u32 object_index) const;
	[[nodiscard]] s32 find_parent_object(u32 object_index) const;
	[[nodiscard]] s32 find_parent_instance(u32 instance_index) const;

	// The execution param of an instance: a nameless BOOL param with one key per PROCESS flow (Frame = flow ID, ascending) that
	// tells whether the instance runs in that flow. Null if there is none (corrupt file).
	[[nodiscard]] const GUIParam* find_execution_param(const GUIInstance& instance) const;
	[[nodiscard]] u32 get_execution_param_start() const {
		return is_mhgu() ? m_header_mhgu.instExeParamOffset : static_cast<u32>(m_header.instanceParamEntryStartIndex);
	}

	// Sets what an object says about its object sequences: AnimateParamNum (sum of their ParamNum), the Use flag of its init params
	// (set if one of them has a param or init param with that name) and the counts of its animation. insert_*_tree() does this on
	// its own, call it after splice_params() / splice_init_params() on an object or its object sequences.
	void update_animated_params(u32 object_index);

	// Recounts ObjectNum / DrawableObjectNum / AnimateParamNum
	void update_animation_counts(u32 animation_index);

	// Objects the engine counts as drawable: everything but Root, Null and HitRect
	[[nodiscard]] static bool is_drawable(ObjectType type);

	// Sets the `Index` member of every animation / object / sequence / ... to its position in the file
	void update_indices();

	// Read access to the parsed data
	[[nodiscard]] u32 get_attr() const { return m_attr; }
	[[nodiscard]] time_t get_revision_time() const { return m_revision_time; }
	[[nodiscard]] u32 get_start_instance_index() const { return m_start_instance_index; }
	[[nodiscard]] u32 get_start_flow_index() const { return static_cast<u32>(is_mhgu() ? m_header_mhgu.startFlowIndex : m_header.startFlowIndex); }
	[[nodiscard]] u32 get_next_instance_id() const { return m_instance_id; } // the IDs the next new instance / flow gets
	[[nodiscard]] u32 get_next_flow_id() const { return m_flow_id; }

	[[nodiscard]] const std::vector<GUIAnimation>& animations() const { return m_animations; }
	[[nodiscard]] std::vector<GUIAnimation>& animations() { return m_animations; }
	[[nodiscard]] const std::vector<GUISequence>& sequences() const { return m_sequences; }
	[[nodiscard]] std::vector<GUISequence>& sequences() { return m_sequences; }
	[[nodiscard]] const std::vector<GUIObject>& objects() const { return m_objects; }
	[[nodiscard]] std::vector<GUIObject>& objects() { return m_objects; }
	[[nodiscard]] const std::vector<GUIObjectSequence>& object_sequences() const { return m_obj_sequences; }
	[[nodiscard]] std::vector<GUIObjectSequence>& object_sequences() { return m_obj_sequences; }
	[[nodiscard]] const std::vector<GUIInitParam>& init_params() const { return m_init_params; }
	[[nodiscard]] std::vector<GUIInitParam>& init_params() { return m_init_params; }
	[[nodiscard]] const std::vector<GUIParam>& params() const { return m_params; }
	[[nodiscard]] std::vector<GUIParam>& params() { return m_params; }
	[[nodiscard]] const std::vector<GUIKey>& keys() const { return m_keys; }
	[[nodiscard]] std::vector<GUIKey>& keys() { return m_keys; }
	[[nodiscard]] const std::vector<GUIInstance>& instances() const { return m_instances; }
	[[nodiscard]] std::vector<GUIInstance>& instances() { return m_instances; }
	[[nodiscard]] const std::vector<GUIFlow>& flows() const { return m_flows; }
	[[nodiscard]] std::vector<GUIFlow>& flows() { return m_flows; }
	[[nodiscard]] const std::vector<GUIFlowProcess>& flow_processes() const { return m_flow_processes; }
	[[nodiscard]] std::vector<GUIFlowProcess>& flow_processes() { return m_flow_processes; }
	[[nodiscard]] const std::vector<GUITexture>& textures() const { return m_textures; }
	[[nodiscard]] std::vector<GUITexture>& textures() { return m_textures; }
	[[nodiscard]] const std::vector<std::shared_ptr<GUIFontFilter>>& font_filters() const { return m_font_filters; }
	[[nodiscard]] std::vector<std::shared_ptr<GUIFontFilter>>& font_filters() { return m_font_filters; }
	[[nodiscard]] const std::vector<GUIMessage>& messages() const { return m_messages; }
	[[nodiscard]] const std::vector<GUIResource>& resources() const { return m_resources; }
	[[nodiscard]] std::vector<GUIResource>& resources() { return m_resources; }
	[[nodiscard]] const std::vector<GUIGeneralResource>& general_resources() const { return m_general_resources; }
	[[nodiscard]] std::vector<GUIGeneralResource>& general_resources() { return m_general_resources; }
	[[nodiscard]] const std::vector<GUIVertex>& vertices() const { return m_vertices; }
	[[nodiscard]] std::vector<GUIVertex>& vertices() { return m_vertices; }

    template<class T> [[nodiscard]] u32 get_unused_id(const std::vector<T>& vec) const {
        return std::ranges::max_element(vec, [](const T& a, const T& b) { return a.ID < b.ID; })->ID + 1;
    }

	template<class T>
    GUIParam* find_param(const T& thing, std::string_view name) {
        const auto params = get_params(thing);
        const auto p = std::ranges::find_if(params, [&](const GUIParam& param) {
            return param.Name == name;
        });

        return p != params.end() ? &*p : nullptr;
    }

	template<class T>
    GUIInitParam* find_init_param(const T& thing, std::string_view name) {
		const auto init_params = get_init_params(thing);
		const auto p = std::ranges::find_if(init_params, [&](const GUIInitParam& param) {
			return param.Name == name;
		});

		return p != init_params.end() ? &*p : nullptr;
    }

	template<class T>
    std::span<GUIParam> get_params(const T& thing) {
        return std::span<GUIParam>(
            m_params.data() + thing.ParamIndex,
            thing.ParamNum
        );
    }

	template<class T>
    std::span<GUIInitParam> get_init_params(const T& thing) {
        return std::span<GUIInitParam>(
            m_init_params.data() + thing.InitParamIndex,
            thing.InitParamNum
        );
    }

	friend class GUIEditor;
	friend class Editor;

private:
    u32 get_animation_object_count(u32 anim_index) const;

	void set_execution_param_start(u32 index);
	void update_root_instances();
	[[nodiscard]] u32 get_params_end() const; // end of the params in front of the execution params
	template<class T> void splice_init_params_of(T& owner, u32 first, u32 erase, std::vector<GUIInitParam> items);
	template<class T> void splice_params_of(T& owner, u32 first, u32 erase, std::vector<GUIParamData> items);
	void splice_object_sequences(u32 index, u32 erase, std::vector<GUIObjectSequence> items);
	void splice_objects(u32 index, u32 erase, std::vector<GUIObject> items);
	void place_objects(u32 position, u32 animation_index, const GUIObjectData& data, GUIInsertResult& result);
	void erase_object_data(u32 object_index, u32 sequence_count);

private:
	union {
		GUIHeader m_header{};
		GUIHeaderMHGU m_header_mhgu;
	};

	std::array<char, 4> m_magic{};
	u32 m_version = 0;
	u32 m_attr = 0;
	time_t m_revision_time = 0;
	u32 m_instance_id = 0;
	u32 m_flow_id = 0;
	u32 m_variable_id = 0;
	u32 m_start_instance_index = 0;

	std::vector<GUIAnimation> m_animations;
	std::vector<GUISequence> m_sequences;
	std::vector<GUIObject> m_objects;
	std::vector<GUIObjectSequence> m_obj_sequences;
	std::vector<GUIInitParam> m_init_params;
	std::vector<GUIParam> m_params;
	std::vector<GUIKey> m_keys;
	std::vector<GUIInstance> m_instances;
	std::vector<GUIFlow> m_flows;
	std::vector<GUIFlowProcess> m_flow_processes;
	std::vector<GUITexture> m_textures;
	std::vector<std::shared_ptr<GUIFontFilter>> m_font_filters;
	std::vector<GUIMessage> m_messages;
	std::vector<GUIResource> m_resources;
	std::vector<GUIGeneralResource> m_general_resources;
    std::vector<GUIVertex> m_vertices;
	std::vector<size_t> m_root_instances;
};

