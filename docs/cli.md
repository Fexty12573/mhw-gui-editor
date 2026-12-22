# mhw-gui-cli

A command line tool for `.gui` files that shares its code with the editor (parser, writer, texture loader and the MHW preview
renderer), so what it prints and draws is what the editor shows. It exists so that scripts and agents can inspect, change and
*look at* GUI files without driving the editor window.

```
mhw-gui-cli <command> [options]      (mhw-gui-cli <command> --help for the options of a command)

info       summary of a file: header, animations, instances (and the animation each plays), textures, resources
tree       object tree of the animations, one line per object
dump       everything as JSON, objects with their init params, object sequences with their key frames
render     renders the preview of an animation to a PNG (no window, GPU or WARP)
set        changes params, names, lengths, paths, keys, texture set quads, ... of the entries of a file and saves it
animate    creates, replaces or removes the key frames of a param in a sequence or flow
sequence   adds a sequence to an animation or removes one
roundtrip  loads, saves and reloads a file and tells whether anything was lost
```

## Building
`mhw-gui-cli` is the second project of `mhw-gui-editor.sln`. It compiles the editor's model / texture / preview sources (no UI)
and needs the same vcpkg manifest.
```
msbuild mhw-gui-editor.sln -p:Configuration=Release -p:Platform=x64 -m:1
-> x64/Release/mhw-gui-cli.exe   (next to MHW-GUIEditor.exe, and tegra_swizzle.dll which it needs)
```
(`-m:1` because two projects installing from the manifest at the same time can trip over each other. Never run two builds at
once, see "Building" in `mhw-gui-preview-notes.md`. Building just `mhw-gui-cli/mhw-gui-cli.vcxproj` puts the exe in
`mhw-gui-cli/x64/<Configuration>/` instead.)

## Conventions
- **stdout** is the result (JSON, except `tree`), **stderr** is diagnostics (`error:` / `warning:` lines from the file loading code).
  JSON is indented, add `--compact` for one line. Exit codes: `0` ok, `1` the command failed, `2` bad command line,
  `3` `roundtrip` found a content difference.
- **Textures** are looked up like in the editor: `<nativePC>/<path>.tex`, then `<chunk>/<path>.tex` (`.rtex` for render targets).
  Give the directories with `--native` / `--chunk` or put them in `./Config.toml` (`--config` for another file). The CLI only
  reads the settings, it never creates a `Config.toml`. In this repository `--chunk corpus` is what you want.
- Indices (`object:12`) are positions in the file's tables, the same numbers `tree` and `dump` print.
- Numbers are the values stored in the file: colors are 0-255 (the editor keeps them as 0-1 internally), references like
  `Texture` are signed so that "none" is `-1`. Enum params carry an `"enum"` name next to the number (`BlendState` 3 = `Add`,
  `ControlPoint` 5 = `CC`).
- `"use": false` on an init param is the `Use` flag of the file format being clear. The engine applies the value anyway when the
  object is created, so it is not "disabled".

## Typical session
```
mhw-gui-cli info   corpus/ui/title/title.gui --chunk corpus          # which instances / animations / textures
mhw-gui-cli tree   corpus/ui/title/title.gui --animation title       # [1] cGUIObjNull "null_title_00" pos=(3,-100) scl=(0.5,0.5) ...
mhw-gui-cli render corpus/ui/title/title.gui --instance a_title --chunk corpus --fit -o title.png
mhw-gui-cli set    corpus/ui/title/title.gui object:1.PosX=-400 object:1.SclX=0.35 -o title_mod.gui
mhw-gui-cli render title_mod.gui --instance a_title --chunk corpus --fit -o title_mod.png   # look at the difference
mhw-gui-cli roundtrip title_mod.gui                                  # did saving keep everything?
```

## render
```
render <file> -o out.png [--instance INDEX|NAME | --animation ID|NAME | --all] [--size WxH] [--offset X,Y] [--scale S] [--fit]
                         [--background #RRGGBB|#RRGGBBAA|transparent|checker] [--software]
```
- Without `--instance` / `--animation` the start instance is drawn (or, if it doesn't play an animation, the first instance
  that does). `--all` draws every instance that plays an animation of the file into `<output>/<index>_<name>.png`.
- The image is the view size of the file (usually 1920x1080) unless `--size` says otherwise. Animations are drawn around the
  view origin (top left), so a lot of them are mostly off screen: `--fit` centers the drawing (and shrinks it if it is bigger
  than the image), `--offset` / `--scale` do it by hand (the editor's Offset X / Y sliders).
- Use `--background checker` or `transparent` to tell transparent pixels from black ones.
- The JSON result says what happened: `stats.quads` drawn, `stats.bounds` of the drawing, `stats.missingTextures` (drawn as red
  outlines), `stats.unsupportedObjects` (visible objects of a type the preview can't draw yet, with counts), `warnings`.
  **Check it before trusting a picture**: an empty-looking image with `unsupportedObjects: {cGUIObjText: 12}` is not a bug in
  the file.
- Only MHW files. The picture is the animation in its *rest state*: the init params of the objects, no key frames, no
  instance placement. What is not drawn (yet) is listed in `mhw-gui-preview-notes.md` (text, effects, masks, animations of other
  files, ...). White rectangles are usually such masks.
- The GPU is used if there is one, `--software` (or no GPU) selects the WARP rasterizer.

## set
```
set <file> [<assignment>...] [--add <assignment>]... [--remove <target>]...
           (-o out.gui | --in-place | --dry-run) [--no-dedupe] [--fit-textures]
assignment = <kind>:<index>.<field or param>=<value>
```
Changes what is inside the entries a file has. All assignments are checked and applied before anything is written, so a call
either does everything or nothing. The order is: `--add`, assignments, `--remove`. `--dry-run` only prints the result.

| target | what can be assigned |
|---|---|
| `object:<i>` | init params, `Name`; texture sets: `quad:<n>.Position`, `.Texel`, `.Pixels`; child animations: `AnimationId`, `GUIResourceId` |
| `instance:<i>` | init params, `Name` |
| `objseq:<i>` | init params (constant values of an object while a sequence plays), `Attr`, `LoopStart`, `FrameCount` |
| `animation:<i>` | `Name` |
| `sequence:<i>` | `Name`, `FrameCount` |
| `texture:<i>` | `Path`, `Name`, `Left`, `Top`, `Width`, `Height`, `InvSize`, `Clamp` |
| `resource:<i>`, `general-resource:<i>` | `Path` |
| `key:<i>` | `Frame`, `Value`, `Mode`, `Curve` |
| `vertex:<i>` | `Value` (4 numbers) |

**Values.** Floats / integers are plain numbers (hex works), booleans `true` / `false`, vectors four comma separated numbers
(colors 0-255), enums a number or their name: `object:12.PosX=100`, `object:12.VertexColor=255,128,0,255`,
`object:12.BlendState=Add`, `instance:0.Visible=false`, `object:7.Texture=-1`. A wrong name is an error that lists the right ones.

**Result.** `changes` has `target`, `param`, `type`, `old` and `new` of every change. Things that had to change along with it are
in there too, with `"auto": true` (lengths, `InvSize`, dependent params), added / removed things have `"added"` / `"removed"`.
Read `warnings` if it is there.

**Indices.** Nothing `set` does changes the index of an object, instance, sequence, key, ... Only quads and vertices move: an added
or removed quad shifts the quads behind it and all vertices of later quads. Assignments use the indices after all `--add`,
several `--add` of one call are applied one after the other, several `--remove` all mean the quads as they are before the first
is removed.

### Init params (`--add`, `--remove`)
- `--add objseq:40.PosX=5` gives a param of the object another value while that sequence plays, `--remove objseq:40.PosX` takes it
  back. The object must have the param, and it can't have keys in the same sequence.
- `--add object:12.PosZ=3` adds a param an object / instance of that type can have. The type comes from the game's files. For a
  param none of them has it must be given, `Name:TYPE=value`.
- Some params depend on others and are never found together. Assigning `ColorControl` or `Mask` adds and removes the dependent
  ones (reported as `auto`). The vertex colors have several variants (`VertexColor`, `VertexColorLeft` + `VertexColorRight`, ...):
  `--add object:12.VertexColorLeft=255,0,0,255` switches to the variant with that param and takes the other colors from the old
  one. Such a change is refused while a sequence animates a param that would go away, the error has the command that removes it.
- `--remove` of a param that all objects of the type have in the game's files works, but gives a warning.

### Quads of texture sets
`dump` prints the `quads` of a `cGUIObjTextureSet`: `position` is left, top, right, bottom relative to the object, `texel` the
centers of the outermost pixels of the texture (pixels 64 .. 95 are 64.5, 95.5).
```
set f.gui object:9.quad:2.Position=-50,-20,50,20            left,top,right,bottom
set f.gui object:9.quad:2.Pixels=64,0,32,16                 x,y,width,height in the texture, a negative size mirrors
set f.gui object:9.quad:2.Texel=64.5,0.5,95.5,15.5          the same as stored in the file
set f.gui --add "object:9.quad=60,-60,110,60@0,0,32,32"     position@pixels, "quad:2=..." inserts it in front of quad 2
set f.gui --remove object:9.quad:2
```
Vertices, `dataNum` and the `vertexIndex` of all sets behind it follow. (`vertex:<i>.Value` is for what quads can't do, like a
slanted corner. The copies of the vertex between the quads follow it, and `position` / `texel` do if it is the top left or bottom
right corner, the other two aren't part of them. Positions and texture
coordinates alternate, in 3D files the y of vertices is negated.)

### Keys
`key:<i>` is the `index` of a key in `dump`. `Value`, `Mode` and `Curve` have the format of `animate`. Frames have to stay in ascending
order. Moving the last key changes the length of the object sequence / flow with it, see `animate`. Use `animate` to add or
remove keys.

### Textures and paths
`texture:17.Path=ui\road\coin` is the path without extension, `/` is turned into `\` for MHW files. `Left`, `Top`, `Width`, `Height`
are 0-65535, `InvSize` is two numbers, `Clamp` four. Assigning `Width` or `Height` sets `InvSize` to 1/Width, 1/Height as the editor
does, unless `InvSize` is assigned in the same call. `--fit-textures` loads the file of every texture whose `Path` is assigned
(`--native` / `--chunk` / Config.toml, like `dump` and `render`) and sets `Left` / `Top` to 0 and `Width` / `Height` / `InvSize` from it,
the editor's "Populate dimensions from Texture"; fields assigned explicitly win, a missing file is an error.

### The written file
The writer rebuilds the file, so it is not byte identical to the input (`roundtrip` shows how far off it is, for the corpus files
it is the revision time and the layout of the shared value tables) but the content is. Writing a file that was written by the
tool again is byte identical apart from the revision time.

**MHGU:** only init params of objects / instances / object sequences and the texture fields can be assigned. Everything else,
`--add` and `--remove` refuse MHGU files.

## animate
```
animate <file> object:<i>.<Param>   --sequence <NAME|ID> (--keys <KEYS> | --remove) (-o out.gui | --in-place | --dry-run)
animate <file> instance:<i>.<Param> --flow <NAME|ID>     (--keys <KEYS> | --remove) (-o ...)
```
Creates, replaces (all keys) or removes the animation of a param. `--sequence` is a sequence of the animation the object belongs to,
`--flow` a flow of the type PROCESS.
```
animate title.gui object:1.PosX --sequence DISP_IN --keys "0=0, 10=100:EASEOUT, 30=200" -o out.gui
animate title.gui instance:1.Visible --flow out --keys "0=false, 5=true" -o out.gui
animate title.gui object:1.PosX --sequence DISP_IN --keys @keys.json -o out.gui
animate title.gui object:1.PosX --sequence DISP_IN --remove -o out.gui
```
- A key is `<frame>=<value>[:<MODE>]`, frames ascending, values as in `set`. The mode says how the value gets from this key **to the
  next one**.
- Modes of FLOAT, INT and VECTOR: `CONSTANT`, `LINEAR` (default), `EASEIN`, `EASEOUT`, `HERMITE`, `HERMITE2`. Events (`ANIMEVENT`, `EVENT`)
  only have `TRIGGER`, all other types only `CONSTANT`; these are the defaults there.
- `HERMITE2` can have a curve of 2 to 8 points time/progress, time ascending from 0 to 1: `10=5:HERMITE2(0/0 0.33/0.75 1/1)`.
- `--keys` also takes the `keys` array of `dump` as JSON, `@file` reads either form from a file.
- The object / instance needs an init param of that name (`set --add`). Exceptions are `ChildAnimFrame` (child animations) and
  `Event00`, `Event01`, ... (root objects), which only exist as animations.

What changes along with it (in `changes`, `"auto": true`): the `FrameCount` of the object sequence follows its last key, the one of
the sequence is raised if a not looping object sequence gets longer than it, `TotalFrameCount` of a flow is always its last key. A
constant value the object sequence had for the param (`set --add objseq:...`) is replaced. An instance that a flow animates is also set
to run in that flow. Shorten a sequence yourself with `set sequence:<i>.FrameCount=...`.

The result has `old` and `new` keys (`null` = not animated), the `paramIndex`, and the `objectSequence` or `flow` it is in. The
`params` and `keys` behind it get new indices, nothing else does. Limits: frames up to 32767 in sequences. MHGU files are refused.

## sequence
```
sequence <file> --animation <NAME|ID> --add <NAME> [--id N] [--copy <NAME|ID>] [--frames N] (-o out.gui | --in-place | --dry-run)
sequence <file> --animation <NAME|ID> --remove <NAME|ID> (-o ...)
```
Adds a sequence to an animation (with an object sequence for each of its objects) or removes one.
```
sequence title.gui --animation title_back --add TEST --copy DISP_IN -o out.gui
```
- A new sequence is empty, the objects have the values of their init params in it. `--copy` takes keys, constant values and
  lengths from another sequence of the same animation. Fill it with `animate` and `set --add objseq:...`.
- The usual names have fixed IDs in the game's files (`DEFAULT` 1, `FADE_IN` 2, `FADE_OUT` 3, `FOCUS` 4, `SELECT` 5, `UNFOCUS` 6, `DISABLE` 7,
  `DECIDE` 10000, `DISP_IN` 10001, `DISP_OUT` 10002, `HIDDEN` 10003, ...), other names get the next free one from 1000000 on. Names and IDs
  are unique in an animation.
- The result has the new sequence in `added` (`index`, `id`) and the new `objectSequences`, one per object. **Sequences are sorted by ID,
  so the indices of the sequences and object sequences behind the new ones change**, take new ones from the result or `dump`.
- `--remove` warns if instances or flows of the file refer to the sequence (`references`). The game's code can refer to it as well,
  that can't be seen in the file. The last sequence of an animation can't be removed. MHGU files are refused.

## dump
`dump <file> [--section NAME]... [--animation ID|NAME] [-o out.json]`. Sections: `header animations sequences objects
object-sequences instances textures resources general-resources flows flow-processes font-filters messages vertices` (the vertex
buffer only on request). `--animation` keeps the objects, sequences and object sequences of one animation. An object's
animation sequences are the object sequences `objectSequenceIndex + 0 .. sequenceCount-1` (sequenceCount from its animation);
every object sequence lists its animated params with their key frames (`index`, `frame`, `mode`, `value`, and `curve` if
the key has one), flow processes do the same for instances (`parentId` is the ID of the instance). Bit 1 of an object sequence's `attr`
most likely means that it loops (from `loopStart` on): inferred from the files, not confirmed in the game. Texture sets have their
`quads` in `extendData`.

## Internals
- `mhw-gui-cli/` has the commands (`Cmd*.cpp`), the JSON serializers (`Json.cpp`), argument helpers (`Common.cpp`) and the headless
  renderer (`Offscreen.cpp`: a D3D11 device without a window plus an ImGui context without a platform backend; the preview code
  draws into ImGui's background draw list and the result is read back and written with stb_image_write).
- The preview itself lives in `mhw-gui-editor/GUIPreview.cpp` (`GUIPreviewRenderer`). The editor's Preview window and the CLI call
  the same code, so a rendering fix shows up in both.
- Adding a command: write `make_x_command()` returning the argparse parser and the function to run, register it in `Main.cpp`.
