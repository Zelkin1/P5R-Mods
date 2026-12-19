# Structure of p5rpc.performancefix/src/

Each file diagram lists the entry points (exports, hooks, callbacks, public functions) at the
left edge, with the file variables that each reads or writes after a colon, and the same-file
functions that it calls as a tree. `-- name (file)` lists calls into other files, `(core)` the
shared code in `core/`, and `&name` a function passed by address. "installs or calls" names the
entry points that a function installs as hooks or calls. A helper shows its calls only at its
first place.

```
core/mod_main.cpp -- mod::start, mod::applySettings, mod::setSuspended --> mod.cpp   (from outside the folder)
mod.cpp -- loading::apply, loading::install, loading::logProgress --> loading.cpp
mod.cpp -- map_travel::apply, map_travel::install, map_travel::logProgress --> map_travel.cpp
mod.cpp -- uploads::apply, uploads::install, uploads::logProgress --> uploads.cpp
loading.cpp -- findPattern, callTarget, ripTarget, writeLog, hex, placeJumpNear, retargetCall --> core/
map_travel.cpp -- findPattern, ripTarget, writeLog, hex --> core/
mod.cpp -- mirrorLog, writeLog, getBool --> core/
uploads.cpp -- findPattern, writeLog, hex, writeCode, placeJumpNear --> core/
includes: game.h -> core/image.h
includes: loading.cpp -> core/image.h, core/log.h, core/memory.h, game.h, performance_fix.h
includes: map_travel.cpp -> core/image.h, core/log.h, core/memory.h, game.h, performance_fix.h
includes: mod.cpp -> core/log.h, core/mod_main.h, performance_fix.h
includes: uploads.cpp -> core/image.h, core/log.h, core/memory.h, game.h, performance_fix.h
```

## loading.cpp: smooth loading: sound banks, file-system waits, and short polls

```
executeFileMain: executeServer, IsEnabled, readThreadModel, FileWaitSteps, runFileStep
pollSleep: IsEnabled, CounterFrequency, LastPollEnd, WaitStart, PollTimer, ShortPolls
  |-- readCounter
  `-- waitOnTimer: no_timer
install: IsAnyInstalled
  |-- installSoundBanks: releaseAsync, release -- findPattern (core), writeLog (core), callTarget (core), hex (core)
  |   `-- redirectCall -- placeJumpNear (core), retargetCall (core)
  |-- installFileWaits: executeServer, readThreadModel, runFileStep -- findPattern (core), writeLog (core), ripTarget (core), hex (core), callTarget (core)
  |   `-- redirectCall
  |   (installs or calls executeFileMain)
  `-- installShortPolls: CounterFrequency -- findPattern (core), writeLog (core), hex (core)
      `-- redirectCall
      (installs or calls pollSleep)
apply: IsEnabled, IsAnyInstalled -- writeLog (core)
logProgress: AsyncReleases, FileWaitSteps, ShortPolls, LoggedReleases, LoggedSteps, LoggedPolls -- writeLog (core)
releaseSoundBank: IsEnabled, AsyncReleases, releaseAsync, release
```

## map_travel.cpp: skips the map closing fade on fast travel

```
readInstruction
install: CurrentScript, Orig, IsInstalled -- findPattern (core), writeLog (core), ripTarget (core), hex (core)
apply: IsEnabled, IsInstalled -- writeLog (core)
logProgress: SkippedCount, ElsewhereCount, IsInstalled, LoggedCallCount, DeferredCount -- writeLog (core)
```

## mod.cpp: reads the settings, installs the three fixes, and logs their progress

```
mod::start: UserSwitches, IsModSuspended -- mirrorLog (core), writeLog (core), loading::install (loading.cpp), uploads::install (uploads.cpp), map_travel::install (map_travel.cpp), map_travel::logProgress (map_travel.cpp), uploads::logProgress (uploads.cpp), loading::logProgress (loading.cpp)
  |-- readTimerResolutionMs
  |-- readSettings -- getBool (core)
  `-- applyAll -- uploads::apply (uploads.cpp), loading::apply (loading.cpp), map_travel::apply (map_travel.cpp)
      `-- applyTimer
mod::applySettings: UserSwitches, IsModSuspended
  |-- readSettings
  `-- applyAll
mod::setSuspended: IsModSuspended, UserSwitches
  `-- applyAll
```

## uploads.cpp: trims the constant-buffer uploads and routes small ones to small buffers

```
install: InstalledPatches -- writeLog (core), findPattern (core)
  |-- checkDriver -- writeLog (core)
  |   `-- runDriverChecks -- writeLog (core)
  |       |-- isOwnContext1 -- writeLog (core)
  |       |-- createTestBuffer
  |       `-- checkPartialUpdate -- writeLog (core)
  |           `-- checkReadBack -- writeLog (core)
  |-- patchUploader -- writeLog (core), hex (core)
  |   |-- ensureJumps -- placeJumpNear (core), writeLog (core)
  |   `-- patchCall -- writeCode (core)
  `-- patchLoopUploader -- writeLog (core), hex (core)
      |-- ensureJumps
      `-- patchCall
apply: IsTrimEnabled, InstalledPatches, IsSmallEnabled -- writeLog (core)
logProgress: CreatedCount, InstalledPatches, LoggedCreatedCount, FailedCount, RegisteredCount, SmallUploadCount, OtherUploadCount -- writeLog (core)
uploadSmall: IsSmallEnabled, SmallUploadCount, OtherUploadCount
  |-- getSmallBuffer: failed_buffer
  |   |-- findOrAddEntry: BufferMap, RegisteredCount
  |   |-- findSizeClass
  |   `-- createSmallBuffer: CreationMutex, CreatedCount, FailedCount, failed_buffer
  `-- uploadTrimmed: IsTrimEnabled
```
