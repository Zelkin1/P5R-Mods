#include "log_file.h"

#include <windows.h>

#include <cstdio>
#include <string>

#include "mod_main.h"

namespace core {

namespace {

// `widen` converts a UTF-8 string to UTF-16 for the Windows wide-character file functions.
std::wstring widen(const std::string &text) {
    int length = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    std::wstring wide(length, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), length);

    // The length counts the terminating zero.
    wide.resize(length - 1);
    return wide;
}

}        // --------------------- END namespace ---------------------


// `openLogFile` creates or empties `file_name` in the mod folder and writes a header with `title`
// and the start time. A `limit` of 0 or less removes the line limit.
bool openLogFile(LogFile &Log, const char *file_name, const char *title, int limit) {
    std::lock_guard lock(Log.mutex);
    if (Log.file != nullptr) {
        return true;
    }

    // `fopen` would read the path in the ANSI code page, and the mod folder path could contain
    // other characters.
    std::string path = core::modDirectory() + "\\" + file_name;
    Log.file = _wfopen(widen(path).c_str(), L"w");
    if (Log.file == nullptr) {
        return false;
    }

    // Header line with the session start time.
    SYSTEMTIME Now;
    GetLocalTime(&Now);
    std::fprintf(Log.file, "%s, session started %04d-%02d-%02d %02d:%02d:%02d\n", title, Now.wYear,
                 Now.wMonth, Now.wDay, Now.wHour, Now.wMinute, Now.wSecond);
    std::fflush(Log.file);
    Log.max_lines = limit;
    return true;
}


// `writeLine` adds `line` with a time stamp and flushes it at once; otherwise, a game crash could
// lose the final lines. Past `max_lines` lines, it writes "(log full)" once.
void writeLine(LogFile &Log, const char *line) {
    std::lock_guard lock(Log.mutex);
    if (Log.file == nullptr) {
        return;
    }

    // `line_count` goes one past `max_lines` for the "(log full)" line, and stops there.
    bool is_capped = Log.max_lines > 0;
    if (is_capped && Log.line_count > Log.max_lines) {
        return;
    }

    Log.line_count++;
    if (is_capped && Log.line_count > Log.max_lines) {
        std::fputs("(log full)\n", Log.file);
    } else {
        SYSTEMTIME Now;
        GetLocalTime(&Now);
        std::fprintf(Log.file, "%02d:%02d:%02d.%03d %s\n", Now.wHour, Now.wMinute, Now.wSecond,
                     Now.wMilliseconds, line);
    }
    std::fflush(Log.file);
}


// `writeText` adds `text` as it is, without a time stamp, and outside the line limit.
void writeText(LogFile &Log, const char *text) {
    std::lock_guard lock(Log.mutex);
    if (Log.file == nullptr) {
        return;
    }

    std::fputs(text, Log.file);
    std::fflush(Log.file);
}

}        // --------------------- END namespace core ---------------------
