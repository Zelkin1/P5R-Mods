#pragma once

#include <cstdint>
#include <cstring>

#include "core/image.h"

namespace game {

constexpr const char *setup_battle_signature =
    "48 89 70 08 48 8B D9 4C 89 60 10 48 8B FA 4C 89 68 18 45 32 E4 4C 89 70 E0 4C 89 78 D8 "
    "8B 42 04 89 81 78 02 00 00";
constexpr int setup_signature_offset = 0x1D;
constexpr int start_type_load_offset = 0x400;

constexpr int start_type_offset = 2;
constexpr int encounter_offset = 4;
constexpr uint16_t normal_start = 0;
constexpr uint16_t player_advantage_start = 2;

using SetupBattleFunction = uintptr_t(uint8_t *battle, uint8_t *request);


inline uint16_t readStartType(const uint8_t *request) {
    uint16_t start_type = core::readAt<uint16_t>(request, start_type_offset);
    return start_type;
}


inline uint32_t readEncounter(const uint8_t *request) {
    uint32_t encounter = core::readAt<uint32_t>(request, encounter_offset);
    return encounter;
}


inline void writeStartType(uint8_t *request, uint16_t start_type) {
    std::memcpy(&request[start_type_offset], &start_type, sizeof start_type);
}

}
