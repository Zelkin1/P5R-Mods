#include <windows.h>

#include <thread>

#include "core/log.h"
#include "core/mod_main.h"
#include "performance_fix.h"

// This file holds the Performance Fix entry points. They read the three settings, turn the
// constant-buffer upload, loading, and fast travel fixes on or off, and start the progress log.

// `NtQueryTimerResolution` is an undocumented ntdll export, and the Windows headers do not
// declare it.
extern "C" LONG NTAPI NtQueryTimerResolution(PULONG minimum, PULONG maximum, PULONG current);

namespace {

const DWORD PROGRESS_LOG_PERIOD_MS = 30000;
const UINT TIMER_PERIOD_MS = 1;
const double HUNDRED_NS_PER_MS = 10000.0;        // `NtQueryTimerResolution` uses 100 ns units

// The switch values from the settings.
struct Switches {
    bool is_trim_on;                             // `TrimUploads` setting
    bool is_smooth_on;                           // `SmoothTransitions` setting
    bool is_direct_travel_on;                    // `DirectMapTravel` setting
};

// The switches from the most recent settings, unchanged by a suspend, and the suspend state.
Switches current_switches = {};
bool is_mod_suspended = false;


// `read_timer_resolution_ms` returns the current Windows timer resolution for the start-up log.
double read_timer_resolution_ms()
{
    // The query fails only on bad pointers; the zeros keep a failed query from logging garbage.
    ULONG minimum = 0;
    ULONG maximum = 0;
    ULONG current = 0;
    NtQueryTimerResolution(&minimum, &maximum, &current);
    double resolution_ms = current / HUNDRED_NS_PER_MS;
    return resolution_ms;
}


// `apply_timer` sets the Windows timer resolution to 1 ms when `is_on` is true, and restores it
// otherwise. `apply_all` turns it on while smooth loading is active. With the default resolution,
// the game's 1 ms load waits would wake up late.
void apply_timer(bool is_on)
{
    // Each `timeBeginPeriod` call needs one matching `timeEndPeriod` call; `is_timer_raised`
    // keeps them paired when the settings change several times.
    static bool is_timer_raised = false;
    if (is_on == is_timer_raised) {
        return;
    }

    if (is_on) {
        timeBeginPeriod(TIMER_PERIOD_MS);
    } else {
        timeEndPeriod(TIMER_PERIOD_MS);
    }
    is_timer_raised = is_on;
}


// `apply_all` turns each fix on or off from its switch, and turns all of them off while the mod
// is suspended. The `SmoothTransitions` switch controls the small constant buffers, the loading
// fixes, and the timer resolution. Each installed fix logs its state.
void apply_all(const Switches& switches, bool is_suspended)
{
    bool is_smooth_active = switches.is_smooth_on && !is_suspended;
    uploads::apply(switches.is_trim_on && !is_suspended, is_smooth_active);
    loading::apply(is_smooth_active);
    map_travel::apply(switches.is_direct_travel_on && !is_suspended);
    apply_timer(is_smooth_active);
}


// `read_settings` returns the three switches from the mod settings.
Switches read_settings(const core::Settings& settings)
{
    bool is_trim_on = settings.get_bool("TrimUploads");
    bool is_smooth_on = settings.get_bool("SmoothTransitions");
    bool is_direct_travel_on = settings.get_bool("DirectMapTravel");
    return Switches{
        .is_trim_on = is_trim_on,
        .is_smooth_on = is_smooth_on,
        .is_direct_travel_on = is_direct_travel_on,
    };
}

}


// `mod::start` sets the switches from the settings, installs the hooks, and starts the progress
// log. The constant-buffer upload hooks need a driver that supports partial constant-buffer
// updates.
void mod::start(const core::Settings& settings)
{
    core::mirror_log("performancefix-log.txt", "P5R Performance Fix");
    core::write_log("Windows timer resolution at start-up: %.3f ms.", read_timer_resolution_ms());

    // Set the switches before installing the hooks; the fixes log no state before they are
    // installed.
    current_switches = read_settings(settings);
    apply_all(current_switches, is_mod_suspended);
    loading::install();

    // A failed driver check also leaves fast travel uninstalled, on purpose.
    // TODO: confirm why fast travel depends on the driver check.
    if (uploads::install()) {
        map_travel::install();
    }

    // Each fix logs its counters every 30 seconds, only when they changed. The thread runs until
    // the game exits.
    std::thread([] {
        while (true) {
            Sleep(PROGRESS_LOG_PERIOD_MS);
            map_travel::log_progress();
            uploads::log_progress();
            loading::log_progress();
        }
    }).detach();
}


// `mod::apply_settings` applies changed settings while the game runs, and logs the new states.
void mod::apply_settings(const core::Settings& settings)
{
    current_switches = read_settings(settings);
    apply_all(current_switches, is_mod_suspended);
}


// `mod::set_suspended` turns every fix off while the mod is suspended, and restores the switches
// when it resumes.
void mod::set_suspended(bool is_suspended)
{
    is_mod_suspended = is_suspended;
    apply_all(current_switches, is_mod_suspended);
}
