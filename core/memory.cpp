#include "memory.h"

#include <windows.h>

#include <cstring>
#include <initializer_list>

namespace core {

namespace {

// A `rel32` displacement reaches 2 GB either way. The 1.5 GB limit leaves a margin for the
// block size and the instruction length.
const int64_t NEAR_RANGE = 0x60000000;
const uintptr_t GRANULE_MASK = 0xFFFF;              // VirtualAlloc places blocks on 64 KB steps
const size_t BLOCK_SIZE = 0x10000;                  // one 64 KB allocation step
const size_t ALLOCATION_ALIGNMENT = 16;
const uintptr_t LOWEST_ADDRESS = 0x10000;           // Windows never maps the first 64 KB

// `allocate_near` hands out pieces of `near_block` in order, and `near_block_used` counts the
// bytes handed out. A block is never freed, even after `allocate_near` moves to a new one.
uint8_t* near_block = nullptr;
size_t near_block_used = 0;


// `compute_distance` returns the absolute difference between two addresses.
int64_t compute_distance(uintptr_t first, uintptr_t second)
{
    int64_t difference = static_cast<int64_t>(first - second);
    return difference < 0 ? -difference : difference;
}


// `is_within_reach` tells whether a `rel32` jump or call at `site` can reach `address`.
bool is_within_reach(const uint8_t* site, uintptr_t address)
{
    return compute_distance(address, reinterpret_cast<uintptr_t>(site)) < NEAR_RANGE;
}


// `try_allocate_in` commits one executable block inside the free `region`, at its low end
// when the search goes upward and at its high end otherwise. This end is the one closest to
// `site`. It returns null when the block does not fit or is out of reach.
uint8_t* try_allocate_in(const MEMORY_BASIC_INFORMATION& region, const uint8_t* site,
                         bool is_upward)
{
    uintptr_t region_start = reinterpret_cast<uintptr_t>(region.BaseAddress);
    uintptr_t region_end = region_start + region.RegionSize;
    uintptr_t candidate;
    if (is_upward) {
        candidate = (region_start + GRANULE_MASK) & ~GRANULE_MASK;
    } else {
        candidate = (region_end - BLOCK_SIZE) & ~GRANULE_MASK;
    }
    bool fits = candidate >= region_start && candidate + BLOCK_SIZE <= region_end;
    if (!fits || !is_within_reach(site, candidate)) {
        return nullptr;
    }

    void* block = VirtualAlloc(reinterpret_cast<void*>(candidate), BLOCK_SIZE,
                               MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    return static_cast<uint8_t*>(block);
}


// `allocate_block_near` finds and commits a free 64 KB block within `NEAR_RANGE` of `site`.
// It walks the memory regions upward from `site`, then downward, and returns null when no
// free region in reach can hold the block.
uint8_t* allocate_block_near(const uint8_t* site)
{
    for (bool is_upward : {true, false}) {
        uintptr_t address = reinterpret_cast<uintptr_t>(site) & ~GRANULE_MASK;
        while (is_within_reach(site, address) && address > LOWEST_ADDRESS) {
            MEMORY_BASIC_INFORMATION region;
            if (VirtualQuery(reinterpret_cast<void*>(address), &region, sizeof region) == 0) {
                break;
            }

            // Try the region at `address`, then step to the next region in the search direction.
            if (region.State == MEM_FREE) {
                uint8_t* block = try_allocate_in(region, site, is_upward);
                if (block != nullptr) {
                    return block;
                }
            }

            uintptr_t region_start = reinterpret_cast<uintptr_t>(region.BaseAddress);
            if (is_upward) {
                address = region_start + region.RegionSize;
            } else {
                address = region_start - 1;
            }
        }
    }
    return nullptr;
}

}


// `write_code` copies `bytes` over game code at `address`. It makes the pages writable for the
// copy, restores their protection, and flushes the instruction cache. Without the flush, the
// CPU could still run the old instructions.
bool write_code(uint8_t* address, const void* bytes, size_t size)
{
    DWORD old_protection;
    if (!VirtualProtect(address, size, PAGE_EXECUTE_READWRITE, &old_protection)) {
        return false;
    }

    memcpy(address, bytes, size);
    VirtualProtect(address, size, old_protection, &old_protection);
    FlushInstructionCache(GetCurrentProcess(), address, size);
    return true;
}


// `exchange_pointer` stores `value` in a pointer `slot` that may be read-only, and returns the
// previous pointer. The interlocked exchange lets other threads read either the old pointer
// or the new one, never a mix of both.
void* exchange_pointer(void** slot, void* value)
{
    DWORD old_protection;
    VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old_protection);
    void* previous = InterlockedExchangePointer(slot, value);
    VirtualProtect(slot, sizeof(void*), old_protection, &old_protection);
    return previous;
}


// `allocate_near` returns `size` bytes of executable memory that a `rel32` call or jump at
// `site` can reach, or null when no free memory is in reach. A patched call cannot reach the
// mod DLL itself: P5R.exe always loads at 0x140000000, and the DLLs load far above it.
uint8_t* allocate_near(const uint8_t* site, size_t size)
{
    size_t aligned_size = (size + ALLOCATION_ALIGNMENT - 1) & ~(ALLOCATION_ALIGNMENT - 1);

    // Start a new block when the current one is full or out of reach for `site`.
    bool fits = near_block != nullptr && near_block_used + aligned_size <= BLOCK_SIZE &&
                is_within_reach(site, reinterpret_cast<uintptr_t>(near_block));
    if (!fits) {
        near_block = allocate_block_near(site);
        near_block_used = 0;
        if (near_block == nullptr) {
            return nullptr;
        }
    }

    uint8_t* allocation = &near_block[near_block_used];
    near_block_used += aligned_size;
    return allocation;
}


// `place_jump_near` writes a jump to `target` in memory that a `rel32` call or jump at `site`
// can reach, and returns its address, or null when no memory is in reach. Patched game code
// can then reach a mod routine at any address through this jump.
uint8_t* place_jump_near(const uint8_t* site, const void* target)
{
    // `jmp [rip+0]` reads its 8-byte target address right after the instruction.
    const uint8_t JUMP_INDIRECT[] = {0xFF, 0x25, 0x00, 0x00, 0x00, 0x00};
    const size_t TARGET_OFFSET = sizeof JUMP_INDIRECT;
    const size_t JUMP_SIZE = TARGET_OFFSET + sizeof target;
    uint8_t* jump = allocate_near(site, JUMP_SIZE);
    if (jump == nullptr) {
        return nullptr;
    }

    memcpy(jump, JUMP_INDIRECT, sizeof JUMP_INDIRECT);
    memcpy(&jump[TARGET_OFFSET], &target, sizeof target);
    FlushInstructionCache(GetCurrentProcess(), jump, JUMP_SIZE);
    return jump;
}


// `retarget_call` changes the 5-byte `call rel32` at `call` to call `target` instead. It
// returns false, without changing the call, when `target` is out of `rel32` reach.
bool retarget_call(uint8_t* call, const void* target)
{
    // The displacement counts from the end of the instruction: one opcode byte and `rel32`.
    const int CALL_LENGTH = 5;
    const int DISPLACEMENT_OFFSET = 1;
    int64_t displacement = reinterpret_cast<const uint8_t*>(target) - &call[CALL_LENGTH];
    int32_t rel32 = static_cast<int32_t>(displacement);
    if (rel32 != displacement) {
        return false;
    }
    return write_code(&call[DISPLACEMENT_OFFSET], &rel32, sizeof rel32);
}

}
