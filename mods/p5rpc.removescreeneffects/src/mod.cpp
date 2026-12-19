#include "core/hook.h"
#include "core/log.h"
#include "core/mod_main.h"
#include "screen_filters.h"

// Entry points of the Remove Screen Effects mod: they pass the switches to the blur and filter
// hooks in `blur.cpp` and `filters.cpp`, and log their values.

namespace {

// The switch that removes the low security effect, and the suspend state.
constinit bool IsLowSecurityEffectRemoved = false;
constinit bool IsSuspended = false;

}        // --------------------- END namespace ---------------------


// `mod::start` applies the first settings, and installs the blur and filter hooks. Each hook that
// cannot be installed leaves its effect vanilla, and the log says why.
void mod::start(const core::Settings &Config) {
    mod::applySettings(Config);

    blur::install();
    filters::installLowSecurityEffect();
}


// `mod::applySettings` passes the four switches saved in the Reloaded-II configuration window to
// the blur and filter hooks, even while the game runs, and logs them.
void mod::applySettings(const core::Settings &Config) {
    bool is_sprint_removed = core::getBool(Config, "RemoveSprintBlur");
    bool is_turn_removed = core::getBool(Config, "RemoveTurnBlur");
    bool is_leap_removed = core::getBool(Config, "RemoveTargetLeapBlur");
    IsLowSecurityEffectRemoved = core::getBool(Config, "RemoveLowSecurityEffect");

    blur::setRemoved(is_sprint_removed, is_turn_removed, is_leap_removed);
    filters::setLowSecurityEffectRemoved(IsLowSecurityEffectRemoved && !IsSuspended);
    core::writeLog("Sprint blur: %s. Camera-turn blur: %s. Target-point leap blur: %s. Low "
                   "security effect: %s.",
                   is_sprint_removed ? "removed" : "vanilla",
                   is_turn_removed ? "removed" : "vanilla",
                   is_leap_removed ? "removed" : "vanilla",
                   IsLowSecurityEffectRemoved ? "removed" : "vanilla");
}


// `mod::setSuspended` restores the vanilla effects while the mod loader suspends the mod: it
// clears the low security switch of the filter hooks and switches the hooks off.
void mod::setSuspended(bool is_suspended_now) {
    // The noise blur hook replaces a class table entry, which `core::setHooksEnabled` cannot
    // switch off; only the cleared switch restores that blur.
    IsSuspended = is_suspended_now;
    filters::setLowSecurityEffectRemoved(IsLowSecurityEffectRemoved && !IsSuspended);
    core::setHooksEnabled(!is_suspended_now);
}
