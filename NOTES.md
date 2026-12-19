# P5R mods: working notes

Find a section: Grep `^#{2,5} ` for the outline, then Read that section.

## Build and layout

- Layout and build commands: README.md, section "Source code and building".
- Toolchain: MSYS2 UCRT64 GCC; CMake 4.4.5; Ninja; preset `default` in `CMakePresets.json`; build folder `build/`.
- C++20; `-Wall -Wextra -Werror`; each `<id>.native.dll` linked with `-static -s`, so no MinGW runtime DLLs ship.
- MinHook pinned at 1.3.4; source in `third_party/minhook`; built as a static library.
- C# part: CMake target `<id>.shim` runs `dotnet build` on the mod csproj; intermediates in `build/dotnet`.
  - `mods/Directory.Build.props` and `.targets` give every mod the same csproj settings and compile `shim/*.cs` into it.
  - Only package: `Reloaded.Mod.Interfaces` 2.4.0; the mods have no `ModDependencies`.
- `dist/<id>` holds only ModConfig.json, `<id>.deps.json`, `<id>.dll`, `<id>.pdb`, `<id>.native.dll`.
  - Exception: `dist/p5rpc.dlss` also holds `nvngx_dlss.dll` and `LICENSE-*.txt`: Luma, NVIDIA-DLSS, MinHook.
  - They are copied by a POST_BUILD step of `p5rpc.dlss.native`.
- `mods/<id>/src/STRUCTURE.md`: map of the files, calls, file variables and includes of each mod.
  - Drafted by a scratch script that parses the C++ files; `.S` thunk links added by hand.
- `mods/<id>/src/game.h`: the game facts of a mod in `namespace game`, without comments; one entry each in `game.md`.
  - Facts: signatures (`*_signature`), offsets, game values, function types (`*Function`), game structs, typed wrappers.
- `.clang-format` at the root = copy of the user's template; run `clang-format -i` on all C++ files after edits.
  - Adds `PenaltyReturnTypeOnItsOwnLine: 1000`, so that a long header breaks between parameters.
- C library calls are written `std::memcpy` and so on; `strnlen` is POSIX and stays unqualified.
- Set Palace Security: one source file, `security_level.cpp`; `mod.cpp` and `security_level.h` merged into it.

### Offline checks (`tests/install_check`)

- Git-ignored through `tests/.gitignore`; CMake adds `check.<id>` targets only when `tests/install_check/main.cpp` exists.
- Run: `build/tests/check.<id>.exe tests/install_check/<id>.json build/tests/out`; exit code 0 = every install step passed.
- Maps the Steam `P5R.exe` at its preferred base 0x140000000; P5R.exe has no relocations.
  - The check exe is linked at image base 0x10000000000 to keep that range free.
- `<id>.json` = the default settings of the mod.

### DLSS frame check (`tests/dlss_check`)

- Git-ignored; target `check.dlss_frame`, added only when the DLSS SDK and `tests/dlss_check/main.cpp` exist.
- Run: `build/tests/check.dlss_frame.exe <absolute folder with nvngx_dlss.dll>`; exit code 0 = all checks passed.
  - A relative folder makes NGX's `nvLoadSignedLibraryW` fail on the bundled DLL; Reloaded passes absolute paths.
  - `build/tests/dlss_run` holds a copy of `nvngx_dlss.dll` for this.
- Simulates 4 frames on a real device: native size with output unknown, DLAA, 50% scale, switch off.
  - Uses the game's light, bloom select and FXAA pixel shaders, found by CRC in P5R.exe.
  - Patches the present function to `mov al,1; ret`; jumps from the upload and sampler functions into capture functions.
- Checks jitter, the slot 2 re-send, sampler bias -1 and -2, the Map conversion, the DLAA color readback, NGX round-trip.

## Shim and native contract

- `shim/Startup.cs`: loads `<id>.native.dll` from the mod folder; exports `mod_start`, `mod_apply_settings`, `mod_set_suspended`.
- `mod_start(core::ModHost*, settings_json)`: `ModHost` = size, log writer, mod folder; false = the mod is not started.
- Settings: the `Config` object serialized to UTF-8 JSON with Reloaded's serializer options; read by `core::Settings`.
  - `core::parseSettings` is a flat parser; `core::getBool(Config, name)`, `core::getInt`; no nesting.
- `mod_start` runs at `OnModLoaderInitialized`, the point where Reloaded's start-up scanner runs.
  - Other mods' hooks may already be in the game code; signatures must allow for that.
- Config changes call `mod_apply_settings`; Suspend/Resume call `mod_set_suspended`; `CanUnload` = false.
- Log lines get the `[<id>] ` prefix in the shim; `core::writeLog` (2048-byte buffer) or `core::writeLogText` (any length).
- `core::mirrorLog(name, title)` copies log lines to a file in the mod folder.

## Shared C++ code (`core/`)

- `hook.h`: MinHook wrappers `createHook`, `enableHook`, `setHooksEnabled`.
- `image.h`: `findPattern`, a Boyer-Moore-Horspool search over the whole P5R.exe image.
- `memory.h`: `allocateNear` = bump allocator over 64 KB RWX blocks within ±0x60000000 of a site.
  - `placeJumpNear` writes a 14-byte `FF 25` absolute jump; `retargetCall` rewrites a rel32; `writeCode`, `exchangePointer`.
- Assembly thunks: GNU as, Intel syntax, `.S` files in a mod's `src`; they pass the caller's registers to C++.

## Mods

| Mod | Version | Notes |
| --- | --- | --- |
| p5rpc.confidanttoggles | 2.0.0 | `Config.cs` and `src/switches.h` generated by `tools/gen_config.py` |
| p5rpc.quietnavigator | 2.2.0 | |
| p5rpc.removescreeneffects | 1.3.0 | ID was `p5rpc.nodashblur` until 2.2.2 |
| p5rpc.quietregen | 2.0.0 | |
| p5rpc.setpalacesecurity | 2.0.0 | |
| p5rpc.performancefix | 0.8.0 | |
| p5rpc.perfprobe | 0.18.0 | local only; `.gitignore` with `*` in its folder |
| p5rpc.dlss | 0.3.0 | built only when `third_party/dlss/include/nvsdk_ngx.h` exists |
| p5rpc.noambushadvantage | 1.0.3 | |

#### Confidant toggles (`p5rpc.confidanttoggles`)

- `gen_config.py` was changed to also write `src/switches.h`, but not re-run: `INIT/CMM.BIN` is not on this PC.
  - It writes the tables in `namespace switches`, in the current `switches.h` layout.
  - TODO: confirm that a re-run gives the same `Config.cs` and `switches.h`.

#### Quiet Navigator (`p5rpc.quietnavigator`)

- Slot map, message groups and the embedded message files: `mods/p5rpc.quietnavigator/reverse-engineering.md`.
- RB weakness hints (`SilenceWeaknessHints`, default off): matched by message index 442-457, not by a replaced slot.
  - Slots 29-39 queue only these messages; they are called only from the battle UI handler 0x140a985a0.
- Morgana's "It's almost scary how good I am!" (`SilenceMorganaBoast`, default off): message 374 with speaker Morgana.
  - User's config has `SilenceKnockdowns` off; the line is a knockdown line, so it is checked apart from the tag kind.
  - Futaba and Akechi use message 374 for their own line about Mona; the speaker check keeps those.
  - Message groups and the voice code: RE doc, section "Knockdown lines and Morgana's boast".
  - TODO: confirm in code that only slot 13 queues message 374; known only from the message group.

#### No Ambush Advantage (`p5rpc.noambushadvantage`; `RemoveAmbushAdvantage`)

- User choice: only the player's ambush becomes normal; enemy ambush and forced advantages stay vanilla.
- Findings: `mods/p5rpc.noambushadvantage/reverse-engineering.md`.
- Works in game (1.0.2, user report): player ambush → normal battle; enemy ambush vanilla.
- Fix: request start type 2 → 0 during the battle setup 0x14090C790; restored after the call.
  - Start types from the test logs: 2 = player ambush (encounter 54), 1 = enemy ambush (encounter 76).
- Another installed mod hooks the setup start (first bytes `E9 A3 3A`); the signature uses body bytes at +0x1D.
- 1.0.3 removes the TEMP `[test]` logs.

#### Remove Screen Effects (`p5rpc.removescreeneffects`)

- 2.2.2: task log removed (task-creation hook at 0x1401943D0, `screenfilters-log.txt`); hunt finished.

##### Low security effect (`RemoveLowSecurityEffect`, label "Hide low security filter", default off)

- State: 2.2.1 works in game: skips the `fld_dng_filter` draw and the post-effect noise blur below 60%; user report.
- 2.1.0 in game: log showed a skip, but the blue filter stayed below 60%; user report.
  - 2.1.1 log: 2,400 skips per 10 s, level 12, visible, pulse alpha cycling; user: blue and pulse both stayed.
  - So `fld_dng_filter` draws are not the visible blue filter. TODO: confirm why its draws do not show.
- Ruled out in game, 2.1.2: `CutsceneCmd_Env_noiseBlur` apply (0x1409FB490) never ran in the user's Palace.
  - Probe 0.13.0 had seen a noise blur 1.00/frame from that Env node in field 151; not in this Palace.
  - Env apply fades node+0x5C by fade-in +0x78 and fade-out +0x7C over length +0x18; submits noise blur with node+0x58.
- Temporary log line and Env experiment removed in 2.1.3.
- Probe 0.16.0 automatic finder run, 91 candidates, 120 fps: no task or screen effect stands out.
  - Control: change 3.1; pulse = G +2.3, B +3.3 in 5% of cells, up to 39 levels; every candidate shows this noise.
  - Only `_pre <GFD>` (whole 3D scene) changes the screen: 98% of cells, R -39, G -26, B -16.
  - Noise blur dropped: whole-frame brightness spread 1.8 shown, 0.1 hidden; a lead, one sample.
  - Candidates 12-17 invalid: 12.4 s game pause, all zeros.
  - Invalid set: `_post <GFD>`, bg env, draw ALERT, field sky filter, `fld_dng_filter`, `fld_dng_filter_capture`.
  - Game pause: task thread waits at P5R.exe+0x29EF20; render thread still presents the same picture.
  - Same pause later, 73 s, after the run; TODO: confirm it is the lost-focus pause.
- Probe 0.16.1 rerun, render hiding: 70 of 91 measured, then a game pause; candidates 12-17 valid this time.
  - Pulse value = mean temporal spread of the top 5% cells: about 10-16 for every candidate and the control.
  - Only `_pre <GFD>` hidden removes it: 14.4 -> 1.6; `fld_dng_filter` 16.1 -> 12.0, noise.
  - So the pulse is inside the 3D scene render, not a 2D overlay; a black scene shows no pulse.
  - User: blue is "a bit everywhere", more at the top of the screen than the bottom.
- Probe 0.17.0 freeze pass: 15 of 90, then stuck; freezing `fld_dng_filter` made the Palace check pause the run.
  - Fixed in 0.17.1: the frozen Palace task counts as running.
  - 2 s phases align with the 4 s pulse: control swing 10.9 shown, 4.0 hidden; compare neighbors, not the two sides.
  - Swing gone: noise blur dropped, 14.0 -> 0.2; `_post <GFD>` frozen, 14.6 -> 0.01; neighbors 4-7.
  - Run 1 render hiding agreed: noise blur dropped, whole-frame spread 1.8 -> 0.1.
- Probe report: noise blur 1.00/frame during `_pre <GFD>` render, "no call site noted".
  - Values: d0 0.002-0.999, d1 0.5-49.8, white, alpha 06-FF.
- Direct calls to the noise blur submitter 0x140180D00, all in `.xcode`; found by scanning E8/E9 rel32:
  - 0x140DEC9CA: `EventCtrlPostEffect` callback 0x140DEC950; event effect queue; Ghidra: not in a procedure.
  - 0x1410969AA field fade 0x141096450 (d0 0.5); 0x1410D924D 0x1410D8FF0 (d1 = 16.7 d0); 0x14111D64B Third Eye.
  - 0x1409FB51D jmp: `CutsceneCmd_Env_noiseBlur` apply, never ran in that Palace.
- Event queue: task work+0x158 -> list head; node+0x10 = record, node+0x30 = next.
  - Record: +0 flags, bit 0 = skip once; +8 type; +0x10 params; types 0x56-0x5A, 0x74 = effects.
  - Type map: 0x56 radial, 0x57 straight, 0x58 noise blur, 0x59 distortion, 0x5A colour correction, 0x74 monotone.
- 2.2.0 hooked the call at 0x140DEC9CA; user: pulse "Still there"; log: hook placed, skip never logged; path unused.
- Post-effect class table 0x141DE23D0 in `.code`, 0x50 bytes per class, index = event type - 0x55; static in the file.
  - Entry: +0x00 Japanese UTF-8 name; +0x08 submit; +0x18 check; +0x20 create; +0x28 destroy; +0x40 u32 work size.
  - Classes: 1 radial, 2 straight, 3 noise blur ノイズブラー, 4 distortion, 5 fill, 6 lens flare, 7 colour correction.
  - Classes, continued: 8 monotone, 9 lens flare make, 10 motion blur 0x140180BE0, 11 afterimage blur 0x1401808D0.
  - Only pointer to 0x140180D00 outside code: the noise blur entry +0x08 = 0x141DE24C8.
  - Object submit 0x146B05FC0 in `.sdata`, via thunk 0x14024BB60: object+0x40 class, +0x60 params, +0x58 -> timing.
  - Submits when time at timing+4 >= object+0x44 or time <= 0; then `call [table + class*0x50 + 8]`, rcx = params.
  - Name getter 0x14024BAD0, unique signature; `lea rcx, table` at +2.
  - No direct call matches the measured values: field fade d0 0.5 fixed; 0x1410D8FF0 d0 1.5; Third Eye d1 10-30.
- 2.2.1: swaps the noise blur entry +0x08 for the detour; same condition as 2.2.0; user: blue pulse gone in game.
  - Offline: scratch `lowsec_test` calls 0x146B05FC0 with a fake class 3 object; 4 cases pass.
- Effect: task `fld_dng_filter`, render 0x1411C5590, update 0x1411C52A0; user chose default off.
- Draws masks `field/panel/filter/dng_filter_main_mask.dds` and `_sub_mask` (evt variants when work+0x94 bit 1).
  - Tile grid uses work+0xB0 = `f_screen_cap_tex.dds`, a half-size screen capture; capture task `fld_dng_filter_capture`.
  - No other code reads these textures.
- Ruled out for the blue at <60: `fld_alert_eff` (intensity 0 below 60); env colors in 0x1410BA590 (static lerp to red by level/100).
- Update: byte work+0x96 = 255 * 16t^2(1-t)^2, t = timer work+0x84 / 4 s; second layer alpha; the 4 s pulse.
  - Matches the ~4 s cycle that probe 0.13.0 measured; earlier screenshot haze = about 10% of the cyan.
- Draw color by level: <60 cyan (7F,E3,D4); <80 (FF,FF,80); <90 (FF,B8,88); else (FF,7F,7F).
  - Level = COUNT 0x87 if flag 0x50000016, else COUNT 0x83; counts at image base + 0x2855840.
  - Redirect table 0x14188E4D0 holds COUNTs 15 and 14 only; flag check 0x140D65730 is a plain memory read.
- Hook: MinHook on the render; skips it below 60 when on; offsets checked at install: call +0x16E, load +0x1A8, cmp +0x1AF.
- Offline test: scratch harness calls the hooked render in the mapped exe; levels 70, 60, flag + COUNT 135 = 70, switch off: run; level 30: skipped.
- Old sky-filter hook (0x118D210, `field/FILTER.FLD`) removed: it never drew in the 1.6.0 in-game test.
- Setting renamed from `RemoveBluishFilter`; the old saved value (default on) would otherwise turn it on.

#### Performance Fix (`p5rpc.performancefix`)

- A failed driver check skips the upload patches and also fast travel; kept from the C# version.
- `timeBeginPeriod(1)` is held while "Smooth loading" is on; start-up logs the timer resolution.

#### DLSS (`p5rpc.dlss`; `UseDlss`, `SharperTextures`, `FixAttachedMotion`)

- Goal: Luma's P5R DLSS without ReShade's per-call overhead; ReShade effects must keep working.
- Mode = the in-game Rendering Scale; no DLSS mode setting; above 100% the game's own downscale stays.
- Engine addresses, layouts, shader CRCs, NGX ABI: `mods/p5rpc.dlss/reverse-engineering.md`.
- SDK: NVIDIA/DLSS commit `9981c63`; headers and `nvngx_dlss.dll` in git-ignored `third_party/dlss`.
  - `nvngx_dlss.dll` 310.9.16; SHA-256 D00B5B0AB29C3CA101B70C3A5ECB3A01B7EF33766A3383A28A18623083E6123E.
- Luma license: custom MIT; reuse must name the authors or project; `LICENSE-Luma.txt` ships with the mod.
- Globals holding Direct3D objects are leaked on purpose; their static destructors gave exit code 0x87A at exit.
- On this PC the NVIDIA app's DLSS override is on; NGX loads 310.9.16 from `c:\ProgramData\NVIDIA\NGX\models\dlss`.
- Offline frame check passes: DLAA at 1280x720 and 640x360 to 1280x720.
- GCC's `-Wmissing-field-initializers` rejects partial designated initializers of SDK structs.
  - The 30-field `NVSDK_NGX_D3D11_DLSS_Eval_Params` is therefore filled by field assignments.
- Review: kept the `Matrix::m` field name (as in `D3DMATRIX::m`) and `*_SOURCE` for HLSL source strings.

#### Performance Probe (`p5rpc.perfprobe`)

- Built by CMake only when `mods/p5rpc.perfprobe` exists.
- Copies and `FinishCommandList` are timed even when "Map one frame's render passes" is on.
- Pass-map-only D3D hooks are installed only with that switch on: device slots 33, 34, 50, 53, 8, 57, 41.
- `mod_start` takes about 1.2 s in the offline check; mostly `D3D11CreateDevice` and the call-site scan.
- The report is written on a detached thread; `ReportMutex` keeps reports in order.
- `probe.h`: shared types and the timing and text helpers of `probe.cpp`, all in `probe::`.

## Removed

- p5rpc.effects (shader effects): deleted from the repository; its installed copy is still in `Reloaded-II\Mods`.
- Performance Probe "Automatic effect finder" (`AutoFindEffect`) and the transition trace: deleted, user decision.
- Remove Screen Effects "High security pulse" (`RemoveHighSecurityPulse`): removed in 1.3.0; user: not working.
- Remove Screen Effects "Hide high security filter" (`RemoveHighSecurityEffect`, 1.4.0 work): dropped, user decision.
  - Red flash = colour correction of `fld_alert_eff` (update 0x1410D8FF0, call 0x1410D9348); values +0x10-0x18 = tint.
  - Grey: post-effect object noise blur from 60%, and some grey with the flash; tests never isolated it.
  - Many user tests ran with the switch off; check the switch states in the log before reading results.
  - Method: retargeted the level-mapping call 0x17 after the signature match at 0x1410BE143; `fld_alert_eff` intensity 0.
- DLSS sharpening (`Sharpening`, RCAS from AMD FidelityFX FSR 1): removed in 0.3.0, user decision.
  - `LICENSE-FidelityFX.txt` removed with it; RCAS code is in git history before 0.3.0.
  - Also dropped: "Sharpening edge back-off" (`EdgeBackoff`), asked for as the CAS "Contrast Adaptation" slider.
  - ReShade `CAS.fx` `Contrast` only scales the peak weight from 1/8 to 1/5 for all pixels; no faithful RCAS port.
