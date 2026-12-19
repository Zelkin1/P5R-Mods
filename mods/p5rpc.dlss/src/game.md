# game.h: the P5R engine functions and data that the DLSS mod uses

`game.h` declares the P5R engine functions that the DLSS mod hooks, and the engine data that they read. The engine addresses and layouts are in `reverse-engineering.md`. Each signature is a byte pattern for `core::findPattern`, with `??` for a byte that can change.

## Present

- `present_call_signature`: inside the game's present function, the call through the swap chain wrapper.
- `present_function_offset` (-0x68): the game's present function starts 0x68 bytes before the match.

## Constant upload

The upload and the vertex constants are in `reverse-engineering.md`, sections "Engine functions" and "Vertex constants".

- `upload_signature`: the first 44 bytes of the engine's constant upload (0x1402B55C0). It compares `data` with the engine's CPU copy of the slot, and uploads and binds the slot only on a change.
- `vertex_stage` (0): the stage argument of the vertex constants.
- `transform_slot` (1), `view_projection_slot` (2): the slot arguments of `Transform` and `ViewProjection`.
- `register_bytes` (16): a register holds one float4.
- `max_registers`: an engine constant buffer holds at most 0x1C00 bytes.
- `engine_context_offset` (0x10): the engine's context pointer in the device state.
- `device_state_offset` (0x18): the device state pointer in the renderer.

## Sampler setup

The sampler setup is in `reverse-engineering.md`, section "Sampler setup".

- `sampler_signature`: the entry of the engine's sampler setup (0x140221120). A requested bias equal to one of three engine globals (-4096, -4097 or -4098) selects a bias global; any other requested value selects the default bias of the sampler state. The sampler gets anisotropic filtering only when the anisotropy flag of the state is set, its three filters are not point filters, and it has no comparison.
- `auto_sentinel_offset` (0x09), `second_sentinel_offset` (0x27), `third_sentinel_offset` (0x3A): the offsets in the match of the comparisons with the three sentinel globals (`ucomiss xmm0, [rip + x]`).
- `second_bias_offset` (0x30), `third_bias_offset` (0x43): the offsets in the match of the loads of the bias globals of the second and third sentinels (`movss xmm2, [rip + x]`). The mod does not change the bias of a sampler with the first sentinel, so that the code does not read the bias load of that sentinel (at 0x1D).
- `compare_length` (7): the length of a sentinel comparison.
- `load_length` (8): the length of a bias load.

## Sampler description

- `filter_count` (3): the description holds three filter modes as `int32_t` at 0x00, 0x04 and 0x08; 0 means point filtering.
- `requested_bias_offset` (0x1C): the requested mipmap bias, a `float`.
- `comparison_offset` (0x20): the comparison mode; 0 means none.
- `description_bytes` (0x24): the size of the description.

## Sampler state

- `default_bias_offset` (0x2CC): the default mipmap bias, a `float`.
- `anisotropy_flag_offset` (0x2D0): the anisotropy flag, a byte.

## Structs

- `Matrix`: a 4x4 matrix, indexed `m[row][column]`. The engine stores its matrices transposed.
- `ViewProjection`: the vertex constants at slot 2 (`GFD_VSCONST_VIEWPROJ` in Luma), 208 bytes.
- `Transform`: the vertex constants at slot 1 (`GFD_VSCONST_TRANSFORM` in Luma). For objects attached to bones, the engine fills `previous_local_to_world` with the transform of the next frame.
- `KnownShader`: a game pixel shader, keyed by the CRC-32 of its bytecode (`crc`), and its role for the mod (`role`).
- `known_shaders`: the game's pixel shaders that the hooks track. The values and roles come from Luma's Persona 5 Royal module (`reverse-engineering.md`, section "Pixel shaders").

## Function types

- `UploadFunction`: the constant upload; `register_count` is the number of float4 registers in `data`.
- `SetSamplerFunction`: the sampler setup; `state` is the engine's sampler state, and `description` the sampler description.
- `PresentFrameFunction`: the game's present function; `renderer` is the game's renderer object.

## Wrappers

- `readEngineContext`: returns the engine's `ID3D11DeviceContext*` for a renderer, through its device state. With ReShade, the pointer is ReShade's wrapper, not the context that d3d11.dll sees.
- `isAnisotropyAllowed`: tells whether a sampler state allows anisotropic filtering.
- `readFilter`: returns filter mode 0, 1 or 2 of a sampler description; 0 means point filtering.
- `readComparison`: returns the comparison mode of a sampler description; 0 means none.
- `readRequestedBias`: returns the mipmap bias that a sampler description requests.
- `readDefaultBias`: returns the default mipmap bias of a sampler state, which the engine applies to a requested bias that is not a sentinel.
- `findDefaultBias`: returns the place of the default mipmap bias in a sampler state.
