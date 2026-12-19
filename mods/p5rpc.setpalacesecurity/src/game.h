#pragma once

#include <cstddef>
#include <cstdint>

#include "core/image.h"

namespace game {

constexpr const char *set_alert_signature =
    "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 33 DB 48 63 F1 8B FA 85 D2 79 04 8B FB EB 0A "
    "B8 64 00 00 00 3B F8 0F 4F F8 B9 50 00 00 20 E8";
constexpr int flag_check_call_offset = 0x2D;
constexpr int counts_load_offset = 0x66;
constexpr int counts_displacement_offset = 4;
constexpr int meter_owner_load_offset = 0x6E;
constexpr int meter_load_offset = 0x75;
constexpr int mov_rip_length = 7;

constexpr const char *set_count_signature =
    "4C 8D 0D ?? ?? ?? ?? 33 C0 4D 8B C1 0F 1F 40 00 41 39 08 74 ?? FF C0 49 83 C0 08 83 F8 02 "
    "72 ?? 48 63 C1 48 8D 0D ?? ?? ?? ?? 89 94 81";

constexpr const char *refresh_alert_hud_signature =
    "40 57 48 83 EC 30 48 8D 0D ?? ?? ?? ?? 33 FF E8 ?? ?? ?? ?? 48 85 C0 75 06 48 83 C4 30 5F C3";

constexpr const char *activate_meter_signature =
    "48 89 5C 24 08 57 48 83 EC 20 48 8B 05 ?? ?? ?? ?? 0F B6 D9 BA 00 04 00 00 48 8B 78 48 48 8D "
    "8F E0 00 00 00 E8";

constexpr const char *show_meter_signature =
    "40 53 48 83 EC 40 48 8B 05 ?? ?? ?? ?? 48 8B 58 48 48 63 83 E0 04 00 00 48 83 C0 0E 48 03 C0 "
    "8B 14 C3 83 FA 03 74";

constexpr const char *check_dungeon_signature =
    "48 83 EC 28 E8 ?? ?? ?? ?? 48 85 C0 74 ?? 48 8B 48 48 48 85 C9 74 ?? 0F B7 81 ?? ?? ?? ?? 33 "
    "D2 48 8B 0D ?? ?? ?? ?? 66 83 E8 64 66 83 F8 63";
constexpr int field_getter_call_offset = 4;
constexpr int major_load_offset = 0x17;
constexpr int major_displacement_offset = 3;

constexpr int alert_count = 0x83;
constexpr int other_alert_count = 0x87;
constexpr uint32_t calling_card_flag = 0x20000050;
constexpr int calling_card_minimum = 80;
constexpr int dungeon_first = 100;
constexpr int dungeon_last = 199;
constexpr uint32_t meter_on_screen = 1;
constexpr uint32_t meter_on = 1;
constexpr int max_level = 100;

constexpr int field_work_offset = 0x48;
constexpr int meter_offset = 0x48;

using SetAlertFunction = int64_t(int index, int value);
using SetCountFunction = void(int index, int value);
using RefreshAlertHudFunction = int();
using ActivateMeterFunction = void(uint8_t is_on);
using ShowMeterFunction = void(uint8_t is_shown);
using FlagCheckFunction = uint8_t(uint32_t flag);
using GetFieldFunction = uint8_t *();

struct AlertMeter {
    uint32_t unknown_0;
    uint32_t flags;
    uint32_t state;
    uint8_t unknown_c[0x38];
    float alpha;
    int32_t shown;
    int32_t second_shown;
    int32_t count;
    int32_t from;
    int32_t second_count;
    int32_t second_from;
};

static_assert(offsetof(AlertMeter, flags) == 0x04);
static_assert(offsetof(AlertMeter, state) == 0x08);
static_assert(offsetof(AlertMeter, alpha) == 0x44);
static_assert(offsetof(AlertMeter, shown) == 0x48);
static_assert(offsetof(AlertMeter, count) == 0x50);
static_assert(offsetof(AlertMeter, second_from) == 0x5C);


inline AlertMeter *findMeter(const uint8_t *owner) {
    if (owner == nullptr)
        return nullptr;

    auto *Meter = core::readAt<AlertMeter *>(owner, meter_offset);
    return Meter;
}


inline uint8_t *readFieldWork(const uint8_t *field) {
    auto *work = core::readAt<uint8_t *>(field, field_work_offset);
    return work;
}

}
