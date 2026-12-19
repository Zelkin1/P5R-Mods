#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <utility>

#include "core/hook.h"
#include "core/image.h"
#include "core/log.h"
#include "dlss.h"
#include "game.h"

// Camera jitter for DLSS. A hook on the engine's constant upload adds the sub-pixel jitter to the
// scene's view-projection constants, and fixes the previous transforms of objects attached to
// bones. Engine addresses and layouts are in reverse-engineering.md.

namespace camera {

namespace {

// Jitter phases at native resolution, and the Halton bases of the x and y jitter.
constexpr int base_jitter_phases = 8;
constexpr uint32_t halton_x_base = 2;
constexpr uint32_t halton_y_base = 3;

// Slots per transform table; new keys stop at 3/4 load, so that probes stay short and end.
constexpr int table_size = 4096;
constexpr int table_load_limit = table_size * 3 / 4;

// `hashMatrix` mixing: MurmurHash3 finalizer multiplier, and the 64-bit golden ratio as seed.
constexpr uint64_t hash_multiplier = 0xFF51AFD7ED558CCD;
constexpr uint64_t hash_seed = 0x9E3779B97F4A7C15;

// Arbitrary GUID that marks the scene context, also through wrappers that forward private data.
constexpr GUID scene_context_guid = {0x6d1c2a4e,
                                     0x93b7,
                                     0x4f20,
                                     {0x8a, 0x5e, 0x1f, 0x3c, 0x77, 0x0b, 0xd2, 0x41}};

constexpr game::Matrix identity = {{
    {1, 0, 0, 0},
    {0, 1, 0, 0},
    {0, 0, 1, 0},
    {0, 0, 0, 1},
}};

// Hash of a predicted transform to the current transform uploaded with it; key 0: empty bucket.
struct TransformTable {
    uint64_t keys[table_size];
    game::Matrix values[table_size];
    int count;
};

// A copy of the constants of one upload. TODO: confirm why `data` needs 16-byte alignment.
struct Upload {
    uint8_t *renderer;
    uint32_t register_count;
    alignas(16) uint8_t data[game::max_registers * game::register_bytes];
};

// Original game functions that the hooks replace; each one is null until its hook exists.
struct Originals {
    game::UploadFunction upload;
};

constinit Originals Orig = {};
constinit dlss::Jitter FrameJitter = {};        // jitter of the current scene, in pixels
constinit dlss::Size MotionSize = {};           // render size of the motion vectors

// Slot 2 constants: the most recent upload, and the changed copies passed to the engine.
constinit Upload LatestViewProjection = {};
constinit Upload JitteredUpload = {};
constinit Upload FixedUpload = {};

// Transforms stored in the g-buffer pass of the current frame and of the previous frame.
constinit TransformTable Transforms[2] = {};

// The scene context, and the engine contexts most recently classified by `isSceneRenderer`.
constinit std::atomic<ID3D11DeviceContext *> SceneContext = nullptr;
constinit std::atomic<void *> SceneEngineContext = nullptr;
constinit std::atomic<void *> OtherEngineContext = nullptr;
constinit std::atomic<bool> IsMotionFixOn = true;

// Scene state, set by `beginGbuffer` and the end functions.
constinit bool IsJitterActive = false;           // slot 2 uploads are jittered (upscaled scene)
constinit bool IsInGbufferPass = false;          // the g-buffer pass is being recorded
constinit bool HasJitteredUpload = false;        // a slot 2 upload in the scene was jittered
constinit bool IsUploadJittered = false;         // the most recent slot 2 upload was jittered
constinit uint32_t FrameIndex = 0;               // upscaled frame count, for the jitter sequence

// The entries of `Transforms` for the current frame and the previous frame.
constinit TransformTable *CurrentTransforms = &Transforms[0];
constinit TransformTable *PreviousTransforms = &Transforms[1];


// `multiply` returns the matrix product `Left * Right`.
game::Matrix multiply(const game::Matrix &Left, const game::Matrix &Right) {
    game::Matrix Result = {};
    for (int row = 0; row < 4; row++) {
        for (int column = 0; column < 4; column++) {
            float sum = 0;
            for (int k = 0; k < 4; k++) {
                sum += Left.m[row][k] * Right.m[k][column];
            }
            Result.m[row][column] = sum;
        }
    }
    return Result;
}


// `transpose` returns the transpose of `Input`.
game::Matrix transpose(const game::Matrix &Input) {
    game::Matrix Result;
    for (int row = 0; row < 4; row++) {
        for (int column = 0; column < 4; column++) {
            Result.m[row][column] = Input.m[column][row];
        }
    }
    return Result;
}


// `invert` returns the inverse of `Input` by Gauss-Jordan elimination with partial pivoting, in
// double precision: in float, world positions in the thousands would hide the sub-pixel jitter.
game::Matrix invert(const game::Matrix &Input) {
    // The augmented matrix: `Input` in columns 0-3 and the identity in columns 4-7. The
    // elimination turns the left half into the identity, and the right half into the inverse.
    double work[4][8];
    for (int row = 0; row < 4; row++) {
        for (int column = 0; column < 4; column++) {
            work[row][column] = Input.m[row][column];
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
        for (double &value : work[pivot]) {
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

    game::Matrix Result;
    for (int row = 0; row < 4; row++) {
        for (int column = 0; column < 4; column++) {
            Result.m[row][column] = static_cast<float>(work[row][column + 4]);
        }
    }
    return Result;
}


// `addJitter` adds the jitter `Offset` of the current frame, in pixels of `RenderSize`, to the
// projection of both view-projections in `Constants`, so that the motion vectors hold no jitter.
void addJitter(game::ViewProjection *Constants, dlss::Jitter Offset, dlss::Size RenderSize) {
    // Split `view_projection = View * Projection`, and recover the previous view from the
    // previous view-projection.
    game::Matrix View = transpose(Constants->view);
    game::Matrix Projection = multiply(invert(View), transpose(Constants->view_projection));
    game::Matrix PreviousView =
        multiply(transpose(Constants->previous_view_projection), invert(Projection));

    // Row 2 multiplies the view depth, so that after the divide by `w` it shifts every point by
    // the same NDC distance; one pixel spans `2 / width` in NDC. The signs follow Luma.
    Projection.m[2][0] -= 2.0f * Offset.x / RenderSize.width;
    Projection.m[2][1] += 2.0f * Offset.y / RenderSize.height;
    Constants->view_projection = transpose(multiply(View, Projection));
    Constants->previous_view_projection = transpose(multiply(PreviousView, Projection));
}


// `computeHalton` returns element `index` of the Halton sequence in `base`, a value in [0, 1). It
// mirrors the digits of `index` in that base behind the radix point.
float computeHalton(uint32_t index, uint32_t base) {
    float result = 0;
    float fraction = 1;
    while (index > 0) {
        fraction /= base;
        result += fraction * (index % base);
        index /= base;
    }
    return result;
}


// `hashMatrix` hashes the 64 bytes of `Input` as 8 words. It never returns 0: the transform
// tables use 0 for empty slots.
constexpr uint64_t hashMatrix(const game::Matrix &Input) {
    auto words = std::bit_cast<std::array<uint64_t, 8>>(Input);
    uint64_t hash = hash_seed;
    for (uint64_t word : words) {
        hash = (hash ^ word) * hash_multiplier;
        hash ^= hash >> 32;
    }
    return hash != 0 ? hash : 1;
}


// Hash of the identity matrix; `uploadTransform` passes identity transforms unchanged.
constexpr uint64_t identity_hash = hashMatrix(identity);


// `findBucket` returns the bucket index of `key` in `Table`, or the empty bucket where it would
// go. It probes forward from bucket `key % table_size`.
int findBucket(const TransformTable &Table, uint64_t key) {
    int index = static_cast<int>(key % table_size);
    while (Table.keys[index] != 0 && Table.keys[index] != key) {
        index = (index + 1) % table_size;
    }
    return index;
}


// `storeTransform` stores `Value` under `key` in `Table`, and replaces any value stored under
// the same key. A table at `table_load_limit` drops the value.
void storeTransform(TransformTable *Table, uint64_t key, const game::Matrix &Value) {
    if (Table->count >= table_load_limit) {
        return;
    }
    int index = findBucket(*Table, key);
    if (Table->keys[index] == 0) {
        Table->keys[index] = key;
        Table->count++;
    }
    Table->values[index] = Value;
}


// `isSceneRenderer` tells whether `renderer` records into the scene context, matched by its
// private-data mark through wrappers; the most recent results are cached to skip the query.
bool isSceneRenderer(uint8_t *renderer) {
    // A null engine pointer would match the scene cache after `markSceneContext` clears it.
    void *engine_context = game::readEngineContext(renderer);
    if (engine_context == SceneEngineContext.load(std::memory_order_relaxed)) {
        return engine_context != nullptr;
    }
    ID3D11DeviceContext *scene = SceneContext.load(std::memory_order_relaxed);
    if (scene == nullptr || engine_context == OtherEngineContext.load(std::memory_order_relaxed)) {
        return false;
    }

    // Read the mark through the engine's pointer, and cache the result.
    ID3D11DeviceContext *marked = nullptr;
    UINT mark_bytes = sizeof marked;
    auto *context = static_cast<ID3D11DeviceContext *>(engine_context);
    bool is_scene = SUCCEEDED(context->GetPrivateData(scene_context_guid, &mark_bytes, &marked)) &&
                    marked == scene;
    std::atomic<void *> &cache = is_scene ? SceneEngineContext : OtherEngineContext;
    cache.store(engine_context, std::memory_order_relaxed);
    return is_scene;
}


// `uploadViewProjection` uploads the view-projection constants at slot 2, jittered while
// `IsJitterActive` is set, and stores a copy of them for `onFirstGbufferDraw`.
uint64_t uploadViewProjection(uint8_t *renderer, const void *data, uint32_t register_count) {
    // `onFirstGbufferDraw` passes the stored copy itself, and a copy onto itself would be an
    // overlapping `memcpy`. The copy is capped at the size of `Upload::data`.
    uint32_t byte_count = std::min(register_count, game::max_registers) * game::register_bytes;
    if (data != LatestViewProjection.data) {
        LatestViewProjection.renderer = renderer;
        LatestViewProjection.register_count = register_count;
        std::memcpy(LatestViewProjection.data, data, byte_count);
    }

    // A smaller upload would not hold all of `game::ViewProjection`.
    bool is_jittered = IsJitterActive && byte_count >= sizeof(game::ViewProjection);
    IsUploadJittered = is_jittered;
    if (!is_jittered) {
        return Orig.upload(renderer, game::vertex_stage, game::view_projection_slot, data,
                           register_count);
    }

    std::memcpy(JitteredUpload.data, data, byte_count);
    addJitter(reinterpret_cast<game::ViewProjection *>(JitteredUpload.data), FrameJitter,
              MotionSize);
    HasJitteredUpload = true;
    return Orig.upload(renderer, game::vertex_stage, game::view_projection_slot,
                       JitteredUpload.data, register_count);
}


// `uploadTransform` fixes the previous transform of objects attached to bones, as Luma does: the
// previous frame stored their real one under the hash of the transform it predicted.
uint64_t uploadTransform(uint8_t *renderer, const void *data, uint32_t register_count) {
    // Identity transforms pass unchanged. Many objects share them, and the lookup would give
    // them the transform of any object that predicted the identity.
    const auto *Uploaded = static_cast<const game::Transform *>(data);
    uint64_t current_hash = hashMatrix(Uploaded->local_to_world);
    if (current_hash == identity_hash) {
        return Orig.upload(renderer, game::vertex_stage, game::transform_slot, data,
                           register_count);
    }

    // Store the transform for the next frame and look up the one it replaces; a transform that no
    // object predicted passes unchanged, and so does an exact prediction (TODO: confirm why).
    uint64_t predicted_hash = hashMatrix(Uploaded->previous_local_to_world);
    storeTransform(CurrentTransforms, predicted_hash, Uploaded->local_to_world);
    int previous_index = findBucket(*PreviousTransforms, current_hash);
    bool has_previous = PreviousTransforms->keys[previous_index] == current_hash;
    if (current_hash == predicted_hash || !has_previous) {
        return Orig.upload(renderer, game::vertex_stage, game::transform_slot, data,
                           register_count);
    }

    // The copy is capped at the size of `Upload::data`.
    uint32_t byte_count = std::min(register_count, game::max_registers) * game::register_bytes;
    std::memcpy(FixedUpload.data, data, byte_count);
    reinterpret_cast<game::Transform *>(FixedUpload.data)->previous_local_to_world =
        PreviousTransforms->values[previous_index];
    return Orig.upload(renderer, game::vertex_stage, game::transform_slot, FixedUpload.data,
                       register_count);
}


// `onUpload` replaces the engine's constant upload. It changes only the vertex constants at
// slots 1 and 2 that the scene context records, and passes every other upload unchanged.
uint64_t onUpload(uint8_t *renderer,
                  int stage,
                  int slot,
                  const void *data,
                  uint32_t register_count) {

    bool is_camera_slot = slot == game::view_projection_slot || slot == game::transform_slot;
    if (stage != game::vertex_stage || !is_camera_slot || !isSceneRenderer(renderer)) {
        return Orig.upload(renderer, stage, slot, data, register_count);
    }

    if (slot == game::view_projection_slot) {
        return uploadViewProjection(renderer, data, register_count);
    }

    // Only the g-buffer pass writes motion vectors, and only an upscaled frame uses them.
    bool is_motion_pass = IsInGbufferPass && IsJitterActive;
    bool has_transform = register_count * game::register_bytes >= sizeof(game::Transform);
    bool is_transform_fixed =
        is_motion_pass && has_transform && IsMotionFixOn.load(std::memory_order_relaxed);
    if (!is_transform_fixed) {
        return Orig.upload(renderer, stage, slot, data, register_count);
    }
    return uploadTransform(renderer, data, register_count);
}


// `markSceneContext` stores the `context` pointer as private data on it, and clears the engine
// pointer caches when the scene context changes.
void markSceneContext(ID3D11DeviceContext *context) {
    if (context == SceneContext.load(std::memory_order_relaxed)) {
        return;
    }
    context->SetPrivateData(scene_context_guid, sizeof context, &context);
    SceneContext.store(context, std::memory_order_relaxed);
    SceneEngineContext.store(nullptr, std::memory_order_relaxed);
    OtherEngineContext.store(nullptr, std::memory_order_relaxed);
}


// `swapTransformTables` turns the transforms of this frame into the previous ones, and empties
// the other table for the new frame.
void swapTransformTables() {
    // Clearing the keys is enough: `uploadTransform` reads a value only under a matching key.
    std::swap(CurrentTransforms, PreviousTransforms);
    std::memset(CurrentTransforms->keys, 0, sizeof CurrentTransforms->keys);
    CurrentTransforms->count = 0;
}


}        // --------------------- END namespace ---------------------


// `install` hooks the engine's constant upload. It returns `false` when the upload function is
// missing or cannot be hooked; DLSS then stays off.
bool install() {
    uint8_t *upload = core::findPattern(game::upload_signature);
    if (upload == nullptr) {
        core::writeLog("Could not find the constant upload function; DLSS stays off.");
        return false;
    }
    if (!core::createHook(upload, onUpload, &Orig.upload) || !core::enableHook(upload)) {
        core::writeLog("Could not hook the constant upload function; DLSS stays off.");
        return false;
    }
    core::writeLog("Camera jitter: hooked the constant upload at 0x%llX.", core::hex(upload));
    return true;
}


// `setMotionFixEnabled` turns on or off the fix of previous transforms for objects attached to
// bones.
void setMotionFixEnabled(bool is_enabled) {
    IsMotionFixOn = is_enabled;
}


// `beginGbuffer` starts the g-buffer pass of a scene on `context`, and returns the jitter of
// this frame in pixels. The jitter is zero when the frame is not upscaled.
dlss::Jitter beginGbuffer(ID3D11DeviceContext *context,
                          bool is_upscaled,
                          dlss::Size RenderSize,
                          dlss::Size OutputSize) {

    markSceneContext(context);
    swapTransformTables();
    IsInGbufferPass = true;
    HasJitteredUpload = false;
    IsJitterActive = is_upscaled;
    if (!is_upscaled) {
        FrameJitter = {};
        return FrameJitter;
    }

    // The DLSS programming guide recommends a sequence length of `base_jitter_phases` times the
    // squared ratio of output height to render height, which is at least 1 for an upscaled frame.
    float ratio = static_cast<float>(OutputSize.height) / RenderSize.height;
    auto phase_count = static_cast<int>(std::lrint(base_jitter_phases * ratio * ratio));

    // The sequence starts at element 1: element 0 is 0 in every base. Subtracting 0.5 centers the
    // jitter on the pixel.
    uint32_t index = FrameIndex % phase_count + 1;
    FrameIndex++;
    FrameJitter = {
        .x = computeHalton(index, halton_x_base) - 0.5f,
        .y = computeHalton(index, halton_y_base) - 0.5f,
    };
    MotionSize = RenderSize;
    return FrameJitter;
}


// `onFirstGbufferDraw` uploads the most recent view-projection constants again when their jitter
// is wrong: the engine skips them as unchanged when it uploaded them before the g-buffer bind.
void onFirstGbufferDraw() {
    bool needs_jitter = IsJitterActive && !HasJitteredUpload;
    bool needs_plain = !IsJitterActive && IsUploadJittered;
    if (LatestViewProjection.renderer == nullptr || (!needs_jitter && !needs_plain)) {
        return;
    }
    uploadViewProjection(LatestViewProjection.renderer, LatestViewProjection.data,
                         LatestViewProjection.register_count);
}


// `endGbuffer` ends the g-buffer pass; later transform uploads keep their constants.
void endGbuffer() {
    IsInGbufferPass = false;
}


// `endScene` ends the scene; later view-projection uploads get no jitter.
void endScene() {
    IsInGbufferPass = false;
    IsJitterActive = false;
}

}        // --------------------- END namespace camera ---------------------
