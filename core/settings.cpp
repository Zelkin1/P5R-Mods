#include "settings.h"

#include <cstdlib>
#include <cstring>

#include "log.h"

namespace core {

namespace {

// `is_space` tells whether `character` is one of the four JSON white-space characters.
bool is_space(char character)
{
    return character == ' ' || character == '\t' || character == '\r' || character == '\n';
}


// `is_scalar_end` tells whether `character` ends an unquoted JSON value: a comma before the next
// property, the closing brace of the object, white space, or the end of the text.
bool is_scalar_end(char character)
{
    return character == ',' || character == '}' || character == '\0' || is_space(character);
}


// `skip_spaces` moves `cursor` past JSON white space.
void skip_spaces(const char** cursor)
{
    while (is_space(**cursor)) {
        (*cursor)++;
    }
}


// `read_string` reads the quoted JSON string at `cursor` into `text`, without the quotes, and
// moves `cursor` past it. It returns false when `cursor` is not on a quote or the string has
// no closing quote.
bool read_string(const char** cursor, std::string* text)
{
    if (**cursor != '"') {
        return false;
    }

    // The shim (shim/Startup.cs) writes strings only for property names and enum names, and
    // these hold no escape sequence. An escaped quote would end the string early.
    (*cursor)++;
    text->clear();
    while (**cursor != '"') {
        if (**cursor == '\0') {
            return false;
        }

        text->push_back(**cursor);
        (*cursor)++;
    }

    (*cursor)++;
    return true;
}


// `read_scalar` reads an unquoted JSON value at `cursor`, such as `true` or `42`, into `text`,
// and moves `cursor` past it. It returns false when the value is empty.
bool read_scalar(const char** cursor, std::string* text)
{
    const char* start = *cursor;
    while (!is_scalar_end(**cursor)) {
        (*cursor)++;
    }

    text->assign(start, *cursor - start);
    return !text->empty();
}

}


// `Settings::parse` stores each name and value from the `json` settings object as text, and
// returns false on a syntax error. It reads only a flat object: the shim (shim/Startup.cs)
// writes the mod config this way, with booleans, integers and enum names.
bool Settings::parse(const char* json)
{
    values_.clear();
    const char* cursor = json;

    // Enter the object.
    skip_spaces(&cursor);
    if (*cursor != '{') {
        return false;
    }
    cursor++;

    // Read `"name": value` pairs up to the closing brace. A missing comma between pairs is
    // accepted.
    while (true) {
        skip_spaces(&cursor);
        if (*cursor == '}') {
            return true;
        }

        std::string name;
        std::string value;
        if (!read_string(&cursor, &name)) {
            return false;
        }

        skip_spaces(&cursor);
        if (*cursor != ':') {
            return false;
        }
        cursor++;
        skip_spaces(&cursor);

        bool is_read;
        if (*cursor == '"') {
            is_read = read_string(&cursor, &value);
        } else {
            is_read = read_scalar(&cursor, &value);
        }
        if (!is_read) {
            return false;
        }
        values_.emplace_back(std::move(name), std::move(value));

        skip_spaces(&cursor);
        if (*cursor == ',') {
            cursor++;
        }
    }
}


// `Settings::find` returns the text value of setting `name`, or null when the setting is
// missing. It logs each missing setting; the getters then return off, 0, or an empty string.
const std::string* Settings::find(const char* name) const
{
    for (const auto& [key, value] : values_) {
        if (key == name) {
            return &value;
        }
    }

    write_log("Setting %s is missing; it counts as off or 0.", name);
    return nullptr;
}


// `Settings::get_bool` returns true only when setting `name` is the JSON literal `true`.
bool Settings::get_bool(const char* name) const
{
    const std::string* value = find(name);
    return value != nullptr && *value == "true";
}


// `Settings::get_int` returns setting `name` as an integer, or 0 when it is missing or is not
// a number.
int Settings::get_int(const char* name) const
{
    const std::string* value = find(name);
    return value != nullptr ? std::atoi(value->c_str()) : 0;
}


// `Settings::get_string` returns setting `name` as text, or an empty string when it is missing.
std::string Settings::get_string(const char* name) const
{
    const std::string* value = find(name);
    return value != nullptr ? *value : std::string();
}

}
