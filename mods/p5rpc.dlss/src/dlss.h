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

inline bool operator==(Size Left, Size Right) {
    return Left.width == Right.width && Left.height == Right.height;
}

// Roles of the game pixel shaders that the mod recognizes by a hash of their bytecode.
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

// The textures and values that `upscaler::upscale` reads for one frame.
struct FrameInputs {
    ComPtr<ID3D11Texture2D> color;        // scene color at `render_size`
    DXGI_FORMAT color_format;
    ComPtr<ID3D11Resource> depth;          // scene depth at `render_size`
    ComPtr<ID3D11Texture2D> motion;        // motion vectors at `render_size`
    DXGI_FORMAT motion_format;
    ComPtr<ID3D11Texture2D> merged;        // upscaled image; replaces `color` in post passes
    Size render_size;
    Size output_size;        // size of `merged`
    Jitter jitter;
    bool is_reset;        // the previous frame was not upscaled: DLSS drops its history
};

// The unhooked `ID3D11DeviceContext::RSSetViewports`.
using SetViewportsFunction = void (*)(ID3D11DeviceContext *context,
                                      UINT count,
                                      const D3D11_VIEWPORT *Viewports);

}

namespace render {

// Hooks the Direct3D 11 functions that the game draws with, and the game's present function at
// `present_function`. Returns false when a hook fails; DLSS then stays off.
bool install(uint8_t *present_function);

// Turns DLSS on or off. The change applies from the next frame.
void setEnabled(bool is_enabled);

}

namespace camera {

// Hooks the engine's constant-buffer upload to add the jitter to the camera matrices. Returns
// false when the upload function cannot be found or hooked.
bool install();

// Turns on or off the motion fix for objects attached to bones.
void setMotionFixEnabled(bool is_enabled);

// Starts the g-buffer pass of a frame drawn on `scene_context`, and returns the jitter that
// the camera gets in this frame. The jitter is zero when `is_upscaled` is false.
dlss::Jitter beginGbuffer(ID3D11DeviceContext *scene_context,
                          bool is_upscaled,
                          dlss::Size RenderSize,
                          dlss::Size OutputSize);

// Re-sends the camera constants at the first g-buffer draw, when the engine has skipped their
// upload.
void onFirstGbufferDraw();

// Ends the g-buffer pass. The motion fix applies only inside it.
void endGbuffer();

// Ends the scene before post-processing. Later camera uploads get no jitter.
void endScene();

}

namespace texture_bias {

// Hooks the engine's sampler setup. When it cannot be found or hooked, the failure is logged, the
// texture bias is skipped, and DLSS still runs.
void install();

// Applies the switch for sharper textures.
void setEnabled(bool is_enabled);

// Sets the texture bias for the current frame from its render and output sizes. Call it once
// per frame, at the start of the g-buffer pass.
void update(bool is_upscaled, dlss::Size RenderSize, dlss::Size OutputSize);

}

namespace post_process {

// Prepares the post-processing passes of an upscaled frame. Returns the output-size texture
// that replaces the scene `color` in these passes, or null when it cannot be created.
ID3D11Texture2D *beginFrame(ID3D11Texture2D *color,
                            DXGI_FORMAT color_format,
                            dlss::Size RenderSize,
                            dlss::Size OutputSize);

// `onDraw` adjusts one post-process draw of `role`: it moves render-size inputs and targets to
// the output size and replaces FXAA and SMAA. It returns false when the draw must be skipped.
bool onDraw(ID3D11DeviceContext *context,
            dlss::ShaderRole role,
            dlss::SetViewportsFunction setViewports);

// Marks the replacement textures as free for the next frame, and releases the scene color.
void endFrame();

}

namespace upscaler {

// Runs DLSS on `immediate` and writes the result to `Inputs.merged`. When DLSS cannot run,
// `Inputs.merged` gets the scene color, stretched bilinearly. The first call starts NGX.
void upscale(ID3D11DeviceContext *immediate, const dlss::FrameInputs &Inputs);

// Returns true after the compute shaders or DLSS have failed to start. NGX is the NVIDIA
// runtime for DLSS.
bool isUnavailable();

}

namespace shaders {

// Compiles the HLSL in `source` with the entry point `main` for the profile `target`
// (e.g. "cs_5_0"). Returns null and logs the compiler errors on failure.
dlss::ComPtr<ID3DBlob> compile(const char *source, const char *target);

}
