#pragma once

#include <cstdint>

#include "core/image.h"

namespace game {

constexpr const char *play_navigator_line_signature =
    "48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 55 41 54 41 55 41 56 41 57 48 8D 6C 24 90 48 "
    "81 EC 70 01 00 00 45 33 E4 45 8B F0 44 8B 41 24 48 8B F9";
constexpr int line_finished = 2;

constexpr const char *makoto_gives_analysis_signature =
    "48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 55 41 54 41 55 41 56 41 57 48 8B EC 48 81 EC "
    "80 00 00 00 45 33 FF B9 34 00 00 40";

constexpr int vtable_offset = 0;
constexpr int list_head_offset = 0x10;
constexpr int list_tail_offset = 0x18;
constexpr int node_next_offset = 0;
constexpr int node_payload_offset = 0x10;

constexpr int message_id_offset = 0x08;
constexpr int speaker_offset = 0x14;
constexpr int phase_offset = 0x24;
constexpr int step_offset = 0x28;
constexpr int16_t current_navigator_id = -1;

constexpr int morgana_id = 3;
constexpr int makoto_id = 6;
constexpr int futaba_id = 8;
constexpr int akechi_id = 9;

constexpr int party_status_slot = 10;
constexpr int knockdown_slot = 13;
constexpr int critical_hit_slot = 17;
constexpr int analysis_slot = 60;
constexpr int baton_pass_slot = 62;
constexpr int first_boost_message = 749;
constexpr int last_boost_message = 754;

constexpr int first_hint_message = 442;
constexpr int last_hint_message = 457;

constexpr int morgana_boast_message = 374;

using EventHandlerFunction = intptr_t(intptr_t self,
                                      intptr_t battle,
                                      intptr_t argument_3,
                                      intptr_t argument_4,
                                      intptr_t argument_5,
                                      intptr_t argument_6);

using PlayNavigatorLineFunction = int(uint8_t *entry,
                                      intptr_t battle,
                                      int navigator_id,
                                      float frame_time);

using MakotoGivesAnalysisFunction = uint8_t(intptr_t unused, intptr_t battle);


inline uint8_t *readVtable(const uint8_t *object) {
    auto *vtable = core::readAt<uint8_t *>(object, vtable_offset);
    return vtable;
}


inline uint8_t *readListHead(const uint8_t *navigator) {
    auto *node = core::readAt<uint8_t *>(navigator, list_head_offset);
    return node;
}


inline uint8_t *readListTail(const uint8_t *navigator) {
    auto *node = core::readAt<uint8_t *>(navigator, list_tail_offset);
    return node;
}


inline uint8_t *readNextNode(const uint8_t *node) {
    auto *next = core::readAt<uint8_t *>(node, node_next_offset);
    return next;
}


inline uint8_t *findNodeEntry(uint8_t *node) {
    uint8_t *entry = &node[node_payload_offset];
    return entry;
}


inline int readMessageId(const uint8_t *entry) {
    int message_id = core::readAt<int32_t>(entry, message_id_offset);
    return message_id;
}


inline int16_t readSpeaker(const uint8_t *entry) {
    int16_t speaker = core::readAt<int16_t>(entry, speaker_offset);
    return speaker;
}


inline bool isLineShown(const uint8_t *entry) {
    int32_t phase = core::readAt<int32_t>(entry, phase_offset);
    uint16_t step = core::readAt<uint16_t>(entry, step_offset);
    bool is_shown = phase != 0 && (phase != 1 || step != 0);
    return is_shown;
}

}
