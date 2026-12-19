# Structure of p5rpc.noambushadvantage/src/

Each file diagram lists the entry points (exports, hooks, callbacks, public functions) at the
left edge, with the file variables that each reads or writes after a colon, and the same-file
functions that it calls as a tree. `-- name (file)` lists calls into other files, `(core)` the
shared code in `core/`, and `&name` a function passed by address. "installs or calls" names the
entry points that a function installs as hooks or calls. A helper shows its calls only at its
first place.

```
core/mod_main.cpp -- mod::start, mod::applySettings, mod::setSuspended --> mod.cpp   (from outside the folder)
mod.cpp -- setHooksEnabled, createHook, findPattern, bytesMatch, writeLog, hex, getBool --> core/
includes: game.h -> core/image.h
includes: mod.cpp -> core/hook.h, core/image.h, core/log.h, core/mod_main.h, game.h
```

## mod.cpp: removes the first-turn advantage of a player ambush

```
onSetupBattle: IsAdvantageRemoved, Orig -- writeLog (core)
mod::start: Orig -- findPattern (core), bytesMatch (core), writeLog (core), createHook (core), setHooksEnabled (core), hex (core)
  (installs or calls mod::applySettings, onSetupBattle)
mod::applySettings: IsAdvantageRemoved -- getBool (core), writeLog (core)
mod::setSuspended -- setHooksEnabled (core)
```
