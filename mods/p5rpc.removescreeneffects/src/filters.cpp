#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>

#include "core/hook.h"
#include "core/image.h"
#include "core/log.h"
#include "core/memory.h"
#include "game.h"
#include "screen_filters.h"

namespace filters {

namespace {

constexpr uint64_t palace_recent_ms = 500;        // longest time since an effect draw in a Palace

// Original game functions that the hooks replace; each one is null until its hook exists.
struct Originals {
    game::SecurityEffectDrawFunction *securityEffectDraw;
    game::NoiseBlurSubmitFunction *noiseBlur;
};

constinit Originals Orig = {};

// Switch and counters, atomic: game threads read them while the settings code writes the switch.
constinit std::atomic<bool> IsLowSecurityEffectRemoved = false;
constinit std::atomic<int> SkippedSecurityEffectDraws = 0;
constinit std::atomic<uint64_t> LastFilterDrawMs = 0;
constinit std::atomic<int> SkippedNoiseBlurs = 0;
constinit game::FlagCheckFunction *checkFlag = nullptr;
constinit const int32_t *SecurityCounts = nullptr;


// `readSecurityLevel` reads the Palace security level in percent as the security effect draw
// does: COUNT 135 of `counts` while `flagCheck` sees `game::second_meter_flag`, else COUNT 131.
int32_t readSecurityLevel(game::FlagCheckFunction *flagCheck, const int32_t *counts) {
    int count_index =
        flagCheck(game::second_meter_flag) ? game::second_security_count : game::security_count;
    return counts[count_index];
}


// `onSecurityEffectDraw` skips the security effect draw below 60% while the switch is on. The
// task update still runs, so that the effect shows again at once when the draw resumes.
intptr_t onSecurityEffectDraw(intptr_t task) {
    LastFilterDrawMs = GetTickCount64();
    bool is_low_level = readSecurityLevel(checkFlag, SecurityCounts) < game::low_security_limit;
    if (!IsLowSecurityEffectRemoved || !is_low_level)
        return Orig.securityEffectDraw(task);

    if (++SkippedSecurityEffectDraws == 1) {
        core::writeLog("Removed the low security effect (shown once per session).");
    }
    return 0;
}


// `onNoiseBlur` skips the post-effect noise blur passes in a Palace below 60% while the switch
// is on. A Palace counts as current when its security effect draw ran within the previous 500 ms.
intptr_t onNoiseBlur(const uint8_t *parameters) {
    // Outside a Palace, the security COUNT still holds the level of the most recent Palace.
    bool is_in_palace = GetTickCount64() - LastFilterDrawMs < palace_recent_ms;
    bool is_low_level =
        is_in_palace && readSecurityLevel(checkFlag, SecurityCounts) < game::low_security_limit;
    if (!IsLowSecurityEffectRemoved || !is_low_level)
        return Orig.noiseBlur(parameters);

    if (++SkippedNoiseBlurs == 1) {
        core::writeLog("Removed the low security noise blur (shown once per session).");
    }
    return 0;
}

}        // --------------------- END namespace ---------------------


void installLowSecurityEffect() {
    uint8_t *draw = core::findPattern(game::security_effect_draw_signature);
    if (draw == nullptr) {
        core::writeLog("Could not find the Palace security effect (unsupported game version); "
                       "the low security effect stays.");
        return;
    }

    // A different instruction at one of these offsets would make the detour read another
    // value as the level, or compare it with another limit.
    bool is_flag_call = draw[game::flag_check_call_offset] == game::call_opcode;
    bool is_counts_load = core::bytesMatch(&draw[game::counts_load_offset], {0x8B, 0x84, 0x82});
    bool is_level_compare =
        core::bytesMatch(&draw[game::level_compare_offset], {0x83, 0xF8, 0x3C});
    if (!is_flag_call || !is_counts_load || !is_level_compare) {
        core::writeLog("Low security effect: the draw does not look as expected; it stays.");
        return;
    }

    int32_t counts_offset =
        core::readI32(&draw[game::counts_load_offset + game::counts_displacement_offset]);
    SecurityCounts = reinterpret_cast<const int32_t *>(core::imageAddress(counts_offset));
    checkFlag = reinterpret_cast<game::FlagCheckFunction *>(
        core::callTarget(&draw[game::flag_check_call_offset]));
    if (!core::createHook(draw, onSecurityEffectDraw, &Orig.securityEffectDraw) ||
        !core::enableHook(draw)) {
        return;
    }
    core::writeLog("Hooked the Palace security effect at 0x%llX (low security effect).",
                   core::hex(draw));

    // Only the class table entry is replaced, not the submitter code, so that the direct noise
    // blur calls of events, fades, and the Third Eye still reach the original submitter.
    uint8_t *name_getter = core::findPattern(game::effect_name_signature);
    if (name_getter == nullptr) {
        core::writeLog("Could not find the post-effect classes (unsupported game version); the "
                       "low security noise blur stays.");
        return;
    }

    uint8_t *classes =
        core::ripTarget(&name_getter[game::table_lea_offset], game::table_lea_length);
    uint8_t *noise_blur_class = &classes[game::noise_blur_class_index * game::effect_class_size];
    const char *class_name = core::readAt<const char *>(noise_blur_class, 0);
    if (class_name == nullptr || std::strcmp(class_name, game::noise_blur_class_name) != 0) {
        core::writeLog("Low security noise blur: the post-effect classes do not look as "
                       "expected; it stays.");
        return;
    }

    // `Orig.noiseBlur` is set before the swap; the render thread could otherwise call
    // the detour while it is still null.
    void **submit_slot = reinterpret_cast<void **>(&noise_blur_class[game::class_submit_offset]);
    Orig.noiseBlur = reinterpret_cast<game::NoiseBlurSubmitFunction *>(*submit_slot);
    core::exchangePointer(submit_slot, reinterpret_cast<void *>(onNoiseBlur));
    core::writeLog("Hooked the post-effect noise blur at 0x%llX (low security effect).",
                   core::hex(submit_slot));
}


void setLowSecurityEffectRemoved(bool is_removed) {
    IsLowSecurityEffectRemoved = is_removed;
}

}        // --------------------- END namespace filters ---------------------
