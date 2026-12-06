#include "log.h"

#include <cstdarg>
#include <cstdio>

#include "log_file.h"

namespace core {

namespace {

const int LINE_BUFFER_SIZE = 2048;        // longer `write_log` lines are cut
const int NO_LINE_LIMIT = 0;              // `LogFile::open` keeps every line with this cap

// The console writer comes from the C# shim (shim/Startup.cs) and adds the "[<mod id>] " prefix.
// Until `set_log_writer` runs, it is null, and lines go only to the mirror file.
void (*log_writer)(const char* line) = nullptr;
LogFile mirror_file;

}


// `set_log_writer` sets the function that sends each log line to the Reloaded console.
void set_log_writer(void (*write_line)(const char* line))
{
    log_writer = write_line;
}


// `mirror_log` opens a file in the mod folder that receives a copy of each later log
// line, with no line cap.
bool mirror_log(const char* file_name, const char* title)
{
    return mirror_file.open(file_name, title, NO_LINE_LIMIT);
}


// `write_log` formats a line in the printf style and logs it like `write_log_text`.
void write_log(const char* format, ...)
{
    char line[LINE_BUFFER_SIZE];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(line, sizeof line, format, arguments);
    va_end(arguments);
    write_log_text(line);
}


// `write_log_text` sends `text` to the console and to the mirror file, when each is set up.
void write_log_text(const char* text)
{
    if (log_writer != nullptr) {
        log_writer(text);
    }
    mirror_file.write_line(text);
}

}
