#pragma once

#include <cstdint>

// The mod log goes to the mod loader's console and, once `mirrorLog` has been called,
// also to a text file in the mod folder.

namespace core {

// `setLogWriter` sets the function that prints a line to the mod loader's console. With a null
// pointer, lines go only to the mirror file.
void setLogWriter(void (*writer)(const char *line));

// `mirrorLog` creates `file_name` in the mod folder, replacing an older file, and copies each
// later log line there, after a `title` line; it returns false when the file cannot be created.
bool mirrorLog(const char *file_name, const char *title);

// `writeLog` formats one log line like `printf`. Lines longer than 2047 characters are cut.
void writeLog(const char *format, ...) __attribute__((format(printf, 1, 2)));

// `writeLogText` writes `text` as one log line, without formatting.
void writeLogText(const char *text);


// `hex` converts an address to the integer type that the `%llX` format expects.
inline unsigned long long hex(const void *address) {
    return reinterpret_cast<uintptr_t>(address);
}

}
