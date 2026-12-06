#include <atomic>

#include "core/hook.h"
#include "core/image.h"
#include "core/log.h"
#include "core/memory.h"
#include "core/mod_main.h"
#include "switches.h"

// Disables confidant abilities and Showtimes by filtering the answers of two game checks, and can
// stop Futaba from taking over All-Out Attacks. The mod never writes save data (ranks, unlock
// flags). Switching a toggle back on therefore restores the vanilla behavior.

namespace {

// `CmmCheckEnableFunc(function_id)` returns a value above 0 when a confidant ability is active.
// Every battle and field check calls it, as do the `CMM_CHECK_ENABLE_FUNC(_DETAIL)` flowscript
// functions.
const char* CMM_CHECK_ENABLE_FUNC_SIGNATURE =
    "40 53 55 56 41 54 41 56 48 83 EC 20 4C 8B 35 ?? ?? ?? ?? 41 BC 01 00 00 00 48 63 E9 45 0F "
    "B7 CC 45 8B 5E 10 47 8B 54 33 08";

// `GetShowtimeIndex(unit_a, unit_b)` returns the pair's index in the game's 8-entry Showtime
// table when the pair has an unlocked Showtime, and -1 otherwise. All battle-side Showtime checks
// call it.
const char* GET_SHOWTIME_INDEX_SIGNATURE =
    "48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 4C 89 64 24 20 55 41 56 41 57 48 8B EC 48 83 "
    "EC 40 44 8B 35 ?? ?? ?? ?? 4C 8D 55 C2 41 BC 01 00 00 00 C7 45 C0 03 00 04 00 33 DB C7 45 "
    "C4 05 01 00 30";

// The All-Out Attack sequence compares `rand() % 100` with a 50 or 70% chance. On success, it
// runs `mov bl, 1` to switch to Futaba's bomb takeover; otherwise, it runs `xor bl, bl`.
const char* FUTABA_TAKEOVER_ROLL_SIGNATURE =
    "44 8B C0 B8 1F 85 EB 51 41 F7 E0 C1 EA 05 6B CA 64 44 2B C1 44 3B C3 73 ?? B3 01 EB ?? 32 DB";
const int FUTABA_TAKEOVER_MOV_OFFSET = 25;              // the `B3` of `mov bl, 1` in the pattern
const int MOV_IMMEDIATE_INDEX = 1;                      // the immediate follows the opcode byte
const uint8_t MOV_BL_OPCODE = 0xB3;                     // x86 `mov bl, imm8`

// Sizes of the disabled-ability and disabled-Showtime tables. Both are above the largest values
// in `switches.h`, and the hooks pass any other ID or index to the game unchanged.
const int ABILITY_ID_COUNT = 512;
const int SHOWTIME_COUNT = 16;
const int NOT_UNLOCKED = 0;                             // `CmmCheckEnableFunc` result
const int NO_SHOWTIME = -1;                             // `GetShowtimeIndex` result when locked

using CmmCheckEnableFuncFn = int(int function_id);
using GetShowtimeIndexFn = int(int unit_a, int unit_b);

// Game threads read these flags in the hooks while `apply` updates them. Atomic flags avoid a
// data race.
std::atomic<bool> disabled_abilities[ABILITY_ID_COUNT];
std::atomic<bool> disabled_showtimes[SHOWTIME_COUNT];
CmmCheckEnableFuncFn* original_cmm_check_enable_func = nullptr;
GetShowtimeIndexFn* original_get_showtime_index = nullptr;
uint8_t* futaba_takeover_immediate = nullptr;           // null until `mod::start` finds it
bool is_takeover_on = true;
bool is_suspended = false;


// `on_cmm_check_enable_func` replaces `CmmCheckEnableFunc` and reports a disabled ability as not
// unlocked yet. This answer leaves the rank and flags in the save untouched. Switching the
// ability back on therefore restores it.
int on_cmm_check_enable_func(int function_id)
{
    bool is_known_id = function_id >= 0 && function_id < ABILITY_ID_COUNT;
    if (is_known_id && disabled_abilities[function_id]) {
        return NOT_UNLOCKED;
    }
    return original_cmm_check_enable_func(function_id);
}


// `on_get_showtime_index` replaces `GetShowtimeIndex` and reports a disabled Showtime as still
// locked, with the same -1 answer the game gives for a locked pair.
int on_get_showtime_index(int unit_a, int unit_b)
{
    int index = original_get_showtime_index(unit_a, unit_b);
    bool is_known_index = index >= 0 && index < SHOWTIME_COUNT;
    if (is_known_index && disabled_showtimes[index]) {
        return NO_SHOWTIME;
    }
    return index;
}


// `apply_futaba_takeover` patches the takeover roll to match the Futaba switch, and restores the
// vanilla byte while the mod is suspended.
void apply_futaba_takeover()
{
    if (futaba_takeover_immediate == nullptr) {
        return;
    }

    // With the `mov bl, 1` immediate at 0, a successful roll behaves like a failed one, and the
    // normal All-Out Attack plays.
    uint8_t value = is_suspended || is_takeover_on ? 1 : 0;
    if (*futaba_takeover_immediate != value) {
        core::write_code(futaba_takeover_immediate, &value, sizeof value);
    }
}


// `apply` copies the switches into the disabled-ability and disabled-Showtime tables, logs how
// many are off, and updates the Futaba takeover patch.
void apply(const core::Settings& settings)
{
    // A switch that is off disables its ability ID. The new table is built first, and each flag
    // gets one store; clearing the shared table first would briefly enable disabled abilities.
    bool is_id_disabled[ABILITY_ID_COUNT] = {};
    for (const AbilitySwitch& entry : ABILITY_SWITCHES) {
        if (!settings.get_bool(entry.setting)) {
            is_id_disabled[entry.ability_id] = true;
        }
    }

    int disabled_ability_count = 0;
    for (int id = 0; id < ABILITY_ID_COUNT; id++) {
        disabled_abilities[id] = is_id_disabled[id];
        disabled_ability_count += is_id_disabled[id] ? 1 : 0;
    }

    // The position of each switch in `SHOWTIME_SWITCHES` is its Showtime index.
    int disabled_showtime_count = 0;
    int showtime_index = 0;
    for (const char* setting : SHOWTIME_SWITCHES) {
        bool is_disabled = !settings.get_bool(setting);
        disabled_showtimes[showtime_index] = is_disabled;
        disabled_showtime_count += is_disabled ? 1 : 0;
        showtime_index++;
    }

    is_takeover_on = settings.get_bool("Futaba_AllOutAttackTakeover");
    core::write_log("%d ability IDs and %d Showtimes disabled, Futaba's All-Out Attack "
                    "takeover %s.", disabled_ability_count, disabled_showtime_count,
                    is_takeover_on ? "on" : "off");
    apply_futaba_takeover();
}


// `hook_check` finds a game function by its byte pattern and hooks it with `detour`. It logs
// `missing_message` when the pattern is not found; `create_hook` and `enable_hook` log the other
// errors.
template <typename Function>
void hook_check(const char* signature, Function* detour, Function** original, const char* name,
                const char* missing_message)
{
    uint8_t* address = core::find_pattern(signature);
    if (address == nullptr) {
        core::write_log("%s", missing_message);
        return;
    }
    if (core::create_hook(address, detour, original) && core::enable_hook(address)) {
        core::write_log("Hooked %s at 0x%llX.", name, core::hex(address));
    }
}


// `find_takeover_mov` returns the `mov bl, 1` instruction that starts Futaba's takeover in the
// All-Out Attack roll, or null when the roll is not found.
uint8_t* find_takeover_mov()
{
    uint8_t* roll = core::find_pattern(FUTABA_TAKEOVER_ROLL_SIGNATURE);
    if (roll == nullptr) {
        return nullptr;
    }

    // The opcode and value checks confirm that `FUTABA_TAKEOVER_MOV_OFFSET` still points to
    // `mov bl, 1` in the pattern; otherwise, the patch could overwrite a different instruction.
    uint8_t* mov_bl = &roll[FUTABA_TAKEOVER_MOV_OFFSET];
    bool is_mov_bl_one = mov_bl[0] == MOV_BL_OPCODE && mov_bl[MOV_IMMEDIATE_INDEX] == 1;
    if (!is_mov_bl_one) {
        return nullptr;
    }
    return mov_bl;
}

}


// `mod::start` applies the first settings, hooks the two checks, and finds the Futaba takeover
// roll. A part that is not found stays vanilla.
void mod::start(const core::Settings& settings)
{
    apply(settings);

    hook_check(CMM_CHECK_ENABLE_FUNC_SIGNATURE, on_cmm_check_enable_func,
               &original_cmm_check_enable_func, "confidant ability check",
               "Could not find the confidant ability check (unsupported game version?). Abilities "
               "will not be toggled.");
    hook_check(GET_SHOWTIME_INDEX_SIGNATURE, on_get_showtime_index, &original_get_showtime_index,
               "Showtime check",
               "Could not find the Showtime check (unsupported game version?). Showtimes will not "
               "be toggled.");

    uint8_t* mov_bl = find_takeover_mov();
    if (mov_bl == nullptr) {
        core::write_log("Could not find Futaba's All-Out Attack takeover roll (unsupported game "
                        "version?). It will not be toggled.");
        return;
    }

    futaba_takeover_immediate = &mov_bl[MOV_IMMEDIATE_INDEX];
    core::write_log("Found Futaba's All-Out Attack takeover roll at 0x%llX.", core::hex(mov_bl));
    apply_futaba_takeover();
}


// `mod::apply_settings` applies the settings saved in the Reloaded-II configuration window, even
// while the game runs.
void mod::apply_settings(const core::Settings& settings)
{
    apply(settings);
}


// `mod::set_suspended` switches the hooks off while the mod loader suspends the mod, and restores
// the vanilla takeover roll.
void mod::set_suspended(bool is_suspended_now)
{
    core::set_hooks_enabled(!is_suspended_now);
    is_suspended = is_suspended_now;
    apply_futaba_takeover();
}
