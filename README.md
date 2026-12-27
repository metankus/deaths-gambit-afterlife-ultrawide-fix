# Death's Gambit: Afterlife Ultrawide Fix

[![Download](https://img.shields.io/github/v/release/metankus/deaths-gambit-afterlife-ultrawide-fix?label=download&style=flat-square)](https://github.com/metankus/deaths-gambit-afterlife-ultrawide-fix/releases/latest) [![Downloads](https://img.shields.io/github/downloads/metankus/deaths-gambit-afterlife-ultrawide-fix/total?style=flat-square)](https://github.com/metankus/deaths-gambit-afterlife-ultrawide-fix/releases)

**Version 1.3.3 is UNTESTED IN-GAME:** its changes were checked only against the game's code and in an offline test. If something looks wrong, use [version 1.3.2](https://github.com/metankus/deaths-gambit-afterlife-ultrawide-fix/releases/tag/v1.3.2) and please report it.

An **ultrawide / widescreen fix for Death's Gambit: Afterlife** on PC. It makes the game fill 21:9 screens (3440x1440, 2560x1080) and wider ones without stretching: the camera shows more of the world (Hor+), pixels stay square and sharp, the gameplay HUD moves towards the screen edges and menus, inventory and map stay in the centered 16:9 area.

**[Download the latest version](https://github.com/metankus/deaths-gambit-afterlife-ultrawide-fix/releases/latest)** (the `.zip` under Assets) and extract it into the game folder. Details below.

![Death's Gambit: Afterlife Ultrawide Fix at 3440x1440](images/screenshot.png)

Makes Death's Gambit: Afterlife fill ultrawide screens (21:9, e.g. 3440x1440 or
2560x1080) without stretching the image.

## What it does

- Gameplay: the camera is widened to your screen's aspect ratio (Hor+). You see
  more of the world on the left and right; pixels stay square and sharp.
- Gameplay HUD: moved out towards the screen edges (health bars and skills on
  the left, items on the right). By default it sits halfway between the edges
  and the middle ("between"); it can be set to "edges" or "center" - see
  CONFIGURATION.
- Menus, inventory, map, interaction prompts and boss bars stay in the centered
  16:9 area, like in the original game. This includes the parts of the menus
  that the game draws together with the HUD, such as the gamepad selection
  frame and the item comparison panel in the inventory.
- Screen fades, transitions, the pause menu background and the darkened
  background behind confirmation dialogs cover the full width.
- Mouse aiming and menu clicks land exactly under the cursor.
- The title screen, intro, loading screens and a few very narrow rooms stay 16:9
  with black bars, because their art is made for 16:9.
- Switching between fullscreen and a window while playing is handled: the view
  follows the new window shape right away.

The mod only does something when the game window is wider than 16:9. On a 16:9
or 16:10 screen, or in a 16:9 window, the game looks exactly like the original.
It costs about 0.05 ms per frame; with the mod on or off the game has the same
frame rate and the same CPU headroom.

## Installation

1. Open the game folder: in Steam, right-click Death's Gambit: Afterlife >
   Manage > Browse local files.
   (Usually C:\Program Files (x86)\Steam\steamapps\common\Death's Gambit)
2. Copy version.dll and ultrawide.ini into that folder, next to
   deathsgambit397.exe.
3. Start the game, play in fullscreen and set
   Options > Video and Sound > Resolution to the 16:9 resolution that has the
   same height as your monitor:

```
Monitor        In-game resolution    You get
3440x1440      2560x1440             3440x1440 (native)
2560x1080      1920x1080             2560x1080 (native)
5120x1440      2560x1440             5120x1440 (native)
3840x1600      2560x1440             3456x1440, scaled up ~11% to fill
                                     the screen
```

The game only lists 16:9 resolutions. The mod keeps the height of the one you pick and fills the extra width automatically. A height that matches the monitor gives sharp, unscaled pixels; a lower one (e.g. 1920x1080 on a 1440p monitor) also works, it is just scaled up and a little softer.

## Configuration (ultrawide.ini)

```
[Ultrawide]
Enabled=1        1 = mod on, 0 = mod off
Hud=between      between = halfway between the edges and the center (default)
                 edges   = HUD at the screen edges
                 center  = HUD in the centered 16:9 area (original position)
HudAspect=0      Width of the area the HUD spreads over with Hud=edges, as an
                 aspect ratio, e.g. 21:9, 2.0 or 16:10. 0 = the whole screen.
                 Useful on very wide screens to keep the HUD closer to the
                 center. Hud=between moves the HUD half of that distance.
Dialogues=pillarbox  pillarbox = dialogues and cutscenes are shown in 16:9
                 with black bars at the sides, like the original; the
                 HUD keeps its place (default)
                 wide = keep the wide view during them
```

```
[Debug]
Log=1            1 = write a short ultrawide_log.txt into the game folder
```

Hud, HudAspect and Dialogues can be changed while the game is running: save the file and
the HUD moves within about two seconds. Enabled and Log need a restart.
The ini file is optional; without it the values above are used. Comments in
the file must be on their own lines (starting with ;), not after a value.

## Known issues

- Sewers and labyrinth areas: the floating dots do not cover a strip of about
  1/7 of the ultrawide picture. Found in the game code, not checked in-game.

## Uninstall

Delete version.dll, ultrawide.ini, ultrawide_log.txt and ultrawide_log_prev.txt
from the game folder.
The mod does not modify any game files or saves, so it can be added or removed
at any time.

## Compatibility

- Made for the Steam version of Death's Gambit: Afterlife (Windows, Steam
  build 9977110, December 2026). Other versions are untested.
- Version 1.3.3 has not been run in the game yet; the tests below were made
  with earlier versions.
- Tested at 3440x1440 in fullscreen, with keyboard and mouse and in the game's
  gamepad mode (menus, inventory, rest menu). Version 1.1.0 was also tested in
  2560x1080, 32:9 (3440x968) and 1920x1080 windows and switching between them
  while playing. Other resolutions use the same code but are untested. On 32:9
  more rooms show black bars, because they are narrower than the screen.
- Do not combine it with another mod that also uses a version.dll file.
- Linux / Steam Deck (Proton), untested: Proton needs a DLL override. Set the
  game's launch options to:
   ```
   WINEDLLOVERRIDES="version=n,b" %command%
   ```
- If a game update changes the executable, the parts of the mod that hook the
  game's code directly (HUD icons at the edges, full-width pause background)
  switch themselves off safely and the log says "NOT hooked". Everything else
  keeps working.

## FAQ

**Can the mod unlock the frame rate above 60 FPS?**

No. The game's logic runs per frame (timers, attacks and movement are counted
in frames), so running it at 120 FPS makes the whole game run twice as fast.
For smoother motion on a high refresh rate monitor you can use variable
refresh rate (FreeSync / G-Sync) or a refresh rate that is a multiple of 60
(e.g. 120 Hz). Those are independent of this mod.

**My antivirus complains about version.dll.**

The mod is a proxy DLL that the game loads instead of the Windows
version.dll. It forwards everything to the real one and changes the game's
rendering in memory. Heuristic scanners sometimes flag this technique. The full source code is in this repository.

**Something looks wrong.**

Please report it with a screenshot, your monitor resolution, the in-game
resolution and the ultrawide_log.txt file from the game folder.

**The game crashed.**

The mod writes ultrawide_crash.dmp next to ultrawide_log.txt (game folder,
or %LOCALAPPDATA%\DeathsGambitUltrawide if the game folder is read-only).
Please attach both files to the report.

## How it works

version.dll is a proxy of the Windows system library. When the game starts it
redirects a few GameMaker built-in functions in memory: the camera size, the
application surface, the GUI layer and some draw functions. The game files on
disk are never changed.

The source code can be built with Visual Studio 2022 (C++ x86 build tools) by
running build.bat; the result is build\version.dll.

## Changes

### 1.3.3 (untested in-game)

- Forgotten Gaian fight: the camera could end up too tall and the picture was
  stretched. The game's own zoom code now works with the original 16:9 camera
  and only its result is widened.
- The same change covers other scenes with the same kind of camera code: the
  second Phoenix fight, Thalamus, Vados, the crow boss, the Avatar and the
  split-screen spells. According to the code the camera there could jump or
  stay too close; this was never seen or reported in the game.
- Full-screen pictures of single scenes that ended at the original 16:9 edges
  (found in the game's code) now cover the whole width: the dark band behind an
  area's name, the vignette of the scouting eye, the nightmare drawings, and
  the game picture under the glitch effects (it was drawn too small in the
  Citadel source and Chamber scenes, and left a strip on the left at
  terminals). A terminal's own screen now covers the sides too.
- In a window, the game's own black strips beside the 16:9 area no longer show
  in rooms with the wave effect (Sunken City, nightmares).
- Safer: the mod no longer calls itself endlessly when the Windows developer
  setting DevOverrideEnable is on.

### 1.3.2

- In the sewers, Garde Tum and other dark areas with lighting, the darkness
  overlay ended short of the right edge (a dark band like a vignette). It now
  covers the whole width.
- The HUD no longer jumps to its original 16:9 position during dialogues and
  cutscenes (and stays there for about a second after them). It keeps the
  position set by Hud=.
- The log of the previous game session is kept as ultrawide_log_prev.txt.

### 1.3.1

- The soul-energy tutorial ("Attack enemies to gain energy.") now points at
  the energy bar where the HUD shows it, not at its original 16:9 position.
- The saving icon in the top right corner now moves with the right-hand HUD
  during gameplay.

### 1.3.0

- The view sometimes stayed 16:9 with black bars after a story cutscene
  (until resting at a statue). It now always returns to the wide view when
  the scene ends.
- Tutorial pop-ups for a new ability now point at the ability's slot where
  the HUD shows it, not at its original 16:9 position.
- Safer: the mod only starts inside the game itself, interface parts the game
  keeps off-screen can never show at the sides, a fault in one part
  switches off just that part, a crash leaves ultrawide_crash.dmp for bug
  reports, and the log goes to %LOCALAPPDATA%\DeathsGambitUltrawide when the
  game folder is read-only.

### 1.2.2

- Dialogues are now really shown in 16:9 with black bars at the sides. 1.2.1
  missed them because the game pauses its objects while a dialogue is open; the
  frame's fade-out after a dialogue is covered too.

### 1.2.1

- Camera zoom: the game zooms the camera out in some places (for example
  when walking away from a statue after resting, or in big areas). With the
  mod it stopped much too early and the view stayed close; it now zooms out
  as far as in the original, showing the extra width at the sides.
- Dialogues and cutscenes are shown in 16:9 with black bars at the sides
  (new option Dialogues=pillarbox, default). This removes the black boxes that
  stuck out at the sides during dialogues. Dialogues=wide keeps the wide view.

### 1.2.0

- Gamepad: in the inventory the selection frame now sits on the selected item,
  and the "Currently Equipped" comparison panel stays next to the menu. Both
  were moved along with the HUD before.
- Parts of menus that the game draws with the HUD now never move with it; the
  HUD itself moves in the very frame a menu closes (no one-frame jump).
- The darkened background behind confirmation dialogs (for example "Are you
  sure you want to exit without confirming?") now covers the whole screen; a
  strip on the right side stayed bright before.
- The HUD now sits halfway between the edges and the middle by default
  (Hud=between). For the previous default, set Hud=edges in ultrawide.ini.

### 1.1.0

- Hud and HudAspect can be changed while the game is running.
- Switching between fullscreen and a window (or to a window of another shape)
  while playing: the view now adapts right away. Before, the old shape stayed
  squeezed between black bars until the next room or camera zoom.
- In a 16:9 window the mod now gives the game its original picture back.

### 1.0.0

- First release.

## More mods

Other ultrawide fixes and mods: [metankus/Mods](https://github.com/metankus/Mods).
