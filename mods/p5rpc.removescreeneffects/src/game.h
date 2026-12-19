#pragma once

#include <cstdint>
#include <iterator>

namespace game {

constexpr const char *camera_speed_effect_signature =
    "48 8B C4 48 89 58 08 48 89 78 10 55 48 8D 68 A1 48 81 EC D0 00 00 00 F6 41 0C 01 48 8B D9 "
    "F3 0F 10 81 30 01 00 00 F3 0F 58 81 08 03 00 00 0F 29 78 D8";

constexpr const char *camera_blur_call_signature =
    "F3 0F 59 05 ?? ?? ?? ?? C7 45 B7 00 00 00 00 F3 0F 11 75 BF F3 0F 11 4D C3 F3 0F 2C C0 C7 "
    "45 C7 01 00 00 00 66 C7 45 CB FF FF C6 45 CD FF 88 45 CE E8 ?? ?? ?? ??";
constexpr int camera_blur_call_offset = 49;
constexpr int camera_speed_effect_length = 0x642;

constexpr const char *camera_turn_call_signature =
    "C7 45 B7 00 00 80 3F C7 45 C3 01 00 00 00 66 C7 45 C7 FF FF F3 0F 2C C0 C6 45 C9 FF 88 45 "
    "CA E8 ?? ?? ?? ??";
constexpr int camera_turn_call_offset = 31;

constexpr const char *dash_filter_update_signature =
    "40 53 48 83 EC 60 48 8B 59 48 33 C9 0F 29 74 24 50 0F 28 F1 0F 29 7C 24 40 E8 ?? ?? ?? ?? "
    "48 8B C8 E8 ?? ?? ?? ?? 0F B7 53 20";

constexpr const char *dash_blur_call_signature =
    "C7 44 24 34 FF FF FF C0 F3 0F 10 05 ?? ?? ?? ?? F3 0F 11 4C 24 24 F3 0F 11 7C 24 28 F3 0F "
    "11 44 24 2C E8 ?? ?? ?? ??";
constexpr int dash_blur_call_offset = 34;
constexpr int dash_filter_update_length = 0x1E2;

constexpr const char *security_effect_draw_signature =
    "48 8B C4 53 55 56 57 41 54 41 55 41 56 41 57 48 81 EC A8 01 00 00 48 8B 69 48 45 33 E4 0F "
    "29 70 A8 0F 29 78 98 44 0F 29 40 88 F6 85 94 00 00 00 01";

constexpr int flag_check_call_offset = 0x16E;
constexpr int counts_load_offset = 0x1A8;
constexpr int counts_displacement_offset = 3;
constexpr int level_compare_offset = 0x1AF;
constexpr uint32_t second_meter_flag = 0x50000016;
constexpr int security_count = 0x83;
constexpr int second_security_count = 0x87;
constexpr int32_t low_security_limit = 60;
constexpr uint8_t call_opcode = 0xE8;

constexpr const char *effect_name_signature =
    "8B C1 48 8D 0D ?? ?? ?? ?? 48 8D 04 80 48 03 C0 48 8B 04 C1 C3";
constexpr int table_lea_offset = 2;
constexpr int table_lea_length = 7;
constexpr int effect_class_size = 0x50;
constexpr int class_submit_offset = 8;
constexpr int noise_blur_class_index = 3;
constexpr char noise_blur_class_name[] =
    "\xE3\x83\x8E\xE3\x82\xA4\xE3\x82\xBA\xE3\x83\x96\xE3\x83\xA9\xE3\x83\xBC";

struct BlurEffect {
    const char *name;
    const char *function_signature;
    const char *call_signature;
    int call_offset;
    int length;
};

constexpr BlurEffect blur_effects[] = {
    {
        .name = "sprint camera effect",
        .function_signature = camera_speed_effect_signature,
        .call_signature = camera_blur_call_signature,
        .call_offset = camera_blur_call_offset,
        .length = camera_speed_effect_length,
    },
    {
        .name = "target-point leap effect",
        .function_signature = dash_filter_update_signature,
        .call_signature = dash_blur_call_signature,
        .call_offset = dash_blur_call_offset,
        .length = dash_filter_update_length,
    },
};

constexpr int blur_effect_count = std::ssize(blur_effects);
constexpr int sprint_effect_index = 0;

using CameraSpeedEffectFunction = intptr_t(intptr_t camera, intptr_t unused, float frame_time);
using DashFilterUpdateFunction = intptr_t(intptr_t task, float frame_time);
using SubmitBlurFunction = intptr_t(intptr_t parameters);
using SecurityEffectDrawFunction = intptr_t(intptr_t task);
using FlagCheckFunction = bool(uint32_t flag);
using NoiseBlurSubmitFunction = intptr_t(const uint8_t *parameters);

}
