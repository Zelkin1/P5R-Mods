#pragma once

#include <cstdint>

// The mod log goes to the mod loader's console and, once `mirror_log` has been called,
// also to a text file in the mod folder.

namespace core {

// `set_log_writer` sets the function that prints a line to the mod loader's console. With a null
// pointer, lines go only to the mirror file.
void set_log_writer(void (*write_line)(const char* line));

// `mirror_log` creates `file_name` in the mod folder, replacing any older file, and writes
// `title` and the session start time as its first line. Each later log line is also written
// there, with a time stamp. It returns false when the file cannot be created, and true when the
// mirror is already open.
bool mirror_log(const char* file_name, const char* title);

// `write_log` formats one log line like `printf`. Lines longer than 2047 characters are cut.
void write_log(const char* format, ...) __attribute__((format(printf, 1, 2)));

// `write_log_text` writes `text` as one log line, without formatting.
void write_log_text(const char* text);


// `hex` converts an address to the integer type that the `%llX` format expects.
inline unsigned long long hex(const void* address)
{
    return reinterpret_cast<uintptr_t>(address);
}

}
