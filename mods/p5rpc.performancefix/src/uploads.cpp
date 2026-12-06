#include <d3d11_1.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#include "core/image.h"
#include "core/log.h"
#include "core/memory.h"
#include "performance_fix.h"

// The `*_entry` routines are in thunks.S. The patched game calls jump to them, and they call
// `upload_trimmed` and `upload_small` with the game's registers and frame values as arguments.
// Their argument order must match the layout that thunks.S builds.
extern "C" {
void upload_trimmed_entry();
void upload_small_single_entry();
void upload_small_loop_entry();
void upload_trimmed(ID3D11DeviceContext* context, ID3D11Resource* buffer, UINT subresource,
                    const D3D11_BOX* box, const void* source, UINT row_pitch, UINT depth_pitch,
                    uint64_t slot);
void upload_small(ID3D11DeviceContext* context, ID3D11Resource* buffer, UINT subresource,
                  const D3D11_BOX* box, const void* source, UINT row_pitch, UINT depth_pitch,
                  uint64_t slot, ID3D11Buffer** bind_buffer, bool is_loop_site);
}

namespace uploads {

namespace {

// One game function that uploads constant buffers for one shader stage. `signature` is a
// byte pattern for `core::find_pattern`, and `call_offset` locates its `UpdateSubresource`
// call relative to the match.
struct UploaderSite {
    const char* stage;
    const char* signature;
    int call_offset;
};

// The three single-slot uploaders. Each one fills the shadow copy for one slot, then uploads
// it with one `UpdateSubresource` call. The signatures start at the function entry.
const UploaderSite UPLOADERS[] = {
    {
        .stage = "vertex shader",
        .signature =
            "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 40 41 8B E9 48 8B F2 "
            "49 8B F8 45 33 C9 45 33 C0 4C 8B 16 48 8D 85 82 03 00 00 48 03 C0 48 8B 14 "
            "C1 48 81 C1 00 39 00 00 48 69 C5 00 1C 00 00 48 89 54 24 50 48 03 C8 33 C0 "
            "89 44 24 30 89 44 24 28 48 89 4C 24 20 48 8B CE 41 FF 92 80 01 00 00",
        .call_offset = 0x5C,
    },
    {
        .stage = "pixel shader",
        .signature =
            "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 40 48 8B F2 41 8B C1 "
            "48 03 C0 41 8B E9 49 8B F8 45 33 C9 45 33 C0 4C 8B 16 48 8B 94 C1 28 C1 01 "
            "00 48 81 C1 08 C2 01 00 48 69 C5 00 1C 00 00 48 89 54 24 50 48 03 C8 33 C0 "
            "89 44 24 30 89 44 24 28 48 89 4C 24 20 48 8B CE 41 FF 92 80 01 00 00",
        .call_offset = 0x5C,
    },
    {
        .stage = "third shader stage",
        .signature =
            "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 40 41 8B E9 48 8B F2 "
            "49 8B F8 45 33 C9 45 33 C0 4C 8B 16 48 8D 85 A3 34 00 00 48 03 C0 48 8B 14 "
            "C1 48 81 C1 10 4B 03 00 48 69 C5 00 1C 00 00 48 89 54 24 50 48 03 C8 33 C0 "
            "89 44 24 30 89 44 24 28 48 89 4C 24 20 48 8B CE 41 FF 92 80 01 00 00",
        .call_offset = 0x5C,
    },
};

// The per-shader loops. Each one uploads every slot that a shader uses. The loops sit inside
// larger functions, and their signatures start inside the loop body.
const UploaderSite LOOP_UPLOADERS[] = {
    {
        .stage = "vertex shader",
        .signature =
            "4D 8B 16 48 8D 87 82 03 00 00 44 89 44 24 30 48 8D 8D 00 39 00 00 48 03 C0 44 "
            "89 44 24 28 45 33 C9 45 33 C0 48 8B 54 C5 00 48 69 C7 00 1C 00 00 48 89 54 "
            "24 70 48 03 C8 48 89 4C 24 20 49 8B CE 41 FF 92 80 01 00 00",
        .call_offset = 0x40,
    },
    {
        .stage = "pixel shader",
        .signature =
            "4D 8B 16 48 8D 8D 08 C2 01 00 44 89 44 24 30 48 8B C7 48 03 C0 44 89 44 24 28 "
            "45 33 C9 45 33 C0 48 8B 94 C5 28 C1 01 00 48 69 C7 00 1C 00 00 48 89 54 24 "
            "70 48 03 C8 48 89 4C 24 20 49 8B CE 41 FF 92 80 01 00 00",
        .call_offset = 0x3F,
    },
    {
        .stage = "third shader stage",
        .signature =
            "4D 8B 16 48 8D 87 A3 34 00 00 44 89 44 24 30 48 8D 8D 10 4B 03 00 48 03 C0 44 "
            "89 44 24 28 45 33 C9 45 33 C0 48 8B 54 C5 00 48 69 C7 00 1C 00 00 48 89 54 "
            "24 70 48 03 C8 48 89 4C 24 20 49 8B CE 41 FF 92 80 01 00 00",
        .call_offset = 0x40,
    },
};

const int UPLOADER_COUNT = sizeof UPLOADERS / sizeof UPLOADERS[0];
const int SITE_COUNT = UPLOADER_COUNT + sizeof LOOP_UPLOADERS / sizeof LOOP_UPLOADERS[0];

// `call qword ptr [r10 + 0x180]`: the context vtable entry 48 (0x180 / 8) is
// `UpdateSubresource`.
const uint8_t ORIGINAL_CALL[] = {0x41, 0xFF, 0x92, 0x80, 0x01, 0x00, 0x00};
const size_t POST_CALL_OFFSET = sizeof ORIGINAL_CALL;  // start of the code after the call

// The code right after the call in a single-slot uploader and in a loop. It loads the buffer
// to bind from the caller's local variable ([rsp+0x50] or [rsp+0x70]) and compares it with
// the engine's cache of bound buffers. The small-buffer routines replace that variable, so
// they are only used where this code matches.
const uint8_t SINGLE_POST_CALL[] = {0x48, 0x8B, 0x47, 0x08, 0x48, 0x8B, 0x4C,
                                    0x24, 0x50, 0x48, 0x39, 0x4C, 0xE8, 0x08};
const uint8_t LOOP_POST_CALL[] = {0x48, 0x8B, 0x46, 0x08, 0x48, 0x8B, 0x4C,
                                  0x24, 0x70, 0x48, 0x39, 0x4C, 0xF8, 0x08};

// Locate the 16-bit filled size for a slot, relative to the source pointer of its upload.
// Shadow copies are 0x1C00 bytes apart and size words 2 bytes apart, so the size word comes
// 0x1BFE bytes closer to the source with each slot.
const int SIZE_WORD_OFFSET = 0x18804;
const int SIZE_WORD_STEP = 0x1BFE;

// Direct3D 11 has 14 constant-buffer slots per stage. TODO: confirm what larger slot values
// would mean in the engine.
const uint64_t SLOT_LIMIT = 14;

// Small companion buffers come in five size classes: 256, 512, 1024, 2048, and 4096 bytes.
const int CLASS_COUNT = 5;
const uint32_t SMALLEST_BYTES = 256;

// `buffer_map` is an open-addressing hash table. `hash_index` uses Fibonacci hashing: the top
// 9 bits (64 - 55) of the product index the 512 entries.
const int MAP_ENTRY_COUNT = 512;
const uint64_t HASH_MULTIPLIER = 0x9E3779B97F4A7C15;
const int HASH_SHIFT = 55;

// The driver check uses a buffer as large as the game's 7 KB buffers and updates its first
// 1 KB.
const UINT TEST_BUFFER_BYTES = 0x1C00;
const UINT TEST_FILLED_BYTES = 0x400;

// One game constant buffer and its small companions. `max_filled` is the largest filled size
// that the engine has uploaded to it, in bytes. Each entry fills its own cache line; otherwise,
// threads that record uploads into different buffers could slow each other down.
struct alignas(64) BufferEntry {
    std::atomic<ID3D11Resource*> key;
    std::atomic<uint32_t> max_filled;
    std::atomic<ID3D11Buffer*> buffers[CLASS_COUNT];
};

// Marks a companion that could not be created. Without it, every later upload would call
// `CreateBuffer` again.
ID3D11Buffer* const FAILED_BUFFER = reinterpret_cast<ID3D11Buffer*>(1);

// Entries are added under `map_mutex` and never removed, and lookups read them without the
// lock. Companions are never released.
BufferEntry buffer_map[MAP_ENTRY_COUNT];
std::mutex map_mutex;
std::atomic<bool> is_trim_enabled = true;
std::atomic<bool> is_small_enabled = true;

// Counters for `log_progress`. The game's render threads update them.
std::atomic<int64_t> small_upload_count = 0;
std::atomic<int64_t> other_upload_count = 0;
std::atomic<int> created_count = 0;
std::atomic<int> failed_count = 0;
std::atomic<int> registered_count = 0;
int logged_created_count = -1;              // -1: nothing logged yet

// Jump stubs near the game code. A patched 5-byte call reaches only 2 GB, and the routines in
// the mod's DLL could be farther away.
uint8_t* trimmed_jump = nullptr;
uint8_t* small_single_jump = nullptr;
uint8_t* small_loop_jump = nullptr;
bool has_small_routine = false;
int trimmed_site_count = 0;
int small_site_count = 0;


// `read_filled_size` returns how many bytes of the shadow copy the engine filled for this
// upload. The engine stores this size just before each upload. One offset works for all three
// stages: relative to the source pointer, the per-stage offsets cancel out.
uint32_t read_filled_size(const void* source, uint64_t slot)
{
    const auto* bytes = static_cast<const uint8_t*>(source);
    int64_t size_word_offset = SIZE_WORD_OFFSET - static_cast<int64_t>(slot) * SIZE_WORD_STEP;
    const uint8_t* size_word = &bytes[size_word_offset];
    uint16_t size;
    memcpy(&size, size_word, sizeof size);
    return size;
}


// `hash_index` returns the first `buffer_map` entry to probe for a game buffer.
int hash_index(const ID3D11Resource* buffer)
{
    uint64_t product = reinterpret_cast<uint64_t>(buffer) * HASH_MULTIPLIER;
    return static_cast<int>(product >> HASH_SHIFT);
}


// `register_entry` adds a game buffer to `buffer_map` and returns its entry, or null when the
// table is full. It runs under the lock and probes again, because another thread could have
// added the same buffer since the lock-free lookup.
BufferEntry* register_entry(ID3D11Resource* buffer)
{
    std::lock_guard lock(map_mutex);
    int start = hash_index(buffer);
    for (int probe = 0; probe < MAP_ENTRY_COUNT; probe++) {
        BufferEntry& entry = buffer_map[(start + probe) & (MAP_ENTRY_COUNT - 1)];
        ID3D11Resource* key = entry.key;
        if (key == buffer) {
            return &entry;
        }
        if (key != nullptr) {
            continue;
        }

        // Claim the first free entry.
        entry.key = buffer;
        registered_count++;
        return &entry;
    }
    return nullptr;
}


// `find_or_add_entry` returns the `buffer_map` entry for a game buffer, and adds one on first use.
// The lookup takes no lock: entries are never removed, and the first free entry on the probe
// path shows that the buffer is not in the table yet.
BufferEntry* find_or_add_entry(ID3D11Resource* buffer)
{
    int start = hash_index(buffer);
    for (int probe = 0; probe < MAP_ENTRY_COUNT; probe++) {
        BufferEntry& entry = buffer_map[(start + probe) & (MAP_ENTRY_COUNT - 1)];
        ID3D11Resource* key = entry.key;
        if (key == buffer) {
            return &entry;
        }
        if (key == nullptr) {
            return register_entry(buffer);
        }
    }
    return nullptr;
}


// `find_size_class` returns the smallest companion size class that holds `filled` bytes, or
// -1 when the size is over 4 KB.
int find_size_class(uint32_t filled)
{
    uint32_t class_bytes = SMALLEST_BYTES;
    for (int size_class = 0; size_class < CLASS_COUNT; size_class++) {
        if (filled <= class_bytes) {
            return size_class;
        }
        class_bytes *= 2;
    }
    return -1;
}


// `create_small_buffer` creates the companion for one size class of a game buffer and stores
// it in the entry. It returns `FAILED_BUFFER` when Direct3D cannot create it.
ID3D11Buffer* create_small_buffer(ID3D11DeviceContext* context, BufferEntry* entry,
                                  int size_class)
{
    // Another thread could have created the companion while this one waited for the lock.
    std::lock_guard lock(map_mutex);
    ID3D11Buffer* existing = entry->buffers[size_class];
    if (existing != nullptr) {
        return existing;
    }

    // Create the companion on the device that owns the recording context.
    ID3D11Device* device = nullptr;
    ID3D11Buffer* buffer = nullptr;
    context->GetDevice(&device);
    if (device != nullptr) {
        D3D11_BUFFER_DESC description = {
            .ByteWidth = SMALLEST_BYTES << size_class,
            .Usage = D3D11_USAGE_DEFAULT,
            .BindFlags = D3D11_BIND_CONSTANT_BUFFER,
            .CPUAccessFlags = 0,
            .MiscFlags = 0,
            .StructureByteStride = 0,
        };
        if (FAILED(device->CreateBuffer(&description, nullptr, &buffer))) {
            buffer = nullptr;
        }
        device->Release();
    }

    // Count the result for the progress log.
    if (buffer != nullptr) {
        created_count++;
    } else {
        failed_count++;
    }
    entry->buffers[size_class] = buffer != nullptr ? buffer : FAILED_BUFFER;
    return entry->buffers[size_class];
}


// `get_small_buffer` returns the companion that receives an upload of `filled` bytes into a
// game buffer, and creates it on first use. It returns null when the upload must go to the
// game buffer: table full, size unknown or over 4 KB, or companion creation failed.
ID3D11Buffer* get_small_buffer(ID3D11DeviceContext* context, ID3D11Resource* buffer,
                               uint32_t filled)
{
    BufferEntry* entry = find_or_add_entry(buffer);
    if (entry == nullptr) {
        return nullptr;
    }

    // Size the companion by the largest fill seen so far for this game buffer, not by the
    // current upload alone. TODO: confirm why.
    uint32_t max_filled = entry->max_filled.load(std::memory_order_relaxed);
    if (filled > max_filled) {
        entry->max_filled.store(filled, std::memory_order_relaxed);
        max_filled = filled;
    }

    int size_class = find_size_class(max_filled);
    if (max_filled == 0 || size_class < 0) {
        return nullptr;
    }

    ID3D11Buffer* small = entry->buffers[size_class];
    if (small == nullptr) {
        small = create_small_buffer(context, entry, size_class);
    }
    return small != FAILED_BUFFER ? small : nullptr;
}


// The throwaway device for the driver check. `buffer` is the constant buffer under test, and
// `staging` receives its copy for reading back on the CPU.
struct TestDevice {
    ID3D11Device* device;
    ID3D11DeviceContext* immediate;
    ID3D11DeviceContext* deferred;
    ID3D11Buffer* buffer;
    ID3D11Buffer* staging;
};


// `release_test_device` releases every object of the test device that was created.
void release_test_device(TestDevice* test)
{
    IUnknown* objects[] = {test->staging, test->buffer, test->deferred, test->immediate,
                           test->device};
    for (IUnknown* object : objects) {
        if (object != nullptr) {
            object->Release();
        }
    }
}


// `format_result` appends an `HRESULT` code in hex to a driver check message.
std::string format_result(const char* text, HRESULT result)
{
    char message[160];
    snprintf(message, sizeof message, "%s (0x%08lX)", text, static_cast<unsigned long>(result));
    return message;
}


// `is_own_context1` checks that a context object also is its own `ID3D11DeviceContext1`.
// `upload_trimmed` casts the game's context pointer to that interface directly. Calling
// `QueryInterface` on each upload would cost time, and the cast is only valid in this case.
bool is_own_context1(ID3D11DeviceContext* context, const char* name, std::string* message)
{
    char text[128];
    if (context == nullptr) {
        snprintf(text, sizeof text, "no %s context to check", name);
        *message = text;
        return false;
    }

    ID3D11DeviceContext1* context1 = nullptr;
    HRESULT result = context->QueryInterface(__uuidof(ID3D11DeviceContext1),
                                             reinterpret_cast<void**>(&context1));
    if (FAILED(result) || context1 == nullptr) {
        snprintf(text, sizeof text, "the %s context is not an ID3D11DeviceContext1", name);
        *message = text;
        return false;
    }

    // Only the pointer value is compared after the release.
    context1->Release();
    if (static_cast<void*>(context1) != static_cast<void*>(context)) {
        snprintf(text, sizeof text, "the %s context's ID3D11DeviceContext1 is a different object",
                 name);
        *message = text;
        return false;
    }
    return true;
}


// `create_test_buffer` creates a buffer of the game's buffer size for the driver check, and
// returns null on failure.
ID3D11Buffer* create_test_buffer(ID3D11Device* device, D3D11_USAGE usage, UINT bind_flags,
                                 UINT cpu_access)
{
    D3D11_BUFFER_DESC description = {
        .ByteWidth = TEST_BUFFER_BYTES,
        .Usage = usage,
        .BindFlags = bind_flags,
        .CPUAccessFlags = cpu_access,
        .MiscFlags = 0,
        .StructureByteStride = 0,
    };
    ID3D11Buffer* buffer = nullptr;
    return SUCCEEDED(device->CreateBuffer(&description, nullptr, &buffer)) ? buffer : nullptr;
}


// `read_back_matches` copies the test buffer to the CPU and checks that its updated bytes all
// hold `value`. It sets `is_read` to false when the copy cannot be mapped.
bool read_back_matches(const TestDevice& test, uint8_t value, bool* is_read)
{
    test.immediate->CopyResource(test.staging, test.buffer);
    D3D11_MAPPED_SUBRESOURCE mapped;
    *is_read = SUCCEEDED(test.immediate->Map(test.staging, 0, D3D11_MAP_READ, 0, &mapped));
    if (!*is_read) {
        return false;
    }

    const auto* contents = static_cast<const uint8_t*>(mapped.pData);
    bool is_match = true;
    for (UINT index = 0; index < TEST_FILLED_BYTES && is_match; index++) {
        is_match = contents[index] == value;
    }
    test.immediate->Unmap(test.staging, 0);
    return is_match;
}


// `check_partial_update` makes a partial DISCARD update on `context`, as `upload_trimmed`
// does, and reads the buffer back. A driver that drops the update would leave the old
// contents in place.
bool check_partial_update(const TestDevice& test, ID3D11DeviceContext* context, const char* name,
                          uint8_t value, std::string* message)
{
    // Fill the buffer with a known value, then update its first bytes with another.
    const uint8_t OLD_VALUE = 0x11;
    uint8_t old_data[TEST_BUFFER_BYTES];
    uint8_t new_data[TEST_BUFFER_BYTES];
    memset(old_data, OLD_VALUE, sizeof old_data);
    memset(new_data, value, sizeof new_data);

    D3D11_BOX box = {
        .left = 0,
        .top = 0,
        .front = 0,
        .right = TEST_FILLED_BYTES,
        .bottom = 1,
        .back = 1,
    };
    test.immediate->UpdateSubresource(test.buffer, 0, nullptr, old_data, 0, 0);
    auto* context1 = reinterpret_cast<ID3D11DeviceContext1*>(context);
    context1->UpdateSubresource1(test.buffer, 0, &box, new_data, 0, 0, D3D11_COPY_DISCARD);

    // A deferred context only records the update, and the immediate context must run it.
    if (context == test.deferred) {
        ID3D11CommandList* list = nullptr;
        HRESULT result = test.deferred->FinishCommandList(FALSE, &list);
        if (FAILED(result) || list == nullptr) {
            *message = format_result("could not finish a test command list", result);
            return false;
        }
        test.immediate->ExecuteCommandList(list, FALSE);
        list->Release();
    }

    // Read the buffer back and compare.
    bool is_read = false;
    bool is_match = read_back_matches(test, value, &is_read);
    if (!is_read) {
        *message = "could not read a test buffer back";
        return false;
    }
    if (!is_match) {
        char text[128];
        snprintf(text, sizeof text,
                 "the graphics driver ignored a partial constant-buffer update on a %s context",
                 name);
        *message = text;
        return false;
    }
    return true;
}


// `run_driver_checks` creates a throwaway device and checks that the driver supports and
// applies partial constant-buffer updates on immediate and deferred contexts. The game records
// its uploads on both kinds. On failure, `message` holds the reason.
bool run_driver_checks(TestDevice* test, std::string* message)
{
    HRESULT result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                       D3D11_SDK_VERSION, &test->device, nullptr,
                                       &test->immediate);
    if (FAILED(result) || test->device == nullptr) {
        *message = format_result("could not create a Direct3D 11 device to check the driver",
                                 result);
        return false;
    }

    // Ask the driver whether it supports partial updates (a Direct3D 11.1 option).
    D3D11_FEATURE_DATA_D3D11_OPTIONS options = {};
    result = test->device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &options,
                                               sizeof options);
    if (FAILED(result)) {
        *message = format_result("the driver did not answer the Direct3D 11.1 options query",
                                 result);
        return false;
    }
    if (!options.ConstantBufferPartialUpdate) {
        *message = "the graphics driver does not support partial constant-buffer updates";
        return false;
    }

    // A failed deferred context stays null and fails the next check.
    test->device->CreateDeferredContext(0, &test->deferred);
    if (!is_own_context1(test->immediate, "immediate", message) ||
        !is_own_context1(test->deferred, "deferred", message)) {
        return false;
    }

    // Apply a real partial update on each context.
    test->buffer = create_test_buffer(test->device, D3D11_USAGE_DEFAULT,
                                      D3D11_BIND_CONSTANT_BUFFER, 0);
    test->staging = create_test_buffer(test->device, D3D11_USAGE_STAGING, 0,
                                       D3D11_CPU_ACCESS_READ);
    if (test->buffer == nullptr || test->staging == nullptr) {
        *message = "could not create test buffers to check the driver";
        return false;
    }

    // Each check writes a different value; otherwise, a dropped deferred update could pass by
    // reading the value that the immediate check left.
    const uint8_t IMMEDIATE_VALUE = 0x22;
    const uint8_t DEFERRED_VALUE = 0x33;
    return check_partial_update(*test, test->immediate, "immediate", IMMEDIATE_VALUE, message) &&
           check_partial_update(*test, test->deferred, "deferred", DEFERRED_VALUE, message);
}


// `patch_call` replaces the game's 7-byte `UpdateSubresource` call with a 5-byte direct call
// to `target`, followed by a 2-byte NOP. The direct call pushes the same return address, and
// the routine behind `target` receives the same registers and stack arguments.
void patch_call(uint8_t* call, const uint8_t* target)
{
    const uint8_t CALL_OPCODE = 0xE8;
    const int CALL_LENGTH = 5;
    const uint8_t NOP_PREFIX = 0x66;            // 66 90: the 2-byte NOP
    const uint8_t NOP_OPCODE = 0x90;
    uint8_t patch[sizeof ORIGINAL_CALL] = {CALL_OPCODE};

    // The call displacement counts from the end of the 5-byte call.
    int32_t rel32 = static_cast<int32_t>(target - (call + CALL_LENGTH));
    memcpy(&patch[1], &rel32, sizeof rel32);
    patch[CALL_LENGTH] = NOP_PREFIX;
    patch[CALL_LENGTH + 1] = NOP_OPCODE;
    core::write_code(call, patch, sizeof patch);
}


// `matches` checks that the game code at `address` holds the expected bytes.
bool matches(const uint8_t* address, const uint8_t* bytes, size_t size)
{
    return memcmp(address, bytes, size) == 0;
}


// `ensure_jumps` places the jump stubs near the game code on first use. It returns false
// only when the trimmed-upload stub cannot be placed; a missing small-buffer stub only turns
// off small buffers.
bool ensure_jumps(const uint8_t* site)
{
    if (trimmed_jump == nullptr) {
        trimmed_jump = core::place_jump_near(site, reinterpret_cast<void*>(upload_trimmed_entry));
        if (trimmed_jump == nullptr) {
            core::write_log("No memory near the game code for the upload routine; uploads stay as "
                            "they are.");
            return false;
        }
    }

    // Both small-buffer stubs are needed; otherwise, small buffers stay off at every site.
    if (!has_small_routine) {
        small_single_jump =
            core::place_jump_near(site, reinterpret_cast<void*>(upload_small_single_entry));
        small_loop_jump =
            core::place_jump_near(site, reinterpret_cast<void*>(upload_small_loop_entry));
        has_small_routine = small_single_jump != nullptr && small_loop_jump != nullptr;
        if (!has_small_routine) {
            core::write_log("No memory near the game code for the small-buffer routine; uploads "
                            "are only trimmed.");
        }
    }
    return true;
}


// `patch_uploader` points a single-slot uploader's call at the small-buffer routine, or at the
// trimmed-upload routine when the code after the call differs from the expected bind code.
// Both routines check the settings on each upload.
void patch_uploader(const char* stage, uint8_t* call)
{
    if (!matches(call, ORIGINAL_CALL, sizeof ORIGINAL_CALL)) {
        core::write_log("The %s uploader's call does not look as expected; left alone.", stage);
        return;
    }
    if (!ensure_jumps(call)) {
        return;
    }

    // The small-buffer routine falls back to trimmed uploads, and the site counts for both.
    bool is_small = has_small_routine && matches(&call[POST_CALL_OFFSET], SINGLE_POST_CALL,
                                                 sizeof SINGLE_POST_CALL);
    uint8_t* target = is_small ? small_single_jump : trimmed_jump;
    patch_call(call, target);
    trimmed_site_count++;
    if (is_small) {
        small_site_count++;
        core::write_log("Small constant buffers for %s uploads, trimmed above 4 KB (call at "
                        "0x%llX, routine at 0x%llX).", stage, core::hex(call), core::hex(target));
    } else {
        core::write_log("Trimming %s constant-buffer uploads (call at 0x%llX, routine at 0x%llX); "
                        "its bind code differs, so no small buffers.", stage, core::hex(call),
                        core::hex(target));
    }
}


// `patch_loop_uploader` points a per-shader loop's call at the small-buffer routine. Loops are
// never trimmed: without small buffers, the call stays as it is. TODO: confirm why loops are
// not trimmed.
void patch_loop_uploader(const char* stage, uint8_t* call)
{
    bool is_expected = matches(call, ORIGINAL_CALL, sizeof ORIGINAL_CALL) &&
                       matches(&call[POST_CALL_OFFSET], LOOP_POST_CALL, sizeof LOOP_POST_CALL);
    if (!is_expected) {
        core::write_log("The %s per-shader constant-buffer loop does not look as expected; left "
                        "alone.", stage);
        return;
    }
    if (!ensure_jumps(call) || !has_small_routine) {
        return;
    }

    patch_call(call, small_loop_jump);
    small_site_count++;
    core::write_log("Small constant buffers for the %s per-shader loop (call at 0x%llX, routine "
                    "at 0x%llX).", stage, core::hex(call), core::hex(small_loop_jump));
}

}


// `check_driver` runs the driver checks on a throwaway device and releases it. `message`
// receives the result for the log.
bool check_driver(std::string* message)
{
    TestDevice test = {
        .device = nullptr,
        .immediate = nullptr,
        .deferred = nullptr,
        .buffer = nullptr,
        .staging = nullptr,
    };
    bool is_ok = run_driver_checks(&test, message);
    if (is_ok) {
        *message = "the driver supports partial constant-buffer updates";
    }
    release_test_device(&test);
    return is_ok;
}


// `install` finds the six upload sites in the game code and patches each one that matches.
// A site that is not found is logged and left alone.
void install()
{
    for (const UploaderSite& site : UPLOADERS) {
        uint8_t* found = core::find_pattern(site.signature);
        if (found == nullptr) {
            core::write_log("Could not find the %s constant-buffer uploader (unsupported game "
                            "version, or another mod changed it).", site.stage);
            continue;
        }
        patch_uploader(site.stage, found + site.call_offset);
    }

    for (const UploaderSite& site : LOOP_UPLOADERS) {
        uint8_t* found = core::find_pattern(site.signature);
        if (found == nullptr) {
            core::write_log("Could not find the %s per-shader constant-buffer loop (unsupported "
                            "game version, or another mod changed it).", site.stage);
            continue;
        }
        patch_loop_uploader(site.stage, found + site.call_offset);
    }
}


// `apply` turns trimmed uploads and small buffers on or off. The patched routines read these
// switches on each upload, and the patches stay in place. Each state is logged only for a
// routine that was installed.
void apply(bool is_trim_on, bool is_small_on, bool should_log)
{
    // Trimmed uploads ("Rendering performance fix" setting).
    is_trim_enabled = is_trim_on;
    if (trimmed_jump != nullptr && should_log) {
        if (is_trim_on) {
            core::write_log("Constant-buffer uploads to the game's buffers: only the filled part "
                            "(%d of %d uploaders).", trimmed_site_count, UPLOADER_COUNT);
        } else {
            core::write_log("Constant-buffer uploads to the game's buffers: full (vanilla).");
        }
    }

    // Small constant buffers ("Smooth loading" setting).
    is_small_enabled = is_small_on;
    if (has_small_routine && should_log) {
        if (is_small_on) {
            core::write_log("Small constant buffers: on (%d of %d upload sites).",
                            small_site_count, SITE_COUNT);
        } else {
            core::write_log("Small constant buffers: off.");
        }
    }
}


// `log_progress` logs the small-buffer counters when new companions were created since the
// last log line. The mod's progress thread calls it periodically.
void log_progress()
{
    int created = created_count;
    if (!has_small_routine || created == logged_created_count) {
        return;
    }

    // Mention failed companions only when there are some.
    logged_created_count = created;
    char failed_text[64] = "";
    int failed = failed_count;
    if (failed > 0) {
        snprintf(failed_text, sizeof failed_text, " (%d could not be created)", failed);
    }
    core::write_log("Small constant buffers: %d for %d of the game's buffers%s; %lld uploads went "
                    "to them, %lld to the game's own buffers.", created, registered_count.load(),
                    failed_text, static_cast<long long>(small_upload_count.load()),
                    static_cast<long long>(other_upload_count.load()));
}

}


// `upload_trimmed` replaces a single-slot uploader's `UpdateSubresource` call. When trimming is
// on, it uploads only the filled bytes of the shadow copy; otherwise, it makes the game's
// original call.
void upload_trimmed(ID3D11DeviceContext* context, ID3D11Resource* buffer, UINT subresource,
                    const D3D11_BOX* box, const void* source, UINT row_pitch, UINT depth_pitch,
                    uint64_t slot)
{
    // A size of 0 is unknown, and a full buffer needs no box.
    if (uploads::is_trim_enabled) {
        uint32_t filled = uploads::read_filled_size(source, slot);
        D3D11_BUFFER_DESC description;
        static_cast<ID3D11Buffer*>(buffer)->GetDesc(&description);
        if (filled != 0 && filled < description.ByteWidth) {
            D3D11_BOX filled_box = {
                .left = 0,
                .top = 0,
                .front = 0,
                .right = filled,
                .bottom = 1,
                .back = 1,
            };
            // Direct3D takes a box on a constant buffer only with DISCARD or NO_OVERWRITE, and
            // NO_OVERWRITE crashes on deferred contexts. The cast relies on the driver check:
            // there, each context object was its own `ID3D11DeviceContext1`.
            auto* context1 = reinterpret_cast<ID3D11DeviceContext1*>(context);
            context1->UpdateSubresource1(buffer, 0, &filled_box, source, 0, 0, D3D11_COPY_DISCARD);
            return;
        }
    }
    context->UpdateSubresource(buffer, subresource, box, source, row_pitch, depth_pitch);
}


// `upload_small` replaces the `UpdateSubresource` call of a single-slot uploader or a loop. It
// uploads the shadow copy into a small companion of the game buffer and puts the companion in
// `bind_buffer`, the caller's local variable. The engine then binds it through its cache.
void upload_small(ID3D11DeviceContext* context, ID3D11Resource* buffer, UINT subresource,
                  const D3D11_BOX* box, const void* source, UINT row_pitch, UINT depth_pitch,
                  uint64_t slot, ID3D11Buffer** bind_buffer, bool is_loop_site)
{
    // On a deferred context, the NVIDIA driver backs each constant-buffer update with new
    // memory the size of the whole buffer, and area changes allocated 40-50 MB at once. A full
    // update of the companion copies the first 256 bytes to 4 KB of the shadow copy.
    if (uploads::is_small_enabled && slot < uploads::SLOT_LIMIT) {
        uint32_t filled = uploads::read_filled_size(source, slot);
        ID3D11Buffer* small = uploads::get_small_buffer(context, buffer, filled);
        if (small != nullptr) {
            *bind_buffer = small;
            context->UpdateSubresource(small, 0, nullptr, source, 0, 0);
            uploads::small_upload_count++;
            return;
        }
    }

    // Without a companion, the upload goes to the game buffer: trimmed for single-slot
    // uploaders, full for loops. The caller's variable still holds the game buffer. The thunks
    // in thunks.S pass `is_loop_site` as a qword 0 or 1; as a `bool`, only its low byte is read.
    uploads::other_upload_count++;
    if (is_loop_site) {
        context->UpdateSubresource(buffer, subresource, box, source, row_pitch, depth_pitch);
    } else {
        upload_trimmed(context, buffer, subresource, box, source, row_pitch, depth_pitch, slot);
    }
}
