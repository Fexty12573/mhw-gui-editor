# mhw-gui-cli

A command line tool for `.gui` files that shares its code with the editor (parser, writer, texture loader and the MHW preview
renderer), so what it prints and draws is what the editor shows. It exists so that scripts and agents can inspect, change and
*look at* GUI files without driving the editor window.

```
mhw-gui-cli <command> [options]      (mhw-gui-cli <command> --help for the options of a command)

info       summary of a file: header, animations, instances (and the animation each plays), textures, resources
tree       object tree of the animations, one line per object
dump       everything as JSON, objects with their init params, object sequences with their key frames
render     renders the window (or single animations) to a PNG (no window on the screen, GPU or WARP)
set        changes init params of objects / instances / object sequences and saves the file
new        creates a file with the least that a file needs
add        adds an object, animation, instance, texture, resource, general resource or flow
clone      duplicates an object, animation or instance with everything that belongs to it
delete     deletes the same kinds of things that add adds
header     changes the view size and the start instance
roundtrip  loads, saves and reloads a file and tells whether anything was lost
validate   checks whether files are sound and says what is wrong where
```

## Building
`mhw-gui-cli` is the second project of `mhw-gui-editor.sln`. It compiles the editor's model / texture / preview sources (no UI)
and needs the same vcpkg manifest.
```
msbuild mhw-gui-editor.sln -p:Configuration=Release -p:Platform=x64 -m:1
-> x64/Release/mhw-gui-cli.exe   (next to MHW-GUIEditor.exe, and tegra_swizzle.dll which it needs)
```
(`-m:1` because two projects installing from the manifest at the same time can trip over each other. Never run two builds at
once. Building just `mhw-gui-cli/mhw-gui-cli.vcxproj` puts the exe in
`mhw-gui-cli/x64/<Configuration>/` instead.)

## Conventions
- **stdout** is the result (JSON, except `tree`), **stderr** is diagnostics (`error:` / `warning:` lines from the file loading code).
  JSON is indented, add `--compact` for one line. Exit codes: `0` ok, `1` the command failed, `2` bad command line,
  `3` `roundtrip` found a content difference, `4` `validate` found errors.
- **Textures** are looked up like in the editor: `<nativePC>/<path>.tex`, then `<chunk>/<path>.tex` (`.rtex` for render targets).
  Give the directories with `--native` / `--chunk` or put them in `./Config.toml` (`--config` for another file). The CLI only
  reads the settings, it never creates a `Config.toml`. In this repository `--chunk corpus` is what you want.
- Indices (`object:12`) are positions in the file's tables, the same numbers `tree` and `dump` print.
- Numbers are the values stored in the file: colors are 0-255 (the editor keeps them as 0-1 internally; `ColorScale` is a factor, 1 = unchanged), references like
  `Texture` are signed so that "none" is `-1`. Enum params carry an `"enum"` name next to the number (`BlendState` 3 = `Add`,
  `ControlPoint` 5 = `CC`).
- `"use": false` on an init param is the `Use` flag of the file format being clear. The engine applies the value anyway when the
  object is created, so it is not "disabled".

## Typical session
```
mhw-gui-cli info   corpus/ui/title/title.gui --chunk corpus          # which instances / animations / textures
mhw-gui-cli tree   corpus/ui/title/title.gui --animation title       # [1] cGUIObjNull "null_title_00" pos=(3,-100) scl=(0.5,0.5) ...
mhw-gui-cli render corpus/ui/title/title.gui --chunk corpus -o window.png      # the whole window
mhw-gui-cli render corpus/ui/title/title.gui --instance a_title --chunk corpus --fit -o title.png  # one animation of it
mhw-gui-cli set    corpus/ui/title/title.gui object:1.PosX=-400 object:1.SclX=0.35 -o title_mod.gui
mhw-gui-cli render title_mod.gui --instance a_title --chunk corpus --fit -o title_mod.png   # look at the difference
mhw-gui-cli roundtrip title_mod.gui                                  # did saving keep everything?
mhw-gui-cli validate title_mod.gui --chunk corpus                    # is the file sound?
```

## render
```
render <file> -o out.png [window options | animation options] [--text OBJECT=TEXT]... [--no-text]
                         [--size WxH] [--offset X,Y] [--scale S] [--fit]
                         [--background #RRGGBB|#RRGGBBAA|transparent|checker] [--software]

window (default):  [--flow ID|NAME[,...]] [--frame N] [--sequence INSTANCE=SEQUENCE]... [--fix-frame INSTANCE=N]...
                   [--window --instance INDEX|NAME] [--details]
animation:         --instance INDEX|NAME | --animation ID|NAME | --all    [--sequence ID|NAME [--frame N]]
```
```
mhw-gui-cli render F:/MHW/chunk/ui/quest/quest_select.gui --chunk F:/MHW/chunk -o quest.png --text "msg_title=Quest Board"
mhw-gui-cli render F:/MHW/chunk/ui/common/moneyWindow.gui --chunk F:/MHW/chunk -o in.png --flow in --frame 5 --details
```

### Windows
- Without options the **whole window** is drawn: all instances at their positions, including animations of other `.gui` files, in the
  state it has when its `main` flow has settled. `flows` and `frame` of the result say which state that is.
- `--flow` shows another flow (played after the one that leads to it, `in` before `main`), `--flow in,main,out` exactly these. `--frame`
  is a frame of the last flow. `info` lists the flows and sequences.
- `--sequence INSTANCE=SEQUENCE` sets the sequence of an instance, e.g. `cursor=FOCUS`: a lot of states are set by the game's code.
- `--fix-frame INSTANCE=N` is the fill level of gauges, scroll bars and the like. ScrollBar and Gauge are full by default.
- `--window --instance NAME` draws only this instance and its children, where they are in the window.
- `--details` adds `instances`: what was drawn, with animation, sequence, frame and `bounds` in the image. Useful to find out what the
  thing at some position is.
- Many windows (dialogs, menus) are built around the origin and placed by the game. If most of one would be outside of the image, its
  origin is moved to the middle (`"centered": true`), unless `--offset` or `--fit` is given.
- Files that are only collections of animations have an empty window: the first animation is drawn instead, with a warning.

### Animations
`--instance` / `--animation` / `--all` draw single animations, without the position of an instance. `--all` draws every instance that
plays an animation of the file into `<output>/<index>_<name>.png`. Without `--sequence` it is the *rest state*: the init params only, no key
frames. Animations are drawn around the view origin (top left), so a lot of them are mostly off screen: `--fit` centers the drawing (and
shrinks it if it is bigger than the image), `--offset` / `--scale` do it by hand.

### Texts
The files don't contain any texts, the game sets them by the name of the object. The preview draws the name (without `msg_`) with the
font, size, color and border of the object, or what `--text OBJECT=TEXT` says (`\n` = new line, for all objects with this name). Fonts
are read from the chunk directory, without them texts are listed in `unsupportedObjects`. `--no-text` leaves them out.

`texts` of the result has every text object that was drawn: `shown`, `source` (`runtime` = placeholder, the game sets the text; `option` =
from `--text`), `font`, `fontSize`, `color`, `bounds`.

### Result
**Check it before trusting a picture**, everything that isn't drawn like in the game is in there:

| | |
|---|---|
| `mode`, `view` | `window` or `animation`; `2d`, `3d` (camera of the quest counter) or `3d-pixels` |
| `stats.quads`, `stats.bounds` | how much was drawn, and where in the image |
| `stats.missingTextures` | id and path (`file` if it belongs to another `.gui` file), drawn as red outlines |
| `stats.missingFiles` | other `.gui` files that couldn't be used, with the `reason` (not found, damaged, broken indices) |
| `stats.missingAnimations` | references to animations that don't exist |
| `stats.unsupportedObjects` | visible objects that aren't drawn, by type (cGUIObjEffect: particles) |
| `stats.approximations` | drawn, but not quite like in the game (e.g. materials that are lit by the scene) |
| `warnings` | textures that aren't loaded, empty windows (with the flows and sequences to try), `--text` names that nothing has |

An empty-looking image with `unsupportedObjects: {cGUIObjEffect: 12}` is not a bug in the file.

### Limits
- The code of the game decides a lot that isn't in the file: which of several alternatives is visible, texts, icons, how many list
  entries there are. **A window can show things that the game never shows together**, e.g. the World and the Iceborne logo of `title.gui` on
  top of each other. Use `--window --instance` to look at one of them.
- Not drawn: particles. Approximated: materials with a GBuffer shader (no light), a few blend states, size adjusted texts. Transparent
  things are blended in sRGB instead of linear space, so they can be a little darker or lighter.
- The camera of 3D files is that of the quest counter, other 3D windows can be a bit off.
- Only MHW files, MHGU files are refused.
- Use `--background checker` or `transparent` to tell transparent pixels from black ones. `--size` is the size of the image, the default
  is the view size of the file (usually 1920x1080).
- The GPU is used if there is one, `--software` (or no GPU) selects the WARP rasterizer.

Where these rules come from: [mhw-gui-preview-notes.md](mhw-gui-preview-notes.md).

## set
```
set <file> <assignment>... (-o out.gui | --in-place | --dry-run) [--no-dedupe] [--fit-textures]
assignment = <object|instance|objseq>:<index>.<param>=<value> | texture:<index>.<field>=<value>
```
`object:12.PosX=100`, `object:12.VertexColor=255,128,0,255`, `object:12.BlendState=Add`, `instance:0.Visible=false`,
`object:7.Texture=-1`. Floats / integers are plain numbers (hex works), booleans `true` / `false`, vectors four comma separated
numbers, enums a number or their name. Only params that exist can be changed (adding params would shift every later index),
the error lists the params the entry has. All assignments are checked and applied before anything is written, `--dry-run`
prints the old and new values only.

`texture:<index>` is an entry of the texture table, the index its position in `dump --section textures`. Fields: `Path` and
`Name` (strings, the path without extension: `texture:17.Path=ui/road/coin`), `Left`, `Top`, `Width`, `Height` (0-65535),
`InvSize` (two comma separated numbers) and `Clamp` (four). Assigning `Width` or `Height` sets `InvSize` to 1/Width, 1/Height
as the editor does, unless `InvSize` is assigned in the same call. `--fit-textures` loads the file of
every texture whose `Path` is assigned (`--native` / `--chunk` / Config.toml, like `dump` and `render`) and sets `Left` / `Top`
to 0 and `Width` / `Height` / `InvSize` from it, the editor's "Populate dimensions from Texture"; fields assigned explicitly
win, a missing file is an error. Texture changes are in the same `changes` list, the derived ones with `"auto": true`.

The writer rebuilds the file, so it is not byte identical to the input (`roundtrip` shows how far off it is, for the corpus files
it is the revision time and the layout of the shared value tables) but the content is. Writing a file that was written by the
tool again is byte identical apart from the revision time.

## Creating and restructuring files: new, add, clone, delete, header
All of them take `-o out.gui | --in-place | --dry-run` (and `--no-dedupe`), print JSON and write nothing if there is an error.
**Indices move**: a new object is placed behind its previous sibling, so the indices of all objects behind it change, and
everything behind something deleted moves up. New instances and table entries go to the end. Use the `index` of the result, and
`tree` / `dump` again before using older indices. IDs never change.

A window from nothing:
```
mhw-gui-cli new -o w.gui --size 1920x1080 --animation window                    # animation "window" (root = object 0), instance null_all, flow main
mhw-gui-cli add w.gui texture --path ui/common/tex/common00_ID --fit-textures --chunk corpus --in-place         # {"id": 1, ...}
mhw-gui-cli add w.gui object --type cGUIObjTexture --name bg --animation window --in-place Texture=1 Size=800,500,0,0
mhw-gui-cli add w.gui object --type cGUIObjPolygon --name bar --parent 0 --in-place PosY=-40 Size=300,8,0,0 VertexColor=255,64,64,255
mhw-gui-cli add w.gui instance --type cGUIInstAnimation --name window --animation window --in-place PosX=960 PosY=540
mhw-gui-cli clone w.gui object:2 --name bar2 --in-place PosY=40                 # {"index": 3, "id": 4, ...}
mhw-gui-cli validate w.gui --chunk corpus && mhw-gui-cli render w.gui --chunk corpus -o w.png
```

### new
`new -o out.gui [--size WxH] [--animation NAME] [--flows NAMES] [--3d]`. The flows `Start`, `End` and the PROCESS flows of `--flows`
(default `main`, the game's windows have `in,main,out`), one animation with its root object and the sequence `DEFAULT`, and the
start instance `null_all` (`cGUIInstNull`). An existing output file is overwritten. `--3d` sets the attribute of files that are
placed in the world: their entries have `RotationX/Y/Z` instead of `Rotation`, no `Mask`, and so on. It can't be changed later.

### add
```
add <file> object    --type TYPE --name NAME (--parent INDEX | --animation ID|NAME) [--before INDEX] [--id ID] [<param>=<value>...]
add <file> instance  --type TYPE --name NAME [--animation ID|NAME] [--parent INDEX|-1] [--before INDEX] [--flows NAMES] [--id ID] [<param>=<value>...]
add <file> animation --name NAME [--id ID]
add <file> texture   --path ui/... (--size WxH | --fit-textures) [--name NAME] [--render-target] [--id ID]
add <file> resource  --path ui/... [--id ID]            (another .gui file)
add <file> general-resource --path ui/... [--id ID]     (an rEffectAsset)
add <file> flow      --name NAME [--end CONDITION [--end-param N]] [--id ID]
```
- The assignments come last (or right behind the kind), in the format of `set` without the target.
- Result: `kind`, `index`, `id`, `name`; objects and instances also `type`, `parent` and `params` (all init params they ended up
  with), objects `animation`, instances `runsInFlows`, animations `rootObject` and `sequences`. `derived` lists values the command
  chose because of others, `warnings` what is probably not intended (a `Texture=9` that doesn't exist, ...).
- A new object / instance has exactly the init params that its type has in the game's files, with the most common values
  (`mhw-gui-editor/GUIParamTemplates.h`). They differ between types: `ControlPoint`, the point of the object that `PosX` / `PosY`
  is about, is the center for a texture but the top left corner for a polygon. An unknown `--type` prints the list of types.
- Some params exclude each other, assigning one is enough to get the right set: `ColorScale` / `AmbientColor` (`ColorControl=SCALING`),
  `Saturation` (`ColorControl=ATTRIBUTE`), `ScissorSize` (`Mask=ALPHA`), and instead of `VertexColor` the pairs `VertexColorLeft` /
  `Right`, `VertexColorUp` / `Down`, the corners `VertexColorLB` / `LT` / `RB` / `RT` or `VertexRGB` + `VertexAlpha`; for texts
  `FontStyleId` + `Alpha`, `Color` or `RGB` + `Alpha`.
- `cGUIObjTexture`: with `Texture=<ID>` the texture rect is the whole texture and `Size` the size of the rect, unless assigned.
- `cGUIObjTextureSet` needs `Texture=<ID>` and one or more `--quad left,top,right,bottom,texLeft,texTop,texRight,texBottom` (position in
  the object, then texels; swap the texel sides to flip). The vertices are computed from the size in the texture table, so add the
  texture with the right size first.
- `cGUIObjChildAnimationRoot` needs `--child-animation ID|NAME`, or `--child-animation ID --resource ID` for an animation of another file
  (its ID can't be checked). An animation can't contain itself.
- Instances are placed below the start instance unless `--parent` says otherwise (`-1`: next to it). `--animation` sets `AnimationId`
  (and `SequenceId` if the animation doesn't have sequence 1). They run in the flows their parent runs in, `--flows in,main` sets it.
- Names have to be unique: objects in their animation, the others in the file. Paths can be written with `/`, the file gets `\`.
- Flows: `main` ends never (`INFINITE`), others with their animation (`FLOW_ANIMATION_END`) unless `--end` is given. `FRAME_COUNT` needs
  `--end-param <frames>`, `ANIMATION_END` needs `--end-param <instance ID>`.

### clone
```
clone <file> object:<index>    [--name NAME] [--parent INDEX | --animation ID|NAME] [--before INDEX] [<param>=<value>...]
clone <file> animation:<index> [--name NAME]
clone <file> instance:<index>  [--name NAME] [--parent INDEX|-1] [--before INDEX] [<param>=<value>...]
```
Everything below the object / instance is cloned too (`count`), with key frames, vertices, and for instances what the flows animate
and in which they run. The clone is placed right behind the original, or as the last child of another parent. Names that are taken
get a number (`renamed`: `[{"old", "new"}]`), assignments apply to the topmost entry only.

An object can go to another animation of the file. Its object sequences are fitted to the sequences there (same ID, or else same name)
and the result says how: `"sequences": {"matched": ["DEFAULT"], "empty": ["FOCUS"], "dropped": ["FADE_IN"]}`; in the *empty* ones nothing
is animated, the key frames of the *dropped* ones are lost. Cloned instances that refer to each other (`CursorInstID`, `SyncListID`, ...)
refer to the clones (`remappedReferences`). References to anything else stay the same.

### delete
`delete <file> <kind>:<index>...` with the kinds `object`, `animation`, `instance`, `texture`, `resource`, `general-resource`, `flow`.
**All indices are the ones before the call.** Objects and instances go with everything below them:
`{"removed": [{"target": "object:1", "id", "name", "type", "below": [...]}], "warnings": [...]}`.
- References that lead nowhere afterwards are kept as they are and listed in `warnings` (`object:3.Texture (bg): Texture is 2, there is
  no texture with that ID`; the indices in there are the new ones): objects with a deleted texture, instances that play a deleted
  animation, `cGUIObjChildAnimationRoot`s of it, instances that refer to a deleted one, ... Ones that existed before aren't listed.
- Not possible: the root object of an animation (delete the animation), the START and END flows, all instances while there is a
  PROCESS flow, all PROCESS flows while there are instances. If the start instance is deleted, another one without a parent takes over
  (`startInstance` in the result).

### header
`header <file> [--size WxH] [--start-instance INDEX|NAME]`: the view size (nothing is moved or scaled) and the root of the instances
(one without a parent). The result has the list `changes` like `set`.

### MHGU
These commands refuse MHGU files. What is missing: the MHGU writer loses content of most files (`roundtrip`), the init params of new entries were only measured for MHW, and
`new` only knows the MHW header.

## dump
`dump <file> [--section NAME]... [--animation ID|NAME] [-o out.json]`. Sections: `header animations sequences objects
object-sequences instances textures resources general-resources flows flow-processes font-filters messages vertices` (the vertex
buffer only on request). `--animation` keeps the objects, sequences and object sequences of one animation. An object's
animation sequences are the object sequences `objectSequenceIndex + 0 .. sequenceCount-1` (sequenceCount from its animation);
every object sequence lists its animated params with their key frames (`frame`, `mode`, `value`, `curve` for hermite keys).

## validate
```
validate <file|directory>... [--chunk DIR] [--native DIR] [--strict] [--limit N]
validate --list-checks
```
Tells whether files are sound and what exactly is wrong where. Run it on every file you built or changed by hand, with
`--chunk` so that textures and other `.gui` files are looked for, too. Directories stand for all `.gui` files below them (the
303 files of the game take about 6 s).
```
mhw-gui-cli validate new.gui --chunk corpus
{ "ok": false, "errors": 1, "warnings": 0, "infos": 0,
  "files": [ { "file": "new.gui", "ok": false, "errors": 1, "warnings": 0, "infos": 0,
      "codes": { "texture-missing": 1 },
      "problems": [ { "severity": "error", "code": "texture-missing", "place": "object:12.Texture",
                      "message": "Texture is 54321, there is no texture with that ID. -1 is none, there are: 1, 2, 5" } ] } ] }
```
- **Exit code** `0` no errors, `4` errors (with `--strict`: errors or warnings, `ok` says the same), `1` the check itself failed
  (no such file, ...).
- `error`: the file is broken or contradicts itself. No file of the game has one, so every error is worth fixing.
  `warning`: hardly any file of the game is like that, look whether it is meant. `info`: no need to do anything.
- `code` is stable, `place` is the position in the file as the other commands print it: `object:12`, `object:12.PosX`,
  `objseq:3.PosX`, `instance:3`, `param:7` (an animated param), `initparam:9`, `flow:1`, `flowprocess:0`, `texture:4`, ...,
  `header` or `file`.
- At most 20 problems per file and code are listed (`--limit N`, 0 for all), errors first. `codes` has the full counts, `omitted` how
  many are missing from the list. One mistake can cause several: fix the first ones and run it again.
- All other commands refuse MHW files they would crash on (cut off, offsets / indices that lead nowhere, trees with loops) with the
  first problem as `error:` and exit code 1.
- The rules were measured over the game's files, not read from the engine: a file without problems is built like the game's, that is
  no proof that the game's code copes with it (it may rely on an instance or object that isn't there anymore). It also says nothing
  about how things look, that is what `render` is for.
- **MHGU**: not supported, such files get the error `unsupported-version`. The rules were measured for MHW and the params differ.

The checks, with how often they strike in the 303 files of the game (`--chunk` given):

**Bytes of the file (with an error here the content is not looked at)**

| code | severity | meaning | in the game's files |
|---|---|---|---|
| `not-a-gui-file` | error | the file doesn't start with the magic of .gui files | 0 |
| `unsupported-version` | error | a MHGU file or an unknown version, the checks are for MHW files | 0 |
| `file-truncated` | error | the file is shorter than its header says | 0 |
| `file-size` | warning | the file is longer than its header says | 0 |
| `table-out-of-file` | error | a table isn't inside of the file | 0 |
| `table-overlap` | error | two tables share bytes | 0 |
| `table-misaligned` | warning | a table doesn't start at a multiple of 16 | 0 |
| `unsupported-table` | error | entries in one of the tables that are always empty (flow inputs, actions, fonts, messages, ...) | 0 |
| `string-out-of-file` | error | a name / path / text isn't inside of the string table | 0 |
| `string-characters` | warning | a name / path / text has bytes that aren't printable ASCII | 0 |
| `value-out-of-file` | error | values, a curve or extend data are behind the end of the file | 0 |
| `value-out-of-table` | warning | values, a curve or extend data are outside of the table they belong to, or misaligned | 2 in 1 file |
| `param-type-invalid` | error | a param type that doesn't exist | 0 |
| `font-filter-type` | error | a font filter type of unknown size | 0 |
| `not-checked` | info | the content wasn't checked because of the errors above, or other files weren't looked for without --chunk / --native | 0 |

**Structure**

| code | severity | meaning | in the game's files |
|---|---|---|---|
| `id-duplicate` | error | two entries with the same ID (objects and sequences: in one animation) | 0 |
| `id-reserved` | warning | an ID that never exists: 0, -1, and 1 for instances (stands for the root in the flows) | 0 |
| `name-duplicate` | warning | two animations, instances or textures with the same name | 0 |
| `next-id` | warning | header.instanceID / flowID isn't greater than all IDs in use | 0 |
| `view-size` | warning | the view size is 0 | 0 |
| `index-out-of-range` | error | an index or count that goes beyond the table it is about | 0 |
| `entry-shared` | error | an init param, param or key that belongs to several owners | 0 |
| `entry-orphaned` | error | an init param, param or key that belongs to nobody | 0 |
| `animation-layout` | error | the objects / sequences / object sequences of the animations don't follow each other without gaps | 0 |
| `animation-root` | error | the root object of an animation isn't a cGUIObjRoot, or there is another one below it | 0 |
| `animation-counts` | error | DrawableObjectNum / AnimateParamNum of an animation don't match its objects | 0 |
| `object-tree` | error | loops, links to other animations or unreachable objects in the tree of an animation | 0 |
| `object-order` | warning | the objects of an animation aren't stored in the order of the tree (object, children, next sibling) | 0 |
| `object-type` | error | an object / instance type that doesn't exist (or an instance type on an object) | 0 |
| `object-type-unused` | warning | an object / instance type that no file of the game has | 0 |
| `extend-data` | error | a child animation root / texture set without extend data | 0 |
| `extend-data-unused` | warning | extend data on a type that doesn't have any | 0 |
| `animated-param-count` | error | AnimateParamNum of an object isn't the number of animated params in its object sequences | 0 |
| `use-flag` | warning | the Use flag of an init param doesn't tell whether an object sequence has that param, too | 0 |
| `vertices` | error | the vertices of the texture sets aren't one gapless range each | 0 |
| `texture-set-rect` | warning | the rects of a texture set aren't the corners of its quads | 0 |
| `param-parent` | error | ParentID of a param isn't the object / instance that it animates | 0 |
| `instance-tree` | error | loops, or instances with several parents | 0 |
| `start-instance` | error | the start instance doesn't exist or isn't a root | 0 |
| `execution-params` | error | not one execution param per instance with one key per PROCESS flow | 0 |
| `flows` | error | not exactly one START and one END, processes that don't belong to one PROCESS flow, wrong start flow | 0 |
| `flow-not-running` | warning | a flow animates an instance that doesn't run in it | 0 |
| `flow-frame-count` | warning | TotalFrameCount of a flow process isn't the highest key frame of its params | 0 |
| `value-count` | error | a param doesn't have one value of the right kind per key | 0 |
| `key-order` | error | the frames of a param's keys go down | 0 |
| `key-same-frame` | warning | two keys of a param at the same frame | 19 in 12 files |
| `key-first-frame` | info | the first key of a param isn't at frame 0 | 134 in 21 files |
| `key-after-end` | warning | a key behind the last frame of its object sequence | 12 in 1 file |
| `key-mode` | error | a key mode that doesn't exist | 0 |
| `key-mode-type` | warning | a key mode that params of this type never have (interpolating a bool or an ID) | 0 |
| `key-curve` | warning | a HERMITE2 key without a (sane) curve | 4 in 4 files |
| `loop-start` | warning | the loop of an object sequence / flow process starts behind its end | 2 in 2 files |

**Params**

| code | severity | meaning | in the game's files |
|---|---|---|---|
| `param-missing` | warning | an object / instance lacks an init param that all others of its type have | 0 |
| `param-unexpected` | warning | an init param that no other object / instance of the type (in a file of this kind) has | 0 |
| `param-unknown` | warning | a param with a name that no file of the game has | 0 |
| `param-duplicate` | error | the same param twice | 0 |
| `param-type` | error | a param with another type than everywhere else | 0 |
| `param-not-on-owner` | warning | an animated / overridden param that the object / instance doesn't have as init param | 0 |
| `enum-invalid` | error | a value that isn't in the enum of the param | 0 |
| `enum-unused` | warning | a value of a param that no file of the game has | 0 |
| `not-finite` | error | a NaN or infinite number | 0 |
| `huge-value` | warning | a number beyond +-1000000 | 6 in 1 file |
| `color-range` | warning | a color outside of 0 - 255 | 0 |

**References by ID**

| code | severity | meaning | in the game's files |
|---|---|---|---|
| `texture-missing` | error | a texture ID that the file doesn't have | 0 |
| `font-filter-missing` | error | a font filter ID that neither the file nor common_filter_world.gui (0x01000000 + ID) has | 0 |
| `resource-missing` | error | a GUI resource ID that the file doesn't have | 0 |
| `general-resource-missing` | error | a general resource ID that the file doesn't have | 0 |
| `animation-missing` | error | an animation ID that the file doesn't have | 0 |
| `sequence-missing` | error | a sequence ID that the child animation of an object doesn't have | 0 |
| `instance-missing` | error | an instance ID that the file doesn't have | 0 |
| `object-missing` | error | an object ID that the animation doesn't have | 0 |
| `reference-dangling` | warning | a missing sequence / instance / object where files of the game have missing ones, too | 13 in 7 files |
| `animation-cycle` | error | an animation that contains itself as child animation | 0 |

**Other files (the ones that need files only with `--chunk` / `--native`)**

| code | severity | meaning | in the game's files |
|---|---|---|---|
| `texture-file-missing` | warning | no .tex / .rtex file for a texture | 30 in 23 files |
| `texture-size` | warning | InvSize of a texture isn't 1 / size of the .tex file | 0 |
| `texture-header-size` | info | Width / Height of a texture aren't the size of the .tex file, but InvSize is right | 55 in 42 files |
| `texture-no-path` | warning | a texture without a path | 3 in 3 files |
| `path-slash` | warning | a path with forward slashes | 0 |
| `texture-rect` | warning | mTextureRect goes beyond the texture | 32 in 14 files |
| `resource-file-missing` | error | no .gui file for a GUI resource | 0 |
| `resource-file-broken` | error | the .gui file of a GUI resource can't be read | 0 |
| `effect-file-missing` | warning | no .efx file for an effect resource | 0 |
| `external-animation-missing` | warning | an animation ID that the .gui file of the GUI resource doesn't have | 1 in 1 file |

## Internals
- `mhw-gui-cli/` has the commands (`Cmd*.cpp`), the JSON serializers (`Json.cpp`), argument helpers (`Common.cpp`) and the headless
  renderer (`Offscreen.cpp`: a D3D11 device without a window plus an ImGui context without a platform backend; the preview code
  draws into ImGui's background draw list and the result is read back and written with stb_image_write).
- The preview itself lives in `mhw-gui-editor/GUIPreview.cpp` (`GUIPreviewRenderer`). The editor's Preview window and the CLI call
  the same code, so a rendering fix shows up in both.
- What the commands above build on: `GUIFileEdit.cpp` (extract / insert / erase whole trees), `Structure.cpp` (names, IDs, dangling
  references, dependent params) and the generated `GUIParamTemplatesData.cpp`. `python mhw-gui-editor/data/generate_param_templates.py
  <chunk>` regenerates it and checks the rules against all files.
- `GUIPlayback.cpp` evaluates flows, sequences and key frames, `GUIPreviewLibrary.cpp` loads the other `.gui` files,
  `GUIPreviewText.cpp` the fonts. `tests/test_render.py` tests `render`.
- Tests: `python mhw-gui-cli/tests/test_structure.py --cli <exe> --chunk <chunk>` (`--files 0` for all files of the game).
- `validate`: `ValidateLayout.cpp` checks the raw bytes before anything is parsed, `Validate.cpp` the content of a loaded `GUIFile`
  (`check_content()`, also usable after an edit in memory) and has the table of all checks. `ReferenceScan.cpp` knows what refers to
  what by ID, `ParamSchema.cpp` types and enum ranges by param name. `tests/test_validate.py` breaks a real file for every check.
- Adding a command: write `make_x_command()` returning the argparse parser and the function to run, register it in `Main.cpp`.
