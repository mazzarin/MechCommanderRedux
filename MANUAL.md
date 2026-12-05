# MechCommander Redux HD: the Manual

How to install and run Redux HD, what its options do, how a launcher sets up a match, and the Mission Editor. The
[README](README.md) has the short version.

- [The HD Options](#the-hd-options)
- [Running the Game](#running-the-game): [Installing](#installing), [Command-Line Options](#command-line-options),
  [Premade Matches](#premade-matches), [Saves and Settings](#saves-and-settings)
- [Reports](#reports)
- [Mission Editor](#mission-editor): [A Mission's Time of Day](#a-missions-time-of-day),
  [A Mission's Weather](#a-missions-weather), [Match Maps for Redux HD](#match-maps-for-redux-hd)

## The HD Options

Each is a setting in Preferences, on until you turn it off. ORIGINAL, in Preferences' HD section, puts the original's
look back.

- **HD art.** The units, buildings, trees, ground, effects, menus, briefing maps and movies, drawn again larger from the
  original's own pictures and checked against them. HD ART SIZE picks a smaller set for computers with less memory.
- **Light.** Shots, fires and explosions light the ground around them. Dusk darkens a mission, and night darkens it
  further, the mechs' and vehicles' headlights on. Shadows darken the ground instead of covering it in black, the sun
  shows the ground's bumps and slopes, clouds' shadows drift over the battlefield, and forests sway in the wind.
- **Weather.** Rain, downpours with thunder and lightning, light snow, snow and blizzards. Puddles gather and feet
  splash in them, the rain catches the lights at dusk and night, and the snow settles as the mission goes on. A mission
  has the weather its map maker set, or every mission has the weather you choose.
- **Motion.** Walking mechs and the scrolling view move smoothly instead of a whole pixel at a time, and mechs turn
  smoothly. BRAKING (it changes play) has mechs brake to a halt through the stopping art the original drew, instead of
  stopping dead.
- **Effects.** Flecks, debris, smoke, embers, splashes and wakes. The biggest blasts shake the screen. Mechs leave
  footprints where they step, and more prints and craters stay.
- **Sound.** The music, effects and voices, cleaner, the voices heard over the battle; rain and thunder.

## Running the Game

### Installing

The installers aren't signed yet (by an Apple developer account, or a Windows code signing certificate), so macOS and
Windows stop them the first time. Nothing is wrong with them: they stop any program that isn't signed.

**On a Mac**, the [download](README.md#download)'s `.pkg`:

1. Double-click the `.pkg`. macOS stops it: *"MechCommander-Redux-....pkg" Not Opened*. Click **Done**. Don't click
   **Move to Trash**, and don't press Return: that deletes the installer.
2. Open **System Settings**, click **Privacy & Security**, scroll down to **Security**, and click **Open Anyway** next
   to the installer. Click **Open Anyway** again, and type your Mac's password if it asks.
3. In the installer, click **Continue**, then **Agree**. Leave **Redux HD art, sound and movies** ticked for the HD
   pack, or untick it. Click **Install** and type your Mac's password. It puts the **MechCommander Redux HD** folder in
   Applications.
4. Open Applications, then **MechCommander Redux HD**, and double-click **MechCommander Redux HD**. The first time, a
   small window shows the game's files downloading, then the main menu opens.

**On Windows**, the download's `-setup.exe`:

1. If your browser says the file isn't commonly downloaded, keep it (in Edge: **...**, **Keep**, then **Show more**,
   **Keep anyway**).
2. Run it. Windows shows *Windows protected your PC*: click **More info**, then **Run anyway**.
3. Choose **Download it**, or **Use my copy of MechCommander Gold** and its folder (the one containing `SYSTEM.CFG`).
   Leave **Redux HD art, sound and movies** ticked for the HD pack, or untick it. Click **Next**, then **Install**; the
   setup downloads the game's files before it finishes.

If Windows says *Smart App Control blocked* the setup instead, there's no Run anyway: Windows 11's Smart App Control
runs only signed programs. It runs with Smart App Control off (Windows Security, **App & browser control**, **Smart App
Control settings**, **Off**), but older versions of Windows 11 can't turn it back on without resetting Windows, so that
choice is yours.

Or [build it](BUILDING.md), then either put `MCRedux.exe` and `SDL3.dll` in your MechCommander Gold folder, or run it from
anywhere with `--data` (see below). A build you make yourself reads the game's files only; it never changes them.

The HD pack is a folder named `HD` in the game folder. One in your user folder (see [Saves and
Settings](#saves-and-settings)) is used instead, if there is one.

The game looks for its data in the first of these folders that contains `SYSTEM.CFG`:

1. The folder given with `-d` / `--data` (if it has no game, it shows an error listing every folder it tried)
2. The current folder
3. The folder `MCRedux.exe` is in
4. The folder chosen or found last time
5. On a Mac, a copy of the game (`SYSTEM.CFG` beside `MCX.EXE`) beside the app, in `/Applications` or `~/Applications`
   (including inside a Wineskin, Porting Kit or Kegworks app) or in a CrossOver bottle

If it finds several copies, or none, it asks which folder to play and remembers the answer. Hold Option (⌥) as the Mac
app opens to choose again.

### Command-Line Options

```
MCRedux.exe [-d|--data <install folder>] [--user <save folder>] [game options]
```

| Option                     | Description                                                              |
|----------------------------|--------------------------------------------------------------------------|
| `-d`, `--data <folder>`    | Your MechCommander Gold installation (the folder containing `SYSTEM.CFG`) |
| `--user <folder>`          | Where saves, preferences and temporary files go                          |
| `-h`, `--help`             | Shows the list of options                                                |
| `--preview-map <name>`     | Opens the multiplayer map `<name>` (`.mpk`, without folder or extension) as the map editor's Preview does: one game with nobody playing, paused once it starts, the whole map shown with every unit, the camera free to scroll and zoom. RESUME lets the computer's units play; ABORT MISSION (or Enter while paused) quits, with no results. The game folder's copy of the map is read over the save folder's. |

The original game's own options are passed through unchanged:

| Option            | Description                                                         |
|-------------------|---------------------------------------------------------------------|
| `-mission <n>`    | Starts mission segment `n` directly, skipping the logistics screens |
| `-load <file>`    | Loads a saved game                                                  |

For example:

```
MCRedux.exe --data "C:\Games\MechCommander Gold"
```

### Premade Matches

A launcher (or a script) can set up a multiplayer match before anyone starts the game, so nobody has to pick the
mission, drag names onto teams or type resource points. Start the host with `-host` plus the match, and each other
player with `-join` and the `-player` name the host's `-slot` entries use:

```
MCRedux.exe -host 28800 -player Alice -session "Match42" -maxplayers 4 ^
  -matchmap desert_duel -team1rp 20000 -team2rp 15000 -team1tech is -team2tech clan ^
  -slot Alice 1 0 -slot Bob 1 1 -slot Carol 2 0 -slot Dave 2 1

MCRedux.exe -join 192.168.1.10:28800 -player Bob -session "Match42"
```

The players wait in the session screen. When every player named by a `-slot` has joined, the host checks that they are
exactly the roster and that every machine has the mission file, then takes everyone straight to the mech bay, with the
mission, points, tech bases and teams set. Guests need no extra options.

| Option (host only)                    | Description                                                                          |
|---------------------------------------|--------------------------------------------------------------------------------------|
| `-matchmap <name>`                    | The multiplayer mission (`.mpk`), without folder or extension. Every player needs the same file in the same place. |
| `-team1rp <n>`, `-team2rp <n>`        | Resource points for **each player** of the team (the session screen's figure is a team's pool, shared out among its players). Without them the mission file's figures are kept. |
| `-team1tech <is\|clan>`, `-team2tech <is\|clan>` | The team's tech base. Without them the mission's are kept. |
| `-slot <player> <team> <slot>`        | Puts the player named `-player` on team 1 or 2, in slot 0 to 2 (the slot decides the player's drop zones). One per player, up to six. |
| `-matchweather <weather>`             | The match's weather: `clear`, `rain`, `downpour`, `lightsnow`, `snow` or `blizzard`. Without it (or with `mission`), the mission's own. It changes play as [A Mission's Weather](#a-missions-weather) says. |
| `-matchtime <time>`                   | The time of day every player sees: `day`, `dusk` or `night`. Without it (or with `mission`), the mission's own. Units see as far as in a mission set then: at dusk 0.8 of the day's sight, at night 0.6 (or 0.5 with the [lights](#a-missions-time-of-day), when every player's game has them). |
| `-matchbraking <on\|off>`             | Whether mechs brake to a halt. Without it (or with `prefs`), the host's `MechBraking`. |
| `-matchartillery <on\|off>`           | Off: commanders get no artillery strikes. On (the original's) without it. |
| `-matchprobes <on\|off>`              | Off: commanders get no sensor probes or camera drones. On without it. |
| `-matchsensors <on\|off>`             | Off: units find their foes by sight alone: no unit's or sensor tower's sensors (a commander's sensor probe still senses). On without it. |
| `-matchmines <on\|off>`               | Off: no mines: the map's minefields are cleared and mine layers lay none. On without it. |
| `-matchpilot <rank>`                  | The most skilled pilot for hire: `elite` (the original's, without it), `veteran`, `regular` or `green`. |
| `-matchlrms`, `-matchsrms`, `-matchthunderbolts`, `-matchppcs`, `-matchlasers`, `-matchpulselasers`, `-matchflamers`, `-matchautocannons`, `-matchgauss`, `-matchmachineguns`, `-matchlongtoms` `<on\|off>` | Off: no weapon of that family, Inner Sphere's or Clan's (SRMs with Streaks, autocannons with Ultras and LB-Xs, Gauss rifles with the Rail Gun, Long Toms with the Sniper): none sold, a mech comes without them (their tonnage free for others, its price that much less), a vehicle carrying one isn't sold, and every unit dropped loses any it still has. On without it. |

The players in the session must be exactly the ones named, and the host must be among them. If one is missing, an extra
player joined, the host lacks the `.mpk`, or a guest says it lacks it (or doesn't answer within 15 seconds), the host
stays in the session screen with a log message and can start by hand. A locked mission keeps its own points and tech
bases. The game checks only that each player has a file of the mission's name, not that it is the same file, so a
launcher should check the files match.

The host picks the same options in the game, under the room's **MATCH OPTIONS**, and a host started with them but no
`-matchmap` opens the room with them chosen. Each is played only if every player's game has it: every build says what
it has when the session screen opens (and when asked for a mission file), the host passes on what each said, and while
a player's game lacks an option, the match plays the mission's own (braking off; artillery, probes, sensors, mines,
elite pilots and every weapon on) and every player's MATCH OPTIONS names the players whose games lack it. A game that
says nothing, as the original's, lacks them all. A player with WEATHER or HD LIGHTING off still sees the original's
clear day.

### Saves and Settings

Without `--user`, saves and preferences go to your user profile, in `%APPDATA%\MechCommander Redux\` on Windows and
`~/Library/Application Support/MechCommander Redux/` on a Mac, so they never touch the game folder.

## Reports

The game can send short reports of how it runs, to make it run well on more computers. It tells you the first time it
starts (or, where the law requires it, asks you first); REPORTS, in Preferences, turns them off.

- **What:** the computer (its model, processor, graphics, memory and system version), the window and settings, how
  smoothly missions and matches ran, and crashes with what led up to them.
- **When:** after each multiplayer match, and after missions: the first, then at most once a week, and the first after
  an update.
- **Anonymous:** under a random ID your copy of the game makes, with no names, paths, saves, chat or addresses. The
  server keeps the country a report came from, never the IP address.

## Mission Editor

`MCEditor.exe` is a 64-bit recreation of the **MechCommander Mission Editor**, the tool that came on the MechCommander
Gold CD for making your own maps and missions. It works like the original, but runs on modern Windows without any of
the old components the original needed: no MFC 4.2 DLLs, no Microsoft Jet or DAO database engine, no Visual Basic
runtime, and nothing to register with Windows. Everything it needs is built into the one `.exe` file. Redux HD's Windows
setup installs it beside the game.

The editor is optional. You don't need it to play the game.

### What You Need

1. **MechCommander Gold installed on your PC.** The editor uses the game's own art, terrain and settings, so it works
   inside the game's folder, just as the original editor did.
2. **One of these**, so the editor can get its own files (its templates, tables and mission database) the first time
   you run it:
   - the **MechCommander Gold CD** in your CD/DVD drive,
   - a **disc image of the CD** (an `.iso` file), or
   - a folder where the **original Mission Editor** was installed in the past.

You only need the CD (or the image, or the old folder) once. After the first run, the editor has everything it needs.

### Setting Up the Editor

**Step 1: Find your MechCommander Gold folder.** This is the folder that contains the files `SYSTEM.CFG` and `MCX.EXE`.

**Step 2: Put the editor in that folder.** The Windows setup already has. Otherwise copy `MCEditor.exe` into the
MechCommander Gold folder, next to `SYSTEM.CFG`. `MCEditor.exe` doesn't need any other files next to it.

> If you'd rather keep `MCEditor.exe` somewhere else, you can, but then you have to tell it where the game is each time
> you start it, with `--data` (see [Editor Command-Line Options](#editor-command-line-options)).

**Step 3: Get the CD (or the image) ready.**

- **With the CD:** put it in the drive before you start the editor.
- **With an `.iso` file:** double-click the `.iso` file in Windows Explorer, or right-click it and choose **Mount**.
  Windows opens it as if it were a real CD, under a new drive letter in **This PC**.
- **With an old editor folder:** there's nothing to prepare. You'll choose the folder in the next step.

**Step 4: Run the editor for the first time.** Double-click `MCEditor.exe`. The first time, the editor notices that its
own files are missing and opens a window called **Mission Editor Setup**, asking where to copy them from:

- If the CD or a mounted `.iso` is there, the editor finds it by itself and fills in its drive (for example `D:\`).
  Just click **Install**.
- Otherwise, click **Browse** and choose either the CD's drive, or the folder where the original editor was installed
  (the one with a `Teditor` folder inside it; choosing the `Teditor` folder itself works too). Then click **Install**.

It only takes a moment. When it's done, the editor starts normally, and you won't see the setup window again.

Nothing on the CD is run: the editor reads its files straight out of the Mission Editor setup package on the CD
(`MCEDSETP\DISK1`), and checks each one as it unpacks it. Nothing is written to the Windows registry for this either.

### What the Editor Changes in Your Game Folder

- It adds a **`Teditor`** folder with the editor's own files (23 files: templates, tables, the starting inventories,
  the unit "brain" templates and the mission database).
- It adds **six small sound files** to `Data\Sound`: the clicks and sounds the editor plays.
- When you save your work, it writes your **maps and missions** into `Data\Terrain` and `Data\Missions`, just like the
  original editor.

It never replaces a file that's already there. If you want to be safe, make a copy of your MechCommander Gold folder
before you start making missions.

The first time the editor opens its mission database, it converts `Teditor\FitAbl.mdb` (the original's Microsoft Access
file) into a new file, `FitAbl.db`, next to it, and uses that from then on. The original `FitAbl.mdb` is left untouched.

### A Mission's Time of Day

**Mission > Time of Day** sets a mission at **Day**, **Dusk** or **Night**. Missions are set by day until you change it,
as every mission of the original is.

- **Sight.** At dusk units see 80% as far as by day, at night 60%. This works in the original game too; Redux HD plays
  the night with its lights (below).
- **Look.** With **HD LIGHTING** on (in Preferences' HD section), a dusk mission shows darker, and a night one dark with
  the mechs' and vehicles' headlights on. HD LIGHTING's **DUSK** and **NIGHT** show their own time whatever the
  mission's. With HD LIGHTING off, or the CPU drawing (**SOFTWARE**), a night is dark too: the world is dimmed through
  the original's own darkening tables (the pause screen's), and a lit unit's headlight shows the ground it lights as
  drawn, with a fainter beam from its lamp. The original game shows every mission by day.
- **Multiplayer.** A match's host can show another time of day to everyone, under **MATCH OPTIONS** (or with
  `-matchtime`), when every player's game has it, and units then see as far as in a mission set at that time (by day as
  far as by day, even in a night mission).
- **Lights.** At night (a night mission, or a match at night when every player's game has them) units see half as far
  as by day all round, and a lit mech's or vehicle's headlight shows the ground ahead of it to 85% of the day's sight;
  the enemy sees a lit unit from as far, as it sees a unit that fires. **LIGHTS** (N, on the CONTROLS screen) turns the
  selected units' headlights off, or on again: a dark unit is seen only where the enemy sees round itself or lights up.
  Sensors find dark units as ever, and the computer's units keep their lights on. Units see this way whatever the
  player's HD options.

For a mission's `.FIT` file, the editor writes this for dusk or night (by day, neither):

```
[GameScale]
...
l[256] VisualRangeTable =
	2,2,2,2,2,2,2,2,5,5,6,6,8,8,10,10,
	...

[Environment]
st TimeOfDay = "Night"
```

- `VisualRangeTable` replaces, for this mission, the game system's (`data\missions\gamesys.fit`): how many tiles a unit
  sees around it, by the height level of the ground under it. Write all 256 entries; the original game reads a shorter
  table on past its end.
- `[Environment]`'s `TimeOfDay` is `Day`, `Dusk` or `Night` (in any case). Without it, or with any other name, the
  mission is by day. The original game skips the block.

### A Mission's Weather

**Mission > Weather** sets a mission in **Clear** weather, **Rain**, a **Downpour**, **Light Snow**, **Snow** or a
**Blizzard**. Missions are clear until you change it, as every mission of the original is.

- **Look.** With **WEATHER** on (in Preferences' HD section), it rains or snows on the mission, a downpour with thunder,
  the snow settling as the mission goes on. WEATHER's **RAIN**, **SNOW** and other choices show every mission in that
  weather whatever its own. The original game shows every mission under a clear sky. On a computer that can't draw a
  snowfall at the screen's rate, its farthest flakes fall as specks instead, and as flakes again once there's time.
- **Multiplayer.** A match's host can pick another weather for everyone under **MATCH OPTIONS** (or with
  `-matchweather`, see [Premade Matches](#premade-matches)) when every player's game has it; left at **MISSION'S**, the
  mission's own shows.
- **Play.** In a match whose every player's game has it, the weather the match plays (the host's, or the mission's own)
  changes play. Everywhere else (single-player missions too) it changes nothing: units see, move and fight as under a
  clear sky. The first row is the original's, the clear sky's:

  | Weather              | Flames burn | A fire catches what it touches | Hit chance at long range | Sight | Piloting checks | Vehicles' speed |
  |----------------------|-------------|--------------------------------|--------------------------|-------|-----------------|-----------------|
  | Clear (the original) | 100%        | 10% of the time                | same                     | 100%  | same            | 100%            |
  | Rain                 | 60%         | 5%                             | same                     | 100%  | 5 points harder | 95%             |
  | Downpour             | 30%         | 2%                             | 5 points less            | 80%   | 10 points harder | 90%             |
  | Light snow           | 80%         | 8%                             | same                     | 100%  | 5 points harder | 95%             |
  | Snow                 | 60%         | 5%                             | same                     | 90%   | 10 points harder | 85%             |
  | Blizzard             | 40%         | 3%                             | 5 points less            | 70%   | 15 points harder | 75%             |

  - **Flames burn** for that share of the mission's burn time, so fires die out sooner.
  - **A fire catches** a tree, building or anything else that burns, each time it touches one, that share of the time:
    in rain, half as often as under a clear sky.
  - **Hit chance at long range:** a shot at a weapon's long range loses that many points of its chance to hit; nearer
    shots are as before.
  - **Sight:** units see that share as far (after the time of day's cut). Sensors see as far as ever.
  - **Piloting checks** are that many points (out of 100) harder, so a mech is likelier to fall when a hit to its legs
    or gyro, or a jump's landing, calls for one.
  - **Vehicles** drive at that share of their speed.

For a mission's `.FIT` file, the editor writes this for any weather but a clear sky (for that, nothing):

```
[Environment]
st Weather = "Rain"
```

- `Weather` is `Clear`, `Rain`, `Downpour`, `LightSnow`, `Snow` or `Blizzard` (in any case). Without it, or with any
  other name, the mission is clear. The original game skips the block.
- A mission set at dusk or night too has its `TimeOfDay` in the same block. Write a single `[Environment]` block: the
  game reads only the first.

### Match Maps for Redux HD

On a multiplayer map the editor makes maps with what Redux HD's matches have beyond 1998's: more turrets, the
computer's units, a third side, and the mission's weather and night.

- **Units.** The **Units** tab works on a match map as on a single-player one. Each unit goes on **Team 1**, **Team 2**
  or the third side, with its pilot, brain, orders and group. A unit can come in later (**Comes in at** a time, when
  the mission's script brings it in) or stay out of play for your own script to bring in; **Unit Settings** shows its
  number in the match, for your scripts. Structures and turrets go on Team 1, Team 2, the third side or **Neutral**.
- **Mission > Third Side** names the third side (**Renegades** until you type another, such as "Pirates") and sets
  whom it fights: **Both teams**, or alongside **Team 1** or **Team 2**.
- **Mission > Time Limit** sets the match's time limit in minutes (0 for none), for the mission and its room alike. It
  was on **Settings--Team 1**.
- **Mission > Match Options** sets the value each row of the room's **MATCH OPTIONS** starts at (BRAKING, ARTILLERY,
  PROBES, SENSORS, MINES, MOST SKILLED PILOT and each weapon family), or leaves it to the host (**HOST'S CHOICE**). The
  host can still change any of them.
- **The status bar** names the mission's time of day and weather and, on a match map, counts its units and turrets and
  says what it needs: **ANY GAME** for a map every game plays, or what a player's game must have to join its room, such
  as **REDUX HD: TURRETS, UNITS, WEATHER**.
- **Limits.** A match map takes up to 65,536 turrets, 232 of the computer's units (with the players' 24, 256 in all)
  and three drop zones a team. A map that needs nothing of Redux HD is still held to 1998's limits (400 game objects);
  one that needs anything isn't.
- **Saving** also draws the map's briefing map and minimap in Redux HD's look, beside its 1998 pictures
  (`Data\Terrain\NAME.log.hd` and `NAME.tga.hd`), and **File > Write Distribution File** packs them with the map. When
  they can't be drawn, the editor says why, and Redux HD shows the 1998 pictures.
- **Mission > Preview in Redux HD** saves the map, then opens it in Redux HD (`MCRedux.exe` beside the editor),
  paused, with the whole map shown and the camera free, at its time of day and weather.

For the map's room (`Data\Savegame\NAME.mpk`), the editor writes beside 1998's keys what the map needs (left out when
nothing), its time limit (left out when none) and the match options it starts at:

```
[Multiplayer]
...
st Needs = "ManyTurrets ComputerUnits ManyUnits WeatherPlay"
ul MissionTime = 1200

[MatchOptions]
st Sensors = "off"
st Pilot = "veteran"
```

and in its mission's `[Teams]` block, the third side's name when it isn't Renegades and its ally when it has one:

```
[Teams]
b AlliedTeam = FALSE
st ThirdSide = "Pirates"
st ThirdSideAlly = "Team 1"
```

### Editor Command-Line Options

```
MCEditor.exe [-d|--data <game folder>]
```

| Option                  | Description                                                                                  |
|-------------------------|----------------------------------------------------------------------------------------------|
| `-d`, `--data <folder>` | Your MechCommander Gold folder (the one containing `SYSTEM.CFG`), if `MCEditor.exe` isn't in it |

The easiest way to use it is a shortcut: right-click `MCEditor.exe`, choose **Create shortcut**, open the shortcut's
**Properties**, and add the option to the end of **Target**, for example:

```
"C:\Tools\MCEditor.exe" --data "C:\Games\MechCommander Gold"
```

### Troubleshooting the Editor

| What you see | What it means and what to do |
|---|---|
| *"... isn't a MechCommander Gold folder: it has no SYSTEM.CFG."* | `MCEditor.exe` isn't in your game folder. Move it there (step 2), or start it with `--data` and your game folder. |
| *"... has neither the Mission Editor's files (a Teditor folder) nor its setup ..."* | The folder you chose isn't the CD, a mounted CD image, or an installed editor. Click **Browse** and choose the CD's drive itself (for example `D:\`), or the folder that contains the old editor's `Teditor` folder. |
| *"Couldn't make ..."*, *"Couldn't copy ..."* or *"Couldn't write ..."* | Windows didn't let the editor write into your game folder. This usually happens when the game is installed under `C:\Program Files` or `C:\Program Files (x86)`, which normal programs aren't allowed to change. The best fix is to move (or reinstall) MechCommander Gold to a folder of your own, such as `C:\Games\MechCommander Gold`, because the editor also saves your missions there. Running `MCEditor.exe` as administrator (right-click, **Run as administrator**) also works. |
| You clicked **Exit** in the setup window by mistake | Nothing was changed. Start the editor again and it asks again. |
| **Help > Help Topics** (or **Help** on a right-click menu) doesn't open | The original help file uses Windows Help (`.hlp`), which Windows 10 and 11 can no longer show. This doesn't affect the rest of the editor. |
