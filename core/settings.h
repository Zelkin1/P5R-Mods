#pragma once

#include <string>
#include <utility>
#include <vector>

namespace core {

// Mod settings that the C# shim passes as a flat JSON object of names and values.
// The getters log each missing name and then return false, 0, or an empty string.
class Settings {
public:
    // Replaces the stored settings with the ones in `json`. It returns false when the text is
    // not a flat object; values read before the error stay stored. Strings must hold no escape
    // sequences, and nested objects or arrays are not supported.
    bool parse(const char* json);

    // Returns true only when the value is the JSON literal `true`.
    bool get_bool(const char* name) const;

    // Returns the value read as a decimal integer, or 0 when it does not start with a number.
    int get_int(const char* name) const;

    // Returns the string value without its quotes, or the raw text of another value.
    std::string get_string(const char* name) const;

private:
    // Returns the value stored for `name`, or null after logging that it is missing.
    const std::string* find(const char* name) const;

    // Pairs of setting name and value text, in the order of the JSON object.
    std::vector<std::pair<std::string, std::string>> values_;
};

}
