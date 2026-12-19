#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>

#include "core/hook.h"
#include "core/image.h"
#include "core/log.h"
#include "core/memory.h"
#include "screen_filters.h"

namespace filters {

namespace {

// Start of the render callback of task `fld_dng_filter` (P5R.exe+0x11C5590), which draws the
// Palace security effect (reverse-engineering.md, section "Low security effect draw").
const char* SECURITY_EFFECT_DRAW_SIGNATURE =
    "48 8B C4 53 55 56 57 41 54 41 55 41 56 41 57 48 81 EC A8 01 00 00 48 8B 69 48 45 33 E4 0F "
    "29 70 A8 0F 29 78 98 44 0F 29 40 88 F6 85 94 00 00 00 01";

// The level read of the effect draw (reverse-engineering.md, "Low security effect draw").
const int FLAG_CHECK_CALL_OFFSET = 0x16E;
const int COUNTS_LOAD_OFFSET = 0x1A8;
const int COUNTS_DISPLACEMENT_OFFSET = 3;
const int LEVEL_COMPARE_OFFSET = 0x1AF;
const uint32_t SECOND_METER_FLAG = 0x50000016;
const int SECURITY_COUNT = 0x83;
const int SECOND_SECURITY_COUNT = 0x87;
const int32_t LOW_SECURITY_LIMIT = 60;

// The noise blur class of the GFD post-effect table (reverse-engineering.md, "Noise blur").
const char* EFFECT_NAME_SIGNATURE = "8B C1 48 8D 0D ?? ?? ?? ?? 48 8D 04 80 48 03 C0 48 8B 04 C1 C3";
const int TABLE_LEA_OFFSET = 2;
const int TABLE_LEA_LENGTH = 7;
const int EFFECT_CLASS_SIZE = 0x50;
const int CLASS_SUBMIT_OFFSET = 8;
const int NOISE_BLUR_CLASS_INDEX = 3;
const char NOISE_BLUR_CLASS_NAME[] =
    "\xE3\x83\x8E\xE3\x82\xA4\xE3\x82\xBA\xE3\x83\x96\xE3\x83\xA9\xE3\x83\xBC";

const uint64_t PALACE_RECENT_MS = 500;   // longest time since an effect draw in a Palace

const uint8_t CALL_OPCODE = 0xE8;        // x86 `call rel32`

using SecurityEffectDrawFn = intptr_t(intptr_t task);
using FlagCheckFn = bool(uint32_t flag);
using NoiseBlurSubmitFn = intptr_t(const uint8_t* parameters);

// The switches and counters below are atomic: the hooks read them on game threads, while the
// settings code writes the switches from other threads.
SecurityEffectDrawFn* original_security_effect_draw = nullptr;
FlagCheckFn* check_flag = nullptr;
const int32_t* security_counts = nullptr;
std::atomic<bool> is_low_security_effect_removed = false;
std::atomic<int> skipped_security_effect_draws = 0;
std::atomic<uint64_t> last_filter_draw_ms = 0;
NoiseBlurSubmitFn* original_noise_blur = nullptr;
std::atomic<int> skipped_noise_blurs = 0;


// `read_security_level` reads the Palace security level in percent as the security effect draw
// does: COUNT 135 of `counts` while `flag_check` sees `SECOND_METER_FLAG`, else COUNT 131.
int32_t read_security_level(FlagCheckFn* flag_check, const int32_t* counts)
{
    int count_index = flag_check(SECOND_METER_FLAG) ? SECOND_SECURITY_COUNT : SECURITY_COUNT;
    return counts[count_index];
}


// `on_security_effect_draw` skips the security effect draw below 60% while the switch is on. The
// task update still runs, so that the effect shows again at once when the draw resumes.
intptr_t on_security_effect_draw(intptr_t task)
{
    last_filter_draw_ms = GetTickCount64();
    bool is_low_level = read_security_level(check_flag, security_counts) < LOW_SECURITY_LIMIT;
    if (!is_low_security_effect_removed || !is_low_level)
        return original_security_effect_draw(task);

    if (++skipped_security_effect_draws == 1) {
        core::write_log("Removed the low security effect (shown once per session).");
    }
    return 0;
}


// `on_noise_blur` skips the post-effect noise blur passes in a Palace below 60% while the switch
// is on. A Palace counts as current when its security effect draw ran within the previous 500 ms.
intptr_t on_noise_blur(const uint8_t* parameters)
{
    // Outside a Palace, the security COUNT still holds the level of the most recent Palace.
    bool is_in_palace = GetTickCount64() - last_filter_draw_ms < PALACE_RECENT_MS;
    bool is_low_level =
        is_in_palace && read_security_level(check_flag, security_counts) < LOW_SECURITY_LIMIT;
    if (!is_low_security_effect_removed || !is_low_level)
        return original_noise_blur(parameters);

    if (++skipped_noise_blurs == 1) {
        core::write_log("Removed the low security noise blur (shown once per session).");
    }
    return 0;
}

}


void install_low_security_effect()
{
    uint8_t* draw = core::find_pattern(SECURITY_EFFECT_DRAW_SIGNATURE);
    if (draw == nullptr) {
        core::write_log("Could not find the Palace security effect (unsupported game version); "
                        "the low security effect stays.");
        return;
    }

    // A different instruction at one of these offsets would make the detour read another
    // value as the level, or compare it with another limit.
    bool is_flag_call = draw[FLAG_CHECK_CALL_OFFSET] == CALL_OPCODE;
    bool is_counts_load = core::bytes_match(&draw[COUNTS_LOAD_OFFSET], {0x8B, 0x84, 0x82});
    bool is_level_compare = core::bytes_match(&draw[LEVEL_COMPARE_OFFSET], {0x83, 0xF8, 0x3C});
    if (!is_flag_call || !is_counts_load || !is_level_compare) {
        core::write_log("Low security effect: the draw does not look as expected; it stays.");
        return;
    }

    int32_t counts_offset = core::read_i32(&draw[COUNTS_LOAD_OFFSET + COUNTS_DISPLACEMENT_OFFSET]);
    security_counts = reinterpret_cast<const int32_t*>(core::image_address(counts_offset));
    check_flag = reinterpret_cast<FlagCheckFn*>(core::call_target(&draw[FLAG_CHECK_CALL_OFFSET]));
    if (!core::create_hook(draw, on_security_effect_draw, &original_security_effect_draw) ||
        !core::enable_hook(draw)) {
        return;
    }
    core::write_log("Hooked the Palace security effect at 0x%llX (low security effect).",
                    core::hex(draw));

    // Only the class table entry is replaced, not the submitter code, so that the direct noise
    // blur calls of events, fades, and the Third Eye still reach the original submitter.
    uint8_t* name_getter = core::find_pattern(EFFECT_NAME_SIGNATURE);
    if (name_getter == nullptr) {
        core::write_log("Could not find the post-effect classes (unsupported game version); the "
                        "low security noise blur stays.");
        return;
    }

    uint8_t* classes = core::rip_target(&name_getter[TABLE_LEA_OFFSET], TABLE_LEA_LENGTH);
    uint8_t* noise_blur_class = &classes[NOISE_BLUR_CLASS_INDEX * EFFECT_CLASS_SIZE];
    const char* class_name = core::read_at<const char*>(noise_blur_class, 0);
    if (class_name == nullptr || strcmp(class_name, NOISE_BLUR_CLASS_NAME) != 0) {
        core::write_log("Low security noise blur: the post-effect classes do not look as "
                        "expected; it stays.");
        return;
    }

    // `original_noise_blur` is set before the swap; the render thread could otherwise call
    // the detour while it is still null.
    void** submit_slot = reinterpret_cast<void**>(&noise_blur_class[CLASS_SUBMIT_OFFSET]);
    original_noise_blur = reinterpret_cast<NoiseBlurSubmitFn*>(*submit_slot);
    core::exchange_pointer(submit_slot, reinterpret_cast<void*>(on_noise_blur));
    core::write_log("Hooked the post-effect noise blur at 0x%llX (low security effect).",
                    core::hex(submit_slot));
}


void set_low_security_effect_removed(bool is_removed)
{
    is_low_security_effect_removed = is_removed;
}

}
