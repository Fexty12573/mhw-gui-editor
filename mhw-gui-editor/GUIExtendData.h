#pragma once

#include "GUITypes.h"
#include "BinaryReader.h"
#include "BinaryWriter.h"
#include "dti_types.h"

struct GUIRect {
    f32 Left, Top, Right, Bottom;
};

struct GUIExtendData {
    static GUIExtendData read(BinaryReader& reader, ObjectType type, s64 offset, const GUIHeader& header);
    static GUIExtendData read_mhgu(BinaryReader& reader, ObjectType type, s64 offset, const GUIHeaderMHGU& header);

    void write(KeyValueBuffers& kv_buffers, ObjectType type) const;
    void write_mhgu(KeyValueBuffers& kv_buffers, ObjectType type) const;

    union {
        struct {
            s32 GUIResourceId;
            s32 AnimationId;
            u64 _pad;

            template<typename T> [[nodiscard]] T* begin() { return reinterpret_cast<T*>(&GUIResourceId); }
            template<typename T> [[nodiscard]] const T* begin() const { return reinterpret_cast<const T*>(&GUIResourceId); }
            template<typename T> [[nodiscard]] T* end() { return reinterpret_cast<T*>(&AnimationId) + 1; }
            template<typename T> [[nodiscard]] const T* end() const { return reinterpret_cast<const T*>(&AnimationId) + 1; }
        } ChildAnimationRoot;

        struct {
            u32 DataNum;
            u32 VertexIndex;
            float Data[2];
            u32 _pad;

            template<typename T> [[nodiscard]] T* begin() { return reinterpret_cast<T*>(DataNum); }
            template<typename T> [[nodiscard]] const T* begin() const { return reinterpret_cast<const T*>(&DataNum); }
            template<typename T> [[nodiscard]] T* end() { return reinterpret_cast<T*>(Data) + 2; }
            template<typename T> [[nodiscard]] const T* end() const { return reinterpret_cast<const T*>(&Data) + 2; }
        } TextureSet;

        u64 FullData[2];
    };

    // What the file has behind DataNum and VertexIndex are the rectangles of the quads (left, top, right, bottom), followed by 8
    // zero bytes: the first 2 floats are in TextureSet.Data, the rest of the first one and everything behind it in UVs.
    std::vector<rectf> UVs;

    [[nodiscard]] std::vector<GUIRect> get_quad_rects() const;
    void set_quad_rects(const std::vector<GUIRect>& rects); // sets DataNum as well
};
