# Changes

These changes were made to the original game.

MechCommander Redux plays like MechCommander Gold: the game logic is rebuilt function by function, and unit stats,
damage, AI and mission scripts behave as they did in 1999. What changed is the layer underneath (graphics, sound,
input, networking and files), plus fixes for bugs in the original that could crash the game or corrupt its memory.
Bugs that have an impact on how the game *plays* may remain in the game, and are listed under [Known Issues](#known-issues).

Lines marked **Redux HD** are in Redux HD only, not in MechCommander Redux. Redux HD's HD pack and the options it
adds are in the [README](README.md#what-redux-hd-adds).

## Table of Contents

- [Changes](#changes)
  - [Table of Contents](#table-of-contents)
  - [Changes](#changes-1)
    - [Platform](#platform)
    - [Display](#display)
    - [Mouse](#mouse)
    - [Keyboard](#keyboard)
    - [Sound](#sound)
    - [Multiplayer](#multiplayer)
    - [Files and Saves](#files-and-saves)
    - [Mission Editor](#mission-editor)
  - [Bug Fixes](#bug-fixes)
    - [Crashes and Hangs](#crashes-and-hangs)
    - [Combat](#combat)
    - [Logistics and Menus](#logistics-and-menus)
    - [Mission Scripts](#mission-scripts)
    - [Multiplayer Fixes](#multiplayer-fixes)
    - [Graphics and Text](#graphics-and-text)
    - [Mission Editor Fixes](#mission-editor-fixes)
  - [Known Issues](#known-issues)
    - [Turrets](#turrets)
    - [Units and Combat](#units-and-combat)
    - [AI and Pathfinding](#ai-and-pathfinding)
    - [Logistics and Menus](#logistics-and-menus-1)
    - [Interface](#interface)
    - [Sound Issues](#sound-issues)
    - [Multiplayer Issues](#multiplayer-issues)
    - [Mission Scripts (Modding)](#mission-scripts-modding)
    - [Mission Editor Issues](#mission-editor-issues)
    - [HD Lighting](#hd-lighting)

---

## Changes

### Platform

- Rebuilt as a native 64-bit program. DirectDraw, DirectSound, DirectPlay and the Smacker DLL are replaced by SDL3 and
  a built-in Smacker video decoder.
- Runs on Windows, and on Macs with Apple silicon as `MechCommander Redux.app`. Linux is planned.
- **Redux HD.** `-benchmark` measures how smoothly the game runs: it plays a staged battle in mission 16's canyon and
  sweeps the camera round the map, the same on every computer, then quits, adding its result to `benchmarks.txt` in
  the saves folder (the slowest frames first). Words after it pick the weather, the time of day or the original's look
  (`-benchmark rain,night`).

### Display

- Missions render at your window's resolution (640x480 minimum) and follow the window live when it is resized. The
  `Resolution` setting in `PREFS.CFG` is no longer used, and the fan resolution patches aren't needed.
- The terrain is built far enough to cover large screens. The original's terrain was sized for 640x480, so at higher
  resolutions the edges of the view were left unbuilt and the tactical map's view box jumped around.
- Zoom is smooth and continuous instead of two fixed levels, and always uses the full-size art (the original swapped to
  half-size sprites when zoomed out). The battlefield shows from 480 lines of the world (closest) to 2160 (furthest),
  whatever the window's size; the GPU scales it to the window. Health bars, selection marks, strike timers and the
  pause and question overlays stay the same size at every zoom, and still blend with the ground under them as before.
  The zoom keys step the zoom, the zoom button switches between the furthest zoom and one world pixel per screen
  pixel, and scrolling keeps the same speed on screen at any zoom. The `Use90Pixel` and `Force45Pixel` settings in
  `PREFS.CFG` are no longer used.
- The menu and logistics screens are still 640x480, and are scaled up to fit the window.
- UI RESOLUTION's NATIVE setting follows the screen's scale: on a Retina screen or a scaled Windows desktop, the
  in-mission UI is the size it is on a standard screen instead of half that.
- Alt+= and Alt+- during a mission make the interface (tactical map, command palette, mech bar, unit overlays) bigger
  or smaller, from 100% to 200% in steps of 25%, without changing how much of the battlefield shows. It starts at AUTO,
  the size that keeps the original's proportions (the screen's lines over the original's 480: 200% at 1080P), which
  the keys step on from. Alt with the keypad's + and - does the same. The size is kept in `PREFS.CFG`
  (`InterfaceSize`), and the keys can be changed on the CONTROLS screen.
- **Redux HD.** The Preferences screen's INTERFACE SIZE sets the same size (AUTO, or 100% to 200%) for the next mission. AUTO
  shows the size it picks for the window, e.g. AUTO (200%).
- The game still draws in 256 colours as the original did; the GPU (Vulkan where available) scales the picture to the
  window.
- **Redux HD.** On a computer where Vulkan doesn't start, the CPU draws the game, the Preferences screen's RENDERER
  says VULKAN (FAILED), and HD OPTIONS shows the options only the GPU draws dimmed, each saying it needs VULKAN.
- Palette changes appear on the next frame drawn instead of instantly.

### Mouse

- The mouse cursor is the system cursor, so it moves smoothly even when the game's frame rate drops.
- Full screen, the cursor stops two points short of the screen's left and right edges (which still scroll the map),
  so edge scrolling no longer runs it into a screen corner and fires the corner's hot corner action (macOS's Lock
  Screen, Mission Control...).
- Scrolling the battlefield, at the screen's edges or with the scroll keys, keeps its speed at any frame rate. The
  original moved whole pixels each frame and dropped the rest, so the faster the game ran, the slower it scrolled. It
  crosses the screen at the original's pace at any UI resolution (SCROLL SPEED's AUTO), or up to three times faster.
- An item dragged in the logistics inventory moves with the cursor.
- The mouse wheel works; the original didn't use it. Over the battlefield, wheel up zooms in and wheel down zooms out,
  a little per notch. Over the tactical map it zooms the map, as its zoom buttons do. Over any list or text with a
  scroll bar (mechs, pilots, vehicles, inventory, a mech's weapon list in the repair bay and briefing, saved games, the
  tactical map's info and salvage pages, the mission results, the multiplayer game list) it scrolls a row or line per
  notch, as the scroll arrows do. A list inside another list scrolls first.

### Keyboard

- The mission keys can be changed: the preferences screen has a CONTROLS button listing every command with its key and
  an alternate key. Click a key and press the new one, with Ctrl, Alt or Shift if you like; a key another command had
  moves, and the screen says which command lost it. Right-click clears a key, and DEFAULTS brings back the original
  keys. Keys that differ from the original are kept in `PREFS.CFG`'s `Controls` block.
- LAPTOP sets keys every laptop has, with no keypad, F-keys, Home or Page Up and Down, and none macOS keeps for
  itself:
  - aimed shots on Shift with U I O / J K L / M . (the keypad's layout);
  - lances on 1-4 (Shift adds, Ctrl makes) and 5 breaks them up;
  - support strikes on 7 8 9 0;
  - map scroll on Shift+arrows;
  - power up and down on P and Shift+P, and eject on Shift+E;
  - zoom on = and -;
  - hold Ctrl, R or H to force an order, a run or a jump.
- **Redux HD.** The CONTROLS, DEFAULTS, LAPTOP and DONE buttons are lettered as the game's own buttons are.
- The system's input methods (an IME, or macOS's accent menu on a held letter) work in text fields only, so they no
  longer hold back or swallow mission keys.
- The CONTROLS screen names keys as your keyboard types them: on a German keyboard the keys right of 0 show as ß and
  ´ (not - and =), and Y and Z swap. `PREFS.CFG` keeps the US keyboard's names, so it reads the same on any keyboard.
  The key left of Z on European keyboards (< on a German one) can be bound too: it used to give the game no key.

### Sound

- Without a sound device, the game runs silently instead of quitting with "DirectSound was unable to initialize".
  Each sound still takes as long as it would on a device, so the operation briefing no longer waits forever for
  Betty's line.

### Multiplayer

- DirectPlay is replaced by TCP/UDP networking. One player hosts and the others connect to them.
- LAN games are found automatically. Internet games connect by `host:port`; the default port is 28800.
- **Redux HD.** A player whose computer drops out (switched off, asleep, off the network) leaves the game within half a minute, as
  DirectPlay dropped them. The players' computers check, not the games, so a slow or loading game never drops out.
- **Redux HD.** A player who drops out of a battle leaves no dead weight: their mechs and vehicles go to a teammate
  still playing, the one with the fewest units (on a tie, the first to join), who commands them as their own. They
  join the end of the teammate's mech bar, and keep their last orders until given new ones. Any that don't fit (a
  player commands 12) go to the next teammate. Their kills still count for the player who dropped. A teammate whose
  game is older is passed over, and a host whose game is older hands nothing on; with no one to take them, the units
  stand where they were, as in the original. The host's own mechs are handed on the same way when another player's game
  takes over as host (below).
- Modem, serial cable and lobbies (MPlayer, Zone) aren't supported.
- **Redux HD.** MULTIPLAYER offers INTERNET and LAN: the connection screen's modem and serial and its IPX or TCP
  question are gone. LAN opens the local network's games straight away. INTERNET lists the open games and joins a
  friend's by its code, with no addresses or ports. CANCEL goes back a step, and a game's EXIT back to the games.
- **Redux HD.** A player's name is never the computer's account name, the original's default: LAN and INTERNET start
  with the name entered before, or ask for one before hosting or joining.
- **Redux HD.** When the host's game leaves (it drops, quits, or EXITs the room), another player's game takes the room
  or the match over: the chat says who is now the host, and everyone's picks stay. With no game able to take over (only
  older builds left), the room or match ends as before.
- **Redux HD.** The battle's results give the host REMATCH beside DONE: everyone comes back to the same room, with the
  same players, teams and picks. Not in a launcher's games, whose rooms are the launcher's.
- **Redux HD.** A player away from a room for 10 minutes is asked "ARE YOU STILL THERE?", and leaves the room without an
  answer within a minute. Never in battle.
- **Redux HD.** No ready room: hosting or joining a game, from the menu or a launcher's `-host` and `-join`, goes
  straight to the session screen, which takes players until START. A player who joins sees the room as it stands
  (teams, mission, points, options) and the host's picks stay; one who leaves is taken off the screen and the game
  goes on.
- **Redux HD.** A room checks a game at the door. Before the host picks any match option, anyone joins, and an option
  a player's game doesn't have is greyed out for the room. Once the host has picked one, the room plays it as far as
  every game in it does (night with the headlights' sight, or without it while a game in the room hasn't it), and a
  game that can't play the pick that way can't join, and is told which option ("YOUR GAME DOESN'T HAVE THIS MATCH'S
  TIME OF DAY. UPDATE YOUR GAME TO JOIN."); the host's chat says so. A pick that plays the same in every version
  (dusk) lets older games in. Games from before this check say nothing at the door, so they join only a room whose
  host has picked no options.
- Zoom works in multiplayer. The original locked multiplayer games to the zoomed-out view and greyed out the zoom
  button. Zoom only changes what is drawn, so players zooming independently doesn't affect the game itself.
- A launcher can premake a match: the host's command line (`-host`) can name the mission, each team's resource points
  and tech base, and who is on which team (`-matchmap`, `-team1rp`, `-team2rp`, `-team1tech`, `-team2tech`, `-slot`).
  Once everyone has joined, the game goes straight from "Waiting for Players" to the mech bay, without the ready room or
  the map selector. See the [manual](MANUAL.md#premade-matches).
- **Redux HD.** With `MechBraking` in `PREFS.CFG`, mechs brake to a halt through the stopping art the original drew for every mech
  (its walk to stand and run to walk), instead of dropping from mid-stride to standing where a move ends. Six of the
  expansion's mechs have no run to walk drawn (the Wendigo, Turkina, BushWhacker and Mauler none, the ShadowCat and
  FireFalcon a blank one, so they vanished as they slowed from a run): theirs is made from their own run and walk, cut
  where the two look most alike. They stop where the original stops them. The expansion's mechs' stops are given the slowing their data leaves out (OB-186). In
  multiplayer the host's choice applies (MATCH OPTIONS' BRAKING, its `MechBraking` until it changes it) once every
  player's build has it; with an older build in the match, mechs stop as the original's.
- **Redux HD.** The session screen has a second tab under MULTIPLAYER CHAT, **MATCH OPTIONS**, where the host picks
  the match's weather (the mission's own, clear, rain, a downpour, light snow, snow or a blizzard), its time of day
  (the mission's own, day, dusk or night), braking, and whether there are artillery strikes, sensor probes, sensors and
  mines. Every player sees the host's weather and time of day over the mission's and over their own WEATHER and HD
  LIGHTING choices; a player with either off sees the original's clear day. Whatever the player sees, units see as far
  as in a mission set at the host's time of day (as the editor's dusk and night missions: 0.8 and 0.6 of the day's
  sight), and the weather changes sight, long-range aim, footing, fires and vehicles' speed (see the
  [manual](MANUAL.md#a-missions-weather)). Each is played only if every player's game has it, as each says when the
  session screen opens: while one lacks it (a game that says nothing, as the original's, lacks them all), the match
  plays the mission's own (braking off; artillery, probes, sensors and mines on) and MATCH OPTIONS names whose games
  lack it. The guests see what the match plays, and new chat makes MULTIPLAYER CHAT blink behind the options. A
  launcher sets them with `-matchweather`, `-matchtime`, `-matchbraking`, `-matchartillery`, `-matchprobes`,
  `-matchsensors` and `-matchmines`.
- **Redux HD.** At night the mechs' and vehicles' headlights change sight: units see half as far as by day all round, a
  lit unit's headlight shows the ground ahead to 85% of the day's sight, and the enemy sees a lit unit from as far.
  **LIGHTS** (N) turns the selected units' headlights off or on. In a night mission, and in a match at night when every
  player's game has it (see the [manual](MANUAL.md#a-missions-time-of-day)). Without HD LIGHTING (or with the SOFTWARE
  renderer) the night still shows: the world dimmed through the original's own darkening tables, a lit unit's
  headlight showing the ground it lights as drawn.

### Files and Saves

- The game reads its data from your MechCommander Gold folder and never writes to it. See the
  [manual](MANUAL.md#running-the-game) for how the folder is found.
- Started from somewhere else, the game finds the folder itself: on a Mac beside the app, in the Applications folders
  (including inside a Wineskin, Porting Kit or Kegworks app) and in CrossOver's bottles. If it finds more than one
  copy, or none, it asks, and it remembers the answer. Hold Option as the Mac app opens to choose again.
- Saves, preferences and temporary files go to `%APPDATA%\MechCommander Redux\`, or to the folder given with `--user`.
  Saves left in the MechCommander Gold folder still show up, and deleting or overwriting one in the game removes it
  from there.
- **Redux HD.** `prefs.cfg` keeps only the settings you changed from their defaults, so a later version's new
  defaults reach the ones you left alone.
- Data files saved with Unix line endings load correctly, so edited files work.
- A file name the game gets from a save, a mission or another player can't climb out of these folders with `..` or
  switch drives.
- **Redux HD.** When two of the game's `.fst` archives hold the same file, the one first by name is read, on every
  system, as Windows lists them. A loose file still comes before any archive.
- **Redux HD.** The HD pack keeps at most 128 of its archives open at once, so a long session can't run out of the
  files the system lets a game open and lose HD art for what it shows later.

### Mission Editor

- The Mission Editor from the MechCommander Gold CD is rebuilt as a native 64-bit program (`MCEditor.exe`) on current
  MFC, in one file. It needs no MFC 4.2 DLLs, no Microsoft Jet or DAO database engine and no Visual Basic runtime, and
  registers nothing with Windows. The original registered itself as an OLE automation server on every start, though
  that server had nothing to call; the rebuild doesn't.
- The mission script writer (the original's Visual Basic `FitAbl.dll`) is rebuilt into the editor and writes the same
  `.FIT` and `.ABL` files.
- The mission database is SQLite. The first time the editor opens it, it converts `Teditor\FitAbl.mdb` into
  `FitAbl.db` next to it and uses that from then on; the `.mdb` is left untouched.
- On its first run, the editor copies its own files (the `Teditor` folder and its six sounds) from the CD, a mounted
  CD image or an old editor folder. Nothing on the CD is run, and nothing is written to the registry.
- The editor finds the game in its own folder, or in the folder given with `--data`.
- **Redux HD.** **Mission > Time of Day** sets a mission at day, dusk or night. Units see less at dusk and night, and with HD
  lighting on the game shows the mission darker. See the [manual](MANUAL.md#a-missions-time-of-day).
- **Redux HD.** **Mission > Weather** sets a mission in clear weather, rain, a downpour, light snow, snow or a
  blizzard. With WEATHER on, the game rains or snows on the mission; in a match whose every player's game has it, the
  weather changes play too. See the [manual](MANUAL.md#a-missions-weather).
- **Redux HD.** Match maps for Redux HD: the computer's units on Team 1, Team 2 or a third side (coming in at a time,
  or kept for a script), structures and turrets on any of them, up to 65,536 turrets and 232 units; **Mission > Third
  Side**, **Time Limit**, **Match Options** and **Preview in Redux HD**; the counts and what the map needs in the status
  bar. Saving draws the map's briefing map and minimap in Redux HD's look, and the distribution file packs them. See
  the [manual](MANUAL.md#match-maps-for-redux-hd).
- A crash writes a stack trace and `MCEditor.dmp` beside the exe instead of showing a dialog.

---

## Bug Fixes

### Crashes and Hangs

- Clicking, moving or jumping toward a point past the edge of the map, or a missed shot landing off the map, no longer
  reads and writes memory outside the map.
- A missing target, owner, pilot or appearance no longer crashes combat, the interface, the briefing or the mission
  results.
- An artillery strike, explosion, fire or train meeting an object without a type no longer hangs the game.
- A train derailing and splitting in two no longer crashes, and neither does a map with 64 trains.
- A team tracking more than 200 contacts no longer overruns memory.
- A unit looking for targets among more enemies than its mission script's list holds no longer overruns memory;
  the list takes the nearest that fit. A long match on the Starbase, whose Renegades hold about 400 objects, could
  reach it (OB-276).
- A route longer than the pathfinder allows for no longer overruns memory.
- More than 100 timers running in the menus no longer overruns memory.
- Damaged or hand-made game files (missions, maps, tile sets, pictures, fonts, sounds, saves, sprite and archive
  files) are checked as they load. One the game can do without is skipped, and a save it can't read stays in the list
  without its details. A mission it can't play ends with a message saying which file is wrong and why. The original
  read and wrote past such files' data.
- A mission script asking for more entries than its array holds, or recursing without end, no longer overruns memory
  or the stack; the script stops with an error.
- A Hollander falling backwards from a run, or an Atlas falling backwards with its arm turned a little toward its
  target, no longer reads its pictures from past the end of its art, which lists frames it doesn't hold. The part is
  drawn from the nearest art the mech has: the fall from standing, or the arm's next facing (OB-190).
- A line said in the chat by a player the room hasn't numbered yet no longer reads past the players' colours. The name
  shows in no player's colour (OB-271).
- **Redux HD.** A match map whose ready-made force names a mech version the game doesn't have no longer ends the game
  as planning begins. The mech's standard version takes its place.

### Combat

- Rear torso hits on mechs, vehicles, elementals and turrets no longer read damage data from outside the unit.
- Units with a top speed over 999 no longer read their speed from outside the speed table.
- Neutral turrets no longer use a map column as their visibility flags.
- A turret no longer overruns its list of 8 contacts.
- Mechs whose sprites hold fewer hot spots than they have weapons no longer read past the hot spot list.
- Shots now fly to the spot they hit. In the original, bullets, laser beams and Gauss rifle (railgun) bolts flew to a
  point on the target picked by the firing weapon's mount, while the impact played where the shot hit, so hits often
  looked like misses. Damage is unchanged.
- Missiles and cannon shots that hit now fly all the way to the target at any frame rate. The original's test for a
  shot reaching its target holds at 15 frames a second; at 60 or 120, the target's sprite shifting between its
  animation frames could end the flight, and the hit landed at once, mid-flight (more than a quarter of LRM hits at
  120). At 15 frames a second or fewer nothing changes.
- A target standing still gets easier to hit as quickly at any frame rate as in the original at 15 frames a second.
  The original timed how long the target had stood by adding the frame's length at each to-hit check (a few times a
  second, and at each shot), not by the clock, so the higher the frame rate, the slower the bonus built: at 120 frames
  a second, 8 times slower than at 15 (OB-193). At 15 frames a second nothing changes.
- Above 15 frames a second, the units' pilots rethink their plans one a frame. Every 2 seconds each pilot rethinks,
  with a group of others that falls due at the same moment; the original ran the whole group on one frame, which at 60
  or 240 frames a second made that frame several times slower than the rest, a hitch five times a second in a big
  battle. A pilot now waits for a frame no other pilot rethinks on, never past the 1/15 of a second it would have
  waited in the original. Orders are taken at once, as before. At 15 frames a second nothing changes.
- A mech component that was already destroyed and then hit again, for example when its limb was blown off, no longer
  shows in its normal colour on the payload page. Its health wrapped around instead of staying at 0, so a destroyed
  Gauss rifle (railgun) could look undamaged while a destroyed ER laser showed red.
- A mech sent somewhere as it powers up, as after a repair, no longer says "I can't get through this way" when it gets
  there. When the order ended, the original gave it again from where the mech stood, and a mech that had stopped beside
  a spot it couldn't stand on found no way to it (OB-196).
- **Redux HD.** With `RepairWalkOut` in `PREFS.CFG`, a mech repaired at a repair bay walks out of it by itself, as the
  original's repair order means it to. The original powered the mech up in a way that dropped its walk out, so it stayed
  in the bay until ordered out (OB-197). Outside a match only: a match keeps the original's.
- A unit sent far no longer stops at the first doorway on its way. A long move is planned leg by leg, from doorway to
  doorway between the map's areas, and when the unit's path paused on the way (for a pivot, a mine or a group's wait),
  the original planned it again to the leg's doorway alone, and the order ended there. The computer's units finish such
  moves too (OB-272).

### Logistics and Menus

- Escape answers a yes-or-no question with CANCEL; it used to answer OK, so Escape on "Are you sure you want to exit?"
  left the game (OB-074). A message with one button still closes with Escape.
- Dragging the scroll thumb of a logistics text box no longer crashes.
- Stray text no longer follows the refit dialog's messages.
- Dropping a unit with the right mouse button when no drop slot is free no longer corrupts memory, and a unit that is
  too heavy for a slot no longer lands in a random one.
- Saving to the empty save slot no longer reads its freed name.
- Cancelling out of the network screens no longer fills the selected game with unrelated values.
- Loading a campaign that replaces a mech no longer leaves the repair screen pointing at the deleted mech.
- A vehicle crew name of 9 or more characters no longer overwrites the vehicle's speed, structure and armor.
- Empty inventories, and items with fewer copies than their count, no longer crash the inventory.
- The briefing no longer crashes on a mech without a pilot or engine, or on a missing movie.
- The briefing's operation movie plays once, from its start, however quickly it is clicked again. In the original, a
  second click on OPERATION BRIEFING before the movie began, or one while it played, stopped it and left the operation
  picture, and MISSION BRIEFING clicked just after it flipped back to the movie (OB-191).
- The mission results no longer crash without a best pilot, and no longer overflow when they find more pilots than they
  made room for.
- With two or more campaigns, the campaign name is no longer garbage.
- The purchase and repair tickers no longer show garbage text.
- The marks of a fourth or later drop zone no longer overwrite the drop zone data.
- Fixed several memory leaks in the logistics screens.
- A save, the game's own between missions or one you make, is written beside the old save of its name and replaces it
  only once it is all on the disk. A save that fails, or a crash or power cut while it's written, leaves the old one
  as it was, and the game no longer says the game was saved when a write came up short (OB-200). The original wrote
  the file afresh in its place, so the old save was gone as soon as the new one began.
- A save named tpak0, tpak1 and so on loads. The original made the save's campaign file under its name beside the
  MechWarriors' files, which have those names, so one of them replaced it and the save, said to be saved, didn't load
  (OB-270).
- A campaign mission whose script is named differently from its mission file passes its results on to the next
  mission. The original saved a mission's results under its script's name and the campaign looked for them under the
  mission's, so a fan campaign's copy of a mission that kept the script of the one it copied (X-Ray Remastered's
  PARedux) lost its salvage and losses, and in Redux the next mission's load found no results and the campaign stopped
  (OB-273).
- A campaign mission that gives you a 'Mech with a MechWarrior you already have no longer crashes the next briefing
  or gives you a second copy: the 'Mech joins your 'Mech bay without a pilot. The original matched the returning
  MechWarriors by callsign, so the gift overwrote yours when yours was in the force, and the force's pilots each moved
  one place, the last past the list (OB-275). 1998's campaigns give no MechWarriors; fan campaigns do (Prometheus
  gives BURNOUT twice).
- A save file far longer than any the game writes (damaged, or made up) is refused before it's read. The original copied
  the whole file into memory to check it, whatever its length (OB-201).
- The settings are written beside prefs.cfg and replace it only once they are all on the disk, so a power cut or a full
  disk as you press ACCEPT leaves the old settings as they were (OB-245). A prefs.cfg that can't be read starts the game
  with every setting at its default. The original emptied the file before writing it again, and checked none of the
  writes; a file left empty or cut short then stopped the game from starting until it was deleted.
- **Redux HD.** The menus are remade, and the 1998 screens are gone with these bugs of theirs:
  - A component picked up with the right mouse button could be lost when it couldn't be mounted (OB-079).
  - Ticker text wider than the ticker never scrolled (OB-072). The ticker is gone: the hint line and the players' row
    do its jobs.
  - Clicking the mission results' scroll bar scrolled to about 15 pixels below the click (OB-057).
  - The purchase screen's chat button stopped blinking for new messages (OB-096).
  - The Ctrl+Alt resource cheat on the purchase and repair screens never fired (OB-077).
  - A key typed after a shorter text brought back what a longer one had left past its end (OB-161).
  - Backspace left the deleted character on screen until the next one was typed.
  - An over-long centred line of briefing text showed its last character twice.
  - Dragging the internal structure or engine slider left only redrew its knob after the repair.
  - Logistics widgets leaked a little memory when destroyed, and the vehicle pane each time it was redrawn.
- Refitting a mech assigns its critical slots as intended. This changes how the game plays, because a component is
  lost with the location that holds it.
  - Large weapons are spread over the side torsos and arms. The original put nearly all of them in the left arm, so
    losing that arm took most of a mech's firepower with it (the bug fixed by the community "left arm" patch).
  - Each jump jet takes one slot, in the leg with fewer jets. The original miscounted the jets and put each one in
    every empty slot of a leg.
  - A weapon is never put in a full location. The original wrote it over the first slot of the next location.
  - The Rail Gun and Light Gauss Rifle get a critical slot. The original took them for equipment and gave them none.
    They still fired, but critical hits and losing their location never destroyed them, their fire arc ignored the
    torso's turn, and each shot read its starting point from outside the mech's body locations.

### Mission Scripts

- A prison filled by a script in a mission without pilots is left empty instead of holding an invalid pilot.
- Pilot wounds past 6 no longer read past the wound table.
- An unterminated string, or a character above 127, no longer runs past the script compiler's buffers.
- The script debug log stops when it is full instead of overrunning memory.

### Multiplayer Fixes

- A sixth player no longer breaks the player lights in the network lobby.
- A message from an unknown player no longer crashes the game.
- Session and player names are always terminated, and unused message bytes are cleared instead of sent as garbage.
- Message timing no longer breaks every few minutes on modern PCs, whose timers count much faster than 1999's.
- Other players can no longer write files on your computer. The original's file transfer, which the game never used,
  is gone, and a mission name another player sends must name a file inside the game's folders.
- Only the host (and the game's server) can run the game: set up and start the session, change teams, resource
  points, tech bases or the mission, start or end the scenario, and send the battle's updates. The other players send
  only their own check-ins, orders, groups, artillery and units, and can't act for someone else.
- A message that names units, slots, targets, map cells or events the game doesn't have is dropped. In the original it
  could crash the game or overwrite its memory.
- A unit firing more shots than one update message holds no longer sends its first shots twice and its last ones
  never. The other players' games replay each shot once, so the weapons' ammunition and reloading stay as the host's
  (OB-277).
- Searching for a host by address lists only that host's game. Before, any machine that answered could show up in its
  place.
- A message too big for the receive buffer is dropped. In the original it stopped every later message from arriving.
- A host can no longer make the other players' games quit by announcing more players than a session holds: the extra
  player is left out.
- The host turns away floods of connections, drops connections that never join, and answers only so many LAN searches
  each second, so it can't be used to flood another machine.
- The host takes one player from each joining computer, with a name its messages can carry, and passes on no message
  bigger than the game's own. Before, one computer could fill the room with players, add one every game left out, or
  send messages big enough to get a slower player dropped.
- An in-mission chat message too short to hold its text, or from a player who has just left, no longer crashes the
  game.
- **Redux HD.** The game that takes a match over from a host that dropped out no longer sends every battle update it
  hadn't sent since the match began, one a frame, before settling into the usual few a second: ten minutes in, that
  was an update every frame for up to 12 seconds (OB-194).
- **Redux HD.** A map with no time limit (Arena, Capture Base, Many Bases, Swamp Rat and others) no longer shows the
  time limit of the map loaded before it in the room, for the host and the other players. The battle always played by
  its own mission's limit (OB-195).
- **Redux HD.** In a match's briefing, a unit dropped on one of your own filled slots and refused as too heavy no longer
  leaves the unit that was there in the other players' drop. It leaves the drop on every machine, as it always did on
  yours, so the match starts with the same forces everywhere (OB-199).
- **Redux HD.** In a match's briefing, a vehicle in the drop taken out of the force on the 'MECH BAY leaves the other
  players' drop too. The original told them only of a 'Mech, so their games kept the vehicle and the match started with
  different forces (OB-198).
- **Redux HD.** The host checks that every player has the same mission and game data as its own, so players whose
  files differ no longer start a match that drifts apart. The original only checked that the mission file was there.
  Each game sends a hash of the mission's files (its scenario, script, map and purchase list) and of the data every
  match plays by (the game system, components, objects, pilots, units and scripts), as the game finds them, loose files
  first; never the art, sounds, movies or HD pack. A player whose data differ is named on the session screen and the
  mission isn't loaded, as for a player without the file. A player whose game sends no hash (an older one) is named
  and plays.
- **Redux HD.** A host that drops out of a match just as the battle updates' numbers come round from 65,535 to 0
  (about every 44 minutes with 256 units) no longer leaves another player's units standing still for the rest of it: a
  game that missed the old host's last update takes the new host's (OB-274).

### Graphics and Text

- Drawing shapes wider than the screen, empty images, lines that round outside the view, or damaged image data no
  longer hangs or overruns memory.
- The right edge of some sprites no longer draws one pixel onto the next row.
- Laser beams without a target position are no longer drawn from a random point.
- Long mission briefing text, help text and rank names no longer run past their buffers.
- Chat from an unknown player takes the first player's colour instead of crashing.
- A mech icon part for a location without armor no longer divides by zero when it picks its colour. It shows red, as
  in the original.
- The health bar over popup turrets and gates is green, yellow and red again instead of black.
- Buildings, trees, mechs and vehicles scrolled into view from any edge are drawn from the first frame any of them
  reaches the screen, instead of appearing once much of them is already on it (OB-192). The original measured an
  object it hadn't drawn yet as a small box at its foot, and drew a stretch of map's trees and buildings only once a
  corner of that stretch was on the screen.
- **Redux HD.** A tree a mech knocks over no longer vanishes for a moment as it starts to fall. The expansion's trees
  fall and crumble from an empty first frame, which the original's frame lock (15 a second) steps past; the fall now
  starts as it does there at any frame rate.
- **Redux HD.** In multiplayer, a guest's screen no longer freezes a mech mid-stride for three seconds when it reaches
  the end of its move, and with BRAKING a guest's mechs no longer quicken and slow their stride as they walk, braking
  for stops the host's don't make: they stop as on the host's. A mech made to wait for a unit in its way keeps its
  stride on a guest's screen too, even in its move's last few steps, and a guest's mechs no longer stop for a moment
  at a way point or a turn in a long move where the host's walk on (OB-189): the host says in its moves' messages
  whether a move ends there, and sends a mech's next steps as soon as they're planned. With an older host, guests see
  these as before.
- **Redux HD.** The HD ground on the expansion's maps (and the maps made in its colours) is the expansion's lifeless
  grey-tan, as in the original, not violet with blue specks or the original campaign's green: its HD art was coloured
  from the original campaign's palette, which the expansion's recolours.
- **Redux HD.** Sensor contacts' blips spin at the same pace at any frame rate, showing every frame of their art, and
  ping once each time round. A turret's, train car's or elemental's spun and pinged four times as fast at 60 frames a
  second, and the others' skipped frames or slowed with the frame rate.
- The game no longer jumps a quarter of a second ahead every few minutes (on a Mac every 3 minutes, on Windows every
  7). The original split the computer's clock count in two halves to time a frame, and a frame during which the count
  carried into the upper half came out far longer than it was, so the battle moved on by the most a frame may, a
  quarter of a second, at once (OB-062).
- Text shows ´ ¨ ° ¿ « » § ² º and ½, which the game's fonts listed but left blank: the marks are cut from the fonts'
  own é, ë and å, ¿ « » are made from ? < >, and the rest are drawn in the fonts' style.

### Mission Editor Fixes

- Loading the fade tables from `misc.fst` no longer overruns memory on every start.
- Loading a mission no longer crashes on an objective that doesn't load, an objective with more than three script
  rows, a unit or structure link whose object isn't on the map, an order that names a missing structure, or a mission
  without a save file. A unit whose orders don't read keeps its default orders.
- Changing an objective's value no longer leaves it pointing at freed memory.
- Saving no longer crashes on a guard or destroy order without a structure, a kill or escort order without a unit, an
  objective whose structure or unit is gone, or a Move to Area objective whose flag was erased.
- Saving no longer quits the editor without a word when `Data\Savegame` is missing, or when a file for a distribution
  file can't be opened. It also no longer writes to a path map or tactical map file that didn't open.
- The multiplayer save no longer overruns memory with a long description.
- Reading a damaged Access database no longer reads past its pages, and a column name holding a bracket no longer
  breaks the import.
- Pressing a tool's key while dragging on the map no longer leaves the view using a deleted tool.
- Changing a control structure's side no longer crashes when one of its linked buildings was erased.
- Drawing or saving after the libraries failed to load no longer uses the freed map.
- The Select Mission dialog no longer crashes on a preview picture that isn't 256 colours.
- Mission names with accented characters no longer read outside the character tables.
- A damaged tile, shape, FIT entry or order in the data no longer crashes the editor or reads past its buffers.
- Objects near the map's edges no longer write outside the map, the tactical map picture or the mission marks
  picture, and objects near the top and left edges are no longer drawn or hidden at random.
- Long words in the editor's tables, `System.cfg` and the dispatch text, and a dispatch file shorter than 256 bytes,
  no longer overrun memory.
- The pathfinding maps no longer overrun memory on maps with more than 5000 doors or very long routes.
- Packing very small or very large packets into save and distribution files no longer overruns memory.
- A side with more than four objectives no longer overruns the objectives dialog.
- Thinning a forest no longer reads freed memory, and a dock's overlay no longer comes from leftover memory.
- Every template texture is looked up when the cell map is built. In the original, the first texture missing from
  `Template.txt` broke every later lookup, so every template texture after it blocked all its cells. The cell maps now
  match the ones shipped with the game, and building twice in one session gives the same result.
- Saved files no longer carry stray memory: a map's `.fit` ends at `FITend`, the campaign file, `.sol` and `.mpk` end
  with their text, and the unused parts of the `.gmm` path map are zeros.
- The drop zone and objective marks are drawn on the logistics map picture. On Windows NT and later the original drew
  garbage pixels instead.
- More than six objectives no longer draw garbage marks, and marks near the picture's edges are clipped.
- Fixed several memory, file and handle leaks.

---

## Known Issues

These bugs are in the original MechCommander Gold. Some of these bugs are kept on purpose due to either preservation of original gameplay or due to uncertainty of the effect the change will have. Some of these Known Issues will be fixed at a later time.

### Turrets

- **Turrets snap onto their target instead of turning toward it.** Every turret has a turn rate in its data (45 or 360
  degrees per second), but a mistake in the original code makes the turret face its target at once. Fixing the turn
  alone would look worse: turrets don't wait to face their target before firing, so a turning turret would shoot out of
  its side or back for up to 4 seconds. A proper fix would also need turrets to hold fire until they face the target,
  which makes them weaker than in the original game.
- Turrets never show their damage effect. Two turret types have one in their data, but the original drops it.
- Every turret's weapons are always switched on. Turrets have a flag that switches their weapons on and off, but we
  haven't yet found where the original sets it, so Redux turns it on for every turret. Turrets fire as they do in the
  original, but if the original could switch a turret's weapons off (from a mission script, for example), Redux can't.

### Units and Combat

- Idle elementals drift toward the top-left of the map instead of wandering at random.
- Elementals that can't jump are removed when the camera scrolls away from them. This may be intended.
- Playing as the Clans, a destroyed friendly elemental counts as an enemy kill for the voice-over.
- An elemental pivoting to reverse keeps its old throttle.
- Units can be filed under the wrong terrain block.
- A player order given during an alarm is treated as an alarm response.
- Laser beams are widened in the wrong direction and can look twisted or collapse, never show their hot core colour,
  and friendly projectile lasers show enemy colours except at the tip.
- Buildings with no team belong to the player's team.
- A light wall with no damage level in its data falls to any hit.
- Capturing a prison with a seated vehicle loses every prisoner but one.
- Train cars collide with every wall, bridge and forest in their terrain block, their sounds stutter, and lightly
  damaged cars derail more often than heavily damaged ones. A train car's health bar and `getunitstatus` grow as it
  takes damage.
- Arm sprites stay mirrored once they have faced left.
- Mech leg animations drift when the frame rate drops below the animation's.
- Removing a salvageable object twice drops another from the salvage list, and the 101st hides the 100th.
- Each closed pilot status window leaks a little memory.

### AI and Pathfinding

- Long-range pathfinding can expand doors out of order and choose a costlier route.
- Diagonal steps are blocked or allowed by the mines of an unrelated tile near the map's top-left corner.
- Cells reached a second time during a search look more expensive than they are.
- Paths go through Clan mechs standing on bridges, but not Inner Sphere ones.
- Withdraw and scatter points picked near an impassable spot can be inside the blocked cell.

### Logistics and Menus

- **A damaged engine can be removed from a mech by an item repair.**
- Moving two mechs, vehicles or pilots in a row between lists can corrupt both lists.
- Removing a unit from its drop slot, or loading a campaign, can remove the wrong pilot.
- A lance holding only vehicles can show 0 tons.
- Pilots of the same rank are listed in a scrambled order in the mission results.
- Non-weapon equipment shows a range of "0.0 m".
- A multiplayer save always uses the default pilot costs.
- Small memory leaks when a multiplayer session ends.

### Interface

- With all four lances selected, the fourth isn't given the order.
- The Ctrl+Alt+G cheat (gates stay closed) also destroys the player's targets.
- About every 7 minutes one frame runs as a long 0.25-second step.
- Dragging the resize handle of a title-less window resizes the screen instead.

### Sound Issues

- **Every sound effect plays centred: stereo panning has no effect.**
- Inserting a radio message ahead of 7 queued ones drops the lowest one even though there is room.

### Multiplayer Issues

- Clients see turrets' missed shots land near the centre of the map.
- Units warp on clients more often on high ground.
- Some move messages reach the clients as garbage.
- Terrain fires of 64 seconds or more go out early on the clients.
- A client's orders only sort the units into formation when group 3 is part of the order.
- Turrets aiming at buildings aim at a random unit, or at nothing, on the clients.

### Mission Scripts (Modding)

These only matter when writing or editing mission scripts (ABL).

- Every string comparison is true.
- Numbers with an exponent (`1.5e3`) are a syntax error.
- `stopmusic` can't be compiled.
- `playwavefile` runs its second argument as the next statement.
- `orderwithdraw` leaves an extra value on the script stack.
- `setcaptureable` on a turret overwrites its last fire time, and `wasevercapturable` is true for any turret that has
  fired.
- `getmaxarmor`, `getobjectdmgpts`, `setcurrentbrvalue` and the guard, scan and mode routines compile but fail with
  "Undefined ABL RoutineKey", and `getobjectmaxdmg` returns the damage taken.
- `addprisoner` puts the prisoner in every empty slot of the prison, not just the first.
- A camera block without `MinScrollSpeed` gets a `DistanceThreshold` of 90.
- `getrepairstate` returns -2147483648 for a part that isn't a unit, or a unit with every location destroyed, so it
  passes any "below n%" test.

### Mission Editor Issues

These are in the original Mission Editor.

- **Saving a mission with a prison stops with "Object required", and one with a structure that has salvage stops with
  "Type mismatch".** So does a Guard Structure objective whose third parameter is "Yes".
- Some objective actions and structures write `.ABL` files that don't compile: an action given a parameter it doesn't
  know, a captureable Power Control, and a lookout point that uses neither a radius nor ABL.
- Allied move objectives wait for the player's force or lance instead of the allied one.
- In multiplayer scripts a Perimeter Alarm raises the general alarm twice, and its name is used as typed, so spaces or
  punctuation in it break the script.
- A secondary objective's success repeats its status line in the `.ABL`.
- The saved map's highest and lowest points are swapped.
- Every multiplayer save says the map is on Garotte, Port Arthur maps too.
- Deleting a mission in the save dialog leaves it in the database, so it comes back in the list.
- A map saved without mission data opens from the recent files list as the mission of the same name, or not at all.
- Linking a structure that wasn't linked, taking rough off with the alternate button, and objects erased with an
  overlay tool's alternate use can't be undone.
- The right-click menu opens away from the cursor, by the view's distance from the screen's corner.
- Double-clicking beside a unit opens its settings only when the unit is in the column to the right.
- Ctrl+Shift+Tab turns the Map Features palette forward, not back.
- The lower tool's alternate use is never allowed.
- The goto, circle and patrol orders show the wrong description in the order dialog.
- Transition tiles never pick their first variant when they have others.
- Colours 233 to 245 ignore the gamma setting, and the brightest colours brighten to dark ones.
- The hourglass cursor stays after a failed save.
- Some error messages are empty: a mission file missing while writing a distribution file, or a path map file that
  doesn't open.
- **Help > Help Topics** doesn't open: the help file is Windows Help (`.hlp`), which Windows 10 and 11 can't show.

### HD Lighting

- **Redux HD.** The sun doesn't shade mechs, vehicles, buildings or objects: their HD art has no lighting data yet.
