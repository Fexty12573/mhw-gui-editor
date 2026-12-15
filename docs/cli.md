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
set        changes init params of objects / instances / object sequences and saves the file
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

## dump
`dump <file> [--section NAME]... [--animation ID|NAME] [-o out.json]`. Sections: `header animations sequences objects
object-sequences instances textures resources general-resources flows flow-processes font-filters messages vertices` (the vertex
buffer only on request). `--animation` keeps the objects, sequences and object sequences of one animation. An object's
animation sequences are the object sequences `objectSequenceIndex + 0 .. sequenceCount-1` (sequenceCount from its animation);
every object sequence lists its animated params with their key frames (`frame`, `mode`, `value`, `curve` for hermite keys).

## Internals
- `mhw-gui-cli/` has the commands (`Cmd*.cpp`), the JSON serializers (`Json.cpp`), argument helpers (`Common.cpp`) and the headless
  renderer (`Offscreen.cpp`: a D3D11 device without a window plus an ImGui context without a platform backend; the preview code
  draws into ImGui's background draw list and the result is read back and written with stb_image_write).
- The preview itself lives in `mhw-gui-editor/GUIPreview.cpp` (`GUIPreviewRenderer`). The editor's Preview window and the CLI call
  the same code, so a rendering fix shows up in both.
- Adding a command: write `make_x_command()` returning the argparse parser and the function to run, register it in `Main.cpp`.
