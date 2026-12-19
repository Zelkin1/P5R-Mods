#pragma once

#include <string>
#include <utility>
#include <vector>

namespace core {

// Mod settings from the C# shim: the names and value texts of a flat JSON object, in its order.
struct Settings {
    std::vector<std::pair<std::string, std::string>> values;
};

// `parseSettings` replaces `Config` with the flat JSON object `json`, whose strings hold no escape
// sequence. It logs and returns false on a syntax error, with the values read before it stored.
[[nodiscard]] bool parseSettings(Settings &Config, const char *json);

// `getBool` returns true only when the value is the JSON literal `true`. Each getter logs a
// missing name, and then returns false, 0, or an empty string.
bool getBool(const Settings &Config, const char *name);

// `getInt` returns the value read as a decimal integer, or 0 when it does not start with a number.
int getInt(const Settings &Config, const char *name);

// `getString` returns the string value without its quotes, or the raw text of another value.
std::string getString(const Settings &Config, const char *name);

}
