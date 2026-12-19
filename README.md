# Persona 5 Royal (PC) mods

[Reloaded-II](https://github.com/Reloaded-Project/Reloaded-II) mods for the Steam version of
Persona 5 Royal. Made by Claude by reverse engineering the P5R executable, wild stuff.

| Mod | Version | What it does |
| --- | --- | --- |
| [Confidant Ability & Showtime Toggles](mods/p5rpc.confidanttoggles) | 2.0.0 | An on/off switch for every confidant ability and Showtime, plus Futaba's All-Out Attack takeover. |
| [Quiet Navigator (Battle)](mods/p5rpc.quietnavigator) | 2.2.0 | Silences all or individual navigators for different battle line categories. |
| [Remove Screen Effects](mods/p5rpc.removescreeneffects) | 1.3.0 | Removes the ugly motion blur while sprinting, recentering the camera, and using the grappling hook. Can also remove the slow blue pulse of a low Palace security level. |
| [Quiet Turn-Start Recovery](mods/p5rpc.quietregen) | 2.0.0 | Silences the sound played when HP/SP is restored at the start of a turn by abilities (Regenerate, Invigorate...) or accessories. |
| [P5R Performance Fix](mods/p5rpc.performancefix) | 0.8.0 | Raises the frame rate in crowded places such as Shibuya central station. Improves frame pacing during loading transitions and smooths fast-travel animations. |
| [Set Palace Security Level](mods/p5rpc.setpalacesecurity) | 2.0.0 | Keeps the Palace security level at a fixed value (0-100%). Being spotted, ambushes, battles and safe rooms no longer change it. Probably a bit buggy. |
| [No Ambush Advantage](mods/p5rpc.noambushadvantage) | 1.0.3 | When you ambush a Shadow, the battle starts as a normal battle instead of with the advantage. Enemy ambushes stay as they are. |
| [P5R DLSS](mods/p5rpc.dlss) | 0.3.0 | Adds NVIDIA DLSS and DLAA, set by the in-game Rendering Scale. Needs no ReShade. Based on Idarion's Persona 5 Royal module of Luma.|

## Install

1. Download the zip of the mod you want from the [Releases page](https://github.com/amarret/p5r-mods/releases).
2. Extract it into `Reloaded-II\Mods` (each zip contains one mod folder).
3. In Reloaded-II, select Persona 5 Royal and tick the mod. The mods do not need other Reloaded-II mods.
4. Right-click the mod → **Configure Mod** to change its options. Changes apply while the game is running.

## Source code and building

The code is written in C++. A small C# code, the same in every mod, lets Reloaded-II load the mod
and sends its settings to the C++ code.

| Folder | Contents |
| --- | --- |
| `mods/<mod id>/src` | The mod's code. It builds into `<mod id>.native.dll`. `game.h` declares the game addresses and functions that the mod uses, and `game.md` describes each one. |
| `mods/<mod id>` | `Config.cs` (the settings that Reloaded-II shows), `ModConfig.json` and the README. |
| `core` | Code that all mods share: hooks, byte-signature search, code patches, the log and the settings reader. |
| `shim` | The shared C# part. It loads `<mod id>.native.dll` and sends the settings to it as JSON. |
| `third_party/minhook` | [MinHook](https://github.com/TsudaKageyu/minhook) 1.3.4, the hooking library. |
| `third_party/dlss` | The NVIDIA DLSS SDK files that P5R DLSS needs. They are not in the repository; the [P5R DLSS README](mods/p5rpc.dlss/README.md) tells how to get them. |

To build the mods, you need these tools:

- [MSYS2](https://www.msys2.org/), installed in `c:\msys64`, with the UCRT64 packages `mingw-w64-ucrt-x86_64-gcc`,
  `mingw-w64-ucrt-x86_64-cmake` and `mingw-w64-ucrt-x86_64-ninja`.
- The .NET 9 SDK for the C# parts.

Run these two commands from the repository root:

```
C:\msys64\ucrt64\bin\cmake.exe --preset default
C:\msys64\ucrt64\bin\cmake.exe --build --preset default
```

The output goes to `dist\<mod id>`.
