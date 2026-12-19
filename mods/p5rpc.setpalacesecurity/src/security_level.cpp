#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>

#include "core/hook.h"
#include "core/image.h"
#include "core/log.h"
#include "core/log_file.h"
#include "core/mod_main.h"
#include "game.h"

// Set Palace Security holds the Palace security level at a chosen value. This file finds the game
// functions that set and show the level, reads the game data they use, and hooks them. Nothing on
// disk changes, and the game saves the level as usual.
//
// The level is a game COUNT that changes through the security setter, the generic count setter,
// or a direct write followed by a meter refresh. Each hook below gives it the chosen level while
// the player is in a Palace.
//
// The mod never brings the security meter up by itself. Bringing it up outside a Palace would make
// the game load a danger texture that does not exist, and the game would then hang. A meter off
// screen is therefore given the level directly, and only a meter on screen animates a change.

namespace {

constexpr int event_log_max_lines = 2000;        // line limit for `events.log`

// Function addresses found by the signature search, or `nullptr` for each one not found.
struct GameFunctions {
    uint8_t *set_alert;
    uint8_t *set_count;
    uint8_t *refresh_alert_hud;
    uint8_t *activate_meter;
    uint8_t *show_meter;
    uint8_t *check_dungeon;
};

// Game data and functions found at startup; a member is null or 0 when it was not found.
struct GameAccess {
    int32_t *counts;              // game count array; two entries hold the security level
    uint8_t **meter_owner;        // global that points to the meter owner object
    game::FlagCheckFunction *flagCheck;        // flag test that the setter calls
    game::GetFieldFunction *getField;          // returns the current field object
    int major_offset;        // offset of the field major ID in the field work data
};

// Original game functions, called by the detours. Each one is null while its hook is missing.
struct Originals {
    game::SetAlertFunction *setAlert;
    game::SetCountFunction *setCount;
    game::RefreshAlertHudFunction *refreshAlertHud;
    game::ActivateMeterFunction *activateMeter;
    game::ShowMeterFunction *showMeter;
};

// Filled by `mod::start` from the setter and FLD_CHECK_DUNGEON code before the hooks are enabled.
constinit GameAccess Resolved = {
    .counts = nullptr,
    .meter_owner = nullptr,
    .flagCheck = nullptr,
    .getField = nullptr,
    .major_offset = 0,
};

// Trampolines to the hooked game functions. Only the hooks that `installHooks` created are set.
constinit Originals Orig = {
    .setAlert = nullptr,
    .setCount = nullptr,
    .refreshAlertHud = nullptr,
    .activateMeter = nullptr,
    .showMeter = nullptr,
};

core::LogFile EventLog;

// The settings could change while a hook runs on a game thread.
constinit std::atomic<bool> IsLevelFixed = false;
constinit std::atomic<int> ChosenLevel = 0;        // 0-100, clamped by `mod::applySettings`
constinit std::atomic<bool> IsTraceOn = false;
constinit std::atomic<bool> IsHoldLogged = false;        // the first hold has been logged
constinit bool IsEventLogTried = false;                  // `events.log` is opened at most once


// `readFieldMajor` returns the current field major ID, read the same way as FLD_CHECK_DUNGEON
// reads it. It returns -1 outside the field, or when that function was not found.
int readFieldMajor(const GameAccess &Access) {
    if (Access.getField == nullptr) {
        return -1;
    }

    // The field getter returns null outside the field.
    uint8_t *field = Access.getField();
    if (field == nullptr) {
        return -1;
    }

    // `major_offset` comes from the 16-bit load in FLD_CHECK_DUNGEON.
    uint8_t *work = game::readFieldWork(field);
    if (work == nullptr) {
        return -1;
    }
    int major = core::readAt<uint16_t>(work, Access.major_offset);
    return major;
}


// `isInPalace` repeats the game's FLD_CHECK_DUNGEON test (field major ID 100-199). The test
// depends only on the location; battles, events, menus and hidden HUDs do not change its result.
bool isInPalace(const GameAccess &Access, const game::AlertMeter *Meter) {
    if (Access.getField != nullptr) {
        int major = readFieldMajor(Access);
        bool is_palace_field = major >= game::dungeon_first && major <= game::dungeon_last;
        return is_palace_field;
    }

    // Without FLD_CHECK_DUNGEON, the fallback is the FLD_ALERT_GET_VISIBLE test (meter in use).
    // Events and battles can switch the meter off; the level could then change there.
    bool is_meter_in_use =
        Meter != nullptr && ((Meter->state & game::meter_on) != 0 || Meter->alpha > 0);
    return is_meter_in_use;
}


// `syncMeter` gives the meter a value without an animation, the same way the game's show,
// switch and disabled-meter refresh code do. A later refresh then finds no change to show.
void syncMeter(game::AlertMeter *Meter, int value) {
    Meter->count = value;
    Meter->from = value;
    Meter->shown = value;
    Meter->second_from = Meter->second_count;
    Meter->second_shown = Meter->second_count;
}


// `setCounts` writes `level`, raised to the calling-card minimum once the calling card is sent,
// into both security COUNTs, and returns it. `is_logged` limits the hold log line to one.
int setCounts(const GameAccess &Access, int level, std::atomic<bool> &is_logged) {
    // The game would raise the level to the calling-card minimum anyway.
    int target = level;
    bool is_after_calling_card = Access.flagCheck(game::calling_card_flag) != 0;
    if (target < game::calling_card_minimum && is_after_calling_card) {
        target = game::calling_card_minimum;
    }

    // Both COUNTs are set: the game uses COUNT 135 instead of 131 in the story parts with the
    // second meter.
    bool is_already_set = Access.counts[game::alert_count] == target &&
                          Access.counts[game::other_alert_count] == target;
    if (!is_already_set) {
        Access.counts[game::alert_count] = target;
        Access.counts[game::other_alert_count] = target;
        if (!is_logged.exchange(true)) {
            core::writeLog("Holding the security level at %d%% (shown once per session).", target);
        }
    }
    return target;
}


// `formatAlpha` prints the meter alpha with at most 2 decimals and no trailing zeros
// ("1", "0.5", "0.25").
void formatAlpha(float alpha, char *text, size_t text_size) {
    std::snprintf(text, text_size, "%.2f", alpha);
    size_t last_index = std::strlen(text) - 1;
    char *end = &text[last_index];
    while (*end == '0') {
        *end = '\0';
        end--;
    }
    if (*end == '.') {
        *end = '\0';
    }
}


// When tracing is on, `trace` writes one line per hooked call to the Reloaded console and to
// `events.log`: the call, the field, the meter state, and the COUNT value before and after it.
void trace(const char *what,
           const game::AlertMeter *Meter,
           bool is_palace,
           int count_before,
           int index) {

    if (!IsTraceOn) {
        return;
    }

    // Describe the meter.
    char state[128];
    if (Meter == nullptr) {
        std::snprintf(state, sizeof state, "no meter");
    } else {
        char alpha[32];
        formatAlpha(Meter->alpha, alpha, sizeof alpha);
        bool is_on_screen = (Meter->flags & game::meter_on_screen) != 0;
        std::snprintf(state, sizeof state, "meter %s, on=%u, alpha=%s, shows %d",
                      is_on_screen ? "on screen" : "off screen", Meter->state & game::meter_on,
                      alpha, Meter->shown);
    }

    // Write the whole line to both outputs.
    char line[512];
    std::snprintf(line, sizeof line, "%s: field %d (%s), %s; count 0x%X %d -> %d", what,
                  readFieldMajor(Resolved), is_palace ? "Palace" : "not a Palace", state, index,
                  count_before, Resolved.counts[index]);
    core::writeLog("%s", line);
    core::writeLine(EventLog, line);
}


// `onSetAlert` replaces the security setter. Scripts (being spotted, ambushes, safe rooms) and
// native code use this setter. In a Palace, the hook passes on the chosen level instead.
int64_t onSetAlert(int index, int value) {
    bool is_alert_count = index == game::alert_count || index == game::other_alert_count;
    if (!IsLevelFixed || !is_alert_count) {
        return Orig.setAlert(index, value);
    }

    // Give an off-screen meter the level first; otherwise, the setter would find a change and
    // bring the meter up.
    int level = ChosenLevel;
    game::AlertMeter *Meter = game::findMeter(*Resolved.meter_owner);
    bool is_palace = isInPalace(Resolved, Meter);
    int count_before = Resolved.counts[index];
    if (is_palace) {
        bool is_off_screen = Meter == nullptr || (Meter->flags & game::meter_on_screen) == 0;
        if (is_off_screen) {
            int target = setCounts(Resolved, level, IsHoldLogged);
            if (Meter != nullptr)
                syncMeter(Meter, target);
        }
        if (!IsHoldLogged.exchange(true)) {
            core::writeLog("Holding the security level at %d%% (shown once per session).", level);
        }
    }

    // The setter receives the chosen level rather than the target level, and applies its own
    // 0-100 clamp and calling-card minimum.
    int64_t result = Orig.setAlert(index, is_palace ? level : value);
    char what[64];
    std::snprintf(what, sizeof what, "setter(0x%X, %d)", index, value);
    trace(what, Meter, is_palace, count_before, index);
    return result;
}


// `onSetCount` replaces the generic COUNT setter (SET_COUNT) for the two security COUNTs. In a
// Palace, it sets the target level, and a meter off screen gets it at once.
void onSetCount(int index, int value) {
    bool is_alert_count = index == game::alert_count || index == game::other_alert_count;
    if (!IsLevelFixed || !is_alert_count) {
        Orig.setCount(index, value);
        return;
    }

    game::AlertMeter *Meter = game::findMeter(*Resolved.meter_owner);
    bool is_palace = isInPalace(Resolved, Meter);
    int count_before = Resolved.counts[index];
    int new_value = value;
    if (is_palace) {
        new_value = setCounts(Resolved, ChosenLevel, IsHoldLogged);
        if (Meter != nullptr && (Meter->flags & game::meter_on_screen) == 0)
            syncMeter(Meter, new_value);
        if (!IsHoldLogged.exchange(true)) {
            core::writeLog("Holding the security level at %d%% (shown once per session).",
                           new_value);
        }
    }

    // Unlike the security setter, this setter receives the target level. TODO: confirm that it
    // applies no calling-card minimum.
    Orig.setCount(index, new_value);
    char what[64];
    std::snprintf(what, sizeof what, "SET_COUNT(0x%X, %d)", index, value);
    trace(what, Meter, is_palace, count_before, index);
}


// `onRefreshAlertHud` replaces the meter refresh, called after a direct count write (such as
// CALL_ALERT_CHANGE); in a Palace, it sets the level back before the meter reads it.
int onRefreshAlertHud() {
    if (!IsLevelFixed) {
        return Orig.refreshAlertHud();
    }

    game::AlertMeter *Meter = game::findMeter(*Resolved.meter_owner);
    bool is_palace = isInPalace(Resolved, Meter);
    int count_before = Resolved.counts[game::alert_count];
    if (is_palace) {
        int target = setCounts(Resolved, ChosenLevel, IsHoldLogged);
        if (Meter != nullptr && (Meter->flags & game::meter_on_screen) == 0)
            syncMeter(Meter, target);
    }

    int result = Orig.refreshAlertHud();
    trace("meter refresh", Meter, is_palace, count_before, game::alert_count);
    return result;
}


// `onActivateMeter` replaces the meter switch, which a Palace area load turns on; in a Palace,
// the counts and meter receive the target level first, undoing changes made outside (a new day).
void onActivateMeter(uint8_t is_on) {
    if (!IsLevelFixed || is_on == 0) {
        Orig.activateMeter(is_on);
        return;
    }

    game::AlertMeter *Meter = game::findMeter(*Resolved.meter_owner);
    bool is_palace = isInPalace(Resolved, Meter);
    int count_before = Resolved.counts[game::alert_count];
    if (is_palace && Meter != nullptr) {
        syncMeter(Meter, setCounts(Resolved, ChosenLevel, IsHoldLogged));
    }

    Orig.activateMeter(is_on);
    trace("meter on", Meter, is_palace, count_before, game::alert_count);
}


// `onShowMeter` replaces the meter fade (FLD_ALERT_VISIBLE). When the meter fades in after a
// menu, an event or a battle in a Palace, it shows the target level.
void onShowMeter(uint8_t is_shown) {
    if (!IsLevelFixed || is_shown == 0) {
        Orig.showMeter(is_shown);
        return;
    }

    // A meter off screen gets the level at once. A meter still on screen animates to it with a
    // refresh after the fade starts.
    game::AlertMeter *Meter = game::findMeter(*Resolved.meter_owner);
    bool is_palace = isInPalace(Resolved, Meter);
    int count_before = Resolved.counts[game::alert_count];
    bool needs_refresh = false;
    if (is_palace && Meter != nullptr) {
        int target = setCounts(Resolved, ChosenLevel, IsHoldLogged);
        if ((Meter->flags & game::meter_on_screen) == 0) {
            syncMeter(Meter, target);
        } else {
            needs_refresh = Meter->count != target;
        }
    }

    Orig.showMeter(is_shown);
    if (needs_refresh && Orig.refreshAlertHud != nullptr) {
        Orig.refreshAlertHud();
    }
    trace("meter fade-in", Meter, is_palace, count_before, game::alert_count);
}


// `isSetterAsExpected` checks the setter instructions that `readGameAccess` reads addresses from,
// because another game version or a mod patch would make those reads return wrong addresses.
bool isSetterAsExpected(const uint8_t *setter) {
    constexpr uint8_t call_opcode = 0xE8;
    constexpr uint8_t meter_offset_byte = game::meter_offset;
    if (setter == nullptr) {
        return false;
    }

    bool is_flag_call = setter[game::flag_check_call_offset] == call_opcode;
    bool is_counts_load =
        core::bytesMatch(&setter[game::counts_load_offset], {0x41, 0x8B, 0x94, 0xB0});
    bool is_owner_load =
        core::bytesMatch(&setter[game::meter_owner_load_offset], {0x48, 0x8B, 0x05});
    bool is_meter_load =
        core::bytesMatch(&setter[game::meter_load_offset], {0x48, 0x8B, 0x48, meter_offset_byte});
    bool is_expected = is_flag_call && is_counts_load && is_owner_load && is_meter_load;
    return is_expected;
}


// `readGameAccess` returns the count table, the security meter owner, and the flag check from
// the setter instructions, and the field getter and the field major offset from the Palace check.
GameAccess readGameAccess(const GameFunctions &Functions) {
    // The count load adds its displacement to the image base in `r8`, not to the address of the
    // next instruction. The displacement is therefore an offset from the image base.
    uint8_t *setter = Functions.set_alert;
    uint8_t *counts_load = &setter[game::counts_load_offset];
    int32_t counts_offset = core::readI32(&counts_load[game::counts_displacement_offset]);
    uint8_t *meter_owner =
        core::ripTarget(&setter[game::meter_owner_load_offset], game::mov_rip_length);
    uint8_t *flag_check = core::callTarget(&setter[game::flag_check_call_offset]);
    GameAccess Access = {
        .counts = reinterpret_cast<int32_t *>(core::imageAddress(counts_offset)),
        .meter_owner = reinterpret_cast<uint8_t **>(meter_owner),
        .flagCheck = reinterpret_cast<game::FlagCheckFunction *>(flag_check),
        .getField = nullptr,
        .major_offset = 0,
    };

    // Without the Palace check, `isInPalace` treats the meter being in use as a sign that the
    // player is in a Palace.
    if (Functions.check_dungeon != nullptr) {
        Access.getField = reinterpret_cast<game::GetFieldFunction *>(
            core::callTarget(&Functions.check_dungeon[game::field_getter_call_offset]));
        uint8_t *major_load = &Functions.check_dungeon[game::major_load_offset];
        Access.major_offset = core::readI32(&major_load[game::major_displacement_offset]);
    } else {
        core::writeLog("Could not find the game's Palace check (FLD_CHECK_DUNGEON); the mod acts "
                       "while the security meter is in use instead.");
    }
    return Access;
}


// `hookOptional` hooks a function the mod can work without, and returns its entry for the summary
// line in the log, or an empty text when the search did not find it (logged) or the hook failed.
template <typename Function>
std::string hookOptional(uint8_t *target,
                         Function *detour,
                         Function **original,
                         const char *name,
                         const char *missing_message) {

    if (target == nullptr) {
        core::writeLog("%s", missing_message);
        return "";
    }
    if (!core::createHook(target, detour, original)) {
        return "";
    }

    char entry[96];
    std::snprintf(entry, sizeof entry, ", %s at 0x%llX", name, core::hex(target));
    return entry;
}


// `installHooks` hooks the security setter and each optional function that the search found,
// enables the hooks, and logs one line that lists them and the game data addresses of `Access`.
void installHooks(const GameFunctions &Functions,
                  const GameAccess &Access,
                  Originals &Trampolines) {

    // The game changes the level mostly through the setter, and the optional hooks are useless
    // without its hook. A failure here stops before them.
    std::string found_list;
    char setter_entry[64];
    std::snprintf(setter_entry, sizeof setter_entry, "setter at 0x%llX",
                  core::hex(Functions.set_alert));
    if (!core::createHook(Functions.set_alert, onSetAlert, &Trampolines.setAlert)) {
        return;
    }
    found_list += setter_entry;

    found_list +=
        hookOptional(Functions.set_count, onSetCount, &Trampolines.setCount, "count setter",
                     "Could not find the game's generic count setter; a script that "
                     "sets the level directly is corrected at the next change.");
    found_list += hookOptional(Functions.refresh_alert_hud, onRefreshAlertHud,
                               &Trampolines.refreshAlertHud, "meter refresh",
                               "Could not find the security meter's refresh; the meter may show "
                               "other values until it next updates.");
    found_list += hookOptional(Functions.activate_meter, onActivateMeter,
                               &Trampolines.activateMeter, "meter switch",
                               "Could not find the security meter's switch; on entering a Palace "
                               "the level is set at its first change.");
    found_list +=
        hookOptional(Functions.show_meter, onShowMeter, &Trampolines.showMeter, "meter fade",
                     "Could not find the security meter's fade; after an event the "
                     "level is set at its next change.");

    // The hooks are switched on only after every original pointer is set; otherwise, a
    // replacement could run and call a null original.
    core::setHooksEnabled(true);

    char palace_check[96];
    if (Functions.check_dungeon != nullptr) {
        std::snprintf(palace_check, sizeof palace_check,
                      "Palace check at 0x%llX, field major at +0x%X",
                      core::hex(Functions.check_dungeon), Access.major_offset);
    } else {
        std::snprintf(palace_check, sizeof palace_check, "no Palace check");
    }
    core::writeLog("Hooked the security level (%s; counts at 0x%llX, meter at 0x%llX, %s).",
                   found_list.c_str(), core::hex(Access.counts), core::hex(Access.meter_owner),
                   palace_check);
}


}        // --------------------- END namespace ---------------------


// `mod::start` applies the settings, finds the game functions, and hooks them. Only the security
// setter is required; each other function that is missing is logged with what it changes.
void mod::start(const core::Settings &Config) {
    mod::applySettings(Config);

    // Search the game code for each function.
    GameFunctions Functions = {
        .set_alert = core::findPattern(game::set_alert_signature),
        .set_count = core::findPattern(game::set_count_signature),
        .refresh_alert_hud = core::findPattern(game::refresh_alert_hud_signature),
        .activate_meter = core::findPattern(game::activate_meter_signature),
        .show_meter = core::findPattern(game::show_meter_signature),
        .check_dungeon = core::findPattern(game::check_dungeon_signature),
    };

    // The setter instructions hold the addresses of the count table, the meter, and the flag
    // check, and the setter changes the level most often. Nothing is hooked without it.
    if (!isSetterAsExpected(Functions.set_alert)) {
        core::writeLog("Could not find the game's security-level setter (unsupported game "
                       "version, or another mod has changed it); the security level stays "
                       "vanilla.");
        return;
    }

    Resolved = readGameAccess(Functions);
    installHooks(Functions, Resolved, Orig);
}


// `mod::applySettings` stores the chosen level, the hold switch, and the trace switch, also when
// the user changes them while the game runs, and logs the hold.
void mod::applySettings(const core::Settings &Config) {
    // The level is stored first; otherwise, the log line below would show the previous level.
    ChosenLevel = std::clamp(core::getInt(Config, "Level"), 0, game::max_level);

    // The hooks stay installed, and pass every call to the game while the hold is off.
    bool is_enabled = core::getBool(Config, "FixLevel");
    IsLevelFixed = is_enabled;
    if (is_enabled) {
        core::writeLog("Security level fixed at %d%%.", ChosenLevel.load());
    } else {
        core::writeLog("Security level: vanilla.");
    }

    // `events.log` is opened the first time tracing is switched on, with no retry.
    bool is_tracing = core::getBool(Config, "LogEvents");
    if (is_tracing && !IsEventLogTried) {
        IsEventLogTried = true;
        constexpr const char *title = "Set Palace Security Level events";
        if (!core::openLogFile(EventLog, "events.log", title, event_log_max_lines)) {
            core::writeLog("Could not open events.log; events go to the console only.");
        }
    }
    IsTraceOn = is_tracing;
}


// `mod::setSuspended` switches all hooks off while the mod loader suspends the mod, and back on
// when it resumes the mod.
void mod::setSuspended(bool is_suspended) {
    core::setHooksEnabled(!is_suspended);
}
