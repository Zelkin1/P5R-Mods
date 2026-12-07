# P5R DLSS (PC, Reloaded-II)

Adds NVIDIA DLSS to Persona 5 Royal. The in-game Rendering Scale selects the mode. At 100%, DLSS runs as DLAA
(anti-aliasing at the screen resolution). Below 100%, DLSS upscales the scene to the screen resolution. DLSS takes
the place of the game's anti-aliasing (FXAA or SMAA). The mod needs an NVIDIA RTX GPU.

The mod is based on kstuedem's Persona 5 Royal module of [Luma](https://github.com/Filoppi/Luma-Framework), the
framework by Filippo Tarpini. The [Credits](#credits) section lists all the work that the mod uses.

| Switch | Default | Effect |
| --- | --- | --- |
| Use DLSS | On | DLSS replaces the game's scaling and anti-aliasing. Off: vanilla. |
| Sharper textures | On | While DLSS runs, textures are sampled with a negative mipmap bias. They then keep the detail of the screen resolution. Off: textures keep the detail of the render resolution. |
| Fix motion of attached objects | On | DLSS gets the correct motion for objects attached to a character, such as weapons. Off: DLSS gets the game's wrong motion for them. |
| Sharpening | 20% | Strength of the sharpening filter on the DLSS image, from 0% (no sharpening) to 100%. The interface is not sharpened. |

All settings apply at once, while the game runs.

## Rendering Scale and DLSS modes

The mode depends on the ratio of render height to screen height:

| Rendering Scale | DLSS mode |
| --- | --- |
| 99% to 100% | DLAA |
| 66% to 98% | Quality |
| 58% to 65% | Balanced |
| 50% to 57% | Performance |
| Below 50% | Ultra Performance |
| Above 100% | None. The game renders at the higher resolution and scales the image down, as in vanilla. |

## Install

1. Copy the `p5rpc.dlss` folder into `Reloaded-II\Mods`. The folder holds `nvngx_dlss.dll`, the NVIDIA DLSS library
   (version 310.9.16). If the NVIDIA app overrides the DLSS version, the driver loads its own copy instead.
2. In Reloaded-II, select Persona 5 Royal and tick **P5R DLSS**. It does not need other mods.
3. In the game, set the Rendering Scale. To change the switches, right-click the mod and select **Configure Mod**.

Do not use this mod together with OptiScaler or Luma's Persona 5 Royal module. They change the same render passes.
ReShade effects keep working.

At start-up the Reloaded console shows `Camera jitter: hooked the constant upload at 0x...`,
`Texture bias: hooked the sampler setup at 0x...`, `Direct3D 11 hooked (...)` and
`DLSS on, sharper textures on, attached-object motion fix on, sharpening 20%.` At the first frame in the field, it shows the log of
NVIDIA's NGX library, then `DLSS started.` and `DLSS feature created: <render size> to <screen size>.` If DLSS cannot
run, the console shows `DLSS is off: <reason>.`, and the mod scales the frames up with bilinear filtering. The same
lines go to `dlss-log.txt` in the mod folder.

## Why

Luma is a ReShade add-on. ReShade wraps every Direct3D 11 object that the game creates, and Luma gets a callback
for each draw, bind and map on the game's render thread. That thread is already the limit in busy places such as
Shibuya (see the [Performance Fix README](../p5rpc.performancefix/README.md)).

This mod needs no ReShade. It hooks three game engine functions, and a few Direct3D 11 functions directly in
`d3d11.dll`. Most hooked calls cost a few comparisons. The mod does more work only on post-processing draws.

## How it works

The game records the frame on a deferred context, on its render thread. The immediate context then runs the
command list. Each frame, the mod:

1. Finds the g-buffer pass. It is the first bind of two color targets and a depth target where the second target
   holds motion vectors. The size of that target is the render size. The screen size is the last viewport of the
   previous frame's post-processing.
2. Moves the camera projection by a sub-pixel offset (jitter) for the scene passes. The offsets follow a Halton
   sequence (bases 2 and 3). The sequence has `8 x (screen height / render height)²` phases: 8 at DLAA, 32 at 50%.
3. Cuts the command list at the bloom select pass, the first post-process pass. The first part holds the scene. The
   second part holds the post-processing and the interface.
4. On the immediate context, runs the first part, then DLSS, then the second part. DLSS gets the scene color, the
   depth, and the motion vectors. A compute shader decodes the motion vectors from the game's format. A second
   compute shader writes the DLSS output into a texture at the screen size. It keeps the alpha channel of the scene.
   The bloom uses that alpha channel as a mask.
5. Below 100%, runs the post-processing at the screen size. The passes read the DLSS output, and the mod replaces
   their render targets with targets at the screen size. The bloom targets grow by the same factor.

While DLSS runs, the game's FXAA and SMAA passes become plain copies.

### Sharper textures

The mod hooks the engine's sampler setup. For an anisotropic sampler with no bias of its own, the mod sets the
mipmap bias to `log2(render height / screen height) - 1`, as the DLSS programming guide suggests. The bias is -1 at
DLAA and -2 at 50%.

### Motion of attached objects

For objects attached to a bone, the game fills the previous transform with the transform of the next frame. Their
motion vectors are then wrong. As in Luma, the mod keeps the transform of each object from the previous frame. Before
the upload, it writes that transform into the previous transform.

### Sharpening

NVIDIA removed the sharpening that was built into DLSS. The mod therefore has its own filter. It runs in the compute
shader that writes the DLSS output, before the bloom and the interface, and it adds no render pass. The filter is
RCAS (Robust Contrast-Adaptive Sharpening) from AMD FidelityFX FSR 1, without its noise removal:

- RCAS compares each pixel with its four direct neighbors. From the darkest and the brightest neighbor, it computes
  the strongest sharpening that keeps the result between 0 and 1. Flat areas stay as they are.
- RCAS expects colors from 0 to 1, but the scene colors can be brighter. The filter therefore maps each color `c`
  with `c / (1 + max(c))` first, where `max(c)` is its largest channel, and maps the sharpened color back.
- The slider sets the sharpening strength. At 100%, the filter has the full RCAS strength. At 50%, it has the
  strength of FSR's "1 stop" setting.

If DLSS fails on a frame, that frame is not sharpened.

## Notes

- Tested only offline. A test runs the mod's hooks on simulated frames, with the game's own shaders and the NVIDIA
  DLSS library on an RTX 4070 GPU. DLSS ran at DLAA (1280x720) and at 50% (640x360 to 1280x720). With 50%
  sharpening, a plain-colored scene kept its color.
- Addresses, signatures and data layouts: [reverse-engineering.md](reverse-engineering.md).

## Credits

The mod folder holds the license of each part in a `LICENSE-*.txt` file.

| Work | Authors | What the mod uses | License |
| --- | --- | --- | --- |
| [Luma](https://github.com/Filoppi/Luma-Framework), Persona 5 Royal module | kstuedem (module), Filippo Tarpini (Luma) and the Luma contributors. Copyright (c) 2024+ Filippo Tarpini. | The method: the shader hashes, the frame cut, the jitter, the motion-vector decoding, the texture bias, the motion fix and the post-processing at the screen size. | Custom MIT, `LICENSE-Luma.txt` |
| [NVIDIA DLSS SDK](https://github.com/NVIDIA/DLSS) | NVIDIA Corporation | `nvngx_dlss.dll`, and the SDK headers at build time. This software contains source code provided by NVIDIA Corporation. | NVIDIA RTX SDKs license, `LICENSE-NVIDIA-DLSS.txt` |
| [AMD FidelityFX FSR 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR) | Copyright (c) 2021 Advanced Micro Devices, Inc. | The RCAS sharpening filter. | MIT, `LICENSE-FidelityFX.txt` |
| [MinHook](https://github.com/TsudaKageyu/minhook) 1.3.4 | Copyright (C) 2009-2017 Tsuda Kageyu. Hacker Disassembler Engine: Copyright (c) 2008-2009 Vyacheslav Patkov. | The function hooks. | BSD 2-Clause, `LICENSE-MinHook.txt` |

NVIDIA, NVIDIA RTX and DLSS are trademarks of NVIDIA Corporation. AMD and FidelityFX are trademarks of Advanced
Micro Devices, Inc. This mod is not made or endorsed by NVIDIA, AMD or the Luma authors.

## Rebuilding

The NVIDIA DLSS SDK is not in this repository. Before the build, copy these files from
[NVIDIA/DLSS](https://github.com/NVIDIA/DLSS) (commit `9981c63`):

- `include/*.h` into `third_party/dlss/include`, under the repository root.
- `lib/Windows_x86_64/rel/nvngx_dlss.dll` and `LICENSE.txt` into `third_party/dlss`, under the repository root.

Without these files, CMake skips this mod. The code is in `src`:

| File | Contents |
| --- | --- |
| `mod.cpp` | Start-up order and settings. |
| `render_hooks.cpp` | The Direct3D 11 hooks, the frame phases and the command-list cut. |
| `camera_jitter.cpp` | The constant-upload hook: camera jitter and the motion fix for attached objects. |
| `texture_bias.cpp` | The sampler-setup hook for the mipmap bias. |
| `post_process.cpp` | Post-processing at the screen size. |
| `upscaler.cpp` | The DLSS evaluation and its compute shaders, with the sharpening filter. |
| `ngx_api.cpp` | Loads NVIDIA's NGX library from the driver, and gives the SDK helpers their functions. |
| `shaders.cpp` | Compiles the HLSL shaders at start-up. |

To build all the mods, run these commands from the repository root (the [root README](../../README.md) lists the
tools):

```
C:\msys64\ucrt64\bin\cmake.exe --preset default
C:\msys64\ucrt64\bin\cmake.exe --build --preset default
```

The output goes to `dist\p5rpc.dlss`.
