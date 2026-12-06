#include "stdafx.h"
#include "logistics/MCCoopRoom.h"

#include "MCPort.h"
#include "lib/MCFitIniFile.h"
#include "lib/MCPacketFile.h"
#include "logistics/MCMatchMaps.h"
#include "main/MCGamePaths.h"
#include "network/MCMapPacket.h"
#include "network/MCMatchFeatures.h"
#include "platform/MCFileSystem.h"

namespace
{
    /// <summary>The room packet's block that names its mission and map.</summary>
    constexpr std::string_view MultiplayerHeading = "[Multiplayer]";
    /// <summary>A room packet's lines end as 1998's do.</summary>
    constexpr std::string_view LineEnd = "\r\n";
    /// <summary>The packet of a room packet's facts (its FIT text) and of its description.</summary>
    constexpr int32_t FactsPacket = 0;
    constexpr int32_t DescriptionPacket = 1;

    /// <summary><paramref name="text"/> in capitals.</summary>
    std::string Upper(std::string_view text)
    {
        std::string upper(text);
        std::ranges::transform(upper, upper.begin(),
                               [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        return upper;
    }

    /// <summary>Every packet of room packet <paramref name="path"/>; none when it can't be read.</summary>
    std::optional<std::vector<std::vector<uint8_t>>> ReadPackets(const std::string& path)
    {
        MCPacketFile file;

        if (file.Open(path) != 0)
        {
            return std::nullopt;
        }

        std::vector<std::vector<uint8_t>> packets;

        for (int32_t packet = 0; packet < file.GetNumPackets(); ++packet)
        {
            if (file.SeekPacket(packet) != 0)
            {
                SDL_Log("Co-op room: packet %d of %s can't be read", packet, path.c_str());
                return std::nullopt;
            }

            std::vector<uint8_t> bytes(static_cast<size_t>(file.GetPacketSize()));

            if (file.Read(bytes) != static_cast<int32_t>(bytes.size()))
            {
                SDL_Log("Co-op room: packet %d of %s is short", packet, path.c_str());
                return std::nullopt;
            }

            packets.push_back(std::move(bytes));
        }

        return packets;
    }

    /// <summary>The path of the room packet named <paramref name="name"/>.</summary>
    std::string PacketPath(std::string_view name)
    {
        return GamePath(SavePath, name, MCMatchMapExtension);
    }

    /// <summary>
    /// The co-op room packet of <paramref name="mission"/>: the template's packets, its facts naming the mission and its
    /// description the mission's name; none when they can't be made.
    /// </summary>
    std::optional<std::vector<std::vector<uint8_t>>> CoopPackets(std::string_view mission)
    {
        const std::optional<std::string> facts = MCCoopRoom::PacketText(mission);
        std::optional<std::vector<std::vector<uint8_t>>> packets = ReadPackets(PacketPath(MCCoopRoom::TemplatePacket));

        if (!facts.has_value() || !packets.has_value() || packets->size() <= DescriptionPacket)
        {
            return std::nullopt;
        }

        (*packets)[FactsPacket].assign(facts->begin(), facts->end());
        const std::string description = std::format("{}{}", Upper(mission), LineEnd);
        (*packets)[DescriptionPacket].assign(description.begin(), description.end());
        return packets;
    }
}

std::string MCCoopRoom::PacketName(std::string_view mission)
{
    return std::format("{}{}", PacketPrefix, Upper(mission));
}

std::optional<std::string> MCCoopRoom::MissionOf(std::string_view packet)
{
    const size_t folder = packet.find_last_of("\\/");
    std::string_view name = folder == std::string_view::npos ? packet : packet.substr(folder + 1);

    if (name.size() > MCMatchMapExtension.size() &&
        MCPort::StrICmp(name.substr(name.size() - MCMatchMapExtension.size()), MCMatchMapExtension) == 0)
    {
        name.remove_suffix(MCMatchMapExtension.size());
    }

    if (name.size() <= PacketPrefix.size() || MCPort::StrICmp(name.substr(0, PacketPrefix.size()), PacketPrefix) != 0)
    {
        return std::nullopt;
    }

    std::string mission(name.substr(PacketPrefix.size()));
    std::ranges::transform(mission, mission.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return mission;
}

std::optional<std::string> MCCoopRoom::PacketText(std::string_view mission)
{
    MCFitIniFile missionFile;

    if (missionFile.Open(GamePath(MissionPath, mission, ".fit")) != 0 || missionFile.SeekBlock("Campaign") != 0)
    {
        SDL_Log("Co-op room: mission %.*s has no campaign block to read", static_cast<int>(mission.size()),
                mission.data());
        return std::nullopt;
    }

    const MCFitResult<std::string> map = missionFile.Read<std::string>("MapFile");
    const std::optional<std::vector<std::vector<uint8_t>>> packets = ReadPackets(PacketPath(TemplatePacket));

    if (!map.has_value() || !packets.has_value() || packets->empty())
    {
        SDL_Log("Co-op room: no packet for mission %.*s (its map file or the template %.*s can't be read)",
                static_cast<int>(mission.size()), mission.data(), static_cast<int>(TemplatePacket.size()),
                TemplatePacket.data());
        return std::nullopt;
    }

    // The template's [Multiplayer] block's lines in place of its own; the rest as it is.
    std::string text((*packets)[FactsPacket].begin(), (*packets)[FactsPacket].end());
    const size_t block = text.find(MultiplayerHeading);

    if (block == std::string::npos)
    {
        SDL_Log("Co-op room: the template %.*s has no multiplayer block", static_cast<int>(TemplatePacket.size()),
                TemplatePacket.data());
        return std::nullopt;
    }

    const size_t from = text.find('\n', block);
    const size_t to = text.find("\n[", from);
    const std::string name = Upper(mission);
    const std::string lines =
        std::format("st {} = \"{}\"{}st LongMissionName = \"{}\"{}st LongMapName = \"{}\"{}"
                    "st MapFileName = \"{}\"{}",
                    MCMissionNameKey, mission, LineEnd, name, LineEnd, *map, LineEnd, *map, LineEnd);
    text.replace(from + 1, to == std::string::npos ? std::string::npos : to - from, lines);
    return MCRoomPacketWithKeys(text, MCMapPacketKeys{.Needs = MCNeedsWords(MCCoopNeeds)});
}

bool MCCoopRoom::Write(std::string_view mission)
{
    const std::optional<std::vector<std::vector<uint8_t>>> packets = CoopPackets(mission);

    if (!packets.has_value())
    {
        return false;
    }

    const std::string path = PacketPath(PacketName(mission));

    if (ReadPackets(path) == packets)
    {
        return true;
    }

    MCPacketFile out;

    if (out.Create(path) != 0)
    {
        SDL_Log("Co-op room: %s can't be written", path.c_str());
        return false;
    }

    out.Reserve(static_cast<int32_t>(packets->size()));

    for (size_t packet = 0; packet < packets->size(); ++packet)
    {
        out.WritePacket(static_cast<int32_t>(packet), (*packets)[packet], MCPacketStorage::Raw);
    }

    if (out.Finish() != 0)
    {
        SDL_Log("Co-op room: %s wasn't finished", path.c_str());
        return false;
    }

    SDL_Log("Co-op room: wrote %s for mission %.*s", path.c_str(), static_cast<int>(mission.size()), mission.data());
    return true;
}

void MCCoopRoom::Provide(std::string_view fileName)
{
    const std::optional<std::string> mission = MissionOf(fileName);

    if (mission.has_value() && !MCFileSystem::Exists(fileName) && !Write(*mission))
    {
        SDL_Log("Co-op room: asked about %.*s, which this game can't make", static_cast<int>(fileName.size()),
                fileName.data());
    }
}
