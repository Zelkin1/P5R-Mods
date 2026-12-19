#include <windows.h>

#include <atomic>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>

#include "core/hook.h"
#include "core/image.h"
#include "core/log.h"
#include "core/memory.h"
#include "core/mod_main.h"
#include "game.h"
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

constexpr int max_event_lines = 32;         // safeguard against a broken list
constexpr int speaker_id_limit = 16;        // speaker IDs below it have a filter bit

// Age at which a tag is dropped, before a reused line address could inherit it.
constexpr uint64_t tag_max_age_ms = 30000;

// Battle events whose navigator lines can be silenced.
enum class LineKind {
    CRITICAL_HIT,
    KNOCKDOWN,
    ANALYSIS,
    BATON_PASS,
    WEAKNESS_HINT,
    MORGANA_BOAST,
};

constexpr LineKind all_kinds[] = {
    LineKind::CRITICAL_HIT, LineKind::KNOCKDOWN,     LineKind::ANALYSIS,
    LineKind::BATON_PASS,   LineKind::WEAKNESS_HINT, LineKind::MORGANA_BOAST,
};

// A vtable slot and the handler that replaces the game's handler in it.
struct SlotPatch {
    int slot;
    game::EventHandlerFunction *replacement;
};

// Position of each replaced slot in `slot_patches` and in `NavigatorClass::originals`.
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
    const char *name;        // class name in the RTTI type name
    int speaker;
    uint8_t *vtable;        // null when the class was not found
    game::EventHandlerFunction *originals[SLOT_COUNT];
};

// The battle event that queued a line; message ID and time guard against a reused address.
struct Tag {
    LineKind kind;
    int message_id;
    uint64_t time_ms;
};

// The tags of the queued line entries, with the lock that guards them.
struct TagTable {
    std::mutex mutex;                               // guards `tags`
    std::unordered_map<uint8_t *, Tag> tags;        // tags by line entry address
};

// Original game functions that the hooks replace; each one is null until its hook exists.
struct Originals {
    game::PlayNavigatorLineFunction *playNavigatorLine;
};

constinit NavigatorClass Navigators[] = {
    {
        .name = "MORGANA",
        .speaker = game::morgana_id,
        .vtable = nullptr,
        .originals = {},
    },
    {
        .name = "FUTABA",
        .speaker = game::futaba_id,
        .vtable = nullptr,
        .originals = {},
    },
    {
        .name = "AKECHI",
        .speaker = game::akechi_id,
        .vtable = nullptr,
        .originals = {},
    },
};

constinit Originals Orig = {};
TagTable QueuedTags;        // used by the battle hooks and `setSuspended` on any thread

// Low bits: event switches (`getKindBit`); bits 8 and up: speakers (`getSpeakerBit`).
constinit std::atomic<uint32_t> FilterBits = 0;
constinit game::MakotoGivesAnalysisFunction *makotoGivesAnalysis =
    nullptr;        // null if not found


// `getKindName` returns the name of a battle event for the log.
const char *getKindName(LineKind kind) {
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
    case LineKind::MORGANA_BOAST:
        return "MorganaBoast";
    }
    return "";
}


// `getSpeakerName` returns the name of a character ID for the log.
std::string getSpeakerName(int id) {
    switch (id) {
    case game::morgana_id:
        return "Morgana";
    case game::makoto_id:
        return "Makoto";
    case game::futaba_id:
        return "Futaba";
    case game::akechi_id:
        return "Akechi";
    }
    return "character " + std::to_string(id);
}


// `getKindBit` returns the `FilterBits` bit for the switch of a battle event.
uint32_t getKindBit(LineKind kind) {
    return 1u << static_cast<int>(kind);
}


// `getSpeakerBit` returns the `FilterBits` bit for the switch of a character.
uint32_t getSpeakerBit(int speaker) {
    constexpr int speaker_shift = 8;        // first bit above the event bits
    return 1u << (speaker_shift + speaker);
}


// `isSilenced` tells whether the switches in `bits` silence a line of this battle event by this
// speaker.
bool isSilenced(uint32_t bits, LineKind kind, int speaker) {
    bool is_known_speaker = speaker >= 0 && speaker < speaker_id_limit;
    bool is_kind_silenced = (bits & getKindBit(kind)) != 0;
    bool is_speaker_silenced = is_known_speaker && (bits & getSpeakerBit(speaker)) != 0;
    return is_kind_silenced && is_speaker_silenced;
}


// `formatList` turns a list built as ", a, b" into "a, b", or returns `empty_text` for an empty
// list.
std::string formatList(const std::string &names, const char *empty_text) {
    constexpr size_t separator_length = 2;        // length of the leading ", "
    if (names.empty()) {
        return empty_text;
    }
    return names.substr(separator_length);
}


// `describeFilter` lists the silenced battle events and characters for the log.
std::string describeFilter(uint32_t bits) {
    std::string kinds;
    for (LineKind kind : all_kinds) {
        if ((bits & getKindBit(kind)) != 0) {
            kinds += std::string(", ") + getKindName(kind);
        }
    }

    std::string speakers;
    for (int speaker : {game::morgana_id, game::makoto_id, game::futaba_id, game::akechi_id}) {
        if ((bits & getSpeakerBit(speaker)) != 0) {
            speakers += ", " + getSpeakerName(speaker);
        }
    }
    return formatList(kinds, "nothing") + " for " + formatList(speakers, "no one");
}


// `findTaggedKind` returns the battle event that queued a line entry, when a tag for it exists,
// holds the same message ID, and is not too old. It deletes no tag.
std::optional<LineKind> findTaggedKind(TagTable &Table, uint8_t *entry, int message_id) {
    std::lock_guard lock(Table.mutex);
    auto Found = Table.tags.find(entry);
    if (Found == Table.tags.end()) {
        return std::nullopt;
    }

    const Tag &Matched = Found->second;
    bool is_fresh = GetTickCount64() - Matched.time_ms <= tag_max_age_ms;
    if (Matched.message_id != message_id || !is_fresh) {
        return std::nullopt;
    }
    return Matched.kind;
}


// `removeTag` forgets a line entry once it is finished or dropped.
void removeTag(TagTable &Table, uint8_t *entry) {
    std::lock_guard lock(Table.mutex);
    Table.tags.erase(entry);
}


// `clearTags` forgets every tagged line entry.
void clearTags(TagTable &Table) {
    std::lock_guard lock(Table.mutex);
    Table.tags.clear();
}


// `findClass` returns the navigator class of a navigator object, matched by its vtable, or
// null for another class.
const NavigatorClass *findClass(std::span<const NavigatorClass> Classes, intptr_t self) {
    uint8_t *vtable = game::readVtable(reinterpret_cast<uint8_t *>(self));
    for (const NavigatorClass &Navigator : Classes) {
        if (Navigator.vtable == vtable) {
            return &Navigator;
        }
    }
    return nullptr;
}


// `onQueuedEvent` runs the game's handler of a battle event that queues lines, then tags the new
// lines for `onPlayNavigatorLine` to drop; with `is_boost_only`, it tags only Baton Pass boosts.
intptr_t onQueuedEvent(LineKind kind,
                       PatchIndex patch_index,
                       bool is_boost_only,
                       intptr_t self,
                       intptr_t battle,
                       intptr_t argument_3,
                       intptr_t argument_4,
                       intptr_t argument_5,
                       intptr_t argument_6) {

    // `findClass` always finds the class: the game reaches this handler only through a patched
    // slot of a found vtable, on an object with that vtable.
    const NavigatorClass *Navigator = findClass(Navigators, self);

    // The old tail marks where the lines that the game handler appends will start.
    auto *object = reinterpret_cast<uint8_t *>(self);
    uint8_t *old_tail = game::readListTail(object);
    intptr_t result = Navigator->originals[patch_index](self, battle, argument_3, argument_4,
                                                        argument_5, argument_6);

    // Tag each node after the old tail, or every node when the list was empty.
    uint8_t *node;
    if (old_tail != nullptr) {
        node = game::readNextNode(old_tail);
    } else {
        node = game::readListHead(object);
    }
    std::lock_guard lock(QueuedTags.mutex);
    uint64_t now_ms = GetTickCount64();
    for (int count = 0; node != nullptr && count < max_event_lines; count++) {
        uint8_t *entry = game::findNodeEntry(node);
        int message = game::readMessageId(entry);
        bool is_boost =
            message >= game::first_boost_message && message <= game::last_boost_message;
        if (!is_boost_only || is_boost) {
            QueuedTags.tags[entry] = {
                .kind = kind,
                .message_id = message,
                .time_ms = now_ms,
            };
        }
        node = game::readNextNode(node);
    }
    return result;
}


// `onAnalysis` handles an enemy analysis. The game handler plays its comment at once instead
// of queuing it; `onAnalysis` skips that handler when the comment is silenced.
intptr_t onAnalysis(intptr_t self,
                    intptr_t battle,
                    intptr_t argument_3,
                    intptr_t argument_4,
                    intptr_t argument_5,
                    intptr_t argument_6) {

    const NavigatorClass *Navigator = findClass(Navigators, self);
    uint32_t bits = FilterBits;
    if ((bits & getKindBit(LineKind::ANALYSIS)) != 0) {
        // Without the game check, the comment is attributed to the navigator.
        bool is_by_makoto = makotoGivesAnalysis != nullptr && makotoGivesAnalysis(0, battle) != 0;
        int speaker = is_by_makoto ? game::makoto_id : Navigator->speaker;
        if (isSilenced(bits, LineKind::ANALYSIS, speaker)) {
            std::string speaker_name = getSpeakerName(speaker);
            core::writeLog("Silenced an analysis comment by %s.", speaker_name.c_str());
            return 0;
        }
    }

    // A played analysis comment clears the navigator's queue; otherwise, the tags of the freed
    // lines would stay, and a new line at the same address could inherit one.
    intptr_t result = Navigator->originals[ANALYSIS_PATCH](self, battle, argument_3, argument_4,
                                                           argument_5, argument_6);
    clearTags(QueuedTags);
    return result;
}


// The four handlers below replace the game handlers of queued events in the navigator vtables.
// `onPartyStatus` tags only the Baton Pass boost lines among the party-status lines.
intptr_t onPartyStatus(intptr_t self,
                       intptr_t battle,
                       intptr_t argument_3,
                       intptr_t argument_4,
                       intptr_t argument_5,
                       intptr_t argument_6) {

    return onQueuedEvent(LineKind::BATON_PASS, PARTY_STATUS_PATCH, true, self, battle, argument_3,
                         argument_4, argument_5, argument_6);
}


intptr_t onKnockdown(intptr_t self,
                     intptr_t battle,
                     intptr_t argument_3,
                     intptr_t argument_4,
                     intptr_t argument_5,
                     intptr_t argument_6) {

    return onQueuedEvent(LineKind::KNOCKDOWN, KNOCKDOWN_PATCH, false, self, battle, argument_3,
                         argument_4, argument_5, argument_6);
}


intptr_t onCriticalHit(intptr_t self,
                       intptr_t battle,
                       intptr_t argument_3,
                       intptr_t argument_4,
                       intptr_t argument_5,
                       intptr_t argument_6) {

    return onQueuedEvent(LineKind::CRITICAL_HIT, CRITICAL_HIT_PATCH, false, self, battle,
                         argument_3, argument_4, argument_5, argument_6);
}


intptr_t onBatonPass(intptr_t self,
                     intptr_t battle,
                     intptr_t argument_3,
                     intptr_t argument_4,
                     intptr_t argument_5,
                     intptr_t argument_6) {

    return onQueuedEvent(LineKind::BATON_PASS, BATON_PASS_PATCH, false, self, battle, argument_3,
                         argument_4, argument_5, argument_6);
}


// Replaced slots, in `PatchIndex` order.
constexpr SlotPatch slot_patches[SLOT_COUNT] = {
    {
        .slot = game::party_status_slot,
        .replacement = onPartyStatus,
    },
    {
        .slot = game::knockdown_slot,
        .replacement = onKnockdown,
    },
    {
        .slot = game::critical_hit_slot,
        .replacement = onCriticalHit,
    },
    {
        .slot = game::analysis_slot,
        .replacement = onAnalysis,
    },
    {
        .slot = game::baton_pass_slot,
        .replacement = onBatonPass,
    },
};


// `findSilencedKind` returns the battle event whose switches in `bits` silence a queued line:
// the event of its tag, a weakness hint, or Morgana's boast, or nothing when the line plays.
std::optional<LineKind> findSilencedKind(uint32_t bits,
                                         std::optional<LineKind> tagged_kind,
                                         int message_id,
                                         int speaker) {

    // Weakness hints are queued by slots that the mod does not replace, and carry no tag.
    bool is_hint = message_id >= game::first_hint_message && message_id <= game::last_hint_message;
    std::optional<LineKind> kind = tagged_kind;
    if (!kind && is_hint)
        kind = LineKind::WEAKNESS_HINT;
    if (kind && isSilenced(bits, *kind, speaker))
        return kind;

    // The knockdown event tags Morgana's boast; with the knockdown switch off, the boast is
    // silenced by `SilenceMorganaBoast`. Futaba and Akechi use index 374 for other lines.
    bool is_boast = message_id == game::morgana_boast_message && speaker == game::morgana_id;
    if (is_boast && isSilenced(bits, LineKind::MORGANA_BOAST, speaker))
        return LineKind::MORGANA_BOAST;
    return std::nullopt;
}


// `onPlayNavigatorLine` answers "finished" before a silenced line starts (tagged, weakness hint,
// or Morgana's boast), so that the game frees the line without showing or voicing it.
int onPlayNavigatorLine(uint8_t *entry, intptr_t battle, int navigator_id, float frame_time) {
    // The game never passes a null entry: its routine reads the entry in its prologue with no
    // null test.
    if (!game::isLineShown(entry)) {
        int message = game::readMessageId(entry);
        int16_t speaker_id = game::readSpeaker(entry);
        int speaker = speaker_id != game::current_navigator_id ? speaker_id : navigator_id;
        std::optional<LineKind> tagged_kind = findTaggedKind(QueuedTags, entry, message);
        std::optional<LineKind> kind = findSilencedKind(FilterBits, tagged_kind, message, speaker);
        if (kind) {
            removeTag(QueuedTags, entry);

            // In the message file, the line is named after the speaker and its message
            // index + 1.
            std::string speaker_name = getSpeakerName(speaker);
            core::writeLog("Silenced %s line btl_support_%02d_%03d by %s.", getKindName(*kind),
                           speaker, message + 1, speaker_name.c_str());
            return game::line_finished;
        }
    }

    // A finished line is freed; its tag must go before a new line reuses the address.
    int result = Orig.playNavigatorLine(entry, battle, navigator_id, frame_time);
    if (result == game::line_finished) {
        removeTag(QueuedTags, entry);
    }
    return result;
}


// `getSlotAddress` returns the address of a vtable slot. A vtable is an array of function
// pointers, one per virtual method.
void **getSlotAddress(uint8_t *vtable, int slot) {
    return &reinterpret_cast<void **>(vtable)[slot];
}


// `setSlotsPatched` writes the mod handlers into the vtable of each navigator class in
// `Classes`, or puts the game handlers that `mod::start` saved back when `is_patched` is false.
void setSlotsPatched(std::span<const NavigatorClass> Classes, bool is_patched) {
    for (const NavigatorClass &Navigator : Classes) {
        if (Navigator.vtable == nullptr) {
            continue;
        }

        for (int index = 0; index < SLOT_COUNT; index++) {
            void **slot = getSlotAddress(Navigator.vtable, slot_patches[index].slot);
            game::EventHandlerFunction *handler =
                is_patched ? slot_patches[index].replacement : Navigator.originals[index];
            core::exchangePointer(slot, reinterpret_cast<void *>(handler));
        }

        if (is_patched) {
            core::writeLog("Listening to %s's critical-hit, knockdown, analysis and Baton Pass "
                           "events (vtable 0x%llX).",
                           Navigator.name, core::hex(Navigator.vtable));
        }
    }
}

}        // --------------------- END namespace ---------------------


// `mod::applySettings` builds `FilterBits` from the settings switches, also while the game
// runs, and logs what is silenced.
void mod::applySettings(const core::Settings &Config) {
    // The setting names must match the properties in Config.cs; the shared C# shim sends the
    // settings as JSON with those names.
    uint32_t bits = 0;
    const struct {
        const char *name;
        uint32_t bit;
    } SWITCHES[] = {
        {
            .name = "SilenceCriticalHits",
            .bit = getKindBit(LineKind::CRITICAL_HIT),
        },
        {
            .name = "SilenceKnockdowns",
            .bit = getKindBit(LineKind::KNOCKDOWN),
        },
        {
            .name = "SilenceAnalysis",
            .bit = getKindBit(LineKind::ANALYSIS),
        },
        {
            .name = "SilenceBatonPass",
            .bit = getKindBit(LineKind::BATON_PASS),
        },
        {
            .name = "SilenceWeaknessHints",
            .bit = getKindBit(LineKind::WEAKNESS_HINT),
        },
        {
            .name = "SilenceMorganaBoast",
            .bit = getKindBit(LineKind::MORGANA_BOAST),
        },
        {
            .name = "Morgana",
            .bit = getSpeakerBit(game::morgana_id),
        },
        {
            .name = "Makoto",
            .bit = getSpeakerBit(game::makoto_id),
        },
        {
            .name = "Futaba",
            .bit = getSpeakerBit(game::futaba_id),
        },
        {
            .name = "Akechi",
            .bit = getSpeakerBit(game::akechi_id),
        },
    };
    for (const auto &Entry : SWITCHES) {
        if (core::getBool(Config, Entry.name)) {
            bits |= Entry.bit;
        }
    }

    FilterBits = bits;
    core::writeLog("Silencing %s.", describeFilter(bits).c_str());
}


// `mod::start` applies the settings, replaces the navigator event slots, hooks the line routine,
// and finds the Makoto analysis check; a part that is not found is logged, the rest works.
void mod::start(const core::Settings &Config) {
    mod::applySettings(Config);

    // The navigator classes are found by their MSVC RTTI type names; nothing depends on fixed
    // addresses.
    for (NavigatorClass &Navigator : Navigators) {
        std::string type_name = std::string(".?AV") + Navigator.name + "@support@btl@@";
        Navigator.vtable = rtti::findVtable(type_name.c_str());
        if (Navigator.vtable == nullptr) {
            core::writeLog("Could not find the %s navigator class; its lines will not be "
                           "silenced.",
                           Navigator.name);
            continue;
        }

        // The game handlers are saved before any slot points to a mod handler, which
        // forwards to them.
        for (int index = 0; index < SLOT_COUNT; index++) {
            void **slot = getSlotAddress(Navigator.vtable, slot_patches[index].slot);
            Navigator.originals[index] = reinterpret_cast<game::EventHandlerFunction *>(*slot);
        }
    }
    setSlotsPatched(Navigators, true);

    // Without the line routine hook, queued lines are tagged but never dropped.
    uint8_t *play_line = core::findPattern(game::play_navigator_line_signature);
    if (play_line == nullptr) {
        core::writeLog("Could not find the navigator line routine (unsupported game version, or "
                       "another mod has replaced it). Critical-hit, knockdown and weakness-hint "
                       "lines will not be silenced.");
    } else if (core::createHook(play_line, onPlayNavigatorLine, &Orig.playNavigatorLine) &&
               core::enableHook(play_line)) {
        core::writeLog("Hooked the navigator line routine at 0x%llX.", core::hex(play_line));
    }

    uint8_t *makoto_check = core::findPattern(game::makoto_gives_analysis_signature);
    if (makoto_check == nullptr) {
        core::writeLog("Could not find the Makoto analysis check; analysis comments are "
                       "attributed to the navigator.");
    }
    makotoGivesAnalysis = reinterpret_cast<game::MakotoGivesAnalysisFunction *>(makoto_check);
}


// `mod::setSuspended` restores the game's routines while suspended and replaces them on resume;
// the tags are cleared, because the game could free tagged lines while the hook is off.
void mod::setSuspended(bool is_suspended) {
    if (is_suspended) {
        core::setHooksEnabled(false);
        setSlotsPatched(Navigators, false);
        clearTags(QueuedTags);
    } else {
        setSlotsPatched(Navigators, true);
        core::setHooksEnabled(true);
    }
}
