#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <utility>

#include "core/hook.h"
#include "core/image.h"
#include "core/log.h"
#include "dlss.h"

// Camera jitter for DLSS. A hook on the engine's constant upload adds the sub-pixel jitter to the
// scene's view-projection constants, and fixes the previous transforms of objects attached to
// bones. Engine addresses and layouts are in reverse-engineering.md.

namespace camera {

namespace {

using dlss::Jitter;
using dlss::Size;

// The engine's constant upload (0x1402B55C0), found by its first 44 bytes. It compares `data`
// with the engine's CPU copy of the slot, and uploads and binds the slot only on a change.
const char* const UPLOAD_PATTERN =
    "48 89 5C 24 10 4C 89 4C 24 20 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 30 48 8B 41 18 "
    "44 8B A4 24 90 00 00 00 48 8D 58 30 48 63 EA";

// Upload arguments for the vertex constants that the mod changes. A register holds one float4,
// and an engine constant buffer holds at most 0x1C00 bytes.
const int VERTEX_STAGE = 0;
const int TRANSFORM_SLOT = 1;
const int VIEW_PROJECTION_SLOT = 2;
const uint32_t REGISTER_BYTES = 16;
const uint32_t MAX_REGISTERS = 0x1C00 / REGISTER_BYTES;

// The upload's `renderer + 0x18` points to the device state, and the device state holds the
// engine's context pointer at offset 0x10.
const int DEVICE_STATE_OFFSET = 0x18;
const int ENGINE_CONTEXT_OFFSET = 0x10;

// Jitter phases at native resolution, and the Halton bases of the x and y jitter.
const int BASE_JITTER_PHASES = 8;
const uint32_t HALTON_X_BASE = 2;
const uint32_t HALTON_Y_BASE = 3;

// The transform tables use open addressing with linear probing. They take no new keys past 3/4
// load; otherwise, probes would grow long, and a full table would make `find_slot` loop forever.
const int TABLE_SIZE = 4096;
const int TABLE_LOAD_LIMIT = TABLE_SIZE * 3 / 4;

// Mixing constants for `hash_matrix`: the first multiplier of the MurmurHash3 finalizer, and the
// 64-bit golden ratio as the seed.
const uint64_t HASH_MULTIPLIER = 0xFF51AFD7ED558CCD;
const uint64_t HASH_SEED = 0x9E3779B97F4A7C15;

// An arbitrary GUID for the private-data mark on the scene context. Wrapped contexts (such as
// ReShade's) forward private data to the real context, and the mark then identifies the scene
// context through either pointer.
const GUID SCENE_CONTEXT_GUID = {
    0x6d1c2a4e, 0x93b7, 0x4f20, {0x8a, 0x5e, 0x1f, 0x3c, 0x77, 0x0b, 0xd2, 0x41}};

// A 4x4 matrix, indexed `m[row][column]`. The engine stores its matrices transposed.
struct Matrix {
    float m[4][4];
};

// The vertex constants at slot 2 (`GFD_VSCONST_VIEWPROJ` in Luma), 208 bytes.
struct ViewProjection {
    Matrix view_projection;
    Matrix view;
    float eye_position[4];
    Matrix previous_view_projection;
};

// The vertex constants at slot 1 (`GFD_VSCONST_TRANSFORM` in Luma). For objects attached to
// bones, the engine fills `previous_local_to_world` with the transform of the next frame.
struct Transform {
    Matrix local_to_world;
    Matrix previous_local_to_world;
};

// A hash table from the hash of a predicted transform to the current transform uploaded with it.
// A key of 0 marks an empty bucket.
struct TransformTable {
    uint64_t keys[TABLE_SIZE];
    Matrix values[TABLE_SIZE];
    int count;
};

// A copy of the constants of one upload. TODO: confirm why `data` needs 16-byte alignment.
struct Upload {
    uint8_t* renderer;
    uint32_t register_count;
    alignas(16) uint8_t data[MAX_REGISTERS * REGISTER_BYTES];
};

using UploadFunction = uint64_t (*)(uint8_t* renderer, int stage, int slot, const void* data,
                                    uint32_t register_count);

UploadFunction original_upload = nullptr;

// The context that `begin_gbuffer` received, and the last engine context pointers that
// `is_scene_renderer` found to be the scene context or another context.
std::atomic<ID3D11DeviceContext*> scene_context = nullptr;
std::atomic<void*> scene_engine_context = nullptr;
std::atomic<void*> other_engine_context = nullptr;
std::atomic<bool> is_motion_fix_on = true;

// Scene state, set by `begin_gbuffer` and the end functions.
bool is_jitter_active = false;       // the scene is upscaled, and slot 2 uploads get the jitter
bool is_in_gbuffer_pass = false;     // the g-buffer pass is being recorded
bool has_jittered_upload = false;    // slot 2 got jittered constants in this scene
bool is_upload_jittered = false;     // the last slot 2 upload was jittered
Jitter jitter = {};                  // in pixels
Size motion_size = {};               // render size of the motion vectors
uint32_t frame_index = 0;            // counts the upscaled frames, for the jitter sequence
uint64_t identity_hash = 0;          // hash of the identity matrix, set by `install`

// `latest_view_projection` keeps the last slot 2 constants for `on_first_gbuffer_draw`. The other
// two hold the changed constants that the hook passes to the engine.
Upload latest_view_projection = {};
Upload jittered_upload = {};
Upload fixed_upload = {};

// The transforms stored in the g-buffer pass of this frame and of the previous frame.
TransformTable tables[2] = {};
TransformTable* current_transforms = &tables[0];
TransformTable* previous_transforms = &tables[1];


// `multiply` returns the matrix product `left * right`.
Matrix multiply(const Matrix& left, const Matrix& right)
{
    Matrix result = {};
    for (int row = 0; row < 4; row++) {
        for (int column = 0; column < 4; column++) {
            float sum = 0;
            for (int k = 0; k < 4; k++) {
                sum += left.m[row][k] * right.m[k][column];
            }
            result.m[row][column] = sum;
        }
    }
    return result;
}


// `transpose` returns the transpose of `matrix`.
Matrix transpose(const Matrix& matrix)
{
    Matrix result;
    for (int row = 0; row < 4; row++) {
        for (int column = 0; column < 4; column++) {
            result.m[row][column] = matrix.m[column][row];
        }
    }
    return result;
}


// `invert` returns the inverse of `matrix`, by Gauss-Jordan elimination with partial pivoting.
// It works in double precision: the view matrices hold world positions of several thousand
// units, and float elimination would lose the sub-pixel jitter.
Matrix invert(const Matrix& matrix)
{
    // The augmented matrix: `matrix` in columns 0-3 and the identity in columns 4-7. The
    // elimination turns the left half into the identity, and the right half into the inverse.
    double work[4][8];
    for (int row = 0; row < 4; row++) {
        for (int column = 0; column < 4; column++) {
            work[row][column] = matrix.m[row][column];
            work[row][column + 4] = row == column ? 1.0 : 0.0;
        }
    }

    for (int pivot = 0; pivot < 4; pivot++) {
        // Swap up the row with the largest value in the pivot column; a small pivot would
        // amplify rounding errors.
        int best_row = pivot;
        for (int row = pivot + 1; row < 4; row++) {
            if (std::fabs(work[row][pivot]) > std::fabs(work[best_row][pivot])) {
                best_row = row;
            }
        }
        std::swap(work[pivot], work[best_row]);

        // Scale the pivot row to a pivot of 1, and clear the pivot column in the other rows.
        double scale = 1.0 / work[pivot][pivot];
        for (double& value : work[pivot]) {
            value *= scale;
        }
        for (int row = 0; row < 4; row++) {
            if (row == pivot) {
                continue;
            }
            double factor = work[row][pivot];
            for (int column = 0; column < 8; column++) {
                work[row][column] -= factor * work[pivot][column];
            }
        }
    }

    Matrix result;
    for (int row = 0; row < 4; row++) {
        for (int column = 0; column < 4; column++) {
            result.m[row][column] = static_cast<float>(work[row][column + 4]);
        }
    }
    return result;
}


// `add_jitter` adds the jitter of this frame to the projection in `constants`, as Luma does. The
// previous view-projection gets the same offset; the motion vectors then hold no jitter, and
// the upscaler does not flag them to DLSS as jittered.
void add_jitter(ViewProjection* constants)
{
    // Split `view_projection = view * projection`, and recover the previous view from the
    // previous view-projection.
    Matrix view = transpose(constants->view);
    Matrix projection = multiply(invert(view), transpose(constants->view_projection));
    Matrix previous_view = multiply(transpose(constants->previous_view_projection),
                                    invert(projection));

    // Row 2 multiplies the view depth. After the divide by `w`, its offsets shift every point by
    // the same distance. NDC spans 2 across the render size, and one pixel is `2 / width`.
    // The signs follow Luma.
    projection.m[2][0] -= 2.0f * jitter.x / motion_size.width;
    projection.m[2][1] += 2.0f * jitter.y / motion_size.height;
    constants->view_projection = transpose(multiply(view, projection));
    constants->previous_view_projection = transpose(multiply(previous_view, projection));
}


// `compute_halton` returns element `index` of the Halton sequence in `base`, a value in [0, 1). It
// mirrors the digits of `index` in that base behind the radix point.
float compute_halton(uint32_t index, uint32_t base)
{
    float result = 0;
    float fraction = 1;
    while (index > 0) {
        fraction /= base;
        result += fraction * (index % base);
        index /= base;
    }
    return result;
}


// `hash_matrix` hashes the 64 bytes of `matrix` as 8 words. It never returns 0: the transform
// tables use 0 for empty slots.
uint64_t hash_matrix(const Matrix& matrix)
{
    uint64_t words[8];
    memcpy(words, &matrix, sizeof words);
    uint64_t hash = HASH_SEED;
    for (uint64_t word : words) {
        hash = (hash ^ word) * HASH_MULTIPLIER;
        hash ^= hash >> 32;
    }
    return hash != 0 ? hash : 1;
}


// `find_bucket` returns the bucket index of `key` in `table`, or the empty bucket where it would
// go. It probes forward from bucket `key % TABLE_SIZE`.
int find_bucket(const TransformTable& table, uint64_t key)
{
    int index = static_cast<int>(key % TABLE_SIZE);
    while (table.keys[index] != 0 && table.keys[index] != key) {
        index = (index + 1) % TABLE_SIZE;
    }
    return index;
}


// `store_transform` stores `value` under `key` in `table`, and replaces any value stored under
// the same key. A table at `TABLE_LOAD_LIMIT` drops the value.
void store_transform(TransformTable* table, uint64_t key, const Matrix& value)
{
    if (table->count >= TABLE_LOAD_LIMIT) {
        return;
    }
    int index = find_bucket(*table, key);
    if (table->keys[index] == 0) {
        table->keys[index] = key;
        table->count++;
    }
    table->values[index] = value;
}


// `find_transform` returns the matrix stored under `key` in `table`, or `nullptr` when there is
// none.
const Matrix* find_transform(const TransformTable& table, uint64_t key)
{
    int index = find_bucket(table, key);
    return table.keys[index] == key ? &table.values[index] : nullptr;
}


// `read_engine_context` reads the engine's `ID3D11DeviceContext*` for `renderer` through its device
// state. With ReShade, the pointer is ReShade's wrapper, not the context that d3d11.dll sees.
void* read_engine_context(uint8_t* renderer)
{
    uint8_t* device_state = core::read_at<uint8_t*>(renderer, DEVICE_STATE_OFFSET);
    return core::read_at<void*>(device_state, ENGINE_CONTEXT_OFFSET);
}


// `is_scene_renderer` tells whether `renderer` records into the scene context. The engine's
// pointer may be a wrapper, and is matched by the private-data mark. The last scene and other
// pointers are cached; otherwise, each upload would query the private data.
bool is_scene_renderer(uint8_t* renderer)
{
    // A null engine pointer would match the scene cache after `mark_scene_context` clears it.
    void* engine_context = read_engine_context(renderer);
    if (engine_context == scene_engine_context.load(std::memory_order_relaxed)) {
        return engine_context != nullptr;
    }
    ID3D11DeviceContext* scene = scene_context.load(std::memory_order_relaxed);
    if (scene == nullptr ||
        engine_context == other_engine_context.load(std::memory_order_relaxed)) {
        return false;
    }

    // Read the mark through the engine's pointer, and cache the result.
    ID3D11DeviceContext* marked = nullptr;
    UINT mark_bytes = sizeof marked;
    auto* context = static_cast<ID3D11DeviceContext*>(engine_context);
    bool is_scene =
        SUCCEEDED(context->GetPrivateData(SCENE_CONTEXT_GUID, &mark_bytes, &marked)) &&
        marked == scene;
    std::atomic<void*>& cache = is_scene ? scene_engine_context : other_engine_context;
    cache.store(engine_context, std::memory_order_relaxed);
    return is_scene;
}


// `count_data_bytes` returns the byte count of `register_count` registers, capped at the size of
// `Upload::data`.
uint32_t count_data_bytes(uint32_t register_count)
{
    return std::min(register_count, MAX_REGISTERS) * REGISTER_BYTES;
}


// `upload_view_projection` uploads the view-projection constants at slot 2, with the jitter
// added while `is_jitter_active` is set. It keeps a copy of the last constants for
// `on_first_gbuffer_draw`.
uint64_t upload_view_projection(uint8_t* renderer, const void* data, uint32_t register_count)
{
    // `on_first_gbuffer_draw` passes the stored copy itself, and a copy onto itself would be an
    // overlapping `memcpy`.
    uint32_t byte_count = count_data_bytes(register_count);
    if (data != latest_view_projection.data) {
        latest_view_projection.renderer = renderer;
        latest_view_projection.register_count = register_count;
        memcpy(latest_view_projection.data, data, byte_count);
    }

    // A smaller upload would not hold all of `ViewProjection`.
    bool is_jittered = is_jitter_active && byte_count >= sizeof(ViewProjection);
    is_upload_jittered = is_jittered;
    if (!is_jittered) {
        return original_upload(renderer, VERTEX_STAGE, VIEW_PROJECTION_SLOT, data,
                               register_count);
    }

    memcpy(jittered_upload.data, data, byte_count);
    add_jitter(reinterpret_cast<ViewProjection*>(jittered_upload.data));
    has_jittered_upload = true;
    return original_upload(renderer, VERTEX_STAGE, VIEW_PROJECTION_SLOT, jittered_upload.data,
                           register_count);
}


// `upload_transform` fixes the previous transform of objects attached to bones, as Luma does.
// Their real previous transform was current in the previous frame, and that frame stored it
// under the hash of the transform it predicted for this frame.
uint64_t upload_transform(uint8_t* renderer, const void* data, uint32_t register_count)
{
    // Identity transforms pass unchanged. Many objects share them, and the lookup would give
    // them the transform of any object that predicted the identity.
    const auto* transform = static_cast<const Transform*>(data);
    uint64_t current_hash = hash_matrix(transform->local_to_world);
    if (current_hash == identity_hash) {
        return original_upload(renderer, VERTEX_STAGE, TRANSFORM_SLOT, data, register_count);
    }

    // Store this transform for the next frame, and look up the one that it replaces. Without a
    // stored entry, no object in the previous frame predicted this transform. A transform equal
    // to its prediction also passes unchanged. TODO: confirm why.
    uint64_t predicted_hash = hash_matrix(transform->previous_local_to_world);
    store_transform(current_transforms, predicted_hash, transform->local_to_world);
    const Matrix* previous = find_transform(*previous_transforms, current_hash);
    if (current_hash == predicted_hash || previous == nullptr) {
        return original_upload(renderer, VERTEX_STAGE, TRANSFORM_SLOT, data, register_count);
    }

    memcpy(fixed_upload.data, data, count_data_bytes(register_count));
    reinterpret_cast<Transform*>(fixed_upload.data)->previous_local_to_world = *previous;
    return original_upload(renderer, VERTEX_STAGE, TRANSFORM_SLOT, fixed_upload.data,
                           register_count);
}


// `on_upload` replaces the engine's constant upload. It changes only the vertex constants at
// slots 1 and 2 that the scene context records, and passes every other upload unchanged.
uint64_t on_upload(uint8_t* renderer, int stage, int slot, const void* data,
                   uint32_t register_count)
{
    bool is_camera_slot = slot == VIEW_PROJECTION_SLOT || slot == TRANSFORM_SLOT;
    if (stage != VERTEX_STAGE || !is_camera_slot || !is_scene_renderer(renderer)) {
        return original_upload(renderer, stage, slot, data, register_count);
    }

    if (slot == VIEW_PROJECTION_SLOT) {
        return upload_view_projection(renderer, data, register_count);
    }

    // Only the g-buffer pass writes motion vectors, and only an upscaled frame uses them.
    bool is_motion_pass = is_in_gbuffer_pass && is_jitter_active;
    bool has_transform = register_count * REGISTER_BYTES >= sizeof(Transform);
    bool is_transform_fixed = is_motion_pass && has_transform &&
                              is_motion_fix_on.load(std::memory_order_relaxed);
    if (!is_transform_fixed) {
        return original_upload(renderer, stage, slot, data, register_count);
    }
    return upload_transform(renderer, data, register_count);
}


// `mark_scene_context` stores the `context` pointer as private data on it, and clears the engine
// pointer caches when the scene context changes.
void mark_scene_context(ID3D11DeviceContext* context)
{
    if (context == scene_context.load(std::memory_order_relaxed)) {
        return;
    }
    context->SetPrivateData(SCENE_CONTEXT_GUID, sizeof context, &context);
    scene_context.store(context, std::memory_order_relaxed);
    scene_engine_context.store(nullptr, std::memory_order_relaxed);
    other_engine_context.store(nullptr, std::memory_order_relaxed);
}


// `swap_transform_tables` turns the transforms of this frame into the previous ones, and empties
// the other table for the new frame.
void swap_transform_tables()
{
    // Clearing the keys is enough: `find_transform` reads a value only under a matching key.
    std::swap(current_transforms, previous_transforms);
    memset(current_transforms->keys, 0, sizeof current_transforms->keys);
    current_transforms->count = 0;
}


// `count_jitter_phases` returns the length of the jitter sequence, as the DLSS programming guide
// recommends: `BASE_JITTER_PHASES` times the squared ratio of output height to render height.
int count_jitter_phases(Size render_size, Size output_size)
{
    float ratio = static_cast<float>(output_size.height) / render_size.height;
    return std::max(1, static_cast<int>(std::lrint(BASE_JITTER_PHASES * ratio * ratio)));
}

}


// `install` hooks the engine's constant upload. It returns `false` when the upload function is
// missing or cannot be hooked; DLSS then stays off.
bool install()
{
    // `upload_transform` passes identity transforms unchanged, and compares their hash.
    Matrix identity = {};
    for (int index = 0; index < 4; index++) {
        identity.m[index][index] = 1;
    }
    identity_hash = hash_matrix(identity);

    uint8_t* upload = core::find_pattern(UPLOAD_PATTERN);
    if (upload == nullptr) {
        core::write_log("Could not find the constant upload function; DLSS stays off.");
        return false;
    }
    if (!core::create_hook(upload, on_upload, &original_upload) || !core::enable_hook(upload)) {
        core::write_log("Could not hook the constant upload function; DLSS stays off.");
        return false;
    }
    core::write_log("Camera jitter: hooked the constant upload at 0x%llX.", core::hex(upload));
    return true;
}


// `set_motion_fix_enabled` turns on or off the fix of previous transforms for objects attached to
// bones.
void set_motion_fix_enabled(bool is_enabled)
{
    is_motion_fix_on = is_enabled;
}


// `begin_gbuffer` starts the g-buffer pass of a scene on `context`, and returns the jitter of
// this frame in pixels. The jitter is zero when the frame is not upscaled.
Jitter begin_gbuffer(ID3D11DeviceContext* context, bool is_upscaled, Size render_size,
                     Size output_size)
{
    mark_scene_context(context);
    swap_transform_tables();
    is_in_gbuffer_pass = true;
    has_jittered_upload = false;
    is_jitter_active = is_upscaled;
    if (!is_upscaled) {
        jitter = {};
        return jitter;
    }

    // The sequence starts at element 1: element 0 is 0 in every base. Subtracting 0.5 centers the
    // jitter on the pixel.
    uint32_t index = frame_index % count_jitter_phases(render_size, output_size) + 1;
    frame_index++;
    jitter = {
        .x = compute_halton(index, HALTON_X_BASE) - 0.5f,
        .y = compute_halton(index, HALTON_Y_BASE) - 0.5f,
    };
    motion_size = render_size;
    return jitter;
}


// `on_first_gbuffer_draw` sends the last view-projection constants again when their jitter is
// wrong for this frame. The engine can upload them before the g-buffer bind, and then skips the
// upload of the same data as unchanged.
void on_first_gbuffer_draw()
{
    bool needs_jitter = is_jitter_active && !has_jittered_upload;
    bool needs_plain = !is_jitter_active && is_upload_jittered;
    if (latest_view_projection.renderer == nullptr || (!needs_jitter && !needs_plain)) {
        return;
    }
    upload_view_projection(latest_view_projection.renderer, latest_view_projection.data,
                           latest_view_projection.register_count);
}


// `end_gbuffer` ends the g-buffer pass; later transform uploads keep their constants.
void end_gbuffer()
{
    is_in_gbuffer_pass = false;
}


// `end_scene` ends the scene; later view-projection uploads get no jitter.
void end_scene()
{
    is_in_gbuffer_pass = false;
    is_jitter_active = false;
}

}
