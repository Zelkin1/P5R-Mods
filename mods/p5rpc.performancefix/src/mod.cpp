#include <windows.h>

#include <string>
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

// The switch values from the settings, then the suspend and timer states. Suspending the mod
// turns every fix off and keeps the switch values.
bool is_trim_on = true;
bool is_smooth_on = true;
bool is_direct_travel_on = true;
bool is_suspended = false;
bool is_timer_raised = false;


// `read_timer_resolution_ms` returns the current Windows timer resolution for the start-up log.
// It returns 0 when `NtQueryTimerResolution` fails.
double read_timer_resolution_ms()
{
    ULONG minimum;
    ULONG maximum;
    ULONG current;
    if (NtQueryTimerResolution(&minimum, &maximum, &current) != 0) {
        return 0;
    }
    return current / HUNDRED_NS_PER_MS;
}


// `apply_timer` sets the Windows timer resolution to 1 ms when `is_on` is true, and restores it
// otherwise. `apply_all` turns it on while smooth loading is active. With the default resolution,
// the game's 1 ms load waits would wake up late.
void apply_timer(bool is_on)
{
    // Each `timeBeginPeriod` call needs one matching `timeEndPeriod` call; `is_timer_raised`
    // keeps them paired when the settings change several times.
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
// fixes, and the timer resolution. When `should_log` is true, each installed fix logs its state.
void apply_all(bool should_log)
{
    bool is_smooth_active = is_smooth_on && !is_suspended;
    uploads::apply(is_trim_on && !is_suspended, is_smooth_active, should_log);
    loading::apply(is_smooth_active, should_log);
    map_travel::apply(is_direct_travel_on && !is_suspended, should_log);
    apply_timer(is_smooth_active);
}


// `read_settings` copies the three switches from the mod settings.
void read_settings(const core::Settings& settings)
{
    is_trim_on = settings.get_bool("TrimUploads");
    is_smooth_on = settings.get_bool("SmoothTransitions");
    is_direct_travel_on = settings.get_bool("DirectMapTravel");
}


// `start_progress_log` starts a thread that asks each fix to log its counters every 30 seconds.
// Each fix writes a line only when its counters changed. The thread runs until the game exits.
void start_progress_log()
{
    std::thread([] {
        while (true) {
            Sleep(PROGRESS_LOG_PERIOD_MS);
            map_travel::log_progress();
            uploads::log_progress();
            loading::log_progress();
        }
    }).detach();
}

}


// `mod::start` sets the switches from the settings and installs the hooks. The constant-buffer
// upload hooks need a driver that supports partial constant-buffer updates.
void mod::start(const core::Settings& settings)
{
    core::mirror_log("performancefix-log.txt", "P5R Performance Fix");
    core::write_log("Windows timer resolution at start-up: %.3f ms.", read_timer_resolution_ms());

    // Set the switches before installing the hooks, without logging the fix states.
    read_settings(settings);
    apply_all(false);
    loading::install();

    // A failed driver check also leaves fast travel uninstalled, on purpose.
    // TODO: confirm why fast travel depends on the driver check.
    std::string message;
    bool is_driver_ok = uploads::check_driver(&message);
    core::write_log("Driver check: %s.", message.c_str());
    if (is_driver_ok) {
        uploads::install();
        map_travel::install();
    } else {
        core::write_log("Uploads stay as they are.");
    }
    start_progress_log();
}


// `mod::apply_settings` applies changed settings while the game runs, and logs the new states.
void mod::apply_settings(const core::Settings& settings)
{
    read_settings(settings);
    apply_all(true);
}


// `mod::set_suspended` turns every fix off while the mod is suspended, and restores the switches
// when it resumes.
void mod::set_suspended(bool is_suspended_now)
{
    is_suspended = is_suspended_now;
    apply_all(true);
}
