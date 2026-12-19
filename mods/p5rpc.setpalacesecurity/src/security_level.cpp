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

// Start of the security setter (`SetAlertFn`). It clamps the value to 0-100, then
// raises it to the calling-card minimum. The offsets below point into its body:
// - `call BIT_CHK` for flag 0x20000050 (the game's flag check),
// - `mov edx, [r8+rsi*4+counts]`, with `r8` holding the image base, for the count table,
// - `mov rax, [rip+owner]`, then `mov rcx, [rax+0x48]` for the security meter.
const char* SET_ALERT_SIGNATURE =
    "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 33 DB 48 63 F1 8B FA 85 D2 79 04 8B FB EB 0A "
    "B8 64 00 00 00 3B F8 0F 4F F8 B9 50 00 00 20 E8";
const int FLAG_CHECK_CALL_OFFSET = 0x2D;
const int COUNTS_LOAD_OFFSET = 0x66;
const int COUNTS_DISPLACEMENT_OFFSET = 4;      // after REX, opcode, ModRM, and SIB
const int METER_OWNER_LOAD_OFFSET = 0x6E;
const int METER_LOAD_OFFSET = 0x75;
const int MOV_RIP_LENGTH = 7;                  // length of `mov rax, [rip+disp32]`

// Start of the generic COUNT setter (`SetCountFn`), up to its store into the counts.
const char* SET_COUNT_SIGNATURE =
    "4C 8D 0D ?? ?? ?? ?? 33 C0 4D 8B C1 0F 1F 40 00 41 39 08 74 ?? FF C0 49 83 C0 08 83 F8 02 "
    "72 ?? 48 63 C1 48 8D 0D ?? ?? ?? ?? 89 94 81";

// Start of the security meter refresh (`RefreshAlertHudFn`).
const char* REFRESH_ALERT_HUD_SIGNATURE =
    "40 57 48 83 EC 30 48 8D 0D ?? ?? ?? ?? 33 FF E8 ?? ?? ?? ?? 48 85 C0 75 06 48 83 C4 30 5F C3";

// Start of the function that turns the security meter on or off (`ActivateMeterFn`).
const char* ACTIVATE_METER_SIGNATURE =
    "48 89 5C 24 08 57 48 83 EC 20 48 8B 05 ?? ?? ?? ?? 0F B6 D9 BA 00 04 00 00 48 8B 78 48 48 8D "
    "8F E0 00 00 00 E8";

// Start of the function that fades the security meter in or out (`ShowMeterFn`). The
// FLD_ALERT_VISIBLE script command uses it.
const char* SHOW_METER_SIGNATURE =
    "40 53 48 83 EC 40 48 8B 05 ?? ?? ?? ?? 48 8B 58 48 48 63 83 E0 04 00 00 48 83 C0 0E 48 03 C0 "
    "8B 14 C3 83 FA 03 74";

// Handler for the FLD_CHECK_DUNGEON script command: `call GetField`, `mov rcx, [rax+0x48]`,
// `movzx eax, word [rcx+major]`, then true for field majors 100-199 (the Palaces).
const char* CHECK_DUNGEON_SIGNATURE =
    "48 83 EC 28 E8 ?? ?? ?? ?? 48 85 C0 74 ?? 48 8B 48 48 48 85 C9 74 ?? 0F B7 81 ?? ?? ?? ?? 33 "
    "D2 48 8B 0D ?? ?? ?? ?? 66 83 E8 64 66 83 F8 63";
const int FIELD_GETTER_CALL_OFFSET = 4;
const int MAJOR_LOAD_OFFSET = 0x17;            // the `movzx eax, word [rcx+major]` instruction
const int MAJOR_DISPLACEMENT_OFFSET = 3;       // after the 0F B7 81 opcode and ModRM

// Function addresses found by the signature search, or `nullptr` for each one not found.
struct GameFunctions {
    uint8_t* set_alert;
    uint8_t* set_count;
    uint8_t* refresh_alert_hud;
    uint8_t* activate_meter;
    uint8_t* show_meter;
    uint8_t* check_dungeon;
};

// Signatures of the hooked game functions and of the game functions that the mod calls.
// The security-level setter (`SetAlertFn`) takes an index in the game count array and the new
// level. TODO: confirm the meaning of the `SetAlertFn` and `RefreshAlertHudFn` return values.
using SetAlertFn = int64_t(int index, int value);
using SetCountFn = void(int index, int value);
using RefreshAlertHudFn = int();
using ActivateMeterFn = void(uint8_t is_on);
using ShowMeterFn = void(uint8_t is_shown);
using FlagCheckFn = uint8_t(uint32_t flag);
using GetFieldFn = uint8_t*();

// Offset of the alert meter pointer in the meter owner object, taken from the game's
// security-level setter. `is_setter_as_expected` checks that the setter still loads it there.
const int METER_OFFSET = 0x48;

// Game data and functions that the detours use, read from the setter and from
// FLD_CHECK_DUNGEON at startup. Each member stays null (or 0) when it was not found.
struct GameAccess {
    int32_t* counts;                // game count array; two entries hold the security level
    uint8_t** meter_owner;          // global that points to the meter owner object
    FlagCheckFn* flag_check;        // flag test that the setter calls
    GetFieldFn* get_field;          // returns the current field object
    int major_offset;               // offset of the field major ID in the field work data
};

// Original game functions, called by the detours. Each one is null while its hook is missing.
struct Originals {
    SetAlertFn* set_alert;
    SetCountFn* set_count;
    RefreshAlertHudFn* refresh_alert_hud;
    ActivateMeterFn* activate_meter;
    ShowMeterFn* show_meter;
};

const int ALERT_COUNT = 0x83;                   // COUNT 131: the security level in the Palaces
const int OTHER_ALERT_COUNT = 0x87;             // COUNT 135: used while flag 0x50000016 is set
const uint32_t CALLING_CARD_FLAG = 0x20000050;  // BIT_CHK flag, set once the calling card is sent
const int CALLING_CARD_MINIMUM = 80;            // game's lowest level while that flag is set
const int FIELD_WORK_OFFSET = 0x48;             // work data pointer in the current field object
const int DUNGEON_FIRST = 100;                  // first Palace field major ID (FLD_CHECK_DUNGEON)
const int DUNGEON_LAST = 199;                   // last Palace field major ID (FLD_CHECK_DUNGEON)
const uint32_t METER_ON_SCREEN = 1;             // `AlertMeter::flags` bit
const uint32_t METER_ON = 1;                    // `AlertMeter::state` bit
const int MAX_LEVEL = 100;                      // the game clamps the level to 0-100
const int EVENT_LOG_MAX_LINES = 2000;           // line limit for `events.log`

// The game's security meter (its alert HUD object), limited to the fields this mod uses.
struct AlertMeter {
    uint32_t unknown_0;
    // Bit 0: on screen. A refresh that finds a change while the bit is clear brings the meter up.
    uint32_t flags;
    uint32_t state;           // bit 0: the meter is on, and the game uses its Palace texture
    uint8_t unknown_c[0x38];
    float alpha;
    // Drawn value. The game copies `count` here when it shows the meter or turns it on.
    int32_t shown;
    int32_t second_shown;
    int32_t count;            // count value that the meter read last
    // Value that a refresh animates from. A refresh that finds it different from `count` shows
    // the change.
    int32_t from;
    int32_t second_count;     // second value pair, compared the same way by the refresh
    int32_t second_from;
};

static_assert(offsetof(AlertMeter, flags) == 0x04);
static_assert(offsetof(AlertMeter, state) == 0x08);
static_assert(offsetof(AlertMeter, alpha) == 0x44);
static_assert(offsetof(AlertMeter, shown) == 0x48);
static_assert(offsetof(AlertMeter, count) == 0x50);
static_assert(offsetof(AlertMeter, second_from) == 0x5C);

// Filled by `mod::start` from the setter and FLD_CHECK_DUNGEON code before the hooks are enabled.
GameAccess game = {
    .counts = nullptr,
    .meter_owner = nullptr,
    .flag_check = nullptr,
    .get_field = nullptr,
    .major_offset = 0,
};

// Trampolines to the hooked game functions. Only the hooks that `install_hooks` created are set.
Originals originals = {
    .set_alert = nullptr,
    .set_count = nullptr,
    .refresh_alert_hud = nullptr,
    .activate_meter = nullptr,
    .show_meter = nullptr,
};

// The settings could change while a hook runs on a game thread.
std::atomic<bool> is_level_fixed = false;
std::atomic<int> chosen_level = 0;              // 0-100, clamped by `mod::apply_settings`
std::atomic<bool> is_trace_on = false;
std::atomic<bool> is_hold_logged = false;       // the first hold has been logged
core::LogFile event_log;
bool is_event_log_tried = false;                // `events.log` is opened at most once


// `read_field_major` returns the current field major ID, read the same way as FLD_CHECK_DUNGEON
// reads it. It returns -1 outside the field, or when that function was not found.
int read_field_major(const GameAccess& access)
{
    if (access.get_field == nullptr) {
        return -1;
    }

    // The field getter returns null outside the field.
    uint8_t* field = access.get_field();
    if (field == nullptr) {
        return -1;
    }

    // `major_offset` comes from the 16-bit load in FLD_CHECK_DUNGEON.
    uint8_t* work = core::read_at<uint8_t*>(field, FIELD_WORK_OFFSET);
    if (work == nullptr) {
        return -1;
    }
    int major = core::read_at<uint16_t>(work, access.major_offset);
    return major;
}


// `find_meter` returns the security meter, or null while the game has none. The meter pointer
// sits at `METER_OFFSET` in the meter owner object `owner`, where the security setter reads it.
AlertMeter* find_meter(const uint8_t* owner)
{
    if (owner == nullptr) {
        return nullptr;
    }
    auto* meter = core::read_at<AlertMeter*>(owner, METER_OFFSET);
    return meter;
}


// `is_in_palace` repeats the game's FLD_CHECK_DUNGEON test (field major ID 100-199). The test
// depends only on the location; battles, events, menus and hidden HUDs do not change its result.
bool is_in_palace(const GameAccess& access, const AlertMeter* meter)
{
    if (access.get_field != nullptr) {
        int major = read_field_major(access);
        bool is_palace_field = major >= DUNGEON_FIRST && major <= DUNGEON_LAST;
        return is_palace_field;
    }

    // Without FLD_CHECK_DUNGEON, the fallback is the FLD_ALERT_GET_VISIBLE test (meter in use).
    // Events and battles can switch the meter off; the level could then change there.
    bool is_meter_in_use =
        meter != nullptr && ((meter->state & METER_ON) != 0 || meter->alpha > 0);
    return is_meter_in_use;
}


// `sync_meter` gives the meter a value without an animation, the same way the game's show,
// switch and disabled-meter refresh code do. A later refresh then finds no change to show.
void sync_meter(AlertMeter* meter, int value)
{
    meter->count = value;
    meter->from = value;
    meter->shown = value;
    meter->second_from = meter->second_count;
    meter->second_shown = meter->second_count;
}


// `set_counts` writes `level`, raised to the calling-card minimum once the calling card is sent,
// into both security COUNTs, and returns it. `is_logged` limits the hold log line to one.
int set_counts(const GameAccess& access, int level, std::atomic<bool>& is_logged)
{
    // The game would raise the level to the calling-card minimum anyway.
    int target = level;
    bool is_after_calling_card = access.flag_check(CALLING_CARD_FLAG) != 0;
    if (target < CALLING_CARD_MINIMUM && is_after_calling_card) {
        target = CALLING_CARD_MINIMUM;
    }

    // Both COUNTs are set: the game uses COUNT 135 instead of 131 in the story parts with the
    // second meter.
    bool is_already_set =
        access.counts[ALERT_COUNT] == target && access.counts[OTHER_ALERT_COUNT] == target;
    if (!is_already_set) {
        access.counts[ALERT_COUNT] = target;
        access.counts[OTHER_ALERT_COUNT] = target;
        if (!is_logged.exchange(true)) {
            core::write_log("Holding the security level at %d%% (shown once per session).",
                            target);
        }
    }
    return target;
}


// `format_alpha` prints the meter alpha with at most 2 decimals and no trailing zeros
// ("1", "0.5", "0.25").
void format_alpha(float alpha, char* text, size_t text_size)
{
    snprintf(text, text_size, "%.2f", alpha);
    size_t last_index = strlen(text) - 1;
    char* end = &text[last_index];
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
void trace(const char* what, const AlertMeter* meter, bool is_palace, int count_before, int index)
{
    if (!is_trace_on) {
        return;
    }

    // Describe the meter.
    char state[128];
    if (meter == nullptr) {
        snprintf(state, sizeof state, "no meter");
    } else {
        char alpha[32];
        format_alpha(meter->alpha, alpha, sizeof alpha);
        bool is_on_screen = (meter->flags & METER_ON_SCREEN) != 0;
        snprintf(state, sizeof state, "meter %s, on=%u, alpha=%s, shows %d",
                 is_on_screen ? "on screen" : "off screen", meter->state & METER_ON, alpha,
                 meter->shown);
    }

    // Write the whole line to both outputs.
    char line[512];
    snprintf(line, sizeof line, "%s: field %d (%s), %s; count 0x%X %d -> %d", what,
             read_field_major(game), is_palace ? "Palace" : "not a Palace", state, index,
             count_before, game.counts[index]);
    core::write_log("%s", line);
    event_log.write_line(line);
}


// `on_set_alert` replaces the security setter. Scripts (being spotted, ambushes, safe rooms) and
// native code use this setter. In a Palace, the hook passes on the chosen level instead.
int64_t on_set_alert(int index, int value)
{
    bool is_alert_count = index == ALERT_COUNT || index == OTHER_ALERT_COUNT;
    if (!is_level_fixed || !is_alert_count) {
        return originals.set_alert(index, value);
    }

    // Give an off-screen meter the level first; otherwise, the setter would find a change and
    // bring the meter up.
    int level = chosen_level;
    AlertMeter* meter = find_meter(*game.meter_owner);
    bool is_palace = is_in_palace(game, meter);
    int count_before = game.counts[index];
    if (is_palace) {
        bool is_off_screen = meter == nullptr || (meter->flags & METER_ON_SCREEN) == 0;
        if (is_off_screen) {
            int target = set_counts(game, level, is_hold_logged);
            if (meter != nullptr)
                sync_meter(meter, target);
        }
        if (!is_hold_logged.exchange(true)) {
            core::write_log("Holding the security level at %d%% (shown once per session).",
                            level);
        }
    }

    // The setter receives the chosen level rather than the target level, and applies its own
    // 0-100 clamp and calling-card minimum.
    int64_t result = originals.set_alert(index, is_palace ? level : value);
    char what[64];
    snprintf(what, sizeof what, "setter(0x%X, %d)", index, value);
    trace(what, meter, is_palace, count_before, index);
    return result;
}


// `on_set_count` replaces the generic COUNT setter (SET_COUNT) for the two security COUNTs. In a
// Palace, it sets the target level, and a meter off screen gets it at once.
void on_set_count(int index, int value)
{
    bool is_alert_count = index == ALERT_COUNT || index == OTHER_ALERT_COUNT;
    if (!is_level_fixed || !is_alert_count) {
        originals.set_count(index, value);
        return;
    }

    AlertMeter* meter = find_meter(*game.meter_owner);
    bool is_palace = is_in_palace(game, meter);
    int count_before = game.counts[index];
    int new_value = value;
    if (is_palace) {
        new_value = set_counts(game, chosen_level, is_hold_logged);
        if (meter != nullptr && (meter->flags & METER_ON_SCREEN) == 0)
            sync_meter(meter, new_value);
        if (!is_hold_logged.exchange(true)) {
            core::write_log("Holding the security level at %d%% (shown once per session).",
                            new_value);
        }
    }

    // Unlike the security setter, this setter receives the target level. TODO: confirm that it
    // applies no calling-card minimum.
    originals.set_count(index, new_value);
    char what[64];
    snprintf(what, sizeof what, "SET_COUNT(0x%X, %d)", index, value);
    trace(what, meter, is_palace, count_before, index);
}


// `on_refresh_alert_hud` replaces the meter refresh. Code that writes a count directly
// (CALL_ALERT_CHANGE, the delayed update after a battle) then calls it. In a Palace, the level is
// put back before the meter reads it.
int on_refresh_alert_hud()
{
    if (!is_level_fixed) {
        return originals.refresh_alert_hud();
    }

    AlertMeter* meter = find_meter(*game.meter_owner);
    bool is_palace = is_in_palace(game, meter);
    int count_before = game.counts[ALERT_COUNT];
    if (is_palace) {
        int target = set_counts(game, chosen_level, is_hold_logged);
        if (meter != nullptr && (meter->flags & METER_ON_SCREEN) == 0)
            sync_meter(meter, target);
    }

    int result = originals.refresh_alert_hud();
    trace("meter refresh", meter, is_palace, count_before, ALERT_COUNT);
    return result;
}


// `on_activate_meter` replaces the meter on/off switch. The game turns the meter on when a Palace
// area loads, and the meter then reads the count. In a Palace, the counts and the meter get the
// target level first. A change made outside a Palace (a new day lowers the level) is undone here.
void on_activate_meter(uint8_t is_on)
{
    if (!is_level_fixed || is_on == 0) {
        originals.activate_meter(is_on);
        return;
    }

    AlertMeter* meter = find_meter(*game.meter_owner);
    bool is_palace = is_in_palace(game, meter);
    int count_before = game.counts[ALERT_COUNT];
    if (is_palace && meter != nullptr) {
        sync_meter(meter, set_counts(game, chosen_level, is_hold_logged));
    }

    originals.activate_meter(is_on);
    trace("meter on", meter, is_palace, count_before, ALERT_COUNT);
}


// `on_show_meter` replaces the meter fade (FLD_ALERT_VISIBLE). When the meter fades in after a
// menu, an event or a battle in a Palace, it shows the target level.
void on_show_meter(uint8_t is_shown)
{
    if (!is_level_fixed || is_shown == 0) {
        originals.show_meter(is_shown);
        return;
    }

    // A meter off screen gets the level at once. A meter still on screen animates to it with a
    // refresh after the fade starts.
    AlertMeter* meter = find_meter(*game.meter_owner);
    bool is_palace = is_in_palace(game, meter);
    int count_before = game.counts[ALERT_COUNT];
    bool needs_refresh = false;
    if (is_palace && meter != nullptr) {
        int target = set_counts(game, chosen_level, is_hold_logged);
        if ((meter->flags & METER_ON_SCREEN) == 0) {
            sync_meter(meter, target);
        } else {
            needs_refresh = meter->count != target;
        }
    }

    originals.show_meter(is_shown);
    if (needs_refresh && originals.refresh_alert_hud != nullptr) {
        originals.refresh_alert_hud();
    }
    trace("meter fade-in", meter, is_palace, count_before, ALERT_COUNT);
}


// `is_setter_as_expected` checks the instructions that `read_game_access` reads addresses from.
// A different game version, or another mod that patched the setter, would make those reads
// return wrong addresses.
bool is_setter_as_expected(const uint8_t* setter)
{
    const uint8_t CALL_OPCODE = 0xE8;
    const uint8_t METER_OFFSET_BYTE = METER_OFFSET;
    if (setter == nullptr) {
        return false;
    }

    bool is_flag_call = setter[FLAG_CHECK_CALL_OFFSET] == CALL_OPCODE;
    bool is_counts_load = core::bytes_match(&setter[COUNTS_LOAD_OFFSET], {0x41, 0x8B, 0x94, 0xB0});
    bool is_owner_load = core::bytes_match(&setter[METER_OWNER_LOAD_OFFSET], {0x48, 0x8B, 0x05});
    bool is_meter_load =
        core::bytes_match(&setter[METER_LOAD_OFFSET], {0x48, 0x8B, 0x48, METER_OFFSET_BYTE});
    bool is_expected = is_flag_call && is_counts_load && is_owner_load && is_meter_load;
    return is_expected;
}


// `read_game_access` returns the count table, the security meter owner, and the flag check from
// the setter instructions, and the field getter and the field major offset from the Palace check.
GameAccess read_game_access(const GameFunctions& functions)
{
    // The count load adds its displacement to the image base in `r8`, not to the address of the
    // next instruction. The displacement is therefore an offset from the image base.
    uint8_t* setter = functions.set_alert;
    uint8_t* counts_load = &setter[COUNTS_LOAD_OFFSET];
    int32_t counts_offset = core::read_i32(&counts_load[COUNTS_DISPLACEMENT_OFFSET]);
    uint8_t* meter_owner = core::rip_target(&setter[METER_OWNER_LOAD_OFFSET], MOV_RIP_LENGTH);
    uint8_t* flag_check = core::call_target(&setter[FLAG_CHECK_CALL_OFFSET]);
    GameAccess access = {
        .counts = reinterpret_cast<int32_t*>(core::image_address(counts_offset)),
        .meter_owner = reinterpret_cast<uint8_t**>(meter_owner),
        .flag_check = reinterpret_cast<FlagCheckFn*>(flag_check),
        .get_field = nullptr,
        .major_offset = 0,
    };

    // Without the Palace check, `is_in_palace` treats the meter being in use as a sign that the
    // player is in a Palace.
    if (functions.check_dungeon != nullptr) {
        access.get_field = reinterpret_cast<GetFieldFn*>(
            core::call_target(&functions.check_dungeon[FIELD_GETTER_CALL_OFFSET]));
        uint8_t* major_load = &functions.check_dungeon[MAJOR_LOAD_OFFSET];
        access.major_offset = core::read_i32(&major_load[MAJOR_DISPLACEMENT_OFFSET]);
    } else {
        core::write_log("Could not find the game's Palace check (FLD_CHECK_DUNGEON); the mod acts "
                        "while the security meter is in use instead.");
    }
    return access;
}


// `hook_optional` hooks a function the mod can work without, and returns its entry for the summary
// line in the log, or an empty text when the search did not find it (logged) or the hook failed.
template <typename Function>
std::string hook_optional(uint8_t* target,
                          Function* detour,
                          Function** original,
                          const char* name,
                          const char* missing_message)
{
    if (target == nullptr) {
        core::write_log("%s", missing_message);
        return "";
    }
    if (!core::create_hook(target, detour, original)) {
        return "";
    }

    char entry[96];
    snprintf(entry, sizeof entry, ", %s at 0x%llX", name, core::hex(target));
    return entry;
}


// `install_hooks` hooks the security setter and each optional function that the search found,
// enables the hooks, and logs one line that lists them and the game data addresses of `access`.
void install_hooks(const GameFunctions& functions,
                   const GameAccess& access,
                   Originals& trampolines)
{
    // The game changes the level mostly through the setter, and the optional hooks are useless
    // without its hook. A failure here stops before them.
    std::string found_list;
    char setter_entry[64];
    snprintf(setter_entry, sizeof setter_entry, "setter at 0x%llX",
             core::hex(functions.set_alert));
    if (!core::create_hook(functions.set_alert, on_set_alert, &trampolines.set_alert)) {
        return;
    }
    found_list += setter_entry;

    found_list += hook_optional(functions.set_count, on_set_count, &trampolines.set_count,
                                "count setter",
                                "Could not find the game's generic count setter; a script that "
                                "sets the level directly is corrected at the next change.");
    found_list += hook_optional(functions.refresh_alert_hud, on_refresh_alert_hud,
                                &trampolines.refresh_alert_hud, "meter refresh",
                                "Could not find the security meter's refresh; the meter may show "
                                "other values until it next updates.");
    found_list += hook_optional(functions.activate_meter, on_activate_meter,
                                &trampolines.activate_meter, "meter switch",
                                "Could not find the security meter's switch; on entering a Palace "
                                "the level is set at its first change.");
    found_list += hook_optional(functions.show_meter, on_show_meter, &trampolines.show_meter,
                                "meter fade",
                                "Could not find the security meter's fade; after an event the "
                                "level is set at its next change.");

    // The hooks are switched on only after every original pointer is set; otherwise, a
    // replacement could run and call a null original.
    core::set_hooks_enabled(true);

    char palace_check[96];
    if (functions.check_dungeon != nullptr) {
        snprintf(palace_check, sizeof palace_check, "Palace check at 0x%llX, field major at +0x%X",
                 core::hex(functions.check_dungeon), access.major_offset);
    } else {
        snprintf(palace_check, sizeof palace_check, "no Palace check");
    }
    core::write_log("Hooked the security level (%s; counts at 0x%llX, meter at 0x%llX, %s).",
                    found_list.c_str(), core::hex(access.counts), core::hex(access.meter_owner),
                    palace_check);
}


}


// `mod::start` applies the settings, finds the game functions, and hooks them. Only the security
// setter is required; each other function that is missing is logged with what it changes.
void mod::start(const core::Settings& settings)
{
    mod::apply_settings(settings);

    // Search the game code for each function.
    GameFunctions functions = {
        .set_alert = core::find_pattern(SET_ALERT_SIGNATURE),
        .set_count = core::find_pattern(SET_COUNT_SIGNATURE),
        .refresh_alert_hud = core::find_pattern(REFRESH_ALERT_HUD_SIGNATURE),
        .activate_meter = core::find_pattern(ACTIVATE_METER_SIGNATURE),
        .show_meter = core::find_pattern(SHOW_METER_SIGNATURE),
        .check_dungeon = core::find_pattern(CHECK_DUNGEON_SIGNATURE),
    };

    // The setter instructions hold the addresses of the count table, the meter, and the flag
    // check, and the setter changes the level most often. Nothing is hooked without it.
    if (!is_setter_as_expected(functions.set_alert)) {
        core::write_log("Could not find the game's security-level setter (unsupported game "
                        "version, or another mod has changed it); the security level stays "
                        "vanilla.");
        return;
    }

    game = read_game_access(functions);
    install_hooks(functions, game, originals);
}


// `mod::apply_settings` stores the chosen level, the hold switch, and the trace switch, also when
// the user changes them while the game runs, and logs the hold.
void mod::apply_settings(const core::Settings& settings)
{
    // The level is stored first; otherwise, the log line below would show the previous level.
    chosen_level = std::clamp(settings.get_int("Level"), 0, MAX_LEVEL);

    // The hooks stay installed, and pass every call to the game while the hold is off.
    bool is_enabled = settings.get_bool("FixLevel");
    is_level_fixed = is_enabled;
    if (is_enabled) {
        core::write_log("Security level fixed at %d%%.", chosen_level.load());
    } else {
        core::write_log("Security level: vanilla.");
    }

    // `events.log` is opened the first time tracing is switched on, with no retry.
    bool is_tracing = settings.get_bool("LogEvents");
    if (is_tracing && !is_event_log_tried) {
        is_event_log_tried = true;
        const char* title = "Set Palace Security Level events";
        if (!event_log.open("events.log", title, EVENT_LOG_MAX_LINES)) {
            core::write_log("Could not open events.log; events go to the console only.");
        }
    }
    is_trace_on = is_tracing;
}


// `mod::set_suspended` switches all hooks off while the mod loader suspends the mod, and back on
// when it resumes the mod.
void mod::set_suspended(bool is_suspended)
{
    core::set_hooks_enabled(!is_suspended);
}
