#include "memory.h"

#include <windows.h>

#include <cstring>
#include <initializer_list>

namespace core {

namespace {

// 1.5 GB: the 2 GB reach of a `rel32` jump, minus a margin for the block size.
constexpr int64_t near_range = 0x60000000;
constexpr uintptr_t granule_mask = 0xFFFF;        // VirtualAlloc places blocks on 64 KB steps
constexpr size_t block_size = 0x10000;            // one 64 KB allocation step
constexpr size_t allocation_alignment = 16;
constexpr uintptr_t lowest_address = 0x10000;        // Windows never maps the first 64 KB

// Bytes handed out from the current near block, and that block; blocks are never freed.
constinit size_t NearBlockUsed = 0;
constinit uint8_t *NearBlock = nullptr;


// `computeDistance` returns the absolute difference between two addresses.
int64_t computeDistance(uintptr_t first, uintptr_t second) {
    int64_t difference = static_cast<int64_t>(first - second);
    return difference < 0 ? -difference : difference;
}


// `isWithinReach` tells whether a `rel32` jump or call at `site` can reach `address`.
bool isWithinReach(const uint8_t *site, uintptr_t address) {
    return computeDistance(address, reinterpret_cast<uintptr_t>(site)) < near_range;
}


// `tryAllocateIn` commits an executable block at the end of the free `Region` nearest `site`,
// or returns null when the block does not fit or is out of reach.
uint8_t *tryAllocateIn(const MEMORY_BASIC_INFORMATION &Region,
                       const uint8_t *site,
                       bool is_upward) {

    uintptr_t region_start = reinterpret_cast<uintptr_t>(Region.BaseAddress);
    uintptr_t region_end = region_start + Region.RegionSize;
    uintptr_t candidate;
    if (is_upward) {
        candidate = (region_start + granule_mask) & ~granule_mask;
    } else {
        candidate = (region_end - block_size) & ~granule_mask;
    }
    bool fits = candidate >= region_start && candidate + block_size <= region_end;
    if (!fits || !isWithinReach(site, candidate)) {
        return nullptr;
    }

    void *block = VirtualAlloc(reinterpret_cast<void *>(candidate), block_size,
                               MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    return static_cast<uint8_t *>(block);
}


// `allocateBlockNear` commits a free 64 KB block within `near_range` of `site`, searching
// upward from `site`, then downward; it returns null when no free region in reach fits.
uint8_t *allocateBlockNear(const uint8_t *site) {
    for (bool is_upward : {true, false}) {
        uintptr_t address = reinterpret_cast<uintptr_t>(site) & ~granule_mask;
        while (isWithinReach(site, address) && address > lowest_address) {
            MEMORY_BASIC_INFORMATION Region;
            if (VirtualQuery(reinterpret_cast<void *>(address), &Region, sizeof Region) == 0) {
                break;
            }

            // Try the region at `address`, then step to the next region in the search direction.
            if (Region.State == MEM_FREE) {
                uint8_t *block = tryAllocateIn(Region, site, is_upward);
                if (block != nullptr) {
                    return block;
                }
            }

            uintptr_t region_start = reinterpret_cast<uintptr_t>(Region.BaseAddress);
            if (is_upward) {
                address = region_start + Region.RegionSize;
            } else {
                address = region_start - 1;
            }
        }
    }
    return nullptr;
}

}        // --------------------- END namespace ---------------------


// `writeCode` copies `bytes` over game code at `address`, with the pages made writable for the
// copy, and flushes the instruction cache so that the CPU runs the new instructions.
bool writeCode(uint8_t *address, const void *bytes, size_t size) {
    DWORD old_protection;
    if (!VirtualProtect(address, size, PAGE_EXECUTE_READWRITE, &old_protection)) {
        return false;
    }

    std::memcpy(address, bytes, size);
    VirtualProtect(address, size, old_protection, &old_protection);
    FlushInstructionCache(GetCurrentProcess(), address, size);
    return true;
}


// `exchangePointer` stores `value` in a pointer `slot` that may be read-only and returns the
// previous pointer; the interlocked exchange never lets other threads read a mix of both.
void *exchangePointer(void **slot, void *value) {
    DWORD old_protection;
    VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &old_protection);
    void *previous = InterlockedExchangePointer(slot, value);
    VirtualProtect(slot, sizeof(void *), old_protection, &old_protection);
    return previous;
}


// `allocateNear` returns `size` bytes of executable memory that a `rel32` call at `site` can
// reach, or null. The mod DLL itself loads too far above P5R.exe (0x140000000) for such a call.
uint8_t *allocateNear(const uint8_t *site, size_t size) {
    size_t aligned_size = (size + allocation_alignment - 1) & ~(allocation_alignment - 1);

    // Start a new block when the current one is full or out of reach for `site`.
    bool fits = NearBlock != nullptr && NearBlockUsed + aligned_size <= block_size &&
                isWithinReach(site, reinterpret_cast<uintptr_t>(NearBlock));
    if (!fits) {
        NearBlock = allocateBlockNear(site);
        NearBlockUsed = 0;
        if (NearBlock == nullptr) {
            return nullptr;
        }
    }

    uint8_t *allocation = &NearBlock[NearBlockUsed];
    NearBlockUsed += aligned_size;
    return allocation;
}


// `placeJumpNear` writes a jump to `target` in memory that a `rel32` call at `site` can reach,
// and returns its address, or null; patched game code reaches any mod routine through it.
uint8_t *placeJumpNear(const uint8_t *site, const void *target) {
    // `jmp [rip+0]` reads its 8-byte target address right after the instruction.
    constexpr uint8_t jump_indirect[] = {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00};
    constexpr size_t target_offset = sizeof jump_indirect;
    constexpr size_t jump_size = target_offset + sizeof target;
    uint8_t *jump = allocateNear(site, jump_size);
    if (jump == nullptr) {
        return nullptr;
    }

    std::memcpy(jump, jump_indirect, sizeof jump_indirect);
    std::memcpy(&jump[target_offset], &target, sizeof target);
    FlushInstructionCache(GetCurrentProcess(), jump, jump_size);
    return jump;
}


// `retargetCall` changes the 5-byte `call rel32` at `call` to call `target` instead. It
// returns false, without changing the call, when `target` is out of `rel32` reach.
bool retargetCall(uint8_t *call, const void *target) {
    // The displacement counts from the end of the instruction: one opcode byte and `rel32`.
    constexpr int call_length = 5;
    constexpr int displacement_offset = 1;
    int64_t displacement = reinterpret_cast<const uint8_t *>(target) - &call[call_length];
    int32_t rel32 = static_cast<int32_t>(displacement);
    if (rel32 != displacement) {
        return false;
    }
    return writeCode(&call[displacement_offset], &rel32, sizeof rel32);
}

}        // --------------------- END namespace core ---------------------
