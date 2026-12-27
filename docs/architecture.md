# GMML — GameMaker Mod Loader

## Overview

GMML is a runtime memory-hooking and JavaScript (`quickjs-ng`) mod loader for GameMaker games on Windows. Instead of patching `data.win` or game executables on disk, GMML injects a native core DLL into the game process at startup, discovers the GameMaker runtime interface dynamically in memory, and exposes a unified scripting API across:

- **GM 8.0** (x86, Delphi 7 `AnsiString`, D3D8)
- **GM 8.1** (x86, Delphi 2010 `UnicodeString`, D3D8)
- **GMS 1.4** (x86, MSVC C++, D3D9 — VM & YYC)
- **GMS 2 / GameMaker 2022+** (x86 & x64, MSVC C++, D3D11 — VM & YYC)

Primary focus areas:
1. **Multiplayer / HUD / Stats / Boss Pattern Mods** (world-space sprite/overlay rendering, GUI HUDs, live state reflection including arrays & alarms, event/script hooks, persistent storage, and async networking).
2. **Gameplay / Logic Mods** (reading/writing global & instance variables, calling arbitrary built-in GML functions, hooking object events and scripts on both VM and YYC).

## High-Level Architecture

```
+-------------------------------------------------------------------+
|  gmml_launcher.exe (x64, Win32 + D3D11 + Dear ImGui)              |
|  - Game library & auto x86/x64 suspended launch + injection       |
|  - Mod manager & one-click script hot reload                      |
|  - Live Inspector (room, active instances, variables, alarms)     |
|  - Live console & JS REPL (via Named Pipe IPC)                    |
+-------------------------------+-----------------------------------+
                                | Named Pipe IPC (JSON-lines)
+-------------------------------v-----------------------------------+
|  gmml_core_x86.dll / gmml_core_x64.dll (injected into game)       |
|                                                                   |
|  [QuickJS-NG Script Engine & ModManager]                          |
|     - gm.*, gml.*, fs.*, console.*, net.* (Phase 2)               |
|     - GML snake_case API, per-mod data dir & hot-reload           |
|                                                                   |
|  [HookBus & CoreApp]                                              |
|     - hook_step_pre / hook_step_post                              |
|     - hook_draw_world / hook_draw_gui (auto draw-state guard)     |
|     - hook_room_start / hook_room_end (Phase 2: event / script)   |
|                                                                   |
|  [IGMRuntime Hardware/Engine Abstraction Layer]                   |
|     +-- Backend GM8  (Delphi register ABI, Ansi/UTF-16LE strings) |
|     +-- Backend GMS  (x86/x64 C++ ABI, RValue/RefString, VM+YYC)  |
+-------------------------------------------------------------------+
```

## Key Design Principles

1. **Zero Hardcoded Struct Offsets Where Possible**:
   - Every GameMaker runner from GM8.0 through modern GMS2 registers its full built-in GML library into `The_Functions[]` / `the_functions[]` using plaintext names.
   - Startup-time injection (`CREATE_SUSPENDED` + `Function_Add` hook, plus runtime string-xref fallback) captures all built-in functions cleanly across versions without depending on `CInstance` or `CRoom` field layouts.
   - Instance enumeration (`instance_number(-3)` + `instance_find(-3, i)`), asset lookup (`object_get_name`, `room_get_name`, `sprite_get_name`, `asset_get_index`), and variable reflection (`variable_instance_get/set` on GMS, `Code_Variable_Find` + `Variable_GetValue/SetValue` on GM8) work uniformly across generations.
2. **YYC First-Class Support**:
   - YYC executables strip `CODE/VARI/FUNC` bytecode chunks from `data.win` (or embed WAD inside the `.exe`), but retain plaintext `gml_Object_*` / `gml_Script_*` descriptors in `SLLVMVars::pGMLFuncs` initialized by `InitLLVM`.
   - Event callbacks still route through `Perform_Event_Object` / `ExecuteIt`; direct YYC script calls can be intercepted by inline-hooking `pGMLFuncs[i].pFunc` via SafetyHook.
3. **Draw-State Isolation**:
   - Mod callbacks in `onDrawWorld` and `onDrawGui` invoke the game's native `draw_*` functions (automatically supporting D3D8, D3D9, and D3D11 in world and screen coordinates).
   - `CoreApp` snapshots and restores GM's global draw state (`color`, `alpha`, `font`, `halign`, `valign`) around mod draw hooks so mods cannot corrupt the game's own rendering.
4. **Dual-Architecture Build**:
   - `gmml_launcher.exe` (x64) inspects the target executable's PE header and launches either directly (for x64 games, injecting `gmml_core_x64.dll`) or via `gmml_inject_x86.exe` (for x86 games, injecting `gmml_core_x86.dll`).

## Directory Structure

All `.h` and `.cpp` files live together in their module directory. Third-party dependencies live under `third_party/`.

```
gmml/
├── CMakeLists.txt
├── build.ps1
├── docs/
│   ├── architecture.md
│   └── gmml.d.ts                 # TypeScript declarations for JS mod IntelliSense
├── third_party/
│   ├── imgui/
│   ├── safetyhook/
│   ├── zydis/
│   ├── quickjs-ng/
│   └── json/
├── src/
│   ├── common/                   # Shared types, PE utilities, logging, Named Pipe IPC
│   ├── core/                     # Builds gmml_core_x86.dll & gmml_core_x64.dll
│   │   ├── backend_gm8/          # GM 8.0 / 8.1 Delphi runtime backend
│   │   ├── backend_gms/          # GMS 1.4 / GMS 2 VM & YYC runtime backend
│   │   └── script/               # QuickJS-NG engine & mod manager
│   ├── injector_x86/             # Builds gmml_inject_x86.exe for WOW64 injection
│   └── launcher/                 # Builds gmml_launcher.exe (Win32 + D3D11 + ImGui)
├── mods/
│   └── example_hud/              # Read-only mod code & bundled assets
└── data/
    └── <mod_id>/                 # Persistent per-mod user data, configs, and custom assets
```

## Build

Requires Visual Studio (MSVC with C++20/23 support), CMake 3.28+, and Ninja:

```powershell
.\build.ps1
```

Outputs are placed in `build/bin/`:
- `gmml_launcher.exe` (x64)
- `gmml_core_x64.dll` (x64)
- `gmml_core_x86.dll` (x86)
- `gmml_inject_x86.exe` (x86)

## Phased Roadmap

- **Phase 1 (Minimal Common Closed Loop)**:
  - Dual-arch launcher + suspended injection + Named Pipe IPC.
  - GM8 (8.0/8.1) & GMS1/GMS2 (VM/YYC, x86/x64) runtime detection, `Function_Add` capture, `DoAStep` & `Draw_Room` hooks, global/instance/array variable access.
  - QuickJS-NG engine (`gm`, `gml`, `fs`, `console` in GML `snake_case` style), hot reload, live Inspector in Launcher, `example_hud` sample mod.
- **Phase 2 (Multiplayer & Boss HUD Foundations)**:
  - `onRoomStart` / `onRoomEnd`, `onEvent` / `onScript` (including YYC `InitLLVM`/`pGMLFuncs` dynamic inline hooks).
  - Background-threaded `net` module (TCP / UDP / WebSocket client with main-thread callback dispatch).
- **Phase 3 (Optional Rich In-Game Overlay)**:
  - In-game D3D8 / D3D9 / D3D11 ImGui overlay for native CJK HUDs, boss timelines, and multiplayer chat boxes.
