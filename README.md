# MHW/MHGU GUI Editor
An editor for the MHW and MHGU GUI files (.gui)

In its current state it is not much more than a glorified 010 Editor template
with some convenience features such as a texture viewer and a proper object tree.
(There are a couple more things ofc)

![Screenshot](https://github.com/Fexty12573/mhw-gui-editor/blob/master/Screenshot%202023-08-06%20181249.png)

# Usage
### Setup (MHW)
Set your chunk and nativePC directories in the settings menu (Tools > Options).
This lets the editor load textures and display them. If a texture is present in your nativePC, then
that texture will be displayed instead of the one in the chunk directory.

**Note:** "Chunk directory" refers to the directory where you *extracted* the chunks.

### Setup (MHGU)
Set your ARCFS directory in the settings menu (Tools > Options). This would *usually* be the main directory where all arcs are extracted. 
**However**, for most situations, setting this to your extracted `romfs` directory works as well since most gui textures exist outside of ARCs.
The editor will look in this directory to load textures and other resources. 

### To start editing
File > Open > Select a .gui file

# Features
- Editing of these GUI properties
  - Animations
  - Objects
  - Sequences
  - ObjectSequences
  - InitParams
  - Params
  - Instances
  - FontFilters
- A texture viewer and parameter editor

# Building
Dependencies are managed with a [vcpkg manifest](vcpkg.json) (pinned with a `builtin-baseline`), so there is nothing to
install by hand. You need:
- Visual Studio with the C++ desktop workload (the project uses the `v145` toolset)
- [vcpkg](https://github.com/microsoft/vcpkg/) with `VCPKG_ROOT` pointing at it and MSBuild integration enabled once
  (`vcpkg integrate install`). Visual Studio's bundled vcpkg works as well.

Then open `mhw-gui-editor.sln` and build (x64 Debug/Release). The first build installs the packages into `vcpkg_installed/`
(a few minutes), later builds reuse them. From a command line:
```
msbuild mhw-gui-editor.sln -p:Configuration=Release -p:Platform=x64
```
To update the dependencies, bump `builtin-baseline` in `vcpkg.json` (`vcpkg x-update-baseline`).

# Todo
- [ ] Allow editing the rest of the GUI properties
- [ ] Allow inserting new objects without breaking the file
- [ ] Allow inserting new textures without breaking the file
- [ ] Add a preview window (maybe, would be cool but would need full understanding of the file)
