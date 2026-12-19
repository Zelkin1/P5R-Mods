#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>

namespace core {

// A loaded module image: its load address and its mapped size (`SizeOfImage`) in bytes.
struct Image {
    uint8_t *base;
    size_t size;
};

// Returns the image that `findPattern` searches. On first use, it reads the main module
// (P5R.exe) unless `setGameImage` has set another image.
const Image &gameImage();

// Sets the searched image to the PE module loaded at `base`, and reads its size from the PE
// headers. `base` must point to a mapped module.
void setGameImage(uint8_t *base);

// `findPattern` returns the first match of `pattern` in the game image, or null. `pattern` holds
// hex bytes with "??" for any byte (e.g. "48 8B 05 ?? ??"), with at least one fixed byte.
uint8_t *findPattern(const char *pattern);


// Returns the address `offset` bytes after the start of the game image, for example to turn an
// RVA read from the game code into a pointer. `offset` is not checked against the image size.
inline uint8_t *imageAddress(int32_t offset) {
    return &gameImage().base[offset];
}


template <typename Value> Value readAt(const uint8_t *base, int offset) {
    Value value;
    std::memcpy(&value, &base[offset], sizeof value);
    return value;
}


// Reads a little-endian 32-bit value at `address`, which need not be aligned.
inline int32_t readI32(const uint8_t *address) {
    int32_t value;
    std::memcpy(&value, address, sizeof value);
    return value;
}


// Returns the destination of the relative call (opcode E8 and a 32-bit displacement) at
// `call`. The displacement counts from the end of the 5-byte instruction.
inline uint8_t *callTarget(const uint8_t *call) {
    constexpr int call_length = 5;
    return const_cast<uint8_t *>(call) + call_length + readI32(call + 1);
}


// `ripTarget` returns the address that the RIP-relative operand of `instruction` points to; the
// displacement must be the final 4 of its `instruction_length` bytes, as in `mov rax, [rip + x]`.
inline uint8_t *ripTarget(const uint8_t *instruction, int instruction_length) {
    const uint8_t *next = instruction + instruction_length;
    return const_cast<uint8_t *>(next) + readI32(next - sizeof(int32_t));
}


// Checks that the bytes at `address` equal `bytes`, for example to confirm that an instruction
// has the expected encoding before reading its operand.
inline bool bytesMatch(const uint8_t *address, std::initializer_list<uint8_t> bytes) {
    return std::memcmp(address, bytes.begin(), bytes.size()) == 0;
}

}
