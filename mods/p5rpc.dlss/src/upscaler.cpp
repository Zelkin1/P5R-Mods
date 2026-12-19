// The code in upscaler.cpp runs DLSS between the scene and its post-processing. It decodes the
// game's motion vectors, has DLSS upscale the scene color (or anti-alias it at full scale), and
// writes the result to the merged texture that the post-process passes read. When DLSS cannot
// run on a frame, the merged texture gets the scene color with bilinear filtering instead.

#include <windows.h>

#include <atomic>
#include <optional>
#include <string>

#include "core/log.h"
#include "core/mod_main.h"
#include "dlss.h"
#include "ngx_api.h"
#include "nvsdk_ngx_helpers_d3d.h"

namespace upscaler {

namespace {

// Width and height of a thread group in both compute shaders. It must match their `numthreads`.
constexpr UINT group_size = 8;

// Highest number of shader inputs that `runCompute` binds and unbinds.
constexpr UINT max_input_count = 2;

// Lowest height ratio of each DLSS mode, just under NVIDIA's. TODO: confirm the rounding margin.
constexpr float dlaa_ratio = 0.99f;
constexpr float quality_ratio = 0.66f;
constexpr float balanced_ratio = 0.58f;
constexpr float performance_ratio = 0.5f;

// Constant buffer put in front of both compute shaders; `ShaderConstants` mirrors it.
const char *constants_source = R"(
cbuffer Sizes : register(b0)
{
    float2 render_size;
    float2 inverse_render_size;
    float2 output_size;
    float2 inverse_output_size;
    float render_scale;
};
)";

// Decodes the game motion vectors to render pixels, as Luma's `Luma_DecodeMotionVector` does.
const char *decode_source = R"(
Texture2D<float4> encoded_motion : register(t0);
RWTexture2D<float2> decoded_motion : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= (uint2)render_size)) {
        return;
    }
    // Each component holds the square root of its size in UV units; alpha * 3 holds the signs
    // (bit 1 set: +x, bit 0 set: +y).
    float4 encoded = encoded_motion.Load(int3(id.xy, 0));
    uint quadrant = (uint)round(encoded.a * 3.0);
    float2 direction = float2((quadrant & 2) != 0 ? 1.0 : -1.0, (quadrant & 1) != 0 ? 1.0 : -1.0);
    decoded_motion[id.xy] = encoded.xy * encoded.xy * direction * render_size;
}
)";

// Writes the DLSS color, or the scene color on fallback, with the scene alpha (the bloom mask).
const char *merge_source = R"(
Texture2D<float4> upscaled_color : register(t0);
Texture2D<float4> scene_color : register(t1);
SamplerState linear_clamp : register(s0);
RWTexture2D<float4> merged_color : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= (uint2)output_size)) {
        return;
    }
    float2 uv = (id.xy + 0.5) * inverse_output_size;
    // Below full scale, the maximum over 3x3 render pixels stops light leaking at the mask edges.
    float alpha = 0.0;
    [branch]
    if (render_scale < 1.0) {
        for (int x = -1; x <= 1; x++) {
            for (int y = -1; y <= 1; y++) {
                float2 offset = float2(x, y) * inverse_render_size;
                alpha = max(alpha, scene_color.SampleLevel(linear_clamp, uv + offset, 0).a);
            }
        }
    } else {
        alpha = scene_color.SampleLevel(linear_clamp, uv, 0).a;
    }
    float3 color = upscaled_color.SampleLevel(linear_clamp, uv, 0).rgb;
    merged_color[id.xy] = float4(color, alpha);
}
)";

// CPU copy of the `Sizes` constant buffer, padded to 48 bytes (a multiple of 16).
struct ShaderConstants {
    float render_size[2];
    float inverse_render_size[2];
    float output_size[2];
    float inverse_output_size[2];
    float render_scale;
    float padding[3];
};

// Shaders and states that `createPipeline` creates once.
struct Pipeline {
    dlss::ComPtr<ID3D11ComputeShader> decode;
    dlss::ComPtr<ID3D11ComputeShader> merge;
    dlss::ComPtr<ID3D11Buffer> constants;
    dlss::ComPtr<ID3D11SamplerState> linear_clamp;
};

// Textures that the mod writes, created again when a size or the color format changes.
struct Targets {
    dlss::Size render_size;
    dlss::Size output_size;
    DXGI_FORMAT color_format;
    dlss::ComPtr<ID3D11Texture2D> motion;
    dlss::ComPtr<ID3D11UnorderedAccessView> motion_uav;
    dlss::ComPtr<ID3D11Texture2D> upscaled;
    dlss::ComPtr<ID3D11ShaderResourceView> upscaled_srv;
};

// A view on a game texture; `resource` holds a reference, so that its address is not reused.
struct CachedView {
    dlss::ComPtr<ID3D11Resource> resource;
    dlss::ComPtr<ID3D11ShaderResourceView> srv;
    dlss::ComPtr<ID3D11UnorderedAccessView> uav;
};

// The DLSS feature and the sizes it was created for.
struct Feature {
    NVSDK_NGX_Handle *handle;
    dlss::Size render_size;
    dlss::Size output_size;
};

constinit Feature DlssFeature = {};

// Direct3D objects, never freed: their destructors could crash the game exit (NOTES.md, DLSS).
Pipeline &ComputePipeline = *new Pipeline();
Targets &ModTextures = *new Targets();
CachedView &ColorView = *new CachedView();
CachedView &MotionView = *new CachedView();
CachedView &MergedView = *new CachedView();

// Set when the compute shaders or DLSS could not start; atomic for `isUnavailable` callers.
constinit std::atomic<bool> IsDlssUnavailable = false;
constinit bool HasStarted = false;
// The most recent DLSS error in the log. `logFailure` skips repeats of it.
constinit NVSDK_NGX_Result LastLoggedResult = NVSDK_NGX_Result_Success;


// `convertToWide` converts UTF-8 text to UTF-16, for the folder path that NGX takes.
std::wstring convertToWide(const std::string &text) {
    // `length` counts the terminating null, and `wide` stores the text without it.
    int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    std::wstring wide(length > 0 ? length - 1 : 0, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), length);
    return wide;
}


// `createComputeShader` compiles `body` after the shared constant buffer, and returns the
// compute shader, or null on failure.
dlss::ComPtr<ID3D11ComputeShader> createComputeShader(ID3D11Device *device, const char *body) {
    std::string source = std::string(constants_source) + body;
    dlss::ComPtr<ID3DBlob> code = shaders::compile(source.c_str(), "cs_5_0");
    if (code == nullptr) {
        return nullptr;
    }

    dlss::ComPtr<ID3D11ComputeShader> shader;
    HRESULT result = device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(),
                                                 nullptr, &shader);
    if (FAILED(result)) {
        return nullptr;
    }
    return shader;
}


// `createPipeline` creates the decode and merge shaders, their constant buffer, and the merge
// shader's bilinear clamp sampler. On failure, it logs it and returns an empty `Pipeline`.
Pipeline createPipeline(ID3D11Device *device) {
    // `writeConstants` fills the buffer with `UpdateSubresource` on each upscaled frame.
    D3D11_BUFFER_DESC Buffer = {
        .ByteWidth = sizeof(ShaderConstants),
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
        .CPUAccessFlags = 0,
        .MiscFlags = 0,
        .StructureByteStride = 0,
    };
    D3D11_SAMPLER_DESC Sampler = {
        .Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR,
        .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
        .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
        .MipLODBias = 0,
        .MaxAnisotropy = 1,
        .ComparisonFunc = D3D11_COMPARISON_NEVER,
        .BorderColor = {},
        .MinLOD = 0,
        .MaxLOD = D3D11_FLOAT32_MAX,
    };

    // The merge shader is not compiled after the decode shader failed.
    Pipeline Created = {};
    Created.decode = createComputeShader(device, decode_source);
    if (Created.decode != nullptr) {
        Created.merge = createComputeShader(device, merge_source);
    }
    bool is_created = Created.merge != nullptr &&
                      SUCCEEDED(device->CreateBuffer(&Buffer, nullptr, &Created.constants)) &&
                      SUCCEEDED(device->CreateSamplerState(&Sampler, &Created.linear_clamp));
    if (!is_created) {
        core::writeLog("DLSS is off: the mod's compute shaders could not be created.");
        return {};
    }
    return Created;
}


// `startNgx` starts NGX, the NVIDIA library that runs DLSS, on the game device. It returns
// false on failure.
bool startNgx(ID3D11Device *device) {
    // NGX looks for the DLSS library in the mod folder.
    std::string error;
    std::wstring feature_folder = convertToWide(core::modDirectory());
    if (!ngx::start(device, feature_folder, &error)) {
        core::writeLog("DLSS is off: %s. Frames scale up with bilinear filtering.", error.c_str());
        return false;
    }
    core::writeLog("DLSS started.");
    return true;
}


// `describeTexture` describes a 2D texture with one mip level and no multisampling.
D3D11_TEXTURE2D_DESC describeTexture(dlss::Size Extent, DXGI_FORMAT format, UINT bind_flags) {
    return {
        .Width = Extent.width,
        .Height = Extent.height,
        .MipLevels = 1,
        .ArraySize = 1,
        .Format = format,
        .SampleDesc = {.Count = 1, .Quality = 0},
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = bind_flags,
        .CPUAccessFlags = 0,
        .MiscFlags = 0,
    };
}


// `prepareTargets` keeps the mod's textures matched to the frame sizes and color format, and
// creates them again when one of these changes. It returns false when they cannot be created.
bool prepareTargets(ID3D11Device *device, const dlss::FrameInputs &Inputs) {
    bool is_current = ModTextures.upscaled != nullptr &&
                      ModTextures.render_size == Inputs.render_size &&
                      ModTextures.output_size == Inputs.output_size &&
                      ModTextures.color_format == Inputs.color_format;
    if (is_current) {
        return true;
    }

    // The decode shader writes the motion texture, and DLSS writes the upscaled texture. The merge
    // shader then reads the upscaled texture.
    ModTextures = {};
    UINT shader_flags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    D3D11_TEXTURE2D_DESC Motion =
        describeTexture(Inputs.render_size, DXGI_FORMAT_R16G16_FLOAT, shader_flags);
    D3D11_TEXTURE2D_DESC Upscaled =
        describeTexture(Inputs.output_size, Inputs.color_format, shader_flags);
    bool is_created =
        SUCCEEDED(device->CreateTexture2D(&Motion, nullptr, &ModTextures.motion)) &&
        SUCCEEDED(device->CreateUnorderedAccessView(ModTextures.motion.Get(), nullptr,
                                                    &ModTextures.motion_uav)) &&
        SUCCEEDED(device->CreateTexture2D(&Upscaled, nullptr, &ModTextures.upscaled)) &&
        SUCCEEDED(device->CreateShaderResourceView(ModTextures.upscaled.Get(), nullptr,
                                                   &ModTextures.upscaled_srv));
    if (!is_created) {
        ModTextures = {};
        core::writeLog("Could not create the %ux%u upscaling targets.", Inputs.output_size.width,
                       Inputs.output_size.height);
        return false;
    }

    ModTextures.render_size = Inputs.render_size;
    ModTextures.output_size = Inputs.output_size;
    ModTextures.color_format = Inputs.color_format;
    return true;
}


// `findSrv` returns a shader resource view on `resource` in `format`, or null on failure. It
// creates the view only when `Cache` holds no view on the same texture.
ID3D11ShaderResourceView *findSrv(ID3D11Device *device,
                                  CachedView *Cache,
                                  ID3D11Resource *resource,
                                  DXGI_FORMAT format) {

    if (Cache->resource.Get() == resource && Cache->srv != nullptr) {
        return Cache->srv.Get();
    }

    *Cache = {};
    D3D11_SHADER_RESOURCE_VIEW_DESC View = {
        .Format = format,
        .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
        .Texture2D = {.MostDetailedMip = 0, .MipLevels = 1},
    };
    if (FAILED(device->CreateShaderResourceView(resource, &View, &Cache->srv))) {
        return nullptr;
    }
    Cache->resource = resource;
    return Cache->srv.Get();
}


// `findUav` returns an unordered access view on `resource` in `format`, or null on failure. It
// creates the view only when `Cache` holds no view on the same texture.
ID3D11UnorderedAccessView *findUav(ID3D11Device *device,
                                   CachedView *Cache,
                                   ID3D11Resource *resource,
                                   DXGI_FORMAT format) {

    if (Cache->resource.Get() == resource && Cache->uav != nullptr) {
        return Cache->uav.Get();
    }

    *Cache = {};
    D3D11_UNORDERED_ACCESS_VIEW_DESC View = {
        .Format = format,
        .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D,
        .Texture2D = {.MipSlice = 0},
    };
    if (FAILED(device->CreateUnorderedAccessView(resource, &View, &Cache->uav))) {
        return nullptr;
    }
    Cache->resource = resource;
    return Cache->uav.Get();
}


// `writeConstants` uploads the render and output sizes of this frame for both compute shaders.
void writeConstants(ID3D11DeviceContext *immediate, const dlss::FrameInputs &Inputs) {
    float render_width = static_cast<float>(Inputs.render_size.width);
    float render_height = static_cast<float>(Inputs.render_size.height);
    float output_width = static_cast<float>(Inputs.output_size.width);
    float output_height = static_cast<float>(Inputs.output_size.height);

    // `render_scale` is the height ratio, like the ratio in `chooseQuality`. The merge shader
    // compares it with 1 to find frames below full scale.
    ShaderConstants Constants = {
        .render_size = {render_width, render_height},
        .inverse_render_size = {1.0f / render_width, 1.0f / render_height},
        .output_size = {output_width, output_height},
        .inverse_output_size = {1.0f / output_width, 1.0f / output_height},
        .render_scale = render_height / output_height,
        .padding = {},
    };
    immediate->UpdateSubresource(ComputePipeline.constants.Get(), 0, nullptr, &Constants, 0, 0);
}


// `countGroups` returns the number of thread groups that cover `pixel_count` pixels on one axis.
UINT countGroups(uint32_t pixel_count) {
    return (pixel_count + group_size - 1) / group_size;
}


// `runCompute` runs `shader` over `OutputSize` pixels, with `inputs` (at most `max_input_count`)
// and `output` bound, then unbinds them.
void runCompute(ID3D11DeviceContext *immediate,
                ID3D11ComputeShader *shader,
                ID3D11ShaderResourceView *const *inputs,
                UINT input_count,
                ID3D11UnorderedAccessView *output,
                dlss::Size OutputSize) {

    ID3D11Buffer *constants = ComputePipeline.constants.Get();
    ID3D11SamplerState *sampler = ComputePipeline.linear_clamp.Get();
    immediate->CSSetShader(shader, nullptr, 0);
    immediate->CSSetConstantBuffers(0, 1, &constants);
    immediate->CSSetSamplers(0, 1, &sampler);
    immediate->CSSetShaderResources(0, input_count, inputs);
    immediate->CSSetUnorderedAccessViews(0, 1, &output, nullptr);
    immediate->Dispatch(countGroups(OutputSize.width), countGroups(OutputSize.height), 1);

    // Left bound, the textures could still be bound as compute inputs or output when a later pass
    // writes or reads them, and Direct3D would then unbind them from that pass.
    ID3D11ShaderResourceView *no_inputs[max_input_count] = {};
    ID3D11UnorderedAccessView *no_output = nullptr;
    immediate->CSSetShaderResources(0, input_count, no_inputs);
    immediate->CSSetUnorderedAccessViews(0, 1, &no_output, nullptr);
}


// `chooseQuality` returns the DLSS quality mode for the rendering scale: DLAA at full scale, else
// the closest ratio at or below the scale. TODO: confirm what the mode changes with given sizes.
NVSDK_NGX_PerfQuality_Value chooseQuality(dlss::Size RenderSize, dlss::Size OutputSize) {
    float ratio = static_cast<float>(RenderSize.height) / OutputSize.height;
    if (ratio >= dlaa_ratio) {
        return NVSDK_NGX_PerfQuality_Value_DLAA;
    }
    if (ratio >= quality_ratio) {
        return NVSDK_NGX_PerfQuality_Value_MaxQuality;
    }
    if (ratio >= balanced_ratio) {
        return NVSDK_NGX_PerfQuality_Value_Balanced;
    }
    if (ratio >= performance_ratio) {
        return NVSDK_NGX_PerfQuality_Value_MaxPerf;
    }
    return NVSDK_NGX_PerfQuality_Value_UltraPerformance;
}


// `logFailure` logs a failed DLSS `step` unless its error matches the last logged one;
// otherwise, a step that fails on every frame would fill the log.
void logFailure(const char *step, NVSDK_NGX_Result result) {
    if (result == LastLoggedResult) {
        return;
    }
    LastLoggedResult = result;
    core::writeLog("DLSS %s failed (0x%08X); this frame scales up with bilinear filtering.", step,
                   static_cast<unsigned>(result));
}


// `prepareFeature` creates the DLSS feature in `DlssFeature` when none exists, or when its sizes
// differ from those of the frame. It returns whether it created a feature, or nothing on failure.
[[nodiscard]] std::optional<bool> prepareFeature(ID3D11DeviceContext *immediate,
                                                 const dlss::FrameInputs &Inputs) {

    bool is_current = DlssFeature.handle != nullptr &&
                      DlssFeature.render_size == Inputs.render_size &&
                      DlssFeature.output_size == Inputs.output_size;
    if (is_current) {
        return false;
    }

    if (DlssFeature.handle != nullptr) {
        ngx::releaseFeature(DlssFeature.handle);
        DlssFeature = {};
    }

    // DLSS receives the scene color before tone mapping, in HDR, and motion vectors at the render
    // size. TODO: confirm that the scene color is linear HDR.
    int flags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
    NVSDK_NGX_DLSS_Create_Params Create = {
        .Feature =
            {
                .InWidth = Inputs.render_size.width,
                .InHeight = Inputs.render_size.height,
                .InTargetWidth = Inputs.output_size.width,
                .InTargetHeight = Inputs.output_size.height,
                .InPerfQualityValue = chooseQuality(Inputs.render_size, Inputs.output_size),
            },
        .InFeatureCreateFlags = flags,
        .InEnableOutputSubrects = false,
    };
    NVSDK_NGX_Result result = NGX_D3D11_CREATE_DLSS_EXT(immediate, &DlssFeature.handle,
                                                        ngx::getCapabilityParameters(), &Create);
    if (NVSDK_NGX_FAILED(result) || DlssFeature.handle == nullptr) {
        DlssFeature = {};
        logFailure("feature creation", result);
        return std::nullopt;
    }

    DlssFeature.render_size = Inputs.render_size;
    DlssFeature.output_size = Inputs.output_size;
    core::writeLog("DLSS feature created: %ux%u to %ux%u.", Inputs.render_size.width,
                   Inputs.render_size.height, Inputs.output_size.width, Inputs.output_size.height);
    return true;
}


// `evaluate` has DLSS write the upscaled scene color to `ModTextures.upscaled` with `DlssFeature`,
// which is new in the current frame when `is_new` is true. It returns false when DLSS fails.
bool evaluate(ID3D11DeviceContext *immediate, const dlss::FrameInputs &Inputs, bool is_new) {
    // The history is reset on a new feature or after a frame without upscaling. The motion vectors
    // are in render pixels (scale 1); fields are set one by one for -Wmissing-field-initializers.
    NVSDK_NGX_D3D11_DLSS_Eval_Params Evaluation = {};
    Evaluation.Feature.pInColor = Inputs.color.Get();
    Evaluation.Feature.pInOutput = ModTextures.upscaled.Get();
    Evaluation.pInDepth = Inputs.depth.Get();
    Evaluation.pInMotionVectors = ModTextures.motion.Get();
    Evaluation.InJitterOffsetX = Inputs.jitter.x;
    Evaluation.InJitterOffsetY = Inputs.jitter.y;
    Evaluation.InRenderSubrectDimensions = {
        .Width = Inputs.render_size.width,
        .Height = Inputs.render_size.height,
    };
    Evaluation.InReset = Inputs.is_reset || is_new ? 1 : 0;
    Evaluation.InMVScaleX = 1.0f;
    Evaluation.InMVScaleY = 1.0f;

    NVSDK_NGX_Parameter *parameters = ngx::getCapabilityParameters();
    NVSDK_NGX_Result result =
        NGX_D3D11_EVALUATE_DLSS_EXT(immediate, DlssFeature.handle, parameters, &Evaluation);
    if (NVSDK_NGX_FAILED(result)) {
        logFailure("evaluation", result);
        return false;
    }
    return true;
}


// `hasMatchingSizes` checks that the scene color and motion textures both have the render size
// that DLSS and the decode shader expect. TODO: confirm when the game passes other sizes.
bool hasMatchingSizes(const dlss::FrameInputs &Inputs) {
    D3D11_TEXTURE2D_DESC Color;
    D3D11_TEXTURE2D_DESC Motion;
    Inputs.color->GetDesc(&Color);
    Inputs.motion->GetDesc(&Motion);
    dlss::Size ColorSize = {
        .width = Color.Width,
        .height = Color.Height,
    };
    dlss::Size MotionSize = {
        .width = Motion.Width,
        .height = Motion.Height,
    };
    return ColorSize == Inputs.render_size && MotionSize == Inputs.render_size;
}

}        // --------------------- END namespace ---------------------


// `upscale` runs on the immediate context between the scene and its post-processing: it decodes
// the motion vectors, runs DLSS, and writes the result with the scene alpha to `Inputs.merged`.
void upscale(ID3D11DeviceContext *immediate, const dlss::FrameInputs &Inputs) {
    // The shaders and NGX start on the first upscaled frame; after a failure, the render hooks
    // stop upscaling, and without the shaders, `upscale` does nothing.
    dlss::ComPtr<ID3D11Device> device;
    immediate->GetDevice(&device);
    if (!HasStarted) {
        HasStarted = true;
        ComputePipeline = createPipeline(device.Get());
        IsDlssUnavailable = ComputePipeline.merge == nullptr || !startNgx(device.Get());
    }
    if (ComputePipeline.merge == nullptr || !prepareTargets(device.Get(), Inputs)) {
        return;
    }

    ID3D11ShaderResourceView *color =
        findSrv(device.Get(), &ColorView, Inputs.color.Get(), Inputs.color_format);
    ID3D11ShaderResourceView *motion =
        findSrv(device.Get(), &MotionView, Inputs.motion.Get(), Inputs.motion_format);
    ID3D11UnorderedAccessView *merged =
        findUav(device.Get(), &MergedView, Inputs.merged.Get(), Inputs.color_format);
    if (color == nullptr || motion == nullptr || merged == nullptr) {
        return;
    }
    writeConstants(immediate, Inputs);

    bool is_upscaled = false;
    if (!IsDlssUnavailable && hasMatchingSizes(Inputs)) {
        runCompute(immediate, ComputePipeline.decode.Get(), &motion, 1,
                   ModTextures.motion_uav.Get(), Inputs.render_size);
        std::optional<bool> is_new = prepareFeature(immediate, Inputs);
        is_upscaled = is_new.has_value() && evaluate(immediate, Inputs, *is_new);
    }

    // The post-processing reads the merged texture in place of the scene color, so that the
    // merge shader writes it on every frame, even when DLSS fails.
    ID3D11ShaderResourceView *merge_inputs[] = {
        is_upscaled ? ModTextures.upscaled_srv.Get() : color, color};
    runCompute(immediate, ComputePipeline.merge.Get(), merge_inputs, 2, merged,
               Inputs.output_size);

    // At full scale, `post_process::onDraw` leaves the pass sources unchanged, and the passes
    // read the scene color texture. The merged result is copied back into it.
    if (Inputs.render_size == Inputs.output_size) {
        immediate->CopySubresourceRegion(Inputs.color.Get(), 0, 0, 0, 0, Inputs.merged.Get(), 0,
                                         nullptr);
    }
}


// `isUnavailable` tells whether the compute shaders or DLSS failed to start.
bool isUnavailable() {
    return IsDlssUnavailable;
}

}        // --------------------- END namespace upscaler ---------------------
