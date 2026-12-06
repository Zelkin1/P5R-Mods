#pragma once

#include <cstddef>
#include <cstdint>

// Patches to game code and data. A `call rel32` in the game reaches only 2 GB, and the mod DLL
// loads farther than that from P5R.exe; the near functions place routines and jumps in free
// memory close to a given game address (`site`) for patched calls to reach.

namespace core {

// `write_code` copies `size` bytes over game code at `address`, then restores the page protection
// and flushes the instruction cache. It returns false when the page cannot be made writable.
bool write_code(uint8_t* address, const void* bytes, size_t size);

// `exchange_pointer` atomically replaces the pointer in `slot`, even on a read-only page, and
// returns the previous pointer. Mods use it on game function tables.
void* exchange_pointer(void** slot, void* value);

// `allocate_near` returns `size` bytes of executable memory, aligned to 16 bytes and within about
// 1.5 GB of `site`, or null when no free memory is close enough. Allocations come from shared
// 64 KB blocks and are never freed.
uint8_t* allocate_near(const uint8_t* site, size_t size);

// `place_jump_near` writes a 14-byte `jmp [rip+0]` to `target` near `site` and returns its
// address, or null when `allocate_near` fails. A patched game call can reach the jump with a
// 32-bit displacement and the jump can reach any address.
uint8_t* place_jump_near(const uint8_t* site, const void* target);

// `retarget_call` changes the 5-byte `call rel32` at `call` to call `target`. It returns false
// when `target` is out of reach or the code cannot be written, and does not check the opcode.
bool retarget_call(uint8_t* call, const void* target);

}
