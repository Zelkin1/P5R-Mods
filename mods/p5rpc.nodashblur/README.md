# Remove Screen Effects (P5R PC, Reloaded-II)

Removes screen filters: the radial blur that covers the screen while Joker sprints, and with it the washed-out
colours; the blur and colour wash while the camera swings round (as when it recentres behind Joker); and, if wanted,
the slow blue pulse of a low security level and the pulse of a high security level in Palaces. The white speed lines
and the camera's FOV change stay exactly as they are. (Formerly "No Sprint Blur" and "Remove Screen Filters"; the mod's ID is still
`p5rpc.nodashblur`.)

| Switch | Default | Effect |
| --- | --- | --- |
| Sprinting | On | No blur, no colour wash while sprinting. Off: vanilla. |
| Turning the camera | On | No blur, no colour wash while the camera swings round quickly, as when it recentres behind Joker. Off: vanilla. |
| Leaping to a target point | Off | Also removes the blur of the short dash effect played when Joker leaps to a target point. Its white lines stay. |
| Hide low security filter | Off | Below 60% security, the Palace security effect no longer tints the screen blue or pulses. Its yellow, orange and red tints from 60% stay. Off: vanilla. |
| High security pulse | Off | A security level of 60% or more no longer pulses the screen's colours and noise. The alert pulse and heartbeat stay. |

## Install

1. Download `p5rpc.nodashblur-<version>.zip` from the [Releases page](https://github.com/amarret/p5r-mods/releases)
   and extract it into `Reloaded-II\Mods` (replace any older copy).
2. In Reloaded-II, select Persona 5 Royal and tick **Remove Screen Effects**. It does not need other mods.
3. Right-click the mod → **Configure Mod** to change the switches. Changes apply straight away, even while sprinting.

At start-up the Reloaded console shows `Hooked the sprint camera effect at 0x...`, `Hooked the target-point leap
effect at 0x...`, `Hooked the radial blur at 0x...`, `Hooked the camera-turn blur at 0x...` and `Hooked the Palace
security effect at 0x... (low security effect).` and `Hooked the post-effect noise blur at 0x... (low security effect).` The
first time you sprint it shows `Removed the sprint blur (shown once per session).`, and the first time the camera
swings round `Removed the camera-turn blur (shown once per session).` With the "Hide low security filter" switch on,
the first skipped draw shows `Removed the low security effect (shown once per session).`, and the first skipped noise
blur shows `Removed the low security noise blur (shown once per session).`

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

### Hide low security filter

In the Palaces, the task `fld_dng_filter` draws the security effect over the screen each frame:

- Two full-screen layers and a grid of textured tiles, all in the color of the security level. The level is cyan
  below 60%, yellow from 60%, orange from 80%, and red from 90%.
- One of the two layers fades in and out on a 4-second cycle. That is the slow pulse.

The mod hooks the draw (`P5R.exe+0x11C5590`, found by byte signature). The hook reads the security level as the draw
does: COUNT 131, or COUNT 135 while flag `0x50000016` is set. Below 60%, with the switch on, the hook skips the draw.
From 60%, the draw runs as usual. The task itself keeps running. Thus the effect shows again at once when the level
reaches 60% or when you turn the switch off.

In a Palace, a full-screen noise blur also runs every frame, with a strength and an opacity that change over time.
It comes from a GFD post-effect object. These objects submit their effect through a table of post-effect classes
(`P5R.exe+0x1DE23D0`, found by byte signature). The mod replaces the submit function of the noise blur class in
this table. With the switch on, it skips each noise blur of a post-effect object below 60%, while `fld_dng_filter`
draws (that is, in a Palace). Out of the Palaces, the security level keeps the last Palace's value, so the mod does
not skip it there. The noise blurs that the game code calls directly (events, fades, the Third Eye) are not touched.

### High security pulse

The screen effect task `fld_alert_eff` pulses a colour correction and a noise blur every two seconds, at an intensity
from 0 to 1. The game sets that intensity in one place (`P5R.exe+0x10BE070`, in the Palaces outside safe rooms): the
security level mapped from 60% (0) to 100% (1), or 1 in the alert state. The mod points the level's call at a small
routine: with the switch on, the level gives 0. The alert state, the heartbeat sound and the controller rumble are
not touched. A change shows the next time the game sets the intensity (another area, or a change of security level).

## Notes

- v1.2.0 (the camera-turn blur) is not yet tested in game.
- In the in-game tests, the hook skipped every draw of `fld_dng_filter`, but the blue filter and its pulse stayed.
  In a Performance Probe measurement, only a dropped noise blur stopped the pulse.
- In 2.2.0, the mod skipped the noise blur of the task `EventCtrlPostEffect`. In game, that call did not run in a
  Palace, and the pulse stayed. From 2.2.1, the mod skips the noise blur of the post-effect objects, and in the
  in-game test the blue pulse is gone.
- 2.2.2 removes the task log (`screenfilters-log.txt` and the hook on the engine's task creation).
- The "Slow bluish filter" switch of 1.6.0 to 2.0.0 hooked the field's color filter (`field/FILTER.FLD`). In the
  in-game test, that filter never drew in the Palaces, and the switch did nothing.
- "High security pulse" works in game.
- v1.0.0 only handled the target-point leap effect, which is why it did nothing while sprinting.
- If a game update moves the code, the log says which part could not be found and that blur simply stays.

## Rebuilding

The code is in `src`: `blur.cpp` removes the sprint, camera-turn and leap blurs, and `filters.cpp` removes the low
security effect and the high security pulse. To build all the mods, run these commands from the repository root (the
[root README](../../README.md) lists the tools):

```
C:\msys64\ucrt64\bin\cmake.exe --preset default
C:\msys64\ucrt64\bin\cmake.exe --build --preset default
```

The output goes to `dist\p5rpc.nodashblur`.
