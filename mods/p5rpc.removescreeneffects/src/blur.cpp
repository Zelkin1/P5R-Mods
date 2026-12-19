#include <atomic>
#include <cstdint>
#include <iterator>

#include "core/hook.h"
#include "core/image.h"
#include "core/log.h"
#include "game.h"
#include "screen_filters.h"

// Removes the blur that chosen effects submit, and only theirs: a blur pass submitted while one
// of their update functions runs on the same thread is skipped when its switch is on. The rest
// of each update (fades, speed lines, FOV change) runs as usual.
namespace blur {

namespace {

// Effect update that is running on the current thread, if any.
enum class Source {
    NONE,
    SPRINT,
    TARGET_LEAP,
};

// Game functions of the effects that passed the checks of `findUsableEffects`.
struct UsableEffects {
    uint8_t *functions[game::blur_effect_count];        // update function of each effect, or null
    uint8_t *submit_radial_blur;                        // radial blur submit function, or null
};

// Original game functions that the hooks replace; each one is null until its hook exists.
struct Originals {
    game::CameraSpeedEffectFunction *cameraSpeedEffect;
    game::DashFilterUpdateFunction *dashFilterUpdate;
    game::SubmitBlurFunction *submitRadialBlur;
    game::SubmitBlurFunction *submitTurnBlur;
};

constinit Originals Orig = {};

// Effect running on the current thread; per thread, so that blurs of other threads are kept.
constinit thread_local Source RunningSource = Source::NONE;

// The switches set by `setRemoved`, and the number of passes dropped for each effect.
constinit std::atomic<bool> IsSprintBlurRemoved = false;
constinit std::atomic<bool> IsTurnBlurRemoved = false;
constinit std::atomic<bool> IsLeapBlurRemoved = false;
constinit std::atomic<int> DroppedSprint = 0;
constinit std::atomic<int> DroppedLeap = 0;
constinit std::atomic<int> DroppedTurn = 0;


// `onCameraSpeedEffect` marks the sprint effect as running on its thread during the update, and
// restores the previous source after it, in case the update is nested in another one.
intptr_t onCameraSpeedEffect(intptr_t camera, intptr_t unused, float frame_time) {
    Source outer = RunningSource;        // source of the enclosing update, if any
    RunningSource = Source::SPRINT;
    intptr_t result = Orig.cameraSpeedEffect(camera, unused, frame_time);
    RunningSource = outer;
    return result;
}


// `onDashFilterUpdate` marks the target-point leap effect as running on this thread during the
// original update, like `onCameraSpeedEffect`.
intptr_t onDashFilterUpdate(intptr_t task, float frame_time) {
    Source outer = RunningSource;        // source of the enclosing update, if any
    RunningSource = Source::TARGET_LEAP;
    intptr_t result = Orig.dashFilterUpdate(task, frame_time);
    RunningSource = outer;
    return result;
}


// `onSubmitRadialBlur` drops a radial blur pass that a chosen effect submits on its thread; the
// other effects that blur the screen (battle, cutscenes) use this function too.
intptr_t onSubmitRadialBlur(intptr_t parameters) {
    Source source = RunningSource;

    // Only the first dropped pass of each effect is logged; otherwise, a log line would be
    // written each frame.
    if (source == Source::SPRINT && IsSprintBlurRemoved) {
        if (DroppedSprint.fetch_add(1) == 0)
            core::writeLog("Removed the sprint blur (shown once per session).");
        return 0;
    }
    if (source == Source::TARGET_LEAP && IsLeapBlurRemoved) {
        if (DroppedLeap.fetch_add(1) == 0)
            core::writeLog("Removed the target-point leap blur (shown once per session).");
        return 0;
    }
    return Orig.submitRadialBlur(parameters);
}


// `onSubmitTurnBlur` drops the turn blur pass when the camera speed effect submits it and the
// camera-turn switch is on.
intptr_t onSubmitTurnBlur(intptr_t parameters) {
    if (RunningSource == Source::SPRINT && IsTurnBlurRemoved) {
        if (DroppedTurn.fetch_add(1) == 0)
            core::writeLog("Removed the camera-turn blur (shown once per session).");
        return 0;
    }
    return Orig.submitTurnBlur(parameters);
}


// `isInside` tells whether `address` lies in the `length` bytes of code that start at `function`.
bool isInside(const uint8_t *address, const uint8_t *function, int length) {
    return address >= function && address < &function[length];
}


// `findWithOffset` finds `signature` in the game code and returns the address `offset` bytes
// after its start, or null when the signature is not found.
uint8_t *findWithOffset(const char *signature, int offset) {
    uint8_t *found = core::findPattern(signature);
    return found != nullptr ? found + offset : nullptr;
}


// `findUsableEffects` returns the radial blur submit function, and the update function of each
// effect whose blur call lies inside it and calls that submit function; other entries are null.
UsableEffects findUsableEffects() {
    UsableEffects Usable = {};
    for (int i = 0; i < game::blur_effect_count; i++) {
        uint8_t *function = core::findPattern(game::blur_effects[i].function_signature);
        uint8_t *call = findWithOffset(game::blur_effects[i].call_signature,
                                       game::blur_effects[i].call_offset);

        // A missing signature leaves the effect unhooked.
        if (function == nullptr || call == nullptr) {
            core::writeLog("Could not find the %s (unsupported game version, or another mod has "
                           "changed it); its blur stays.",
                           game::blur_effects[i].name);
            continue;
        }

        // A call outside the function, or to another submit function, would mean the signature
        // matched code it was not made for.
        uint8_t *target = core::callTarget(call);
        bool is_other_target =
            Usable.submit_radial_blur != nullptr && target != Usable.submit_radial_blur;
        if (!isInside(call, function, game::blur_effects[i].length) || is_other_target) {
            core::writeLog("The %s at 0x%llX does not look as expected (unsupported game "
                           "version); its blur stays.",
                           game::blur_effects[i].name, core::hex(function));
            continue;
        }

        Usable.submit_radial_blur = target;
        Usable.functions[i] = function;
    }
    return Usable;
}


// `findTurnBlur` finds the turn blur call inside `speed_effect`, the camera speed effect, and
// returns the turn blur submit function, or null when it cannot be used.
uint8_t *findTurnBlur(const uint8_t *speed_effect) {
    uint8_t *turn_call =
        findWithOffset(game::camera_turn_call_signature, game::camera_turn_call_offset);

    // The turn blur hook drops passes only while the camera speed effect runs, so that it needs
    // the speed effect hook.
    if (speed_effect == nullptr || turn_call == nullptr) {
        core::writeLog("Could not find the camera-turn blur (unsupported game version, or "
                       "another mod has changed it); it stays.");
        return nullptr;
    }
    if (!isInside(turn_call, speed_effect, game::camera_speed_effect_length)) {
        core::writeLog("The camera-turn blur call at 0x%llX is not inside the camera speed "
                       "effect (unsupported game version); it stays.",
                       core::hex(turn_call));
        return nullptr;
    }
    return core::callTarget(turn_call);
}

}        // --------------------- END namespace ---------------------


// `install` finds the effect updates and the blur submit functions in the game code, then hooks
// them. Each effect that cannot be found or checked keeps its blur, and the log says why.
void install() {
    // Check the calls, and get the submit functions they call.
    UsableEffects Usable = findUsableEffects();
    if (Usable.submit_radial_blur == nullptr) {
        return;
    }
    uint8_t *submit_turn_blur = findTurnBlur(Usable.functions[game::sprint_effect_index]);

    // Create every hook before switching any on; otherwise, a replacement function could run
    // before its pointer to the original function is set.
    if (!core::createHook(Usable.submit_radial_blur, onSubmitRadialBlur, &Orig.submitRadialBlur)) {
        return;
    }
    if (submit_turn_blur != nullptr &&
        !core::createHook(submit_turn_blur, onSubmitTurnBlur, &Orig.submitTurnBlur)) {
        submit_turn_blur = nullptr;
    }
    for (int i = 0; i < game::blur_effect_count; i++) {
        if (Usable.functions[i] == nullptr) {
            continue;
        }

        bool is_hooked = false;
        if (i == game::sprint_effect_index) {
            is_hooked = core::createHook(Usable.functions[i], onCameraSpeedEffect,
                                         &Orig.cameraSpeedEffect);
        } else {
            is_hooked =
                core::createHook(Usable.functions[i], onDashFilterUpdate, &Orig.dashFilterUpdate);
        }
        if (!is_hooked)
            Usable.functions[i] = nullptr;
    }

    // Switch the hooks on, the submit functions first.
    core::enableHook(Usable.submit_radial_blur);
    if (submit_turn_blur != nullptr) {
        core::enableHook(submit_turn_blur);
    }
    for (int i = 0; i < game::blur_effect_count; i++) {
        if (Usable.functions[i] != nullptr && core::enableHook(Usable.functions[i])) {
            core::writeLog("Hooked the %s at 0x%llX.", game::blur_effects[i].name,
                           core::hex(Usable.functions[i]));
        }
    }

    core::writeLog("Hooked the radial blur at 0x%llX.", core::hex(Usable.submit_radial_blur));
    if (submit_turn_blur != nullptr) {
        core::writeLog("Hooked the camera-turn blur at 0x%llX.", core::hex(submit_turn_blur));
    }
}


// `setRemoved` sets which blurs the hooks drop. It can be called while the game runs, and the
// hooks use the new values from the next blur pass.
void setRemoved(bool is_sprint_removed, bool is_turn_removed, bool is_leap_removed) {
    IsSprintBlurRemoved = is_sprint_removed;
    IsTurnBlurRemoved = is_turn_removed;
    IsLeapBlurRemoved = is_leap_removed;
}

}        // --------------------- END namespace blur ---------------------
