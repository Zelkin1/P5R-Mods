#include "security_level.h"

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstring>

#include "core/image.h"
#include "core/log.h"
#include "core/log_file.h"

// Holds the Palace security level at the chosen value. The level is a game COUNT that changes
// through the security setter, the generic count setter, or a direct write followed by a meter
// refresh. Each hook below gives it the chosen level while the player is in a Palace.
//
// The mod never brings the security meter up by itself. Bringing it up outside a Palace would make
// the game load a danger texture that does not exist, and the game would then hang. A meter off
// screen is therefore given the level directly, and only a meter on screen animates a change.

namespace security {

// Filled by `mod.cpp` from the setter and FLD_CHECK_DUNGEON code before the hooks are enabled.
GameAccess game = {
    .counts = nullptr,
    .meter_owner = nullptr,
    .flag_check = nullptr,
    .get_field = nullptr,
    .major_offset = 0,
};

// Trampolines to the hooked game functions. Only the hooks that `mod.cpp` installed are set.
Originals originals = {
    .set_alert = nullptr,
    .set_count = nullptr,
    .refresh_alert_hud = nullptr,
    .activate_meter = nullptr,
    .show_meter = nullptr,
};

namespace {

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

// The settings could change while a hook runs on a game thread.
std::atomic<bool> is_level_fixed = false;
std::atomic<int> chosen_level = 0;              // 0-100, clamped by `set_level`
std::atomic<bool> is_trace_on = false;
std::atomic<bool> was_held = false;             // the first hold has been logged
core::LogFile event_log;
bool is_event_log_tried = false;                // `events.log` is opened at most once


// `find_target_level` returns the level that the counts are held at: the chosen level, raised to
// the calling-card minimum once the calling card has been sent. The game would raise it anyway.
int find_target_level()
{
    int target = chosen_level;
    bool is_after_calling_card = game.flag_check != nullptr && game.flag_check(CALLING_CARD_FLAG);
    if (target < CALLING_CARD_MINIMUM && is_after_calling_card) {
        target = CALLING_CARD_MINIMUM;
    }
    return target;
}


// `find_meter` returns the security meter, or null while the game has none. The meter pointer
// sits at `METER_OFFSET` in the field HUD object, where the security setter also reads it.
AlertMeter* find_meter()
{
    if (game.meter_owner == nullptr || *game.meter_owner == nullptr) {
        return nullptr;
    }
    return core::read_at<AlertMeter*>(*game.meter_owner, METER_OFFSET);
}


// `is_in_palace` repeats the game's FLD_CHECK_DUNGEON test (field major ID 100-199). The test
// depends only on the location; battles, events, menus and hidden HUDs do not change its result.
bool is_in_palace(const AlertMeter* meter)
{
    if (game.get_field != nullptr) {
        int major = read_field_major();
        return major >= DUNGEON_FIRST && major <= DUNGEON_LAST;
    }

    // Without FLD_CHECK_DUNGEON, the fallback is the FLD_ALERT_GET_VISIBLE test (meter in use).
    // Events and battles can switch the meter off; the level could then change there.
    return meter != nullptr && ((meter->state & METER_ON) != 0 || meter->alpha > 0);
}


// `is_alert_count` tells whether a COUNT index holds a Palace security level.
bool is_alert_count(int index)
{
    return index == ALERT_COUNT || index == OTHER_ALERT_COUNT;
}


// `is_on_screen` tells whether the meter is up. A missing meter counts as off screen.
bool is_on_screen(const AlertMeter* meter)
{
    return meter != nullptr && (meter->flags & METER_ON_SCREEN) != 0;
}


// `read_count` returns a COUNT value for the trace, or -1 when the COUNT array is unknown.
int read_count(int index)
{
    return game.counts != nullptr ? game.counts[index] : -1;
}


// `note_held` logs the held level once per session, the first time a hook holds it.
void note_held(int value)
{
    if (!was_held.exchange(true)) {
        core::write_log("Holding the security level at %d%% (shown once per session).", value);
    }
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


// `set_counts` writes the target level into both security COUNTs, and returns that level. Both
// are set: the game uses COUNT 135 instead of 131 in the story parts with the second meter.
int set_counts()
{
    int target = find_target_level();
    if (game.counts == nullptr) {
        return target;
    }

    bool is_already_set =
        game.counts[ALERT_COUNT] == target && game.counts[OTHER_ALERT_COUNT] == target;
    if (!is_already_set) {
        game.counts[ALERT_COUNT] = target;
        game.counts[OTHER_ALERT_COUNT] = target;
        note_held(target);
    }
    return target;
}


// `force_level` sets both counts to the target level, gives it to a meter off screen too, and
// returns it. A meter on screen keeps its value and animates the change at its next refresh.
int force_level(AlertMeter* meter)
{
    int target = set_counts();
    if (meter != nullptr && !is_on_screen(meter)) {
        sync_meter(meter, target);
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
        snprintf(state, sizeof state, "meter %s, on=%u, alpha=%s, shows %d",
                 is_on_screen(meter) ? "on screen" : "off screen", meter->state & METER_ON,
                 alpha, meter->shown);
    }

    // Write the whole line to both outputs.
    char line[512];
    snprintf(line, sizeof line, "%s: field %d (%s), %s; count 0x%X %d -> %d", what,
             read_field_major(), is_palace ? "Palace" : "not a Palace", state, index, count_before,
             read_count(index));
    core::write_log("%s", line);
    event_log.write_line(line);
}

}


// `set_level` stores the chosen level, clamped to the 0-100 range the game allows.
void set_level(int level)
{
    int clamped = level < 0 ? 0 : level;
    chosen_level = clamped > MAX_LEVEL ? MAX_LEVEL : clamped;
}


// `set_enabled` switches the level hold on or off, and logs the new setting. The hooks stay
// installed, and pass every call through to the game while the hold is off.
void set_enabled(bool is_enabled)
{
    is_level_fixed = is_enabled;
    if (is_enabled) {
        core::write_log("Security level fixed at %d%%.", chosen_level.load());
    } else {
        core::write_log("Security level: vanilla.");
    }
}


// `set_tracing` switches the trace lines on or off. It opens `events.log` the first time tracing
// is switched on, and does not retry after a failure.
void set_tracing(bool is_tracing)
{
    if (is_tracing && !is_event_log_tried) {
        is_event_log_tried = true;
        const char* title = "Set Palace Security Level events";
        if (!event_log.open("events.log", title, EVENT_LOG_MAX_LINES)) {
            core::write_log("Could not open events.log; events go to the console only.");
        }
    }
    is_trace_on = is_tracing;
}


// `read_field_major` returns the current field major ID, read the same way as FLD_CHECK_DUNGEON
// reads it. It returns -1 outside the field, or when that function was not found.
int read_field_major()
{
    if (game.get_field == nullptr) {
        return -1;
    }

    // The field getter returns null outside the field.
    uint8_t* field = game.get_field();
    if (field == nullptr) {
        return -1;
    }

    // `major_offset` comes from the 16-bit load in FLD_CHECK_DUNGEON.
    uint8_t* work = core::read_at<uint8_t*>(field, FIELD_WORK_OFFSET);
    if (work == nullptr) {
        return -1;
    }
    return core::read_at<uint16_t>(work, game.major_offset);
}


// `on_set_alert` replaces the security setter. Scripts (being spotted, ambushes, safe rooms) and
// native code use this setter. In a Palace, the hook passes on the chosen level instead.
int64_t on_set_alert(int index, int value)
{
    if (!is_level_fixed || !is_alert_count(index)) {
        return originals.set_alert(index, value);
    }

    // Give an off-screen meter the level first; otherwise, the setter would find a change and
    // bring the meter up.
    AlertMeter* meter = find_meter();
    bool is_palace = is_in_palace(meter);
    int count_before = read_count(index);
    if (is_palace) {
        if (!is_on_screen(meter)) {
            force_level(meter);
        }
        note_held(chosen_level);
    }

    // The setter receives the chosen level rather than the target level, and applies its own
    // 0-100 clamp and calling-card minimum.
    int64_t result = originals.set_alert(index, is_palace ? chosen_level.load() : value);
    char what[64];
    snprintf(what, sizeof what, "setter(0x%X, %d)", index, value);
    trace(what, meter, is_palace, count_before, index);
    return result;
}


// `on_set_count` replaces the generic COUNT setter (SET_COUNT) for the two security COUNTs. In a
// Palace, it sets the target level, and a meter off screen gets it at once.
void on_set_count(int index, int value)
{
    if (!is_level_fixed || !is_alert_count(index)) {
        originals.set_count(index, value);
        return;
    }

    AlertMeter* meter = find_meter();
    bool is_palace = is_in_palace(meter);
    int count_before = read_count(index);
    int new_value = value;
    if (is_palace) {
        new_value = force_level(meter);
        note_held(new_value);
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

    AlertMeter* meter = find_meter();
    bool is_palace = is_in_palace(meter);
    int count_before = read_count(ALERT_COUNT);
    if (is_palace) {
        force_level(meter);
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

    AlertMeter* meter = find_meter();
    bool is_palace = is_in_palace(meter);
    int count_before = read_count(ALERT_COUNT);
    if (is_palace && meter != nullptr) {
        sync_meter(meter, set_counts());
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
    AlertMeter* meter = find_meter();
    bool is_palace = is_in_palace(meter);
    int count_before = read_count(ALERT_COUNT);
    bool needs_refresh = false;
    if (is_palace && meter != nullptr) {
        int target = set_counts();
        if (!is_on_screen(meter)) {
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

}
