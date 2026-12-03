#pragma once

// Port-only (Redux HD, the fan maps): the fan-made match maps the game knows, as the table beside them gives them
// (data/savegame/fan_maps.json, which a release brings with the maps), each by its room packet's file
// (data/savegame/<name>.mpk): its name as the menus show it, its authors,
// whether CHOOSE MAP lists it (a copy of another, one that can't load and an NA twin aren't), the points the room starts
// each team with where its file's are a slip, and the fixes its text shows with (typos, and lines cut on the user's
// word), each a quote of the file's own words and what shows in its place. Also 1998's own room packets, which CHOOSE
// MAP lists before the fan maps.
// The maps' files stay as their authors made them: the room's data check hashes the room packet (MCGameDataHash), and a
// launcher's copy of the same map is found before the install's, so a fixed copy would split rooms and show the old
// text anyway. A fix whose quote a file lacks (another copy) changes nothing; a map not in the file (a player's own)
// shows as written, among the fan maps.

#include "lib/MCOptionalRef.h"

#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace MCFanMaps
{
    /// <summary>A fix: a quote of a text as its file has it, and what shows in its place (nothing: cut).</summary>
    struct MCFix
    {
        std::string Quote;
        std::string Shown;
    };

    /// <summary>A fan map as the data file gives it.</summary>
    struct MCFanMap
    {
        /// <summary>Its name as the menus show it; empty: its own (LongMissionName).</summary>
        std::string Name;
        /// <summary>Its authors as its own words credit them ("RizZen", "LnWolf666; RizZen"); empty for none named.</summary>
        std::string By;
        /// <summary>Whether CHOOSE MAP lists it.</summary>
        bool Listed = true;
        /// <summary>The points the room starts each team with, in place of its file's; none: its file's.</summary>
        std::optional<std::array<int32_t, 2>> Points;
        /// <summary>Its description's fixes, in order.</summary>
        std::vector<MCFix> Description;
    };

    /// <summary>
    /// The data file <paramref name="file"/> read, in place of any read before (none there: no fan maps, every map as
    /// written and none listed apart); why not when it can't be read (the same then).
    /// </summary>
    std::expected<void, std::string> Load(const std::filesystem::path& file);

    /// <summary>The game's data file (data/savegame/fan_maps.json); an install without fan maps has none.</summary>
    std::filesystem::path DataFile();

    /// <summary>
    /// The fan map whose room packet is <paramref name="file"/> (its name, with or without its <c>.mpk</c> and a game
    /// path's folders, case ignored); none for a map not in the data file. The game's file is read on first use.
    /// </summary>
    MCOptionalRef<const MCFanMap> Find(std::string_view file);

    /// <summary>
    /// Whether room packet <paramref name="file"/> is one of 1998's own (as <see cref="Find"/> takes it); every one is
    /// when the data file names none of 1998's (there is none, or it couldn't be read).
    /// </summary>
    bool Original(std::string_view file);

    /// <summary>
    /// Room packet <paramref name="file"/>'s description, <paramref name="lines"/> (its lines as the file has them),
    /// with its fixes: each made on the first line holding its quote, a line its fixes leave blank taken out.
    /// </summary>
    void FixDescription(std::string_view file, std::vector<std::string>& lines);

    /// <summary>
    /// Briefing <paramref name="briefingFile"/>'s text (its file's name, case ignored: a match's Clan or Inner Sphere
    /// briefing), <paramref name="text"/> as its file has it (its format codes and all), with its fixes.
    /// </summary>
    std::string FixBriefing(std::string_view briefingFile, std::string text);
}
