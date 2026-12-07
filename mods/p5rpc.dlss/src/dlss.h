#pragma once

#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>

// Types and functions that the P5R DLSS source files share. `render` follows the game's frame,
// and calls `camera`, `texture_bias`, `post_process` and `upscaler` at each step of it.
namespace dlss {

using Microsoft::WRL::ComPtr;

// A texture or viewport size in pixels.
struct Size {
    uint32_t width;
    uint32_t height;
};

inline bool operator==(Size left, Size right)
{
    return left.width == right.width && left.height == right.height;
}

// The passes of a scene frame, in the order the engine draws them. Code compares phases with
// `<`, so the order of the values matters.
enum class Phase {
    SHADOWS,
    REFLECTION,
    GBUFFER,
    LIGHTING,
    DEFERRED,
    POST,
};

// The game's pixel shaders that the mod recognizes by a hash of their bytecode. They mark the
// phase changes, or post-process passes that change when DLSS upscales.
enum class ShaderRole {
    NONE,
    LIGHT,
    BLOOM_SELECT,
    BLOOM_FILTER,
    COPY,
    BLUR,
    FXAA,
    SMAA_EDGES,
    SMAA_WEIGHTS,
    SMAA_BLEND,
};

// The camera offset of one frame in render pixels, between -0.5 and 0.5 on each axis.
struct Jitter {
    float x;
    float y;
};

// The textures and values that `upscaler::upscale` reads for one frame. `color`, `depth` and
// `motion` (the motion vectors) hold the scene at `render_size`. `merged` has the output size;
// it receives the upscaled image and replaces `color` in the post-processing passes.
// `is_reset` is true when the previous frame was not upscaled; DLSS then drops the frames it
// has accumulated.
struct FrameInputs {
    ComPtr<ID3D11Texture2D> color;
    DXGI_FORMAT color_format;
    ComPtr<ID3D11Resource> depth;
    ComPtr<ID3D11Texture2D> motion;
    DXGI_FORMAT motion_format;
    ComPtr<ID3D11Texture2D> merged;
    Size render_size;
    Size output_size;
    Jitter jitter;
    bool is_reset;
};

// The unhooked `ID3D11DeviceContext::RSSetViewports`.
using SetViewportsFunction = void (*)(ID3D11DeviceContext* context, UINT count,
                                      const D3D11_VIEWPORT* viewports);

}

namespace render {

// Hooks the Direct3D 11 functions that the game draws with, and the game's present function at
// `present_function`. Returns false when a hook fails; DLSS then stays off.
bool install(uint8_t* present_function);

// Turns DLSS on or off. The change applies from the next frame.
void set_enabled(bool is_enabled);

}

namespace camera {

// Hooks the engine's constant-buffer upload to add the jitter to the camera matrices. Returns
// false when the upload function cannot be found or hooked.
bool install();

// Turns on or off the motion fix for objects attached to bones.
void set_motion_fix_enabled(bool is_enabled);

// Starts the g-buffer pass of a frame drawn on `scene_context`, and returns the jitter that
// the camera gets in this frame. The jitter is zero when `is_upscaled` is false.
dlss::Jitter begin_gbuffer(ID3D11DeviceContext* scene_context, bool is_upscaled,
                           dlss::Size render_size, dlss::Size output_size);

// Re-sends the camera constants at the first g-buffer draw, when the engine has skipped their
// upload.
void on_first_gbuffer_draw();

// Ends the g-buffer pass. The motion fix applies only inside it.
void end_gbuffer();

// Ends the scene before post-processing. Later camera uploads get no jitter.
void end_scene();

}

namespace texture_bias {

// Hooks the engine's sampler setup. Returns false when it cannot be found or hooked; textures
// then keep their usual sharpness, and DLSS still works.
bool install();

// Applies the switch for sharper textures.
void set_enabled(bool is_enabled);

// Sets the texture bias for the current frame from its render and output sizes. Call it once
// per frame, at the start of the g-buffer pass.
void update(bool is_upscaled, dlss::Size render_size, dlss::Size output_size);

}

namespace post_process {

// Prepares the post-processing passes of an upscaled frame. Returns the output-size texture
// that replaces the scene `color` in these passes, or null when it cannot be created.
ID3D11Texture2D* begin_frame(ID3D11Texture2D* color, DXGI_FORMAT color_format,
                             dlss::Size render_size, dlss::Size output_size);

// Adjusts one post-process draw of shader `role` on `context`: it moves render-size inputs and
// targets to the output size, and replaces the FXAA and SMAA passes. Returns false when the draw
// must be skipped.
bool on_draw(ID3D11DeviceContext* context, dlss::ShaderRole role,
             dlss::SetViewportsFunction set_viewports);

// Marks the replacement textures as free for the next frame, and releases the scene color.
void end_frame();

}

namespace upscaler {

// Runs DLSS on `immediate` and writes the result to `inputs.merged`. When DLSS cannot run,
// `inputs.merged` gets the scene color, stretched bilinearly. The first call starts NGX.
void upscale(ID3D11DeviceContext* immediate, const dlss::FrameInputs& inputs);

// Returns true after the compute shaders or DLSS have failed to start. NGX is the NVIDIA
// runtime for DLSS.
bool is_unavailable();

// Sets the strength of the RCAS sharpening filter that `upscale` applies to the DLSS output, from
// 0 (off) to 1 (strongest). Frames without DLSS stay unsharpened. Any thread can call it.
void set_sharpness(float sharpness);

}

namespace shaders {

// Compiles the HLSL in `source` with the entry point `main` for the profile `target`
// (e.g. "cs_5_0"). Returns null and logs the compiler errors on failure.
dlss::ComPtr<ID3DBlob> compile(const char* source, const char* target);

}
