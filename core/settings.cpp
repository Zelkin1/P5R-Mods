#include "settings.h"

#include <cstdlib>
#include <cstring>

#include "log.h"

namespace core {

namespace {

// `isSpace` tells whether `character` is one of the four JSON white-space characters.
bool isSpace(char character) {
    bool is_space =
        character == ' ' || character == '\t' || character == '\r' || character == '\n';
    return is_space;
}


// `isScalarEnd` tells whether `character` ends an unquoted JSON value: a comma before the next
// property, the closing brace of the object, white space, or the end of the text.
bool isScalarEnd(char character) {
    bool is_end = character == ',' || character == '}' || character == '\0' || isSpace(character);
    return is_end;
}


// `skipSpaces` moves `cursor` past JSON white space.
void skipSpaces(const char *&cursor) {
    while (isSpace(*cursor)) {
        cursor++;
    }
}


// `readString` reads the quoted JSON string at `cursor` into `text`, without the quotes, and
// moves `cursor` past it. It fails when `cursor` is not on a quote or no quote closes the string.
bool readString(const char *&cursor, std::string &text) {
    if (*cursor != '"') {
        return false;
    }

    // The shim (shim/Startup.cs) writes strings only for property names and enum names, and
    // these hold no escape sequence. An escaped quote would end the string early.
    cursor++;
    text.clear();
    while (*cursor != '"') {
        if (*cursor == '\0') {
            return false;
        }

        text.push_back(*cursor);
        cursor++;
    }

    cursor++;
    return true;
}


// `readScalar` reads an unquoted JSON value at `cursor`, such as `true` or `42`, into `text`,
// and moves `cursor` past it. It returns false when the value is empty.
bool readScalar(const char *&cursor, std::string &text) {
    const char *start = cursor;
    while (!isScalarEnd(*cursor)) {
        cursor++;
    }

    text.assign(start, cursor - start);
    bool is_read = !text.empty();
    return is_read;
}


// `findValue` returns the text value of setting `name`, or null after logging that it is missing.
const std::string *findValue(const Settings &Config, const char *name) {
    for (const auto &[key, value] : Config.values) {
        if (key == name) {
            return &value;
        }
    }

    core::writeLog("Setting %s is missing; it counts as off or 0.", name);
    return nullptr;
}

}        // --------------------- END namespace ---------------------


// `parseSettings` stores each name and value from the `json` settings object as text. It reads
// only a flat object: the shim (shim/Startup.cs) writes booleans, integers and enum names.
bool parseSettings(Settings &Config, const char *json) {
    Config.values.clear();
    const char *cursor = json;
    bool is_valid = false;

    // Enter the object, then read `"name": value` pairs up to the closing brace. A missing comma
    // between pairs is accepted.
    skipSpaces(cursor);
    if (*cursor == '{') {
        cursor++;
        while (true) {
            skipSpaces(cursor);
            if (*cursor == '}') {
                is_valid = true;
                break;
            }

            std::string name;
            std::string value;
            if (!readString(cursor, name)) {
                break;
            }

            skipSpaces(cursor);
            if (*cursor != ':') {
                break;
            }
            cursor++;
            skipSpaces(cursor);

            bool is_read;
            if (*cursor == '"') {
                is_read = readString(cursor, value);
            } else {
                is_read = readScalar(cursor, value);
            }
            if (!is_read) {
                break;
            }
            Config.values.emplace_back(std::move(name), std::move(value));

            skipSpaces(cursor);
            if (*cursor == ',') {
                cursor++;
            }
        }
    }

    if (!is_valid) {
        core::writeLog("Could not read the settings passed by the mod loader.");
    }
    return is_valid;
}


// `getBool` returns true only when setting `name` is the JSON literal `true`.
bool getBool(const Settings &Config, const char *name) {
    const std::string *value = findValue(Config, name);
    bool is_true = value != nullptr && *value == "true";
    return is_true;
}


// `getInt` returns setting `name` as an integer, or 0 when it is missing or is not a number.
int getInt(const Settings &Config, const char *name) {
    const std::string *value = findValue(Config, name);
    int number = value != nullptr ? std::atoi(value->c_str()) : 0;
    return number;
}


// `getString` returns setting `name` as text, or an empty string when it is missing.
std::string getString(const Settings &Config, const char *name) {
    const std::string *value = findValue(Config, name);
    std::string text = value != nullptr ? *value : std::string();
    return text;
}

}        // --------------------- END namespace core ---------------------
