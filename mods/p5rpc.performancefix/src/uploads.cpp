#include <d3d11_1.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "core/image.h"
#include "core/log.h"
#include "core/memory.h"
#include "game.h"
#include "performance_fix.h"

// The `*Entry` routines of thunks.S, which the patched game calls jump to. They call
// `uploadTrimmed` and `uploadSmall` with arguments in the layout that thunks.S builds.
extern "C" {
void uploadTrimmedEntry();
void uploadSmallSingleEntry();
void uploadSmallLoopEntry();
void uploadTrimmed(ID3D11DeviceContext *context,
                   ID3D11Resource *buffer,
                   UINT subresource,
                   const D3D11_BOX *Box,
                   const void *source,
                   UINT row_pitch,
                   UINT depth_pitch,
                   uint64_t slot);
void uploadSmall(ID3D11DeviceContext *context,
                 ID3D11Resource *buffer,
                 UINT subresource,
                 const D3D11_BOX *Box,
                 const void *source,
                 UINT row_pitch,
                 UINT depth_pitch,
                 uint64_t slot,
                 ID3D11Buffer **bind_buffer,
                 bool is_loop_site);
}

namespace uploads {

namespace {

constexpr uint64_t slot_limit = 14;        // D3D11 constant-buffer slots per stage

// Small companion buffers: five size classes, from 256 to 4096 bytes.
constexpr int class_count = 5;
constexpr uint32_t smallest_bytes = 256;

// `BufferMap` size, and its Fibonacci hashing: the top 9 bits (64 - 55) index the entries.
constexpr int map_entry_count = 512;
constexpr uint64_t hash_multiplier = 0x9E3779B97F4A7C15;
constexpr int hash_shift = 55;

// Driver check: a buffer as large as the game's 7 KB buffers, with its first 1 KB updated.
constexpr UINT test_buffer_bytes = 0x1C00;
constexpr UINT test_filled_bytes = 0x400;

// Marks a companion that could not be created, so that later uploads skip `CreateBuffer`.
ID3D11Buffer *const failed_buffer = reinterpret_cast<ID3D11Buffer *>(1);

// One game buffer and its small companions; 64-byte aligned to avoid false sharing.
struct alignas(64) BufferEntry {
    std::atomic<ID3D11Resource *> key;
    std::atomic<uint32_t> max_filled;        // largest filled size uploaded so far, in bytes
    std::atomic<ID3D11Buffer *> buffers[class_count];
};

// The jump stubs near the game code, and the counts of patched upload sites.
struct Patches {
    // Jump stubs within the 2 GB reach of a patched 5-byte call.
    uint8_t *trimmed_jump;             // to `uploadTrimmedEntry`
    uint8_t *small_single_jump;        // to `uploadSmallSingleEntry`
    uint8_t *small_loop_jump;          // to `uploadSmallLoopEntry`
    bool has_small_routine;            // both small-buffer stubs were placed
    // Counts for the log of `apply`.
    int trimmed_site_count;        // patched single-slot uploaders, which all trim
    int small_site_count;          // patched sites that use small buffers
};

// Entries are claimed and read without a lock and never removed; companions are never released.
constinit BufferEntry BufferMap[map_entry_count];
constinit Patches InstalledPatches = {};

std::mutex CreationMutex;        // held while a companion is created
constinit std::atomic<bool> IsTrimEnabled = true;
constinit std::atomic<bool> IsSmallEnabled = true;

// Counters for `logProgress`, updated by the game's render threads.
constinit std::atomic<int64_t> SmallUploadCount = 0;
constinit std::atomic<int64_t> OtherUploadCount = 0;
constinit std::atomic<int> CreatedCount = 0;
constinit std::atomic<int> FailedCount = 0;
constinit std::atomic<int> RegisteredCount = 0;
constinit int LoggedCreatedCount = -1;        // -1: nothing logged yet


// `findOrAddEntry` returns the `BufferMap` entry of a game buffer, added on first use, with no
// lock: entries are never removed, so that a free entry on the probe path means a new buffer.
BufferEntry *findOrAddEntry(ID3D11Resource *buffer) {
    uint64_t product = reinterpret_cast<uint64_t>(buffer) * hash_multiplier;
    auto start = static_cast<int>(product >> hash_shift);
    for (int probe = 0; probe < map_entry_count; probe++) {
        int index = (start + probe) % map_entry_count;
        ID3D11Resource *key = BufferMap[index].key;

        // When another thread claimed the entry first, the compare-and-swap fails and stores
        // that thread's buffer in `key`.
        if (key == nullptr && BufferMap[index].key.compare_exchange_strong(key, buffer)) {
            RegisteredCount++;
            return &BufferMap[index];
        }
        if (key == buffer) {
            return &BufferMap[index];
        }
    }
    return nullptr;
}


// `findSizeClass` returns the smallest companion size class that holds `filled` bytes, or
// -1 when the size is over 4 KB.
int findSizeClass(uint32_t filled) {
    uint32_t class_bytes = smallest_bytes;
    for (int size_class = 0; size_class < class_count; size_class++) {
        if (filled <= class_bytes) {
            return size_class;
        }
        class_bytes *= 2;
    }
    return -1;
}


// `createSmallBuffer` creates the companion for one size class of a game buffer and stores
// it in the entry. It returns `failed_buffer` when Direct3D cannot create it.
ID3D11Buffer *createSmallBuffer(ID3D11DeviceContext *context, BufferEntry *Entry, int size_class) {
    // Another thread could have created the companion while this one waited for the lock.
    std::lock_guard lock(CreationMutex);
    ID3D11Buffer *existing = Entry->buffers[size_class];
    if (existing != nullptr) {
        return existing;
    }

    // Create the companion on the device that owns the recording context.
    ID3D11Device *device = nullptr;
    ID3D11Buffer *buffer = nullptr;
    context->GetDevice(&device);
    D3D11_BUFFER_DESC Description = {
        .ByteWidth = smallest_bytes << size_class,
        .Usage = D3D11_USAGE_DEFAULT,
        .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
        .CPUAccessFlags = 0,
        .MiscFlags = 0,
        .StructureByteStride = 0,
    };
    if (FAILED(device->CreateBuffer(&Description, nullptr, &buffer))) {
        buffer = nullptr;
    }
    device->Release();

    // Count the result for the progress log.
    if (buffer != nullptr) {
        CreatedCount++;
    } else {
        FailedCount++;
    }
    Entry->buffers[size_class] = buffer != nullptr ? buffer : failed_buffer;
    return Entry->buffers[size_class];
}


// `getSmallBuffer` returns the companion, created on first use, for `filled` bytes sent to a game
// buffer, or null when the table is full, the size is unknown or over 4 KB, or creation failed.
ID3D11Buffer *getSmallBuffer(ID3D11DeviceContext *context,
                             ID3D11Resource *buffer,
                             uint32_t filled) {

    BufferEntry *Entry = findOrAddEntry(buffer);
    if (Entry == nullptr) {
        return nullptr;
    }

    // Size the companion by the largest fill seen so far for this game buffer, not by the
    // current upload alone. TODO: confirm why.
    uint32_t max_filled = Entry->max_filled.load(std::memory_order_relaxed);
    if (filled > max_filled) {
        Entry->max_filled.store(filled, std::memory_order_relaxed);
        max_filled = filled;
    }

    int size_class = findSizeClass(max_filled);
    if (max_filled == 0 || size_class < 0) {
        return nullptr;
    }

    ID3D11Buffer *small = Entry->buffers[size_class];
    if (small == nullptr) {
        small = createSmallBuffer(context, Entry, size_class);
    }
    return small != failed_buffer ? small : nullptr;
}


// The throwaway device of the driver check, with the buffer under test and its staging copy.
struct TestDevice {
    ID3D11Device *device;
    ID3D11DeviceContext *immediate;
    ID3D11DeviceContext *deferred;
    ID3D11Buffer *buffer;
    ID3D11Buffer *staging;
};


// `isOwnContext1` checks that a context object is also its own `ID3D11DeviceContext1`, so that
// `uploadTrimmed` can cast the game's context pointer without a `QueryInterface` per upload.
[[nodiscard]] bool isOwnContext1(ID3D11DeviceContext *context, const char *name) {
    if (context == nullptr) {
        core::writeLog("Driver check: no %s context to check.", name);
        return false;
    }

    ID3D11DeviceContext1 *context1 = nullptr;
    HRESULT result = context->QueryInterface(__uuidof(ID3D11DeviceContext1),
                                             reinterpret_cast<void **>(&context1));
    if (FAILED(result)) {
        core::writeLog("Driver check: the %s context is not an ID3D11DeviceContext1.", name);
        return false;
    }

    // Only the pointer value is compared after the release.
    context1->Release();
    if (static_cast<void *>(context1) != static_cast<void *>(context)) {
        core::writeLog("Driver check: the %s context's ID3D11DeviceContext1 is a different "
                       "object.",
                       name);
        return false;
    }
    return true;
}


// `createTestBuffer` creates a buffer of the game's buffer size for the driver check, and
// returns null on failure.
ID3D11Buffer *createTestBuffer(ID3D11Device *device,
                               D3D11_USAGE usage,
                               UINT bind_flags,
                               UINT cpu_access) {

    D3D11_BUFFER_DESC Description = {
        .ByteWidth = test_buffer_bytes,
        .Usage = usage,
        .BindFlags = bind_flags,
        .CPUAccessFlags = cpu_access,
        .MiscFlags = 0,
        .StructureByteStride = 0,
    };
    ID3D11Buffer *buffer = nullptr;
    return SUCCEEDED(device->CreateBuffer(&Description, nullptr, &buffer)) ? buffer : nullptr;
}


// `checkReadBack` copies the test buffer to the CPU and checks that its updated bytes all hold
// `value`, which the update on the `name` context wrote. It logs a failure.
[[nodiscard]] bool checkReadBack(const TestDevice &Test, uint8_t value, const char *name) {
    Test.immediate->CopyResource(Test.staging, Test.buffer);
    D3D11_MAPPED_SUBRESOURCE Mapped;
    if (FAILED(Test.immediate->Map(Test.staging, 0, D3D11_MAP_READ, 0, &Mapped))) {
        core::writeLog("Driver check: could not read a test buffer back.");
        return false;
    }

    const auto *contents = static_cast<const uint8_t *>(Mapped.pData);
    bool is_match = true;
    for (UINT index = 0; index < test_filled_bytes && is_match; index++) {
        is_match = contents[index] == value;
    }
    Test.immediate->Unmap(Test.staging, 0);

    if (!is_match) {
        core::writeLog("Driver check: the graphics driver ignored a partial constant-buffer "
                       "update on a %s context.",
                       name);
    }
    return is_match;
}


// `checkPartialUpdate` makes a partial DISCARD update on `context`, as `uploadTrimmed` does,
// and reads the buffer back to find a driver that drops the update.
[[nodiscard]] bool checkPartialUpdate(const TestDevice &Test,
                                      ID3D11DeviceContext *context,
                                      const char *name,
                                      uint8_t value) {

    // Fill the buffer with a known value, then update its first bytes with another.
    constexpr uint8_t old_value = 0x11;
    uint8_t old_data[test_buffer_bytes];
    uint8_t new_data[test_buffer_bytes];
    std::memset(old_data, old_value, sizeof old_data);
    std::memset(new_data, value, sizeof new_data);

    D3D11_BOX Box = {
        .left = 0,
        .top = 0,
        .front = 0,
        .right = test_filled_bytes,
        .bottom = 1,
        .back = 1,
    };
    Test.immediate->UpdateSubresource(Test.buffer, 0, nullptr, old_data, 0, 0);
    auto *context1 = reinterpret_cast<ID3D11DeviceContext1 *>(context);
    context1->UpdateSubresource1(Test.buffer, 0, &Box, new_data, 0, 0, D3D11_COPY_DISCARD);

    // A deferred context only records the update, and the immediate context must run it.
    if (context == Test.deferred) {
        ID3D11CommandList *list = nullptr;
        HRESULT result = Test.deferred->FinishCommandList(FALSE, &list);
        if (FAILED(result)) {
            core::writeLog("Driver check: could not finish a test command list (0x%08lX).",
                           static_cast<unsigned long>(result));
            return false;
        }
        Test.immediate->ExecuteCommandList(list, FALSE);
        list->Release();
    }

    // Read the buffer back and compare.
    bool is_updated = checkReadBack(Test, value, name);
    return is_updated;
}


// `runDriverChecks` checks on a throwaway device that the driver applies partial constant-buffer
// updates on immediate and deferred contexts, which the game both uses; each failure is logged.
[[nodiscard]] bool runDriverChecks(TestDevice &Test) {
    HRESULT result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                       D3D11_SDK_VERSION, &Test.device, nullptr, &Test.immediate);
    if (FAILED(result)) {
        core::writeLog("Driver check: could not create a Direct3D 11 device to check the driver "
                       "(0x%08lX).",
                       static_cast<unsigned long>(result));
        return false;
    }

    // Ask the driver whether it supports partial updates (a Direct3D 11.1 option).
    D3D11_FEATURE_DATA_D3D11_OPTIONS Options = {};
    result =
        Test.device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &Options, sizeof Options);
    if (FAILED(result)) {
        core::writeLog("Driver check: the driver did not answer the Direct3D 11.1 options query "
                       "(0x%08lX).",
                       static_cast<unsigned long>(result));
        return false;
    }
    if (!Options.ConstantBufferPartialUpdate) {
        core::writeLog("Driver check: the graphics driver does not support partial "
                       "constant-buffer updates.");
        return false;
    }

    // A failed deferred context stays null and fails the next check.
    Test.device->CreateDeferredContext(0, &Test.deferred);
    if (!isOwnContext1(Test.immediate, "immediate") || !isOwnContext1(Test.deferred, "deferred")) {
        return false;
    }

    // Apply a real partial update on each context.
    Test.buffer =
        createTestBuffer(Test.device, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0);
    Test.staging = createTestBuffer(Test.device, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ);
    if (Test.buffer == nullptr || Test.staging == nullptr) {
        core::writeLog("Driver check: could not create test buffers to check the driver.");
        return false;
    }

    // Each check writes a different value; otherwise, a dropped deferred update could pass by
    // reading the value that the immediate check left.
    constexpr uint8_t immediate_value = 0x22;
    constexpr uint8_t deferred_value = 0x33;
    bool is_updated = checkPartialUpdate(Test, Test.immediate, "immediate", immediate_value) &&
                      checkPartialUpdate(Test, Test.deferred, "deferred", deferred_value);
    return is_updated;
}


// `checkDriver` runs the driver checks on a throwaway device, logs the result, and releases
// the device.
[[nodiscard]] bool checkDriver() {
    TestDevice Test = {
        .device = nullptr,
        .immediate = nullptr,
        .deferred = nullptr,
        .buffer = nullptr,
        .staging = nullptr,
    };
    bool is_supported = runDriverChecks(Test);
    if (is_supported) {
        core::writeLog("Driver check: the driver supports partial constant-buffer updates.");
    }

    // Release every object of the test device that was created.
    IUnknown *objects[] = {Test.staging, Test.buffer, Test.deferred, Test.immediate, Test.device};
    for (IUnknown *object : objects) {
        if (object != nullptr) {
            object->Release();
        }
    }
    return is_supported;
}


// `patchCall` replaces the game's 7-byte `UpdateSubresource` call with a 5-byte call to `target`
// and a 2-byte NOP; the routine receives the same return address, registers and stack arguments.
void patchCall(uint8_t *call, const uint8_t *target) {
    constexpr uint8_t call_opcode = 0xE8;
    constexpr int call_length = 5;
    constexpr uint8_t nop_prefix = 0x66;        // 66 90: the 2-byte NOP
    constexpr uint8_t nop_opcode = 0x90;
    uint8_t patch[sizeof game::original_call] = {call_opcode};

    // The call displacement counts from the end of the 5-byte call.
    int32_t rel32 = static_cast<int32_t>(target - (call + call_length));
    std::memcpy(&patch[1], &rel32, sizeof rel32);
    patch[call_length] = nop_prefix;
    patch[call_length + 1] = nop_opcode;
    core::writeCode(call, patch, sizeof patch);
}


// `ensureJumps` places the jump stubs near the game code on first use; it returns false only for
// a missing trimmed-upload stub, while a missing small-buffer stub turns off small buffers.
[[nodiscard]] bool ensureJumps(Patches &Installed, const uint8_t *site) {
    if (Installed.trimmed_jump == nullptr) {
        Installed.trimmed_jump =
            core::placeJumpNear(site, reinterpret_cast<void *>(uploadTrimmedEntry));
        if (Installed.trimmed_jump == nullptr) {
            core::writeLog("No memory near the game code for the upload routine; uploads stay as "
                           "they are.");
            return false;
        }
    }

    // Both small-buffer stubs are needed; otherwise, small buffers stay off at every site.
    if (!Installed.has_small_routine) {
        Installed.small_single_jump =
            core::placeJumpNear(site, reinterpret_cast<void *>(uploadSmallSingleEntry));
        Installed.small_loop_jump =
            core::placeJumpNear(site, reinterpret_cast<void *>(uploadSmallLoopEntry));
        Installed.has_small_routine =
            Installed.small_single_jump != nullptr && Installed.small_loop_jump != nullptr;
        if (!Installed.has_small_routine) {
            core::writeLog("No memory near the game code for the small-buffer routine; uploads "
                           "are only trimmed.");
        }
    }
    return true;
}


// `patchUploader` points a single-slot uploader's call at the small-buffer routine, or at the
// trimmed routine when the bind code after the call differs; both routines read the settings.
void patchUploader(Patches &Installed, const char *stage, uint8_t *call) {
    // Each signature ends with the call bytes, so that the call itself needs no check.
    if (!ensureJumps(Installed, call)) {
        return;
    }

    // The small-buffer routine falls back to trimmed uploads, and the site counts for both.
    const uint8_t *post_call = &call[game::post_call_offset];
    bool is_small = Installed.has_small_routine && std::memcmp(post_call, game::single_post_call,
                                                               sizeof game::single_post_call) == 0;
    uint8_t *target = is_small ? Installed.small_single_jump : Installed.trimmed_jump;
    patchCall(call, target);
    Installed.trimmed_site_count++;
    if (is_small) {
        Installed.small_site_count++;
        core::writeLog("Small constant buffers for %s uploads, trimmed above 4 KB (call at "
                       "0x%llX, routine at 0x%llX).",
                       stage, core::hex(call), core::hex(target));
    } else {
        core::writeLog("Trimming %s constant-buffer uploads (call at 0x%llX, routine at 0x%llX); "
                       "its bind code differs, so no small buffers.",
                       stage, core::hex(call), core::hex(target));
    }
}


// `patchLoopUploader` points a per-shader loop's call at the small-buffer routine; loops are
// never trimmed, and without small buffers the call is left as it is. TODO: confirm why.
void patchLoopUploader(Patches &Installed, const char *stage, uint8_t *call) {
    // Each signature ends with the call bytes, so that only the code after it is checked.
    if (std::memcmp(&call[game::post_call_offset], game::loop_post_call,
                    sizeof game::loop_post_call) != 0) {
        core::writeLog("The %s per-shader constant-buffer loop does not look as expected; left "
                       "alone.",
                       stage);
        return;
    }
    if (!ensureJumps(Installed, call) || !Installed.has_small_routine) {
        return;
    }

    patchCall(call, Installed.small_loop_jump);
    Installed.small_site_count++;
    core::writeLog("Small constant buffers for the %s per-shader loop (call at 0x%llX, routine "
                   "at 0x%llX).",
                   stage, core::hex(call), core::hex(Installed.small_loop_jump));
}

}        // --------------------- END namespace ---------------------


// `install` checks the driver, then finds the six upload sites in the game code and patches
// each one that matches. A site that is not found is logged and left alone.
[[nodiscard]] bool install() {
    if (!checkDriver()) {
        core::writeLog("Uploads stay as they are.");
        return false;
    }

    for (const game::UploaderSite &Site : game::uploaders) {
        uint8_t *found = core::findPattern(Site.signature);
        if (found == nullptr) {
            core::writeLog("Could not find the %s constant-buffer uploader (unsupported game "
                           "version, or another mod changed it).",
                           Site.stage);
            continue;
        }
        patchUploader(InstalledPatches, Site.stage, found + Site.call_offset);
    }

    for (const game::UploaderSite &Site : game::loop_uploaders) {
        uint8_t *found = core::findPattern(Site.signature);
        if (found == nullptr) {
            core::writeLog("Could not find the %s per-shader constant-buffer loop (unsupported "
                           "game version, or another mod changed it).",
                           Site.stage);
            continue;
        }
        patchLoopUploader(InstalledPatches, Site.stage, found + Site.call_offset);
    }
    return true;
}


// `apply` turns trimmed uploads and small buffers on or off through the switches read by the
// patched routines on each upload; only the states of installed routines are logged.
void apply(bool is_trim_on, bool is_small_on) {
    // Trimmed uploads ("Rendering performance fix" setting).
    IsTrimEnabled = is_trim_on;
    if (InstalledPatches.trimmed_jump != nullptr) {
        if (is_trim_on) {
            core::writeLog("Constant-buffer uploads to the game's buffers: only the filled part "
                           "(%d of %d uploaders).",
                           InstalledPatches.trimmed_site_count, game::uploader_count);
        } else {
            core::writeLog("Constant-buffer uploads to the game's buffers: full (vanilla).");
        }
    }

    // Small constant buffers ("Smooth loading" setting).
    IsSmallEnabled = is_small_on;
    if (InstalledPatches.has_small_routine) {
        if (is_small_on) {
            core::writeLog("Small constant buffers: on (%d of %d upload sites).",
                           InstalledPatches.small_site_count, game::uploader_site_count);
        } else {
            core::writeLog("Small constant buffers: off.");
        }
    }
}


// `logProgress` logs the small-buffer counters when new companions were created since the
// last log line. The mod's progress thread calls it periodically.
void logProgress() {
    int created = CreatedCount;
    if (!InstalledPatches.has_small_routine || created == LoggedCreatedCount) {
        return;
    }

    // Mention failed companions only when there are some.
    LoggedCreatedCount = created;
    char failed_text[64] = "";
    int failed = FailedCount;
    if (failed > 0) {
        std::snprintf(failed_text, sizeof failed_text, " (%d could not be created)", failed);
    }
    core::writeLog("Small constant buffers: %d for %d of the game's buffers%s; %lld uploads went "
                   "to them, %lld to the game's own buffers.",
                   created, RegisteredCount.load(), failed_text,
                   static_cast<long long>(SmallUploadCount.load()),
                   static_cast<long long>(OtherUploadCount.load()));
}

}        // --------------------- END namespace uploads ---------------------


// `uploadTrimmed` replaces a single-slot uploader's `UpdateSubresource` call; with trimming on,
// it uploads only the filled bytes of the shadow copy, and otherwise it makes the game's call.
void uploadTrimmed(ID3D11DeviceContext *context,
                   ID3D11Resource *buffer,
                   UINT subresource,
                   const D3D11_BOX *Box,
                   const void *source,
                   UINT row_pitch,
                   UINT depth_pitch,
                   uint64_t slot) {

    // A size of 0 is unknown, and a full buffer needs no box.
    if (uploads::IsTrimEnabled) {
        uint32_t filled = game::readFilledSize(source, slot);
        D3D11_BUFFER_DESC Description;
        static_cast<ID3D11Buffer *>(buffer)->GetDesc(&Description);
        if (filled != 0 && filled < Description.ByteWidth) {
            D3D11_BOX FilledBox = {
                .left = 0,
                .top = 0,
                .front = 0,
                .right = filled,
                .bottom = 1,
                .back = 1,
            };
            // Direct3D takes a box on a constant buffer only with DISCARD (NO_OVERWRITE crashes
            // on deferred contexts); the cast relies on `isOwnContext1` in the driver check.
            auto *context1 = reinterpret_cast<ID3D11DeviceContext1 *>(context);
            context1->UpdateSubresource1(buffer, 0, &FilledBox, source, 0, 0, D3D11_COPY_DISCARD);
            return;
        }
    }
    context->UpdateSubresource(buffer, subresource, Box, source, row_pitch, depth_pitch);
}


// `uploadSmall` replaces the `UpdateSubresource` call of an uploader or a loop: it uploads into
// a small companion of the game buffer, which it stores in the caller's `bind_buffer` for binding.
void uploadSmall(ID3D11DeviceContext *context,
                 ID3D11Resource *buffer,
                 UINT subresource,
                 const D3D11_BOX *Box,
                 const void *source,
                 UINT row_pitch,
                 UINT depth_pitch,
                 uint64_t slot,
                 ID3D11Buffer **bind_buffer,
                 bool is_loop_site) {

    // On deferred contexts, NVIDIA backs each update with memory the size of the whole buffer
    // (40-50 MB per area change); a companion update copies only 256 bytes to 4 KB.
    if (uploads::IsSmallEnabled && slot < uploads::slot_limit) {
        uint32_t filled = game::readFilledSize(source, slot);
        ID3D11Buffer *small = uploads::getSmallBuffer(context, buffer, filled);
        if (small != nullptr) {
            *bind_buffer = small;
            context->UpdateSubresource(small, 0, nullptr, source, 0, 0);
            uploads::SmallUploadCount++;
            return;
        }
    }

    // Without a companion, the game buffer is uploaded: trimmed for single-slot uploaders, full
    // for loops. thunks.S passes `is_loop_site` as a qword 0 or 1; the `bool` reads its low byte.
    uploads::OtherUploadCount++;
    if (is_loop_site) {
        context->UpdateSubresource(buffer, subresource, Box, source, row_pitch, depth_pitch);
    } else {
        uploadTrimmed(context, buffer, subresource, Box, source, row_pitch, depth_pitch, slot);
    }
}
