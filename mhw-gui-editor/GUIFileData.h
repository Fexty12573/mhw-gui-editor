#pragma once

#include "GUIAnimation.h"
#include "GUISequence.h"
#include "GUIObject.h"
#include "GUIObjectSequence.h"
#include "GUIInitParam.h"
#include "GUIParam.h"
#include "GUIKey.h"
#include "GUIInstance.h"
#include "GUIVertex.h"

#include <map>
#include <vector>

// Self contained copies of a part of a GUIFile: everything a param / object / animation / instance owns, without any index into
// the tables of the file. GUIFile::extract_*() creates them, GUIFile::insert_*_tree() adds them to a (possibly different) file.
// The index / count members of the contained structs (InitParamIndex, KeyIndex, NextIndex, ...) are meaningless in here.
// IDs of other things (textures, resources, animations, ...) in the values of the params are NOT translated.

struct GUIParamData {
	GUIParam Param;
	std::vector<GUIKey> Keys;	// one per value of Param
};

// A quad of a cGUIObjTextureSet. Y points down in both rects (also in 3D files, whose vertices have it pointing up).
struct GUIQuad {
	GUIRect Position;	// relative to the object
	GUIRect Texel;		// centers of the outermost texels, so the pixels x .. x + w are Left = x + 0.5, Right = x + w - 0.5
};

struct GUIObjectSequenceData {
	GUIObjectSequence Sequence;
	std::vector<GUIInitParam> InitParams;
	std::vector<GUIParamData> Params;
};

struct GUIObjectData {
	GUIObject Object;	// including the extend data
	std::vector<GUIInitParam> InitParams;
	std::vector<GUIObjectSequenceData> Sequences;	// one per sequence of the animation, in the same order
	std::vector<GUIVertex> Vertices;	// cGUIObjTextureSet only
	std::vector<GUIObjectData> Children;
};

struct GUIAnimationData {
	GUIAnimation Animation;
	std::vector<GUISequence> Sequences;
	GUIObjectData Root;
};

struct GUIInstanceData {
	GUIInstance Instance;
	std::vector<GUIInitParam> InitParams;
	std::multimap<u32, GUIParamData> FlowParams;	// flow ID -> what the flow animates on this instance
	std::map<u32, bool> FlowExecution;	// flow ID -> value of the instance's "execution param" for that flow
	std::vector<GUIInstanceData> Children;
};

// Result of adding a tree to a file
struct GUIInsertResult {
	u32 Index = 0;	// position of the topmost new entry in its table
	std::map<u32, u32> Ids;	// ID in the inserted data -> ID in the file (IDs that were taken already are replaced)
};
