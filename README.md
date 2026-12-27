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
  - Per-game mod selection, built-in **Marketplace** (one-click browse, SHA-256 verified install, SemVer updates, optional GitHub mirror prefix), and `.gmmod` drag-and-drop installation & removal (clean upgrades/uninstalls without touching user `data/`).
  - Real-time Console, Live Room/Instance Variable Inspector (read & edit), and interactive JS REPL.

## Writing a Mod

GMML ships with a standalone developer CLI (**`gmml.exe`** in `build/bin/`). Add `build/bin/` to your `PATH` (or invoke `.\build\bin\gmml.exe` directly) to scaffold, deploy, test, and package mods.

### 1. Create a Mod Project

```powershell
gmml new hello_world --name "Hello World" --author YourName
cd hello_world
```

This generates a standalone repository following the standard GMML mod layout (with `gmml.d.ts` embedded from `gmml.exe` for immediate VS Code IntelliSense):

```text
hello_world/
├── mod/               # Pure runtime & packable mod root (1:1 with mods/<id>/ and .gmmod)
│   ├── manifest.json  # Mod metadata (id, name, version, author, entry)
│   └── main.js        # ES Module entry script
├── types/
│   └── gmml.d.ts      # GMML API definitions (refresh anytime via `gmml update-types`)
├── jsconfig.json      # Enables automatic IntelliSense across mod/**/*.js
├── README.md
└── .gitignore
```

*(Optional: keep user-editable starter configs or asset packs in a sibling `presets/` folder matching the `data/<mod_id>/` layout so they stay separate from the `.gmmod` package and can be deployed via `gmml deploy --presets` or extracted directly into `data/<mod_id>/`.)*

### 2. Edit Your Mod

Open the project folder in VS Code and edit `mod/main.js`:

```js
const hud_font = gm.font_add("Microsoft YaHei UI", 16);

gm.hook_draw_gui(() => {
    gm.draw_set_font(hud_font);
    gml.draw_set_color(c_white);
    gm.draw_text(16, 16, `Room: ${gml.room_get_name(gm.variable_builtin_get("room"))}`);
});
```

### 3. Deploy & Test

Deploy `mod/` cleanly into GMML's runtime `mods/` directory and launch a game directly from the terminal (or enable the mod in `gmml_launcher.exe`):

```powershell
# Mirror mod/ into <gmml>/mods/hello_world/ (add --presets to also copy presets/ into data/)
gmml deploy

# Launch any GM8 / GMS1 / GMS2 executable with your mod injected
gmml run "D:\Games\MyGame.exe" --mods hello_world
```

### 4. Package & Distribute

```powershell
# Package mod/ into dist/hello_world-0.1.0.gmmod
gmml pack

# Install or upgrade a .gmmod archive via CLI (players can also drag & drop it onto gmml_launcher.exe)
gmml install dist/hello_world-0.1.0.gmmod
```

### CLI Command Reference

| Command | Description |
|---|---|
| `gmml new <id> [dir]` | Scaffold a new mod repository (`--name`, `--author`) |
| `gmml deploy [path]` | Atomically mirror `mod/` into `<gmml>/mods/<id>/` (`--presets`, `--force-presets`) |
| `gmml pack [path] [-o file]` | Validate and pack `mod/` into a `.gmmod` archive (default: `dist/<id>-<ver>.gmmod`) |
| `gmml install <file\|id>` | Install or upgrade a local `.gmmod`/`.zip` package or a Marketplace mod by ID |
| `gmml remove <id>` | Remove an installed mod from `<gmml>/mods/` (`--purge-data` to also delete `data/<id>/`) |
| `gmml search [keyword]` | Search available mods in the GMML Marketplace registry |
| `gmml update [id]` | Check and update installed Marketplace mods (all or a specific mod ID) |
| `gmml update-types [path]` | Sync the latest embedded `gmml.d.ts` into `types/gmml.d.ts` |
| `gmml list` | List installed mods in `<gmml>/mods/` and their `data/` status |
| `gmml run <game.exe>` | Launch and inject a game (`--mods id1,id2`, `--no-mods`, `-- <args...>`) |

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
- `gmml.exe` — developer & Marketplace CLI (`new`, `deploy`, `pack`, `install`, `remove`, `search`, `update`, `update-types`, `list`, `run`)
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
docs/           # TypeScript API definitions (docs/gmml.d.ts)
third_party/    # Local dependencies (imgui, json, miniz, quickjs-ng, safetyhook, zydis)
```
