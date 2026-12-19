#include "core/hook.h"
#include "core/log.h"
#include "core/mod_main.h"
#include "screen_filters.h"

// Entry points of the Remove Screen Effects mod: they pass the switches to the blur and filter
// hooks in `blur.cpp` and `filters.cpp`, and log their values.

namespace {

// The switch that removes the low security effect, and the suspend state.
bool is_low_security_effect_removed = false;
bool is_suspended = false;

}


// `mod::start` applies the first settings, and installs the blur and filter hooks. Each hook that
// cannot be installed leaves its effect vanilla, and the log says why.
void mod::start(const core::Settings& settings)
{
    mod::apply_settings(settings);

    blur::install();
    filters::install_low_security_effect();
}


// `mod::apply_settings` passes the four switches saved in the Reloaded-II configuration window to
// the blur and filter hooks, even while the game runs, and logs them.
void mod::apply_settings(const core::Settings& settings)
{
    bool is_sprint_removed = settings.get_bool("RemoveSprintBlur");
    bool is_turn_removed = settings.get_bool("RemoveTurnBlur");
    bool is_leap_removed = settings.get_bool("RemoveTargetLeapBlur");
    is_low_security_effect_removed = settings.get_bool("RemoveLowSecurityEffect");

    blur::set_removed(is_sprint_removed, is_turn_removed, is_leap_removed);
    filters::set_low_security_effect_removed(is_low_security_effect_removed && !is_suspended);
    core::write_log("Sprint blur: %s. Camera-turn blur: %s. Target-point leap blur: %s. Low "
                    "security effect: %s.", is_sprint_removed ? "removed" : "vanilla",
                    is_turn_removed ? "removed" : "vanilla",
                    is_leap_removed ? "removed" : "vanilla",
                    is_low_security_effect_removed ? "removed" : "vanilla");
}


// `mod::set_suspended` restores the vanilla effects while the mod loader suspends the mod: it
// clears the low security switch of the filter hooks and switches the hooks off.
void mod::set_suspended(bool is_suspended_now)
{
    // The noise blur hook replaces a class table entry, which `core::set_hooks_enabled` cannot
    // switch off; only the cleared switch restores that blur.
    is_suspended = is_suspended_now;
    filters::set_low_security_effect_removed(is_low_security_effect_removed && !is_suspended);
    core::set_hooks_enabled(!is_suspended_now);
}
