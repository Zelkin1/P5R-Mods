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

namespace render {

namespace {

using dlss::ComPtr;
using dlss::FrameInputs;
using dlss::ShaderRole;
using dlss::Size;

// Method indexes in the `ID3D11Device` and `ID3D11DeviceContext` vtables. They follow the
// declaration order in d3d11.h, with the inherited methods first.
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

struct KnownShader {
    uint32_t crc;
    ShaderRole role;
};

// The game's pixel shaders that the hooks track, keyed by the CRC-32 of their bytecode. The
// values and roles come from Luma's Persona 5 Royal module.
const KnownShader KNOWN_SHADERS[] = {
    {0xD434C03A, ShaderRole::LIGHT},
    {0x5C4DD977, ShaderRole::LIGHT},
    {0xD51D54EF, ShaderRole::BLOOM_SELECT},
    {0xCD84F54A, ShaderRole::BLOOM_SELECT},
    {0x9E6F2CA4, ShaderRole::BLOOM_FILTER},
    {0x994E9696, ShaderRole::BLOOM_FILTER},
    {0x9F5D846E, ShaderRole::BLOOM_FILTER},
    {0x182FC62F, ShaderRole::BLOOM_FILTER},
    {0x329EB6C6, ShaderRole::BLOOM_FILTER},
    {0x67F7FD3B, ShaderRole::BLOOM_FILTER},
    {0x526CA67C, ShaderRole::BLOOM_FILTER},
    {0xB6E26AC7, ShaderRole::COPY},
    {0x1601D274, ShaderRole::BLUR},
    {0x9EE7A272, ShaderRole::FXAA},
    {0xBB722F0A, ShaderRole::SMAA_EDGES},
    {0x4016ED43, ShaderRole::SMAA_WEIGHTS},
    {0x960502CC, ShaderRole::SMAA_BLEND},
};

const int SHADER_TABLE_SIZE = 64;              // tracked shaders, room for every known role
const int PENDING_LIMIT = 4;                   // split frames that wait for their execution
const int DISCARDED_LIMIT = 16;                // buffers that one split frame can track
const int SCENE_IDLE_FRAME_LIMIT = 120;        // frames without a g-buffer, 2 s at 60 FPS
const uint32_t CRC_POLYNOMIAL = 0xEDB88320;    // standard CRC-32 polynomial, bit-reversed

// Remainder of each byte value for the zlib CRC-32, by which Luma identifies shaders.
constexpr std::array<uint32_t, 256> CRC_TABLE = [] {
    std::array<uint32_t, 256> table = {};
    for (uint32_t index = 0; index < 256; index++) {
        uint32_t value = index;
        for (int bit = 0; bit < 8; bit++) {
            bool is_low_bit_set = (value & 1) != 0;
            value >>= 1;
            if (is_low_bit_set) {
                value ^= CRC_POLYNOMIAL;
            }
        }
        table[index] = value;
    }
    return table;
}();

using Context = ID3D11DeviceContext;
using CreatePixelShaderFunction = HRESULT (*)(ID3D11Device*, const void*, SIZE_T,
                                              ID3D11ClassLinkage*, ID3D11PixelShader**);
using SetShaderFunction = void (*)(Context*, ID3D11PixelShader*, ID3D11ClassInstance* const*,
                                   UINT);
using DrawIndexedFunction = void (*)(Context*, UINT, UINT, INT);
using DrawFunction = void (*)(Context*, UINT, UINT);
using DrawIndexedInstancedFunction = void (*)(Context*, UINT, UINT, UINT, INT, UINT);
using DrawInstancedFunction = void (*)(Context*, UINT, UINT, UINT, UINT);
using MapFunction = HRESULT (*)(Context*, ID3D11Resource*, UINT, D3D11_MAP, UINT,
                                D3D11_MAPPED_SUBRESOURCE*);
using SetTargetsFunction = void (*)(Context*, UINT, ID3D11RenderTargetView* const*,
                                    ID3D11DepthStencilView*);
using SetTargetsAndUavsFunction = void (*)(Context*, UINT, ID3D11RenderTargetView* const*,
                                           ID3D11DepthStencilView*, UINT, UINT,
                                           ID3D11UnorderedAccessView* const*, const UINT*);
using ExecuteFunction = void (*)(Context*, ID3D11CommandList*, BOOL);
using FinishFunction = HRESULT (*)(Context*, BOOL, ID3D11CommandList**);
using PresentFrameFunction = uint8_t (*)(uint8_t* renderer, uint32_t flags);

// The render threads read the entries without a lock: `record_shader` fills an entry before it
// raises `shader_count`, and entries are never removed.
struct ShaderEntry {
    std::atomic<ID3D11PixelShader*> shader;
    std::atomic<ShaderRole> role;
};

// A split frame between `FinishCommandList` and its execution. `partial` holds the scene up to
// the post-processing, and `remainder` holds the rest; the game executes only `remainder`.
struct PendingFrame {
    ComPtr<ID3D11CommandList> partial;
    ComPtr<ID3D11CommandList> remainder;
    FrameInputs inputs;
};

// The state of the frame that the scene context records. The game's render thread records the
// scene context, and only that thread reads and writes these fields.
struct SceneFrame {
    Phase phase;
    bool is_upscaled;
    bool has_drawn_gbuffer;
    bool has_split;
    bool was_upscaled;                                 // the previous frame went through DLSS
    ShaderRole role;                                   // role of the bound pixel shader
    Size render_size;
    Size output_size;
    Size last_viewport;                                // post-process viewport, next output size
    dlss::Jitter jitter;
    ComPtr<ID3D11Resource> depth;
    ComPtr<ID3D11Texture2D> motion;
    DXGI_FORMAT motion_format;
    ComPtr<ID3D11CommandList> partial;                 // scene list that waits for `on_finish`
    FrameInputs inputs;
    ID3D11Resource* discarded[DISCARDED_LIMIT];        // buffers mapped since the split
    int discarded_count;
    uint32_t seen_presents;                            // `present_count` when the frame began
    int idle_frame_count;
};

CreatePixelShaderFunction original_create_pixel_shader = nullptr;
SetShaderFunction original_set_shader = nullptr;
DrawIndexedFunction original_draw_indexed = nullptr;
DrawFunction original_draw = nullptr;
DrawIndexedInstancedFunction original_draw_indexed_instanced = nullptr;
DrawInstancedFunction original_draw_instanced = nullptr;
MapFunction original_map = nullptr;
SetTargetsFunction original_set_targets = nullptr;
SetTargetsAndUavsFunction original_set_targets_and_uavs = nullptr;
dlss::SetViewportsFunction original_set_viewports = nullptr;
ExecuteFunction original_execute = nullptr;
FinishFunction original_finish = nullptr;
PresentFrameFunction original_present_frame = nullptr;

// Created shaders with a known role, in creation order, then unused entries.
ShaderEntry shader_table[SHADER_TABLE_SIZE];
std::atomic<int> shader_count = 0;
std::mutex shader_mutex;

// The scene context is the deferred context that records the g-buffer. The present hook only
// counts the game's presents, because it could run on another thread than the render thread.
// The first target bind after the count changes starts a new frame.
std::atomic<Context*> scene_context = nullptr;
// Off until `mod::start` applies the settings, so that no frame is upscaled before then.
std::atomic<bool> is_enabled_now = false;
std::atomic<uint32_t> present_count = 0;
std::mutex pending_mutex;
std::atomic<int> pending_count = 0;

// The Direct3D objects are never released. Their destructors would run while the game exits,
// after the driver may have shut down, and could crash the exit. The pending frames sit in
// split order, oldest first, in the first `pending_count` entries.
SceneFrame& frame = *new SceneFrame();
std::array<PendingFrame, PENDING_LIMIT>& pending = *new std::array<PendingFrame, PENDING_LIMIT>();


// `compute_crc` returns the CRC-32 of `size` bytes at `data`.
uint32_t compute_crc(const void* data, size_t size)
{
    const auto* bytes = static_cast<const uint8_t*>(data);
    uint32_t crc = 0xFFFFFFFF;
    for (size_t index = 0; index < size; index++) {
        crc = CRC_TABLE[(crc ^ bytes[index]) & 0xFF] ^ (crc >> 8);
    }
    return ~crc;
}


// `find_role` returns the role of a created shader. It runs on every shader bind of the scene
// context, without a lock.
ShaderRole find_role(ID3D11PixelShader* shader)
{
    int count = shader_count.load(std::memory_order_acquire);
    for (int index = 0; index < count; index++) {
        if (shader_table[index].shader.load(std::memory_order_relaxed) == shader) {
            return shader_table[index].role.load(std::memory_order_relaxed);
        }
    }
    return ShaderRole::NONE;
}


// `record_shader` stores the role of a new shader in `shader_table`. Shaders without a known role
// get no entry and keep the table short.
void record_shader(ID3D11PixelShader* shader, ShaderRole role)
{
    std::lock_guard lock(shader_mutex);
    int count = shader_count.load(std::memory_order_relaxed);

    // A released shader's address could come back for another shader. The new shader then
    // replaces the role in the old entry, even with `NONE`.
    for (int index = 0; index < count; index++) {
        if (shader_table[index].shader.load(std::memory_order_relaxed) == shader) {
            shader_table[index].role.store(role, std::memory_order_relaxed);
            return;
        }
    }
    if (role == ShaderRole::NONE || count >= SHADER_TABLE_SIZE) {
        return;
    }

    // The entry is complete before the count includes it; otherwise, `find_role` could read a
    // half-written entry.
    shader_table[count].role.store(role, std::memory_order_relaxed);
    shader_table[count].shader.store(shader, std::memory_order_relaxed);
    shader_count.store(count + 1, std::memory_order_release);
}


// `on_create_pixel_shader` hooks `ID3D11Device::CreatePixelShader` and records the role of each
// new shader, found by its bytecode.
HRESULT on_create_pixel_shader(ID3D11Device* device, const void* code, SIZE_T size,
                               ID3D11ClassLinkage* linkage, ID3D11PixelShader** shader)
{
    HRESULT result = original_create_pixel_shader(device, code, size, linkage, shader);
    if (FAILED(result) || shader == nullptr) {
        return result;
    }

    // Shaders that the hooks do not track get the role `NONE`.
    uint32_t crc = compute_crc(code, size);
    ShaderRole role = ShaderRole::NONE;
    for (const KnownShader& known : KNOWN_SHADERS) {
        if (known.crc == crc) {
            role = known.role;
        }
    }
    record_shader(*shader, role);
    return result;
}


// `push_pending` queues a split frame until the immediate context executes its remainder. The
// mutex guards the queue: the render thread fills it, and another thread could execute the lists.
void push_pending(PendingFrame&& entry)
{
    std::lock_guard lock(pending_mutex);
    int count = pending_count.load(std::memory_order_relaxed);

    // A full queue holds at least one split frame that the game never executed. The oldest one
    // is dropped.
    if (count == PENDING_LIMIT) {
        for (int index = 1; index < PENDING_LIMIT; index++) {
            pending[index - 1] = std::move(pending[index]);
        }
        count--;
        core::write_log("A split frame was never executed; it was dropped.");
    }
    pending[count] = std::move(entry);
    pending_count.store(count + 1, std::memory_order_release);
}


// `take_pending` removes the split frame with this remainder list from the queue and returns it
// in `entry`. It returns `false` for a list that is not the remainder of a split frame.
bool take_pending(ID3D11CommandList* remainder, PendingFrame* entry)
{
    std::lock_guard lock(pending_mutex);
    int count = pending_count.load(std::memory_order_relaxed);
    for (int index = 0; index < count; index++) {
        if (pending[index].remainder.Get() != remainder) {
            continue;
        }
        *entry = std::move(pending[index]);
        for (int next = index + 1; next < count; next++) {
            pending[next - 1] = std::move(pending[next]);
        }
        pending[count - 1] = {};
        pending_count.store(count - 1, std::memory_order_release);
        return true;
    }
    return false;
}


// `begin_frame` resets the frame state at the first target bind after a present. It reads the
// output size and the DLSS history state from the frame that just ended.
void begin_frame()
{
    frame.seen_presents = present_count.load(std::memory_order_relaxed);

    // The scene context is forgotten after `SCENE_IDLE_FRAME_LIMIT` frames without a g-buffer, as
    // in menus or after the game replaced the context. The next g-buffer bind finds it again.
    frame.idle_frame_count = frame.phase < Phase::GBUFFER ? frame.idle_frame_count + 1 : 0;
    if (frame.idle_frame_count > SCENE_IDLE_FRAME_LIMIT) {
        scene_context.store(nullptr, std::memory_order_relaxed);
        frame.idle_frame_count = 0;
    }

    // The last post-process viewport is taken as the output size, since the final passes draw
    // at that size. Without a previous upscaled frame, DLSS would have no valid history.
    if (frame.last_viewport.width != 0 && frame.last_viewport.height != 0) {
        frame.output_size = frame.last_viewport;
    }
    frame.last_viewport = {};
    frame.was_upscaled = frame.is_upscaled && frame.has_split;

    // The phases restart at `SHADOWS`, the first phase before the g-buffer bind.
    frame.phase = Phase::SHADOWS;
    frame.is_upscaled = false;
    frame.has_drawn_gbuffer = false;
    frame.has_split = false;
    frame.discarded_count = 0;
    frame.partial.Reset();
    frame.inputs = {};
    frame.depth.Reset();
    frame.motion.Reset();

    // The camera jitter could still be active when the previous frame did not reach its
    // post-processing. The post-process replacement textures become free for this frame.
    camera::end_scene();
    post_process::end_frame();
}


// `can_upscale` tells whether DLSS can run for this frame. The render size cannot exceed the
// output size in either direction, and the output size is unknown until the first frame ends.
bool can_upscale(Size render_size)
{
    Size output = frame.output_size;
    bool is_allowed = is_enabled_now.load(std::memory_order_relaxed) &&
                      !upscaler::is_unavailable();
    bool fits_output = output.width != 0 && render_size.width <= output.width &&
                       render_size.height <= output.height;
    return is_allowed && fits_output;
}


// `begin_gbuffer` starts the g-buffer pass of a frame. It keeps the depth and motion textures for
// DLSS and decides whether the frame is upscaled. That choice sets the camera jitter and the
// texture bias.
void begin_gbuffer(Context* context, ID3D11Texture2D* motion, const D3D11_TEXTURE2D_DESC& desc,
                   ID3D11DepthStencilView* depth)
{
    // A g-buffer bind on another context makes it the scene context. The bound shader role
    // came from the old context and is cleared.
    frame.phase = Phase::GBUFFER;
    if (context != scene_context.load(std::memory_order_relaxed)) {
        scene_context.store(context, std::memory_order_relaxed);
        frame.role = ShaderRole::NONE;
        core::write_log("Scene context found at 0x%llX.", core::hex(context));
    }

    frame.motion = motion;
    frame.motion_format = desc.Format;
    frame.render_size = {desc.Width, desc.Height};
    depth->GetResource(&frame.depth);
    frame.is_upscaled = can_upscale(frame.render_size);
    frame.jitter = camera::begin_gbuffer(context, frame.is_upscaled, frame.render_size,
                                         frame.output_size);
    texture_bias::update(frame.is_upscaled, frame.render_size, frame.output_size);
}


// `start_scene_pass` tells the g-buffer apart from the planar reflections. As in Luma, a bind
// of two color targets and a depth target is the g-buffer when the second target holds motion
// vectors (R10G10B10A2, or RGBA16F after RenoDX). Planar reflections bind an RGBA8 second target.
void start_scene_pass(Context* context, ID3D11RenderTargetView* second_target,
                      ID3D11DepthStencilView* depth)
{
    ComPtr<ID3D11Resource> resource;
    second_target->GetResource(&resource);
    ComPtr<ID3D11Texture2D> texture;
    if (FAILED(resource.As(&texture))) {
        return;
    }
    D3D11_TEXTURE2D_DESC desc;
    texture->GetDesc(&desc);

    bool is_motion = desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM ||
                     desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (!is_motion) {
        frame.phase = Phase::REFLECTION;
        return;
    }
    begin_gbuffer(context, texture.Get(), desc, depth);
}


// `on_targets_bound` follows the target binds of the scene context, or of every context while
// none is known. It starts each frame and looks for the g-buffer bind.
void on_targets_bound(Context* context, UINT count, ID3D11RenderTargetView* const* targets,
                      ID3D11DepthStencilView* depth)
{
    Context* scene = scene_context.load(std::memory_order_relaxed);
    if (scene != nullptr && context != scene) {
        return;
    }
    if (frame.seen_presents != present_count.load(std::memory_order_relaxed)) {
        begin_frame();
    }

    // Only the first g-buffer bind of a frame starts the g-buffer pass; otherwise, a later bind
    // of two targets and a depth target could restart it.
    bool has_target_count = count >= 2 && count != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL;
    bool has_two_targets = has_target_count && targets != nullptr && targets[0] != nullptr &&
                           targets[1] != nullptr;
    bool is_scene_bind = has_two_targets && depth != nullptr;
    if (frame.phase <= Phase::REFLECTION && is_scene_bind) {
        start_scene_pass(context, targets[1], depth);
    }
}


// `on_set_targets` and `on_set_targets_and_uavs` hook the two `OMSetRenderTargets` methods.
void on_set_targets(Context* context, UINT count, ID3D11RenderTargetView* const* targets,
                    ID3D11DepthStencilView* depth)
{
    original_set_targets(context, count, targets, depth);
    on_targets_bound(context, count, targets, depth);
}


void on_set_targets_and_uavs(Context* context, UINT count, ID3D11RenderTargetView* const* targets,
                             ID3D11DepthStencilView* depth, UINT uav_start, UINT uav_count,
                             ID3D11UnorderedAccessView* const* uavs, const UINT* uav_counts)
{
    original_set_targets_and_uavs(context, count, targets, depth, uav_start, uav_count, uavs,
                                  uav_counts);
    on_targets_bound(context, count, targets, depth);
}


// `on_set_viewports` hooks `RSSetViewports` and keeps the size of the last post-process viewport.
// The next frame reads its output size from it.
void on_set_viewports(Context* context, UINT count, const D3D11_VIEWPORT* viewports)
{
    original_set_viewports(context, count, viewports);
    bool has_viewport = count > 0 && viewports != nullptr;
    bool is_scene = context == scene_context.load(std::memory_order_relaxed);
    bool is_post_pass = is_scene && frame.phase == Phase::POST;
    if (has_viewport && is_post_pass) {
        frame.last_viewport = {
            .width = static_cast<uint32_t>(viewports[0].Width),
            .height = static_cast<uint32_t>(viewports[0].Height),
        };
    }
}


// `on_set_shader` hooks `PSSetShader` and keeps the role of the pixel shader that the scene
// context binds.
void on_set_shader(Context* context, ID3D11PixelShader* shader,
                   ID3D11ClassInstance* const* instances, UINT instance_count)
{
    original_set_shader(context, shader, instances, instance_count);
    if (context == scene_context.load(std::memory_order_relaxed)) {
        frame.role = find_role(shader);
    }
}


// `find_scene_color` returns the scene color and its view format. The bloom select pass reads
// the scene color from pixel shader slot 0.
bool find_scene_color(Context* context, ComPtr<ID3D11Texture2D>* color, DXGI_FORMAT* format)
{
    ComPtr<ID3D11ShaderResourceView> view;
    context->PSGetShaderResources(0, 1, &view);
    if (view == nullptr) {
        return false;
    }
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    D3D11_SHADER_RESOURCE_VIEW_DESC desc;
    view->GetDesc(&desc);
    *format = desc.Format;
    return SUCCEEDED(resource.As(color));
}


// `split_frame` cuts the scene command list before the post-processing. DLSS needs the scene
// before its post-processing, but the game records both into one command list. As in Luma, the
// cut comes at the bloom select pass, the first post-process pass.
void split_frame(Context* context)
{
    ComPtr<ID3D11Texture2D> color;
    DXGI_FORMAT color_format = DXGI_FORMAT_UNKNOWN;
    if (!find_scene_color(context, &color, &color_format)) {
        return;
    }
    ID3D11Texture2D* merged = post_process::begin_frame(color.Get(), color_format,
                                                        frame.render_size, frame.output_size);
    if (merged == nullptr) {
        return;
    }

    // The deferred context keeps its state across the cut; otherwise, the game's next draws
    // would lose the bindings that it set before the cut. The remainder runs after DLSS, on
    // the immediate context.
    ComPtr<ID3D11CommandList> partial;
    if (FAILED(original_finish(context, TRUE, &partial))) {
        core::write_log("Could not split the frame's command list.");
        return;
    }

    frame.partial = partial;
    frame.has_split = true;
    frame.inputs = {
        .color = color,
        .color_format = color_format,
        .depth = frame.depth,
        .motion = frame.motion,
        .motion_format = frame.motion_format,
        .merged = merged,
        .render_size = frame.render_size,
        .output_size = frame.output_size,
        .jitter = frame.jitter,
        .is_reset = !frame.was_upscaled,
    };
}


// `prepare_draw` moves the scene context through the frame phases at its draws, and returns
// whether the original draw should run. The first lighting draw ends the g-buffer pass, and
// the bloom select draw starts the post-processing and splits an upscaled frame.
bool prepare_draw(Context* context)
{
    // The four draw hooks below share this function, and only the scene context from its
    // g-buffer pass on can skip a draw.
    bool is_scene = context == scene_context.load(std::memory_order_relaxed);
    if (!is_scene || frame.phase < Phase::GBUFFER) {
        return true;
    }

    ShaderRole role = frame.role;
    if (frame.phase == Phase::GBUFFER && !frame.has_drawn_gbuffer) {
        frame.has_drawn_gbuffer = true;
        camera::on_first_gbuffer_draw();
    }

    if (frame.phase < Phase::POST) {
        if (role == ShaderRole::LIGHT) {
            camera::end_gbuffer();
            frame.phase = Phase::LIGHTING;
            return true;
        }
        if (frame.phase == Phase::LIGHTING) {
            frame.phase = Phase::DEFERRED;
            return true;
        }
        if (role != ShaderRole::BLOOM_SELECT) {
            return true;
        }
        frame.phase = Phase::POST;
        camera::end_scene();
        if (frame.is_upscaled) {
            split_frame(context);
        }
    }

    // After a split, the post-process passes draw at the output size, and `post_process::on_draw`
    // can skip or replace some of them.
    if (!frame.has_split) {
        return true;
    }
    bool should_draw = post_process::on_draw(context, role, original_set_viewports);
    return should_draw;
}


void on_draw_indexed(Context* context, UINT index_count, UINT first_index, INT base_vertex)
{
    if (prepare_draw(context)) {
        original_draw_indexed(context, index_count, first_index, base_vertex);
    }
}


void on_draw(Context* context, UINT vertex_count, UINT first_vertex)
{
    if (prepare_draw(context)) {
        original_draw(context, vertex_count, first_vertex);
    }
}


void on_draw_indexed_instanced(Context* context, UINT index_count, UINT instance_count,
                               UINT first_index, INT base_vertex, UINT first_instance)
{
    if (prepare_draw(context)) {
        original_draw_indexed_instanced(context, index_count, instance_count, first_index,
                                        base_vertex, first_instance);
    }
}


void on_draw_instanced(Context* context, UINT vertex_count, UINT instance_count,
                       UINT first_vertex, UINT first_instance)
{
    if (prepare_draw(context)) {
        original_draw_instanced(context, vertex_count, instance_count, first_vertex,
                                first_instance);
    }
}


// `on_map` hooks `Map` and turns the first map of each dynamic buffer in the remainder list into
// a DISCARD. A command list must map each dynamic buffer with DISCARD before any NO_OVERWRITE
// map. The game's list follows that rule, but the remainder starts in its middle, as Luma notes.
HRESULT on_map(Context* context, ID3D11Resource* resource, UINT subresource, D3D11_MAP type,
               UINT flags, D3D11_MAPPED_SUBRESOURCE* mapped)
{
    bool is_tracked = type == D3D11_MAP_WRITE_NO_OVERWRITE || type == D3D11_MAP_WRITE_DISCARD;
    bool is_scene = context == scene_context.load(std::memory_order_relaxed);
    bool is_in_remainder = is_scene && frame.has_split;

    // `frame` is read only on the scene context, which only the render thread uses.
    if (is_tracked && is_in_remainder) {

        // `discarded` holds the buffers that the remainder list already mapped with DISCARD.
        std::span<ID3D11Resource* const> discarded(frame.discarded, frame.discarded_count);
        bool was_discarded = std::ranges::find(discarded, resource) != discarded.end();
        if (!was_discarded) {
            type = D3D11_MAP_WRITE_DISCARD;

            // Past `DISCARDED_LIMIT` buffers, every map of an untracked buffer becomes a
            // DISCARD. That stays valid, but the driver allocates new buffer memory more often.
            if (frame.discarded_count < DISCARDED_LIMIT) {
                frame.discarded[frame.discarded_count] = resource;
                frame.discarded_count++;
            }
        }
    }
    return original_map(context, resource, subresource, type, flags, mapped);
}


// `on_finish` hooks `FinishCommandList`. When the game finishes the scene list of a split frame,
// the list it gets is the remainder; `on_finish` queues it with the partial list and the DLSS
// inputs.
HRESULT on_finish(Context* context, BOOL restore_state, ID3D11CommandList** list)
{
    HRESULT result = original_finish(context, restore_state, list);
    bool is_scene = context == scene_context.load(std::memory_order_relaxed);
    bool has_split_list = is_scene && frame.partial != nullptr;
    if (FAILED(result) || !has_split_list || list == nullptr) {
        return result;
    }

    push_pending({
        .partial = std::move(frame.partial),
        .remainder = *list,
        .inputs = std::move(frame.inputs),
    });
    frame.partial.Reset();
    return result;
}


// `on_execute` hooks `ExecuteCommandList` on the immediate context. Before the remainder of a
// split frame, it executes the partial list and runs DLSS. The partial list runs without
// restoring the immediate context state. TODO: confirm that the game never relies on it there.
void on_execute(Context* context, ID3D11CommandList* list, BOOL restore_state)
{
    PendingFrame entry;
    if (pending_count.load(std::memory_order_acquire) != 0 && take_pending(list, &entry)) {
        original_execute(context, entry.partial.Get(), FALSE);
        upscaler::upscale(context, entry.inputs);
    }
    original_execute(context, list, restore_state);
}


// `on_present_frame` hooks the game's present function and counts the presents.
uint8_t on_present_frame(uint8_t* renderer, uint32_t flags)
{
    present_count.fetch_add(1, std::memory_order_relaxed);
    return original_present_frame(renderer, flags);
}


// `hook_function` hooks the code at `target` with `detour`, and stores the address that calls
// the original code in `original`.
template <typename Function>
bool hook_function(void* target, Function* detour, Function** original)
{
    auto* code = static_cast<uint8_t*>(target);
    return core::create_hook(code, detour, original) && core::enable_hook(code);
}


// `create_probe_device` creates a device from the system d3d11.dll, loaded by its full path. A
// d3d11.dll wrapper in the game folder, such as ReShade, would otherwise hand out its own device.
// The hooks must land in the real functions, because every wrapper calls them in the end.
bool create_probe_device(ID3D11Device** device, ID3D11DeviceContext** immediate)
{
    // Every Windows that runs P5R has a System32 d3d11.dll that exports
    // `D3D11CreateDevice`, so that the lookups need no checks.
    wchar_t folder[MAX_PATH];
    GetSystemDirectoryW(folder, MAX_PATH);
    std::wstring path = std::wstring(folder) + L"\\d3d11.dll";
    HMODULE library = LoadLibraryW(path.c_str());
    FARPROC address = GetProcAddress(library, "D3D11CreateDevice");
    auto create = reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(reinterpret_cast<void*>(address));

    HRESULT result = create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                            D3D11_SDK_VERSION, device, nullptr, immediate);
    bool is_created = SUCCEEDED(result);
    return is_created;
}


// `read_vtable` returns the vtable of a COM object. The vtable pointer is the first field of
// every COM object.
void** read_vtable(IUnknown* object)
{
    return *reinterpret_cast<void***>(object);
}

}


bool install(uint8_t* present_function)
{
    // The probe device and its contexts only give the vtable addresses. The game's device uses
    // the same driver code, and the probe objects are released when `install` returns.
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> immediate;
    ComPtr<ID3D11DeviceContext> deferred;
    if (!create_probe_device(&device, &immediate) ||
        FAILED(device->CreateDeferredContext(0, &deferred))) {
        core::write_log("Could not create a Direct3D 11 device; DLSS stays off.");
        return false;
    }

    void** device_vtable = read_vtable(device.Get());
    void** immediate_vtable = read_vtable(immediate.Get());
    void** deferred_vtable = read_vtable(deferred.Get());

    // The deferred context hooks patch the function code, so they also cover the deferred
    // contexts that the game creates later.
    bool is_hooked =
        hook_function(device_vtable[CREATE_PIXEL_SHADER], on_create_pixel_shader,
                      &original_create_pixel_shader) &&
        hook_function(deferred_vtable[PS_SET_SHADER], on_set_shader, &original_set_shader) &&
        hook_function(deferred_vtable[DRAW_INDEXED], on_draw_indexed, &original_draw_indexed) &&
        hook_function(deferred_vtable[DRAW], on_draw, &original_draw) &&
        hook_function(deferred_vtable[DRAW_INDEXED_INSTANCED], on_draw_indexed_instanced,
                      &original_draw_indexed_instanced) &&
        hook_function(deferred_vtable[DRAW_INSTANCED], on_draw_instanced,
                      &original_draw_instanced) &&
        hook_function(deferred_vtable[MAP], on_map, &original_map) &&
        hook_function(deferred_vtable[OM_SET_RENDER_TARGETS], on_set_targets,
                      &original_set_targets) &&
        hook_function(deferred_vtable[OM_SET_TARGETS_AND_UAVS], on_set_targets_and_uavs,
                      &original_set_targets_and_uavs) &&
        hook_function(deferred_vtable[RS_SET_VIEWPORTS], on_set_viewports,
                      &original_set_viewports) &&
        hook_function(deferred_vtable[FINISH_COMMAND_LIST], on_finish, &original_finish) &&
        hook_function(immediate_vtable[EXECUTE_COMMAND_LIST], on_execute, &original_execute) &&
        hook_function(present_function, on_present_frame, &original_present_frame);
    if (!is_hooked) {
        core::write_log("Could not hook Direct3D 11; DLSS stays off.");
        return false;
    }

    // With shared draw functions, the draw hooks also run for the immediate context, and the
    // scene context test filters those calls out.
    bool is_shared = deferred_vtable[DRAW_INDEXED] == immediate_vtable[DRAW_INDEXED];
    core::write_log("Direct3D 11 hooked (%s draw functions).",
                    is_shared ? "shared" : "separate deferred");
    return true;
}


void set_enabled(bool is_enabled)
{
    is_enabled_now = is_enabled;
}

}
