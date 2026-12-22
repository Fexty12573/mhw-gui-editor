# How the MHW preview works, and how we know

`GUIPreviewRenderer` (`mhw-gui-editor/GUIPreview.cpp`) draws animations and whole windows of MHW `.gui` files for the editor and for
`mhw-gui-cli render`. This file says where its rules come from. Three sources:

- **[code]** the game's code. Addresses are those of `MonsterHunterWorld.exe` at its base 0x140000000 (from a dump of the executable).
- **[corpus]** measured over the 303 `.gui` files of the game.
- **[live]** compared with the running game (1920x1080).

What is a guess is marked as one. How to use the command is in [cli.md](cli.md#render).

| file | |
|---|---|
| `GUIPlayback.cpp` | what happens over time: key frames, sequences, flows. No drawing |
| `GUIPreview.cpp` | transforms, colors, masks, quads, the pixel shader |
| `GUIPreviewText.cpp` | fonts, glyph atlases, layout of lines |
| `GUIPreviewLibrary.cpp` | other `.gui` files (animations, common font filters), looked up in nativePC, then in the chunk directory |

## Objects
- Objects form a tree: `ChildIndex` = first child, `NextIndex` = next sibling. Siblings are drawn in the order of `Priority`, equal ones
  in the order of the file. [code: 0x142341ad0, 0x142341d80, sorting 0x14234fc10]
- World matrix [code: 0x142335eb0], for rows as axes: `local = diag(scale) * Rx * Ry * Rz`, moved by `Pos`, then the parent's.
  `ReferencePosition` / `ReferenceRotation` say whether the parent's position / axes are used, `ReferenceScaleX/Y/Z` whether its scale
  applies to the position, the size, both or neither. Only Null, ChildAnimationRoot and instances have a scale of their own.
- `ControlPoint` is the point of the rectangle that lies on the position: bits 0-1 left / center / right, bits 2-3 top / center / bottom.
  [code: 0x142341400]
- An invisible object hides everything below it, so does one with an alpha of 0.
- `ColorControl` SCALING multiplies with `ColorScale` and adds `AmbientColor`, ATTRIBUTE has a `Saturation` (positive = towards gray).
  Children inherit them. [code: 0x142347a70, stacks 0x1425a53d0 and 0x1425a5350]

### Colors
The engine calculates in linear space, so the preview has its own pixel shader. Vertex colors and `AmbientColor` are converted with
^2.2. `ColorScale` is **not** converted: it is a plain factor and can be above 1. Then
`rgb = lerp(rgb * scale + ambient, luminance, saturation)` with the luminance factors 0.2989, 0.5866, 0.1145.
[code: the shader GUI2D in `system/shader/ShaderPackage.sdf`, disassembled]

Blending is done by ImGui's render target in sRGB, the game does it in linear space. Half transparent things therefore are a little
darker or lighter than in the game.

### Textures
- `mTextureRect` is in texels of the .tex file. The engine multiplies with `InvSize` of the texture entry, **not** with 1 / `Width`:
  `Width` / `Height` can be a part of the texture (32 of 1981 entries, e.g. menu00_ID has 512 with an InvSize of 1/1024).
  [code: `fGUIInvTextureSize` in the vertex shader; corpus]
- Linear samplers inset the rectangle by half a texel. `Tiling` repeats the rectangle, the last row / column is cut off.

### cGUIObjTextureSet
Its geometry is in the vertex buffer of the file. A vertex is 2 vector4 (position, texel), a quad has 4 vertices of a triangle strip
followed by 2 degenerate ones, so a set has `DataNum * 6 - 2` vertices from `VertexIndex` on. No gaps, nothing is shared. [corpus]

### cGUIObjMaterial
One quad with two texture rectangles, `UV` and `UV2`. `ShaderType` chooses the shader and with it which params count
[code: 0x14233d980, params 0x1425a57c0 / 0x1425a56f0 / 0x1425a5670, choice of the shader 0x1425a5820, constants 0x1425a5ae0]:

| ShaderType | params | number | shader | preview |
|---|---|---|---|---|
| 2 | `NAF ...` | 118 | GUI2DNoiseAndFade: simplex noise, faded by a texture | the same formula |
| 3 | `Icon ...` | 78 | GUI2DIcon: noise, normal and emissive map, one light | the same formula |
| 4 | `GBuffer ...` | 51 | GUI3DGBuffer: writes into the G-buffer, lit with the scene | albedo without light, reported as approximation |

The colors among these params are factors, 1 = white. `GUIInitParam` divides every vector with "Color" in its name by 255, the preview
multiplies again. (The editor shows them divided, `dump` / `set` show the value of the file.)

An icon in the money window was darker in the preview than in the running game. The cause isn't known; the game may change params of the
material at run time.

### Texts: cGUIObjMessage, cGUIObjSizeAdjustMessage, cGUIObjText
- **No file has a text** [corpus: the message table is always empty and no param is a string]. The game sets them by object name at
  run time.
- `Font` is a slot, 0-5 or -1. [code: getter 0x1422ab540; the paths were read from the running game]

  | slot | ui\font\... |
  |---|---|
  | 0 | other\font_world_TsukugoD |
  | 1 | fontset_world_other_sub |
  | 2 | other\font_world_TsukugoB |
  | 3 | other\font_world_TsukuminD |
  | 4 | fontset_world_other |
  | 5 | fontset_world_other_title |

  They are encrypted TrueType / OpenType fonts, some are lists of fonts. They are decrypted in memory and rasterized with stb_truetype
  (part of the vcpkg packages already), only the letters that are used.
- Ascent and descent are in the header of the `.gfd` file (floats at 0x2C and 0x30, for 32 pixels), not those of the TrueType font.
  Line height = ascent + descent + `LineSpace`. Advances are rounded up to 1/32 em. [live: widths and positions in the quest counter and
  the money window agree nearly to the pixel]
- `Layout`: low 4 bits left / center / right, high 4 bits top / middle / bottom. `AutoScale` squeezes a text that is too long.
- `FontFilter0` / `FontFilter1` draw a border or glow behind the letters [code: 0x14233e5d0], 1 below 0. An ID with 0x01000000 set is a
  filter of `ui\font\common_filter_world`, others are in the same file. One unit of `Size` / `Softness` is drawn as 0.0025 em, which is
  fitted to screenshots, not read from the code. Only distance field filters are drawn, the others
  (GradationOverlay, Border, Shadow, in 12 windows) are reported.
- cGUIObjSizeAdjustMessage has two more sets of position, size and font size (`Normal...`, `Adjust...`) and `AdjstMode`. What makes the
  game use them wasn't found, the preview uses the plain params and reports it. (`NormalSize` = `Size` in 83 of 104.)
- cGUIObjText (5 objects): the typing effect is ignored, the whole text is shown.

### Masks
`Mask` ALPHA (3) and ALPHA_ADD (6): the object isn't drawn itself, its children are only visible where it is. ALPHA_ADD adds to the mask
of its parent. [code: objects 0x1423351e0, instances 0x1423479b0, 0x1425a4270; there are no other values in the corpus] ScissorMasks cut
off at a rectangle.

### Not drawn
cGUIObjEffect (298 objects) are particles of `.efx` files. A few blend states (AddInvColor,
ColorBlendAlphaAdd, ... in 9 windows) are drawn like BlendAlpha.
`Reverse` (14 objects) is ignored; for materials it only changes the order of the vertices. All of it is reported in the result.

## Key frames
[code: 0x1422ee840] The key that counts is the last one at or before the whole frame, its mode says how to get to the next one. Before the
first key the param isn't set. Sequences last `FrameCount` + 1 frames, a loop goes back to `LoopStart`. [code: 0x142341fd0]

Setting a sequence resets every object to its init params + those of the sequence, except cGUIObjChildAnimationRoot, which keeps what
earlier sequences did. [code: 0x142344e10] Setting the sequence that already plays does nothing.

`FixFrame`: time doesn't pass for the object, the game sets the frame itself (how full a gauge is, how long a scroll bar is). The preview
shows the end for ScrollBar (`MaxFixFrame`) and Gauge (`MaxFrame`), 0 for others.

## Windows
- Instances form a tree like objects, starting at `startInstanceIndex` **and its siblings** (66 files have some). They use the formula of
  the objects for their matrix [code: 0x142348d80] and are drawn depth first, only those that execute and are visible, with everything
  below them hidden otherwise. [code: 0x14234dd60, update 0x14234db70]
- `Alignment` replaces the position of the parent by a corner / side / the center of the view. [code: 0x1423559b0]
- `ResourceId` + `AnimationId` say what an instance plays, `GUIResourceId` + `AnimationId` what a cGUIObjChildAnimationRoot does. -1 = this
  file, otherwise an entry of the resource table. An animation inside of itself is skipped.
- cGUIInstButtonList: the game fills it with `DuplicateNum` copies of its first button. [code: 0x140b7fef0]

### Flows
Flows are the states of a window. An execution param says for every flow whether an instance runs in it, the params of the flow process
animate instances. [code: 0x1423540f0, 0x142353950, 0x142354370, 0x142346300]

The code of the game picks flows by name (0x1423536c0), so what follows is a convention of the preview, not a rule of the engine:

- The flow shown is the one called `main`. 21 files don't have it: there the first one with `main` in its name (`quest_list_main`), then
  one that isn't an `out` flow.
- The flow that leads to it is played first (`main` -> `in`, `quest_main` -> `quest_in`), because it leaves sequences and values behind.
- "Settled" = the frame where everything that ends has ended. Loops are at whatever frame they have then.

### What the game does on top
The code of a window hides instances, sets sequences, texts, textures and positions. The file doesn't say so, therefore **a window can show
things that never appear together in the game**:

- `title.gui` has the logos `a_title` (World), `a_title_S` (Iceborne) and `a_title_Sb` with their own copyright lines at the same place, all
  visible and running in `main`: the lettering looks doubled. The code that sets the window up (0x141f00600, holders 0x141f02030) puts them
  into three identical records (uGUITitle + 0x2908, + 0x2940, + 0x2978), so they are alternatives. The code that picks one wasn't found.
- `quest_select.gui` has the book in the background, which the quest board in Seliana doesn't show.

### 3D files
20 files have `header.attr & 2`: positions are in units of a world in front of a camera, y points up. The camera was measured in the quest
counter at 1920x1080 [live]: a unit is 28.6 pixels, the origin is at (1014, 62), the camera is about 107 units away (perspective of the
tilted pages). The result has `"view": "3d"`. The numbers are those of one window, others can have another camera.

Files that reach further than 100 units can't be meant for it, their units are taken as pixels (`"view": "3d-pixels"`). That is a guess
from their sizes.
