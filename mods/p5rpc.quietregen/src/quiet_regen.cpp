#include <windows.h>

#include <cstring>
#include <vector>

#include "core/image.h"
#include "core/log.h"
#include "core/mod_main.h"

namespace {

// How a site is silenced. `NOP_CALL` replaces the 5-byte call to the sound function with a
// 5-byte NOP. `JUMP_OVER` turns a short `je` into a `jmp` that always skips the sound call.
enum class PatchKind {
    NOP_CALL,
    JUMP_OVER,
};

// A place in the game code that plays the turn-start recovery sound. `offset` is the position
// of the patched instruction in `signature`, and `name` is used in log lines.
struct Site {
    const char* name;
    const char* signature;
    int offset;
    PatchKind kind;
};

// The three places that play the recovery sound at the start of a turn. Each one loads the
// value 0x107 before the sound call (`mov ecx` in the first two, `mov r8d` in the third).
// TODO: confirm that 0x107 is the sound ID.
const Site SITES[] = {
    {
        .name = "turn-start recovery #1",
        .signature = "66 0F 6E 45 00 0F 5B C0 F3 0F 59 43 0C F3 0F 2C C0 89 45 00 B9 07 01 00 00 "
                     "E8 ?? ?? ?? ?? 48 8D 95 60 01 00 00 48 8B CE",
        .offset = 25,
        .kind = PatchKind::NOP_CALL,
    },
    {
        .name = "turn-start recovery #2",
        .signature = "66 0F 6E 85 50 06 00 00 0F 5B C0 F3 0F 59 43 0C F3 0F 2C C0 89 85 50 06 00 "
                     "00 B9 07 01 00 00 E8 ?? ?? ?? ?? 48 8D 55 28 48 8B CE",
        .offset = 31,
        .kind = PatchKind::NOP_CALL,
    },
    {
        .name = "turn-start recovery #3",
        .signature = "48 8B 3D ?? ?? ?? ?? 48 85 FF 74 2C 8B 57 08 45 33 C9 8B 4F 04 41 B8 07 01 "
                     "00 00 C6 44 24 28 01",
        .offset = 10,
        .kind = PatchKind::JUMP_OVER,
    },
};

const int SITE_COUNT = sizeof SITES / sizeof SITES[0];
const size_t BLOCK_SIZE = 8;               // each patch stays inside one aligned 8-byte block
const uint8_t CALL_OPCODE = 0xE8;          // `call rel32`
const uint8_t JE_SHORT_OPCODE = 0x74;      // `je rel8`
const uint8_t JMP_SHORT_OPCODE = 0xEB;     // `jmp rel8`

// The recommended 5-byte NOP (`nop dword ptr [rax+rax*1+0]`). It replaces the call with one
// instruction; with five 1-byte NOPs, a thread paused between them would run a broken
// instruction once the call is restored.
const uint8_t NOP5[] = {0x0F, 0x1F, 0x44, 0x00, 0x00};

// A found site, with the bytes that restore it (`original`) and the bytes that silence it
// (`patched`). Only the first `length` bytes of each array are used.
struct CodePatch {
    const char* name;
    uint8_t* address;
    size_t length;
    uint8_t original[BLOCK_SIZE];
    uint8_t patched[BLOCK_SIZE];
};

std::vector<CodePatch> patches;     // sites found by `mod::start`
bool is_silence_on = false;         // the "SilenceTurnStartRecovery" setting
bool is_suspended = false;          // true while Reloaded-II suspends the mod


// `holds` tells whether the patch site currently contains `bytes`.
bool holds(const CodePatch& patch, const uint8_t* bytes)
{
    return memcmp(patch.address, bytes, patch.length) == 0;
}


// `find_block_start` returns the start of the aligned 8-byte block that contains `address`.
uint8_t* find_block_start(const uint8_t* address)
{
    return reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(address) & ~(BLOCK_SIZE - 1));
}


// `compute_block_offset` returns the position of `address` inside its aligned 8-byte block.
size_t compute_block_offset(const uint8_t* address)
{
    return reinterpret_cast<uintptr_t>(address) & (BLOCK_SIZE - 1);
}


// `is_silence_active` tells whether the patches should be applied: the setting is on and
// Reloaded-II has not suspended the mod.
bool is_silence_active()
{
    return is_silence_on && !is_suspended;
}


// `write_atomically` writes `bytes` at `address` with one atomic compare-exchange on the
// aligned 8-byte block. Game threads may run this code during the write, and a split write
// could let them run a half-written instruction. The bytes must not cross a block boundary.
void write_atomically(uint8_t* address, const uint8_t* bytes, size_t length)
{
    uint8_t* block = find_block_start(address);
    size_t offset = compute_block_offset(address);
    auto* block_value = reinterpret_cast<uint64_t*>(block);

    // The loop keeps the other bytes in the block, and retries if another writer changed
    // them between the load and the exchange.
    DWORD old_protection;
    VirtualProtect(block, BLOCK_SIZE, PAGE_EXECUTE_READWRITE, &old_protection);
    uint64_t current = __atomic_load_n(block_value, __ATOMIC_SEQ_CST);
    uint64_t updated;
    auto* updated_bytes = reinterpret_cast<uint8_t*>(&updated);
    do {
        updated = current;
        memcpy(&updated_bytes[offset], bytes, length);
    } while (!__atomic_compare_exchange_n(block_value, &current, updated, false,
                                          __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));

    // Restore the page protection; without the flush, the CPU could still run the old bytes.
    VirtualProtect(block, BLOCK_SIZE, old_protection, &old_protection);
    FlushInstructionCache(GetCurrentProcess(), block, BLOCK_SIZE);
}


// `set_patch` writes the silenced bytes when `is_applied` is true, and the original bytes
// otherwise. It returns false and writes nothing when the site holds neither.
bool set_patch(const CodePatch& patch, bool is_applied)
{
    // The search runs after every mod has started, and another mod may have patched the same
    // bytes. Writing over them would undo its change.
    if (!holds(patch, patch.original) && !holds(patch, patch.patched)) {
        return false;
    }

    // Write only when the site does not hold the target bytes yet.
    const uint8_t* target = is_applied ? patch.patched : patch.original;
    if (!holds(patch, target)) {
        write_atomically(patch.address, target, patch.length);
    }
    return true;
}


// `create_patch` fills `patch` for the instruction at `address`. It returns false when the
// instruction does not match the site kind, or when the patch would cross an 8-byte block
// boundary and could not be written atomically.
bool create_patch(const Site& site, uint8_t* address, CodePatch* patch)
{
    patch->name = site.name;
    patch->address = address;

    // The opcode check is a safeguard: a wrong `offset` in `SITES` would otherwise patch the
    // middle of another instruction.
    if (site.kind == PatchKind::NOP_CALL && address[0] == CALL_OPCODE) {
        patch->length = sizeof NOP5;
        memcpy(patch->original, address, sizeof NOP5);
        memcpy(patch->patched, NOP5, sizeof NOP5);
    } else if (site.kind == PatchKind::JUMP_OVER && address[0] == JE_SHORT_OPCODE) {
        patch->length = 1;
        patch->original[0] = JE_SHORT_OPCODE;
        patch->patched[0] = JMP_SHORT_OPCODE;
    } else {
        return false;
    }

    // `write_atomically` can only write inside one aligned block.
    size_t offset_in_block = compute_block_offset(address);
    return offset_in_block + patch->length <= BLOCK_SIZE;
}


// `apply_patch` silences the site when the setting is on and the mod is not suspended, and
// restores the original bytes otherwise. A site changed by another mod is logged and left alone.
void apply_patch(const CodePatch& patch)
{
    if (!set_patch(patch, is_silence_active())) {
        core::write_log("The %s at 0x%llX was changed by something else; left alone.", patch.name,
                        core::hex(patch.address));
    }
}


// `apply_all_patches` updates every found site after a setting change, a suspend, or a resume,
// then logs the resulting state.
void apply_all_patches()
{
    // Count the sites that end up silenced.
    int applied_count = 0;
    for (const CodePatch& patch : patches) {
        apply_patch(patch);
        if (holds(patch, patch.patched)) {
            applied_count++;
        }
    }

    // The total counts every site in `SITES`, including the ones not found at startup.
    if (is_silence_active()) {
        core::write_log("Turn-start recovery sound: silenced (%d of %d places).", applied_count,
                        SITE_COUNT);
    } else {
        core::write_log("Turn-start recovery sound: vanilla.");
    }
}

}


// `mod::start` finds each site in the game code, records it, and silences it when the setting
// is on. A site that is missing or does not match is logged and skipped; its sound stays.
void mod::start(const core::Settings& settings)
{
    is_silence_on = settings.get_bool("SilenceTurnStartRecovery");
    for (const Site& site : SITES) {
        uint8_t* found = core::find_pattern(site.signature);
        if (found == nullptr) {
            core::write_log("Could not find the %s (unsupported game version, or another mod has "
                            "changed it); its sound stays.", site.name);
            continue;
        }

        // Check the instruction at the site offset.
        CodePatch patch;
        if (!create_patch(site, &found[site.offset], &patch)) {
            core::write_log("The %s does not look as expected; its sound stays.", site.name);
            continue;
        }

        // Keep the site for later setting changes, suspends, and resumes.
        patches.push_back(patch);
        apply_patch(patch);
        core::write_log("Found the %s at 0x%llX.", site.name, core::hex(patch.address));
    }
}


// `mod::apply_settings` reads the changed setting and updates every found site.
void mod::apply_settings(const core::Settings& settings)
{
    is_silence_on = settings.get_bool("SilenceTurnStartRecovery");
    apply_all_patches();
}


// `mod::set_suspended` restores the original bytes while Reloaded-II suspends the mod, and
// silences the sites again on resume when the setting is on.
void mod::set_suspended(bool is_suspended_now)
{
    is_suspended = is_suspended_now;
    apply_all_patches();
}
