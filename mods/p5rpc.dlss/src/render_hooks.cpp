#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>
#include <span>
#include <string>

#include "core/hook.h"
#include "core/log.h"
#include "dlss.h"
#include "game.h"

namespace render {

namespace {

constexpr int shader_table_size = 64;              // tracked shaders, room for every known role
constexpr int pending_limit = 4;                   // split frames that wait for their execution
constexpr int discarded_limit = 16;                // buffers that one split frame can track
constexpr int scene_idle_frame_limit = 120;        // frames without a g-buffer, 2 s at 60 FPS
constexpr uint32_t crc_polynomial = 0xEDB88320;        // standard CRC-32 polynomial, bit-reversed

// Method indexes of the `ID3D11Device` and context vtables, in d3d11.h declaration order.
enum DeviceSlot {
    CREATE_PIXEL_SHADER = 15,
};

enum ContextSlot {
    PS_SET_SHADER = 9,
    DRAW_INDEXED = 12,
    DRAW = 13,
    MAP = 14,
    DRAW_INDEXED_INSTANCED = 20,
    DRAW_INSTANCED = 21,
    OM_SET_RENDER_TARGETS = 33,
    OM_SET_TARGETS_AND_UAVS = 34,
    RS_SET_VIEWPORTS = 44,
    EXECUTE_COMMAND_LIST = 58,
    FINISH_COMMAND_LIST = 114,
};

// Passes of a scene frame in drawing order; code compares phases with `<`.
enum class Phase {
    SHADOWS,
    REFLECTION,
    GBUFFER,
    LIGHTING,
    DEFERRED,
    POST,
};

// Remainder of each byte value for the zlib CRC-32, by which Luma identifies shaders.
constexpr std::array<uint32_t, 256> crc_table = [] {
    std::array<uint32_t, 256> table = {};
    for (uint32_t index = 0; index < 256; index++) {
        uint32_t value = index;
        for (int bit = 0; bit < 8; bit++) {
            bool is_low_bit_set = (value & 1) != 0;
            value >>= 1;
            if (is_low_bit_set) {
                value ^= crc_polynomial;
            }
        }
        table[index] = value;
    }
    return table;
}();

using Context = ID3D11DeviceContext;
using CreatePixelShaderFunction =
    HRESULT (*)(ID3D11Device *, const void *, SIZE_T, ID3D11ClassLinkage *, ID3D11PixelShader **);
using SetShaderFunction = void (*)(Context *,
                                   ID3D11PixelShader *,
                                   ID3D11ClassInstance *const *,
                                   UINT);
using DrawIndexedFunction = void (*)(Context *, UINT, UINT, INT);
using DrawFunction = void (*)(Context *, UINT, UINT);
using DrawIndexedInstancedFunction = void (*)(Context *, UINT, UINT, UINT, INT, UINT);
using DrawInstancedFunction = void (*)(Context *, UINT, UINT, UINT, UINT);
using MapFunction =
    HRESULT (*)(Context *, ID3D11Resource *, UINT, D3D11_MAP, UINT, D3D11_MAPPED_SUBRESOURCE *);
using SetTargetsFunction = void (*)(Context *,
                                    UINT,
                                    ID3D11RenderTargetView *const *,
                                    ID3D11DepthStencilView *);
using SetTargetsAndUavsFunction = void (*)(Context *,
                                           UINT,
                                           ID3D11RenderTargetView *const *,
                                           ID3D11DepthStencilView *,
                                           UINT,
                                           UINT,
                                           ID3D11UnorderedAccessView *const *,
                                           const UINT *);
using ExecuteFunction = void (*)(Context *, ID3D11CommandList *, BOOL);
using FinishFunction = HRESULT (*)(Context *, BOOL, ID3D11CommandList **);

// A recognized pixel shader, filled before `ShaderCount` grows, so that readers need no lock.
struct ShaderEntry {
    std::atomic<ID3D11PixelShader *> shader;
    std::atomic<dlss::ShaderRole> role;
};

// A frame split before its post-processing; the game executes only the `remainder` list.
struct PendingFrame {
    dlss::ComPtr<ID3D11CommandList> partial;
    dlss::ComPtr<ID3D11CommandList> remainder;
    dlss::FrameInputs inputs;
};

// State of the frame on the scene context; only the game's render thread uses it.
struct SceneFrame {
    Phase phase;
    bool is_upscaled;
    bool has_drawn_gbuffer;
    bool has_split;
    bool was_upscaled;            // the previous frame went through DLSS
    dlss::ShaderRole role;        // role of the bound pixel shader
    dlss::Size render_size;
    dlss::Size output_size;
    dlss::Size last_viewport;        // post-process viewport, next output size
    dlss::Jitter jitter;
    dlss::ComPtr<ID3D11Resource> depth;
    dlss::ComPtr<ID3D11Texture2D> motion;
    DXGI_FORMAT motion_format;
    dlss::ComPtr<ID3D11CommandList> partial;        // scene list that waits for `onFinish`
    dlss::FrameInputs inputs;
    ID3D11Resource *discarded[discarded_limit];        // buffers mapped since the split
    int discarded_count;
    uint32_t seen_presents;        // `PresentCount` when the frame began
    int idle_frame_count;
};

// Original game functions that the hooks replace; each one is null until its hook exists.
struct Originals {
    CreatePixelShaderFunction createPixelShader;
    SetShaderFunction setShader;
    DrawIndexedFunction drawIndexed;
    DrawFunction draw;
    DrawIndexedInstancedFunction drawIndexedInstanced;
    DrawInstancedFunction drawInstanced;
    MapFunction map;
    SetTargetsFunction setTargets;
    SetTargetsAndUavsFunction setTargetsAndUavs;
    dlss::SetViewportsFunction setViewports;
    ExecuteFunction execute;
    FinishFunction finish;
    game::PresentFrameFunction presentFrame;
};

constinit Originals Orig = {};
constinit ShaderEntry Shaders[shader_table_size];        // known-role shaders, in creation order

// Direct3D objects, never freed: their destructors could crash the game exit (NOTES.md, DLSS).
SceneFrame &Scene = *new SceneFrame();
std::array<PendingFrame, pending_limit> &Pending = *new std::array<PendingFrame, pending_limit>();

constinit std::atomic<int> ShaderCount = 0;
std::mutex ShaderMutex;

// The deferred context that records the g-buffer; a new present starts a frame at the next bind.
constinit std::atomic<Context *> SceneContext = nullptr;
constinit std::atomic<bool> IsEnabledNow = false;        // off until `mod::start` applies settings
// Counted by the present hook only, because it can run on another thread than the render thread.
constinit std::atomic<uint32_t> PresentCount = 0;
std::mutex PendingMutex;
constinit std::atomic<int> PendingCount = 0;        // entries of `Pending` in use, oldest first


// `computeCrc` returns the CRC-32 of `size` bytes at `data`.
uint32_t computeCrc(const void *data, size_t size) {
    const auto *bytes = static_cast<const uint8_t *>(data);
    uint32_t crc = 0xFFFFFFFF;
    for (size_t index = 0; index < size; index++) {
        crc = crc_table[(crc ^ bytes[index]) & 0xFF] ^ (crc >> 8);
    }
    return ~crc;
}


// `findRole` returns the role of a created shader. It runs on every shader bind of the scene
// context, without a lock.
dlss::ShaderRole findRole(ID3D11PixelShader *shader) {
    int count = ShaderCount.load(std::memory_order_acquire);
    for (int index = 0; index < count; index++) {
        if (Shaders[index].shader.load(std::memory_order_relaxed) == shader) {
            return Shaders[index].role.load(std::memory_order_relaxed);
        }
    }
    return dlss::ShaderRole::NONE;
}


// `recordShader` stores the role of a new shader in `Shaders`. Shaders without a known role
// get no entry and keep the table short.
void recordShader(ID3D11PixelShader *shader, dlss::ShaderRole role) {
    std::lock_guard lock(ShaderMutex);
    int count = ShaderCount.load(std::memory_order_relaxed);

    // A released shader's address could come back for another shader. The new shader then
    // replaces the role in the old entry, even with `NONE`.
    for (int index = 0; index < count; index++) {
        if (Shaders[index].shader.load(std::memory_order_relaxed) == shader) {
            Shaders[index].role.store(role, std::memory_order_relaxed);
            return;
        }
    }
    if (role == dlss::ShaderRole::NONE || count >= shader_table_size) {
        return;
    }

    // The entry is complete before the count includes it; otherwise, `findRole` could read a
    // half-written entry.
    Shaders[count].role.store(role, std::memory_order_relaxed);
    Shaders[count].shader.store(shader, std::memory_order_relaxed);
    ShaderCount.store(count + 1, std::memory_order_release);
}


// `onCreatePixelShader` hooks `ID3D11Device::CreatePixelShader` and records the role of each
// new shader, found by its bytecode.
HRESULT onCreatePixelShader(ID3D11Device *device,
                            const void *code,
                            SIZE_T size,
                            ID3D11ClassLinkage *linkage,
                            ID3D11PixelShader **shader) {

    HRESULT result = Orig.createPixelShader(device, code, size, linkage, shader);
    if (FAILED(result) || shader == nullptr) {
        return result;
    }

    // Shaders that the hooks do not track get the role `NONE`.
    uint32_t crc = computeCrc(code, size);
    dlss::ShaderRole role = dlss::ShaderRole::NONE;
    for (const game::KnownShader &Known : game::known_shaders) {
        if (Known.crc == crc) {
            role = Known.role;
        }
    }
    recordShader(*shader, role);
    return result;
}


// `pushPending` queues a split frame until the immediate context executes its remainder. The
// mutex guards the queue: the render thread fills it, and another thread could execute the lists.
void pushPending(PendingFrame &&Entry) {
    std::lock_guard lock(PendingMutex);
    int count = PendingCount.load(std::memory_order_relaxed);

    // A full queue holds at least one split frame that the game never executed. The oldest one
    // is dropped.
    if (count == pending_limit) {
        for (int index = 1; index < pending_limit; index++) {
            Pending[index - 1] = std::move(Pending[index]);
        }
        count--;
        core::writeLog("A split frame was never executed; it was dropped.");
    }
    Pending[count] = std::move(Entry);
    PendingCount.store(count + 1, std::memory_order_release);
}


// `takePending` removes the split frame with this remainder list from the queue and returns it
// in `Entry`. It returns `false` for a list that is not the remainder of a split frame.
bool takePending(ID3D11CommandList *remainder, PendingFrame *Entry) {
    std::lock_guard lock(PendingMutex);
    int count = PendingCount.load(std::memory_order_relaxed);
    for (int index = 0; index < count; index++) {
        if (Pending[index].remainder.Get() != remainder) {
            continue;
        }
        *Entry = std::move(Pending[index]);
        for (int next = index + 1; next < count; next++) {
            Pending[next - 1] = std::move(Pending[next]);
        }
        Pending[count - 1] = {};
        PendingCount.store(count - 1, std::memory_order_release);
        return true;
    }
    return false;
}


// `beginFrame` resets the frame state at the first target bind after a present. It reads the
// output size and the DLSS history state from the frame that just ended.
void beginFrame() {
    Scene.seen_presents = PresentCount.load(std::memory_order_relaxed);

    // The scene context is forgotten after `scene_idle_frame_limit` frames without a g-buffer, as
    // in menus or after the game replaced the context. The next g-buffer bind finds it again.
    Scene.idle_frame_count = Scene.phase < Phase::GBUFFER ? Scene.idle_frame_count + 1 : 0;
    if (Scene.idle_frame_count > scene_idle_frame_limit) {
        SceneContext.store(nullptr, std::memory_order_relaxed);
        Scene.idle_frame_count = 0;
    }

    // The last post-process viewport is taken as the output size, since the final passes draw
    // at that size. Without a previous upscaled frame, DLSS would have no valid history.
    if (Scene.last_viewport.width != 0 && Scene.last_viewport.height != 0) {
        Scene.output_size = Scene.last_viewport;
    }
    Scene.last_viewport = {};
    Scene.was_upscaled = Scene.is_upscaled && Scene.has_split;

    // The phases restart at `SHADOWS`, the first phase before the g-buffer bind.
    Scene.phase = Phase::SHADOWS;
    Scene.is_upscaled = false;
    Scene.has_drawn_gbuffer = false;
    Scene.has_split = false;
    Scene.discarded_count = 0;
    Scene.partial.Reset();
    Scene.inputs = {};
    Scene.depth.Reset();
    Scene.motion.Reset();

    // The camera jitter could still be active when the previous frame did not reach its
    // post-processing. The post-process replacement textures become free for this frame.
    camera::endScene();
    post_process::endFrame();
}


// `canUpscale` tells whether DLSS can run for this frame. The render size cannot exceed the
// output size in either direction, and the output size is unknown until the first frame ends.
bool canUpscale(dlss::Size RenderSize) {
    dlss::Size Output = Scene.output_size;
    bool is_allowed = IsEnabledNow.load(std::memory_order_relaxed) && !upscaler::isUnavailable();
    bool fits_output = Output.width != 0 && RenderSize.width <= Output.width &&
                       RenderSize.height <= Output.height;
    return is_allowed && fits_output;
}


// `beginGbuffer` starts the g-buffer pass: it stores the depth and motion textures for DLSS and
// decides whether the frame is upscaled, which sets the camera jitter and the texture bias.
void beginGbuffer(Context *context,
                  ID3D11Texture2D *motion,
                  const D3D11_TEXTURE2D_DESC &Desc,
                  ID3D11DepthStencilView *depth) {

    // A g-buffer bind on another context makes it the scene context. The bound shader role
    // came from the old context and is cleared.
    Scene.phase = Phase::GBUFFER;
    if (context != SceneContext.load(std::memory_order_relaxed)) {
        SceneContext.store(context, std::memory_order_relaxed);
        Scene.role = dlss::ShaderRole::NONE;
        core::writeLog("Scene context found at 0x%llX.", core::hex(context));
    }

    Scene.motion = motion;
    Scene.motion_format = Desc.Format;
    Scene.render_size = {Desc.Width, Desc.Height};
    depth->GetResource(&Scene.depth);
    Scene.is_upscaled = canUpscale(Scene.render_size);
    Scene.jitter =
        camera::beginGbuffer(context, Scene.is_upscaled, Scene.render_size, Scene.output_size);
    texture_bias::update(Scene.is_upscaled, Scene.render_size, Scene.output_size);
}


// `startScenePass` tells the g-buffer from planar reflections, as Luma does: its second target
// holds motion vectors (R10G10B10A2, or RGBA16F with RenoDX), where reflections bind RGBA8.
void startScenePass(Context *context,
                    ID3D11RenderTargetView *second_target,
                    ID3D11DepthStencilView *depth) {

    dlss::ComPtr<ID3D11Resource> resource;
    second_target->GetResource(&resource);
    dlss::ComPtr<ID3D11Texture2D> texture;
    if (FAILED(resource.As(&texture))) {
        return;
    }
    D3D11_TEXTURE2D_DESC Desc;
    texture->GetDesc(&Desc);

    bool is_motion = Desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM ||
                     Desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (!is_motion) {
        Scene.phase = Phase::REFLECTION;
        return;
    }
    beginGbuffer(context, texture.Get(), Desc, depth);
}


// `onTargetsBound` follows the target binds of the scene context, or of every context while
// none is known. It starts each frame and looks for the g-buffer bind.
void onTargetsBound(Context *context,
                    UINT count,
                    ID3D11RenderTargetView *const *targets,
                    ID3D11DepthStencilView *depth) {

    Context *scene = SceneContext.load(std::memory_order_relaxed);
    if (scene != nullptr && context != scene) {
        return;
    }
    if (Scene.seen_presents != PresentCount.load(std::memory_order_relaxed)) {
        beginFrame();
    }

    // Only the first g-buffer bind of a frame starts the g-buffer pass; otherwise, a later bind
    // of two targets and a depth target could restart it.
    bool has_target_count = count >= 2 && count != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL;
    bool has_two_targets =
        has_target_count && targets != nullptr && targets[0] != nullptr && targets[1] != nullptr;
    bool is_scene_bind = has_two_targets && depth != nullptr;
    if (Scene.phase <= Phase::REFLECTION && is_scene_bind) {
        startScenePass(context, targets[1], depth);
    }
}


// `onSetTargets` and `onSetTargetsAndUavs` hook the two `OMSetRenderTargets` methods.
void onSetTargets(Context *context,
                  UINT count,
                  ID3D11RenderTargetView *const *targets,
                  ID3D11DepthStencilView *depth) {

    Orig.setTargets(context, count, targets, depth);
    onTargetsBound(context, count, targets, depth);
}


void onSetTargetsAndUavs(Context *context,
                         UINT count,
                         ID3D11RenderTargetView *const *targets,
                         ID3D11DepthStencilView *depth,
                         UINT uav_start,
                         UINT uav_count,
                         ID3D11UnorderedAccessView *const *uavs,
                         const UINT *uav_counts) {

    Orig.setTargetsAndUavs(context, count, targets, depth, uav_start, uav_count, uavs, uav_counts);
    onTargetsBound(context, count, targets, depth);
}


// `onSetViewports` hooks `RSSetViewports` and keeps the size of the last post-process viewport.
// The next frame reads its output size from it.
void onSetViewports(Context *context, UINT count, const D3D11_VIEWPORT *Viewports) {
    Orig.setViewports(context, count, Viewports);
    bool has_viewport = count > 0 && Viewports != nullptr;
    bool is_scene = context == SceneContext.load(std::memory_order_relaxed);
    bool is_post_pass = is_scene && Scene.phase == Phase::POST;
    if (has_viewport && is_post_pass) {
        Scene.last_viewport = {
            .width = static_cast<uint32_t>(Viewports[0].Width),
            .height = static_cast<uint32_t>(Viewports[0].Height),
        };
    }
}


// `onSetShader` hooks `PSSetShader` and keeps the role of the pixel shader that the scene
// context binds.
void onSetShader(Context *context,
                 ID3D11PixelShader *shader,
                 ID3D11ClassInstance *const *instances,
                 UINT instance_count) {

    Orig.setShader(context, shader, instances, instance_count);
    if (context == SceneContext.load(std::memory_order_relaxed)) {
        Scene.role = findRole(shader);
    }
}


// `findSceneColor` returns the scene color and its view format. The bloom select pass reads
// the scene color from pixel shader slot 0.
bool findSceneColor(Context *context, dlss::ComPtr<ID3D11Texture2D> *color, DXGI_FORMAT *format) {
    dlss::ComPtr<ID3D11ShaderResourceView> view;
    context->PSGetShaderResources(0, 1, &view);
    if (view == nullptr) {
        return false;
    }
    dlss::ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    D3D11_SHADER_RESOURCE_VIEW_DESC Desc;
    view->GetDesc(&Desc);
    *format = Desc.Format;
    return SUCCEEDED(resource.As(color));
}


// `splitFrame` cuts the scene command list at the bloom select pass, as in Luma, because DLSS
// needs the scene before its post-processing and the game records both into one list.
void splitFrame(Context *context) {
    dlss::ComPtr<ID3D11Texture2D> color;
    DXGI_FORMAT color_format = DXGI_FORMAT_UNKNOWN;
    if (!findSceneColor(context, &color, &color_format)) {
        return;
    }
    ID3D11Texture2D *merged =
        post_process::beginFrame(color.Get(), color_format, Scene.render_size, Scene.output_size);
    if (merged == nullptr) {
        return;
    }

    // `TRUE` restores the deferred context state after the cut, because the game's next draws
    // use its bindings. The remainder runs after DLSS, on the immediate context.
    dlss::ComPtr<ID3D11CommandList> partial;
    if (FAILED(Orig.finish(context, TRUE, &partial))) {
        core::writeLog("Could not split the frame's command list.");
        return;
    }

    Scene.partial = partial;
    Scene.has_split = true;
    Scene.inputs = {
        .color = color,
        .color_format = color_format,
        .depth = Scene.depth,
        .motion = Scene.motion,
        .motion_format = Scene.motion_format,
        .merged = merged,
        .render_size = Scene.render_size,
        .output_size = Scene.output_size,
        .jitter = Scene.jitter,
        .is_reset = !Scene.was_upscaled,
    };
}


// `prepareDraw` moves the scene context through the frame phases and returns whether the draw
// runs: the first lighting draw ends the g-buffer, and bloom select starts the post-processing.
bool prepareDraw(Context *context) {
    // The four draw hooks below share this function, and only the scene context from its
    // g-buffer pass on can skip a draw.
    bool is_scene = context == SceneContext.load(std::memory_order_relaxed);
    if (!is_scene || Scene.phase < Phase::GBUFFER) {
        return true;
    }

    dlss::ShaderRole role = Scene.role;
    if (Scene.phase == Phase::GBUFFER && !Scene.has_drawn_gbuffer) {
        Scene.has_drawn_gbuffer = true;
        camera::onFirstGbufferDraw();
    }

    if (Scene.phase < Phase::POST) {
        if (role == dlss::ShaderRole::LIGHT) {
            camera::endGbuffer();
            Scene.phase = Phase::LIGHTING;
            return true;
        }
        if (Scene.phase == Phase::LIGHTING) {
            Scene.phase = Phase::DEFERRED;
            return true;
        }
        if (role != dlss::ShaderRole::BLOOM_SELECT) {
            return true;
        }
        Scene.phase = Phase::POST;
        camera::endScene();
        if (Scene.is_upscaled) {
            splitFrame(context);
        }
    }

    // After a split, the post-process passes draw at the output size, and `post_process::onDraw`
    // can skip or replace some of them.
    if (!Scene.has_split) {
        return true;
    }
    bool should_draw = post_process::onDraw(context, role, Orig.setViewports);
    return should_draw;
}


void onDrawIndexed(Context *context, UINT index_count, UINT first_index, INT base_vertex) {
    if (prepareDraw(context)) {
        Orig.drawIndexed(context, index_count, first_index, base_vertex);
    }
}


void onDraw(Context *context, UINT vertex_count, UINT first_vertex) {
    if (prepareDraw(context)) {
        Orig.draw(context, vertex_count, first_vertex);
    }
}


void onDrawIndexedInstanced(Context *context,
                            UINT index_count,
                            UINT instance_count,
                            UINT first_index,
                            INT base_vertex,
                            UINT first_instance) {

    if (prepareDraw(context)) {
        Orig.drawIndexedInstanced(context, index_count, instance_count, first_index, base_vertex,
                                  first_instance);
    }
}


void onDrawInstanced(Context *context,
                     UINT vertex_count,
                     UINT instance_count,
                     UINT first_vertex,
                     UINT first_instance) {

    if (prepareDraw(context)) {
        Orig.drawInstanced(context, vertex_count, instance_count, first_vertex, first_instance);
    }
}


// `onMap` turns the first map of each dynamic buffer in the remainder list into a DISCARD: a list
// must map with DISCARD before NO_OVERWRITE, and the remainder starts mid-list (Luma notes).
HRESULT onMap(Context *context,
              ID3D11Resource *resource,
              UINT subresource,
              D3D11_MAP type,
              UINT flags,
              D3D11_MAPPED_SUBRESOURCE *Mapped) {

    bool is_tracked = type == D3D11_MAP_WRITE_NO_OVERWRITE || type == D3D11_MAP_WRITE_DISCARD;
    bool is_scene = context == SceneContext.load(std::memory_order_relaxed);
    bool is_in_remainder = is_scene && Scene.has_split;

    // `Scene` is read only on the scene context, which only the render thread uses.
    if (is_tracked && is_in_remainder) {

        // `discarded` holds the buffers that the remainder list already mapped with DISCARD.
        std::span<ID3D11Resource *const> discarded(Scene.discarded, Scene.discarded_count);
        bool was_discarded = std::ranges::find(discarded, resource) != discarded.end();
        if (!was_discarded) {
            type = D3D11_MAP_WRITE_DISCARD;

            // Past `discarded_limit` buffers, every map of an untracked buffer becomes a
            // DISCARD. That stays valid, but the driver allocates new buffer memory more often.
            if (Scene.discarded_count < discarded_limit) {
                Scene.discarded[Scene.discarded_count] = resource;
                Scene.discarded_count++;
            }
        }
    }
    return Orig.map(context, resource, subresource, type, flags, Mapped);
}


// `onFinish` hooks `FinishCommandList`; for the scene list of a split frame, it queues the
// returned remainder with the partial list and the DLSS inputs.
HRESULT onFinish(Context *context, BOOL restore_state, ID3D11CommandList **list) {
    HRESULT result = Orig.finish(context, restore_state, list);
    bool is_scene = context == SceneContext.load(std::memory_order_relaxed);
    bool has_split_list = is_scene && Scene.partial != nullptr;
    if (FAILED(result) || !has_split_list || list == nullptr) {
        return result;
    }

    pushPending({
        .partial = std::move(Scene.partial),
        .remainder = *list,
        .inputs = std::move(Scene.inputs),
    });
    Scene.partial.Reset();
    return result;
}


// `onExecute` runs the partial list and DLSS before the remainder of a split frame, without
// restoring the immediate context state. TODO: confirm that the game never relies on it there.
void onExecute(Context *context, ID3D11CommandList *list, BOOL restore_state) {
    PendingFrame Entry;
    if (PendingCount.load(std::memory_order_acquire) != 0 && takePending(list, &Entry)) {
        Orig.execute(context, Entry.partial.Get(), FALSE);
        upscaler::upscale(context, Entry.inputs);
    }
    Orig.execute(context, list, restore_state);
}


// `onPresentFrame` hooks the game's present function and counts the presents.
uint8_t onPresentFrame(uint8_t *renderer, uint32_t flags) {
    PresentCount.fetch_add(1, std::memory_order_relaxed);
    return Orig.presentFrame(renderer, flags);
}


// `hookFunction` hooks the code at `target` with `detour`, and stores the address that calls
// the original code in `original`.
template <typename Function>
bool hookFunction(void *target, Function *detour, Function **original) {
    auto *code = static_cast<uint8_t *>(target);
    return core::createHook(code, detour, original) && core::enableHook(code);
}


// `createProbeDevice` creates a device from the System32 d3d11.dll, so that hooks land in the
// real functions and not in a wrapper such as ReShade, which calls them in the end.
bool createProbeDevice(ID3D11Device **device, ID3D11DeviceContext **immediate) {
    // Every Windows that runs P5R has a System32 d3d11.dll that exports
    // `D3D11CreateDevice`, so that the lookups need no checks.
    wchar_t folder[MAX_PATH];
    GetSystemDirectoryW(folder, MAX_PATH);
    std::wstring path = std::wstring(folder) + L"\\d3d11.dll";
    HMODULE Library = LoadLibraryW(path.c_str());
    FARPROC address = GetProcAddress(Library, "D3D11CreateDevice");
    auto create = reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(reinterpret_cast<void *>(address));

    HRESULT result = create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                            D3D11_SDK_VERSION, device, nullptr, immediate);
    bool is_created = SUCCEEDED(result);
    return is_created;
}


// `readVtable` returns the vtable of a COM object. The vtable pointer is the first field of
// every COM object.
void **readVtable(IUnknown *object) {
    return *reinterpret_cast<void ***>(object);
}

}        // --------------------- END namespace ---------------------


bool install(uint8_t *present_function) {
    // The probe device and its contexts only give the vtable addresses. The game's device uses
    // the same driver code, and the probe objects are released when `install` returns.
    dlss::ComPtr<ID3D11Device> device;
    dlss::ComPtr<ID3D11DeviceContext> immediate;
    dlss::ComPtr<ID3D11DeviceContext> deferred;
    if (!createProbeDevice(&device, &immediate) ||
        FAILED(device->CreateDeferredContext(0, &deferred))) {
        core::writeLog("Could not create a Direct3D 11 device; DLSS stays off.");
        return false;
    }

    void **device_vtable = readVtable(device.Get());
    void **immediate_vtable = readVtable(immediate.Get());
    void **deferred_vtable = readVtable(deferred.Get());

    // The deferred context hooks patch the function code, so they also cover the deferred
    // contexts that the game creates later.
    bool is_hooked =
        hookFunction(device_vtable[CREATE_PIXEL_SHADER], onCreatePixelShader,
                     &Orig.createPixelShader) &&
        hookFunction(deferred_vtable[PS_SET_SHADER], onSetShader, &Orig.setShader) &&
        hookFunction(deferred_vtable[DRAW_INDEXED], onDrawIndexed, &Orig.drawIndexed) &&
        hookFunction(deferred_vtable[DRAW], onDraw, &Orig.draw) &&
        hookFunction(deferred_vtable[DRAW_INDEXED_INSTANCED], onDrawIndexedInstanced,
                     &Orig.drawIndexedInstanced) &&
        hookFunction(deferred_vtable[DRAW_INSTANCED], onDrawInstanced, &Orig.drawInstanced) &&
        hookFunction(deferred_vtable[MAP], onMap, &Orig.map) &&
        hookFunction(deferred_vtable[OM_SET_RENDER_TARGETS], onSetTargets, &Orig.setTargets) &&
        hookFunction(deferred_vtable[OM_SET_TARGETS_AND_UAVS], onSetTargetsAndUavs,
                     &Orig.setTargetsAndUavs) &&
        hookFunction(deferred_vtable[RS_SET_VIEWPORTS], onSetViewports, &Orig.setViewports) &&
        hookFunction(deferred_vtable[FINISH_COMMAND_LIST], onFinish, &Orig.finish) &&
        hookFunction(immediate_vtable[EXECUTE_COMMAND_LIST], onExecute, &Orig.execute) &&
        hookFunction(present_function, onPresentFrame, &Orig.presentFrame);
    if (!is_hooked) {
        core::writeLog("Could not hook Direct3D 11; DLSS stays off.");
        return false;
    }

    // With shared draw functions, the draw hooks also run for the immediate context, and the
    // scene context test filters those calls out.
    bool is_shared = deferred_vtable[DRAW_INDEXED] == immediate_vtable[DRAW_INDEXED];
    core::writeLog("Direct3D 11 hooked (%s draw functions).",
                   is_shared ? "shared" : "separate deferred");
    return true;
}


void setEnabled(bool is_enabled) {
    IsEnabledNow = is_enabled;
}

}        // --------------------- END namespace render ---------------------
