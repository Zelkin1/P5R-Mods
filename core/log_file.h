#pragma once

#include <cstdio>
#include <mutex>

namespace core {

// A text log in the mod folder. Its functions can run on any thread, and each write is flushed.
struct LogFile {
    std::mutex mutex;            // guards the fields below
    FILE *file = nullptr;        // open from a successful `openLogFile` until the process ends
    int max_lines = 0;           // line limit of `writeLine`; 0 means no limit
    int line_count = 0;          // lines counted by `writeLine`, at most `max_lines` + 1
};

// `openLogFile` creates `file_name` in the mod folder, with `title` and the start time as its
// first line. It returns true without changes when the file is already open.
[[nodiscard]] bool openLogFile(LogFile &Log, const char *file_name, const char *title, int limit);

// `writeLine` writes `line` after a time stamp, and "(log full)" once past the line limit.
// Before `openLogFile` succeeds, it does nothing.
void writeLine(LogFile &Log, const char *line);

// `writeText` writes `text` as it is, outside the line limit. Before `openLogFile` succeeds, it
// does nothing.
void writeText(LogFile &Log, const char *text);

}
