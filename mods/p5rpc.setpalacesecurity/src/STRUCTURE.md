# Structure of p5rpc.setpalacesecurity/src/

Each file diagram lists the entry points (exports, hooks, callbacks, public functions) at the
left edge, with the file variables that each reads or writes after a colon, and the same-file
functions that it calls as a tree. `-- name (file)` lists calls into other files, `(core)` the
shared code in `core/`, and `&name` a function passed by address. "installs or calls" names the
entry points that a function installs as hooks or calls. A helper shows its calls only at its
first place.

```
core/mod_main.cpp -- mod::start, mod::applySettings, mod::setSuspended --> security_level.cpp   (from outside the folder)
security_level.cpp -- setHooksEnabled, createHook, findPattern, readAt, bytesMatch, readI32, ripTarget, callTarget, imageAddress, writeLog, hex, writeLine, openLogFile, getInt, getBool --> core/
includes: game.h -> core/image.h
includes: security_level.cpp -> core/hook.h, core/image.h, core/log.h, core/log_file.h, core/mod_main.h, game.h
```

## security_level.cpp: holds the Palace security level and its meter at the chosen value

```
onSetAlert: IsLevelFixed, Orig, ChosenLevel, Resolved, IsHoldLogged -- writeLog (core)
  |-- isInPalace
  |   `-- readFieldMajor -- readAt (core)
  |-- setCounts -- writeLog (core)
  |-- syncMeter
  `-- trace: IsTraceOn, Resolved, EventLog -- writeLog (core), writeLine (core)
      |-- formatAlpha
      `-- readFieldMajor
onSetCount: IsLevelFixed, Orig, Resolved, ChosenLevel, IsHoldLogged -- writeLog (core)
  |-- isInPalace
  |-- setCounts
  |-- syncMeter
  `-- trace
onRefreshAlertHud: IsLevelFixed, Orig, Resolved, ChosenLevel, IsHoldLogged
  |-- isInPalace
  |-- setCounts
  |-- syncMeter
  `-- trace
onActivateMeter: IsLevelFixed, Orig, Resolved, ChosenLevel, IsHoldLogged
  |-- isInPalace
  |-- syncMeter
  |-- setCounts
  `-- trace
onShowMeter: IsLevelFixed, Orig, Resolved, ChosenLevel, IsHoldLogged
  |-- isInPalace
  |-- setCounts
  |-- syncMeter
  `-- trace
mod::start: Resolved, Orig -- findPattern (core), writeLog (core)
  |-- isSetterAsExpected -- bytesMatch (core)
  |-- readGameAccess -- readI32 (core), ripTarget (core), callTarget (core), imageAddress (core), writeLog (core)
  `-- installHooks -- hex (core), createHook (core), setHooksEnabled (core), writeLog (core)
      `-- hookOptional -- writeLog (core), createHook (core), hex (core)
      (installs or calls onSetAlert, onSetCount, onRefreshAlertHud, onActivateMeter, onShowMeter)
  (installs or calls mod::applySettings)
mod::applySettings: ChosenLevel, IsLevelFixed, IsEventLogTried, EventLog, IsTraceOn -- getInt (core), getBool (core), writeLog (core), openLogFile (core)
mod::setSuspended -- setHooksEnabled (core)
```
