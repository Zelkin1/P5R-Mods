#pragma once

#include <cstdio>
#include <mutex>

namespace core {

// `LogFile` writes a text log in the mod folder. Its functions can be called from any thread, and
// each write is flushed at once. Writes before `open` succeeds are dropped. The file stays open
// until the process ends.
class LogFile {
public:
    // `open` creates `file_name` in the mod folder, replacing any older file, and writes `title`
    // and the session start time as its first line. With `max_lines` above 0, `write_line` stops
    // after that many lines and writes "(log full)" once; 0 means no limit. It returns false when
    // the file cannot be created, and true without changes when the file is already open.
    bool open(const char* file_name, const char* title, int max_lines);

    // `write_line` writes `line` after a time stamp, followed by a line break.
    void write_line(const char* line);

    // `write_text` writes `text` as it is, without a time stamp or line break, and does not count
    // toward `max_lines`.
    void write_text(const char* text);

private:
    std::mutex mutex_;
    FILE* file_ = nullptr;
    int max_lines_ = 0;
    int line_count_ = 0;
};

}
