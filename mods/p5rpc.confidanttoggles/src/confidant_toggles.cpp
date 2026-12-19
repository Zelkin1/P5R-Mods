#include <atomic>

#include "core/hook.h"
#include "core/image.h"
#include "core/log.h"
#include "core/memory.h"
#include "core/mod_main.h"
#include "game.h"
#include "switches.h"

// Disables confidant abilities and Showtimes by filtering the answers of two game checks, and can
// stop Futaba from taking over All-Out Attacks. The mod never writes save data (ranks, unlock
// flags). Switching a toggle back on therefore restores the vanilla behavior.

namespace {

// Sizes of the disabled-ability and disabled-Showtime tables, above all `switches.h` values.
constexpr int ability_id_count = 512;
constexpr int showtime_count = 16;

// Original game functions that the hooks replace; each one is null until its hook exists.
struct Originals {
    game::CmmCheckEnableFunction *cmmCheckEnableFunc;
    game::GetShowtimeIndexFunction *getShowtimeIndex;
};

constinit Originals Orig = {};

// Game threads read these flags in the hooks while `mod::applySettings` updates them.
constinit std::atomic<bool> DisabledAbilities[ability_id_count];
constinit std::atomic<bool> DisabledShowtimes[showtime_count];
constinit bool IsTakeoverOn = true;
constinit bool IsSuspended = false;
constinit uint8_t *FutabaTakeoverImmediate = nullptr;        // null until `mod::start` finds it


// `onCmmCheckEnableFunc` replaces `CmmCheckEnableFunc` and reports a disabled ability as not
// unlocked, so that the save is untouched and the ability returns when switched back on.
int onCmmCheckEnableFunc(int function_id) {
    bool is_known_id = function_id >= 0 && function_id < ability_id_count;
    if (is_known_id && DisabledAbilities[function_id]) {
        return game::not_unlocked;
    }
    return Orig.cmmCheckEnableFunc(function_id);
}


// `onGetShowtimeIndex` replaces `GetShowtimeIndex` and reports a disabled Showtime as still
// locked, with the same -1 answer the game gives for a locked pair.
int onGetShowtimeIndex(int unit_a, int unit_b) {
    int index = Orig.getShowtimeIndex(unit_a, unit_b);
    bool is_known_index = index >= 0 && index < showtime_count;
    if (is_known_index && DisabledShowtimes[index]) {
        return game::no_showtime;
    }
    return index;
}


// `setFutabaTakeover` writes the immediate of the takeover roll at `immediate_slot`: the vanilla
// 1 when `is_on` is true, so that the takeover can play, and 0 otherwise.
void setFutabaTakeover(uint8_t *immediate_slot, bool is_on) {
    if (immediate_slot == nullptr) {
        return;
    }

    // With the `mov bl, 1` immediate at 0, a successful roll behaves like a failed one, and the
    // normal All-Out Attack plays.
    uint8_t value = is_on ? 1 : 0;
    if (*immediate_slot != value) {
        core::writeCode(immediate_slot, &value, sizeof value);
    }
}


// `hookCheck` hooks the game function found by `signature` with `detour`. It logs
// `missing_message` when the pattern is not found; `createHook` and `enableHook` log the rest.
template <typename Function>
void hookCheck(const char *signature,
               Function *detour,
               Function **original,
               const char *name,
               const char *missing_message) {

    uint8_t *address = core::findPattern(signature);
    if (address == nullptr) {
        core::writeLog("%s", missing_message);
        return;
    }
    if (core::createHook(address, detour, original) && core::enableHook(address)) {
        core::writeLog("Hooked %s at 0x%llX.", name, core::hex(address));
    }
}

}        // --------------------- END namespace ---------------------


// `mod::start` finds the Futaba takeover roll, applies the first settings, and hooks the two
// checks. The roll is found first, so that the first settings also patch it.
void mod::start(const core::Settings &Config) {
    // `findPattern` matches every fixed byte, and the pattern holds the `B3 01` of `mov bl, 1`
    // at `game::futaba_takeover_mov_offset`, so that the bytes need no second check.
    uint8_t *roll = core::findPattern(game::futaba_takeover_roll_signature);
    if (roll == nullptr) {
        core::writeLog("Could not find Futaba's All-Out Attack takeover roll (unsupported game "
                       "version?). It will not be toggled.");
    } else {
        uint8_t *mov_bl = &roll[game::futaba_takeover_mov_offset];
        FutabaTakeoverImmediate = &mov_bl[game::mov_immediate_index];
        core::writeLog("Found Futaba's All-Out Attack takeover roll at 0x%llX.",
                       core::hex(mov_bl));
    }

    mod::applySettings(Config);

    hookCheck(game::cmm_check_enable_func_signature, onCmmCheckEnableFunc,
              &Orig.cmmCheckEnableFunc, "confidant ability check",
              "Could not find the confidant ability check (unsupported game version?). Abilities "
              "will not be toggled.");
    hookCheck(game::get_showtime_index_signature, onGetShowtimeIndex, &Orig.getShowtimeIndex,
              "Showtime check",
              "Could not find the Showtime check (unsupported game version?). Showtimes will not "
              "be toggled.");
}


// `mod::applySettings` fills the tables of disabled abilities and Showtimes from the settings
// saved in the Reloaded-II configuration window, and patches the takeover roll, even in game.
void mod::applySettings(const core::Settings &Config) {
    // A switch that is off disables its ability ID. The new table is built first, and each flag
    // gets one store; clearing the shared table first would briefly enable disabled abilities.
    bool is_id_disabled[ability_id_count] = {};
    for (const switches::AbilitySwitch &Entry : switches::ability_switches) {
        if (!core::getBool(Config, Entry.setting)) {
            is_id_disabled[Entry.ability_id] = true;
        }
    }

    int disabled_ability_count = 0;
    for (int id = 0; id < ability_id_count; id++) {
        DisabledAbilities[id] = is_id_disabled[id];
        disabled_ability_count += is_id_disabled[id] ? 1 : 0;
    }

    // The position of each switch in `showtime_switches` is its Showtime index.
    int disabled_showtime_count = 0;
    int showtime_index = 0;
    for (const char *setting : switches::showtime_switches) {
        bool is_disabled = !core::getBool(Config, setting);
        DisabledShowtimes[showtime_index] = is_disabled;
        disabled_showtime_count += is_disabled ? 1 : 0;
        showtime_index++;
    }

    IsTakeoverOn = core::getBool(Config, "Futaba_AllOutAttackTakeover");
    core::writeLog("%d ability IDs and %d Showtimes disabled, Futaba's All-Out Attack "
                   "takeover %s.",
                   disabled_ability_count, disabled_showtime_count, IsTakeoverOn ? "on" : "off");
    setFutabaTakeover(FutabaTakeoverImmediate, IsSuspended || IsTakeoverOn);
}


// `mod::setSuspended` switches the hooks off while the mod loader suspends the mod, and restores
// the vanilla takeover roll.
void mod::setSuspended(bool is_suspended_now) {
    core::setHooksEnabled(!is_suspended_now);
    IsSuspended = is_suspended_now;
    setFutabaTakeover(FutabaTakeoverImmediate, IsSuspended || IsTakeoverOn);
}
