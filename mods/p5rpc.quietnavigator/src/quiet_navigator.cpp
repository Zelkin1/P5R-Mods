#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>

#include "core/hook.h"
#include "core/image.h"
#include "core/log.h"
#include "core/memory.h"
#include "core/mod_main.h"
#include "rtti.h"

// Quiet Navigator silences navigator battle lines by the battle event that triggered them, before
// they are voiced or shown. Each navigator is a C++ class (`btl::support::MORGANA`, `FUTABA`,
// `AKECHI`), and the battle reports each event through one virtual method per vtable slot. The
// mod replaces those slots. For an event that queues lines, it runs the game handler, tags the
// queued lines, and drops them when the per-frame line routine is about to start them. The
// analysis handler plays its comment at once; the mod skips that handler instead. The weakness
// hints after RB are matched by their message index, with no replaced slot. Nothing on disk or
// in the save is changed.

namespace {

// The per-frame line routine is
// `int PlayNavigatorLine(entry, battle, int navigator_id, float frame_time)`, called from the
// battle's per-frame loop. It returns 0 (call again), 1 (waiting), 2 (finished, the entry is
// freed), or 3 (busy). The routine and its "finished" answer come from Press Turn Project's
// No Navigator Chatter.
const char* PLAY_NAVIGATOR_LINE_SIGNATURE =
    "48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 55 41 54 41 55 41 56 41 57 48 8D 6C 24 90 48 "
    "81 EC 70 01 00 00 45 33 E4 45 8B F0 44 8B 41 24 48 8B F9";

// `bool MakotoGivesAnalysis(unused, battle)` returns true when Makoto voices the analysis
// comment instead of the navigator.
const char* MAKOTO_GIVES_ANALYSIS_SIGNATURE =
    "48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 55 41 54 41 55 41 56 41 57 48 8B EC 48 81 EC "
    "80 00 00 00 45 33 FF B9 34 00 00 40";

const int LINE_FINISHED = 2;

// The navigator object starts with its vtable pointer and keeps its queued lines in a linked
// list. Each node starts with { next, prev }, and the line entry follows.
const int VTABLE_OFFSET = 0;
const int LIST_HEAD_OFFSET = 0x10;
const int LIST_TAIL_OFFSET = 0x18;
const int NODE_NEXT_OFFSET = 0;
const int NODE_PAYLOAD_OFFSET = 0x10;
const int MAX_EVENT_LINES = 32;                // safeguard against a broken list

// Layout of a queued line entry, written by the event handlers and read by the per-frame line
// routine.
const int MESSAGE_ID_OFFSET = 0x08;            // int: index in the navigator's message file
const int SPEAKER_OFFSET = 0x14;               // short: speaking character
const int PHASE_OFFSET = 0x24;                 // int: 0 = delay before the line, 1 = the line
const int STEP_OFFSET = 0x28;                  // ushort: step in phase 1, 0 = nothing shown yet
const int16_t CURRENT_NAVIGATOR = -1;          // speaker value for the current navigator

// Character IDs that the battle uses as navigator and speaker IDs.
const int MORGANA = 3;
const int MAKOTO = 6;
const int FUTABA = 8;
const int AKECHI = 9;
const int SPEAKER_ID_LIMIT = 16;               // speaker IDs below it have a filter bit

// Navigator vtable slots for the battle events. The party-status event covers ailments and the
// boost a Baton Pass gives; only its boost messages, from the first, second, and later passes,
// are silenced.
const int PARTY_STATUS_SLOT = 10;
const int KNOCKDOWN_SLOT = 13;                 // enemies knocked down, by any cause
const int CRITICAL_HIT_SLOT = 17;              // critical hit on an enemy
const int ANALYSIS_SLOT = 60;                  // enemy analyzed, comment played at once
const int BATON_PASS_SLOT = 62;                // Baton Pass made
const int FIRST_BOOST_MESSAGE = 749;
const int LAST_BOOST_MESSAGE = 754;

// Message indexes of the weakness hints that the navigator gives after RB. Vtable slots 29 to 39
// queue these hints and no other lines. The mod matches the messages; otherwise, it would replace
// 11 more slots per navigator.
const int FIRST_HINT_MESSAGE = 442;
const int LAST_HINT_MESSAGE = 457;

// Tags older than this are dropped. The game can free a queued line without the per-frame line
// routine finishing it, and a new line at the same address could then inherit the tag.
const uint64_t TAG_MAX_AGE_MS = 30000;

// Battle events whose navigator lines can be silenced.
enum class LineKind {
    CRITICAL_HIT,
    KNOCKDOWN,
    ANALYSIS,
    BATON_PASS,
    WEAKNESS_HINT,
};

const LineKind ALL_KINDS[] = {
    LineKind::CRITICAL_HIT,
    LineKind::KNOCKDOWN,
    LineKind::ANALYSIS,
    LineKind::BATON_PASS,
    LineKind::WEAKNESS_HINT,
};

// Every replaced event handler takes and forwards six arguments: `self`, `battle`, two register
// arguments, and two stack slots. This covers each replaced slot; the Baton Pass handler reads one
// stack argument, and the others read none. The roles of `argument_3` to `argument_6` are unknown.
using EventHandlerFn = intptr_t(intptr_t self, intptr_t battle, intptr_t argument_3,
                                intptr_t argument_4, intptr_t argument_5, intptr_t argument_6);
using PlayNavigatorLineFn = int(uint8_t* entry, intptr_t battle, int navigator_id,
                                float frame_time);
using MakotoGivesAnalysisFn = uint8_t(intptr_t unused, intptr_t battle);

// A vtable slot and the handler that replaces the game's handler in it.
struct SlotPatch {
    int slot;
    EventHandlerFn* replacement;
};

// Position of each replaced slot in `SLOT_PATCHES` and in `NavigatorClass::originals`.
enum PatchIndex {
    PARTY_STATUS_PATCH,
    KNOCKDOWN_PATCH,
    CRITICAL_HIT_PATCH,
    ANALYSIS_PATCH,
    BATON_PASS_PATCH,
    SLOT_COUNT,
};

// A navigator class, found by its RTTI name, with the game handlers that the mod replaced.
struct NavigatorClass {
    const char* name;                          // class name in the RTTI type name
    int speaker;
    uint8_t* vtable;                           // null when the class was not found
    EventHandlerFn* originals[SLOT_COUNT];
};

// The battle event that queued a line entry. The message ID and time guard against a reused
// entry address.
struct Tag {
    LineKind kind;
    int message_id;
    uint64_t time_ms;
};

NavigatorClass navigators[] = {
    {
        .name = "MORGANA",
        .speaker = MORGANA,
        .vtable = nullptr,
        .originals = {},
    },
    {
        .name = "FUTABA",
        .speaker = FUTABA,
        .vtable = nullptr,
        .originals = {},
    },
    {
        .name = "AKECHI",
        .speaker = AKECHI,
        .vtable = nullptr,
        .originals = {},
    },
};

// The event switches use the low bits (`get_kind_bit`) and the character switches use the bits
// from 8 up (`get_speaker_bit`). The whole set is swapped in at once when the settings change.
std::atomic<uint32_t> filter_bits = 0;

// The battle hooks and `set_suspended` can use the tags from different threads.
std::mutex tag_mutex;
std::unordered_map<uint8_t*, Tag> tags;        // tags by line entry address
std::mutex patch_mutex;
bool are_slots_patched = false;
PlayNavigatorLineFn* original_play_navigator_line = nullptr;
MakotoGivesAnalysisFn* makoto_gives_analysis = nullptr;     // null when not found


// `get_kind_name` returns the name of a battle event for the log.
const char* get_kind_name(LineKind kind)
{
    switch (kind) {
    case LineKind::CRITICAL_HIT:
        return "CriticalHit";
    case LineKind::KNOCKDOWN:
        return "Knockdown";
    case LineKind::ANALYSIS:
        return "Analysis";
    case LineKind::BATON_PASS:
        return "BatonPass";
    case LineKind::WEAKNESS_HINT:
        return "WeaknessHint";
    }
    return "";
}


// `get_speaker_name` returns the name of a character ID for the log.
std::string get_speaker_name(int id)
{
    switch (id) {
    case MORGANA:
        return "Morgana";
    case MAKOTO:
        return "Makoto";
    case FUTABA:
        return "Futaba";
    case AKECHI:
        return "Akechi";
    }
    return "character " + std::to_string(id);
}


// `get_kind_bit` returns the `filter_bits` bit for the switch of a battle event.
uint32_t get_kind_bit(LineKind kind)
{
    return 1u << static_cast<int>(kind);
}


// `get_speaker_bit` returns the `filter_bits` bit for the switch of a character.
uint32_t get_speaker_bit(int speaker)
{
    const int SPEAKER_SHIFT = 8;               // first bit above the event bits
    return 1u << (SPEAKER_SHIFT + speaker);
}


// `is_kind_on` tells whether the lines of a battle event are silenced for any character.
bool is_kind_on(LineKind kind)
{
    return (filter_bits & get_kind_bit(kind)) != 0;
}


// `is_silenced` tells whether the settings silence a line of this battle event by this speaker.
bool is_silenced(LineKind kind, int speaker)
{
    // One read of `filter_bits`; otherwise, a settings change between two reads could mix the
    // old and new switches.
    uint32_t bits = filter_bits;
    bool is_known_speaker = speaker >= 0 && speaker < SPEAKER_ID_LIMIT;
    bool is_kind_silenced = (bits & get_kind_bit(kind)) != 0;
    bool is_speaker_silenced = is_known_speaker && (bits & get_speaker_bit(speaker)) != 0;
    return is_kind_silenced && is_speaker_silenced;
}


// `format_list` turns a list built as ", a, b" into "a, b", or returns `empty_text` for an empty
// list.
std::string format_list(const std::string& names, const char* empty_text)
{
    const size_t SEPARATOR_LENGTH = 2;         // length of the leading ", "
    if (names.empty()) {
        return empty_text;
    }
    return names.substr(SEPARATOR_LENGTH);
}


// `describe_filter` lists the silenced battle events and characters for the log.
std::string describe_filter()
{
    std::string kinds;
    for (LineKind kind : ALL_KINDS) {
        if (is_kind_on(kind)) {
            kinds += std::string(", ") + get_kind_name(kind);
        }
    }

    std::string speakers;
    for (int speaker : {MORGANA, MAKOTO, FUTABA, AKECHI}) {
        if ((filter_bits & get_speaker_bit(speaker)) != 0) {
            speakers += ", " + get_speaker_name(speaker);
        }
    }
    return format_list(kinds, "nothing") + " for " + format_list(speakers, "no one");
}


// `read_message_id` returns the message index of a queued line entry.
int read_message_id(const uint8_t* entry)
{
    return *reinterpret_cast<const int32_t*>(entry + MESSAGE_ID_OFFSET);
}


// `read_speaker` returns the character who says a queued line, resolving the "current
// navigator" value to `current_navigator`.
int read_speaker(const uint8_t* entry, int current_navigator)
{
    int16_t speaker = *reinterpret_cast<const int16_t*>(entry + SPEAKER_OFFSET);
    return speaker != CURRENT_NAVIGATOR ? speaker : current_navigator;
}


// `is_not_started` tells whether nothing of a queued line has been shown or voiced yet.
bool is_not_started(const uint8_t* entry)
{
    int32_t phase = *reinterpret_cast<const int32_t*>(entry + PHASE_OFFSET);
    uint16_t step = *reinterpret_cast<const uint16_t*>(entry + STEP_OFFSET);
    return phase == 0 || (phase == 1 && step == 0);
}


// `add_tag` records which battle event queued a line entry.
void add_tag(uint8_t* entry, LineKind kind, int message_id)
{
    std::lock_guard lock(tag_mutex);
    tags[entry] = {
        .kind = kind,
        .message_id = message_id,
        .time_ms = GetTickCount64(),
    };
}


// `find_tag` returns the battle event that queued a line entry, when a tag for it exists, holds
// the same message ID, and is not too old. It deletes a tag that fails these checks.
bool find_tag(uint8_t* entry, int message_id, LineKind* kind)
{
    std::lock_guard lock(tag_mutex);
    auto found = tags.find(entry);
    if (found == tags.end()) {
        return false;
    }

    const Tag& tag = found->second;
    bool is_fresh = GetTickCount64() - tag.time_ms <= TAG_MAX_AGE_MS;
    if (tag.message_id == message_id && is_fresh) {
        *kind = tag.kind;
        return true;
    }
    tags.erase(found);
    return false;
}


// `remove_tag` forgets a line entry once it is finished or dropped.
void remove_tag(uint8_t* entry)
{
    std::lock_guard lock(tag_mutex);
    tags.erase(entry);
}


// `clear_tags` forgets every tagged line entry.
void clear_tags()
{
    std::lock_guard lock(tag_mutex);
    tags.clear();
}


// `find_class` returns the navigator class of a navigator object, matched by its vtable, or
// null for another class.
NavigatorClass* find_class(intptr_t self)
{
    uint8_t* vtable = core::read_at<uint8_t*>(reinterpret_cast<uint8_t*>(self), VTABLE_OFFSET);
    for (NavigatorClass& navigator : navigators) {
        if (navigator.vtable == vtable) {
            return &navigator;
        }
    }
    return nullptr;
}


// `is_baton_boost_message` tells whether a party-status message is a Baton Pass boost line.
bool is_baton_boost_message(int message)
{
    return message >= FIRST_BOOST_MESSAGE && message <= LAST_BOOST_MESSAGE;
}


// `is_weakness_hint_message` tells whether a navigator message is a weakness hint given after RB.
bool is_weakness_hint_message(int message)
{
    return message >= FIRST_HINT_MESSAGE && message <= LAST_HINT_MESSAGE;
}


// `on_queued_event` handles the battle events that queue their lines. It runs the game handler,
// then tags the lines that the handler appended to the navigator's list for
// `on_play_navigator_line` to drop. With `is_boost_only`, it tags only Baton Pass boosts.
intptr_t on_queued_event(LineKind kind, PatchIndex patch_index, bool is_boost_only, intptr_t self,
                         intptr_t battle, intptr_t argument_3, intptr_t argument_4,
                         intptr_t argument_5, intptr_t argument_6)
{
    // A call for an object of another class, or before the game handler is saved, would have
    // no handler to forward to.
    NavigatorClass* navigator = find_class(self);
    if (navigator == nullptr || navigator->originals[patch_index] == nullptr) {
        return 0;
    }

    // The old tail marks where the lines that the game handler appends will start.
    auto* object = reinterpret_cast<uint8_t*>(self);
    uint8_t* old_tail = core::read_at<uint8_t*>(object, LIST_TAIL_OFFSET);
    intptr_t result = navigator->originals[patch_index](self, battle, argument_3, argument_4,
                                                        argument_5, argument_6);

    // Tag each node after the old tail, or every node when the list was empty.
    uint8_t* node;
    if (old_tail != nullptr) {
        node = core::read_at<uint8_t*>(old_tail, NODE_NEXT_OFFSET);
    } else {
        node = core::read_at<uint8_t*>(object, LIST_HEAD_OFFSET);
    }
    for (int count = 0; node != nullptr && count < MAX_EVENT_LINES; count++) {
        uint8_t* entry = &node[NODE_PAYLOAD_OFFSET];
        int message = read_message_id(entry);
        if (!is_boost_only || is_baton_boost_message(message)) {
            add_tag(entry, kind, message);
        }
        node = core::read_at<uint8_t*>(node, NODE_NEXT_OFFSET);
    }
    return result;
}


// `is_analysis_by_makoto` tells whether Makoto, not the navigator, voices the analysis comment
// in this battle. Without the game check, the comment is attributed to the navigator.
bool is_analysis_by_makoto(intptr_t battle)
{
    return makoto_gives_analysis != nullptr && makoto_gives_analysis(0, battle) != 0;
}


// `on_analysis` handles an enemy analysis. The game handler plays its comment at once instead
// of queuing it; `on_analysis` skips that handler when the comment is silenced.
intptr_t on_analysis(intptr_t self, intptr_t battle, intptr_t argument_3, intptr_t argument_4,
                     intptr_t argument_5, intptr_t argument_6)
{
    NavigatorClass* navigator = find_class(self);
    if (navigator == nullptr || navigator->originals[ANALYSIS_PATCH] == nullptr) {
        return 0;
    }

    if (is_kind_on(LineKind::ANALYSIS)) {
        int speaker = is_analysis_by_makoto(battle) ? MAKOTO : navigator->speaker;
        if (is_silenced(LineKind::ANALYSIS, speaker)) {
            std::string speaker_name = get_speaker_name(speaker);
            core::write_log("Silenced an analysis comment by %s.", speaker_name.c_str());
            return 0;
        }
    }

    // A played analysis comment clears the navigator's queue; otherwise, the tags of the freed
    // lines would stay, and a new line at the same address could inherit one.
    intptr_t result = navigator->originals[ANALYSIS_PATCH](self, battle, argument_3, argument_4,
                                                           argument_5, argument_6);
    clear_tags();
    return result;
}


// The four handlers below replace the game handlers of queued events in the navigator vtables.
// `on_party_status` tags only the Baton Pass boost lines among the party-status lines.
intptr_t on_party_status(intptr_t self, intptr_t battle, intptr_t argument_3,
                         intptr_t argument_4, intptr_t argument_5, intptr_t argument_6)
{
    return on_queued_event(LineKind::BATON_PASS, PARTY_STATUS_PATCH, true, self, battle,
                           argument_3, argument_4, argument_5, argument_6);
}


intptr_t on_knockdown(intptr_t self, intptr_t battle, intptr_t argument_3, intptr_t argument_4,
                      intptr_t argument_5, intptr_t argument_6)
{
    return on_queued_event(LineKind::KNOCKDOWN, KNOCKDOWN_PATCH, false, self, battle, argument_3,
                           argument_4, argument_5, argument_6);
}


intptr_t on_critical_hit(intptr_t self, intptr_t battle, intptr_t argument_3,
                         intptr_t argument_4, intptr_t argument_5, intptr_t argument_6)
{
    return on_queued_event(LineKind::CRITICAL_HIT, CRITICAL_HIT_PATCH, false, self, battle,
                           argument_3, argument_4, argument_5, argument_6);
}


intptr_t on_baton_pass(intptr_t self, intptr_t battle, intptr_t argument_3, intptr_t argument_4,
                       intptr_t argument_5, intptr_t argument_6)
{
    return on_queued_event(LineKind::BATON_PASS, BATON_PASS_PATCH, false, self, battle,
                           argument_3, argument_4, argument_5, argument_6);
}


// Replaced slots, in `PatchIndex` order.
const SlotPatch SLOT_PATCHES[SLOT_COUNT] = {
    {
        .slot = PARTY_STATUS_SLOT,
        .replacement = on_party_status,
    },
    {
        .slot = KNOCKDOWN_SLOT,
        .replacement = on_knockdown,
    },
    {
        .slot = CRITICAL_HIT_SLOT,
        .replacement = on_critical_hit,
    },
    {
        .slot = ANALYSIS_SLOT,
        .replacement = on_analysis,
    },
    {
        .slot = BATON_PASS_SLOT,
        .replacement = on_baton_pass,
    },
};


// `find_line_kind` returns the kind of a queued line entry: the battle event in its tag, or a
// weakness hint for an untagged line with a hint message. It returns false for other lines.
bool find_line_kind(uint8_t* entry, int message_id, LineKind* kind)
{
    if (find_tag(entry, message_id, kind)) {
        return true;
    }

    // Weakness hints are queued by slots that the mod does not replace, and carry no tag.
    if (is_weakness_hint_message(message_id)) {
        *kind = LineKind::WEAKNESS_HINT;
        return true;
    }
    return false;
}


// `on_play_navigator_line` replaces the per-frame line routine. Before a tagged line or a
// weakness hint starts, it answers "finished" when the settings silence that line, and the game
// then frees the line without showing or voicing it.
int on_play_navigator_line(uint8_t* entry, intptr_t battle, int navigator_id, float frame_time)
{
    if (entry != nullptr && is_not_started(entry)) {
        int message = read_message_id(entry);
        LineKind kind;
        if (find_line_kind(entry, message, &kind)) {
            int speaker = read_speaker(entry, navigator_id);
            if (is_silenced(kind, speaker)) {
                remove_tag(entry);

                // In the message file, the line is named after the speaker and its message
                // index + 1.
                std::string speaker_name = get_speaker_name(speaker);
                core::write_log("Silenced %s line btl_support_%02d_%03d by %s.",
                                get_kind_name(kind), speaker, message + 1, speaker_name.c_str());
                return LINE_FINISHED;
            }
        }
    }

    // A finished line is freed; its tag must go before a new line reuses the address.
    int result = original_play_navigator_line(entry, battle, navigator_id, frame_time);
    if (result == LINE_FINISHED) {
        remove_tag(entry);
    }
    return result;
}


// `get_slot_address` returns the address of a vtable slot. A vtable is an array of function
// pointers, one per virtual method.
void** get_slot_address(uint8_t* vtable, int slot)
{
    return &reinterpret_cast<void**>(vtable)[slot];
}


// `patch_slots` writes the mod handlers into the vtable of each navigator class that was found,
// or puts the game handlers back when `should_install` is false. It does nothing when the slots
// are already in the requested state.
void patch_slots(bool should_install)
{
    std::lock_guard lock(patch_mutex);
    if (are_slots_patched == should_install) {
        return;
    }

    for (NavigatorClass& navigator : navigators) {
        if (navigator.vtable == nullptr) {
            continue;
        }

        for (int index = 0; index < SLOT_COUNT; index++) {
            void** slot = get_slot_address(navigator.vtable, SLOT_PATCHES[index].slot);
            if (should_install) {
                void* replacement = reinterpret_cast<void*>(SLOT_PATCHES[index].replacement);
                navigator.originals[index] =
                    reinterpret_cast<EventHandlerFn*>(core::exchange_pointer(slot, replacement));
            } else if (navigator.originals[index] != nullptr) {
                core::exchange_pointer(slot, reinterpret_cast<void*>(navigator.originals[index]));
            }
        }

        if (should_install) {
            core::write_log("Listening to %s's critical-hit, knockdown, analysis and Baton Pass "
                            "events (vtable 0x%llX).", navigator.name,
                            core::hex(navigator.vtable));
        }
    }
    are_slots_patched = should_install;
}


// `apply` builds `filter_bits` from the settings switches and logs what is silenced.
void apply(const core::Settings& settings)
{
    // The setting names must match the properties in Config.cs; the shared C# shim sends the
    // settings as JSON with those names.
    uint32_t bits = 0;
    const struct {
        const char* name;
        uint32_t bit;
    } SWITCHES[] = {
        {
            .name = "SilenceCriticalHits",
            .bit = get_kind_bit(LineKind::CRITICAL_HIT),
        },
        {
            .name = "SilenceKnockdowns",
            .bit = get_kind_bit(LineKind::KNOCKDOWN),
        },
        {
            .name = "SilenceAnalysis",
            .bit = get_kind_bit(LineKind::ANALYSIS),
        },
        {
            .name = "SilenceBatonPass",
            .bit = get_kind_bit(LineKind::BATON_PASS),
        },
        {
            .name = "SilenceWeaknessHints",
            .bit = get_kind_bit(LineKind::WEAKNESS_HINT),
        },
        {
            .name = "Morgana",
            .bit = get_speaker_bit(MORGANA),
        },
        {
            .name = "Makoto",
            .bit = get_speaker_bit(MAKOTO),
        },
        {
            .name = "Futaba",
            .bit = get_speaker_bit(FUTABA),
        },
        {
            .name = "Akechi",
            .bit = get_speaker_bit(AKECHI),
        },
    };
    for (const auto& entry : SWITCHES) {
        if (settings.get_bool(entry.name)) {
            bits |= entry.bit;
        }
    }

    filter_bits = bits;
    core::write_log("Silencing %s.", describe_filter().c_str());
}

}


// `mod::start` applies the settings, replaces the event slots of the navigator classes, hooks
// the per-frame line routine, and finds the Makoto analysis check. Each part that is not found
// is logged, and the other parts still work.
void mod::start(const core::Settings& settings)
{
    apply(settings);

    // The navigator classes are found by their MSVC RTTI type names; nothing depends on fixed
    // addresses.
    for (NavigatorClass& navigator : navigators) {
        std::string type_name = std::string(".?AV") + navigator.name + "@support@btl@@";
        navigator.vtable = find_vtable(type_name.c_str());
        if (navigator.vtable == nullptr) {
            core::write_log("Could not find the %s navigator class; its lines will not be "
                            "silenced.", navigator.name);
        }
    }
    patch_slots(true);

    // Without the line routine hook, queued lines are tagged but never dropped.
    uint8_t* play_line = core::find_pattern(PLAY_NAVIGATOR_LINE_SIGNATURE);
    if (play_line == nullptr) {
        core::write_log("Could not find the navigator line routine (unsupported game version, or "
                        "another mod has replaced it). Critical-hit, knockdown and weakness-hint "
                        "lines will not be silenced.");
    } else if (core::create_hook(play_line, on_play_navigator_line,
                                 &original_play_navigator_line) &&
               core::enable_hook(play_line)) {
        core::write_log("Hooked the navigator line routine at 0x%llX.", core::hex(play_line));
    }

    uint8_t* makoto_check = core::find_pattern(MAKOTO_GIVES_ANALYSIS_SIGNATURE);
    if (makoto_check == nullptr) {
        core::write_log("Could not find the Makoto analysis check; analysis comments are "
                        "attributed to the navigator.");
    }
    makoto_gives_analysis = reinterpret_cast<MakotoGivesAnalysisFn*>(makoto_check);
}


// `mod::apply_settings` applies settings changed while the game runs.
void mod::apply_settings(const core::Settings& settings)
{
    apply(settings);
}


// `mod::set_suspended` restores the game's line routine and event handlers while the mod is
// suspended, and replaces them again when it resumes. The tags are cleared on suspend; the
// game could free tagged lines while the hook is off.
void mod::set_suspended(bool is_suspended)
{
    if (is_suspended) {
        core::set_hooks_enabled(false);
        patch_slots(false);
        clear_tags();
    } else {
        patch_slots(true);
        core::set_hooks_enabled(true);
    }
}
