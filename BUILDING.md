# Building MechCommander Redux HD


## Requirements

- **Windows:** **Visual Studio 2026** (Community, Professional or Enterprise) with the **Desktop development with C++**
  workload, which includes the v145 toolset and the Windows SDK. SDL3 and every other library are in the repository and
  built with the solution, so nothing else needs installing.
- **Mac:** Xcode 16.3 or later, CMake, glslang and SPIRV-Cross.

## Compiling on Windows

Open `src/MCRedux.slnx` in Visual Studio 2026, select the `x64` platform and either the `Debug` or `Release`
configuration, then build the solution.

From a Developer Command Prompt:

```
msbuild src\MCRedux.slnx -p:Configuration=Release -p:Platform=x64 -m
```

The output goes to `src/build/bin/x64/<Configuration>/`:

| File           | Purpose                      |
|----------------|------------------------------|
| `MCRedux.exe`  | The game                     |
| `MCEditor.exe` | The Mission Editor           |
| `mc_tests.exe` | The test suite               |
| `SDL3.dll`     | SDL3 runtime                 |

## Compiling on macOS

The game and the test suite build for Macs with Apple silicon; the game runs on macOS 14 or later (the Mission Editor
is Windows only). The GPU renderer runs on Metal: the build compiles the HLSL shaders with glslang (dxc has no macOS
build) and translates them to Metal's shading language with SPIRV-Cross.

```
xcode-select --install
brew install cmake glslang spirv-cross
cmake -S src/mac -B src/mac/build
cmake --build src/mac/build --parallel "$(sysctl -n hw.ncpu)"
```

The output goes to `src/mac/build/`: `MechCommander Redux.app` (the game: open it, or run
`"MechCommander Redux.app/Contents/MacOS/MechCommander Redux" --data <your MechCommander Gold folder>`) and `mc_tests`
(the test suite). The source lists come from the Visual Studio projects, so a file added to them builds on macOS too.

## Version Numbers

The version (`major.minor.release.build`) is `version.json`'s first three parts with the branch's count of commits as
the build (`git rev-list --count HEAD`), the same on Windows and the Mac, and the game shows it as `0.8.1 (1879)`.
Outside a git checkout the build still works but reports build 0, and a shallow clone counts only the commits it has.
To start a new version, edit `version.json`; the build number keeps rising, which the updaters need (they install only
a higher build).

## Releases

Each release's Mac package and Windows setup are on
[the Releases page](https://github.com/mazzarin/MechCommanderReduxHD/releases), and its game files on Redux HD's
downloads host. The game updates itself from there: on Windows by running the new setup or putting the new program in
place, on the Mac through [Sparkle](https://sparkle-project.org). Updates are signed with keys kept off the repository.
A branch's commits are checked on Windows by running `.github/workflows/windows.yml` on it by hand, or by pushing them
to a `windows-*` branch, which builds and tests the game there. Each push of the fork's HD runs it too, and its build
is the one a new `windows-*` branch starts from.

## Contributing

Bug reports and pull requests are welcome here. A fix to the game itself, rather than to what Redux HD adds, belongs in
[MechCommander Redux](https://github.com/RevenantBob/MechCommanderRedux) too, so that every build of the game gets it;
its pull request template and checks apply. [CHANGES.md](CHANGES.md) lists a fix of the original's bugs as `OB-nnn`.

## Technologies

- **C++23** (MSVC `/std:c++latest`), built with **MSBuild / Visual Studio 2026** (toolset v145) on Windows and **CMake**
  with Xcode on the Mac
- **SDL3** for windowing, input, audio and timing
- **SDL3's GPU renderer** (Vulkan where available, Metal on the Mac) to draw the game, the HD art, the light and the
  weather
- **TCP/UDP sockets** in place of DirectPlay for multiplayer
- A built-in **Smacker** video decoder for the original movies, and **dav1d** for the HD ones (AV1)
- **RmlUi** and **FreeType** for the remade menus
- **mimalloc**, the game's memory allocator
- The HD pack: **libdeflate** (its archives), **bc7enc_rdo** (its textures), **dr_flac** (its sound) and **xxHash**
- Updates: **Sparkle** (the Mac app), **libsodium** (signatures and hashes), **JSON for Modern C++**, **miniz**'s zip
  reader and **HDiffPatch**'s patcher, over the systems' own HTTPS (NSURLSession, WinHTTP)
- The Mission Editor: **MFC** (linked statically), as the original editor used, **SQLite** for its mission database in
  place of Microsoft Jet/DAO, and **miniz** to unpack its files from the CD's InstallShield setup

## Project Layout

| Path                          | Contents                                                           |
|-------------------------------|--------------------------------------------------------------------|
| `src/lib/MCCore/`             | The reconstructed game, with folders mirroring the original source |
| `src/lib/MCCore/platform/`    | The SDL3 platform layer (display, input, audio, files, network)    |
| `src/apps/MCRedux/`           | The game executable and the test suite                             |
| `src/apps/MCEditor/`          | The Mission Editor                                                 |
| `src/res/ui/`                 | The remade menus' screens, styles and art                          |
| `src/mac/`                    | The macOS build (CMake) and its shader translator                  |
| `src/installer/windows/`      | The Windows setup                                                  |
| `src/lib/`                    | The libraries above, each in a folder named with its version       |
| `HD_AUDIO.md`                 | The HD audio pack's layout, for pack makers                        |
