# Structure of p5rpc.quietregen/src/

Each file diagram lists the entry points (exports, hooks, callbacks, public functions) at the
left edge, with the file variables that each reads or writes after a colon, and the same-file
functions that it calls as a tree. `-- name (file)` lists calls into other files, `(core)` the
shared code in `core/`, and `&name` a function passed by address. "installs or calls" names the
entry points that a function installs as hooks or calls. A helper shows its calls only at its
first place.

```
core/mod_main.cpp -- mod::start, mod::applySettings, mod::setSuspended --> quiet_regen.cpp   (from outside the folder)
quiet_regen.cpp -- findPattern, writeLog, hex, getBool --> core/
includes: quiet_regen.cpp -> core/image.h, core/log.h, core/mod_main.h, game.h
```

## quiet_regen.cpp: patches out the turn-start recovery sounds

```
mod::start: IsSilenceOn, Patches -- getBool (core), findPattern (core), writeLog (core), hex (core)
  |-- createPatch
  |   `-- computeBlockOffset
  `-- writeAtomically
      |-- findBlockStart
      `-- computeBlockOffset
mod::applySettings: IsSilenceOn, IsSuspended, Patches -- getBool (core)
  `-- setAllPatches -- writeLog (core), hex (core)
      `-- setPatch
          `-- writeAtomically
mod::setSuspended: IsSuspended, IsSilenceOn, Patches
  `-- setAllPatches
```
