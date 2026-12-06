#pragma once

#include <cstdint>

// Holds the Palace security level at a chosen value. The detours below replace the game
// functions that change the security counts or bring up the security meter, and set the level
// whenever the player is in a Palace.
namespace security {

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
// security-level setter. mod.cpp checks that the setter still loads the meter at this offset.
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

extern GameAccess game;
extern Originals originals;

// Sets the level to hold, in percent. Values outside 0 to 100 are clamped. Once the calling
// card flag is set, the held level is at least 80, like the game's own minimum.
void set_level(int level);

// Turns the fixed level on or off, and logs the choice. When it is off, each detour only calls
// the original function.
void set_enabled(bool is_enabled);

// Turns the event trace on or off. The first time it turns on, it opens events.log in the mod
// folder; trace lines also go to the console.
void set_tracing(bool is_tracing);

// Returns the major ID of the current field, or -1 when there is no field or `get_field` is
// unknown. Palace fields have major IDs 100 to 199.
int read_field_major();

// Detours for the hooked game functions. Each one has the signature of the function it
// replaces, and forwards to the matching member of `originals`.
int64_t on_set_alert(int index, int value);
void on_set_count(int index, int value);
int on_refresh_alert_hud();
void on_activate_meter(uint8_t is_on);
void on_show_meter(uint8_t is_shown);

}
