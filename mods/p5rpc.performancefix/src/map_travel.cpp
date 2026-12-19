// Direct fast travel: after a destination is picked from a district list, the loading animation
// starts over the map instead of after the map's closing fade. Fade_check_sys
// (FIELD/PANEL/MESSAGESEL.BF) calls `FLD_LMAP_FADE(0)`, waits for it, and only then starts the
// animation; the field shows in the frame between the two. The mod points three entries of the
// game's flowscript function table at the handlers below:
//
//   FLD_LMAP_FADE           in Fade_check_sys: reports "done" at once and notes the fade as
//                           pending; elsewhere: the original handler
//   FLD_REQ_SCN_CHANGE      runs a pending fade first, then the original handler
//   FLD_PANEL_MAP_PROC_END  clears the pending fade, then the original handler
//
// The README section "Direct fast travel" describes the script and the measurements.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "core/image.h"
#include "core/log.h"
#include "core/memory.h"
#include "game.h"
#include "performance_fix.h"

namespace map_travel {

namespace {

constexpr int any_operand = -1;        // `matches` then ignores the operand

// `isNamed` treats any byte outside printable ASCII as the end of a table name.
constexpr char first_printable_char = 0x20;
constexpr char delete_char = 0x7F;

// One flowscript instruction, with its halves already in native byte order.
struct Instruction {
    uint16_t opcode;
    uint16_t operand;
};

// A place in a script: 4-byte instructions with the opcode in the first two bytes.
struct ScriptCursor {
    const uint32_t *code;
    int index;              // instruction being run
    bool is_swapped;        // opcode and operand bytes are swapped
};

// Original game functions that the hooks replace; each one is null until its hook exists.
struct Originals {
    game::ScriptHandler fade;
    game::ScriptHandler sceneChange;
    game::ScriptHandler panelEnd;
};

constinit Originals Orig = {};

// Fade skip switch, and the counters of `logProgress` (skipped, deferred, other callers).
constinit std::atomic<bool> IsEnabled = true;
constinit std::atomic<int> SkippedCount = 0;
constinit std::atomic<int> DeferredCount = 0;
constinit std::atomic<int> ElsewhereCount = 0;
constinit int LoggedCallCount = -1;        // -1: the first check logs, even with no calls
constinit bool IsInstalled = false;

// Script of the running handler, set by the interpreter, and the script with a skipped fade.
constinit void *const *CurrentScript = nullptr;
constinit void *PendingScript = nullptr;


// `readInstruction` returns the instruction at `offset` from the one that `Cursor` runs, in
// native byte order.
Instruction readInstruction(const ScriptCursor &Cursor, int offset) {
    int code_index = Cursor.index + offset;
    uint32_t word = Cursor.code[code_index];
    auto opcode = static_cast<uint16_t>(word);
    auto operand = static_cast<uint16_t>(word >> 16);
    if (Cursor.is_swapped) {
        opcode = _byteswap_ushort(opcode);
        operand = _byteswap_ushort(operand);
    }

    return Instruction{
        .opcode = opcode,
        .operand = operand,
    };
}


// `matches` checks the opcode at `offset` from `Cursor`, and the operand unless it is
// `any_operand`.
bool matches(const ScriptCursor &Cursor, int offset, uint16_t opcode, int operand = any_operand) {
    Instruction Decoded = readInstruction(Cursor, offset);
    bool is_any_operand = operand == any_operand;
    bool is_match = Decoded.opcode == opcode && (is_any_operand || Decoded.operand == operand);
    return is_match;
}


// `isChoice` checks the animation test at `start` in Fade_check_sys: `local` equals `choice`,
// then a procedure call (tests 1-5), or FADEOUT(2, 10) and FADE_SYNC (the last test).
bool isChoice(const ScriptCursor &Cursor, int start, int choice, int local) {
    constexpr int test_length = 4;        // instructions checked by `is_local_test`

    bool is_local_test = matches(Cursor, start, game::op_pushis, choice) &&
                         matches(Cursor, start + 1, game::op_pushlix, local) &&
                         matches(Cursor, start + 2, game::op_eq) &&
                         matches(Cursor, start + 3, game::op_if);
    if (!is_local_test) {
        return false;
    }

    // The `if` body starts right after the test.
    int body = start + test_length;
    if (choice < game::choice_count) {
        bool is_call =
            matches(Cursor, body, game::op_call) && matches(Cursor, body + 1, game::op_goto);
        return is_call;
    }

    // The script pushes the arguments of a function call last argument first.
    bool is_plain_fade =
        matches(Cursor, body, game::op_pushis, game::plain_fade_second_argument) &&
        matches(Cursor, body + 1, game::op_pushis, game::plain_fade_first_argument) &&
        matches(Cursor, body + 2, game::op_comm, game::fadeout_id) &&
        matches(Cursor, body + 3, game::op_comm, game::fade_sync_id);
    return is_plain_fade;
}


// `matchesTravelFade` checks whether `script` is running the FLD_LMAP_FADE(0) call in
// Fade_check_sys (FIELD/PANEL/MESSAGESEL.BF). It matches the animation choice right after the
// call, because in memory the procedure labels are not where the BF file has them:
//
//   COMM FLD_LMAP_FADE
//   PUSHIS k; PUSHLIX v; EQ; IF; CALL; GOTO                          k = 1 to 5
//   PUSHIS 6; PUSHLIX v; EQ; IF; PUSHIS 10; PUSHIS 2; COMM FADEOUT; COMM FADE_SYNC
//
bool matchesTravelFade(const void *script) {
    auto *context = static_cast<const uint8_t *>(script);
    const uint32_t *code = game::readScriptCode(context);
    const uint8_t *header = game::readScriptHeader(context);
    if (code == nullptr || header == nullptr) {
        return false;
    }

    // The checks stop at the first difference; otherwise, every FLD_LMAP_FADE call elsewhere would
    // read all 39 instructions.
    ScriptCursor Cursor = {
        .code = code,
        .index = game::readInstructionIndex(context),
        .is_swapped = game::isScriptSwapped(header),
    };
    if (!matches(Cursor, 0, game::op_comm, game::fade_id)) {
        return false;
    }

    // Procedure indexes and jump labels are not compared; otherwise, a copy of the script
    // recompiled by another mod would not match. The tests start right after the COMM.
    int local = readInstruction(Cursor, game::local_push_index).operand;
    for (int choice = 1; choice <= game::choice_count; choice++) {
        int start = 1 + (choice - 1) * game::choice_length;
        if (!isChoice(Cursor, start, choice, local)) {
            return false;
        }
    }
    return true;
}


// `onFade` replaces FLD_LMAP_FADE: in Fade_check_sys, while the option is on, it reports the fade
// as done, so that the loading animation starts over the map; other calls run the original.
int onFade() {
    if (IsEnabled) {
        void *script = *CurrentScript;
        if (script != nullptr) {
            if (matchesTravelFade(script)) {
                PendingScript = script;
                SkippedCount++;
                return 1;
            }

            // `logProgress` reports the calls from other scripts.
            ElsewhereCount++;
        }
    }
    return Orig.fade();
}


// `onSceneChange` replaces FLD_REQ_SCN_CHANGE: the crowd scene change has no loading animation,
// so that a fade skipped for this script runs first, and the handler waits for it, as in vanilla.
int onSceneChange() {
    void *script = *CurrentScript;
    if (PendingScript != nullptr && PendingScript == script) {
        if (Orig.fade() == 0) {
            return 0;
        }
        PendingScript = nullptr;
        DeferredCount++;
    }
    return Orig.sceneChange();
}


// `onPanelEnd` replaces FLD_PANEL_MAP_PROC_END. It forgets a skipped fade; otherwise, a later
// crowd scene change from the same script context could run the map fade after the map closed.
int onPanelEnd() {
    PendingScript = nullptr;
    return Orig.panelEnd();
}


// `isNamed` checks whether the table name `text` is `name`. Any byte outside printable ASCII
// ends the table name, not only NUL. TODO: confirm why a name may end without NUL.
bool isNamed(const char *text, const char *name) {
    size_t length = std::strlen(name);
    if (std::strncmp(text, name, length) != 0) {
        return false;
    }

    // A printable byte here would mean a longer name that starts with `name`.
    char next = text[length];
    return next < first_printable_char || next >= delete_char;
}


// `findEntry` returns the entry named `name` in a module function table, or null.
game::FunctionEntry *findEntry(const game::FunctionTable &Table, const char *name) {
    for (int entry_index = 0; entry_index < Table.count; entry_index++) {
        game::FunctionEntry *Entry = &Table.entries[entry_index];
        if (Entry->name != nullptr && isNamed(Entry->name, name)) {
            return Entry;
        }
    }
    return nullptr;
}


// `swapHandler` points a table entry at `handler` and returns the previous handler.
game::ScriptHandler swapHandler(game::FunctionEntry *Entry, game::ScriptHandler handler) {
    void *previous = core::exchangePointer(reinterpret_cast<void **>(&Entry->handler),
                                           reinterpret_cast<void *>(handler));
    return reinterpret_cast<game::ScriptHandler>(previous);
}


}        // --------------------- END namespace ---------------------


// `install` finds the flowscript interpreter and points three entries of its field function
// table at the handlers above. When a check fails, it logs why and leaves the game unchanged.
void install() {
    uint8_t *dispatcher = core::findPattern(game::dispatcher_signature);
    if (dispatcher == nullptr) {
        core::writeLog("Could not find the flowscript interpreter (unsupported game version); "
                       "the map closes the vanilla way before travelling.");
        return;
    }

    // The count check catches a wrong table address.
    auto *Modules = reinterpret_cast<const game::FunctionTable *>(
        core::ripTarget(dispatcher + game::module_table_lea_offset, game::rip_instruction_length));
    const game::FunctionTable &FieldTable = Modules[game::field_module];
    if (FieldTable.entries == nullptr || FieldTable.count <= 0 ||
        FieldTable.count > game::max_function_count) {
        core::writeLog("Fast travel: the field function table does not look as expected; the "
                       "map closes the vanilla way before travelling.");
        return;
    }

    // Entries are found by name, and their argument counts are checked; otherwise, a game update
    // could have the mod replace the wrong functions.
    game::FunctionEntry *Fade = findEntry(FieldTable, "FLD_LMAP_FADE");
    game::FunctionEntry *SceneChange = findEntry(FieldTable, "FLD_REQ_SCN_CHANGE");
    game::FunctionEntry *PanelEnd = findEntry(FieldTable, "FLD_PANEL_MAP_PROC_END");
    if (Fade == nullptr || SceneChange == nullptr || PanelEnd == nullptr) {
        core::writeLog("Fast travel: a script function is missing from the field table; the "
                       "map closes the vanilla way before travelling.");
        return;
    }

    bool are_counts_expected = Fade->argument_count == game::script_argument_count &&
                               SceneChange->argument_count == game::script_argument_count &&
                               PanelEnd->argument_count == game::script_argument_count;
    if (!are_counts_expected) {
        core::writeLog("Fast travel: a script function has an unexpected argument count; the "
                       "map closes the vanilla way before travelling.");
        return;
    }

    // The handlers call the original handlers for every case they do not change.
    CurrentScript = reinterpret_cast<void *const *>(core::ripTarget(
        dispatcher + game::current_script_mov_offset, game::rip_instruction_length));
    Orig.fade = swapHandler(Fade, onFade);
    Orig.sceneChange = swapHandler(SceneChange, onSceneChange);
    Orig.panelEnd = swapHandler(PanelEnd, onPanelEnd);

    IsInstalled = true;
    core::writeLog("Fast travel: the loading animation starts over the map (flowscript "
                   "interpreter at 0x%llX).",
                   core::hex(dispatcher));
}


// `apply` switches the option on or off. The handlers stay installed, and `onFade` checks the
// switch on each call.
void apply(bool is_on) {
    IsEnabled = is_on;
    if (!IsInstalled) {
        return;
    }

    if (is_on) {
        core::writeLog("Fast travel: the loading animation starts over the map.");
    } else {
        core::writeLog("Fast travel: the map closes first (vanilla).");
    }
}


// `logProgress` logs the fast-travel counters when the number of checked FLD_LMAP_FADE calls has
// changed since the last log.
void logProgress() {
    int skipped = SkippedCount;
    int elsewhere = ElsewhereCount;
    int checked = skipped + elsewhere;
    if (!IsInstalled || checked == LoggedCallCount) {
        return;
    }

    LoggedCallCount = checked;
    core::writeLog("Fast travel: %d map closing fades skipped, %d kept for the crowd scene "
                   "change, %d map fade calls from other scripts (vanilla).",
                   skipped, DeferredCount.load(), elsewhere);
}

}        // --------------------- END namespace map_travel ---------------------
