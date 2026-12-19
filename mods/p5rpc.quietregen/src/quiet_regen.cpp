#include <windows.h>

#include <cstring>
#include <optional>
#include <span>
#include <vector>

#include "core/image.h"
#include "core/log.h"
#include "core/mod_main.h"
#include "game.h"

namespace {

constexpr size_t block_size = 8;        // each patch stays inside one aligned 8-byte block

// A found sound site, with its restore and silence bytes; only `length` bytes of each are used.
struct CodePatch {
    const char *name;
    uint8_t *address;
    size_t length;
    uint8_t original[block_size];
    uint8_t patched[block_size];
};

constinit std::vector<CodePatch> Patches;        // sites found by `mod::start`
constinit bool IsSilenceOn = false;              // the "SilenceTurnStartRecovery" setting
constinit bool IsSuspended = false;              // true while Reloaded-II suspends the mod


// `findBlockStart` returns the start of the aligned 8-byte block that contains `address`.
uint8_t *findBlockStart(const uint8_t *address) {
    return reinterpret_cast<uint8_t *>(reinterpret_cast<uintptr_t>(address) & ~(block_size - 1));
}


// `computeBlockOffset` returns the position of `address` inside its aligned 8-byte block.
size_t computeBlockOffset(const uint8_t *address) {
    return reinterpret_cast<uintptr_t>(address) & (block_size - 1);
}


// `writeAtomically` writes `bytes` with one compare-exchange on their aligned 8-byte block, so
// that running game threads never see a half-written instruction; the bytes must fit in one block.
void writeAtomically(uint8_t *address, const uint8_t *bytes, size_t length) {
    uint8_t *block = findBlockStart(address);
    size_t offset = computeBlockOffset(address);
    auto *block_value = reinterpret_cast<uint64_t *>(block);

    // The loop keeps the other bytes in the block, and retries if another writer changed
    // them between the load and the exchange.
    DWORD old_protection;
    VirtualProtect(block, block_size, PAGE_EXECUTE_READWRITE, &old_protection);
    uint64_t current = __atomic_load_n(block_value, __ATOMIC_SEQ_CST);
    uint64_t updated;
    auto *updated_bytes = reinterpret_cast<uint8_t *>(&updated);
    do {
        updated = current;
        std::memcpy(&updated_bytes[offset], bytes, length);
    } while (!__atomic_compare_exchange_n(block_value, &current, updated, false, __ATOMIC_SEQ_CST,
                                          __ATOMIC_SEQ_CST));

    // Restore the page protection; without the flush, the CPU could still run the old bytes.
    VirtualProtect(block, block_size, old_protection, &old_protection);
    FlushInstructionCache(GetCurrentProcess(), block, block_size);
}


// `setPatch` writes the silenced bytes when `is_applied` is true, and the original bytes
// otherwise. It returns false and writes nothing when the site holds neither.
bool setPatch(const CodePatch &Patch, bool is_applied) {
    const uint8_t *target = is_applied ? Patch.patched : Patch.original;
    const uint8_t *other = is_applied ? Patch.original : Patch.patched;
    if (std::memcmp(Patch.address, target, Patch.length) == 0)
        return true;

    // The search runs after every mod has started, and another mod may have patched the same
    // bytes. Writing over them would undo its change.
    if (std::memcmp(Patch.address, other, Patch.length) != 0)
        return false;

    writeAtomically(Patch.address, target, Patch.length);
    return true;
}


// `createPatch` returns the patch of `Patched` for the instruction at `address`, or nothing when
// the patch would cross an 8-byte block boundary and could not be written atomically.
[[nodiscard]] std::optional<CodePatch> createPatch(const game::SoundSite &Patched,
                                                   uint8_t *address) {

    // `writeAtomically` can only write inside one aligned block.
    size_t length = Patched.patched.size();
    size_t offset_in_block = computeBlockOffset(address);
    if (offset_in_block + length > block_size)
        return std::nullopt;

    CodePatch Patch = {
        .name = Patched.name,
        .address = address,
        .length = length,
        .original = {},
        .patched = {},
    };
    std::memcpy(Patch.original, address, length);
    std::memcpy(Patch.patched, Patched.patched.data(), length);
    return Patch;
}


// `setAllPatches` silences every site in `FoundPatches` when `is_applied` is true, and
// restores them otherwise, then logs the resulting state. A site changed by another mod is logged.
void setAllPatches(std::span<const CodePatch> FoundPatches, bool is_applied) {
    // Count the sites that end up silenced.
    int applied_count = 0;
    for (const CodePatch &Patch : FoundPatches) {
        if (setPatch(Patch, is_applied)) {
            applied_count++;
        } else {
            core::writeLog("The %s at 0x%llX was changed by something else; left alone.",
                           Patch.name, core::hex(Patch.address));
        }
    }

    // The total counts every site in `game::sound_sites`, including the ones not found at startup.
    if (is_applied) {
        core::writeLog("Turn-start recovery sound: silenced (%d of %d places).", applied_count,
                       game::sound_site_count);
    } else {
        core::writeLog("Turn-start recovery sound: vanilla.");
    }
}

}        // --------------------- END namespace ---------------------


// `mod::start` finds and records each site, and silences it when the setting is on. A site that
// is missing, or whose patch would cross an 8-byte block, is logged and skipped.
void mod::start(const core::Settings &Config) {
    IsSilenceOn = core::getBool(Config, "SilenceTurnStartRecovery");
    for (const game::SoundSite &Patched : game::sound_sites) {
        uint8_t *found = core::findPattern(Patched.signature);
        if (found == nullptr) {
            core::writeLog("Could not find the %s (unsupported game version, or another mod has "
                           "changed it); its sound stays.",
                           Patched.name);
            continue;
        }

        // The patch must fit in the 8-byte block of the site.
        std::optional<CodePatch> Patch = createPatch(Patched, &found[Patched.offset]);
        if (!Patch) {
            core::writeLog("The patch of the %s would cross an 8-byte block boundary; its sound "
                           "stays.",
                           Patched.name);
            continue;
        }

        // The checks of `setPatch` are not needed: the site holds the bytes just copied to
        // `original`, and the mod cannot be suspended before `mod::start` returns.
        Patches.push_back(*Patch);
        if (IsSilenceOn)
            writeAtomically(Patch->address, Patch->patched, Patch->length);
        core::writeLog("Found the %s at 0x%llX.", Patched.name, core::hex(Patch->address));
    }
}


// `mod::applySettings` reads the changed setting and updates every found site.
void mod::applySettings(const core::Settings &Config) {
    IsSilenceOn = core::getBool(Config, "SilenceTurnStartRecovery");
    bool is_applied = IsSilenceOn && !IsSuspended;
    setAllPatches(Patches, is_applied);
}


// `mod::setSuspended` restores the original bytes while Reloaded-II suspends the mod, and
// silences the sites again on resume when the setting is on.
void mod::setSuspended(bool is_suspended_now) {
    IsSuspended = is_suspended_now;
    bool is_applied = IsSilenceOn && !IsSuspended;
    setAllPatches(Patches, is_applied);
}
