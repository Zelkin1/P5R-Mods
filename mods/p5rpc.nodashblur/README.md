# Remove Screen Filters (P5R PC, Reloaded-II)

Removes screen filters: the radial blur that covers the screen while Joker sprints, and with it the washed-out
colours; the blur and colour wash while the camera swings round (as when it recentres behind Joker); the slow, bluish
colour filter that comes and goes in Palaces; and, if wanted, the pulse of a high security level. The white speed
lines and the camera's FOV change stay exactly as they are. (Formerly "No Sprint Blur"; the mod's ID is still
`p5rpc.nodashblur`.)

| Switch | Default | Effect |
| --- | --- | --- |
| Sprinting | On | No blur, no colour wash while sprinting. Off: vanilla. |
| Turning the camera | On | No blur, no colour wash while the camera swings round quickly, as when it recentres behind Joker. Off: vanilla. |
| Leaping to a target point | Off | Also removes the blur of the short dash effect played when Joker leaps to a target point. Its white lines stay. |
| Slow bluish filter | On | No slow, bluish colour filter coming and going over the screen. Off: vanilla. |
| High security pulse | Off | A security level of 60% or more no longer pulses the screen's colours and noise. The alert pulse and heartbeat stay. |

## Install

1. Download `p5rpc.nodashblur-<version>.zip` from the [Releases page](https://github.com/amarret/p5r-mods/releases)
   and extract it into `Reloaded-II\Mods` (replace any older copy).
2. In Reloaded-II, select Persona 5 Royal and tick **Remove Screen Filters**. It does not need other mods.
3. Right-click the mod → **Configure Mod** to change the switches. Changes apply straight away, even while sprinting.

At start-up the Reloaded console shows `Hooked the sprint camera effect at 0x...`, `Hooked the target-point leap
effect at 0x...`, `Hooked the radial blur at 0x...`, `Hooked the camera-turn blur at 0x...` and `Hooked the field's
colour filter at 0x... (slow bluish filter).` The first time you sprint it shows `Removed the sprint blur (shown once
per session).`, and the first time the camera swings round `Removed the camera-turn blur (shown once per session).`

## How it works

The sprint effect belongs to the **field camera**. When the player's movement state is "sprint", the camera's speed
effect fades in (1/3 s) and, every frame:

1. submits one full-screen **radial blur** pass, stronger the faster the camera moves forward. It blends a stretched
   copy of the screen over the image (white, up to 75% opacity), which is what flattens the contrast and washes the
   colours out;
2. in Palaces, queues the white speed lines, whose opacity follows the same fade;
3. while the camera turns quickly (it recentres behind Joker, for instance), submits a second screen effect, also
   white, whose opacity follows how fast the camera turns: the blur and colour wash seen when the camera recentres.
   It goes through its own "submit" function (post-effect command 8; the radial blur is command 0).

The FOV change is done by the camera just before this effect. When you stop, the effect fades out (0.5 s).

The mod hooks the camera speed effect, the game's shared "submit radial blur" function and the turn effect's submit
function, all found by byte signature at start-up. A blur submitted while the speed effect is running is skipped
(steps 1 and 3, each with its own switch); every other caller (battle, cutscenes...) is untouched. Step 2 and the FOV
change still run. Nothing on disk or in the save is changed.

The "Leaping to a target point" switch does the same for a separate field effect, `fld_dash_filter`. It plays when
Joker leaps to a target point, and also from the `FLD_DASH_EFFECT` script command.

### Slow bluish filter

The field has a colour filter task that loads `field/FILTER.FLD`: 256 filters of 73 colours each, many of them cyan
and blue. Each frame it queues a draw that lays an 8 × 7 grid of coloured quads over the screen, their colours scaled
by the filter's current strength, which fades in and out. The mod hooks that draw (`P5R.exe+0x118D210`, found by byte
signature) and skips it while the switch is on. The task itself keeps running, so switching back shows the filter at
once.

### High security pulse

The screen effect task `fld_alert_eff` pulses a colour correction and a noise blur every two seconds, at an intensity
from 0 to 1. The game sets that intensity in one place (`P5R.exe+0x10BE070`, in the Palaces outside safe rooms): the
security level mapped from 60% (0) to 100% (1), or 1 in the alert state. The mod points the level's call at a small
routine: with the switch on, the level gives 0. The alert state, the heartbeat sound and the controller rumble are
not touched. A change shows the next time the game sets the intensity (another area, or a change of security level).

The mod writes `screenfilters-log.txt` in its folder. It lists the screen-filter tasks the game creates (name and
callbacks, through a hook on the engine's task creation at `P5R.exe+0x1943D0`), so another filter can be found.

## Notes

- v1.2.0 (the camera-turn blur) is not yet tested in game.
- v1.6.0 (slow bluish filter) is tested offline, not yet in game. It replaces 1.4.0's "Palace screen pulse" and
  1.5.0's "Alert heartbeat pulse", which had no visible effect; "High security pulse" works in game.
- v1.0.0 only handled the target-point leap effect, which is why it did nothing while sprinting.
- If a game update moves the code, the log says which part could not be found and that blur simply stays.

## Rebuilding

The code is in `src`: `blur.cpp` removes the sprint, camera-turn and leap blurs, and `filters.cpp` removes the bluish
filter and the security pulse. To build all the mods, run these commands from the repository root (the
[root README](../../README.md) lists the tools):

```
C:\msys64\ucrt64\bin\cmake.exe --preset default
C:\msys64\ucrt64\bin\cmake.exe --build --preset default
```

The output goes to `dist\p5rpc.nodashblur`.
