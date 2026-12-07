# DLSS: reverse engineering notes

These are the facts about the Steam `P5R.exe`, Direct3D 11 and NVIDIA's NGX library that P5R DLSS uses. Addresses
are virtual addresses at the image base 0x140000000. Facts marked "from Luma" come from the Persona 5 Royal module
of [Luma](https://github.com/Filoppi/Luma-Framework). The offline frame test checks them.

## Engine functions

| Function | Address | Signature | Found by |
| --- | --- | --- | --- |
| Present | 0x1402B8BD0 | `uint8_t present(renderer, flags)` | The call `48 8B 4B 10 44 8B C7 48 8B 01 FF 50 40`, at function start + 0x68 |
| Constant upload | 0x1402B55C0 | `uint64_t upload(renderer, stage, slot, data, register_count)` | Its first 44 bytes |
| Sampler setup | 0x140221120 | `uint64_t set_sampler(state, slot, description)` | Its first 85 bytes, with wildcards on the RIP offsets |

- The Present call site loads the swap chain from `[rbx+0x10]` and calls vtable offset 0x40, `IDXGISwapChain::Present`.
- The upload function compares `data` with the engine's CPU copy of the slot. It uploads and binds the slot only
  when the data changed. A register is 16 bytes. A constant buffer holds at most 0x1C00 bytes.
- In the upload function, `renderer + 0x18` points to the device state. The device state at offset 0x10 holds the engine's
  `ID3D11DeviceContext*`. With ReShade, that pointer is ReShade's wrapper, not the context that `d3d11.dll` sees.
  - The mod marks the scene context with private data (`SetPrivateData`). Wrappers forward private data.
    `GetPrivateData` on the engine's pointer then finds the mark.

## Vertex constants (stage 0)

Layouts from Luma. The matrices are stored transposed.

| Slot | Name in Luma | Contents |
| --- | --- | --- |
| 1 | `GFD_VSCONST_TRANSFORM` | `local_to_world`, `previous_local_to_world` (2 matrices, 128 bytes) |
| 2 | `GFD_VSCONST_VIEWPROJ` | `view_projection`, `view`, `eye_position` (float4), `previous_view_projection` (208 bytes) |

- For objects attached to a bone, `previous_local_to_world` holds the transform of the next frame (from Luma).
  - The fix: hash each `previous_local_to_world`, and store the current transform under that hash. In the next
    frame, the hash of the current transform finds the transform of the previous frame.
- Jitter, as in Luma: `projection = inverse(view) * view_projection`. Then `projection[2][0] -= 2 * jitter_x / width`
  and `projection[2][1] += 2 * jitter_y / height`, with the jitter and the render size (`width`, `height`) in
  pixels.
  - The previous view-projection gets the same offset. The motion vectors then hold no jitter.
  - The inverse needs double precision: view matrices hold world positions of several thousand units.
- The engine can fill slot 2 before the g-buffer bind. A later upload of the same data then does nothing. The mod sends the latest slot 2 data again at the first g-buffer draw.

## Sampler setup

- `description` is 0x24 bytes:

| Offset | Contents |
| --- | --- |
| 0x00, 0x04, 0x08 | Three filter values |
| 0x1C | Requested bias (float) |
| 0x20 | Comparison function |

- A requested bias of -4096, -4097 or -4098 selects an engine global. Other values select the default bias at
  `state + 0x2CC` (float).
  - -4096 selects a bias that depends on the resolution (from Luma). The mod leaves those samplers alone.
  - The function compares the requested bias with three globals. Their RIP-relative operands are at function
    offsets 0x09, 0x27 and 0x3A. It loads the -4097 and -4098 biases through the operands at offsets 0x30 and 0x43.
- Anisotropic filtering needs the byte at `state + 0x2D0`, three non-zero filters, and no comparison.

## Render passes

- The scene is recorded on one deferred context on the render thread. `FinishCommandList` on it gives the frame's
  list, and the immediate context runs the list with `ExecuteCommandList`.
- G-buffer bind: two or more render targets and a depth target. The second target is `R10G10B10A2_UNORM`, or
  `R16G16B16A16_FLOAT` after RenoDX (from Luma). Planar reflections bind the same layout with an RGBA8 second target.
- The second g-buffer target holds the motion vectors, as in Luma's `Luma_DecodeMotionVector`:
  - `xy` holds the square root of the absolute motion, in UV units.
  - The 2-bit alpha holds the signs. Bit 1 set means +x, and bit 0 set means +y.
- The scene color is shader resource `t0` of the bloom select draw. Its alpha channel is a bloom mask.

### Pixel shaders

CRC-32 of the bytecode, from Luma.

| Role | CRC-32 |
| --- | --- |
| Deferred light | D434C03A, 5C4DD977 |
| Bloom select (first post-process pass) | D51D54EF, CD84F54A |
| Bloom filter | 9E6F2CA4, 994E9696, 9F5D846E, 182FC62F, 329EB6C6, 67F7FD3B, 526CA67C |
| Copy | B6E26AC7 |
| Blur | 1601D274 |
| FXAA | 9EE7A272 |
| SMAA edge detection | BB722F0A |
| SMAA blending weights | 4016ED43 |
| SMAA neighborhood blending | 960502CC |

### Direct3D 11 vtable slots

| Object | Slot | Method |
| --- | --- | --- |
| Device | 15 | `CreatePixelShader` |
| Context | 9 | `PSSetShader` |
| Context | 12, 13, 20, 21 | `DrawIndexed`, `Draw`, `DrawIndexedInstanced`, `DrawInstanced` |
| Context | 14 | `Map` |
| Context | 33, 34 | `OMSetRenderTargets`, `OMSetRenderTargetsAndUnorderedAccessViews` |
| Context | 44 | `RSSetViewports` |
| Context | 58 | `ExecuteCommandList` |
| Context | 114 | `FinishCommandList` |

- The deferred context of `d3d11.dll` has its own draw functions, apart from the immediate context's. The mod
  creates a probe device from `System32\d3d11.dll`, loaded by full path, and hooks the code of its deferred context.
- A deferred context allows a `D3D11_MAP_WRITE_NO_OVERWRITE` map only after a `DISCARD` map of the same buffer in
  the same command list. After the cut, the game's `DISCARD` map is in the first list. The mod turns the first
  `NO_OVERWRITE` map of each dynamic buffer in the second list into a `DISCARD` map.

## NGX core library

- Path: the registry value `NGXPath` under `HKLM\System\CurrentControlSet\Services\nvlddmkm\Parameters\NGXCore`,
  then `...\nvlddmkm\NGXCore`, then `FullPath` under `HKLM\SOFTWARE\NVIDIA Corporation\Global\NGXCore`, plus
  `\_nvngx.dll`. These are the keys of `NGXLoadCoreLibrary` in the SDK's `nvsdk_ngx_loader.h`.
- Exports used: `NVSDK_NGX_D3D11_Init_ProjectID`, `_GetCapabilityParameters`, `_CreateFeature`,
  `_EvaluateFeature`, `_ReleaseFeature`.
- `Init_ProjectID(project_id, engine_type, engine_version, data_folder, device, sdk_version, feature_info)`: the SDK
  version comes before the feature info, unlike the SDK's static library (from the `_nvngx.dll` disassembly).
- `NVSDK_NGX_Parameter` is an MSVC class. MSVC groups the overloads of a virtual function and orders them in
  reverse. The vtable slots then differ from the declaration order:

| Slot | Method | Slot | Method |
| --- | --- | --- | --- |
| 0 | `Set(void*)` | 8 | `Get(void**)` |
| 2 | `Set(ID3D11Resource*)` | 10 | `Get(ID3D11Resource**)` |
| 3 | `Set(int)` | 11 | `Get(int*)` |
| 4 | `Set(unsigned int)` | 12 | `Get(unsigned int*)` |
| 5 | `Set(double)` | 13 | `Get(double*)` |
| 6 | `Set(float)` | 14 | `Get(float*)` |
| 7 | `Set(unsigned long long)` | 15 | `Get(unsigned long long*)` |

- The offline test checks these slots: a set and get round-trip of each type, and `SuperSampling.Available` = 1.
- With the NVIDIA app's DLSS override on, the driver loads its own DLSS library (310.9.16 on the test PC) from
  `C:\ProgramData\NVIDIA\NGX\models\dlss`, not the copy in the mod folder.
