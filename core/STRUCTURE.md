# Structure of core/

Each file diagram lists the entry points (exports and public functions) at the left edge, with
the file variables that each reads or writes after a colon, and the same-file functions that it
calls as a tree. `-- name (file)` lists calls into other files. The inline functions of the
headers (`createHook`, `imageAddress`, `readAt`, `readI32`, `callTarget`, `ripTarget`,
`bytesMatch`, `hex`) are left out.

```
shim/Startup.cs -- mod_start, mod_apply_settings, mod_set_suspended --> mod_main.cpp   (from outside the folder)
mods/*/src -- startHooks, createHookUntyped, enableHook, setHooksEnabled --> hook.cpp   (from outside the folder)
mods/*/src -- findPattern, gameImage --> image.cpp   (from outside the folder)
mods/*/src -- mirrorLog, writeLog --> log.cpp   (from outside the folder)
mods/*/src -- openLogFile, writeLine, writeText --> log_file.cpp   (from outside the folder)
mods/*/src -- writeCode, exchangePointer, placeJumpNear, retargetCall --> memory.cpp   (from outside the folder)
mods/*/src -- getBool, getInt, getString --> settings.cpp   (from outside the folder)
mod_main.cpp -- mod::start, mod::applySettings, mod::setSuspended --> mods/*/src
mod_main.cpp -- startHooks --> hook.cpp
mod_main.cpp -- setLogWriter, writeLog --> log.cpp
mod_main.cpp -- parseSettings --> settings.cpp
hook.cpp -- writeLog --> log.cpp
log.cpp -- openLogFile, writeLine --> log_file.cpp
log_file.cpp -- modDirectory --> mod_main.cpp
settings.cpp -- writeLog --> log.cpp
includes: hook.cpp -> hook.h, log.h
includes: image.cpp -> image.h
includes: log.cpp -> log.h, log_file.h
includes: log_file.cpp -> log_file.h, mod_main.h
includes: memory.cpp -> memory.h
includes: mod_main.cpp -> mod_main.h, hook.h, log.h
includes: mod_main.h -> settings.h
includes: settings.cpp -> settings.h, log.h
```

## hook.cpp: function hooks through MinHook

```
startHooks -- writeLog (log.cpp)
createHookUntyped -- writeLog (log.cpp)
enableHook -- writeLog (log.cpp)
setHooksEnabled
```

## image.cpp: signature search in the game image

```
gameImage: SearchedImage
  `-- setGameImage: SearchedImage
setGameImage: SearchedImage
findPattern
  |-- gameImage
  |-- parsePattern
  |-- findLongestFixedRun
  `-- matchesAt
```

## log.cpp: the mod log, sent to the console and to the mirror file

```
setLogWriter: consoleWriter
mirrorLog: MirrorFile -- openLogFile (log_file.cpp)
writeLog
  `-- writeLogText
writeLogText: consoleWriter, MirrorFile -- writeLine (log_file.cpp)
```

## log_file.cpp: a text log file in the mod folder

```
openLogFile -- modDirectory (mod_main.cpp)
  `-- widen
writeLine
writeText
```

## memory.cpp: patches to game code and executable memory near game code

```
writeCode
exchangePointer
placeJumpNear
  `-- allocateNear: NearBlock, NearBlockUsed
      |-- isWithinReach
      |   `-- computeDistance
      `-- allocateBlockNear
          `-- tryAllocateIn
              `-- isWithinReach
retargetCall
  `-- writeCode
```

## mod_main.cpp: the exports that the C# shim calls

```
mod_start: EntryMutex, Directory, IsStarted -- setLogWriter (log.cpp), parseSettings (settings.cpp), startHooks (hook.cpp), mod::start (mods/*/src)
mod_apply_settings: EntryMutex, IsStarted -- parseSettings (settings.cpp), writeLog (log.cpp), mod::applySettings (mods/*/src)
mod_set_suspended: EntryMutex, IsStarted -- mod::setSuspended (mods/*/src)
modDirectory: Directory
```

## settings.cpp: the flat JSON settings object

```
parseSettings -- writeLog (log.cpp)
  |-- skipSpaces
  |   `-- isSpace
  |-- readString
  `-- readScalar
      `-- isScalarEnd
          `-- isSpace
getBool
  `-- findValue -- writeLog (log.cpp)
getInt
  `-- findValue
getString
  `-- findValue
```
