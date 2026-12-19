#include <cstring>
#include <optional>
#include <vector>

#include "core/log.h"
#include "dlss.h"

namespace post_process {

namespace {

using dlss::ComPtr;
using dlss::ShaderRole;
using dlss::Size;

// Number of pixel shader texture slots, from slot 0, that `replace_sources` checks for
// render-size textures. TODO: confirm that no post-process pass reads more slots.
const UINT SOURCE_SLOT_COUNT = 4;

// Pixel shader that replaces FXAA and the SMAA blend pass, as Luma's `Luma_Copy_RGB` does:
// DLSS has already smoothed the edges. Its inputs match the vertex shader output of those passes.
const char* const COPY_SOURCE = R"(
Texture2D<float4> source_texture : register(t0);
SamplerState source_sampler : register(s0);

float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    return float4(source_texture.SampleLevel(source_sampler, uv, 0).rgb, 1.0);
}
)";

// Texture that a post-process pass draws into in place of a game target, when the render size
// is below the output size. The textures are pooled and reused from frame to frame.
struct Replacement {
    D3D11_TEXTURE2D_DESC description;                // replacement texture, at its new size
    DXGI_FORMAT view_format;                         // format of the views that the game used
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
    bool is_in_use;                                  // assigned to a game target this frame
};

// Link from a game target to its replacement, valid until `end_frame`.
struct Assignment {
    ID3D11Resource* original;
    size_t replacement_index;                        // index in `replacements`
};

// Scene texture at the output size. The upscaler writes the DLSS result into it, and it takes
// the place of the game's scene color for the rest of the frame.
struct Merged {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
    Size size;
    DXGI_FORMAT texture_format;                      // format of the game's scene color texture
    DXGI_FORMAT view_format;                         // format of the scene color views
};

// Frame state. `begin_frame` stores the render and output sizes of the current frame.
std::vector<Assignment> assignments;
Size frame_render_size = {};
Size frame_output_size = {};
bool has_copy_failed = false;                        // when set, FXAA and SMAA keep their shaders

// The Direct3D objects are allocated and never freed. Their destructors would run while the
// game exits, possibly after the driver has shut down, and could crash the exit.
std::vector<Replacement>& replacements = *new std::vector<Replacement>();
Merged& merged = *new Merged();
ComPtr<ID3D11Texture2D>& scene_color = *new ComPtr<ID3D11Texture2D>();
ComPtr<ID3D11PixelShader>& copy_shader = *new ComPtr<ID3D11PixelShader>();


// `create_views` creates a render target view and a shader resource view of the first mip of
// `texture`, both in `format`. Returns false when either cannot be created.
bool create_views(ID3D11Device* device, ID3D11Texture2D* texture, DXGI_FORMAT format,
                  ComPtr<ID3D11RenderTargetView>* rtv, ComPtr<ID3D11ShaderResourceView>* srv)
{
    D3D11_RENDER_TARGET_VIEW_DESC target = {
        .Format = format,
        .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D,
        .Texture2D = {.MipSlice = 0},
    };
    D3D11_SHADER_RESOURCE_VIEW_DESC source = {
        .Format = format,
        .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
        .Texture2D = {.MostDetailedMip = 0, .MipLevels = 1},
    };
    return SUCCEEDED(device->CreateRenderTargetView(texture, &target,
                                                    rtv->ReleaseAndGetAddressOf())) &&
           SUCCEEDED(device->CreateShaderResourceView(texture, &source,
                                                      srv->ReleaseAndGetAddressOf()));
}


// `create_merged` creates the merged scene texture with the format of the game's scene color
// `color`, described by `description`, at the output `size`, and its views in `format`. Returns
// an empty `Merged` on failure.
Merged create_merged(ID3D11Texture2D* color, D3D11_TEXTURE2D_DESC description, DXGI_FORMAT format,
                     Size size)
{
    ComPtr<ID3D11Device> device;
    color->GetDevice(&device);
    DXGI_FORMAT texture_format = description.Format;

    // The upscaler merge pass writes the texture through an unordered access view, and the
    // post-process passes draw into it and read it.
    description.Width = size.width;
    description.Height = size.height;
    description.MipLevels = 1;
    description.ArraySize = 1;
    description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET |
                            D3D11_BIND_UNORDERED_ACCESS;
    description.CPUAccessFlags = 0;
    description.MiscFlags = 0;

    Merged created = {
        .texture = nullptr,
        .rtv = nullptr,
        .srv = nullptr,
        .size = size,
        .texture_format = texture_format,
        .view_format = format,
    };
    if (FAILED(device->CreateTexture2D(&description, nullptr, &created.texture)) ||
        !create_views(device.Get(), created.texture.Get(), format, &created.rtv, &created.srv)) {
        core::write_log("Could not create the %ux%u scene texture for DLSS.", size.width,
                        size.height);
        return {};
    }
    return created;
}


// `find_assigned_replacement` returns the index of the replacement assigned to `resource` this frame, or
// -1 when it has none.
int find_assigned_replacement(ID3D11Resource* resource)
{
    for (size_t index = 0; index < assignments.size(); index++) {
        if (assignments[index].original == resource) {
            return static_cast<int>(assignments[index].replacement_index);
        }
    }
    return -1;
}


// `create_replacement` adds a replacement texture with `description` and views in `format` to
// the pool, on the device of `resource`. Returns its index, or -1 on failure.
int create_replacement(ID3D11Resource* resource, const D3D11_TEXTURE2D_DESC& description,
                       DXGI_FORMAT format)
{
    ComPtr<ID3D11Device> device;
    resource->GetDevice(&device);
    Replacement replacement = {
        .description = description,
        .view_format = format,
        .texture = nullptr,
        .rtv = nullptr,
        .srv = nullptr,
        .is_in_use = false,
    };
    if (FAILED(device->CreateTexture2D(&description, nullptr, &replacement.texture)) ||
        !create_views(device.Get(), replacement.texture.Get(), format, &replacement.rtv,
                      &replacement.srv)) {
        return -1;
    }
    replacements.push_back(replacement);
    return static_cast<int>(replacements.size() - 1);
}


// `assign_replacement` assigns a free or new replacement to the game target `resource` until
// `end_frame`, and returns its index, or -1 on failure. A target keeps one replacement for the
// whole frame; otherwise, a later pass would read a texture that no pass wrote.
int assign_replacement(ID3D11Resource* resource, const D3D11_TEXTURE2D_DESC& description,
                       DXGI_FORMAT format)
{
    // A pooled replacement that is not in use in the current frame, and that matches `description`
    // and the view `format`, is reused.
    int index = -1;
    for (int i = 0; i < std::ssize(replacements); i++) {
        bool is_same_description =
            memcmp(&replacements[i].description, &description, sizeof description) == 0;
        bool is_match = !replacements[i].is_in_use && replacements[i].view_format == format &&
                        is_same_description;
        if (is_match) {
            index = i;
            break;
        }
    }

    if (index < 0) {
        index = create_replacement(resource, description, format);
    }
    if (index < 0) {
        return -1;
    }
    replacements[index].is_in_use = true;
    assignments.push_back({
        .original = resource,
        .replacement_index = static_cast<size_t>(index),
    });
    return index;
}


// `find_target_size` returns the replacement size for a game target with `description`, drawn by
// a pass with `role`. Returns nothing when the target needs no replacement.
[[nodiscard]] std::optional<Size> find_target_size(const D3D11_TEXTURE2D_DESC& description,
                                                   ShaderRole role)
{
    // The bloom chain draws into targets smaller than the scene. Their replacements grow by the
    // inverse render scale, as in Luma, and targets as wide or as tall as the output are not
    // replaced. The render scale is the same on both axes, and the width ratio stands for it.
    if (role == ShaderRole::BLOOM_SELECT || role == ShaderRole::BLOOM_FILTER) {
        bool is_wide = description.Width >= frame_output_size.width;
        bool is_tall = description.Height >= frame_output_size.height;
        if (is_wide || is_tall) {
            return std::nullopt;
        }
        float inverse_scale = static_cast<float>(frame_output_size.width) /
                              frame_render_size.width;
        Size grown_size = {
            .width = static_cast<uint32_t>(description.Width * inverse_scale),
            .height = static_cast<uint32_t>(description.Height * inverse_scale),
        };
        return grown_size;
    }

    // In the other passes, only targets at the render size grow, to the output size.
    bool is_render_size = description.Width == frame_render_size.width &&
                          description.Height == frame_render_size.height;
    if (!is_render_size) {
        return std::nullopt;
    }
    return frame_output_size;
}


// `find_target` returns the view that a pass with `role` draws into in place of the game's
// `target`, with its size in `size`. Returns `target` itself when the target keeps its size.
ID3D11RenderTargetView* find_target(ID3D11RenderTargetView* target, ShaderRole role,
                                    Size* size)
{
    // A target replaced earlier in the frame keeps its replacement, and the game's scene color
    // is replaced by the merged scene texture.
    ComPtr<ID3D11Resource> resource;
    target->GetResource(&resource);
    int index = find_assigned_replacement(resource.Get());
    if (index >= 0) {
        *size = {
            .width = replacements[index].description.Width,
            .height = replacements[index].description.Height,
        };
        return replacements[index].rtv.Get();
    }
    if (resource.Get() == scene_color.Get()) {
        *size = frame_output_size;
        return merged.rtv.Get();
    }

    // Other 2D targets get a replacement only when `find_target_size` gives them a new size.
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(resource.As(&texture))) {
        return target;
    }
    D3D11_TEXTURE2D_DESC description;
    texture->GetDesc(&description);
    std::optional<Size> target_size = find_target_size(description, role);
    if (!target_size) {
        return target;
    }

    // The replacement copies the target description at the new size, and its views use the
    // format of the game's view.
    D3D11_RENDER_TARGET_VIEW_DESC view;
    target->GetDesc(&view);
    description.Width = target_size->width;
    description.Height = target_size->height;
    index = assign_replacement(resource.Get(), description, view.Format);
    if (index < 0) {
        return target;
    }
    *size = *target_size;
    return replacements[index].rtv.Get();
}


// `replace_target` binds the replacement of the current render target for a pass with `role`,
// and sets the viewport and scissor rectangle to cover the whole replacement.
// `set_viewports` is the game's `RSSetViewports`, called without the mod's hook.
void replace_target(ID3D11DeviceContext* context, ShaderRole role,
                    dlss::SetViewportsFunction set_viewports)
{
    ComPtr<ID3D11RenderTargetView> target;
    context->OMGetRenderTargets(1, &target, nullptr);
    if (target == nullptr) {
        return;
    }
    Size size = {};
    ID3D11RenderTargetView* replacement = find_target(target.Get(), role, &size);
    if (replacement == target.Get()) {
        return;
    }

    // The depth target is unbound, as in Luma. It has the render size, and a depth target
    // smaller than the color target would make the draw fail.
    context->OMSetRenderTargets(1, &replacement, nullptr);
    D3D11_VIEWPORT viewport = {
        .TopLeftX = 0,
        .TopLeftY = 0,
        .Width = static_cast<float>(size.width),
        .Height = static_cast<float>(size.height),
        .MinDepth = 0,
        .MaxDepth = 1,
    };
    D3D11_RECT scissor = {
        .left = 0,
        .top = 0,
        .right = static_cast<LONG>(size.width),
        .bottom = static_cast<LONG>(size.height),
    };
    set_viewports(context, 1, &viewport);
    context->RSSetScissorRects(1, &scissor);
}


// `find_source` returns the view that a pass reads in place of the game's `view`: the view of
// its replacement, or of the merged scene texture for the scene color. Otherwise, `view` itself.
ID3D11ShaderResourceView* find_source(ID3D11ShaderResourceView* view)
{
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    int index = find_assigned_replacement(resource.Get());
    if (index >= 0) {
        return replacements[index].srv.Get();
    }
    if (resource.Get() == scene_color.Get()) {
        return merged.srv.Get();
    }
    return view;
}


// `replace_sources` rebinds the pixel shader textures of the current draw to their
// replacements. The earlier passes drew into the replacements, not into the game's textures.
void replace_sources(ID3D11DeviceContext* context)
{
    // `PSGetShaderResources` adds a reference to each view. A swapped entry keeps one
    // reference, to its replacement, and all of them are released at the end.
    ID3D11ShaderResourceView* views[SOURCE_SLOT_COUNT] = {};
    context->PSGetShaderResources(0, SOURCE_SLOT_COUNT, views);
    bool is_changed = false;
    for (ID3D11ShaderResourceView*& view : views) {
        if (view == nullptr) {
            continue;
        }
        ID3D11ShaderResourceView* replacement = find_source(view);
        if (replacement != view) {
            replacement->AddRef();
            view->Release();
            view = replacement;
            is_changed = true;
        }
    }

    if (is_changed) {
        context->PSSetShaderResources(0, SOURCE_SLOT_COUNT, views);
    }
    for (ID3D11ShaderResourceView* view : views) {
        if (view != nullptr) {
            view->Release();
        }
    }
}


// `create_copy_shader` compiles and creates the copy shader on the device of `color`. It returns
// null on failure.
ComPtr<ID3D11PixelShader> create_copy_shader(ID3D11Texture2D* color)
{
    ComPtr<ID3D11Device> device;
    color->GetDevice(&device);
    ComPtr<ID3DBlob> code = shaders::compile(COPY_SOURCE, "ps_5_0");
    ComPtr<ID3D11PixelShader> shader;
    bool is_created = code != nullptr &&
                      SUCCEEDED(device->CreatePixelShader(code->GetBufferPointer(),
                                                          code->GetBufferSize(), nullptr,
                                                          &shader));
    if (!is_created) {
        core::write_log("Could not create the copy shader; FXAA and SMAA stay on with DLSS.");
        return nullptr;
    }
    return shader;
}


// `copy_blur_source` copies the texture that the blur pass reads into its target before the
// draw, when both textures have the same size and format.
void copy_blur_source(ID3D11DeviceContext* context)
{
    ComPtr<ID3D11ShaderResourceView> source_view;
    ComPtr<ID3D11RenderTargetView> target_view;
    context->PSGetShaderResources(0, 1, &source_view);
    context->OMGetRenderTargets(1, &target_view, nullptr);
    if (source_view == nullptr || target_view == nullptr) {
        return;
    }

    ComPtr<ID3D11Resource> source;
    ComPtr<ID3D11Resource> target;
    source_view->GetResource(&source);
    target_view->GetResource(&target);
    ComPtr<ID3D11Texture2D> source_texture;
    ComPtr<ID3D11Texture2D> target_texture;
    if (source == target || FAILED(source.As(&source_texture)) ||
        FAILED(target.As(&target_texture))) {
        return;
    }

    D3D11_TEXTURE2D_DESC source_description;
    D3D11_TEXTURE2D_DESC target_description;
    source_texture->GetDesc(&source_description);
    target_texture->GetDesc(&target_description);

    // The blur pass sometimes blends onto its target. Luma found that in the school hallway, the
    // target then holds the scene before color grading, and the blend would shift the colors.
    // The source holds the right content.
    bool is_copyable = source_description.Width == target_description.Width &&
                       source_description.Height == target_description.Height &&
                       source_description.Format == target_description.Format;
    if (is_copyable) {
        context->CopySubresourceRegion(target.Get(), 0, 0, 0, 0, source.Get(), 0, nullptr);
    }
}

}


// `begin_frame` prepares the post-processing of a frame with the game's scene color `color`,
// drawn at `render_size` and shown at `output_size`. Returns the merged scene texture
// for the upscaler to write, or null when it cannot be created.
ID3D11Texture2D* begin_frame(ID3D11Texture2D* color, DXGI_FORMAT color_format, Size render_size,
                             Size output_size)
{
    // The replacement sizes depend on the render and output sizes. The pool is emptied when a
    // size or the scene format changes; otherwise, textures for the old settings would stay
    // allocated.
    D3D11_TEXTURE2D_DESC description;
    color->GetDesc(&description);
    bool is_current = merged.texture != nullptr && merged.size == output_size &&
                      merged.texture_format == description.Format &&
                      merged.view_format == color_format;
    if (!is_current || !(render_size == frame_render_size)) {
        replacements.clear();
    }
    if (!is_current) {
        merged = create_merged(color, description, color_format, output_size);
        if (merged.texture == nullptr) {
            return nullptr;
        }
    }

    // After a failed creation, the copy shader is not created again.
    if (copy_shader == nullptr && !has_copy_failed) {
        copy_shader = create_copy_shader(color);
        has_copy_failed = copy_shader == nullptr;
    }

    scene_color = color;
    frame_render_size = render_size;
    frame_output_size = output_size;
    return merged.texture.Get();
}


// `on_draw` adjusts each post-process draw that follows the DLSS pass: below 100% render scale,
// it moves the draw to output-size textures, and it replaces FXAA and SMAA with the copy shader.
// Returns false when the draw must be skipped.
bool on_draw(ID3D11DeviceContext* context, ShaderRole role,
             dlss::SetViewportsFunction set_viewports)
{
    // The copy pass keeps its target. TODO: confirm why.
    if (!(frame_render_size == frame_output_size)) {
        replace_sources(context);
        if (role != ShaderRole::COPY) {
            replace_target(context, role, set_viewports);
        }
    }

    switch (role) {
    case ShaderRole::FXAA:
    case ShaderRole::SMAA_BLEND:
        if (!has_copy_failed) {
            context->PSSetShader(copy_shader.Get(), nullptr, 0);
        }
        return true;
    // The SMAA edge and weight passes only feed the blend pass, and are skipped when the copy
    // shader replaces it.
    case ShaderRole::SMAA_EDGES:
    case ShaderRole::SMAA_WEIGHTS:
        return has_copy_failed;
    case ShaderRole::BLUR:
        copy_blur_source(context);
        return true;
    default:
        return true;
    }
}


// `end_frame` frees the replacements for the next frame and releases the game's scene color.
void end_frame()
{
    for (Replacement& replacement : replacements) {
        replacement.is_in_use = false;
    }
    assignments.clear();
    scene_color.Reset();
}

}
