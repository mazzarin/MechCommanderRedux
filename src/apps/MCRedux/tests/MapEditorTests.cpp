#include "stdafx.h"
#include "MCTest.h"
#include "TestGame.h"
#include "fakes/MCMemoryFileSource.h"
#include "lib/MCFile.h"
#include "lib/MCFitIniFile.h"
#include "lib/MCPacketFile.h"
#include "logistics/MCDeploy.h"
#include "main/MCGameContext.h"
#include "main/MCMatchComputerUnits.h"
#include "main/MCWeaponBans.h"
#include "network/MCMapNeeds.h"
#include "network/MCMapPacket.h"
#include "network/MCMapSettings.h"
#include "network/MCMultiPlayer.h"
#include "object/MCForces.h"
#include "platform/MCFileSystem.h"

#include <cstdio>
#include <cstring>
#include <format>
#include <fstream>

// Port-only (Redux HD; the workspace's SPEC-editor.md): the map editor's plain C++ (network/MCMapNeeds.h,
// network/MCMapPacket.h's MCRoomPacketWithKeys), which the editor builds on Windows, tested here on every platform: what
// a match map needs from what it holds, its limits and status bar words, and what it writes read back by the game's
// own readers.

// The editor's limits are the game's.
static_assert(MCMapLimit::Turrets1998 == MCMultiPlayer::MaxTurrets1998);
static_assert(MCMapLimit::Turrets == MCMultiPlayer::MaxWideTurrets);
static_assert(MCMapLimit::ManyUnits == MCMultiPlayer::MaxManyMovers);
static_assert(MCMapLimit::Units == MCMultiPlayer::MaxMovers);
static_assert(MCMapLimit::PlayersUnits == static_cast<int32_t>(2 * MCDeploy::Slots));

namespace
{
    /// <summary>The room packet the tests write, as the editor saves one (data\savegame\NAME.mpk).</summary>
    constexpr std::string_view EditedPacket = "data\\savegame\\zzedit.mpk";
    /// <summary>A time limit of 20 minutes, in seconds.</summary>
    constexpr uint32_t TwentyMinutes = 1200;
    /// <summary>The packet file's signature before the editor sums the bytes into it.</summary>
    constexpr uint32_t PacketSignature = 0xfeedface;

    /// <summary>
    /// 1998's Teditor\MPK.txt cut to its head (the editor fills it by printf: names, the time limit, the teams' points,
    /// the planet), with its own line ends.
    /// </summary>
    constexpr std::string_view PacketTemplate =
        "FITini\r\n\r\n[General]\r\nst PurchaseFile=\"netpur\"\r\nst GameStateName=\"%s\"\r\nl MissionNumber=42\r\n\r\n"
        "[Multiplayer]\r\nst MissionName=\"%s\"\r\nst LongMissionName = \"%s\"\r\nst LongMapName = \"%s\"\r\n"
        "st MapFileName = \"%s\"\r\nul MissionTime = %ld \r\n\r\n[ResourcePoints]\r\nul numPoints= %ld\r\n"
        "ul Team1Points = %ld\r\nul Team2Points = %ld\r\n\r\n[Planet]\r\nl Setting = %ld\r\n\r\n[Warriors]\r\n"
        "ul NumWarriors=0\r\n\r\nFITend";

    /// <summary>
    /// <paramref name="text"/> (a template as 1998's Teditor\MPK.txt) filled as the editor's MultiMap::writeSave fills it,
    /// for map <paramref name="name"/>: its time limit (<paramref name="seconds"/>) and points.
    /// </summary>
    std::string Filled(std::string_view text, const char* name, long seconds)
    {
        constexpr long Points = 300000;
        constexpr long Planet = 1;
        const std::string format(text);
        std::vector<char> filled(format.size() + 1024);
        const int written = std::snprintf(filled.data(), filled.size(), format.c_str(), name, name, name, name, name,
                                          seconds, Points, Points, Points, Planet);
        REQUIRE(written > 0);
        return std::string(filled.data(), static_cast<size_t>(written));
    }

    /// <summary>
    /// A room packet file as the editor's MultiMap::writeSave writes it: the header (its sum in place of the
    /// signature) and its offsets, the FIT text <paramref name="text"/>, then <paramref name="description"/>.
    /// </summary>
    std::vector<uint8_t> PacketFile(std::string_view text, std::string_view description)
    {
        constexpr uint32_t HeaderSize = 0x14;
        const uint32_t descriptionAt = HeaderSize + static_cast<uint32_t>(text.size());
        const std::array<uint32_t, 5> header = {PacketSignature, HeaderSize, HeaderSize, descriptionAt,
                                                descriptionAt + static_cast<uint32_t>(description.size())};
        std::vector<uint8_t> bytes(HeaderSize);
        std::memcpy(bytes.data(), header.data(), HeaderSize);
        bytes.insert(bytes.end(), text.begin(), text.end());
        bytes.insert(bytes.end(), description.begin(), description.end());
        uint32_t sum = 0;

        for (size_t i = sizeof(uint32_t); i < bytes.size(); i++)
        {
            sum += bytes[i];
        }

        std::memcpy(bytes.data(), &sum, sizeof(sum));
        return bytes;
    }

    /// <summary>What the game reads of a room packet, as CHOOSE MAP and the room read one.</summary>
    struct MCReadPacket
    {
        std::string Name;
        MCMatchNeeds Needs;
        std::optional<uint32_t> Seconds;
        MCMapOptions Options;
        uint32_t Team2Points = 0;
        std::string Description;
    };

    /// <summary>Packet <paramref name="packet"/> of the packet file <paramref name="packets"/> has open, unpacked.</summary>
    std::vector<uint8_t> PacketBytes(MCPacketFile& packets, int32_t packet)
    {
        REQUIRE_EQ(packets.SeekPacket(packet), 0);
        std::vector<uint8_t> bytes(static_cast<size_t>(packets.GetPacketSize()));
        REQUIRE_EQ(packets.ReadPacket(packet, bytes), static_cast<int32_t>(bytes.size()));
        return bytes;
    }

    /// <summary>
    /// The room packet at <paramref name="path"/> read by the game's readers (CHOOSE MAP's ReadPacket's calls; a test's
    /// file is held in memory, which takes no child files, so each packet is read out first).
    /// </summary>
    MCReadPacket ReadBack(std::string_view path)
    {
        constexpr int32_t FactsPacket = 0;
        constexpr int32_t DescriptionPacket = 1;
        MCPacketFile packets;
        MCFitIniFile facts;
        REQUIRE_EQ(packets.Open(path), 0);
        REQUIRE_EQ(facts.OpenImage(path, PacketBytes(packets, FactsPacket)), 0);
        REQUIRE_EQ(facts.SeekBlock("Multiplayer"), 0);
        MCReadPacket read;
        read.Name = facts.Read<std::string>("LongMissionName").value_or("");
        read.Needs = MCMatchNeedsOf(facts.Read<std::string>(MCMatchNeedsKey).value_or(""));

        if (uint32_t seconds = 0; facts.ReadIdULong(MCMissionTimeKey, seconds) == 0)
        {
            read.Seconds = seconds;
        }

        read.Options = MCReadMapOptions(facts, "zzedit");
        REQUIRE_EQ(facts.SeekBlock("ResourcePoints"), 0);
        REQUIRE_EQ(facts.ReadIdULong("Team2Points", read.Team2Points), 0);
        facts.Close();
        const std::vector<uint8_t> description = PacketBytes(packets, DescriptionPacket);
        read.Description.assign(description.begin(), description.end());
        return read;
    }
}

/// <summary>
/// Port-only (Redux HD; SPEC-editor.md's "What a map needs"): what a match map needs, worked out from what it holds:
/// nothing within 1998's limits; ManyTurrets past 64 turrets; RogueTurrets for a turret or structure on the third side;
/// ComputerUnits and ManyUnits for any unit; Renegades for a unit on the third side; AlliedSide only where the third side
/// holds something and fights alongside a team; MoreUnits past 40 computer units; WeatherPlay and NightLights for the
/// mission's weather and night (dusk needs nothing).
/// </summary>
TEST_CASE("map editor: what a match map needs is worked out from what it holds")
{
    using namespace MCMatchFeature;
    CHECK_EQ(MCMapNeedsOf(MCMapContents{.Turrets = 64}), 0u);
    CHECK_EQ(MCMapNeedsOf(MCMapContents{.Turrets = 65}), ManyTurrets);
    CHECK_EQ(MCMapNeedsOf(MCMapContents{.Turrets = 4, .ThirdSideBuildings = 1}), RogueTurrets);
    CHECK_EQ(MCMapNeedsOf(MCMapContents{.Units = 1}), ComputerUnits | ManyUnits);
    CHECK_EQ(MCMapNeedsOf(MCMapContents{.Units = 40}), ComputerUnits | ManyUnits);
    CHECK_EQ(MCMapNeedsOf(MCMapContents{.Units = 41}), ComputerUnits | ManyUnits | MoreUnits);
    CHECK_EQ(MCMapNeedsOf(MCMapContents{.Units = 3, .ThirdSideUnits = 3}), ComputerUnits | ManyUnits | Renegades);

    // The Starbase: 370 turrets and 40 guards on the third side, both teams' enemy.
    const MCMapContents starbase{.Turrets = 370, .ThirdSideBuildings = 370, .Units = 40, .ThirdSideUnits = 40};
    CHECK_EQ(MCMapNeedsOf(starbase), ManyTurrets | RogueTurrets | ComputerUnits | ManyUnits | Renegades);

    // Alongside a team: AlliedSide, only where the third side holds anything.
    MCMapContents allied = starbase;
    allied.ThirdSideAlly = 1;
    CHECK_EQ(MCMapNeedsOf(allied), MCMapNeedsOf(starbase) | AlliedSide);
    CHECK_EQ(MCMapNeedsOf(MCMapContents{.Units = 2, .ThirdSideAlly = 0}), ComputerUnits | ManyUnits);
    CHECK_EQ(MCMapNeedsOf(MCMapContents{.ThirdSideBuildings = 1, .ThirdSideAlly = 0}), RogueTurrets | AlliedSide);

    // The mission's weather and time of day.
    CHECK_EQ(MCMapNeedsOf(MCMapContents{.ClearWeather = false}), WeatherPlay);
    CHECK_EQ(MCMapNeedsOf(MCMapContents{.Night = true}), NightLights);
    CHECK_EQ(MCMapNeedsOf(MCMapContents{.ClearWeather = false, .Night = true}), WeatherPlay | NightLights);

    // Every word the editor works out is one this build has.
    const MCMapContents everything{.Turrets = 400,
                                   .ThirdSideBuildings = 2,
                                   .Units = 232,
                                   .ThirdSideUnits = 1,
                                   .ThirdSideAlly = 0,
                                   .ClearWeather = false,
                                   .Night = true};
    CHECK_EQ(MCMapNeedsOf(everything), Supported);
}

/// <summary>
/// Port-only (Redux HD; SPEC-editor.md's "What a map needs"): the editor holds a map to the game's limits, 232 computer
/// units (256 less the players' 24), 65,536 turrets and three drop zones a team, each past one a line in the map
/// maker's words.
/// </summary>
TEST_CASE("map editor: a match map past the game's limits is named, a line each")
{
    CHECK(MCMapPastLimits(MCMapContents{.Turrets = 65536, .Units = 232, .DropZones = {3, 3}}).empty());
    const std::vector<std::string> past =
        MCMapPastLimits(MCMapContents{.Turrets = 70000, .Units = 240, .DropZones = {3, 4}});
    REQUIRE_EQ(past.size(), 3u);
    CHECK_EQ(past[0], std::string("This map has 240 computer units; a match holds 232."));
    CHECK_EQ(past[1], std::string("This map has 70000 turrets; a match holds 65536."));
    CHECK_EQ(past[2], std::string("Team 2 has 4 drop zones; a team has 3."));
}

/// <summary>
/// Port-only (Redux HD; SPEC-editor.md's "What the map maker sees", 4): the status bar's counts and what the map needs,
/// in the words a room shows a player whose game lacks them, or ANY GAME within 1998's limits.
/// </summary>
TEST_CASE("map editor: the status bar counts a match map's units and turrets and names what it needs")
{
    CHECK((MCMapStatusOf(MCMapContents{.Turrets = 12}) ==
           MCMapStatus{.Units = "UNITS 0", .Turrets = "TURRETS 12", .Needs = "ANY GAME"}));
    CHECK((MCMapStatusOf(MCMapContents{
               .Turrets = 370, .ThirdSideBuildings = 370, .Units = 29, .ThirdSideUnits = 29, .ClearWeather = false}) ==
           MCMapStatus{.Units = "UNITS 29", .Turrets = "TURRETS 370", .Needs = "REDUX HD: TURRETS, UNITS, WEATHER"}));
    CHECK_EQ(MCMapStatusOf(MCMapContents{.Units = 2, .Night = true}).Needs, std::string("REDUX HD: UNITS, NIGHT"));
    CHECK_EQ(MCMapStatusOf(MCMapContents{.Units = 240}).Units, std::string("UNITS 240 (232 AT MOST)"));
    // Dusk needs nothing.
    CHECK_EQ(MCMapStatusOf(MCMapContents{}).Needs, std::string("ANY GAME"));
}

/// <summary>
/// Port-only (Redux HD; SPEC-editor.md's "The map's files"): the room packet the editor saves, 1998's Teditor\MPK.txt
/// filled as it always was and then given the map's keys (MCRoomPacketWithKeys), reads back in the game's own readers
/// as CHOOSE MAP and the room read it: its needs, its time limit (the template's figure replaced, or left out with no
/// limit), its starting values for MATCH OPTIONS, the rest of 1998's keys and its description. Saving again replaces
/// the keys rather than adding to them.
/// </summary>
TEST_CASE("map editor: a match map's room packet carries its needs, time limit and starting values")
{
    MCTestContextScope scope;
    MCMemoryFileSource& files = scope.Context().SetFiles(std::make_unique<MCMemoryFileSource>());
    const MCMapPacketKeys keys{
        .Needs = MCNeedsWords(MCMapNeedsOf(MCMapContents{.Units = 50, .ThirdSideUnits = 2, .ClearWeather = false})),
        .MissionTime = TwentyMinutes,
        .Options = {{"Sensors", "off"}, {"Pilot", "veteran"}, {"Lrms", "off"}}};
    CHECK_EQ(keys.Needs, std::string("ComputerUnits ManyUnits Renegades MoreUnits WeatherPlay"));
    const std::string filled = Filled(PacketTemplate, "zzedit", 900);
    const std::string text = MCRoomPacketWithKeys(filled, keys);

    // Only the keys changed: [Multiplayer]'s end and the block before FITend.
    CHECK(text.find("ul MissionTime = 900") == std::string::npos);
    CHECK(text.find("st MapFileName = \"zzedit\"\r\nst Needs = \"ComputerUnits ManyUnits Renegades MoreUnits "
                    "WeatherPlay\"\r\nul MissionTime = 1200\r\n\r\n[ResourcePoints]") != std::string::npos);
    CHECK(text.ends_with("ul NumWarriors=0\r\n\r\n[MatchOptions]\r\nst Sensors = \"off\"\r\nst Pilot = \"veteran\"\r\n"
                         "st Lrms = \"off\"\r\n\r\nFITend"));
    CHECK(text.starts_with(filled.substr(0, filled.find("ul MissionTime"))));

    files.AddFile(EditedPacket, PacketFile(text, "A third side, in the rain.\r\n"));
    const MCReadPacket read = ReadBack(EditedPacket);
    CHECK_EQ(read.Name, std::string("zzedit"));
    CHECK_EQ(read.Needs.Features, MCMatchFeature::ComputerUnits | MCMatchFeature::ManyUnits |
                                      MCMatchFeature::Renegades | MCMatchFeature::MoreUnits |
                                      MCMatchFeature::WeatherPlay);
    CHECK(read.Needs.Playable());
    CHECK(read.Seconds == std::optional<uint32_t>(TwentyMinutes));
    CHECK((read.Options ==
           MCMapOptions{.Set = MCMatchRule::NoSensors | MCMatchRule::PilotRanks | MCMatchRule::NoLrms,
                        .Rules = MCMatchRule::NoSensors | MCMatchRule::NoElitePilots | MCMatchRule::NoLrms}));
    CHECK_EQ(read.Team2Points, 300000u);
    CHECK_EQ(read.Description, std::string("A third side, in the rain.\r\n"));

    // The editor reads the starting values back from the packet it saved, as the map maker set them.
    CHECK((MCMapOptionsOfPacket(text) == keys.Options));
    CHECK((MCMapOptionsOfPacket("[MatchOptions]\r\nst SENSORS = \"Off\"\r\nst Sensors = \"on\"\r\nst Fog = \"on\"\r\n"
                                "st Pilot = \"ace\"\r\n[Planet]\r\nst Lrms = \"off\"\r\nFITend") ==
           std::vector<MCMapOptionValue>{{"Sensors", "off"}}));
    CHECK(MCMapOptionsOfPacket(filled).empty());

    // Saved again with other keys: the old ones gone, none twice; no limit, no needs, no starting values.
    CHECK_EQ(MCRoomPacketWithKeys(text, keys), text);
    const std::string plain = MCRoomPacketWithKeys(text, MCMapPacketKeys{});
    CHECK(plain.find("Needs") == std::string::npos);
    CHECK(plain.find("MissionTime") == std::string::npos);
    CHECK(plain.find("MatchOptions") == std::string::npos);
    files.AddFile(EditedPacket, PacketFile(plain, ""));
    const MCReadPacket anyGame = ReadBack(EditedPacket);
    CHECK_EQ(anyGame.Needs.Features, 0u);
    CHECK(!anyGame.Seconds.has_value());
    CHECK((anyGame.Options == MCMapOptions{}));
}

/// <summary>
/// Port-only (Redux HD): the same with the game's own Teditor\MPK.txt (the install's), as the editor fills it.
/// </summary>
TEST_CASE("map editor: the install's room packet template takes a map's keys and reads back")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::ifstream file(MCFileSystem::GameRoot() / "Teditor" / "MPK.txt", std::ios::binary);
    REQUIRE(file.good());
    const std::string original((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const MCMapPacketKeys keys{.Needs = MCNeedsWords(MCMatchFeature::ManyTurrets | MCMatchFeature::NightLights),
                               .MissionTime = TwentyMinutes,
                               .Options = {{"Artillery", "off"}}};
    const std::string text = MCRoomPacketWithKeys(Filled(original, "zzedit", TwentyMinutes), keys);

    MCTestContextScope scope;
    MCMemoryFileSource& files = scope.Context().SetFiles(std::make_unique<MCMemoryFileSource>());
    files.AddFile(EditedPacket, PacketFile(text, "Night falls."));
    const MCReadPacket read = ReadBack(EditedPacket);
    CHECK_EQ(read.Needs.Features, MCMatchFeature::ManyTurrets | MCMatchFeature::NightLights);
    CHECK(read.Seconds == std::optional<uint32_t>(TwentyMinutes));
    CHECK((read.Options == MCMapOptions{.Set = MCMatchRule::NoArtillery, .Rules = MCMatchRule::NoArtillery}));
    CHECK_EQ(read.Description, std::string("Night falls."));
}

/// <summary>
/// Port-only (Redux HD; SPEC-editor.md's "What the map maker sees", step 5): the editor's Match Options names each row
/// as the room's MATCH OPTIONS does, in its order: BRAKING to MOST SKILLED PILOT, then each weapon family's.
/// </summary>
TEST_CASE("map editor: Match Options names each row as the room does")
{
    constexpr auto firstRow = static_cast<size_t>(MCMatchOption::Braking);
    constexpr size_t rowsBeforeWeapons = static_cast<size_t>(MCMatchOption::Weapons) - firstRow;
    REQUIRE_EQ(MCMapOptionKeys.size(), rowsBeforeWeapons + WeaponFamilies.size());

    for (size_t row = 0; row < rowsBeforeWeapons; row++)
    {
        CHECK_EQ(MCMapOptionKeys[row].Label, MCOptionCapabilities[firstRow + row].Name);
    }

    for (size_t family = 0; family < WeaponFamilies.size(); family++)
    {
        CHECK_EQ(MCMapOptionKeys[rowsBeforeWeapons + family].Label, WeaponFamilies[family].Label);
    }
}

/// <summary>
/// Port-only (Redux HD; SPEC-editor.md's "The map's files"): the third side's keys the editor writes in the mission's
/// [Teams] block (MCThirdSideLines) read back by the game's reader (MCReadThirdSide): its name where it isn't Renegades,
/// the team it fights alongside; none for the Renegades as both teams' enemy. The name as the map maker typed it, kept
/// as a .FIT string can hold it.
/// </summary>
TEST_CASE("map editor: the third side's name and ally read back from the mission it writes")
{
    CHECK(MCThirdSideLines(MCThirdSide{}).empty());
    CHECK_EQ(MCThirdSideNameOf("  Star League Guard "), std::string("Star League Guard"));
    CHECK_EQ(MCThirdSideNameOf("The \"Black\" Widows\t"), std::string("The Black Widows"));
    CHECK_EQ(MCThirdSideNameOf(" \" "), std::string(MCRenegadesName));
    CHECK_EQ(MCThirdSideNameOf(std::string(40, 'x')).size(), MCThirdSideNameMost);

    MCTestContextScope scope;
    MCMemoryFileSource& files = scope.Context().SetFiles(std::make_unique<MCMemoryFileSource>());
    const auto roundTrip = [&files](const MCThirdSide& side)
    {
        std::string teams;

        for (const std::string& line : MCThirdSideLines(side))
        {
            teams += line + "\r\n";
        }

        files.AddFile("data\\missions\\zzedit.fit",
                      std::format("FITini\r\n[Teams]\r\nb AlliedTeam = False\r\n{}\r\n[Artillery]\r\n"
                                  "l NumLargeStrikes = 0\r\nFITend\r\n",
                                  teams));
        MCFitIniFile file;
        REQUIRE_EQ(file.Open("data\\missions\\zzedit.fit"), 0);
        REQUIRE_EQ(file.SeekBlock("Teams"), 0);
        return MCReadThirdSide(file, true);
    };

    CHECK((roundTrip(MCThirdSide{}) == MCThirdSide{}));
    const MCThirdSide guard{.Name = "Star League Guard", .Ally = MCForces::InnerSphereId};
    CHECK((roundTrip(guard) == guard));
    const MCThirdSide pirates{.Name = "Pirates", .Ally = MCForces::ClanId};
    CHECK((roundTrip(pirates) == pirates));
    const MCThirdSide renegadesWithTeam2{.Ally = MCForces::ClanId};
    CHECK((roundTrip(renegadesWithTeam2) == renegadesWithTeam2));
    CHECK((roundTrip(MCThirdSide{.Name = "Clan Wolf"}) == MCThirdSide{.Name = "Clan Wolf"}));
}
