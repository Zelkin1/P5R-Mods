#include "log_file.h"

#include <windows.h>

#include <string>

#include "mod_main.h"

namespace core {

namespace {

// `widen` converts a UTF-8 string to UTF-16 for the Windows wide-character file functions.
std::wstring widen(const std::string& text)
{
    int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    std::wstring wide(length, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), length);

    // The length counts the terminating zero.
    wide.resize(length - 1);
    return wide;
}

}


// `LogFile::open` creates or empties `file_name` in the mod folder and writes a header with
// `title` and the start time. With the file already open, it changes nothing and returns true.
// A `max_lines` of 0 or less removes the line limit.
bool LogFile::open(const char* file_name, const char* title, int max_lines)
{
    std::lock_guard lock(mutex_);
    if (file_ != nullptr) {
        return true;
    }

    // `fopen` would read the path in the ANSI code page, and the mod folder path could contain
    // other characters.
    std::string path = mod_directory() + "\\" + file_name;
    file_ = _wfopen(widen(path).c_str(), L"w");
    if (file_ == nullptr) {
        return false;
    }

    // Header line with the session start time.
    SYSTEMTIME now;
    GetLocalTime(&now);
    fprintf(file_, "%s, session started %04d-%02d-%02d %02d:%02d:%02d\n", title, now.wYear,
            now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
    fflush(file_);
    max_lines_ = max_lines;
    return true;
}


// `LogFile::write_line` adds `line` with a time stamp and flushes it at once; otherwise, a game
// crash could lose the last lines. Past `max_lines_` lines, it writes "(log full)" once.
void LogFile::write_line(const char* line)
{
    std::lock_guard lock(mutex_);
    if (file_ == nullptr) {
        return;
    }

    // `line_count_` goes one past `max_lines_` for the "(log full)" line, and stops there.
    bool is_capped = max_lines_ > 0;
    if (is_capped && line_count_ > max_lines_) {
        return;
    }

    line_count_++;
    if (is_capped && line_count_ > max_lines_) {
        fputs("(log full)\n", file_);
    } else {
        SYSTEMTIME now;
        GetLocalTime(&now);
        fprintf(file_, "%02d:%02d:%02d.%03d %s\n", now.wHour, now.wMinute, now.wSecond,
                now.wMilliseconds, line);
    }
    fflush(file_);
}


// `LogFile::write_text` adds `text` as it is, without a time stamp, and outside the line limit.
void LogFile::write_text(const char* text)
{
    std::lock_guard lock(mutex_);
    if (file_ == nullptr) {
        return;
    }

    fputs(text, file_);
    fflush(file_);
}

}
