<p align="center">
  <img src="src/launcher/gmml.png" alt="GMML" width="128" height="128">
</p>

# GMML — GameMaker Mod Loader

A universal Windows runtime mod loader for GameMaker games powered by in-memory hooking and embedded JavaScript (**QuickJS-NG**).

Unlike traditional GameMaker mod workflows that unpack and patch `data.win` or game executables on disk, GMML injects at launch and hooks engine internals in memory—leaving game files untouched and supporting **YYC-compiled** games as well as VM and legacy GM8 builds.

## Supported Runtimes

- **GameMaker 8.0 / 8.1** (x86)
- **GameMaker: Studio 1.x** (x86 VM, YYC, and single-file self-extracting builds)
- **GameMaker Studio 2 / GameMaker (2022–2026+)** (x86 & x64, VM & YYC)

## Features

- **Zero-Patch Runtime Hooking**: Launches games cleanly without modifying executables or asset archives.
- **JavaScript Modding (ES Modules)**:
  - Embedded **QuickJS-NG** runtime with per-mod sandboxed ES Module `import`/`export` and `.json` imports.
  - GML-style `snake_case` runtime API (`gm.*`), dynamic native built-in proxy (`gml.*`), built-in GML constants, and full editor IntelliSense via [`docs/gmml.d.ts`](docs/gmml.d.ts).
- **Multi-Granularity Hooks**:
  - Frame & room hooks: `hook_step_pre`, `hook_step_post`, `hook_draw_world`, `hook_draw_gui`, `hook_room_start`, `hook_room_end`.
  - Fine-grained interception: object events (`hook_event_pre` / `hook_event_post` with cancellation), built-in GML functions (`hook_builtin`), and compiled YYC functions (`hook_yyc`).
- **Unified Engine Interop**:
  - Cross-version global, built-in, and instance variable read/write (including 1D, 2D, and GMS2.3+ nested arrays).
  - Unified `gm.asset_get_index`, `gm.instance_list`, `gm.instance_create`, `gm.instance_destroy`, and `gm.with` across GM8, GMS1, and GMS2.
- **Cross-Engine Unicode Text Rendering**:
  - On-demand Unicode glyph atlas (`gm.font_add`, `gm.font_delete`, `gm.draw_set_font`, `gm.draw_text`, `gm.string_width`, `gm.string_height`) supporting CJK/non-ASCII text, Windows system fonts, and mod-bundled `.ttf`/`.otf` files consistently from GM8.0 through GMS2.
- **Sandboxed Mod Storage & Asset Bridge**:
  - Separate per-mod persistent storage (`fs.read_text`, `fs.write_text`, `fs.exists`, `fs.is_dir`, `fs.list_dir`) under `data/<mod_id>/`, isolated from read-only `mods/<mod_id>/` code and supporting `import("data:...")` for user-supplied JS/JSON configs.
  - `fs.asset_path()` and `fs.data_asset_path()` bridge both bundled mod assets and user-provided `data/<mod_id>/` assets into GMS1/GMS2 sandboxes so `gml.sprite_add()`, `gml.audio_create_stream()`, etc. work out of the box.
- **Dockable ImGui Launcher & Live Tools**:
  - Game library with executable/folder drag-and-drop, recursive folder scanning, native icons, search, and name/recently-played sorting.
  - Per-game mod selection and `.gmmod` one-click packaging & installation (clean upgrades without touching user `data/`).
  - Real-time Console, Live Room/Instance Variable Inspector (read & edit), and interactive JS REPL.

## Writing a Mod

Each mod lives in `mods/<mod_id>/` with a `manifest.json` and an ES Module entry script (see [`mods/example_hud`](mods/example_hud)):

**`mods/hello_world/manifest.json`**
```json
{
  "id": "hello_world",
  "name": "Hello World",
  "version": "1.0.0",
  "author": "YourName",
  "entry": "main.js"
}
```

**`mods/hello_world/main.js`**
```js
/// <reference path="../../docs/gmml.d.ts" />

const hud_font = gm.font_add("Microsoft YaHei UI", 16);

gm.hook_draw_gui(() => {
    gm.draw_set_font(hud_font);
    gml.draw_set_color(c_white);
    gm.draw_text(16, 16, `Room: ${gml.room_get_name(gm.variable_builtin_get("room"))}`);
});
```

Mods can be packaged into `.gmmod` archives directly from the launcher and installed by dropping `.gmmod` / `.zip` files onto the launcher window.

### Recommended Mod Repository Layout

For standalone mod projects, keep shippable mod files inside a dedicated `mod/` subdirectory so development files (`README.md`, `presets/`, `types/`, `analysis/`, `dist/`) never leak into `.gmmod` packages:

```text
my-mod/
├── mod/               # Pure runtime & packable mod root (1:1 with mods/<id>/ and .gmmod)
│   ├── manifest.json
│   ├── main.js
│   └── ...
├── presets/           # Optional external user configs/packs (distributed separately for data/<id>/)
├── types/
│   └── gmml.d.ts      # Copy of docs/gmml.d.ts for standalone IDE IntelliSense
├── jsconfig.json      # Includes mod/**/*.js and types/**/*.d.ts
├── dist/              # (gitignored) Built .gmmod release archives
└── README.md
```

Use the bundled **`gmml.exe`** CLI (add `build/bin/` to your `PATH`) to scaffold, deploy, package, and test mods from the terminal:

```powershell
# Create a new mod project following the standard layout (with embedded gmml.d.ts)
gmml new my_mod --name "My Mod" --author YourName
cd my_mod

# Copy mod/ cleanly into <gmml>/mods/my_mod/ (add --presets to also copy presets/ into data/)
gmml deploy

# Package mod/ into dist/my_mod-0.1.0.gmmod
gmml pack

# Launch a game directly with GMML injected
gmml run "D:\Games\MyGame.exe" --mods my_mod

# Refresh types/gmml.d.ts after upgrading GMML
gmml update-types
```

## Building from Source

### Requirements
- Windows 10/11 (x64)
- Visual Studio with **Desktop development with C++** (MSVC C++23)
- CMake 3.28+ and Ninja

### Build
```powershell
git clone --recursive <repo-url>
cd gmml
.\build.ps1 -Config Release
```

*(If already cloned without `--recursive`, run `git submodule update --init --recursive` first.)*

This builds both x64 and x86 targets and places all binaries in `build/bin/`:
- `gmml_launcher.exe` — ImGui desktop launcher
- `gmml.exe` — developer CLI (`new`, `deploy`, `pack`, `install`, `update-types`, `list`, `run`)
- `gmml_core_x64.dll` / `gmml_core_x86.dll` — injected runtime core DLLs
- `gmml_inject_x86.exe` — WOW64 helper for launching x86 games from the x64 launcher

## Project Structure

```text
src/
  common/       # Shared logging, PE inspection, GMValue, Named Pipe IPC, .gmmod packager, launcher core
  core/         # Core DLL, HookBus, Unicode FontAtlas, GM8 & GMS backends, QuickJS engine
  injector_x86/ # 32-bit launch & injection helper
  launcher/     # ImGui dockable desktop launcher & live inspector
  cli/          # Developer CLI tool (gmml.exe) with embedded gmml.d.ts
mods/           # Example mod source (mods/example_hud)
docs/           # TypeScript API definitions (docs/gmml.d.ts)
third_party/    # Local dependencies (imgui, json, miniz, quickjs-ng, safetyhook, zydis)
```
