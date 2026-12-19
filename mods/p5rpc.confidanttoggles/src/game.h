#pragma once

namespace game {

constexpr const char *cmm_check_enable_func_signature =
    "40 53 55 56 41 54 41 56 48 83 EC 20 4C 8B 35 ?? ?? ?? ?? 41 BC 01 00 00 00 48 63 E9 45 0F "
    "B7 CC 45 8B 5E 10 47 8B 54 33 08";
constexpr int not_unlocked = 0;

constexpr const char *get_showtime_index_signature =
    "48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 4C 89 64 24 20 55 41 56 41 57 48 8B EC 48 83 "
    "EC 40 44 8B 35 ?? ?? ?? ?? 4C 8D 55 C2 41 BC 01 00 00 00 C7 45 C0 03 00 04 00 33 DB C7 45 "
    "C4 05 01 00 30";
constexpr int no_showtime = -1;

constexpr const char *futaba_takeover_roll_signature =
    "44 8B C0 B8 1F 85 EB 51 41 F7 E0 C1 EA 05 6B CA 64 44 2B C1 44 3B C3 73 ?? B3 01 EB ?? 32 DB";
constexpr int futaba_takeover_mov_offset = 25;
constexpr int mov_immediate_index = 1;

using CmmCheckEnableFunction = int(int function_id);
using GetShowtimeIndexFunction = int(int unit_a, int unit_b);

}
