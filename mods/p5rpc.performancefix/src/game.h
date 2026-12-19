#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>

#include "core/image.h"

namespace game {

constexpr const char *slot_release_signature =
    "42 83 7C 36 08 02 75 0F 4A 8B 8C 36 28 02 00 00 E8 ?? ?? ?? ?? EB 0D 4A 8B 8C 36 20 02 00 00 "
    "E8 ?? ?? ?? ?? 4A 8B 8C 36 30 02 00 00";
constexpr int release_call_offset = 0x1F;

constexpr const char *release_async_signature =
    "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 49 8B F0 48 8B EA 48 8B D9 48 85 "
    "C9 75 12 44 8D 41 FE 48 8D 15 ?? ?? ?? ?? E8 ?? ?? ?? ?? EB 33 48 83 C1 40 E8";

constexpr const char *release_signature =
    "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B D9 48 85 C9 75 15 44 8D 41 FE 48 8D 15 ?? "
    "?? ?? ?? E8 ?? ?? ?? ?? E9 ?? ?? ?? ?? 48 8B 71 20 33 FF EB 35 E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? "
    "B9 0A 00 00 00 E8";

constexpr int slot_type_offset = 8;
constexpr int32_t slot_type_files = 0;

constexpr const char *execute_main_signature =
    "48 83 EC 28 E8 ?? ?? ?? ?? 33 C0 48 83 C4 28 C3 48 83 EC 28 FF 05 ?? ?? ?? ?? 33 C9 E8";
constexpr int server_call_offset = 4;
constexpr int server_step_offset = 0x10;
constexpr int threaded_call_offset = 0x11;

constexpr const char *register_signature = "BA 05 00 00 00 48 8D 0D ?? ?? ?? ?? E8";
constexpr int register_lea_offset = 5;
constexpr int lea_length = 7;
constexpr int thread_model_own_thread = 0;

constexpr const char *wait_signature =
    "48 8B FA 48 8B D9 EB 12 E8 ?? ?? ?? ?? B9 01 00 00 00 E8 ?? ?? ?? ?? 48 8B CB 48 8D 54 24 38 "
    "E8 ?? ?? ?? ?? 8B 44 24 38 83 F8 01 74";
constexpr int sleep_call_offset = 0x12;

constexpr const char *dispatcher_signature =
    "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 20 48 8B 81 00 02 00 00 "
    "48 8B D9 4C 63 71 28 42 0F B7 4C B0 02 48 8B 83 E0 01 00 00 F6 40 18 01 74 04 66 C1 C1 08 0F "
    "BF E9 4C 8D 3D ?? ?? ?? ?? 8B F5 C6 43 5F 06 C1 FE 0C 81 E5 FF 0F 00 00 83 E6 0F 48 89 1D ?? "
    "?? ?? ??";
constexpr int module_table_lea_offset = 0x40;
constexpr int current_script_mov_offset = 0x59;
constexpr int rip_instruction_length = 7;

constexpr int index_offset = 0x28;
constexpr int header_offset = 0x1E0;
constexpr int code_offset = 0x200;
constexpr int swap_flag_offset = 0x18;

constexpr uint16_t op_comm = 8;
constexpr uint16_t op_call = 11;
constexpr uint16_t op_goto = 13;
constexpr uint16_t op_eq = 22;
constexpr uint16_t op_if = 28;
constexpr uint16_t op_pushis = 29;
constexpr uint16_t op_pushlix = 30;
constexpr uint16_t fade_id = 0x11A0;
constexpr uint16_t fadeout_id = 0x0008;
constexpr uint16_t fade_sync_id = 0x000A;

constexpr int choice_count = 6;
constexpr int choice_length = 6;
constexpr int local_push_index = 2;
constexpr int plain_fade_first_argument = 2;
constexpr int plain_fade_second_argument = 10;

constexpr int field_module = 1;
constexpr int max_function_count = 0x1000;
constexpr int script_argument_count = 1;

constexpr uint8_t original_call[] = {0x41, 0xFF, 0x92, 0x80, 0x01, 0x00, 0x00};
constexpr size_t post_call_offset = sizeof original_call;

constexpr uint8_t single_post_call[] = {0x48, 0x8B, 0x47, 0x08, 0x48, 0x8B, 0x4C,
                                        0x24, 0x50, 0x48, 0x39, 0x4C, 0xE8, 0x08};
constexpr uint8_t loop_post_call[] = {0x48, 0x8B, 0x46, 0x08, 0x48, 0x8B, 0x4C,
                                      0x24, 0x70, 0x48, 0x39, 0x4C, 0xF8, 0x08};

constexpr int size_word_offset = 0x18804;
constexpr int size_word_step = 0x1BFE;

struct UploaderSite {
    const char *stage;
    const char *signature;
    int call_offset;
};

constexpr UploaderSite uploaders[] = {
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

constexpr UploaderSite loop_uploaders[] = {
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

constexpr int uploader_count = std::ssize(uploaders);
constexpr int uploader_site_count = uploader_count + std::ssize(loop_uploaders);

using ScriptHandler = int (*)();

struct FunctionEntry {
    ScriptHandler handler;
    int32_t argument_count;
    const char *name;
};
static_assert(sizeof(FunctionEntry) == 24);
static_assert(offsetof(FunctionEntry, argument_count) == 8);
static_assert(offsetof(FunctionEntry, name) == 16);

struct FunctionTable {
    FunctionEntry *entries;
    int32_t count;
};
static_assert(sizeof(FunctionTable) == 16);

using ReleaseAsyncFunction = void (*)(void *acb, void *callback, void *object);
using ReleaseFunction = void (*)(void *acb);
using VoidFunction = void (*)();
using IntFunction = int (*)();


inline int32_t readSlotType(const uint8_t *slot) {
    int32_t slot_type = core::readI32(&slot[slot_type_offset]);
    return slot_type;
}


inline const uint32_t *readScriptCode(const uint8_t *script) {
    auto *code = core::readAt<const uint32_t *>(script, code_offset);
    return code;
}


inline const uint8_t *readScriptHeader(const uint8_t *script) {
    auto *header = core::readAt<const uint8_t *>(script, header_offset);
    return header;
}


inline int readInstructionIndex(const uint8_t *script) {
    int index = core::readAt<int32_t>(script, index_offset);
    return index;
}


inline bool isScriptSwapped(const uint8_t *header) {
    bool is_swapped = (header[swap_flag_offset] & 1) != 0;
    return is_swapped;
}


inline uint32_t readFilledSize(const void *source, uint64_t slot) {
    const auto *bytes = static_cast<const uint8_t *>(source);
    int64_t offset = size_word_offset - static_cast<int64_t>(slot) * size_word_step;
    uint16_t size;
    std::memcpy(&size, &bytes[offset], sizeof size);
    return size;
}

}
