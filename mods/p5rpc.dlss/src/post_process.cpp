#include <cstring>
#include <optional>
#include <vector>

#include "core/log.h"
#include "dlss.h"

namespace post_process {

namespace {

// Texture slots checked for render-size textures. TODO: confirm that no pass reads more.
constexpr UINT source_slot_count = 4;

// Replaces FXAA and the SMAA blend, as Luma's `Luma_Copy_RGB` does: DLSS smoothed the edges.
const char *copy_source = R"(
Texture2D<float4> source_texture : register(t0);
SamplerState source_sampler : register(s0);

float4 main(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    return float4(source_texture.SampleLevel(source_sampler, uv, 0).rgb, 1.0);
}
)";

// Pooled texture that a post pass draws into instead of a game target, below the output size.
struct Replacement {
    D3D11_TEXTURE2D_DESC description;        // replacement texture, at its new size
    DXGI_FORMAT view_format;                 // format of the views that the game used
    dlss::ComPtr<ID3D11Texture2D> texture;
    dlss::ComPtr<ID3D11RenderTargetView> rtv;
    dlss::ComPtr<ID3D11ShaderResourceView> srv;
    bool is_in_use;        // assigned to a game target this frame
};

// Link from a game target to its replacement, valid until `endFrame`.
struct Assignment {
    ID3D11Resource *original;
    size_t replacement_index;        // index in `Replacements`
};

// Scene texture at the output size: holds the DLSS result and replaces the game scene color.
struct Merged {
    dlss::ComPtr<ID3D11Texture2D> texture;
    dlss::ComPtr<ID3D11RenderTargetView> rtv;
    dlss::ComPtr<ID3D11ShaderResourceView> srv;
    dlss::Size size;
    DXGI_FORMAT texture_format;        // format of the game's scene color texture
    DXGI_FORMAT view_format;           // format of the scene color views
};

// Frame state. `beginFrame` stores the render and output sizes of the current frame.
constinit std::vector<Assignment> Assignments;
constinit dlss::Size FrameRenderSize = {};
constinit dlss::Size FrameOutputSize = {};

// Direct3D objects, never freed: their destructors could crash the game exit (NOTES.md, DLSS).
std::vector<Replacement> &Replacements = *new std::vector<Replacement>();
Merged &MergedColor = *new Merged();

constinit bool HasCopyFailed = false;        // FXAA and SMAA run their own shaders when set

dlss::ComPtr<ID3D11Texture2D> &SceneColor = *new dlss::ComPtr<ID3D11Texture2D>();
dlss::ComPtr<ID3D11PixelShader> &CopyShader = *new dlss::ComPtr<ID3D11PixelShader>();


// `createViews` creates a render target view and a shader resource view of the first mip of
// `texture`, both in `format`. Returns false when either cannot be created.
bool createViews(ID3D11Device *device,
                 ID3D11Texture2D *texture,
                 DXGI_FORMAT format,
                 dlss::ComPtr<ID3D11RenderTargetView> *rtv,
                 dlss::ComPtr<ID3D11ShaderResourceView> *srv) {

    D3D11_RENDER_TARGET_VIEW_DESC Target = {
        .Format = format,
        .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D,
        .Texture2D = {.MipSlice = 0},
    };
    D3D11_SHADER_RESOURCE_VIEW_DESC Source = {
        .Format = format,
        .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
        .Texture2D = {.MostDetailedMip = 0, .MipLevels = 1},
    };
    return SUCCEEDED(
               device->CreateRenderTargetView(texture, &Target, rtv->ReleaseAndGetAddressOf())) &&
           SUCCEEDED(
               device->CreateShaderResourceView(texture, &Source, srv->ReleaseAndGetAddressOf()));
}


// `createMerged` returns the merged scene texture at `OutputSize`, with the format of the game's
// scene color `color` (`Description`) and views in `format`, or an empty `Merged` on failure.
Merged createMerged(ID3D11Texture2D *color,
                    D3D11_TEXTURE2D_DESC Description,
                    DXGI_FORMAT format,
                    dlss::Size OutputSize) {

    dlss::ComPtr<ID3D11Device> device;
    color->GetDevice(&device);
    DXGI_FORMAT texture_format = Description.Format;

    // The upscaler merge pass writes the texture through an unordered access view, and the
    // post-process passes draw into it and read it.
    Description.Width = OutputSize.width;
    Description.Height = OutputSize.height;
    Description.MipLevels = 1;
    Description.ArraySize = 1;
    Description.Usage = D3D11_USAGE_DEFAULT;
    Description.BindFlags =
        D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS;
    Description.CPUAccessFlags = 0;
    Description.MiscFlags = 0;

    Merged Created = {
        .texture = nullptr,
        .rtv = nullptr,
        .srv = nullptr,
        .size = OutputSize,
        .texture_format = texture_format,
        .view_format = format,
    };
    if (FAILED(device->CreateTexture2D(&Description, nullptr, &Created.texture)) ||
        !createViews(device.Get(), Created.texture.Get(), format, &Created.rtv, &Created.srv)) {
        core::writeLog("Could not create the %ux%u scene texture for DLSS.", OutputSize.width,
                       OutputSize.height);
        return {};
    }
    return Created;
}


// `findAssignedReplacement` returns the index of the replacement assigned to `resource` this
// frame, or -1 when it has none.
int findAssignedReplacement(ID3D11Resource *resource) {
    for (size_t index = 0; index < Assignments.size(); index++) {
        if (Assignments[index].original == resource) {
            return static_cast<int>(Assignments[index].replacement_index);
        }
    }
    return -1;
}


// `createReplacement` adds a replacement texture with `Description` and views in `format` to
// the pool, on the device of `resource`. Returns its index, or -1 on failure.
int createReplacement(ID3D11Resource *resource,
                      const D3D11_TEXTURE2D_DESC &Description,
                      DXGI_FORMAT format) {

    dlss::ComPtr<ID3D11Device> device;
    resource->GetDevice(&device);
    Replacement Created = {
        .description = Description,
        .view_format = format,
        .texture = nullptr,
        .rtv = nullptr,
        .srv = nullptr,
        .is_in_use = false,
    };
    if (FAILED(device->CreateTexture2D(&Description, nullptr, &Created.texture)) ||
        !createViews(device.Get(), Created.texture.Get(), format, &Created.rtv, &Created.srv)) {
        return -1;
    }
    Replacements.push_back(Created);
    return static_cast<int>(Replacements.size() - 1);
}


// `assignReplacement` assigns a replacement to the game target `resource` until `endFrame` and
// returns its index, or -1; one replacement per target and frame, so that later passes read it.
int assignReplacement(ID3D11Resource *resource,
                      const D3D11_TEXTURE2D_DESC &Description,
                      DXGI_FORMAT format) {

    // A pooled replacement that is not in use in the current frame, and that matches `Description`
    // and the view `format`, is reused.
    int index = -1;
    for (int i = 0; i < std::ssize(Replacements); i++) {
        bool is_same_description =
            std::memcmp(&Replacements[i].description, &Description, sizeof Description) == 0;
        bool is_match = !Replacements[i].is_in_use && Replacements[i].view_format == format &&
                        is_same_description;
        if (is_match) {
            index = i;
            break;
        }
    }

    if (index < 0) {
        index = createReplacement(resource, Description, format);
    }
    if (index < 0) {
        return -1;
    }
    Replacements[index].is_in_use = true;
    Assignments.push_back({
        .original = resource,
        .replacement_index = static_cast<size_t>(index),
    });
    return index;
}


// `findTargetSize` returns the replacement size for a game target with `Description`, drawn by
// a pass with `role`. Returns nothing when the target needs no replacement.
[[nodiscard]] std::optional<dlss::Size> findTargetSize(const D3D11_TEXTURE2D_DESC &Description,
                                                       dlss::ShaderRole role) {

    // Bloom targets, smaller than the scene, grow by the inverse render scale as in Luma; targets
    // as wide or tall as the output are not replaced. The width ratio stands for both axes.
    if (role == dlss::ShaderRole::BLOOM_SELECT || role == dlss::ShaderRole::BLOOM_FILTER) {
        bool is_wide = Description.Width >= FrameOutputSize.width;
        bool is_tall = Description.Height >= FrameOutputSize.height;
        if (is_wide || is_tall) {
            return std::nullopt;
        }
        float inverse_scale = static_cast<float>(FrameOutputSize.width) / FrameRenderSize.width;
        dlss::Size GrownSize = {
            .width = static_cast<uint32_t>(Description.Width * inverse_scale),
            .height = static_cast<uint32_t>(Description.Height * inverse_scale),
        };
        return GrownSize;
    }

    // In the other passes, only targets at the render size grow, to the output size.
    bool is_render_size =
        Description.Width == FrameRenderSize.width && Description.Height == FrameRenderSize.height;
    if (!is_render_size) {
        return std::nullopt;
    }
    return FrameOutputSize;
}


// `findTarget` returns the view that a pass with `role` draws into in place of the game's
// `target`, with its size in `FoundSize`. Returns `target` itself when the target keeps its size.
ID3D11RenderTargetView *findTarget(ID3D11RenderTargetView *target,
                                   dlss::ShaderRole role,
                                   dlss::Size *FoundSize) {

    // A target replaced earlier in the frame keeps its replacement, and the game's scene color
    // is replaced by the merged scene texture.
    dlss::ComPtr<ID3D11Resource> resource;
    target->GetResource(&resource);
    int index = findAssignedReplacement(resource.Get());
    if (index >= 0) {
        *FoundSize = {
            .width = Replacements[index].description.Width,
            .height = Replacements[index].description.Height,
        };
        return Replacements[index].rtv.Get();
    }
    if (resource.Get() == SceneColor.Get()) {
        *FoundSize = FrameOutputSize;
        return MergedColor.rtv.Get();
    }

    // Other 2D targets get a replacement only when `findTargetSize` gives them a new size.
    dlss::ComPtr<ID3D11Texture2D> texture;
    if (FAILED(resource.As(&texture))) {
        return target;
    }
    D3D11_TEXTURE2D_DESC Description;
    texture->GetDesc(&Description);
    std::optional<dlss::Size> TargetSize = findTargetSize(Description, role);
    if (!TargetSize) {
        return target;
    }

    // The replacement copies the target description at the new size, and its views use the
    // format of the game's view.
    D3D11_RENDER_TARGET_VIEW_DESC View;
    target->GetDesc(&View);
    Description.Width = TargetSize->width;
    Description.Height = TargetSize->height;
    index = assignReplacement(resource.Get(), Description, View.Format);
    if (index < 0) {
        return target;
    }
    *FoundSize = *TargetSize;
    return Replacements[index].rtv.Get();
}


// `replaceTarget` binds the replacement of the current render target for a pass with `role`, and
// sets the viewport and scissor to all of it, through the unhooked `setViewports`.
void replaceTarget(ID3D11DeviceContext *context,
                   dlss::ShaderRole role,
                   dlss::SetViewportsFunction setViewports) {

    dlss::ComPtr<ID3D11RenderTargetView> target;
    context->OMGetRenderTargets(1, &target, nullptr);
    if (target == nullptr) {
        return;
    }
    dlss::Size TargetSize = {};
    ID3D11RenderTargetView *replacement = findTarget(target.Get(), role, &TargetSize);
    if (replacement == target.Get()) {
        return;
    }

    // The depth target is unbound, as in Luma. It has the render size, and a depth target
    // smaller than the color target would make the draw fail.
    context->OMSetRenderTargets(1, &replacement, nullptr);
    D3D11_VIEWPORT Viewport = {
        .TopLeftX = 0,
        .TopLeftY = 0,
        .Width = static_cast<float>(TargetSize.width),
        .Height = static_cast<float>(TargetSize.height),
        .MinDepth = 0,
        .MaxDepth = 1,
    };
    D3D11_RECT Scissor = {
        .left = 0,
        .top = 0,
        .right = static_cast<LONG>(TargetSize.width),
        .bottom = static_cast<LONG>(TargetSize.height),
    };
    setViewports(context, 1, &Viewport);
    context->RSSetScissorRects(1, &Scissor);
}


// `findSource` returns the view that a pass reads in place of the game's `view`: the view of
// its replacement, or of the merged scene texture for the scene color. Otherwise, `view` itself.
ID3D11ShaderResourceView *findSource(ID3D11ShaderResourceView *view) {
    dlss::ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    int index = findAssignedReplacement(resource.Get());
    if (index >= 0) {
        return Replacements[index].srv.Get();
    }
    if (resource.Get() == SceneColor.Get()) {
        return MergedColor.srv.Get();
    }
    return view;
}


// `replaceSources` rebinds the pixel shader textures of the current draw to their
// replacements. The earlier passes drew into the replacements, not into the game's textures.
void replaceSources(ID3D11DeviceContext *context) {
    // `PSGetShaderResources` adds a reference to each view. A swapped entry keeps one
    // reference, to its replacement, and all of them are released at the end.
    ID3D11ShaderResourceView *views[source_slot_count] = {};
    context->PSGetShaderResources(0, source_slot_count, views);
    bool is_changed = false;
    for (ID3D11ShaderResourceView *&view : views) {
        if (view == nullptr) {
            continue;
        }
        ID3D11ShaderResourceView *replacement = findSource(view);
        if (replacement != view) {
            replacement->AddRef();
            view->Release();
            view = replacement;
            is_changed = true;
        }
    }

    if (is_changed) {
        context->PSSetShaderResources(0, source_slot_count, views);
    }
    for (ID3D11ShaderResourceView *view : views) {
        if (view != nullptr) {
            view->Release();
        }
    }
}


// `createCopyShader` compiles and creates the copy shader on the device of `color`. It returns
// null on failure.
dlss::ComPtr<ID3D11PixelShader> createCopyShader(ID3D11Texture2D *color) {
    dlss::ComPtr<ID3D11Device> device;
    color->GetDevice(&device);
    dlss::ComPtr<ID3DBlob> code = shaders::compile(copy_source, "ps_5_0");
    dlss::ComPtr<ID3D11PixelShader> shader;
    bool is_created =
        code != nullptr && SUCCEEDED(device->CreatePixelShader(
                               code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader));
    if (!is_created) {
        core::writeLog("Could not create the copy shader; FXAA and SMAA stay on with DLSS.");
        return nullptr;
    }
    return shader;
}


// `copyBlurSource` copies the texture that the blur pass reads into its target before the
// draw, when both textures have the same size and format.
void copyBlurSource(ID3D11DeviceContext *context) {
    dlss::ComPtr<ID3D11ShaderResourceView> source_view;
    dlss::ComPtr<ID3D11RenderTargetView> target_view;
    context->PSGetShaderResources(0, 1, &source_view);
    context->OMGetRenderTargets(1, &target_view, nullptr);
    if (source_view == nullptr || target_view == nullptr) {
        return;
    }

    dlss::ComPtr<ID3D11Resource> source;
    dlss::ComPtr<ID3D11Resource> target;
    source_view->GetResource(&source);
    target_view->GetResource(&target);
    dlss::ComPtr<ID3D11Texture2D> source_texture;
    dlss::ComPtr<ID3D11Texture2D> target_texture;
    if (source == target || FAILED(source.As(&source_texture)) ||
        FAILED(target.As(&target_texture))) {
        return;
    }

    D3D11_TEXTURE2D_DESC SourceDescription;
    D3D11_TEXTURE2D_DESC TargetDescription;
    source_texture->GetDesc(&SourceDescription);
    target_texture->GetDesc(&TargetDescription);

    // The blur pass sometimes blends onto a target that holds the scene before color grading
    // (Luma, school hallway), which would shift the colors; the source holds the right content.
    bool is_copyable = SourceDescription.Width == TargetDescription.Width &&
                       SourceDescription.Height == TargetDescription.Height &&
                       SourceDescription.Format == TargetDescription.Format;
    if (is_copyable) {
        context->CopySubresourceRegion(target.Get(), 0, 0, 0, 0, source.Get(), 0, nullptr);
    }
}

}        // --------------------- END namespace ---------------------


// `beginFrame` prepares the post-processing of a frame with the scene color `color`, drawn at
// `RenderSize` and shown at `OutputSize`; it returns the merged scene texture, or null.
ID3D11Texture2D *beginFrame(ID3D11Texture2D *color,
                            DXGI_FORMAT color_format,
                            dlss::Size RenderSize,
                            dlss::Size OutputSize) {

    // The pool is emptied when a size or the scene format changes, because the replacement sizes
    // depend on them; the textures for the old settings are released.
    D3D11_TEXTURE2D_DESC Description;
    color->GetDesc(&Description);
    bool is_current = MergedColor.texture != nullptr && MergedColor.size == OutputSize &&
                      MergedColor.texture_format == Description.Format &&
                      MergedColor.view_format == color_format;
    if (!is_current || !(RenderSize == FrameRenderSize)) {
        Replacements.clear();
    }
    if (!is_current) {
        MergedColor = createMerged(color, Description, color_format, OutputSize);
        if (MergedColor.texture == nullptr) {
            return nullptr;
        }
    }

    // After a failed creation, the copy shader is not created again.
    if (CopyShader == nullptr && !HasCopyFailed) {
        CopyShader = createCopyShader(color);
        HasCopyFailed = CopyShader == nullptr;
    }

    SceneColor = color;
    FrameRenderSize = RenderSize;
    FrameOutputSize = OutputSize;
    return MergedColor.texture.Get();
}


// `onDraw` adjusts each post-process draw after DLSS: below 100% render scale, it moves the draw
// to output-size textures, and it replaces FXAA and SMAA; false means that the draw is skipped.
bool onDraw(ID3D11DeviceContext *context,
            dlss::ShaderRole role,
            dlss::SetViewportsFunction setViewports) {

    // The copy pass keeps its target. TODO: confirm why.
    if (!(FrameRenderSize == FrameOutputSize)) {
        replaceSources(context);
        if (role != dlss::ShaderRole::COPY) {
            replaceTarget(context, role, setViewports);
        }
    }

    switch (role) {
    case dlss::ShaderRole::FXAA:
    case dlss::ShaderRole::SMAA_BLEND:
        if (!HasCopyFailed) {
            context->PSSetShader(CopyShader.Get(), nullptr, 0);
        }
        return true;
    // The SMAA edge and weight passes only feed the blend pass, and are skipped when the copy
    // shader replaces it.
    case dlss::ShaderRole::SMAA_EDGES:
    case dlss::ShaderRole::SMAA_WEIGHTS:
        return HasCopyFailed;
    case dlss::ShaderRole::BLUR:
        copyBlurSource(context);
        return true;
    default:
        return true;
    }
}


// `endFrame` frees the replacements for the next frame and releases the game's scene color.
void endFrame() {
    for (Replacement &Pooled : Replacements) {
        Pooled.is_in_use = false;
    }
    Assignments.clear();
    SceneColor.Reset();
}

}        // --------------------- END namespace post_process ---------------------
