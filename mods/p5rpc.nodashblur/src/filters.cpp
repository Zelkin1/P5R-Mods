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

// WHY: the render callback of task `fld_dng_filter` (P5R.exe+0x11C5590) draws the Palace security
// effect. Its update pulses one layer on a 4-second cycle, and the draw colors all layers by the
// security level: cyan below 60%, then yellow, orange, and red at 90%.
const char* SECURITY_EFFECT_DRAW_SIGNATURE =
    "48 8B C4 53 55 56 57 41 54 41 55 41 56 41 57 48 81 EC A8 01 00 00 48 8B 69 48 45 33 E4 0F "
    "29 70 A8 0F 29 78 98 44 0F 29 40 88 F6 85 94 00 00 00 01";

// WHY: the draw picks the security COUNT with the flag check at `FLAG_CHECK_CALL_OFFSET`, reads it
// at `COUNTS_LOAD_OFFSET` (`mov eax, [rdx+rax*4+counts]`, with `rdx` = image base, and the
// displacement after the opcode, ModRM, and SIB bytes), and compares it with 60 at
// `LEVEL_COMPARE_OFFSET`. The detour reads the level the same way. The draw first looks the COUNT
// up in a 2-entry table at P5R.exe+0x188E4D0; it holds COUNTs 14 and 15 only. COUNT 135 replaces
// COUNT 131 while flag 0x50000016 is set.
const int FLAG_CHECK_CALL_OFFSET = 0x16E;
const int COUNTS_LOAD_OFFSET = 0x1A8;
const int COUNTS_DISPLACEMENT_OFFSET = 3;
const int LEVEL_COMPARE_OFFSET = 0x1AF;
const uint32_t SECOND_METER_FLAG = 0x50000016;
const int SECURITY_COUNT = 0x83;
const int SECOND_SECURITY_COUNT = 0x87;
const int32_t LOW_SECURITY_LIMIT = 60;

// WHY: in a Palace, a noise blur runs every frame with changing strength and alpha, and dropping
// every noise blur stopped the slow Palace pulse in a probe measurement. It comes from no direct
// call of the noise blur submitter. GFD post-effect objects submit through a class table
// (P5R.exe+0x1DE23D0, `EFFECT_CLASS_SIZE` bytes per class, with the class name at +0x00 and the
// submit function at `CLASS_SUBMIT_OFFSET`). The class name getter (P5R.exe+0x24BAD0) loads the
// table address with `lea rcx, [rip + table]` at `TABLE_LEA_OFFSET`. The noise blur class name
// is "ノイズブラー" in UTF-8. TODO: confirm in game.
const char* EFFECT_NAME_SIGNATURE = "8B C1 48 8D 0D ?? ?? ?? ?? 48 8D 04 80 48 03 C0 48 8B 04 C1 C3";
const int TABLE_LEA_OFFSET = 2;
const int TABLE_LEA_LENGTH = 7;
const int EFFECT_CLASS_SIZE = 0x50;
const int CLASS_SUBMIT_OFFSET = 8;
const int NOISE_BLUR_CLASS_INDEX = 3;
const char NOISE_BLUR_CLASS_NAME[] =
    "\xE3\x83\x8E\xE3\x82\xA4\xE3\x82\xBA\xE3\x83\x96\xE3\x83\xA9\xE3\x83\xBC";

// WHY: outside a Palace, the security COUNT keeps the last Palace level; other noise blurs there
// would otherwise be skipped too. The filter draw runs every frame in a Palace.
const uint64_t PALACE_RECENT_MS = 500;

// Byte signature for the code that sets the alert pulse intensity (P5R.exe+0x10BE070 in the
// Steam version). It loads the range ends 60 and 100 into `xmm1` and `xmm2`, converts the
// security level to a float in `xmm0`, and calls the level mapping at `LEVEL_CALL_OFFSET`. After
// that call, the code sets the intensity to 1 in the alert state; the hook leaves that case.
const char* ALERT_INTENSITY_SIGNATURE =
    "F3 0F 10 15 ?? ?? ?? ?? F3 0F 10 0D ?? ?? ?? ?? 66 0F 6E C0 0F 5B C0 E8 ?? ?? ?? ?? 48 8B 8F "
    "F8 00 00 00 0F 28 F0 E8 ?? ?? ?? ?? 84 C0 74 08 F3 0F 10 35";
const int LEVEL_CALL_OFFSET = 0x17;
const uint8_t CALL_OPCODE = 0xE8;        // x86 `call rel32`

using SecurityEffectDrawFn = intptr_t(intptr_t task);
using FlagCheckFn = bool(uint32_t flag);
using NoiseBlurSubmitFn = intptr_t(const uint8_t* parameters);
using MapLevelFn = float(float level, float low, float high);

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

MapLevelFn* original_map_level = nullptr;
std::atomic<bool> is_alert_pulse_removed = false;


int32_t read_security_level()
{
    int count_index = check_flag(SECOND_METER_FLAG) ? SECOND_SECURITY_COUNT : SECURITY_COUNT;
    return security_counts[count_index];
}


// WHY: the task keeps running while its draw is skipped. Its pulse timing and fade stay current,
// and the effect shows again at once when the level reaches 60% or the switch goes off.
intptr_t on_security_effect_draw(intptr_t task)
{
    last_filter_draw_ms = GetTickCount64();
    if (!is_low_security_effect_removed || read_security_level() >= LOW_SECURITY_LIMIT)
        return original_security_effect_draw(task);

    if (++skipped_security_effect_draws == 1) {
        core::write_log("Removed the low security effect (shown once per session).");
    }
    return 0;
}


// `on_map_level` replaces the level mapping that sets the alert pulse intensity: the game maps
// security levels 60 to 100 onto 0 to 1. With the switch on, it returns 0 and the pulse task
// stops. The heartbeat sound and the rumble come from another task and stay.
float on_map_level(float level, float low, float high)
{
    if (is_alert_pulse_removed) {
        return 0.0f;
    }
    return original_map_level(level, low, high);
}


intptr_t on_noise_blur(const uint8_t* parameters)
{
    bool is_in_palace = GetTickCount64() - last_filter_draw_ms < PALACE_RECENT_MS;
    bool is_low_level = is_in_palace && read_security_level() < LOW_SECURITY_LIMIT;
    if (!is_low_security_effect_removed || !is_low_level)
        return original_noise_blur(parameters);

    if (++skipped_noise_blurs == 1) {
        core::write_log("Removed the low security noise blur (shown once per session).");
    }
    return 0;
}


// WHY: the table entry changes, not the submitter code. The direct noise blur calls of events,
// fades, and the Third Eye keep the original submitter.
void install_noise_blur_class()
{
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

    // WHY: `original_noise_blur` is set before the swap; the render thread could otherwise call
    // the detour while it is still null.
    void** submit_slot = reinterpret_cast<void**>(&noise_blur_class[CLASS_SUBMIT_OFFSET]);
    original_noise_blur = reinterpret_cast<NoiseBlurSubmitFn*>(*submit_slot);
    core::exchange_pointer(submit_slot, reinterpret_cast<void*>(on_noise_blur));
    core::write_log("Hooked the post-effect noise blur at 0x%llX (low security effect).",
                    core::hex(submit_slot));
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

    // WHY: a different instruction at one of these offsets would make the detour read another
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
    install_noise_blur_class();
}


// `install_alert_pulse` points the level mapping call in the alert pulse code at `on_map_level`.
// The call goes through a jump placed near it: a `call rel32` reaches only 2 GB, and the mod DLL
// could load farther away from the game code.
void install_alert_pulse()
{
    uint8_t* site = core::find_pattern(ALERT_INTENSITY_SIGNATURE);
    if (site == nullptr) {
        core::write_log("Could not find the alert pulse's intensity code (unsupported game "
                        "version); the alert pulse stays.");
        return;
    }

    // A match without a `call` at the offset would be other code, and patching it could crash
    // the game.
    uint8_t* level_call = &site[LEVEL_CALL_OFFSET];
    if (*level_call != CALL_OPCODE) {
        core::write_log("Alert pulse: the intensity code does not look as expected; it stays.");
        return;
    }

    uint8_t* jump = core::place_jump_near(level_call, reinterpret_cast<void*>(on_map_level));
    if (jump == nullptr) {
        core::write_log("Alert pulse: no memory near the game code; it stays.");
        return;
    }

    // The original target is read before `retarget_call` overwrites it.
    original_map_level = reinterpret_cast<MapLevelFn*>(core::call_target(level_call));
    core::retarget_call(level_call, jump);
    core::write_log("Hooked the alert pulse's intensity at 0x%llX.", core::hex(site));
}


void set_low_security_effect_removed(bool is_removed)
{
    is_low_security_effect_removed = is_removed;
}


// `set_alert_pulse_removed` switches the high security pulse removal on or off. A change shows
// the next time the game sets the pulse intensity.
void set_alert_pulse_removed(bool is_removed)
{
    is_alert_pulse_removed = is_removed;
}

}
