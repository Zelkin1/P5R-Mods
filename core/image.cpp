#include "image.h"

#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <vector>

namespace core {

namespace {

// A parsed signature: the value of each pattern byte, and whether it is fixed (not a wildcard).
struct Pattern {
    std::vector<uint8_t> bytes;
    std::vector<bool> is_fixed;
};

// The searched image is empty until `gameImage` or `setGameImage` fills it.
constinit Image SearchedImage = {
    .base = nullptr,
    .size = 0,
};


// `parsePattern` turns a signature such as "48 8B ?? 05" into bytes and a fixed-byte mask.
// Each byte is two hex digits or "??", and spaces between them are skipped.
Pattern parsePattern(const char *text) {
    Pattern Parsed;
    for (const char *cursor = text; *cursor != '\0';) {
        if (*cursor == ' ') {
            cursor++;
            continue;
        }

        bool is_wildcard = cursor[0] == '?';
        uint8_t value = is_wildcard ? 0 : static_cast<uint8_t>(std::strtoul(cursor, nullptr, 16));
        Parsed.bytes.push_back(value);
        Parsed.is_fixed.push_back(!is_wildcard);
        cursor += 2;        // two characters per byte, both for hex digits and for "??"
    }
    return Parsed;
}


// A range of pattern bytes, given by the index of its first byte and its byte count.
struct Run {
    size_t start;
    size_t length;
};


// `findLongestFixedRun` returns the longest range of pattern bytes without a wildcard.
// When two ranges have the same length, it keeps the first one.
Run findLongestFixedRun(const Pattern &Parsed) {
    Run Longest = {
        .start = 0,
        .length = 0,
    };
    size_t pattern_length = Parsed.bytes.size();

    // Each pass measures the fixed bytes from `start` and then skips the wildcard that ends them.
    for (size_t start = 0; start < pattern_length;) {
        size_t end = start;
        while (end < pattern_length && Parsed.is_fixed[end]) {
            end++;
        }
        if (end - start > Longest.length) {
            Longest.start = start;
            Longest.length = end - start;
        }
        start = end + 1;
    }
    return Longest;
}


// `matchesAt` checks that each fixed pattern byte equals the byte at the same offset from
// `candidate`. The caller makes sure that the whole pattern length lies inside the image.
bool matchesAt(const Pattern &Parsed, const uint8_t *candidate) {
    for (size_t index = 0; index < Parsed.bytes.size(); index++) {
        if (Parsed.is_fixed[index] && candidate[index] != Parsed.bytes[index]) {
            return false;
        }
    }
    return true;
}

}        // --------------------- END namespace ---------------------


// `gameImage` returns the searched image. On first use, it reads the image of the main module
// (P5R.exe) unless `setGameImage` has already set one.
const Image &gameImage() {
    if (SearchedImage.base == nullptr) {
        setGameImage(reinterpret_cast<uint8_t *>(GetModuleHandleW(nullptr)));
    }
    return SearchedImage;
}


// `setGameImage` reads the mapped image size from the PE headers of the module at `base`.
// The DOS header field `e_lfanew` holds the offset from `base` to the NT headers.
void setGameImage(uint8_t *base) {
    auto *DosHeader = reinterpret_cast<IMAGE_DOS_HEADER *>(base);
    auto *NtHeaders = reinterpret_cast<IMAGE_NT_HEADERS64 *>(base + DosHeader->e_lfanew);
    SearchedImage.base = base;
    SearchedImage.size = NtHeaders->OptionalHeader.SizeOfImage;
}


// `findPattern` returns the first match of the signature `text` in the game image, or null.
// A Boyer-Moore-Horspool search finds its longest fixed-byte run, then compares the rest there.
uint8_t *findPattern(const char *text) {
    // The search covers the whole image, not only .text: some game code sits in the Denuvo
    // sections.
    const Image &Searched = gameImage();
    Pattern Parsed = parsePattern(text);
    Run Longest = findLongestFixedRun(Parsed);
    size_t bytes_after_run = Parsed.bytes.size() - Longest.start - Longest.length;

    // The run search skips `Longest.start` bytes at the start and `bytes_after_run` at the end,
    // so that a pattern matched near either end of the image stays inside it.
    const uint8_t *run_bytes = &Parsed.bytes[Longest.start];
    std::boyer_moore_horspool_searcher searcher(run_bytes, run_bytes + Longest.length);
    const uint8_t *cursor = Searched.base + Longest.start;
    const uint8_t *search_end = Searched.base + Searched.size - bytes_after_run;

    // When the bytes around a run match differ from the pattern, the search resumes one byte
    // after that match.
    while (cursor < search_end) {
        cursor = std::search(cursor, search_end, searcher);
        if (cursor == search_end) {
            return nullptr;
        }

        const uint8_t *candidate = cursor - Longest.start;
        if (matchesAt(Parsed, candidate)) {
            return const_cast<uint8_t *>(candidate);
        }
        cursor++;
    }
    return nullptr;
}

}        // --------------------- END namespace core ---------------------
