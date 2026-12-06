#include "core/hook.h"
#include "core/log.h"
#include "core/mod_main.h"
#include "screen_filters.h"

// Entry points of the Remove Screen Filters mod: they pass the switches to the blur and filter
// hooks in `blur.cpp` and `filters.cpp`, and log their values.

namespace {

// Switches that remove the slow bluish filter and the high security pulse.
bool is_sky_filter_removed = true;
bool is_alert_pulse_removed = false;
bool is_suspended = false;


// `describe` gives the log word for a switch value.
const char* describe(bool is_removed)
{
    return is_removed ? "removed" : "vanilla";
}


// `apply_flags` passes the filter switches to the filter hooks, and clears them while the mod is
// suspended. The alert pulse patch retargets a game call instead of using a MinHook hook, and
// `core::set_hooks_enabled` cannot switch it off; only the cleared flag restores the pulse.
void apply_flags()
{
    filters::set_sky_filter_removed(is_sky_filter_removed && !is_suspended);
    filters::set_alert_pulse_removed(is_alert_pulse_removed && !is_suspended);
}


// `apply` reads the five switches, passes them to the blur and filter hooks, and logs them. The
// hooks use the new values from their next call, even while the game runs.
void apply(const core::Settings& settings)
{
    bool is_sprint_removed = settings.get_bool("RemoveSprintBlur");
    bool is_turn_removed = settings.get_bool("RemoveTurnBlur");
    bool is_leap_removed = settings.get_bool("RemoveTargetLeapBlur");
    is_sky_filter_removed = settings.get_bool("RemoveBluishFilter");
    is_alert_pulse_removed = settings.get_bool("RemoveHighSecurityPulse");

    blur::set_removed(is_sprint_removed, is_turn_removed, is_leap_removed);
    apply_flags();
    core::write_log("Sprint blur: %s. Camera-turn blur: %s. Target-point leap blur: %s. Slow "
                    "bluish filter: %s. High security pulse: %s.", describe(is_sprint_removed),
                    describe(is_turn_removed), describe(is_leap_removed),
                    describe(is_sky_filter_removed), describe(is_alert_pulse_removed));
}

}


// `mod::start` opens the log file, applies the first settings, and installs the blur and filter
// hooks. Each hook that cannot be installed leaves its effect vanilla, and the log says why.
void mod::start(const core::Settings& settings)
{
    // The log file is opened first; otherwise, it would miss the settings and install messages.
    core::mirror_log("screenfilters-log.txt", "Remove Screen Filters");
    apply(settings);

    blur::install();
    filters::install_task_log();
    filters::install_sky_filter();
    filters::install_alert_pulse();
}


// `mod::apply_settings` applies the settings saved in the Reloaded-II configuration window, even
// while the game runs.
void mod::apply_settings(const core::Settings& settings)
{
    apply(settings);
}


// `mod::set_suspended` restores the vanilla effects while the mod loader suspends the mod: it
// clears the filter flags and switches the hooks off.
void mod::set_suspended(bool is_suspended_now)
{
    is_suspended = is_suspended_now;
    apply_flags();
    core::set_hooks_enabled(!is_suspended_now);
}
