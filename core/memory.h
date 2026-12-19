#pragma once

#include <cstddef>
#include <cstdint>

// Patches to game code and data. A `call rel32` in the game reaches only 2 GB, and the mod DLL
// loads farther than that from P5R.exe; the near functions place routines and jumps in free
// memory close to a given game address (`site`) for patched calls to reach.

namespace core {

// `writeCode` copies `size` bytes over game code at `address`, then restores the page protection
// and flushes the instruction cache. It returns false when the page cannot be made writable.
bool writeCode(uint8_t *address, const void *bytes, size_t size);

// `exchangePointer` atomically replaces the pointer in `slot`, even on a read-only page, and
// returns the previous pointer. Mods use it on game function tables.
void *exchangePointer(void **slot, void *value);

// `allocateNear` returns `size` bytes of executable memory within about 1.5 GB of `site`, aligned
// to 16 bytes, or null. The memory comes from shared 64 KB blocks and is never freed.
uint8_t *allocateNear(const uint8_t *site, size_t size);

// `placeJumpNear` writes a 14-byte `jmp [rip+0]` to `target` within `rel32` reach of `site`,
// and returns its address, or null when `allocateNear` fails.
uint8_t *placeJumpNear(const uint8_t *site, const void *target);

// `retargetCall` changes the 5-byte `call rel32` at `call` to call `target`. It returns false
// when `target` is out of reach or the code cannot be written, and does not check the opcode.
bool retargetCall(uint8_t *call, const void *target);

}
