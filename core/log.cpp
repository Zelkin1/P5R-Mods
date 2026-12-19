#include "log.h"

#include <cstdarg>
#include <cstdio>

#include "log_file.h"

namespace core {

namespace {

constexpr int line_buffer_size = 2048;        // longer `writeLog` lines are cut
constexpr int no_line_limit = 0;              // `openLogFile` keeps every line with this limit

core::LogFile MirrorFile;        // gets a copy of each line once `mirrorLog` opens it

// Writer to the console, from the C# shim (adds "[<mod id>] "); null until `setLogWriter`.
constinit void (*consoleWriter)(const char *line) = nullptr;

}        // --------------------- END namespace ---------------------


// `setLogWriter` sets the function that sends each log line to the Reloaded console.
void setLogWriter(void (*writer)(const char *line)) {
    consoleWriter = writer;
}


// `mirrorLog` opens a file in the mod folder that receives a copy of each later log
// line, with no line limit.
bool mirrorLog(const char *file_name, const char *title) {
    bool is_open = core::openLogFile(MirrorFile, file_name, title, no_line_limit);
    return is_open;
}


// `writeLog` formats a line in the printf style and logs it like `writeLogText`.
void writeLog(const char *format, ...) {
    char line[line_buffer_size];
    va_list arguments;
    va_start(arguments, format);
    std::vsnprintf(line, sizeof line, format, arguments);
    va_end(arguments);
    writeLogText(line);
}


// `writeLogText` sends `text` to the console and to the mirror file, when each is set up.
void writeLogText(const char *text) {
    if (consoleWriter != nullptr) {
        consoleWriter(text);
    }
    core::writeLine(MirrorFile, text);
}

}        // --------------------- END namespace core ---------------------
