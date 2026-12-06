#pragma once
// Port-only (Redux HD; the workspace's SPEC-coop.md, "The room and the door"): a co-op room's packet. A room plays what
// its room packet (data/savegame/NAME.mpk) names; a co-op room's names a campaign mission, needs co-op of every game
// (MCCoopNeeds), and starts the players' logistics as 1998's Arena packet does. Each game writes it from its own data,
// byte for byte the same, in its save folder: the host as it picks the mission, a guest when asked about one it lacks.
// The room's data check then covers the mission's file and script as a match map's (MCMissionDataHash). CHOOSE MAP
// doesn't list it.
#include <optional>
#include <string>
#include <string_view>

namespace MCCoopRoom
{
    /// <summary>The start of a co-op room packet's name, before its mission's ("COOP_MIS0101").</summary>
    inline constexpr std::string_view PacketPrefix = "COOP_";

    /// <summary>The 1998 room packet a co-op room's is made from: its logistics' start (the match shop, no units).</summary>
    inline constexpr std::string_view TemplatePacket = "ARENA";

    /// <summary>The name (no folder or extension) of the co-op room packet of campaign mission <paramref name="mission"/>.</summary>
    std::string PacketName(std::string_view mission);

    /// <summary>
    /// The campaign mission co-op room packet <paramref name="packet"/> (its name, or its file's path) plays; none for a
    /// name that isn't a co-op packet's.
    /// </summary>
    std::optional<std::string> MissionOf(std::string_view packet);

    /// <summary>
    /// The text of the co-op room packet of <paramref name="mission"/> (packet 0, from FITini to FITend): the template's,
    /// its [Multiplayer] block naming the mission, its map and what it needs; none when the template or the mission
    /// can't be read.
    /// </summary>
    std::optional<std::string> PacketText(std::string_view mission);

    /// <summary>
    /// Writes the co-op room packet of <paramref name="mission"/> in the save folder, unless it is there as it would be
    /// written: whether it is there now.
    /// </summary>
    bool Write(std::string_view mission);

    /// <summary>
    /// For a guest asked about the room packet <paramref name="fileName"/> (a path, as the host sends it): a co-op
    /// room's written here when this game lacks it, so its data check finds it; anything else left alone.
    /// </summary>
    void Provide(std::string_view fileName);
}
