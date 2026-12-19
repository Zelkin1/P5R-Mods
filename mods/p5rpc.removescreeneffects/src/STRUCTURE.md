# Structure of p5rpc.removescreeneffects/src/

Each file diagram lists the entry points (exports, hooks, callbacks, public functions) at the
left edge, with the file variables that each reads or writes after a colon, and the same-file
functions that it calls as a tree. `-- name (file)` lists calls into other files, `(core)` the
shared code in `core/`, and `&name` a function passed by address. "installs or calls" names the
entry points that a function installs as hooks or calls. A helper shows its calls only at its
first place.

```
core/mod_main.cpp -- mod::start, mod::applySettings, mod::setSuspended --> mod.cpp   (from outside the folder)
mod.cpp -- blur::install, blur::setRemoved --> blur.cpp
mod.cpp -- filters::installLowSecurityEffect, filters::setLowSecurityEffectRemoved --> filters.cpp
blur.cpp -- enableHook, createHook, findPattern, callTarget, writeLog, hex --> core/
filters.cpp -- enableHook, createHook, findPattern, bytesMatch, readI32, imageAddress, callTarget, ripTarget, readAt, writeLog, hex, exchangePointer --> core/
mod.cpp -- setHooksEnabled, writeLog, getBool --> core/
includes: blur.cpp -> core/hook.h, core/image.h, core/log.h, game.h, screen_filters.h
includes: filters.cpp -> core/hook.h, core/image.h, core/log.h, core/memory.h, game.h, screen_filters.h
includes: mod.cpp -> core/hook.h, core/log.h, core/mod_main.h, screen_filters.h
```

## blur.cpp: drops the sprint, camera-turn, and leap radial blurs

```
onCameraSpeedEffect: RunningSource, Orig
onDashFilterUpdate: RunningSource, Orig
onSubmitRadialBlur: RunningSource, IsSprintBlurRemoved, DroppedSprint, IsLeapBlurRemoved, DroppedLeap, Orig -- writeLog (core)
onSubmitTurnBlur: RunningSource, IsTurnBlurRemoved, DroppedTurn, Orig -- writeLog (core)
install: Orig -- createHook (core), enableHook (core), writeLog (core), hex (core)
  |-- findUsableEffects -- findPattern (core), writeLog (core), callTarget (core), hex (core)
  |   |-- findWithOffset -- findPattern (core)
  |   `-- isInside
  `-- findTurnBlur -- writeLog (core), hex (core), callTarget (core)
      |-- findWithOffset
      `-- isInside
  (installs or calls onSubmitRadialBlur, onSubmitTurnBlur, onCameraSpeedEffect, onDashFilterUpdate)
setRemoved: IsSprintBlurRemoved, IsTurnBlurRemoved, IsLeapBlurRemoved
```

## filters.cpp: skips the low security filter and its noise blur

```
onSecurityEffectDraw: LastFilterDrawMs, checkFlag, SecurityCounts, IsLowSecurityEffectRemoved, Orig, SkippedSecurityEffectDraws -- writeLog (core)
  `-- readSecurityLevel
onNoiseBlur: LastFilterDrawMs, checkFlag, SecurityCounts, IsLowSecurityEffectRemoved, Orig, SkippedNoiseBlurs -- writeLog (core)
  `-- readSecurityLevel
installLowSecurityEffect: SecurityCounts, checkFlag, Orig -- findPattern (core), writeLog (core), bytesMatch (core), readI32 (core), imageAddress (core), callTarget (core), createHook (core), enableHook (core), hex (core), ripTarget (core), readAt (core), exchangePointer (core)
  (installs or calls onSecurityEffectDraw, onNoiseBlur)
setLowSecurityEffectRemoved: IsLowSecurityEffectRemoved
```

## mod.cpp: reads the settings and switches the blur and filter removals

```
mod::start -- blur::install (blur.cpp), filters::installLowSecurityEffect (filters.cpp)
  (installs or calls mod::applySettings)
mod::applySettings: IsLowSecurityEffectRemoved, IsSuspended -- getBool (core), blur::setRemoved (blur.cpp), filters::setLowSecurityEffectRemoved (filters.cpp), writeLog (core)
mod::setSuspended: IsSuspended, IsLowSecurityEffectRemoved -- filters::setLowSecurityEffectRemoved (filters.cpp), setHooksEnabled (core)
```
