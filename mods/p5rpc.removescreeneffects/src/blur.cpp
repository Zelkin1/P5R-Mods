#include <atomic>
#include <cstdint>
#include <iterator>

#include "core/hook.h"
#include "core/image.h"
#include "core/log.h"
#include "screen_filters.h"

// Removes the blur that chosen effects submit, and only theirs: a blur pass submitted while one
// of their update functions runs on the same thread is skipped when its switch is on. The rest
// of each update (fades, speed lines, FOV change) runs as usual.
namespace blur {

namespace {

// Start of the field camera speed effect update. It runs each frame while Joker sprints, fades
// the effect in and out, submits a radial blur scaled by the camera's forward speed, and queues
// the white speed lines in Palaces.
const char* CAMERA_SPEED_EFFECT_SIGNATURE =
    "48 8B C4 48 89 58 08 48 89 78 10 55 48 8D 68 A1 48 81 EC D0 00 00 00 F6 41 0C 01 48 8B D9 "
    "F3 0F 10 81 30 01 00 00 F3 0F 58 81 08 03 00 00 0F 29 78 D8";

// Inside the camera speed effect: the code stores the blur color (white, alpha = intensity x 192),
// then calls the radial blur submit function at `CAMERA_BLUR_CALL_OFFSET`.
const char* CAMERA_BLUR_CALL_SIGNATURE =
    "F3 0F 59 05 ?? ?? ?? ?? C7 45 B7 00 00 00 00 F3 0F 11 75 BF F3 0F 11 4D C3 F3 0F 2C C0 C7 "
    "45 C7 01 00 00 00 66 C7 45 CB FF FF C6 45 CD FF 88 45 CE E8 ?? ?? ?? ??";
const int CAMERA_BLUR_CALL_OFFSET = 49;
const int CAMERA_SPEED_EFFECT_LENGTH = 0x642;    // function size in bytes, checked against calls

// Further down the camera speed effect, while the camera swings round: the code stores the turn
// blur parameters (1.0, mode 1, white with an opacity from the turning speed), then calls the turn
// blur submit function at `CAMERA_TURN_CALL_OFFSET`.
const char* CAMERA_TURN_CALL_SIGNATURE =
    "C7 45 B7 00 00 80 3F C7 45 C3 01 00 00 00 66 C7 45 C7 FF FF F3 0F 2C C0 C6 45 C9 FF 88 45 "
    "CA E8 ?? ?? ?? ??";
const int CAMERA_TURN_CALL_OFFSET = 31;

// Start of the `fld_dash_filter` task update. It runs each frame while Joker leaps to a target
// point, computes the effect intensity (also used for its speed lines), submits a radial blur,
// then queues the speed-line sprites.
const char* DASH_FILTER_UPDATE_SIGNATURE =
    "40 53 48 83 EC 60 48 8B 59 48 33 C9 0F 29 74 24 50 0F 28 F1 0F 29 7C 24 40 E8 ?? ?? ?? ?? "
    "48 8B C8 E8 ?? ?? ?? ?? 0F B7 53 20";

// Inside the dash filter update: the code stores the last blur parameters (color 0xC0FFFFFF,
// radius 900, strength, center), then calls the radial blur submit function at
// `DASH_BLUR_CALL_OFFSET`.
const char* DASH_BLUR_CALL_SIGNATURE =
    "C7 44 24 34 FF FF FF C0 F3 0F 10 05 ?? ?? ?? ?? F3 0F 11 4C 24 24 F3 0F 11 7C 24 28 F3 0F "
    "11 44 24 2C E8 ?? ?? ?? ??";
const int DASH_BLUR_CALL_OFFSET = 34;
const int DASH_FILTER_UPDATE_LENGTH = 0x1E2;    // function size in bytes, checked against calls

// Effect update that is running on the current thread, if any.
enum class Source {
    NONE,
    SPRINT,
    TARGET_LEAP,
};

using CameraSpeedEffectFn = intptr_t(intptr_t camera, intptr_t unused, float frame_time);
using DashFilterUpdateFn = intptr_t(intptr_t task, float frame_time);

// Both submit functions queue one post-effect pass for this frame: the radial blur (command 0,
// shared by every effect that blurs the screen) or the turn blur (command 8, called only by the
// camera speed effect). Their callers ignore the return value.
using SubmitBlurFn = intptr_t(intptr_t parameters);

// One effect whose blur can be removed, and the signatures that find it in the game code.
struct Effect {
    const char* name;                  // effect name in the log
    const char* function_signature;    // start of the update function
    const char* call_signature;        // code around the blur submit call
    int call_offset;                   // bytes from the start of `call_signature` to the call
    int length;                        // size of the update function in bytes
};

const int SPRINT_EFFECT_INDEX = 0;    // index of the camera speed effect in `effects`

const Effect effects[] = {
    {
        .name = "sprint camera effect",
        .function_signature = CAMERA_SPEED_EFFECT_SIGNATURE,
        .call_signature = CAMERA_BLUR_CALL_SIGNATURE,
        .call_offset = CAMERA_BLUR_CALL_OFFSET,
        .length = CAMERA_SPEED_EFFECT_LENGTH,
    },
    {
        .name = "target-point leap effect",
        .function_signature = DASH_FILTER_UPDATE_SIGNATURE,
        .call_signature = DASH_BLUR_CALL_SIGNATURE,
        .call_offset = DASH_BLUR_CALL_OFFSET,
        .length = DASH_FILTER_UPDATE_LENGTH,
    },
};

const int EFFECT_COUNT = std::ssize(effects);

// Game functions of the effects that passed the checks of `find_usable_effects`.
struct UsableEffects {
    uint8_t* functions[EFFECT_COUNT];    // update function of each effect in `effects`, or null
    uint8_t* submit_radial_blur;         // radial blur submit function, or null
};

// The running effect is tracked per thread; otherwise, a blur pass that another thread submits
// during an effect update would be dropped too.
thread_local Source running_source = Source::NONE;

// The switches set by `set_removed`, and the number of passes dropped for each effect.
std::atomic<bool> is_sprint_blur_removed = false;
std::atomic<bool> is_turn_blur_removed = false;
std::atomic<bool> is_leap_blur_removed = false;
std::atomic<int> dropped_sprint = 0;
std::atomic<int> dropped_leap = 0;
std::atomic<int> dropped_turn = 0;

CameraSpeedEffectFn* original_camera_speed_effect = nullptr;
DashFilterUpdateFn* original_dash_filter_update = nullptr;
SubmitBlurFn* original_submit_radial_blur = nullptr;
SubmitBlurFn* original_submit_turn_blur = nullptr;


// `on_camera_speed_effect` marks the sprint effect as running on this thread during the original
// update. The previous source is restored afterward, in case the update runs nested inside another
// effect update.
intptr_t on_camera_speed_effect(intptr_t camera, intptr_t unused, float frame_time)
{
    Source outer = running_source;        // source of the enclosing update, if any
    running_source = Source::SPRINT;
    intptr_t result = original_camera_speed_effect(camera, unused, frame_time);
    running_source = outer;
    return result;
}


// `on_dash_filter_update` marks the target-point leap effect as running on this thread during the
// original update, like `on_camera_speed_effect`.
intptr_t on_dash_filter_update(intptr_t task, float frame_time)
{
    Source outer = running_source;        // source of the enclosing update, if any
    running_source = Source::TARGET_LEAP;
    intptr_t result = original_dash_filter_update(task, frame_time);
    running_source = outer;
    return result;
}


// `on_submit_radial_blur` drops a radial blur pass when a chosen effect update submits it on this
// thread. Every effect that blurs the screen (battle, cutscenes) uses this function; dropping all
// its passes would remove those blurs too.
intptr_t on_submit_radial_blur(intptr_t parameters)
{
    Source source = running_source;

    // Only the first dropped pass of each effect is logged; otherwise, a log line would be
    // written each frame.
    if (source == Source::SPRINT && is_sprint_blur_removed) {
        if (dropped_sprint.fetch_add(1) == 0)
            core::write_log("Removed the sprint blur (shown once per session).");
        return 0;
    }
    if (source == Source::TARGET_LEAP && is_leap_blur_removed) {
        if (dropped_leap.fetch_add(1) == 0)
            core::write_log("Removed the target-point leap blur (shown once per session).");
        return 0;
    }
    return original_submit_radial_blur(parameters);
}


// `on_submit_turn_blur` drops the turn blur pass when the camera speed effect submits it and the
// camera-turn switch is on.
intptr_t on_submit_turn_blur(intptr_t parameters)
{
    if (running_source == Source::SPRINT && is_turn_blur_removed) {
        if (dropped_turn.fetch_add(1) == 0)
            core::write_log("Removed the camera-turn blur (shown once per session).");
        return 0;
    }
    return original_submit_turn_blur(parameters);
}


// `is_inside` tells whether `address` lies in the `length` bytes of code that start at `function`.
bool is_inside(const uint8_t* address, const uint8_t* function, int length)
{
    return address >= function && address < &function[length];
}


// `find_with_offset` finds `signature` in the game code and returns the address `offset` bytes
// after its start, or null when the signature is not found.
uint8_t* find_with_offset(const char* signature, int offset)
{
    uint8_t* found = core::find_pattern(signature);
    return found != nullptr ? found + offset : nullptr;
}


// `find_usable_effects` returns the radial blur submit function, and the update function of each
// effect whose blur call lies inside it and calls that submit function; other entries are null.
UsableEffects find_usable_effects()
{
    UsableEffects usable = {};
    for (int i = 0; i < EFFECT_COUNT; i++) {
        uint8_t* function = core::find_pattern(effects[i].function_signature);
        uint8_t* call = find_with_offset(effects[i].call_signature, effects[i].call_offset);

        // A missing signature leaves the effect unhooked.
        if (function == nullptr || call == nullptr) {
            core::write_log("Could not find the %s (unsupported game version, or another mod has "
                            "changed it); its blur stays.", effects[i].name);
            continue;
        }

        // A call outside the function, or to another submit function, would mean the signature
        // matched code it was not made for.
        uint8_t* target = core::call_target(call);
        bool is_other_target =
            usable.submit_radial_blur != nullptr && target != usable.submit_radial_blur;
        if (!is_inside(call, function, effects[i].length) || is_other_target) {
            core::write_log("The %s at 0x%llX does not look as expected (unsupported game "
                            "version); its blur stays.", effects[i].name, core::hex(function));
            continue;
        }

        usable.submit_radial_blur = target;
        usable.functions[i] = function;
    }
    return usable;
}


// `find_turn_blur` finds the turn blur call inside `speed_effect`, the camera speed effect, and
// returns the turn blur submit function, or null when it cannot be used.
uint8_t* find_turn_blur(const uint8_t* speed_effect)
{
    uint8_t* turn_call = find_with_offset(CAMERA_TURN_CALL_SIGNATURE, CAMERA_TURN_CALL_OFFSET);

    // The turn blur hook drops passes only while the camera speed effect runs, so that it needs
    // the speed effect hook.
    if (speed_effect == nullptr || turn_call == nullptr) {
        core::write_log("Could not find the camera-turn blur (unsupported game version, or "
                        "another mod has changed it); it stays.");
        return nullptr;
    }
    if (!is_inside(turn_call, speed_effect, CAMERA_SPEED_EFFECT_LENGTH)) {
        core::write_log("The camera-turn blur call at 0x%llX is not inside the camera speed "
                        "effect (unsupported game version); it stays.", core::hex(turn_call));
        return nullptr;
    }
    return core::call_target(turn_call);
}

}


// `install` finds the effect updates and the blur submit functions in the game code, then hooks
// them. Each effect that cannot be found or checked keeps its blur, and the log says why.
void install()
{
    // Check the calls, and get the submit functions they call.
    UsableEffects usable = find_usable_effects();
    if (usable.submit_radial_blur == nullptr) {
        return;
    }
    uint8_t* submit_turn_blur = find_turn_blur(usable.functions[SPRINT_EFFECT_INDEX]);

    // Create every hook before switching any on; otherwise, a replacement function could run
    // before its pointer to the original function is set.
    if (!core::create_hook(usable.submit_radial_blur, on_submit_radial_blur,
                           &original_submit_radial_blur)) {
        return;
    }
    if (submit_turn_blur != nullptr &&
        !core::create_hook(submit_turn_blur, on_submit_turn_blur, &original_submit_turn_blur)) {
        submit_turn_blur = nullptr;
    }
    for (int i = 0; i < EFFECT_COUNT; i++) {
        if (usable.functions[i] == nullptr) {
            continue;
        }

        bool is_hooked = false;
        if (i == SPRINT_EFFECT_INDEX) {
            is_hooked = core::create_hook(usable.functions[i], on_camera_speed_effect,
                                          &original_camera_speed_effect);
        } else {
            is_hooked = core::create_hook(usable.functions[i], on_dash_filter_update,
                                          &original_dash_filter_update);
        }
        if (!is_hooked)
            usable.functions[i] = nullptr;
    }

    // Switch the hooks on, the submit functions first.
    core::enable_hook(usable.submit_radial_blur);
    if (submit_turn_blur != nullptr) {
        core::enable_hook(submit_turn_blur);
    }
    for (int i = 0; i < EFFECT_COUNT; i++) {
        if (usable.functions[i] != nullptr && core::enable_hook(usable.functions[i])) {
            core::write_log("Hooked the %s at 0x%llX.", effects[i].name,
                            core::hex(usable.functions[i]));
        }
    }

    core::write_log("Hooked the radial blur at 0x%llX.", core::hex(usable.submit_radial_blur));
    if (submit_turn_blur != nullptr) {
        core::write_log("Hooked the camera-turn blur at 0x%llX.", core::hex(submit_turn_blur));
    }
}


// `set_removed` sets which blurs the hooks drop. It can be called while the game runs, and the
// hooks use the new values from the next blur pass.
void set_removed(bool is_sprint_removed, bool is_turn_removed, bool is_leap_removed)
{
    is_sprint_blur_removed = is_sprint_removed;
    is_turn_blur_removed = is_turn_removed;
    is_leap_blur_removed = is_leap_removed;
}

}
