# Battle start type: reverse-engineering notes

These notes describe how P5R.exe (Steam, image base `0x140000000`) starts a battle with an advantage. The addresses
come from a static reading of the game code with objdump. The start types 0, 1 and 2 were confirmed with in-game
logs of test builds.

## Battle request and setup

- The field asks for a battle with a request record. A field task holds it at its data `+0x30` and passes it to the
  battle start (`0x1407C8080`, called from `0x141024499`).
- The battle start (`0x1409182B0`) allocates a battle object of `0xD10` bytes. Its constructor (`0x1409109E0`)
  sets the battle flags at `+0x268` to `0x04001FC1`.
- The battle setup (`0x14090C790`, `rcx` = battle, `rdx` = request) copies the request into the battle object.

| Request offset | Size | Use in the setup |
| --- | --- | --- |
| `+0x00` | 16 bits | Flags. Bit 0 and the pointer at `+0x18` give battle `+0x27C`; bits 1-6 set bits of battle `+0x274`. |
| `+0x02` | 16 bits | Start type; read once, by `movzx ecx, word [rdi+2]` at `0x14090CB90`. |
| `+0x04` | 32 bits | Encounter ID, stored at battle `+0x278`. |
| `+0x18` | 64 bits | Pointer, stored at battle `+0x290`. |

The setup turns the request start type into the battle start type at `+0x28C`:

| Request start type | Battle `+0x28C` | Other change |
| --- | --- | --- |
| 1 | 1 | |
| 2 | 2 | |
| 3 | 3 | |
| 4 | 2 | battle `+0x274` bit 14 |
| 5 | 0 | battle `+0x274` bit 15 |
| other | 0 | |

Encounter table flags (table at `0x1428DF290`, `0x2C` bytes per encounter) override it: bit 3 gives 0, bit 4 gives
1, bit 11 gives 2, and bit 9 gives 0. Encounters `0x287` and `0x28A` give 1, and `0x289` gives 2.

## Meaning of the battle start type (`+0x28C`)

- 2 = the player's advantage. In the in-game tests, a player ambush (encounter 54) sent request start type 2.
  - Code that tests for 2: `0x14094D2D2`, `0x140950043`, `0x14092750A`, and the update of
    `Coop_ENHANCED_START` (`0x14094CC60`).
  - With the request start type changed to 0, the battle started as a normal battle.
- 0 = a normal start: the encounter effect (`EncountEffect`, `0x140956A00`) tests for 0.
- 1 = the enemy's advantage. In the in-game tests, an enemy ambush (encounter 76) sent request start type 1.
  - The encounter camera (`EncountCamera`, `0x140961270`) picks other camera values for 1.
  - The beginning phase gives the random start-of-battle supports a 30% chance (50% with flag `0x1000076C`) for
    1, 10% (30%) for 0, and none for other values.
  - A battle action (`0x1406CB059`) sets 1 back to 0.
- 3: TODO: confirm. The unit placement switch (`0x14090A72C`) handles it like 0.

## Advantage transition (battle flags `+0x268` bit 19)

In the player ambush test, bit 19 was not set at the beginning phase, and `AdvantageousTransition` did not run. A
player ambush therefore does not use this phase. TODO: confirm which battle starts set bit 19.

- The battle phases are classes `btl::phase::<name>` with RTTI. The order at a battle start is `Launcher` (when the
  request is null), `Load`, `Beginning`, then `Fight`.
- The `Fight` update (`0x14094B940`) creates the next phase from bits of the battle flags, while bit 15 is set:

  | Bit | Phase |
  | --- | --- |
  | 20 | `HoldUpTransition` |
  | 19 | `AdvantageousTransition` |
  | 18 | `PinchEscape` or `AdvantageousEscape` |
  | 17 | `Reinforcement` or `PinchTransition` |

- `AdvantageousTransition` (update `0x1409406B0`) plays the advantage start, then goes on to `Fight`. It first runs
  the start-of-battle support that the beginning phase deferred with bit 21 (`Support_TAKARA`), bit 22
  (`Coop_DISCOVER`) or bit 23 (`Coop_ENHANCED_START`).
- The beginning phase update (`0x140955590`, `r8` = battle) reads bit 19 before it starts a support: with bit 19
  set, it defers the support with bits 21-23.
- No instruction found sets bit 19: no `or`, `bts`, or computed store to `+0x268` with that bit.

## What the mod changes

- In the battle setup hook, a request start type of 2 becomes 0 for the call, and the original value is written
  back after it. The field task then sees its request unchanged.
- Another installed mod hooks the battle setup first: in game, its first bytes were `E9 ...` (a jump). The mod
  therefore finds the setup by bytes at `+0x1D`.
