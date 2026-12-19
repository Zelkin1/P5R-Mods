# Structure of p5rpc.quietnavigator/src/

Each file diagram lists the entry points (exports, hooks, callbacks, public functions) at the
left edge, with the file variables that each reads or writes after a colon, and the same-file
functions that it calls as a tree. `-- name (file)` lists calls into other files, `(core)` the
shared code in `core/`, and `&name` a function passed by address. "installs or calls" names the
entry points that a function installs as hooks or calls. A helper shows its calls only at its
first place.

```
core/mod_main.cpp -- mod::start, mod::applySettings, mod::setSuspended --> quiet_navigator.cpp   (from outside the folder)
quiet_navigator.cpp -- rtti::findVtable --> rtti.cpp
quiet_navigator.cpp -- enableHook, setHooksEnabled, createHook, findPattern, writeLog, hex, exchangePointer, getBool --> core/
rtti.cpp -- gameImage, readI32 --> core/
includes: game.h -> core/image.h
includes: quiet_navigator.cpp -> core/hook.h, core/image.h, core/log.h, core/memory.h, core/mod_main.h, game.h, rtti.h
includes: rtti.cpp -> rtti.h, core/image.h
```

## quiet_navigator.cpp: silences the navigator lines that the user turns off

```
onAnalysis: Navigators, FilterBits, makotoGivesAnalysis, QueuedTags -- writeLog (core)
  |-- findClass
  |-- getKindBit
  |-- isSilenced
  |   |-- getKindBit
  |   `-- getSpeakerBit
  |-- getSpeakerName
  `-- clearTags
onPartyStatus
  `-- onQueuedEvent: Navigators, QueuedTags
      `-- findClass
onKnockdown
  `-- onQueuedEvent
onCriticalHit
  `-- onQueuedEvent
onBatonPass
  `-- onQueuedEvent
onPlayNavigatorLine: QueuedTags, FilterBits, Orig -- writeLog (core)
  |-- findTaggedKind
  |-- findSilencedKind
  |   `-- isSilenced
  |-- removeTag
  |-- getSpeakerName
  `-- getKindName
mod::applySettings: FilterBits -- getBool (core), writeLog (core)
  |-- getKindBit
  |-- getSpeakerBit
  `-- describeFilter
      |-- getKindBit
      |-- getKindName
      |-- getSpeakerBit
      |-- getSpeakerName
      `-- formatList
mod::start: Navigators, Orig, makotoGivesAnalysis -- rtti::findVtable (rtti.cpp), writeLog (core), findPattern (core), createHook (core), enableHook (core), hex (core)
  |-- getSlotAddress
  `-- setSlotsPatched -- exchangePointer (core), writeLog (core), hex (core)
      `-- getSlotAddress
  (installs or calls mod::applySettings, onPlayNavigatorLine)
mod::setSuspended: Navigators, QueuedTags -- setHooksEnabled (core)
  |-- setSlotsPatched
  `-- clearTags
```

## rtti.cpp: finds the vtable of a game class from its RTTI name

```
findVtable -- gameImage (core), readI32 (core)
  |-- findDataSections
  |-- findInSections
  `-- toRva
```
