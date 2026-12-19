#pragma once

#include <cstdint>
#include <iterator>
#include <span>

namespace game {

constexpr uint8_t five_byte_nop[] = {0x0F, 0x1F, 0x44, 0x00, 0x00};
constexpr uint8_t jmp_short_opcode[] = {0xEB};

struct SoundSite {
    const char *name;
    const char *signature;
    int offset;
    std::span<const uint8_t> patched;
};

constexpr SoundSite sound_sites[] = {
    {
        .name = "turn-start recovery #1",
        .signature = "66 0F 6E 45 00 0F 5B C0 F3 0F 59 43 0C F3 0F 2C C0 89 45 00 B9 07 01 00 00 "
                     "E8 ?? ?? ?? ?? 48 8D 95 60 01 00 00 48 8B CE",
        .offset = 25,
        .patched = five_byte_nop,
    },
    {
        .name = "turn-start recovery #2",
        .signature = "66 0F 6E 85 50 06 00 00 0F 5B C0 F3 0F 59 43 0C F3 0F 2C C0 89 85 50 06 00 "
                     "00 B9 07 01 00 00 E8 ?? ?? ?? ?? 48 8D 55 28 48 8B CE",
        .offset = 31,
        .patched = five_byte_nop,
    },
    {
        .name = "turn-start recovery #3",
        .signature = "48 8B 3D ?? ?? ?? ?? 48 85 FF 74 2C 8B 57 08 45 33 C9 8B 4F 04 41 B8 07 01 "
                     "00 00 C6 44 24 28 01",
        .offset = 10,
        .patched = jmp_short_opcode,
    },
};

constexpr int sound_site_count = std::ssize(sound_sites);

}
