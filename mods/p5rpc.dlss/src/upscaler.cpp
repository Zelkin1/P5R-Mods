// The code in upscaler.cpp runs DLSS between the scene and its post-processing. It decodes the
// game's motion vectors, has DLSS upscale the scene color (or anti-alias it at full scale), and
// writes the result to the merged texture that the post-process passes read. When DLSS cannot
// run on a frame, the merged texture gets the scene color with bilinear filtering instead.

#include <windows.h>

#include <atomic>
#include <string>

#include "core/log.h"
#include "core/mod_main.h"
#include "dlss.h"
#include "ngx_api.h"
#include "nvsdk_ngx_helpers_d3d.h"

namespace upscaler {

namespace {

using dlss::ComPtr;
using dlss::FrameInputs;
using dlss::Size;

// Width and height of a thread group in both compute shaders. It must match their `numthreads`.
const UINT GROUP_SIZE = 8;

// Highest number of shader inputs that `run_compute` binds and unbinds.
const UINT MAX_INPUT_COUNT = 2;

// Lowest render-to-output height ratio for each DLSS quality mode. The values are at or just
// below NVIDIA's mode ratios (DLAA 1, Quality 0.667, Balanced 0.58, Performance 0.5), and Ultra
// Performance (0.333) takes the rest. TODO: confirm the margin covers rounded render heights.
const float DLAA_RATIO = 0.99f;
const float QUALITY_RATIO = 0.66f;
const float BALANCED_RATIO = 0.58f;
const float PERFORMANCE_RATIO = 0.5f;

// Constant buffer of both compute shaders. `create_compute_shader` puts it in front of each
// shader body, and `ShaderConstants` holds the same layout on the CPU side.
const char* const CONSTANTS_SOURCE = R"(
cbuffer Sizes : register(b0)
{
    float2 render_size;
    float2 inverse_render_size;
    float2 output_size;
    float2 inverse_output_size;
    float render_scale;
    float sharpness;
};
)";

// The decode shader converts the game's motion vectors to render pixels for DLSS, as Luma's
// `Luma_DecodeMotionVector` does. The game stores the square root of each component's size in UV
// units, and the signs in a 2-bit alpha (bit 1 set: +x, bit 0 set: +y) read back as 0 to 3.
const char* const DECODE_SOURCE = R"(
Texture2D<float4> encoded_motion : register(t0);
RWTexture2D<float2> decoded_motion : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= (uint2)render_size)) {
        return;
    }
    float4 encoded = encoded_motion.Load(int3(id.xy, 0));
    uint quadrant = (uint)round(encoded.a * 3.0);
    float2 direction = float2((quadrant & 2) != 0 ? 1.0 : -1.0, (quadrant & 1) != 0 ? 1.0 : -1.0);
    decoded_motion[id.xy] = encoded.xy * encoded.xy * direction * render_size;
}
)";

// The merge shader writes the DLSS color, or the scene color on fallback, with the scene alpha.
// This alpha masks scene parts out of the bloom. Below full scale, the shader takes its maximum
// over 3x3 render pixels, as Luma does; otherwise, light could leak at the mask edges.
// When `sharpness` is above 0, `sharpen` sharpens the DLSS color with RCAS, the sharpening filter
// from AMD FidelityFX FSR 1 (ffx_fsr1.h, MIT license, notice in LICENSE-FidelityFX.txt), without
// its optional noise removal. RCAS expects colors in [0, 1], and the scene colors are HDR. They go
// through the reversible tonemap c / (1 + max(c)) before the filter, and back after it.
const char* const MERGE_SOURCE = R"(
Texture2D<float4> upscaled_color : register(t0);
Texture2D<float4> scene_color : register(t1);
SamplerState linear_clamp : register(s0);
RWTexture2D<float4> merged_color : register(u0);

// Strongest neighbor weight, negated, as `FSR_RCAS_LIMIT` in ffx_fsr1.h. AMD set it at the limit
// where the sharpening starts to look unnatural.
static const float RCAS_LIMIT = 0.25 - 1.0 / 16.0;
static const float DIVISION_EPSILON = 1e-6;

// `max3` returns the largest of the three color channels.
float max3(float3 color)
{
    return max(color.r, max(color.g, color.b));
}


// `load_tonemapped` reads the DLSS color at `position`, clamped to the output texture, and maps
// it from HDR into [0, 1). Negative channels are read as 0.
float3 load_tonemapped(int2 position)
{
    int2 last = (int2)output_size - 1;                      // bottom-right pixel position
    int2 clamped = clamp(position, 0, last);
    float3 loaded = upscaled_color.Load(int3(clamped, 0)).rgb;
    float3 color = max(loaded, 0.0);
    return color / (1.0 + max3(color));
}


// `sharpen` returns the RCAS-sharpened DLSS color at `position`. The output is the pixel minus
// a weighted share of its 4 neighbors, normalized. RCAS picks the strongest neighbor weight that
// keeps every channel in [0, 1], and `sharpness` scales it.
//
//       b
//     d e f        (e: the pixel at `position`)
//       h
//
float3 sharpen(int2 position)
{
    float3 b = load_tonemapped(position + int2(0, -1));
    float3 d = load_tonemapped(position + int2(-1, 0));
    float3 e = load_tonemapped(position);
    float3 f = load_tonemapped(position + int2(1, 0));
    float3 h = load_tonemapped(position + int2(0, 1));

    // `-hit_min` and `hit_max` are the neighbor weights at which a channel would reach 0 and 1.
    // The weight `lobe` is negative, and RCAS keeps it at or above `-RCAS_LIMIT`. The epsilon
    // guards the division when a channel is 0 in all 4 neighbors.
    float3 ring_min = min(min(b, d), min(f, h));
    float3 ring_max = max(max(b, d), max(f, h));
    float3 hit_min = min(ring_min, e) / max(4.0 * ring_max, DIVISION_EPSILON);
    float3 hit_max = (1.0 - max(ring_max, e)) / (4.0 * ring_min - 4.0);
    float3 lobes = max(-hit_min, hit_max);
    float weakest_lobe = max3(lobes);
    float lobe = max(-RCAS_LIMIT, min(weakest_lobe, 0.0)) * sharpness;

    // The inverse tonemap maps the result back to HDR. The epsilon guards the division when a
    // channel reaches 1.
    float3 sharpened = (lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0);
    return sharpened / max(1.0 - max3(sharpened), DIVISION_EPSILON);
}


[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= (uint2)output_size)) {
        return;
    }
    float2 uv = (id.xy + 0.5) * inverse_output_size;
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
    float3 color;
    [branch]
    if (sharpness > 0.0) {
        color = sharpen(id.xy);
    } else {
        color = upscaled_color.SampleLevel(linear_clamp, uv, 0).rgb;
    }
    merged_color[id.xy] = float4(color, alpha);
}
)";

// CPU copy of the `Sizes` constant buffer. `padding` rounds it up to 48 bytes; Direct3D rejects
// constant buffers whose size is not a multiple of 16 bytes.
struct ShaderConstants {
    float render_size[2];
    float inverse_render_size[2];
    float output_size[2];
    float inverse_output_size[2];
    float render_scale;
    float sharpness;
    float padding[2];
};

// Shaders and states that `create_pipeline` creates once.
struct Pipeline {
    ComPtr<ID3D11ComputeShader> decode;
    ComPtr<ID3D11ComputeShader> merge;
    ComPtr<ID3D11Buffer> constants;
    ComPtr<ID3D11SamplerState> linear_clamp;
};

// Textures that the mod writes: the decoded motion vectors at the render size, and the DLSS
// output at the output size. `prepare_targets` creates them again when a size or the color
// format changes.
struct Targets {
    Size render_size;
    Size output_size;
    DXGI_FORMAT color_format;
    ComPtr<ID3D11Texture2D> motion;
    ComPtr<ID3D11UnorderedAccessView> motion_uav;
    ComPtr<ID3D11Texture2D> upscaled;
    ComPtr<ID3D11ShaderResourceView> upscaled_srv;
};

// A view on a game texture, kept while the game passes the same texture. The reference in
// `resource` keeps the texture alive; otherwise, a new texture could get its address and the view.
struct CachedView {
    ComPtr<ID3D11Resource> resource;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
};

// The DLSS feature and the sizes it was created for.
struct Feature {
    NVSDK_NGX_Handle* handle;
    Size render_size;
    Size output_size;
};

// Set when the compute shaders or DLSS could not start. It is atomic because the render hooks
// read it through `is_unavailable` on another thread. TODO: confirm which thread.
std::atomic<bool> is_dlss_unavailable = false;

// RCAS strength from 0 (off) to 1, set by `set_sharpness` from the mod settings. It is atomic
// because the settings can change while the render thread reads it. TODO: confirm which thread.
std::atomic<float> requested_sharpness = 0.0f;
bool has_started = false;
Feature feature = {};

// The Direct3D objects are never released. Their destructors would run while the game exits,
// possibly after the driver has shut down, and could crash the game.
Pipeline& pipeline = *new Pipeline();
Targets& targets = *new Targets();
CachedView& color_view = *new CachedView();
CachedView& motion_view = *new CachedView();
CachedView& merged_view = *new CachedView();

// The last DLSS error in the log. `log_failure` skips repeats of it.
NVSDK_NGX_Result last_logged_result = NVSDK_NGX_Result_Success;


// `convert_to_wide` converts UTF-8 text to UTF-16, for the folder path that NGX takes.
std::wstring convert_to_wide(const std::string& text)
{
    // `length` counts the terminating null, and `wide` stores the text without it.
    int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    std::wstring wide(length > 0 ? length - 1 : 0, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), length);
    return wide;
}


// `create_compute_shader` compiles `body` after the shared constant buffer, and creates the
// compute shader in `shader`.
bool create_compute_shader(ID3D11Device* device, const char* body,
                           ComPtr<ID3D11ComputeShader>* shader)
{
    std::string source = std::string(CONSTANTS_SOURCE) + body;
    ComPtr<ID3DBlob> code = shaders::compile(source.c_str(), "cs_5_0");
    if (code == nullptr) {
        return false;
    }

    HRESULT result = device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(),
                                                 nullptr, shader->ReleaseAndGetAddressOf());
    return SUCCEEDED(result);
}


// `create_pipeline` creates the decode and merge shaders, their constant buffer, and the
// bilinear clamp sampler that the merge shader uses.
bool create_pipeline(ID3D11Device* device)
{
    if (!create_compute_shader(device, DECODE_SOURCE, &pipeline.decode) ||
        !create_compute_shader(device, MERGE_SOURCE, &pipeline.merge)) {
        return false;
    }

    // `write_constants` fills the buffer with `UpdateSubresource` on each upscaled frame.
    D3D11_BUFFER_DESC buffer = {
        .ByteWidth = sizeof(ShaderConstants),
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
        .CPUAccessFlags = 0,
        .MiscFlags = 0,
        .StructureByteStride = 0,
    };
    D3D11_SAMPLER_DESC sampler = {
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
    return SUCCEEDED(device->CreateBuffer(&buffer, nullptr, &pipeline.constants)) &&
           SUCCEEDED(device->CreateSamplerState(&sampler, &pipeline.linear_clamp));
}


// `start` creates the compute shaders and starts NGX, the NVIDIA library that runs DLSS, on the
// game device. A failure sets `is_dlss_unavailable`, and the render hooks then stop upscaling.
void start(ID3D11Device* device)
{
    // Without the shaders, `pipeline.merge` stays null and `upscale` does nothing.
    if (!create_pipeline(device)) {
        pipeline = {};
        is_dlss_unavailable = true;
        core::write_log("DLSS is off: the mod's compute shaders could not be created.");
        return;
    }

    // NGX looks for the DLSS library in the mod folder.
    std::string error;
    std::wstring feature_folder = convert_to_wide(core::mod_directory());
    if (!ngx::start(device, feature_folder, &error) || !ngx::is_dlss_available(&error)) {
        is_dlss_unavailable = true;
        core::write_log("DLSS is off: %s. Frames scale up with bilinear filtering.",
                        error.c_str());
        return;
    }
    core::write_log("DLSS started.");
}


// `describe_texture` describes a 2D texture with one mip level and no multisampling.
D3D11_TEXTURE2D_DESC describe_texture(Size size, DXGI_FORMAT format, UINT bind_flags)
{
    return {
        .Width = size.width,
        .Height = size.height,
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


// `prepare_targets` keeps the mod's textures matched to the frame sizes and color format, and
// creates them again when one of these changes. It returns false when they cannot be created.
bool prepare_targets(ID3D11Device* device, const FrameInputs& inputs)
{
    bool is_current = targets.upscaled != nullptr && targets.render_size == inputs.render_size &&
                      targets.output_size == inputs.output_size &&
                      targets.color_format == inputs.color_format;
    if (is_current) {
        return true;
    }

    // The decode shader writes the motion texture, and DLSS writes the upscaled texture. The merge
    // shader then reads the upscaled texture.
    targets = {};
    UINT shader_flags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    D3D11_TEXTURE2D_DESC motion = describe_texture(inputs.render_size, DXGI_FORMAT_R16G16_FLOAT,
                                                   shader_flags);
    D3D11_TEXTURE2D_DESC upscaled = describe_texture(inputs.output_size, inputs.color_format,
                                                     shader_flags);
    bool is_created =
        SUCCEEDED(device->CreateTexture2D(&motion, nullptr, &targets.motion)) &&
        SUCCEEDED(device->CreateUnorderedAccessView(targets.motion.Get(), nullptr,
                                                    &targets.motion_uav)) &&
        SUCCEEDED(device->CreateTexture2D(&upscaled, nullptr, &targets.upscaled)) &&
        SUCCEEDED(device->CreateShaderResourceView(targets.upscaled.Get(), nullptr,
                                                   &targets.upscaled_srv));
    if (!is_created) {
        targets = {};
        core::write_log("Could not create the %ux%u upscaling targets.", inputs.output_size.width,
                        inputs.output_size.height);
        return false;
    }

    targets.render_size = inputs.render_size;
    targets.output_size = inputs.output_size;
    targets.color_format = inputs.color_format;
    return true;
}


// `find_srv` returns a shader resource view on `resource` in `format`, or null on failure. It
// creates the view only when `cache` holds no view on the same texture.
ID3D11ShaderResourceView* find_srv(ID3D11Device* device, CachedView* cache,
                                   ID3D11Resource* resource, DXGI_FORMAT format)
{
    if (cache->resource.Get() == resource && cache->srv != nullptr) {
        return cache->srv.Get();
    }

    *cache = {};
    D3D11_SHADER_RESOURCE_VIEW_DESC view = {
        .Format = format,
        .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
        .Texture2D = {.MostDetailedMip = 0, .MipLevels = 1},
    };
    if (FAILED(device->CreateShaderResourceView(resource, &view, &cache->srv))) {
        return nullptr;
    }
    cache->resource = resource;
    return cache->srv.Get();
}


// `find_uav` returns an unordered access view on `resource` in `format`, or null on failure. It
// creates the view only when `cache` holds no view on the same texture.
ID3D11UnorderedAccessView* find_uav(ID3D11Device* device, CachedView* cache,
                                    ID3D11Resource* resource, DXGI_FORMAT format)
{
    if (cache->resource.Get() == resource && cache->uav != nullptr) {
        return cache->uav.Get();
    }

    *cache = {};
    D3D11_UNORDERED_ACCESS_VIEW_DESC view = {
        .Format = format,
        .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D,
        .Texture2D = {.MipSlice = 0},
    };
    if (FAILED(device->CreateUnorderedAccessView(resource, &view, &cache->uav))) {
        return nullptr;
    }
    cache->resource = resource;
    return cache->uav.Get();
}


// `write_constants` uploads the render and output sizes of this frame, and the RCAS strength
// `sharpness`, for both compute shaders.
void write_constants(ID3D11DeviceContext* immediate, const FrameInputs& inputs, float sharpness)
{
    float render_width  = static_cast<float>(inputs.render_size.width);
    float render_height = static_cast<float>(inputs.render_size.height);
    float output_width  = static_cast<float>(inputs.output_size.width);
    float output_height = static_cast<float>(inputs.output_size.height);

    // `render_scale` is the height ratio, like the ratio in `choose_quality`. The merge shader
    // compares it with 1 to find frames below full scale.
    ShaderConstants constants = {
        .render_size = {render_width, render_height},
        .inverse_render_size = {1.0f / render_width, 1.0f / render_height},
        .output_size = {output_width, output_height},
        .inverse_output_size = {1.0f / output_width, 1.0f / output_height},
        .render_scale = render_height / output_height,
        .sharpness = sharpness,
        .padding = {},
    };
    immediate->UpdateSubresource(pipeline.constants.Get(), 0, nullptr, &constants, 0, 0);
}


// `count_groups` returns the number of thread groups that cover `pixel_count` pixels on one axis.
UINT count_groups(uint32_t pixel_count)
{
    return (pixel_count + GROUP_SIZE - 1) / GROUP_SIZE;
}


// `run_compute` runs `shader` over `size` pixels, with `inputs` (at most `MAX_INPUT_COUNT`) and
// `output` bound, then unbinds them.
void run_compute(ID3D11DeviceContext* immediate, ID3D11ComputeShader* shader,
                 ID3D11ShaderResourceView* const* inputs, UINT input_count,
                 ID3D11UnorderedAccessView* output, Size size)
{
    ID3D11Buffer* constants = pipeline.constants.Get();
    ID3D11SamplerState* sampler = pipeline.linear_clamp.Get();
    immediate->CSSetShader(shader, nullptr, 0);
    immediate->CSSetConstantBuffers(0, 1, &constants);
    immediate->CSSetSamplers(0, 1, &sampler);
    immediate->CSSetShaderResources(0, input_count, inputs);
    immediate->CSSetUnorderedAccessViews(0, 1, &output, nullptr);
    immediate->Dispatch(count_groups(size.width), count_groups(size.height), 1);

    // Left bound, the textures could still be bound as compute inputs or output when a later pass
    // writes or reads them, and Direct3D would then unbind them from that pass.
    ID3D11ShaderResourceView* no_inputs[MAX_INPUT_COUNT] = {};
    ID3D11UnorderedAccessView* no_output = nullptr;
    immediate->CSSetShaderResources(0, input_count, no_inputs);
    immediate->CSSetUnorderedAccessViews(0, 1, &no_output, nullptr);
}


// `choose_quality` returns the DLSS quality mode for the in-game rendering scale: DLAA at full
// scale, then the mode with the closest ratio at or below the scale. TODO: confirm what DLSS
// changes with the mode when the render and output sizes are given.
NVSDK_NGX_PerfQuality_Value choose_quality(Size render_size, Size output_size)
{
    float ratio = static_cast<float>(render_size.height) / output_size.height;
    if (ratio >= DLAA_RATIO) {
        return NVSDK_NGX_PerfQuality_Value_DLAA;
    }
    if (ratio >= QUALITY_RATIO) {
        return NVSDK_NGX_PerfQuality_Value_MaxQuality;
    }
    if (ratio >= BALANCED_RATIO) {
        return NVSDK_NGX_PerfQuality_Value_Balanced;
    }
    if (ratio >= PERFORMANCE_RATIO) {
        return NVSDK_NGX_PerfQuality_Value_MaxPerf;
    }
    return NVSDK_NGX_PerfQuality_Value_UltraPerformance;
}


// `log_failure` logs a failed DLSS `step` unless its error matches the last logged one;
// otherwise, a step that fails on every frame would fill the log.
void log_failure(const char* step, NVSDK_NGX_Result result)
{
    if (result == last_logged_result) {
        return;
    }
    last_logged_result = result;
    core::write_log("DLSS %s failed (0x%08X); this frame scales up with bilinear filtering.",
                    step, static_cast<unsigned>(result));
}


// `prepare_feature` keeps a DLSS feature for the frame's render and output sizes, and replaces
// the old feature when a size changes. It sets `is_new` after it creates one.
bool prepare_feature(ID3D11DeviceContext* immediate, const FrameInputs& inputs, bool* is_new)
{
    bool is_current = feature.handle != nullptr && feature.render_size == inputs.render_size &&
                      feature.output_size == inputs.output_size;
    if (is_current) {
        return true;
    }

    if (feature.handle != nullptr) {
        ngx::release_feature(feature.handle);
        feature = {};
    }

    // DLSS gets the scene color before tone mapping, in HDR, and motion vectors at the render
    // size. TODO: confirm that the scene color is linear HDR.
    int flags = NVSDK_NGX_DLSS_Feature_Flags_IsHDR | NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;
    NVSDK_NGX_DLSS_Create_Params create = {
        .Feature = {
            .InWidth = inputs.render_size.width,
            .InHeight = inputs.render_size.height,
            .InTargetWidth = inputs.output_size.width,
            .InTargetHeight = inputs.output_size.height,
            .InPerfQualityValue = choose_quality(inputs.render_size, inputs.output_size),
        },
        .InFeatureCreateFlags = flags,
        .InEnableOutputSubrects = false,
    };
    NVSDK_NGX_Result result = NGX_D3D11_CREATE_DLSS_EXT(immediate, &feature.handle,
                                                        ngx::get_capability_parameters(), &create);
    if (NVSDK_NGX_FAILED(result) || feature.handle == nullptr) {
        feature = {};
        log_failure("feature creation", result);
        return false;
    }

    feature.render_size = inputs.render_size;
    feature.output_size = inputs.output_size;
    *is_new = true;
    core::write_log("DLSS feature created: %ux%u to %ux%u.", inputs.render_size.width,
                    inputs.render_size.height, inputs.output_size.width,
                    inputs.output_size.height);
    return true;
}


// `evaluate` has DLSS write the upscaled scene color to `targets.upscaled`. It returns false
// when the feature cannot be created or DLSS fails.
bool evaluate(ID3D11DeviceContext* immediate, const FrameInputs& inputs)
{
    bool is_new = false;
    if (!prepare_feature(immediate, inputs, &is_new)) {
        return false;
    }

    // The DLSS history is reset on a new feature, and after a frame without upscaling; it would
    // otherwise blend in stale frames. The decode shader already gives the motion vectors in
    // render pixels, and their scale stays 1. The fields are set one by one: with a designated
    // initializer, GCC's -Wmissing-field-initializers would ask for all 30 SDK struct fields.
    NVSDK_NGX_D3D11_DLSS_Eval_Params evaluation = {};
    evaluation.Feature.pInColor = inputs.color.Get();
    evaluation.Feature.pInOutput = targets.upscaled.Get();
    evaluation.pInDepth = inputs.depth.Get();
    evaluation.pInMotionVectors = targets.motion.Get();
    evaluation.InJitterOffsetX = inputs.jitter.x;
    evaluation.InJitterOffsetY = inputs.jitter.y;
    evaluation.InRenderSubrectDimensions = {
        .Width = inputs.render_size.width,
        .Height = inputs.render_size.height,
    };
    evaluation.InReset = inputs.is_reset || is_new ? 1 : 0;
    evaluation.InMVScaleX = 1.0f;
    evaluation.InMVScaleY = 1.0f;

    NVSDK_NGX_Parameter* parameters = ngx::get_capability_parameters();
    NVSDK_NGX_Result result = NGX_D3D11_EVALUATE_DLSS_EXT(immediate, feature.handle, parameters,
                                                          &evaluation);
    if (NVSDK_NGX_FAILED(result)) {
        log_failure("evaluation", result);
        return false;
    }
    return true;
}


// `has_matching_sizes` checks that the scene color and motion textures both have the render size
// that DLSS and the decode shader expect. TODO: confirm when the game passes other sizes.
bool has_matching_sizes(const FrameInputs& inputs)
{
    D3D11_TEXTURE2D_DESC color;
    D3D11_TEXTURE2D_DESC motion;
    inputs.color->GetDesc(&color);
    inputs.motion->GetDesc(&motion);
    Size color_size = {
        .width = color.Width,
        .height = color.Height,
    };
    Size motion_size = {
        .width = motion.Width,
        .height = motion.Height,
    };
    return color_size == inputs.render_size && motion_size == inputs.render_size;
}

}


// `upscale` runs on the immediate context, after the scene and before its post-processing. It
// decodes the motion vectors, runs DLSS, and writes the result with the scene alpha to
// `inputs.merged`, sharpened when the RCAS strength is above 0.
void upscale(ID3D11DeviceContext* immediate, const FrameInputs& inputs)
{
    // NGX starts on the first upscaled frame, on the device of the immediate context.
    ComPtr<ID3D11Device> device;
    immediate->GetDevice(&device);
    if (!has_started) {
        has_started = true;
        start(device.Get());
    }
    if (pipeline.merge == nullptr || !prepare_targets(device.Get(), inputs)) {
        return;
    }

    ID3D11ShaderResourceView* color = find_srv(device.Get(), &color_view, inputs.color.Get(),
                                               inputs.color_format);
    ID3D11ShaderResourceView* motion = find_srv(device.Get(), &motion_view, inputs.motion.Get(),
                                                inputs.motion_format);
    ID3D11UnorderedAccessView* merged = find_uav(device.Get(), &merged_view, inputs.merged.Get(),
                                                 inputs.color_format);
    if (color == nullptr || motion == nullptr || merged == nullptr) {
        return;
    }
    float sharpness = requested_sharpness.load(std::memory_order_relaxed);
    write_constants(immediate, inputs, sharpness);

    bool is_upscaled = false;
    if (!is_dlss_unavailable && has_matching_sizes(inputs)) {
        run_compute(immediate, pipeline.decode.Get(), &motion, 1, targets.motion_uav.Get(),
                    inputs.render_size);
        is_upscaled = evaluate(immediate, inputs);
    }

    // The sharpening runs only on the DLSS output. On fallback, the merge shader reads the scene
    // color at the render size, and `sharpen` would read it at output pixel positions.
    if (!is_upscaled && sharpness > 0.0f) {
        write_constants(immediate, inputs, 0.0f);
    }

    // The post-processing reads the merged texture in place of the scene color. The merge shader
    // writes it on every frame, even when DLSS fails; otherwise, the post-processing would read a
    // stale frame.
    ID3D11ShaderResourceView* merge_inputs[] = {is_upscaled ? targets.upscaled_srv.Get() : color,
                                                color};
    run_compute(immediate, pipeline.merge.Get(), merge_inputs, 2, merged, inputs.output_size);

    // At full scale, `post_process::on_draw` leaves the pass sources unchanged, and the passes
    // read the scene color texture. The merged result is copied back into it.
    if (inputs.render_size == inputs.output_size) {
        immediate->CopySubresourceRegion(inputs.color.Get(), 0, 0, 0, 0, inputs.merged.Get(), 0,
                                         nullptr);
    }
}


// `is_unavailable` tells whether the compute shaders or DLSS failed to start.
bool is_unavailable()
{
    return is_dlss_unavailable;
}


// `set_sharpness` sets the RCAS strength for the next frames, from 0 (off) to 1.
void set_sharpness(float sharpness)
{
    requested_sharpness = sharpness;
}

}
