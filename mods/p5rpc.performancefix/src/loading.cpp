// The code in loading.cpp shortens three game-thread waits during area changes: the sound-bank
// release, the synchronous CRI FS file waits, and the 1 ms polls in CRI FS's request wait. Each
// fix redirects one call in the game code, and `apply` turns all three on or off.

#include <windows.h>

#include <atomic>
#include <cstdint>

#include "core/image.h"
#include "core/log.h"
#include "core/memory.h"
#include "game.h"
#include "performance_fix.h"

// `releaseSoundBankEntry` (thunks.S) receives the redirected `criAtomExAcb_Release` call and
// jumps to `releaseSoundBank`, with the sound slot (rsi + r14 in the game) as `slot`.
extern "C" {
void releaseSoundBankEntry();
void releaseSoundBank(void *acb, const uint8_t *slot);
}

namespace loading {

namespace {

constexpr double yield_poll_ms = 0.1;          // poll interval while a wait yields
constexpr double yield_for_ms = 1.0;           // yielding time before a wait sleeps on the timer
constexpr double new_wait_gap_ms = 0.2;        // a longer gap between two polls starts a new wait
// Timer sleep after the yielding time: 0.5 ms, the finest step this timer gives on common PCs.
constexpr LONGLONG timer_sleep_100ns = 5000;
constexpr DWORD high_resolution_timer = 0x2;        // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
HANDLE const no_timer =
    INVALID_HANDLE_VALUE;        // no high-resolution timer before Windows 10 1803

// `apply` sets `IsEnabled`; the redirected calls stay in place and read it on each call.
constinit std::atomic<bool> IsEnabled = true;
// Counts of shortened waits, updated on game threads, and the counts at the last progress log.
constinit std::atomic<int> AsyncReleases = 0;
constinit std::atomic<int> FileWaitSteps = 0;
constinit std::atomic<int> ShortPolls = 0;
constinit int LoggedReleases = 0;
constinit int LoggedSteps = 0;
constinit int LoggedPolls = 0;

// Game and CRI functions found by the install functions.
constinit game::ReleaseAsyncFunction releaseAsync = nullptr;
constinit game::ReleaseFunction release = nullptr;
constinit game::VoidFunction executeServer = nullptr;
constinit game::IntFunction readThreadModel = nullptr;
constinit game::VoidFunction runFileStep = nullptr;
constinit LARGE_INTEGER CounterFrequency;
constinit bool IsAnyInstalled = false;        // `apply` logs only when a fix is in place

// Per waiting thread: its timer, and the counter at its wait start and at its latest poll end.
constinit thread_local HANDLE PollTimer = nullptr;
constinit thread_local LONGLONG WaitStart = 0;
constinit thread_local LONGLONG LastPollEnd = 0;


// `redirectCall` points the `call` at `call` to `routine` through a jump near the game code,
// which a 32-bit offset can reach; it returns the jump, or null.
uint8_t *redirectCall(uint8_t *call, const void *routine) {
    uint8_t *jump = core::placeJumpNear(call, routine);
    if (jump == nullptr || !core::retargetCall(call, jump)) {
        return nullptr;
    }
    return jump;
}


// `executeFileMain` stands in for the shared server's ExecuteMain and adds a CRI FS server step,
// so that the game's file waits (`criFs_ExecuteMain`, `Sleep(1)`) need not wait for a 60 Hz tick.
void executeFileMain() {
    // The step guards its work with atomic busy flags, and a game thread may run it next to CRI's
    // server thread. In the thread models without that thread, ExecuteMain already runs the step.
    executeServer();
    if (IsEnabled && readThreadModel() == game::thread_model_own_thread) {
        FileWaitSteps++;
        runFileStep();
    }
}


// `readCounter` returns the performance counter, in ticks of `CounterFrequency`.
LONGLONG readCounter() {
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    return counter.QuadPart;
}


// `waitOnTimer` sleeps 0.5 ms on `timer`, the calling thread's high-resolution timer, or
// `Sleep(1)` where Windows has no such timer.
void waitOnTimer(HANDLE &timer) {
    // Create the thread's timer at its first timer sleep.
    if (timer == nullptr) {
        HANDLE created =
            CreateWaitableTimerExW(nullptr, nullptr, high_resolution_timer, TIMER_ALL_ACCESS);
        timer = created != nullptr ? created : no_timer;
    }

    // A negative due time is relative to now.
    LARGE_INTEGER due;
    due.QuadPart = -timer_sleep_100ns;
    bool is_timer_set =
        timer != no_timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
    if (!is_timer_set) {
        Sleep(1);
        return;
    }
    WaitForSingleObject(timer, INFINITE);
}


// `pollSleep` stands in for `Sleep(1)` in the CRI FS request wait, which lasts about 2 ms per
// missing file: it polls each 0.1 ms in the first millisecond, then sleeps 0.5 ms on a timer.
void pollSleep(DWORD milliseconds) {
    if (!IsEnabled || milliseconds != 1) {
        Sleep(milliseconds);
        return;
    }

    // Find the start of the current wait.
    LONGLONG now = readCounter();
    LONGLONG frequency = CounterFrequency.QuadPart;
    auto new_wait_gap = static_cast<LONGLONG>(new_wait_gap_ms * frequency / 1000);
    if (now - LastPollEnd > new_wait_gap) {
        WaitStart = now;
    }

    // Measured in game, the 0.1 ms polls cut the file lookups of one area change from 40-47 ms to
    // 4-10 ms. The timer sleeps keep a longer wait from holding a core busy.
    auto yield_time = static_cast<LONGLONG>(yield_for_ms * frequency / 1000);
    if (now - WaitStart < yield_time) {
        LONGLONG end = now + static_cast<LONGLONG>(yield_poll_ms * frequency / 1000);
        while (readCounter() < end) {
            SwitchToThread();
        }
    } else {
        waitOnTimer(PollTimer);
    }

    // The end time of this poll tells the next poll whether it continues the same wait.
    ShortPolls++;
    LastPollEnd = readCounter();
}


// `installSoundBanks` points the `criAtomExAcb_Release` call of the sound-slot release at
// `releaseSoundBankEntry`, after checking its target; it returns whether it redirected the call.
bool installSoundBanks() {
    // Find the slot release and `criAtomExAcb_ReleaseAsync`.
    uint8_t *slot_release = core::findPattern(game::slot_release_signature);
    auto *asyncFunction = reinterpret_cast<game::ReleaseAsyncFunction>(
        core::findPattern(game::release_async_signature));
    if (slot_release == nullptr || asyncFunction == nullptr) {
        core::writeLog("Could not find the game's sound-bank release (unsupported game version, "
                       "or another mod changed it); area changes still wait for sound banks.");
        return false;
    }

    // Leave the call alone when another mod retargeted it; without a match for the release, any
    // target passes. TODO: confirm why the check is skipped then.
    uint8_t *call = &slot_release[game::release_call_offset];
    uint8_t *release_function = core::findPattern(game::release_signature);
    uint8_t *target = core::callTarget(call);
    bool is_cri_release = release_function == nullptr || target == release_function;
    if (!is_cri_release) {
        core::writeLog("The game's sound-bank release call at 0x%llX does not point at CRI's "
                       "release (another mod?); left alone.",
                       core::hex(call));
        return false;
    }

    // Store both CRI releases for `releaseSoundBank`, then redirect the call.
    releaseAsync = asyncFunction;
    release = reinterpret_cast<game::ReleaseFunction>(target);
    uint8_t *jump = redirectCall(call, reinterpret_cast<void *>(releaseSoundBankEntry));
    if (jump == nullptr) {
        core::writeLog("No memory near the game code for the sound-bank routine; area changes "
                       "still wait for sound banks.");
        return false;
    }

    core::writeLog("Area changes release sound banks without waiting (call at 0x%llX, routine at "
                   "0x%llX, criAtomExAcb_ReleaseAsync at 0x%llX).",
                   core::hex(call), core::hex(jump),
                   core::hex(reinterpret_cast<void *>(releaseAsync)));
    return true;
}


// `installFileWaits` points the server call in `criFs_ExecuteMain` at `executeFileMain`, and
// returns whether it did. The code after `criFs_ExecuteMain` must be the CRI FS server step.
bool installFileWaits() {
    // Find `criFs_ExecuteMain` and the server-step registration.
    uint8_t *function = core::findPattern(game::execute_main_signature);
    uint8_t *registration = core::findPattern(game::register_signature);
    if (function == nullptr || registration == nullptr) {
        core::writeLog("Could not find CRI's file-system ExecuteMain (unsupported game version, "
                       "or another mod changed it); file waits stay as they are.");
        return false;
    }

    // Find both calls and the server step.
    uint8_t *call = &function[game::server_call_offset];
    uint8_t *step = &function[game::server_step_offset];
    uint8_t *threaded_call = &step[game::threaded_call_offset];
    uint8_t *registered_step =
        core::ripTarget(&registration[game::register_lea_offset], game::lea_length);

    // The pattern holds the `call` opcode at `game::server_call_offset`; only the call in the
    // step, past the end of the pattern, needs a test.
    constexpr uint8_t call_opcode = 0xE8;

    if (threaded_call[0] != call_opcode || registered_step != step) {
        core::writeLog("CRI's file-system ExecuteMain at 0x%llX does not look as expected; file "
                       "waits stay as they are.",
                       core::hex(function));
        return false;
    }

    // Store the CRI functions for `executeFileMain`, then redirect the server call.
    executeServer = reinterpret_cast<game::VoidFunction>(core::callTarget(call));
    readThreadModel = reinterpret_cast<game::IntFunction>(core::callTarget(threaded_call));
    runFileStep = reinterpret_cast<game::VoidFunction>(step);
    uint8_t *jump = redirectCall(call, reinterpret_cast<void *>(executeFileMain));
    if (jump == nullptr) {
        core::writeLog("No memory near the game code for the file-wait routine; file waits stay "
                       "as they are.");
        return false;
    }

    core::writeLog("File waits run CRI's file-system step right away (criFs_ExecuteMain at "
                   "0x%llX, routine at 0x%llX, file-system step at 0x%llX).",
                   core::hex(function), core::hex(jump), core::hex(step));
    return true;
}


// `installShortPolls` points the `Sleep` call in CRI FS's request wait at `pollSleep`, and
// returns whether it did.
bool installShortPolls() {
    // Find the `Sleep` call.
    uint8_t *request_wait = core::findPattern(game::wait_signature);
    if (request_wait == nullptr) {
        core::writeLog("Could not find CRI FS's request wait (unsupported game version, or "
                       "another mod changed it); its polls stay at 1 ms.");
        return false;
    }

    uint8_t *call = &request_wait[game::sleep_call_offset];

    // Read the counter frequency before the redirected call can reach `pollSleep`.
    QueryPerformanceFrequency(&CounterFrequency);
    uint8_t *jump = redirectCall(call, reinterpret_cast<void *>(pollSleep));
    if (jump == nullptr) {
        core::writeLog("No memory near the game code for the poll routine; CRI FS's request wait "
                       "keeps its 1 ms polls.");
        return false;
    }

    core::writeLog("CRI FS's request wait polls every 0.1 ms (Sleep call at 0x%llX, routine at "
                   "0x%llX).",
                   core::hex(call), core::hex(jump));
    return true;
}

}        // --------------------- END namespace ---------------------


// `install` redirects the game calls for the three loading fixes. When the game code for a fix
// does not match, its install function logs the reason and leaves that code unchanged.
void install() {
    bool is_release_installed = installSoundBanks();
    bool is_wait_installed = installFileWaits();
    bool is_poll_installed = installShortPolls();
    IsAnyInstalled = is_release_installed || is_wait_installed || is_poll_installed;
}


// `apply` turns the loading fixes on or off, and logs the new state when at least one fix is in
// place.
void apply(bool is_on) {
    IsEnabled = is_on;
    if (!IsAnyInstalled) {
        return;
    }

    if (is_on) {
        core::writeLog("Area changes: sound banks released without waiting, file waits run right "
                       "away.");
    } else {
        core::writeLog("Area changes: sound banks released and file waits the vanilla way "
                       "(waiting).");
    }
}


// `logProgress` logs the counts of shortened waits when they changed since its last log.
void logProgress() {
    // Read each count once; game threads keep updating them during the log.
    int releases = AsyncReleases;
    int steps = FileWaitSteps;
    int polls = ShortPolls;
    bool is_unchanged = releases == LoggedReleases && steps == LoggedSteps && polls == LoggedPolls;
    if (is_unchanged) {
        return;
    }

    LoggedReleases = releases;
    LoggedSteps = steps;
    LoggedPolls = polls;
    core::writeLog("So far: %d sound banks released without waiting, %d file-wait steps run "
                   "right away, %d short file-wait polls.",
                   releases, steps, polls);
}

}        // --------------------- END namespace loading ---------------------


// `releaseSoundBank` stands in for `criAtomExAcb_Release`, which waits 20 to 60 ms per area
// change for the bank's voices; `criAtomExAcb_ReleaseAsync` leaves that to CRI's server thread.
void releaseSoundBank(void *acb, const uint8_t *slot) {
    // Only a bank loaded from its files is released asynchronously: the game could reuse the
    // memory of a bank in game memory before CRI's server thread releases it.
    int32_t slot_type = game::readSlotType(slot);
    if (loading::IsEnabled && slot_type == game::slot_type_files) {
        loading::AsyncReleases++;
        loading::releaseAsync(acb, nullptr, nullptr);
        return;
    }
    loading::release(acb);
}
