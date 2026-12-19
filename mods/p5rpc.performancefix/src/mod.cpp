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

constexpr DWORD progress_log_period_ms = 30000;
constexpr UINT timer_period_ms = 1;
constexpr double hundred_ns_per_ms = 10000.0;        // `NtQueryTimerResolution` uses 100 ns units

// The switch values from the settings.
struct Switches {
    bool is_trim_on;                 // `TrimUploads` setting
    bool is_smooth_on;               // `SmoothTransitions` setting
    bool is_direct_travel_on;        // `DirectMapTravel` setting
};

// The switches from the most recent settings, unchanged by a suspend, and the suspend state.
constinit Switches UserSwitches = {};
constinit bool IsModSuspended = false;


// `readTimerResolutionMs` returns the current Windows timer resolution for the start-up log.
double readTimerResolutionMs() {
    // The query fails only on bad pointers; the zeros keep a failed query from logging garbage.
    ULONG minimum = 0;
    ULONG maximum = 0;
    ULONG current = 0;
    NtQueryTimerResolution(&minimum, &maximum, &current);
    double resolution_ms = current / hundred_ns_per_ms;
    return resolution_ms;
}


// `applyTimer` sets the Windows timer resolution to 1 ms while `is_on`, and restores it otherwise,
// so that the game's 1 ms load waits wake up on time.
void applyTimer(bool is_on) {
    // Each `timeBeginPeriod` call needs one matching `timeEndPeriod` call; `is_timer_raised`
    // keeps them paired when the settings change several times.
    static bool is_timer_raised = false;
    if (is_on == is_timer_raised) {
        return;
    }

    if (is_on) {
        timeBeginPeriod(timer_period_ms);
    } else {
        timeEndPeriod(timer_period_ms);
    }
    is_timer_raised = is_on;
}


// `applyAll` sets each fix from its switch, all of them off while the mod is suspended.
// `SmoothTransitions` covers small buffers, loading fixes and the timer; each fix logs its state.
void applyAll(const Switches &Selected, bool is_suspended) {
    bool is_smooth_active = Selected.is_smooth_on && !is_suspended;
    uploads::apply(Selected.is_trim_on && !is_suspended, is_smooth_active);
    loading::apply(is_smooth_active);
    map_travel::apply(Selected.is_direct_travel_on && !is_suspended);
    applyTimer(is_smooth_active);
}


// `readSettings` returns the three switches from the mod settings.
Switches readSettings(const core::Settings &Config) {
    bool is_trim_on = core::getBool(Config, "TrimUploads");
    bool is_smooth_on = core::getBool(Config, "SmoothTransitions");
    bool is_direct_travel_on = core::getBool(Config, "DirectMapTravel");
    return Switches{
        .is_trim_on = is_trim_on,
        .is_smooth_on = is_smooth_on,
        .is_direct_travel_on = is_direct_travel_on,
    };
}

}        // --------------------- END namespace ---------------------


// `mod::start` sets the switches from the settings, installs the hooks, and starts the progress
// log; the upload hooks need a driver that supports partial constant-buffer updates.
void mod::start(const core::Settings &Config) {
    core::mirrorLog("performancefix-log.txt", "P5R Performance Fix");
    core::writeLog("Windows timer resolution at start-up: %.3f ms.", readTimerResolutionMs());

    // Set the switches before installing the hooks; the fixes log no state before they are
    // installed.
    UserSwitches = readSettings(Config);
    applyAll(UserSwitches, IsModSuspended);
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
            Sleep(progress_log_period_ms);
            map_travel::logProgress();
            uploads::logProgress();
            loading::logProgress();
        }
    }).detach();
}


// `mod::applySettings` applies changed settings while the game runs, and logs the new states.
void mod::applySettings(const core::Settings &Config) {
    UserSwitches = readSettings(Config);
    applyAll(UserSwitches, IsModSuspended);
}


// `mod::setSuspended` turns every fix off while the mod is suspended, and restores the switches
// when it resumes.
void mod::setSuspended(bool is_suspended) {
    IsModSuspended = is_suspended;
    applyAll(UserSwitches, IsModSuspended);
}
