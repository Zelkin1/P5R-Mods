#pragma once

#include <string>

// The three fixes of the mod. Each has an `install` function that finds and patches the game code
// once at start-up, an `apply` function that switches the fix on or off at any time, and a
// `log_progress` function that the progress log thread calls to log new counts. With
// `should_log`, `apply` logs the new state when the fix is installed. Failures are logged, and
// the game then keeps its vanilla behavior for that fix.

// Constant-buffer uploads (uploads.cpp): uploads only the filled part of the game's constant
// buffers, and sends small uploads to small companion buffers.
namespace uploads {

// `check_driver` tests on a separate Direct3D 11 device that the driver handles partial
// constant-buffer updates, and stores the result in `message` for the log. Install the patches
// only when it returns true.
bool check_driver(std::string* message);

void install();

// `is_trim_on` switches the trimmed uploads, and `is_small_on` the small companion buffers.
void apply(bool is_trim_on, bool is_small_on, bool should_log);

void log_progress();

}

// Smooth loading (loading.cpp): releases sound banks without waiting, runs CRI's file-system step
// during the game's file waits, and shortens the 1 ms polls of CRI FS's request wait.
namespace loading {

void install();
void apply(bool is_on, bool should_log);
void log_progress();

}

// Direct fast travel (map_travel.cpp): skips the map closing fade on fast travel. The loading
// animation then starts over the map.
namespace map_travel {

void install();
void apply(bool is_on, bool should_log);
void log_progress();

}
