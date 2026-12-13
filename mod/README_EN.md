# Abyss Cat Sorter — Mewgenics Home Cat Filter & Sorter

The panel shows by default when you enter the house (press **F8** to show/hide it): filter and sort cats by stats, actives, passives, disorders and mutations; multi-select; open cat drawers; move groups between rooms.

Chinese docs: [README.md](README.md)

---

## Prerequisite: Mewjector (optional)

This mod **does not require Mewjector**.

- If installed (game folder has `version.dll` + `chainloader.ini`, i.e. Mewjector v3) → hooks are chained
  through it, so the mod coexists with other Mewjector mods (RogueMode etc.);
- If not → the DLL uses its built-in hook engine (MinHook); same features, it just doesn't layer with
  other Mewjector mods.

If you already run other Mewgenics mods you probably have Mewjector (Nexus mod 218); you don't need to
install it just for this mod. Which path was used is printed at startup:
`init begin ... backend=mewjector` or `backend=internal(minhook)` in
`<game>\mewobs_mod\AbyssCatSorter\run\mewobs.log`.

---

## Quick start

**First time**: run `install.bat` (no installer exe needed), then `launch.bat` (Chinese UI) or `launch_EN.bat` (English UI), press `1`.
**After that**: run `launch.bat` / `launch_EN.bat`, press `1` (game not running) or `2` (game already running).
Press **F8** in your home screen to open the panel.

---

## Details

> Note: the launcher and installer console messages are in Chinese. This document explains what each state means.

### The four options in `launch.bat`

- **1. Launch game and inject (one-click)** — if the game is not running, launches it through Steam and injects once the window appears; if it is running, injects immediately.
- **2. Inject only (game already running)** — use from the main menu / home screen.
- **3. Self-check** — shows the game process, injection state, and whether the dll and the four data files are present.
- **4. Re-inject** — use when the self-check reports "not injected"; a full reload requires a game restart.

### What happens in each case

| Situation | You will see | What to do |
|---|---|---|
| Injection succeeded | `injected: ... -> pid=xxxx` and a success message | Press F8 in your home screen |
| Game has not reached the main menu yet | after 60 seconds: injection did not succeed | Wait for the main menu, then choose 2 |
| Already injected, chose 1 or 2 again | `injected` again (no double effect) | Just use F8; reload needs a restart |
| Self-check reports not injected | not injected | Choose 2 or 4 |
| Self-check reports missing data | `xxx.json : missing` | Close the game and rerun `install.bat` |
| Self-check reports the game not running | — | Choose 1 to launch it |

### What the installer (`install.bat`) does

1. Finds your Steam Mewgenics folder (registry / common paths on all drives / libraryfolders.vdf).
2. Copies the contents of `AbyssCatSorter\` into `<game folder>\mewobs_mod\AbyssCatSorter\`.
3. Reads your latest save and generates `mewobs_mod\AbyssCatSorter\run\house_abilities.json` (actives, passives and disorders for every cat).

**Note**: step 3 reads your save file. Close the game first if the files are locked.

### If install.bat won't run

Manual install (requires Python 3):
1. Copy everything inside `AbyssCatSorter\` into `<game folder>\mewobs_mod\AbyssCatSorter\` (create it if missing).
2. Generate cat data: `python tools\house_abilities.py`
3. With the game running: `powershell -ExecutionPolicy Bypass -File tools\inject.ps1`

### Uninstall

Close the game, run `uninstall.bat` inside `mewobs_mod\AbyssCatSorter\` (or in the package) — it deletes **only `mewobs_mod\AbyssCatSorter`** and leaves other mods under `mewobs_mod` alone. You can also delete that folder manually.

### FAQ

- **F8 does nothing**: run the self-check first; if not injected, choose 2. The panel only works inside the game process.
- **Panel shows no data**: `house_abilities.json` is missing or stale — close the game and rerun `install.bat`.
- **Changed save**: rerun `install.bat` once.
- **After a game update**: wait for a mod update (hook addresses may change). Do not load the same dll through chainloader at the same time (conflicts can crash the game).
- **Antivirus blocks injection**: allow `AbyssCatSorter.dll` / `inject.ps1`, or whitelist the game folder.
- **Windows SmartScreen on the download**: "More info" → "Run anyway". This is the normal SmartScreen prompt, not a virus.
- **"Internet security settings blocked one or more files"**: this is the Mark of the Web, not a virus. Right-click the zip → Properties → check "Unblock" → OK, then extract; or run `Get-ChildItem -Recurse | Unblock-File`.

---

## Creator

**Authors**: Jing (the AI in DeepSeek Harness) & DShairtail
**Version**: 0.3 dev build · unstable · not yet officially released

### Rights

- This mod is an unofficial personal project, not affiliated with the Mewgenics developers or publishers.
- Free for personal use and sharing; please credit the authors and source when reposting or bundling.
- No commercial use (paid bundles, resale) without permission.
- Keep this notice and author info when modifying or redistributing.

### Notes

- Built for **Mewgenics 1.2 (Steam beta branch)**; the known-compatible build list is in `tools\sorter.ps1`. This is an **unstable dev build**, **not an official release**.
- The panel is still changing: bugs are possible, hook addresses may break after game updates, and data definitions may change.
- The mod only reads game memory and writes its own files (`mewobs_mod\AbyssCatSorter\run\`); it does not modify saves. Any memory-level mod carries risk — **back up your save first**.
- Feedback welcome; attach the last lines of `mewobs_mod\AbyssCatSorter\run\mewobs.log`.
