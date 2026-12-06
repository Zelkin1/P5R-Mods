#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>

namespace core {

// A loaded module image in memory: its load address and its mapped size in bytes
// (`SizeOfImage` from the PE optional header).
struct Image {
    uint8_t* base;
    size_t size;
};

// Returns the image that `find_pattern` searches. On first use, it reads the main module
// (P5R.exe) unless `set_game_image` has set another image.
const Image& game_image();

// Sets the searched image to the PE module loaded at `base`, and reads its size from the PE
// headers. `base` must point to a mapped module.
void set_game_image(uint8_t* base);

// Returns the address of the first match of `pattern` in the whole game image, or null when
// nothing matches. `pattern` holds hex bytes separated by spaces, with "??" for any byte
// (e.g. "48 8B 05 ?? ?? ?? ??"). It must hold at least one fixed byte.
uint8_t* find_pattern(const char* pattern);


// Returns the address `offset` bytes after the start of the game image, for example to turn an
// RVA read from the game code into a pointer. `offset` is not checked against the image size.
inline uint8_t* image_address(int32_t offset)
{
    return &game_image().base[offset];
}


template <typename Value>
Value read_at(const uint8_t* base, int offset)
{
    Value value;
    memcpy(&value, &base[offset], sizeof value);
    return value;
}


// Reads a little-endian 32-bit value at `address`, which need not be aligned.
inline int32_t read_i32(const uint8_t* address)
{
    int32_t value;
    memcpy(&value, address, sizeof value);
    return value;
}


// Returns the destination of the relative call (opcode E8 and a 32-bit displacement) at
// `call`. The displacement counts from the end of the 5-byte instruction.
inline uint8_t* call_target(const uint8_t* call)
{
    const int CALL_LENGTH = 5;
    return const_cast<uint8_t*>(call) + CALL_LENGTH + read_i32(call + 1);
}


// Returns the address that the RIP-relative operand of `instruction` points to. The 32-bit
// displacement must be the last 4 bytes of the instruction, as in `mov rax, [rip + x]`, and
// counts from the end of the instruction. `instruction_length` is the full length in bytes.
inline uint8_t* rip_target(const uint8_t* instruction, int instruction_length)
{
    const uint8_t* next = instruction + instruction_length;
    return const_cast<uint8_t*>(next) + read_i32(next - sizeof(int32_t));
}


// Checks that the bytes at `address` equal `bytes`, for example to confirm that an instruction
// has the expected encoding before reading its operand.
inline bool bytes_match(const uint8_t* address, std::initializer_list<uint8_t> bytes)
{
    return memcmp(address, bytes.begin(), bytes.size()) == 0;
}

}
