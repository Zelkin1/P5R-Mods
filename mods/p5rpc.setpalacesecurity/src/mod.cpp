#include <cstdio>
#include <string>

#include "core/hook.h"
#include "core/image.h"
#include "core/log.h"
#include "core/mod_main.h"
#include "security_level.h"

// Set Palace Security keeps the Palace security level at a chosen value. This file finds the game
// functions that set and show the level, reads the game data they use, and hooks them; the
// replacement functions are in security_level.cpp. Nothing on disk changes, and the game saves
// the level as usual.

namespace {

// Start of the security setter (`security::SetAlertFn`). It clamps the value to 0-100, then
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

// Start of the generic COUNT setter (`security::SetCountFn`), up to its store into the counts.
const char* SET_COUNT_SIGNATURE =
    "4C 8D 0D ?? ?? ?? ?? 33 C0 4D 8B C1 0F 1F 40 00 41 39 08 74 ?? FF C0 49 83 C0 08 83 F8 02 "
    "72 ?? 48 63 C1 48 8D 0D ?? ?? ?? ?? 89 94 81";

// Start of the security meter refresh (`security::RefreshAlertHudFn`).
const char* REFRESH_ALERT_HUD_SIGNATURE =
    "40 57 48 83 EC 30 48 8D 0D ?? ?? ?? ?? 33 FF E8 ?? ?? ?? ?? 48 85 C0 75 06 48 83 C4 30 5F C3";

// Start of the function that turns the security meter on or off (`security::ActivateMeterFn`).
const char* ACTIVATE_METER_SIGNATURE =
    "48 89 5C 24 08 57 48 83 EC 20 48 8B 05 ?? ?? ?? ?? 0F B6 D9 BA 00 04 00 00 48 8B 78 48 48 8D "
    "8F E0 00 00 00 E8";

// Start of the function that fades the security meter in or out (`security::ShowMeterFn`). The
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
    uint8_t* refresh_meter;
    uint8_t* activate_meter;
    uint8_t* show_meter;
    uint8_t* check_dungeon;
};


// `is_setter_as_expected` checks the instructions that `read_game_access` reads addresses from.
// A different game version, or another mod that patched the setter, would make those reads
// return wrong addresses.
bool is_setter_as_expected(const uint8_t* setter)
{
    const uint8_t CALL_OPCODE = 0xE8;
    const uint8_t METER_OFFSET_BYTE = security::METER_OFFSET;
    if (setter == nullptr) {
        return false;
    }

    bool is_flag_call = setter[FLAG_CHECK_CALL_OFFSET] == CALL_OPCODE;
    bool is_counts_load = core::bytes_match(&setter[COUNTS_LOAD_OFFSET], {0x41, 0x8B, 0x94, 0xB0});
    bool is_owner_load = core::bytes_match(&setter[METER_OWNER_LOAD_OFFSET], {0x48, 0x8B, 0x05});
    bool is_meter_load =
        core::bytes_match(&setter[METER_LOAD_OFFSET], {0x48, 0x8B, 0x48, METER_OFFSET_BYTE});
    return is_flag_call && is_counts_load && is_owner_load && is_meter_load;
}


// `read_game_access` fills `security::game` with the count table, the security meter owner, and
// the flag check from the setter instructions, and with the field getter and the offset of the
// field major from the Palace check.
void read_game_access(const GameFunctions& functions)
{
    // The count load adds its displacement to the image base in `r8`, not to the address of the
    // next instruction. The displacement is therefore an offset from the image base.
    uint8_t* setter = functions.set_alert;
    uint8_t* counts_load = &setter[COUNTS_LOAD_OFFSET];
    int32_t counts_offset = core::read_i32(&counts_load[COUNTS_DISPLACEMENT_OFFSET]);
    security::game.counts = reinterpret_cast<int32_t*>(core::image_address(counts_offset));
    security::game.meter_owner = reinterpret_cast<uint8_t**>(
        core::rip_target(&setter[METER_OWNER_LOAD_OFFSET], MOV_RIP_LENGTH));
    security::game.flag_check = reinterpret_cast<security::FlagCheckFn*>(
        core::call_target(&setter[FLAG_CHECK_CALL_OFFSET]));

    // Without the Palace check, `security::is_in_palace` treats the meter being in use as a sign
    // that the player is in a Palace.
    if (functions.check_dungeon != nullptr) {
        security::game.get_field = reinterpret_cast<security::GetFieldFn*>(
            core::call_target(&functions.check_dungeon[FIELD_GETTER_CALL_OFFSET]));
        uint8_t* major_load = &functions.check_dungeon[MAJOR_LOAD_OFFSET];
        security::game.major_offset = core::read_i32(&major_load[MAJOR_DISPLACEMENT_OFFSET]);
    } else {
        core::write_log("Could not find the game's Palace check (FLD_CHECK_DUNGEON); the mod acts "
                        "while the security meter is in use instead.");
    }
}


// `hook_optional` hooks a function the mod can work without. It logs `missing_message` when the
// search did not find the function, and on success appends `name` and the address to
// `found_list` for the summary line in the log.
template <typename Function>
void hook_optional(uint8_t* target, Function* detour, Function** original, const char* name,
                   const char* missing_message, std::string* found_list)
{
    if (target == nullptr) {
        core::write_log("%s", missing_message);
        return;
    }
    if (!core::create_hook(target, detour, original)) {
        return;
    }

    char entry[96];
    snprintf(entry, sizeof entry, ", %s at 0x%llX", name, core::hex(target));
    *found_list += entry;
}


// `install_hooks` hooks the security setter and each optional function that the search found,
// then logs one line that lists the hooked functions and the game data addresses.
void install_hooks(const GameFunctions& functions)
{
    // The game changes the level mostly through the setter, and the optional hooks are useless
    // without its hook. A failure here stops before them.
    std::string found_list;
    char setter_entry[64];
    snprintf(setter_entry, sizeof setter_entry, "setter at 0x%llX",
             core::hex(functions.set_alert));
    if (!core::create_hook(functions.set_alert, security::on_set_alert,
                           &security::originals.set_alert)) {
        return;
    }
    found_list += setter_entry;

    hook_optional(functions.set_count, security::on_set_count, &security::originals.set_count,
                  "count setter",
                  "Could not find the game's generic count setter; a script that sets the level "
                  "directly is corrected at the next change.", &found_list);
    hook_optional(functions.refresh_meter, security::on_refresh_alert_hud,
                  &security::originals.refresh_alert_hud, "meter refresh",
                  "Could not find the security meter's refresh; the meter may show other values "
                  "until it next updates.", &found_list);
    hook_optional(functions.activate_meter, security::on_activate_meter,
                  &security::originals.activate_meter, "meter switch",
                  "Could not find the security meter's switch; on entering a Palace the level is "
                  "set at its first change.", &found_list);
    hook_optional(functions.show_meter, security::on_show_meter, &security::originals.show_meter,
                  "meter fade",
                  "Could not find the security meter's fade; after an event the level is set at "
                  "its next change.", &found_list);

    // The hooks are switched on only after every original pointer is set; otherwise, a
    // replacement could run and call a null original.
    core::set_hooks_enabled(true);

    char palace_check[96];
    if (functions.check_dungeon != nullptr) {
        snprintf(palace_check, sizeof palace_check, "Palace check at 0x%llX, field major at +0x%X",
                 core::hex(functions.check_dungeon), security::game.major_offset);
    } else {
        snprintf(palace_check, sizeof palace_check, "no Palace check");
    }
    core::write_log("Hooked the security level (%s; counts at 0x%llX, meter at 0x%llX, %s).",
                    found_list.c_str(), core::hex(security::game.counts),
                    core::hex(security::game.meter_owner), palace_check);
}


// `apply` passes the user settings to `security_level.cpp`. The level is set first; otherwise,
// `security::set_enabled` would log the previous level.
void apply(const core::Settings& settings)
{
    security::set_level(settings.get_int("Level"));
    security::set_enabled(settings.get_bool("FixLevel"));
    security::set_tracing(settings.get_bool("LogEvents"));
}

}


// `mod::start` applies the settings, finds the game functions, and hooks them. Only the security
// setter is required; each other function that is missing is logged with what it changes.
void mod::start(const core::Settings& settings)
{
    apply(settings);

    // Search the game code for each function.
    GameFunctions functions = {
        .set_alert = core::find_pattern(SET_ALERT_SIGNATURE),
        .set_count = core::find_pattern(SET_COUNT_SIGNATURE),
        .refresh_meter = core::find_pattern(REFRESH_ALERT_HUD_SIGNATURE),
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

    read_game_access(functions);
    install_hooks(functions);
}


// `mod::apply_settings` applies settings that the user changed while the game runs.
void mod::apply_settings(const core::Settings& settings)
{
    apply(settings);
}


// `mod::set_suspended` switches all hooks off while the mod loader suspends the mod, and back on
// when it resumes the mod.
void mod::set_suspended(bool is_suspended)
{
    core::set_hooks_enabled(!is_suspended);
}
