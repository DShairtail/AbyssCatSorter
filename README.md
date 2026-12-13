# Abyss Cat Sorter

An unofficial, local-only overlay for **Mewgenics** (Steam AppID 686060) that helps you
filter the cats in your house by stats, abilities, and mutations.

Not affiliated with, endorsed by, or associated with the developers or publishers of
Mewgenics. Single-player tool, runs locally, no network access, no telemetry.

## What it does

- F8 toggles an in-game panel over the house screen.
- Filter cats by live stats (strength/dex/…), age, room, libido, passives, disorders,
  mutations, or custom ability sets.
- Multi-select results, drag-select rows, sort by name/age, save/load filter presets.
- Chinese / English UI (switch in the settings window).

## Requirements

- Windows 10/11, Mewgenics installed via Steam
- Visual Studio 2022 (MSVC x64) to build the DLL
- Dear ImGui 1.92.3 (vendored in `third_party/imgui`)
- MinHook (vendored in `third_party/minhook`, BSD-2-Clause) — used only when Mewjector is absent

## Build

1. Install **Visual Studio 2022** with the "Desktop development with C++" workload.
2. Open the **x64 Native Tools Command Prompt for VS 2022** (or call `vcvars64.bat`).
3. From the repository root, run:

```bat
build.cmd
```

It compiles `src/*.cpp` + `third_party/imgui` + `third_party/minhook` and writes `build\mewobs.dll`.

Release packaging (optional): rename the built DLL to `AbyssCatSorter.dll`, put it in a
mod folder together with the scripts from `mod\` and a portable Python runtime, and ship
that folder as a ZIP. The released archive is exactly this: the DLL built from the sources
above + the launcher scripts + a portable Python runtime (used only to read the local save).

## Layout

- `src/` — DLL sources (overlay UI, house data readers, filters, sets, `hook_compat.*` hook backend)
- `third_party/imgui/` — Dear ImGui (MIT; see `third_party/imgui/LICENSE.txt`)
- `third_party/minhook/` — MinHook (BSD-2-Clause; see `third_party/minhook/LICENSE.txt`)
- `mod/` — launcher / installer scripts (PowerShell + Python), bat entry points
- `build.cmd` — MSVC build script

## How it hooks the game

The DLL hooks the game's rendering entry point at runtime (IAT hook on `Gdi32!SwapBuffers`)
and renders an ImGui overlay. Game function addresses are located with byte-pattern
scanning at startup; no game code or assets are redistributed.

Game-function hooks go through `src/hook_compat.*`: if **Mewjector v3** is installed
(`version.dll` with the `MJ_*` exports), hooks are chained through it (priority 100, so we
coexist with other Mewjector mods); otherwise an embedded **MinHook** patches the targets
directly. The startup log says which backend was used (`backend=mewjector` or
`backend=internal(minhook)`).

## License

MIT — see [LICENSE](LICENSE). Dear ImGui is MIT-licensed.
