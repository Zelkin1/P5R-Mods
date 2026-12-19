// The code in loading.cpp shortens three game-thread waits during area changes: the sound-bank
// release, the synchronous CRI FS file waits, and the 1 ms polls in CRI FS's request wait. Each
// fix redirects one call in the game code, and `apply` turns all three on or off.

#include <windows.h>

#include <atomic>
#include <cstdint>

#include "core/image.h"
#include "core/log.h"
#include "core/memory.h"
#include "performance_fix.h"

// `release_sound_bank_entry` (in thunks.S) receives the redirected `criAtomExAcb_Release` call,
// adds the sound slot (rsi + r14 in the game's slot release) as `slot`, and jumps to
// `release_sound_bank`.
extern "C" {
void release_sound_bank_entry();
void release_sound_bank(void* acb, const uint8_t* slot);
}

namespace loading {

namespace {

// In the game's sound-slot release: the slot-type check, then `call criAtomExAcb_Release` with the
// bank at [rsi + r14 + 0x220], where rsi + r14 is the slot.
const char* const SLOT_RELEASE_SIG =
    "42 83 7C 36 08 02 75 0F 4A 8B 8C 36 28 02 00 00 E8 ?? ?? ?? ?? EB 0D 4A 8B 8C 36 20 02 00 00 "
    "E8 ?? ?? ?? ?? 4A 8B 8C 36 30 02 00 00";
const int RELEASE_CALL_OFFSET = 0x1F;           // `call criAtomExAcb_Release` in the pattern
// Start of `criAtomExAcb_ReleaseAsync(acb, callback, object)` in CRI ADX2 2.22. It marks the bank,
// and CRI's server thread releases it later.
const char* const RELEASE_ASYNC_SIG =
    "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 49 8B F0 48 8B EA 48 8B D9 48 85 "
    "C9 75 12 44 8D 41 FE 48 8D 15 ?? ?? ?? ?? E8 ?? ?? ?? ?? EB 33 48 83 C1 40 E8";
// Start of `criAtomExAcb_Release(acb)` and its wait loop: stop voices, check, run the server,
// `Sleep(10)`.
const char* const RELEASE_SIG =
    "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B D9 48 85 C9 75 15 44 8D 41 FE 48 8D 15 ?? "
    "?? ?? ?? E8 ?? ?? ?? ?? E9 ?? ?? ?? ?? 48 8B 71 20 33 FF EB 35 E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? "
    "B9 0A 00 00 00 E8";
// The slot type at +8: 0 for a bank loaded from its .acb/.awb files, 1 for a bank in game memory,
// and 2 for another kind that the game releases elsewhere.
const int SLOT_TYPE_OFFSET = 8;
const int32_t SLOT_TYPE_FILES = 0;

// `criFs_ExecuteMain` (sub rsp, 28h; call to the shared server's ExecuteMain; xor eax, eax;
// add rsp, 28h; ret), followed by the start of the CRI FS server step.
const char* const EXECUTE_MAIN_SIG =
    "48 83 EC 28 E8 ?? ?? ?? ?? 33 C0 48 83 C4 28 C3 48 83 EC 28 FF 05 ?? ?? ?? ?? 33 C9 E8";
const int SERVER_CALL_OFFSET = 4;               // the call in `criFs_ExecuteMain`
const int SERVER_STEP_OFFSET = 0x10;            // the server step after `criFs_ExecuteMain`
const int THREADED_CALL_OFFSET = 0x11;          // in the step: call to CRI's thread-model getter
// CRI FS registers its server step on CRI's server as type 5: `mov edx, 5; lea rcx, [rip + step];
// call`.
const char* const REGISTER_SIG = "BA 05 00 00 00 48 8D 0D ?? ?? ?? ?? E8";
const int REGISTER_LEA_OFFSET = 5;
const int LEA_LENGTH = 7;
const int THREAD_MODEL_OWN_THREAD = 0;          // CRI's server runs on its own thread (P5R's case)

// CRI FS's request wait from its 4th instruction: `criFs_ExecuteMain(); Sleep(1)` until the
// request is done. The pattern skips the first bytes of the function; otherwise, it would not
// match after another mod hooked the function.
const char* const WAIT_SIG =
    "48 8B FA 48 8B D9 EB 12 E8 ?? ?? ?? ?? B9 01 00 00 00 E8 ?? ?? ?? ?? 48 8B CB 48 8D 54 24 38 "
    "E8 ?? ?? ?? ?? 8B 44 24 38 83 F8 01 74";
const int SLEEP_CALL_OFFSET = 0x12;             // `call Sleep` (CRI's sleep wrapper, ecx = 1)

const double YIELD_POLL_MS = 0.1;               // poll interval while a wait yields
const double YIELD_FOR_MS = 1.0;                // yielding time before a wait sleeps on the timer
const double NEW_WAIT_GAP_MS = 0.2;             // a longer gap between two polls starts a new wait
// Timer sleep after the yielding time: 0.5 ms, the finest step this timer gives on common PCs.
const LONGLONG TIMER_SLEEP_100NS = 5000;
const DWORD HIGH_RESOLUTION_TIMER = 0x2;        // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
HANDLE const NO_TIMER = INVALID_HANDLE_VALUE;   // no high-resolution timer before Windows 10 1803

using ReleaseAsyncFunction = void (*)(void* acb, void* callback, void* object);
using ReleaseFunction = void (*)(void* acb);
using VoidFunction = void (*)();
using IntFunction = int (*)();

// `apply` sets `is_enabled`; the redirected calls stay in place and read it on each call.
std::atomic<bool> is_enabled = true;
// Counts of shortened waits, updated on game threads, and the counts at the last progress log.
std::atomic<int> async_releases = 0;
std::atomic<int> file_wait_steps = 0;
std::atomic<int> short_polls = 0;
int logged_releases = 0;
int logged_steps = 0;
int logged_polls = 0;

// Game and CRI functions found by the install functions.
ReleaseAsyncFunction release_async = nullptr;
ReleaseFunction release = nullptr;
VoidFunction execute_server = nullptr;
IntFunction read_thread_model = nullptr;
VoidFunction run_file_step = nullptr;
LARGE_INTEGER counter_frequency;
bool is_any_installed = false;                  // `apply` logs only when a fix is in place

// The waitable timer of each waiting thread, and the counter values at the start of its current
// wait and at the end of its last poll.
thread_local HANDLE poll_timer = nullptr;
thread_local LONGLONG wait_start = 0;
thread_local LONGLONG last_poll_end = 0;


// `redirect_call` points the `call` instruction at `call` to `routine`, through a jump placed near
// the game code; otherwise, the call's 32-bit offset could fall short of the mod's code. It
// returns the jump, or null when no nearby memory is free or the call cannot be changed.
uint8_t* redirect_call(uint8_t* call, const void* routine)
{
    uint8_t* jump = core::place_jump_near(call, routine);
    if (jump == nullptr || !core::retarget_call(call, jump)) {
        return nullptr;
    }
    return jump;
}


// `execute_file_main` stands in for the shared server's ExecuteMain in `criFs_ExecuteMain`, and
// adds a CRI FS server step. The game's synchronous file waits loop on `criFs_ExecuteMain` and
// `Sleep(1)`; without the step, each wait would advance only at the next 60 Hz server tick.
void execute_file_main()
{
    // The step guards its work with atomic busy flags, and a game thread may run it next to CRI's
    // server thread. In the thread models without that thread, ExecuteMain already runs the step.
    execute_server();
    if (is_enabled && read_thread_model() == THREAD_MODEL_OWN_THREAD) {
        file_wait_steps++;
        run_file_step();
    }
}


// `read_counter` returns the performance counter, in ticks of `counter_frequency`.
LONGLONG read_counter()
{
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    return counter.QuadPart;
}


// `wait_on_timer` sleeps 0.5 ms on `timer`, the calling thread's high-resolution timer, or
// `Sleep(1)` where Windows has no such timer.
void wait_on_timer(HANDLE& timer)
{
    // Create the thread's timer at its first timer sleep.
    if (timer == nullptr) {
        HANDLE created = CreateWaitableTimerExW(nullptr, nullptr, HIGH_RESOLUTION_TIMER,
                                                TIMER_ALL_ACCESS);
        timer = created != nullptr ? created : NO_TIMER;
    }

    // A negative due time is relative to now.
    LARGE_INTEGER due;
    due.QuadPart = -TIMER_SLEEP_100NS;
    bool is_timer_set =
        timer != NO_TIMER && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
    if (!is_timer_set) {
        Sleep(1);
        return;
    }
    WaitForSingleObject(timer, INFINITE);
}


// `poll_sleep` stands in for `Sleep` in CRI FS's request wait. Each missing optional file in an
// area load costs one wait, and `Sleep(1)` lasts about 2 ms even with a 1 ms Windows timer. The
// first millisecond of a wait yields in 0.1 ms polls, and 0.5 ms timer sleeps follow.
void poll_sleep(DWORD milliseconds)
{
    if (!is_enabled || milliseconds != 1) {
        Sleep(milliseconds);
        return;
    }

    // Find the start of the current wait.
    LONGLONG now = read_counter();
    LONGLONG frequency = counter_frequency.QuadPart;
    auto new_wait_gap = static_cast<LONGLONG>(NEW_WAIT_GAP_MS * frequency / 1000);
    if (now - last_poll_end > new_wait_gap) {
        wait_start = now;
    }

    // Measured in game, the 0.1 ms polls cut the file lookups of one area change from 40-47 ms to
    // 4-10 ms. The timer sleeps keep a longer wait from holding a core busy.
    auto yield_time = static_cast<LONGLONG>(YIELD_FOR_MS * frequency / 1000);
    if (now - wait_start < yield_time) {
        LONGLONG end = now + static_cast<LONGLONG>(YIELD_POLL_MS * frequency / 1000);
        while (read_counter() < end) {
            SwitchToThread();
        }
    } else {
        wait_on_timer(poll_timer);
    }

    // The end time of this poll tells the next poll whether it continues the same wait.
    short_polls++;
    last_poll_end = read_counter();
}


// `install_sound_banks` points the `criAtomExAcb_Release` call in the game's sound-slot release at
// `release_sound_bank_entry`, after checking that the call still targets CRI's release. It
// returns whether it redirected the call.
bool install_sound_banks()
{
    // Find the slot release and `criAtomExAcb_ReleaseAsync`.
    uint8_t* slot_release = core::find_pattern(SLOT_RELEASE_SIG);
    auto* async_function = reinterpret_cast<ReleaseAsyncFunction>(
        core::find_pattern(RELEASE_ASYNC_SIG));
    if (slot_release == nullptr || async_function == nullptr) {
        core::write_log("Could not find the game's sound-bank release (unsupported game version, "
                        "or another mod changed it); area changes still wait for sound banks.");
        return false;
    }

    // Leave the call alone when another mod retargeted it. Without a match for `RELEASE_SIG`, any
    // call target passes. TODO: confirm why the check is skipped then.
    uint8_t* call = &slot_release[RELEASE_CALL_OFFSET];
    uint8_t* release_function = core::find_pattern(RELEASE_SIG);
    uint8_t* target = core::call_target(call);
    bool is_cri_release = release_function == nullptr || target == release_function;
    if (!is_cri_release) {
        core::write_log("The game's sound-bank release call at 0x%llX does not point at CRI's "
                        "release (another mod?); left alone.", core::hex(call));
        return false;
    }

    // Store both CRI releases for `release_sound_bank`, then redirect the call.
    release_async = async_function;
    release = reinterpret_cast<ReleaseFunction>(target);
    uint8_t* jump = redirect_call(call, reinterpret_cast<void*>(release_sound_bank_entry));
    if (jump == nullptr) {
        core::write_log("No memory near the game code for the sound-bank routine; area changes "
                        "still wait for sound banks.");
        return false;
    }

    core::write_log("Area changes release sound banks without waiting (call at 0x%llX, routine at "
                    "0x%llX, criAtomExAcb_ReleaseAsync at 0x%llX).", core::hex(call),
                    core::hex(jump), core::hex(reinterpret_cast<void*>(release_async)));
    return true;
}


// `install_file_waits` points the server call in `criFs_ExecuteMain` at `execute_file_main`, and
// returns whether it did. The code after `criFs_ExecuteMain` must be the CRI FS server step.
bool install_file_waits()
{
    // Find `criFs_ExecuteMain` and the server-step registration.
    uint8_t* function = core::find_pattern(EXECUTE_MAIN_SIG);
    uint8_t* registration = core::find_pattern(REGISTER_SIG);
    if (function == nullptr || registration == nullptr) {
        core::write_log("Could not find CRI's file-system ExecuteMain (unsupported game version, "
                        "or another mod changed it); file waits stay as they are.");
        return false;
    }

    // Find both calls and the server step.
    uint8_t* call = &function[SERVER_CALL_OFFSET];
    uint8_t* step = &function[SERVER_STEP_OFFSET];
    uint8_t* threaded_call = &step[THREADED_CALL_OFFSET];
    uint8_t* registered_step = core::rip_target(&registration[REGISTER_LEA_OFFSET], LEA_LENGTH);

    // The pattern holds the `call` opcode at `SERVER_CALL_OFFSET`; only the call in the step,
    // past the end of the pattern, needs a test.
    const uint8_t CALL_OPCODE = 0xE8;

    if (threaded_call[0] != CALL_OPCODE || registered_step != step) {
        core::write_log("CRI's file-system ExecuteMain at 0x%llX does not look as expected; file "
                        "waits stay as they are.", core::hex(function));
        return false;
    }

    // Store the CRI functions for `execute_file_main`, then redirect the server call.
    execute_server = reinterpret_cast<VoidFunction>(core::call_target(call));
    read_thread_model = reinterpret_cast<IntFunction>(core::call_target(threaded_call));
    run_file_step = reinterpret_cast<VoidFunction>(step);
    uint8_t* jump = redirect_call(call, reinterpret_cast<void*>(execute_file_main));
    if (jump == nullptr) {
        core::write_log("No memory near the game code for the file-wait routine; file waits stay "
                        "as they are.");
        return false;
    }

    core::write_log("File waits run CRI's file-system step right away (criFs_ExecuteMain at "
                    "0x%llX, routine at 0x%llX, file-system step at 0x%llX).",
                    core::hex(function), core::hex(jump), core::hex(step));
    return true;
}


// `install_short_polls` points the `Sleep` call in CRI FS's request wait at `poll_sleep`, and
// returns whether it did.
bool install_short_polls()
{
    // Find the `Sleep` call.
    uint8_t* request_wait = core::find_pattern(WAIT_SIG);
    if (request_wait == nullptr) {
        core::write_log("Could not find CRI FS's request wait (unsupported game version, or "
                        "another mod changed it); its polls stay at 1 ms.");
        return false;
    }

    uint8_t* call = &request_wait[SLEEP_CALL_OFFSET];

    // Read the counter frequency before the redirected call can reach `poll_sleep`.
    QueryPerformanceFrequency(&counter_frequency);
    uint8_t* jump = redirect_call(call, reinterpret_cast<void*>(poll_sleep));
    if (jump == nullptr) {
        core::write_log("No memory near the game code for the poll routine; CRI FS's request wait "
                        "keeps its 1 ms polls.");
        return false;
    }

    core::write_log("CRI FS's request wait polls every 0.1 ms (Sleep call at 0x%llX, routine at "
                    "0x%llX).", core::hex(call), core::hex(jump));
    return true;
}

}


// `install` redirects the game calls for the three loading fixes. When the game code for a fix
// does not match, its install function logs the reason and leaves that code unchanged.
void install()
{
    bool is_release_installed = install_sound_banks();
    bool is_wait_installed = install_file_waits();
    bool is_poll_installed = install_short_polls();
    is_any_installed = is_release_installed || is_wait_installed || is_poll_installed;
}


// `apply` turns the loading fixes on or off, and logs the new state when at least one fix is in
// place.
void apply(bool is_on)
{
    is_enabled = is_on;
    if (!is_any_installed) {
        return;
    }

    if (is_on) {
        core::write_log("Area changes: sound banks released without waiting, file waits run right "
                        "away.");
    } else {
        core::write_log("Area changes: sound banks released and file waits the vanilla way "
                        "(waiting).");
    }
}


// `log_progress` logs the counts of shortened waits when they changed since its last log.
void log_progress()
{
    // Read each count once; game threads keep updating them during the log.
    int releases = async_releases;
    int steps = file_wait_steps;
    int polls = short_polls;
    bool is_unchanged = releases == logged_releases && steps == logged_steps &&
                        polls == logged_polls;
    if (is_unchanged) {
        return;
    }

    logged_releases = releases;
    logged_steps = steps;
    logged_polls = polls;
    core::write_log("So far: %d sound banks released without waiting, %d file-wait steps run "
                    "right away, %d short file-wait polls.", releases, steps, polls);
}

}


// `release_sound_bank` stands in for `criAtomExAcb_Release` in the game's sound-slot release.
// That function waits (server run, `Sleep(10)`) until no voice plays from the bank, 20 to 60 ms
// per area change, while `criAtomExAcb_ReleaseAsync` leaves the release to CRI's server thread.
void release_sound_bank(void* acb, const uint8_t* slot)
{
    // Only a bank loaded from its files (slot type 0) takes the asynchronous release. A bank in
    // game memory keeps the waiting release; otherwise, the game could reuse that memory as soon
    // as the call returns, before CRI's server thread releases the bank.
    int32_t slot_type = core::read_i32(&slot[loading::SLOT_TYPE_OFFSET]);
    if (loading::is_enabled && slot_type == loading::SLOT_TYPE_FILES) {
        loading::async_releases++;
        loading::release_async(acb, nullptr, nullptr);
        return;
    }
    loading::release(acb);
}
