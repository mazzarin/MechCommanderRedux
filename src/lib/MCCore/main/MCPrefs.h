#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

class MCFitIniFile;
class MCUpdateDisk;

// The player's settings that live nowhere else, and their writing to PREFS.CFG, which MCSystemConfig reads. Port-only
// (SPEC-menus.md's stage 9, step 2): pulled out of the 1998 preferences screen (logistics/MCPreferencesMenu), which
// edited them; what PREFS.CFG holds and how it's written are unchanged. Original source: logistics\logmain.cpp.

/// <summary>The difficulty (0 easy, 1 regular, 2 hard; starts at 1). An <c>int32_t</c>: the settings edit it.</summary>
extern int32_t GameDifficulty;

/// <summary>Draws the 45-pixel sprites only (PREFS "Force45Pixel"; the GUI, camera, interface and terrain map read it).</summary>
extern bool Only45Pixel;

/// <summary>Forces the 32 MB memory settings (PREFS "Force32Mb").</summary>
extern bool Force32MB;

/// <summary>Forces the 16 MB memory settings (PREFS "Force16Mb").</summary>
extern bool Force16MB;

/// <summary>
/// Port-only: DEPLOY's briefing map shown (PREFS "DeployMap"): the player's last choice, kept between launches (the
/// user's, 27 Nov); its M and buttons save it.
/// </summary>
extern bool DeployMapShown;

/// <summary>
/// Port-only (Redux HD): the touchpad notice was shown (PREFS "TouchpadNoticeSeen"; iface/MCTouchpadNotice.h): it never
/// shows again.
/// </summary>
extern bool TouchpadNoticeSeen;

/// <summary>
/// OB-245 (fixed): writes the settings file <paramref name="target"/> (a game path: MCFileSystem::SettingsToWrite's)
/// with <paramref name="fill"/>, now, after the saves asked before (<see cref="SavePrefs"/>): made in memory, written
/// beside it under a name of its own, then put in its place durably (PutBytesDurably), so whatever stops the write,
/// the file is either all the old settings or all the new.
/// </summary>
/// <returns>Whether the new settings are in place (when not, the old are, and why is logged).</returns>
bool WritePrefsDurably(std::string_view target, const std::function<void(MCFitIniFile&)>& fill);

/// <summary>Writes <paramref name="target"/> as every setting at its default: the format alone (WritePrefsDurably).</summary>
bool WriteDefaultPrefs(std::string_view target);

/// <summary>
/// Port-only (Redux HD): the bytes of a prefs.cfg holding every setting at its default (the format alone), for the
/// game to start from when the disk takes no file of them (MCSystemConfig's OpenPrefs).
/// </summary>
std::vector<uint8_t> DefaultPrefsImage();

/// <summary>
/// Port-only: saves the settings as they are now to prefs.cfg (the settings' ACCEPT; the in-mission interface size
/// keys and the notices save through it too): its format (<see cref="PrefsVersion"/>), then only the settings that
/// differ from their defaults (<see cref="MCPrefsDefaults"/>, <see cref="MCHdSettings::Default"/>), so a missing key
/// follows the build. Port-only (Redux HD, the WIP 15 review's #6): made in memory now, then written to the disk off the
/// game's thread, one save at a time, the latest one asked (<see cref="PrefsWritten"/> tells how it went;
/// <see cref="FinishPrefsWrites"/> waits for it).
/// </summary>
/// <returns>The save's number, for <see cref="PrefsWritten"/>; 0 when none was made (a benchmark runs).</returns>
uint64_t SavePrefs();

/// <summary>
/// Port-only (Redux HD): whether save <paramref name="write"/>'s settings (<see cref="SavePrefs"/>'s number) are on the
/// disk, once its write (or a newer one written in its place, which holds them too) has ended; none until then.
/// </summary>
std::optional<bool> PrefsWritten(uint64_t write);

/// <summary>
/// Port-only (Redux HD): waits until every save of the settings asked (<see cref="SavePrefs"/>) has ended: the game's
/// quit, and a read of prefs.cfg (OpenPrefs), so it reads the latest.
/// </summary>
void FinishPrefsWrites();

/// <summary>
/// For the tests: the disk the settings are written to, made for each write on the writer's thread (the game's disk,
/// MakeDisk, without one). The writes asked before end first.
/// </summary>
void SetPrefsDisk(std::function<std::unique_ptr<MCUpdateDisk>()> make);

/// <summary>
/// Port-only: the interface size (<see cref="GInterfaceSize"/>'s percent) <paramref name="steps"/> choices of
/// InterfaceSizes on from <paramref name="size"/>, bigger for positive steps, within the choices; a size not among them
/// counts as the original's.
/// </summary>
int SteppedInterfaceSize(int size, int steps);

/// <summary>
/// Port-only: steps the interface size (<see cref="SteppedInterfaceSize"/>; the in-mission keys) and writes it to
/// prefs.cfg: AUTO steps on from the size it picks for the display (MCGuiSystem::AutoInterfaceSizeNow), and a step back
/// onto that size is AUTO again. The screen takes it at the next frame, as it follows a resized window.
/// </summary>
/// <returns>Whether the size changed (not at the end of the choices).</returns>
bool StepInterfaceSize(int steps);
