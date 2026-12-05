#pragma once

// Port-only (Redux HD; the workspace's SPEC-editor.md, "What the map maker sees", step 7): a match map's preview,
// --preview-map NAME, which the map editor's Mission > Preview in Redux HD runs once it has saved the map. The game
// opens match map NAME (its room packet data\savegame\NAME.mpk and the mission it names) as one game with nobody
// playing: no lobby, no logistics, the mission alone as -mission's game segments load theirs. Its mission reads as a
// match's start file would carry it (main/MCMatchComputerUnits.h), the map's computer units on all three sides under
// their computer commanders, the third side under its own name, and loads with what the map needs, as its match would.
// Once its start-up is over the game is paused, the whole map shown (the original's reveal) and every unit seen, the
// camera free: it scrolls and zooms while paused. The time of day and weather are the mission's own, drawn as the
// player's HD options draw them; nothing of the player's settings is changed, and none is saved while it runs.
//
// The pause's ABORT MISSION (or Enter while paused) quits the game, with no results; RESUME lets the battle play on
// (the computer's units by their own brains, for the map maker to watch), never ending of itself. A preview is no
// play: the reports hear of none, and the updater's work waits. A map that isn't there, or that needs a feature this
// game doesn't know, is said in the log and the game ends (exit code 1) before its window opens.
//
// The map's files are read from the game folder, where the editor saves them: a copy the user folder holds of its room
// packet, its mission's files or its terrain's (which the game reads first, and may be an older one) is passed over,
// and named in the log. A map only the user folder (or the FastFiles) has is read from there.

#include <cstdint>
#include <string>
#include <string_view>

namespace MCPreviewMap
{
    /// <summary>What a preview loads in place of its mission's own file (<see cref="MissionText"/>).</summary>
    struct MCPreviewMission
    {
        /// <summary>The mission's text, as a match's start file carries it.</summary>
        std::string Text;
        /// <summary>
        /// Its computer units' orders, under their pilots' numbers in it: a whole brain parameter file, which its
        /// [Warriors] block names; empty where no unit has orders (and the block names none).
        /// </summary>
        std::string Orders;
    };

    /// <summary>
    /// The mission a preview loads in place of mission file <paramref name="path"/>'s own, <paramref name="original"/>:
    /// its lines up to its [Campaign] block, as a match's start file takes them (MCLogistics::PrepareMultiplayerScenario);
    /// then, where the map needs MCMatchFeature::ComputerUnits (<paramref name="features"/>), its computer units
    /// (MCReadComputerUnits), each side's under its computer commander, run by their own brains, from part and pilot 1 on
    /// (MCWriteComputerUnits); and the start file's [Parts] and [Warriors] counts, the latter naming the units' orders'
    /// file <paramref name="ordersFile"/> (in data\missions\warriors) where any unit has orders, the units' groups, the
    /// mission's [Campaign] block (the map's picture for the pause, which a match finds in its mission) and its end. No
    /// player's part: the preview has no player. A mission whose units (or the orders file it names) can't be read is
    /// fatal, as a match's load would find it.
    /// </summary>
    MCPreviewMission MissionText(std::string_view path, std::string_view original, uint32_t features,
                                 std::string_view ordersFile);

    /// <summary>
    /// Arms the preview of match map <paramref name="name"/> (ParseCommandLine): reads its room packet and its mission,
    /// puts the mission's text for the preview in place of its own, and its units' orders in a file of its own beside the
    /// map's (MCFileSystem::PutImage, <see cref="MissionText"/>),
    /// makes the game start it as a game segment (GlobalGameSegment), and adds the frame callback that reveals the map,
    /// frees the camera and pauses the game once its start-up is over. A map or mission that can't be found or read, or
    /// a map that needs what this game doesn't know, ends the game (exit code 1), saying why in the log.
    /// </summary>
    void Arm(std::string_view name);

    /// <summary>
    /// Whether a preview is armed: the game starts the map's mission alone (MCMission::LoadPreview), loads it as its match
    /// would (<see cref="Features"/>), never ends it of itself and quits at its end with no results; the camera zooms while
    /// paused, the pause draws nothing over the map; the reports, the updater's work and PREFS' saves wait.
    /// </summary>
    bool Running();

    /// <summary>The mission the preview plays (its room packet's MissionName); empty without a preview.</summary>
    const std::string& Mission();

    /// <summary>
    /// What the previewed map needs (MCMatchFeature bits: its room packet's Needs and its mission's weather and time of
    /// day's), which its load plays with as its match would (MCMatchOptions::Features); none without a preview.
    /// </summary>
    uint32_t Features();
}
