# No Ambush Advantage (P5R PC, Reloaded-II)

When you ambush a Shadow, the battle starts as a normal battle instead of with the advantage. Enemy ambushes, and
battles that the game always starts with an advantage, stay as they are.

| Switch | Default | Effect |
| --- | --- | --- |
| Remove the ambush advantage | On | Your ambushes start normal battles. A change applies from the next battle. Off: vanilla. |

## Install

1. Extract `p5rpc.noambushadvantage-<version>.zip` into `Reloaded-II\Mods`.
2. In Reloaded-II, select Persona 5 Royal and tick **No Ambush Advantage**. It does not need other mods.
3. Right-click the mod and select **Configure Mod** to change the switch.

At start-up, the Reloaded console shows `Hooked the battle setup at 0x...`. For each battle that the mod changes, it
shows `Encounter <number>: your ambush starts as a normal battle.`

## How it works

The field asks for each battle with a request record. The record holds a start type: 0 for a normal start and 2 when
you ambush. The battle setup copies it into the battle. The mod hooks the setup (found by byte signature) and gives
it a normal start type when you ambush. After the setup, the mod writes the original value back into the record.
Nothing on disk or in the save is changed.

The details, with the game addresses, are in [reverse-engineering.md](reverse-engineering.md).

## Rebuilding

The code is in `src/mod.cpp`. To build all the mods, run these commands from the repository root (the
[root README](../../README.md) lists the tools):

```
C:\msys64\ucrt64\bin\cmake.exe --preset default
C:\msys64\ucrt64\bin\cmake.exe --build --preset default
```

The output goes to `dist\p5rpc.noambushadvantage`.
