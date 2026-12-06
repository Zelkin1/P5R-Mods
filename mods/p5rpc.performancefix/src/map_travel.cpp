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
#include <cstring>

#include "core/image.h"
#include "core/log.h"
#include "core/memory.h"
#include "performance_fix.h"

namespace map_travel {

namespace {

// Start of the flowscript interpreter's step that calls a native script function (COMM). It
// splits the instruction operand into a module (top 4 bits) and a function index (low 12 bits).
const char* const DISPATCHER_SIG =
    "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 20 48 8B 81 00 02 00 00 "
    "48 8B D9 4C 63 71 28 42 0F B7 4C B0 02 48 8B 83 E0 01 00 00 F6 40 18 01 74 04 66 C1 C1 08 0F "
    "BF E9 4C 8D 3D ?? ?? ?? ?? 8B F5 C6 43 5F 06 C1 FE 0C 81 E5 FF 0F 00 00 83 E6 0F 48 89 1D ?? "
    "?? ?? ??";
const int MODULE_TABLE_LEA_OFFSET = 0x40;       // lea r15, [rip+X]: one function table per module
const int CURRENT_SCRIPT_MOV_OFFSET = 0x59;     // mov [rip+X], rbx: the script being run
const int RIP_INSTRUCTION_LENGTH = 7;           // both instructions above

// Script context, as the interpreter reads it: the code pointer (4-byte instructions), the index
// of the instruction being run, and a header. Bit 0 of the header byte at `SWAP_FLAG_OFFSET` is
// set for big-endian scripts, whose opcode and operand halves are byte-swapped.
const int CODE_OFFSET = 0x200;
const int INDEX_OFFSET = 0x28;
const int HEADER_OFFSET = 0x1E0;
const int SWAP_FLAG_OFFSET = 0x18;

// Flowscript opcodes (numbered as in Atlus Script Tools), and the COMM operands (module and
// function index) of the script functions that Fade_check_sys calls.
const uint16_t OP_COMM = 8;
const uint16_t OP_CALL = 11;
const uint16_t OP_GOTO = 13;
const uint16_t OP_EQ = 22;
const uint16_t OP_IF = 28;
const uint16_t OP_PUSHIS = 29;
const uint16_t OP_PUSHLIX = 30;
const uint16_t FADE_ID = 0x11A0;                // FLD_LMAP_FADE: field module, function 0x1A0
const uint16_t FADEOUT_ID = 0x0008;
const uint16_t FADE_SYNC_ID = 0x000A;
const int ANY_OPERAND = -1;                     // `ScriptCursor::is` then ignores the operand

// Fade_check_sys picks the animation with six tests on one local variable. Each of the first
// five tests takes six instructions, and the last one ends in FADEOUT(2, 10).
const int CHOICE_COUNT = 6;
const int CHOICE_LENGTH = 6;
const int LOCAL_PUSH_INDEX = 2;                 // PUSHLIX of the first test, after the COMM
const int PLAIN_FADE_FIRST_ARGUMENT = 2;
const int PLAIN_FADE_SECOND_ARGUMENT = 10;

const int FIELD_MODULE = 1;                     // module index in the top 4 bits of a COMM operand
const int MAX_FUNCTION_COUNT = 0x1000;          // a function index has 12 bits
const int SCRIPT_ARGUMENT_COUNT = 1;            // all three replaced functions take one argument

// `is_named` treats any byte outside printable ASCII as the end of a table name.
const char FIRST_PRINTABLE_CHAR = 0x20;
const char DELETE_CHAR = 0x7F;

// Script handlers take no arguments (they read the script stack themselves) and return 0 to be
// called again next frame.
using ScriptHandler = int (*)();

// Entry in a module's function table; the static asserts check the game's layout.
struct FunctionEntry {
    ScriptHandler handler;
    int32_t argument_count;
    const char* name;
};
static_assert(sizeof(FunctionEntry) == 24);
static_assert(offsetof(FunctionEntry, argument_count) == 8);
static_assert(offsetof(FunctionEntry, name) == 16);

// The interpreter holds an array of these, indexed by module.
struct FunctionTable {
    FunctionEntry* entries;
    int32_t count;
};
static_assert(sizeof(FunctionTable) == 16);

// One flowscript instruction, with its halves already in native byte order.
struct Instruction {
    uint16_t opcode;
    uint16_t operand;
};

// Counters for `log_progress`: fades skipped, pending fades run by the crowd scene change, and
// FLD_LMAP_FADE calls that did not come from Fade_check_sys.
std::atomic<bool> is_enabled = true;
std::atomic<int> skipped_count = 0;
std::atomic<int> deferred_count = 0;
std::atomic<int> elsewhere_count = 0;
int logged_call_count = -1;                     // -1: the first check logs, even with no calls
bool is_installed = false;

// The interpreter sets `current_script` around each handler call. `pending_script` is the script
// whose closing fade was skipped and has not reached the end of the map panel yet.
void* const* current_script = nullptr;
ScriptHandler original_fade = nullptr;
ScriptHandler original_scene_change = nullptr;
ScriptHandler original_panel_end = nullptr;
void* pending_script = nullptr;


// `read_field` reads a value at a byte offset in the script context. `memcpy` keeps the read
// valid at any alignment.
template <typename Value>
Value read_field(const void* script, int offset)
{
    Value value;
    memcpy(&value, static_cast<const uint8_t*>(script) + offset, sizeof value);
    return value;
}


// `swap_bytes` swaps the two bytes of a 16-bit value.
uint16_t swap_bytes(uint16_t value)
{
    return static_cast<uint16_t>((value >> 8) | (value << 8));
}


// `ScriptCursor` reads the script instructions at offsets from the one being run, the way the
// interpreter does. In each 4-byte instruction, the first two bytes hold the opcode and the next
// two hold the operand.
class ScriptCursor {
public:
    ScriptCursor(const uint32_t* code, int index, bool is_swapped)
        : code_(code), index_(index), is_swapped_(is_swapped)
    {
    }

    // `read` returns the instruction at `offset` from the current one, in native byte order.
    Instruction read(int offset) const
    {
        uint32_t word = code_[index_ + offset];
        auto opcode = static_cast<uint16_t>(word);
        auto operand = static_cast<uint16_t>(word >> 16);
        if (is_swapped_) {
            return {
                .opcode = swap_bytes(opcode),
                .operand = swap_bytes(operand),
            };
        }
        return {
            .opcode = opcode,
            .operand = operand,
        };
    }

    // `is` checks the opcode at `offset`, and the operand unless it is `ANY_OPERAND`.
    bool is(int offset, uint16_t opcode, int operand = ANY_OPERAND) const
    {
        Instruction instruction = read(offset);
        return instruction.opcode == opcode &&
               (operand == ANY_OPERAND || instruction.operand == operand);
    }

private:
    const uint32_t* code_;
    int index_;
    bool is_swapped_;
};


// `is_local_test` checks for the four-instruction `if` at instruction `start` that tests whether
// local `local` equals `choice`.
bool is_local_test(const ScriptCursor& cursor, int start, int choice, int local)
{
    return cursor.is(start, OP_PUSHIS, choice) && cursor.is(start + 1, OP_PUSHLIX, local) &&
           cursor.is(start + 2, OP_EQ) && cursor.is(start + 3, OP_IF);
}


// `is_plain_fade` checks for FADEOUT(2, 10) followed by FADE_SYNC at instruction `start`. The
// script pushes the arguments of a function call last argument first.
bool is_plain_fade(const ScriptCursor& cursor, int start)
{
    return cursor.is(start, OP_PUSHIS, PLAIN_FADE_SECOND_ARGUMENT) &&
           cursor.is(start + 1, OP_PUSHIS, PLAIN_FADE_FIRST_ARGUMENT) &&
           cursor.is(start + 2, OP_COMM, FADEOUT_ID) &&
           cursor.is(start + 3, OP_COMM, FADE_SYNC_ID);
}


// `is_choice` checks one animation test in Fade_check_sys at instruction `start`: whether local
// `local` equals `choice`, followed by a procedure call for the first five tests, or by the plain
// FADEOUT(2, 10) and FADE_SYNC for the last one.
bool is_choice(const ScriptCursor& cursor, int start, int choice, int local)
{
    const int TEST_LENGTH = 4;                 // instructions checked by `is_local_test`
    if (!is_local_test(cursor, start, choice, local)) {
        return false;
    }

    // The `if` body starts right after the test.
    int body = start + TEST_LENGTH;
    if (choice < CHOICE_COUNT) {
        return cursor.is(body, OP_CALL) && cursor.is(body + 1, OP_GOTO);
    }
    return is_plain_fade(cursor, body);
}


// `matches_travel_fade` checks whether `script` is running the FLD_LMAP_FADE(0) call in
// Fade_check_sys (FIELD/PANEL/MESSAGESEL.BF). It matches the animation choice right after the
// call, because in memory the procedure labels are not where the BF file has them:
//
//   COMM FLD_LMAP_FADE
//   PUSHIS k; PUSHLIX v; EQ; IF; CALL; GOTO                          k = 1 to 5
//   PUSHIS 6; PUSHLIX v; EQ; IF; PUSHIS 10; PUSHIS 2; COMM FADEOUT; COMM FADE_SYNC
//
bool matches_travel_fade(const void* script)
{
    auto* code = read_field<const uint32_t*>(script, CODE_OFFSET);
    auto* header = read_field<const uint8_t*>(script, HEADER_OFFSET);
    if (code == nullptr || header == nullptr) {
        return false;
    }

    // The checks stop at the first difference; otherwise, every FLD_LMAP_FADE call elsewhere would
    // read all 39 instructions.
    bool is_swapped = (header[SWAP_FLAG_OFFSET] & 1) != 0;
    ScriptCursor cursor(code, read_field<int32_t>(script, INDEX_OFFSET), is_swapped);
    if (!cursor.is(0, OP_COMM, FADE_ID) || !cursor.is(LOCAL_PUSH_INDEX, OP_PUSHLIX)) {
        return false;
    }

    // Procedure indexes and jump labels are not compared; otherwise, a copy of the script
    // recompiled by another mod would not match. The tests start right after the COMM.
    int local = cursor.read(LOCAL_PUSH_INDEX).operand;
    for (int choice = 1; choice <= CHOICE_COUNT; choice++) {
        int start = 1 + (choice - 1) * CHOICE_LENGTH;
        if (!is_choice(cursor, start, choice, local)) {
            return false;
        }
    }
    return true;
}


// `is_travel_fade` checks the call with `matches_travel_fade` and counts the calls from other
// scripts for the log.
bool is_travel_fade(const void* script)
{
    bool is_match = matches_travel_fade(script);
    if (!is_match) {
        elsewhere_count++;
    }
    return is_match;
}


// `on_fade` replaces FLD_LMAP_FADE. In Fade_check_sys it reports the fade as done at once, and
// the loading animation then starts over the map. Other calls, and all calls while the option is
// off, go to the original handler.
int on_fade()
{
    if (is_enabled) {
        void* script = *current_script;
        if (script != nullptr && is_travel_fade(script)) {
            pending_script = script;
            skipped_count++;
            return 1;
        }
    }
    return original_fade();
}


// `on_scene_change` replaces FLD_REQ_SCN_CHANGE. The crowd scene change has no loading animation
// to cover the map. A fade skipped for this script therefore runs first, and the handler waits
// for it, as in vanilla.
int on_scene_change()
{
    void* script = *current_script;
    if (pending_script != nullptr && pending_script == script) {
        if (original_fade() == 0) {
            return 0;
        }
        pending_script = nullptr;
        deferred_count++;
    }
    return original_scene_change();
}


// `on_panel_end` replaces FLD_PANEL_MAP_PROC_END. It forgets a skipped fade; otherwise, a later
// crowd scene change from the same script context could run the map fade after the map closed.
int on_panel_end()
{
    pending_script = nullptr;
    return original_panel_end();
}


// `is_named` checks whether the table name `text` is `name`. Any byte outside printable ASCII
// ends the table name, not only NUL. TODO: confirm why a name may end without NUL.
bool is_named(const char* text, const char* name)
{
    size_t length = strlen(name);
    if (strncmp(text, name, length) != 0) {
        return false;
    }

    // A printable byte here would mean a longer name that starts with `name`.
    char next = text[length];
    return next < FIRST_PRINTABLE_CHAR || next >= DELETE_CHAR;
}


// `find_entry` returns the entry named `name` in a module function table, or null.
FunctionEntry* find_entry(const FunctionTable& table, const char* name)
{
    for (int entry_index = 0; entry_index < table.count; entry_index++) {
        FunctionEntry* entry = &table.entries[entry_index];
        if (entry->name != nullptr && is_named(entry->name, name)) {
            return entry;
        }
    }
    return nullptr;
}


// `swap_handler` points a table entry at `handler` and returns the previous handler.
ScriptHandler swap_handler(FunctionEntry* entry, ScriptHandler handler)
{
    void* previous = core::exchange_pointer(reinterpret_cast<void**>(&entry->handler),
                                            reinterpret_cast<void*>(handler));
    return reinterpret_cast<ScriptHandler>(previous);
}


// `point_entries` finds the three field functions in the interpreter's tables and points them at
// the handlers above. It returns true on success; otherwise, it sets `failure` to the reason for
// the log. It changes nothing unless all checks pass.
bool point_entries(const uint8_t* dispatcher, const char** failure)
{
    // The count check catches a wrong table address.
    auto* modules = reinterpret_cast<const FunctionTable*>(
        core::rip_target(dispatcher + MODULE_TABLE_LEA_OFFSET, RIP_INSTRUCTION_LENGTH));
    const FunctionTable& field_table = modules[FIELD_MODULE];
    if (field_table.entries == nullptr || field_table.count <= 0 ||
        field_table.count > MAX_FUNCTION_COUNT) {
        *failure = "the field function table does not look as expected";
        return false;
    }

    // Entries are found by name, and their argument counts are checked; otherwise, a game update
    // could have the mod replace the wrong functions.
    FunctionEntry* fade = find_entry(field_table, "FLD_LMAP_FADE");
    FunctionEntry* scene_change = find_entry(field_table, "FLD_REQ_SCN_CHANGE");
    FunctionEntry* panel_end = find_entry(field_table, "FLD_PANEL_MAP_PROC_END");
    if (fade == nullptr || scene_change == nullptr || panel_end == nullptr) {
        *failure = "a script function is missing from the field table";
        return false;
    }

    bool are_counts_expected = fade->argument_count == SCRIPT_ARGUMENT_COUNT &&
                               scene_change->argument_count == SCRIPT_ARGUMENT_COUNT &&
                               panel_end->argument_count == SCRIPT_ARGUMENT_COUNT;
    if (!are_counts_expected) {
        *failure = "a script function has an unexpected argument count";
        return false;
    }

    // The handlers call the original handlers for every case they do not change.
    current_script = reinterpret_cast<void* const*>(
        core::rip_target(dispatcher + CURRENT_SCRIPT_MOV_OFFSET, RIP_INSTRUCTION_LENGTH));
    original_fade = swap_handler(fade, on_fade);
    original_scene_change = swap_handler(scene_change, on_scene_change);
    original_panel_end = swap_handler(panel_end, on_panel_end);
    return true;
}

}


// `install` finds the flowscript interpreter and replaces the three script function handlers.
// When a check fails, it logs why and leaves the game unchanged.
void install()
{
    uint8_t* dispatcher = core::find_pattern(DISPATCHER_SIG);
    if (dispatcher == nullptr) {
        core::write_log("Could not find the flowscript interpreter (unsupported game version); "
                        "the map closes the vanilla way before travelling.");
        return;
    }

    const char* failure = nullptr;
    if (!point_entries(dispatcher, &failure)) {
        core::write_log("Fast travel: %s; the map closes the vanilla way before travelling.",
                        failure);
        return;
    }

    is_installed = true;
    core::write_log("Fast travel: the loading animation starts over the map (flowscript "
                    "interpreter at 0x%llX).", core::hex(dispatcher));
}


// `apply` switches the option on or off. The handlers stay installed, and `on_fade` checks the
// switch on each call.
void apply(bool is_on, bool should_log)
{
    is_enabled = is_on;
    if (!should_log || !is_installed) {
        return;
    }

    if (is_on) {
        core::write_log("Fast travel: the loading animation starts over the map.");
    } else {
        core::write_log("Fast travel: the map closes first (vanilla).");
    }
}


// `log_progress` logs the fast-travel counters when the number of checked FLD_LMAP_FADE calls has
// changed since the last log.
void log_progress()
{
    int skipped = skipped_count;
    int elsewhere = elsewhere_count;
    int checked = skipped + elsewhere;
    if (!is_installed || checked == logged_call_count) {
        return;
    }

    logged_call_count = checked;
    core::write_log("Fast travel: %d map closing fades skipped, %d kept for the crowd scene "
                    "change, %d map fade calls from other scripts (vanilla).", skipped,
                    deferred_count.load(), elsewhere);
}

}
