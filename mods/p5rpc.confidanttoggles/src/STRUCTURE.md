# Structure of p5rpc.confidanttoggles/src/

Each file diagram lists the entry points (exports, hooks, callbacks, public functions) at the
left edge, with the file variables that each reads or writes after a colon, and the same-file
functions that it calls as a tree. `-- name (file)` lists calls into other files, `(core)` the
shared code in `core/`, and `&name` a function passed by address. "installs or calls" names the
entry points that a function installs as hooks or calls. A helper shows its calls only at its
first place.

```
core/mod_main.cpp -- mod::start, mod::applySettings, mod::setSuspended --> confidant_toggles.cpp   (from outside the folder)
confidant_toggles.cpp -- enableHook, setHooksEnabled, createHook, findPattern, writeLog, hex, writeCode, getBool --> core/
includes: confidant_toggles.cpp -> core/hook.h, core/image.h, core/log.h, core/memory.h, core/mod_main.h, game.h, switches.h
```

## confidant_toggles.cpp: turns confidant abilities, Showtimes, and the Futaba takeover off

```
onCmmCheckEnableFunc: DisabledAbilities, Orig
onGetShowtimeIndex: Orig, DisabledShowtimes
mod::start: FutabaTakeoverImmediate, Orig -- findPattern (core), writeLog (core), hex (core)
  `-- hookCheck -- findPattern (core), writeLog (core), createHook (core), enableHook (core), hex (core)
  (installs or calls mod::applySettings, onCmmCheckEnableFunc, onGetShowtimeIndex)
mod::applySettings: DisabledAbilities, DisabledShowtimes, IsTakeoverOn, FutabaTakeoverImmediate, IsSuspended -- getBool (core), writeLog (core)
  `-- setFutabaTakeover -- writeCode (core)
mod::setSuspended: IsSuspended, FutabaTakeoverImmediate, IsTakeoverOn -- setHooksEnabled (core)
  `-- setFutabaTakeover
```
