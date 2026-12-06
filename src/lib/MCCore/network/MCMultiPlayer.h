#pragma once

// Original source: mcx\network\multplyr.cpp: the game's side of multiplayer. MultiPlayer owns the SessionManager
// (linkup), keeps the rosters of movers and turrets that are synchronised, queues the "chunks" (packed 32-bit records
// of moves, weapon fire, hits, status and world events) and sends them at fixed frequencies; the handlers in
// MCMultiPlayerHandlers apply the messages the other machines send.
//
// Port: SessionManager runs over platform/MCDirectPlay (TCP/UDP) instead of DirectPlay. MultiPlayer() stays null in a
// single-player game, as MPlayer did in the original. The chunk classes that single-player code also uses live with
// their objects: MoveChunk (ai/MCMoveChunk.h), StatusChunk (object/MCStatusChunk.h), WeaponFireChunk and
// WeaponHitChunk (object/MCWeaponFireChunk.h, object/MCWeaponHitChunk.h), ArtilleryChunk (object/MCArtilleryChunk.h).

#include "linkup/MCSessionManager.h"
#include "network/MCCoopDrift.h"
#include "network/MCGameDataHash.h"
#include "network/MCMatchFeatures.h"
#include "network/MCMPGameConfiguration.h"
#include "network/MCMapSettings.h"
#include "network/MCMultiPlayerMessages.h"
#include "network/MCWorldStateChunk.h"
#include "object/MCWeaponHitChunk.h"
#include "object/MCWeaponShotInfo.h"
#include "sprite/MCSceneLights.h"

class MCFidpMessage;
class MCFitIniFile;
class MCGameObject;
class MCMover;
class MCMoverGroup;
class MCMenuDialog;
class MCTacticalOrder;
class MCTurret;
class MCVector3D;

/// <summary>
/// Port: whether serial number <paramref name="first"/> comes before <paramref name="second"/>, RFC 1982's "less than"
/// for numbers that count round their bits (the top's next is 0): the later of two is the one less than half the
/// numbers on from the other, round the top if need be. Two half the numbers apart come in neither order.
/// </summary>
template <std::unsigned_integral T> constexpr bool MCSerialBefore(T first, T second)
{
    constexpr auto half = static_cast<T>(T{1} << (sizeof(T) * CHAR_BIT - 1));
    return (first < second && static_cast<T>(second - first) < half) ||
           (first > second && static_cast<T>(first - second) > half);
}

/// <summary>
/// Port: the rules beyond the original a match can play by, as bits (MCMultiPlayer::MatchRules), and the host's match
/// options a build can play (MATCH OPTIONS): what a player's rules message says its build plays by.
/// </summary>
namespace MCMatchRule
{
    /// <summary>Mechs brake to a halt (PREFS MechBraking, sprite/MCMechStops.h).</summary>
    inline constexpr uint32_t MechBraking = 1;
    /// <summary>The weather the host chose (MCMatchOptions::Weather, MCWeather::SetMatchWeather).</summary>
    inline constexpr uint32_t MatchWeather = 2;
    /// <summary>The time of day the host chose (MCMatchOptions::TimeOfDay, MCSceneLights::SetMatchTime).</summary>
    inline constexpr uint32_t MatchTimeOfDay = 4;
    /// <summary>
    /// At the host's time of day, units see as far as a mission set then lets them (MCMatchSight): in the match's
    /// rules when it plays the host's time of day.
    /// </summary>
    inline constexpr uint32_t TimeOfDaySight = 8;
    /// <summary>What a player's build must play for the match to play the host's time of day: its look and its sight.</summary>
    inline constexpr uint32_t TimeOfDayRules = MatchTimeOfDay | TimeOfDaySight;
    /// <summary>
    /// The weather the match plays changes play (mission/MCWeatherPlay.h: fires, sight, long-range aim, footing,
    /// vehicles' speed): in the match's rules whenever every player's build plays it, for the host's weather or the
    /// mission's own.
    /// </summary>
    inline constexpr uint32_t WeatherPlay = 16;
    /// <summary>What a player's build must play for the match to play the host's weather: its look and its play.</summary>
    inline constexpr uint32_t WeatherRules = MatchWeather | WeatherPlay;
    /// <summary>Commanders call in no artillery strikes (MATCH OPTIONS' ARTILLERY OFF; MCCommander).</summary>
    inline constexpr uint32_t NoArtillery = 32;
    /// <summary>
    /// Units and towers find their foes by sight alone (SENSORS OFF): no unit's or tower's sensors
    /// (MCSensorSystem::Enabled). A commander's sensor probe still senses: that is <see cref="NoProbes"/>'s.
    /// </summary>
    inline constexpr uint32_t NoSensors = 64;
    /// <summary>No mines (MINES OFF): the map's are cleared at load (MCScenarioMap::ClearMines), mine layers lay none.</summary>
    inline constexpr uint32_t NoMines = 128;
    /// <summary>Commanders send no sensor probes or camera drones (PROBES OFF; MCCommander).</summary>
    inline constexpr uint32_t NoProbes = 256;
    /// <summary>
    /// No pilot of a rank for hire (MOST SKILLED PILOT; MCLogistics::SetUpMPPurchasing): elite, veteran, regular. The
    /// most skilled pilot is the rank under the lowest banned (MCMostSkilledPilot).
    /// </summary>
    inline constexpr uint32_t NoElitePilots = 512;
    inline constexpr uint32_t NoVeteranPilots = 1024;
    inline constexpr uint32_t NoRegularPilots = 2048;
    /// <summary>What a player's build must play for the host to cap the pilots' rank.</summary>
    inline constexpr uint32_t PilotRanks = NoElitePilots | NoVeteranPilots | NoRegularPilots;
    /// <summary>
    /// No weapon of a family for sale, mounted or fielded by the players (WEAPONS' rows; MCWeaponFamilyOf): LRMs, SRMs
    /// (with Streaks), the Heavy Thunderbolt, PPCs, lasers, pulse lasers, flamers, autocannons (with Ultras and LB-Xs),
    /// Gauss rifles (with the Rail Gun), machine guns, each Inner Sphere's and Clan's, and the artillery pieces (the Long
    /// Tom and the Sniper; ARTILLERY is the commanders' strikes).
    /// </summary>
    inline constexpr uint32_t NoLrms = 1u << 12;
    inline constexpr uint32_t NoSrms = 1u << 13;
    inline constexpr uint32_t NoThunderbolts = 1u << 14;
    inline constexpr uint32_t NoPpcs = 1u << 15;
    inline constexpr uint32_t NoLasers = 1u << 16;
    inline constexpr uint32_t NoPulseLasers = 1u << 17;
    inline constexpr uint32_t NoFlamers = 1u << 18;
    inline constexpr uint32_t NoAutocannons = 1u << 19;
    inline constexpr uint32_t NoGaussRifles = 1u << 20;
    inline constexpr uint32_t NoMachineGuns = 1u << 21;
    inline constexpr uint32_t NoLongToms = 1u << 22;
    /// <summary>What a player's build must play for the host to ban a weapon family.</summary>
    inline constexpr uint32_t WeaponBans = NoLrms | NoSrms | NoThunderbolts | NoPpcs | NoLasers | NoPulseLasers |
                                           NoFlamers | NoAutocannons | NoGaussRifles | NoMachineGuns | NoLongToms;
    /// <summary>
    /// Port-only (Redux HD): at night, units' headlights change sight (mission/MCNightLights.h): half the day's all
    /// round, a lit unit's beam and the enemy seeing it further, the player's LIGHTS turning them off
    /// (MCMPMessageType::Lights). In the match's rules whenever every player's build plays it; it plays where the night
    /// cuts sight.
    /// </summary>
    inline constexpr uint32_t NightLights = 1u << 25;
    /// <summary>
    /// Port-only (Redux HD), not a rule the match plays by: the build takes a dropped player's units into its player's
    /// command when the server hands them over (MCMPMessageType::Handover, network/MCMechHandover.h), and as the server
    /// hands them on. The server hands them only to a teammate whose build says so; a server without it hands nothing
    /// on. Every other game goes on as before: it runs no unit of its own.
    /// </summary>
    inline constexpr uint32_t MechHandover = 1u << 26;
    /// <summary>
    /// Not a rule the match plays by: the build's file report carries the hash of the mission's and the shared
    /// gameplay data (MCMissionDataHash), which the host checks against its own (MCMultiPlayer::CheckFileReport); a
    /// build without it sends the original's "checksum", which says only that the file is there.
    /// </summary>
    inline constexpr uint32_t DataHash = 1u << 23;
    /// <summary>
    /// Not a rule the match plays by: Port-only (Redux HD): the file report's hash at version 2, which covers the shop's
    /// lists (ispur, clanpur) and, in a match, the release's own copy of the data (lib/MCReleaseData.h). A host compares
    /// it only with a build that says so: an earlier build's (<see cref="DataHash"/> alone) is another hash of the same
    /// data, so its player plays unchecked, told to upgrade, rather than refused as different.
    /// </summary>
    inline constexpr uint32_t DataHashV2 = 1u << 29;
    /// <summary>
    /// Not a rule the match plays by: the build takes a host's MCMPMessageType::Updating (network/MCLobbyUpdate.h),
    /// waits for the host's game to come back and joins it again. The host tells only the guests whose builds say so;
    /// the others drop as the host leaves.
    /// </summary>
    inline constexpr uint32_t RejoinsHost = 1u << 24;
    /// <summary>
    /// Not a rule the match plays by: Port-only (Redux HD): the build takes its host's word that the room ends
    /// (MCMPMessageType::RoomEnds, network/MCRoomEnd.h): it leaves as the host closes its room, and after the host's
    /// REMATCH at the results it joins the room hosted again. A host offers REMATCH only with a guest whose build says so.
    /// </summary>
    inline constexpr uint32_t Rematch = 1u << 27;
    /// <summary>
    /// Port-only (Redux HD): braking at version 2 (MCOptionVersions::Braking; sprite/MCMechStops.h's
    /// MCMechBrakingVersion), BRAKING to the player as ever. In the match's rules with MechBraking whenever every
    /// player's build plays it; with a build that doesn't in the match, braking plays at version 1.
    /// </summary>
    inline constexpr uint32_t BrakingV2 = 1u << 28;
    /// <summary>
    /// Not a rule, never sent: in the host's chosen rules (MCMatchOptions::Rules, from the command line), braking as the
    /// host's PREFS say (MCWantedRules), with the other rules chosen.
    /// </summary>
    inline constexpr uint32_t BrakingFromPrefs = 1u << 31;
    /// <summary>
    /// Port-only (Redux HD): what a choice of braking covers in the host's chosen rules: braking, its version's rules
    /// (MCWantedRules) and the PREFS' (-matchbraking's, BRAKING's, a map's Braking).
    /// </summary>
    inline constexpr uint32_t BrakingChoice = MechBraking | BrakingFromPrefs | BrakingV2;
    /// <summary>
    /// Every rule this build plays by, and what its file report carries (<see cref="DataHashV2"/>; no longer
    /// <see cref="DataHash"/>, whose hash an earlier build compares with its own).
    /// </summary>
    inline constexpr uint32_t Supported = MechBraking | WeatherRules | TimeOfDayRules | NoArtillery | NoSensors |
                                          NoMines | NoProbes | PilotRanks | WeaponBans | DataHashV2 | RejoinsHost |
                                          NightLights | MechHandover | Rematch | BrakingV2;
} // namespace MCMatchRule

/// <summary>A pilot's rank (MCPurPilotData::Rank, MCLogWarrior's): the purchase files' PilotCosts order.</summary>
enum class MCPilotRank : int32_t
{
    Green = 0,
    Regular = 1,
    Veteran = 2,
    Elite = 3,
};

/// <summary>Port: the most skilled pilot for hire under <paramref name="rules"/> (MCMatchRule::PilotRanks).</summary>
MCPilotRank MCMostSkilledPilot(uint32_t rules);

/// <summary>Port: the rules (MCMatchRule::PilotRanks' bits) that leave <paramref name="rank"/> the most skilled for hire.</summary>
uint32_t MCPilotRankRules(MCPilotRank rank);

/// <summary>
/// Port: what a player's file report says of the mission file the host asked about (MCMultiPlayer::CheckFileReport).
/// </summary>
enum class MCFileCheck : uint8_t
{
    /// <summary>The player hasn't the file.</summary>
    Missing,
    /// <summary>The player has the file and the same gameplay data as the host.</summary>
    Same,
    /// <summary>The player's mission or gameplay data differ from the host's: as good as missing.</summary>
    Differs,
    /// <summary>The player has the file; its build says nothing of its data (an older one, upstream's), so it plays.</summary>
    Unchecked,
};

/// <summary>Port: a MATCH OPTIONS option, by its row (MCOptionCapabilities says what each needs of a game).</summary>
enum class MCMatchOption : uint8_t
{
    Weather,
    TimeOfDay,
    Braking,
    Artillery,
    Probes,
    Sensors,
    Mines,
    MostSkilledPilot,
    Weapons,
};

/// <summary>
/// Port: a version of a MATCH OPTIONS value: the rules a game plays it by at that version (MCMatchRule bits). A game
/// plays every version whose rules it has, so a build that keeps an earlier version's play says that version's rules
/// too, and one that doesn't, doesn't.
/// </summary>
struct MCValueVersion
{
    int32_t Version = 1;
    uint32_t Rules = 0;
};

/// <summary>Port: a value of an option that a later version plays differently, with every version a game may play it at, oldest first.</summary>
struct MCValueVersions
{
    int32_t Value = 0;
    std::span<const MCValueVersion> Versions;
};

/// <summary>
/// Port: an option of the capability map (<see cref="MCOptionCapabilities"/>): its name, as its row and the lines that
/// name it say it; what every value of it needs at its first version; and the values a later version changed. A value
/// is a weather or time of day (MCWeatherKind, MCTimeOfDay), or 1 for a rule row's rule played (braking on, ARTILLERY
/// and the like off).
/// </summary>
struct MCOptionCapability
{
    MCMatchOption Option = MCMatchOption::Weather;
    std::string_view Name;
    uint32_t Rules = 0;
    std::span<const MCValueVersions> Changed;
};

namespace MCOptionVersions
{
    /// <summary>
    /// NIGHT: version 1 the look and the sight (Redux HD release 1); version 2 the headlights' sight too
    /// (MCNightLights), whose games play version 1 with a game of version 1 in the room.
    /// </summary>
    inline constexpr std::array Night = {
        MCValueVersion{.Version = 1, .Rules = MCMatchRule::TimeOfDayRules},
        MCValueVersion{.Version = 2, .Rules = MCMatchRule::TimeOfDayRules | MCMatchRule::NightLights}};
    inline constexpr std::array TimeOfDay = {
        MCValueVersions{.Value = static_cast<int32_t>(MCTimeOfDay::Night), .Versions = Night}};
    /// <summary>
    /// BRAKING on: version 1 braking to a halt (Redux HD release 1); version 2 a group move's mechs braked to where the
    /// original halts them too (MCMatchRule::BrakingV2; MCMechBrakingVersion), whose games play version 1 with a game
    /// of version 1 in the room.
    /// </summary>
    inline constexpr std::array BrakingOn = {
        MCValueVersion{.Version = 1, .Rules = MCMatchRule::MechBraking},
        MCValueVersion{.Version = 2, .Rules = MCMatchRule::MechBraking | MCMatchRule::BrakingV2}};
    inline constexpr std::array Braking = {MCValueVersions{.Value = 1, .Versions = BrakingOn}};
}

/// <summary>
/// Port: the capability map, every MATCH OPTIONS option and its values' versions, gated by the value: the room plays the
/// host's choice at the latest version every game in it plays (the rules a game's rules message or join card says,
/// MCJoinCard), and a choice no version of which every game plays is held (the row greyed out, "TELL ... TO UPGRADE.",
/// or the value skipped) and the match plays the mission's own (or the rule off). A value the host chose
/// (MCChosenValue) is the room's setup: a joiner that can't play it at the room's version is refused at the door
/// (MCMultiPlayer::RefusalFor), unless the room doesn't play it. What a version adds isn't checked part by part: a
/// change to how a value plays is its next version.
/// </summary>
inline constexpr std::array MCOptionCapabilities = {
    MCOptionCapability{.Option = MCMatchOption::Weather, .Name = "WEATHER", .Rules = MCMatchRule::WeatherRules},
    MCOptionCapability{.Option = MCMatchOption::TimeOfDay,
                       .Name = "TIME OF DAY",
                       .Rules = MCMatchRule::TimeOfDayRules,
                       .Changed = MCOptionVersions::TimeOfDay},
    MCOptionCapability{.Option = MCMatchOption::Braking,
                       .Name = "BRAKING",
                       .Rules = MCMatchRule::MechBraking,
                       .Changed = MCOptionVersions::Braking},
    MCOptionCapability{.Option = MCMatchOption::Artillery, .Name = "ARTILLERY", .Rules = MCMatchRule::NoArtillery},
    MCOptionCapability{.Option = MCMatchOption::Probes, .Name = "PROBES", .Rules = MCMatchRule::NoProbes},
    MCOptionCapability{.Option = MCMatchOption::Sensors, .Name = "SENSORS", .Rules = MCMatchRule::NoSensors},
    MCOptionCapability{.Option = MCMatchOption::Mines, .Name = "MINES", .Rules = MCMatchRule::NoMines},
    MCOptionCapability{
        .Option = MCMatchOption::MostSkilledPilot, .Name = "MOST SKILLED PILOT", .Rules = MCMatchRule::PilotRanks},
    // One entry for every family's row: a game plays the bans or not (WEAPONS' heading holds them all).
    MCOptionCapability{.Option = MCMatchOption::Weapons, .Name = "WEAPONS", .Rules = MCMatchRule::WeaponBans},
};

/// <summary>Port: <paramref name="option"/>'s entry in the capability map.</summary>
constexpr const MCOptionCapability& MCCapabilityOf(MCMatchOption option)
{
    return MCOptionCapabilities[static_cast<size_t>(option)];
}

static_assert(std::ranges::all_of(MCOptionCapabilities, [](const MCOptionCapability& entry)
                                  { return &MCCapabilityOf(entry.Option) == &entry; }),
              "The capability map lists the options in MCMatchOption's order");

/// <summary>
/// Port: the value of <paramref name="option"/> the host's <paramref name="chosen"/> options need of every game: one it
/// set away from a room with no choices (a weather or time of day of its own, braking on when its PREFS,
/// <paramref name="prefsBraking"/>, have it off, ARTILLERY and the like off); none when it chose nothing of it, or what
/// every game plays (the rule off).
/// </summary>
std::optional<int32_t> MCChosenValue(const MCMatchOptions& chosen, const MCOptionCapability& option, bool prefsBraking);

/// <summary>
/// Port: the versions a game may play <paramref name="option"/>'s <paramref name="value"/> at, oldest first: its own
/// if a later version changed it, else the option's first.
/// </summary>
std::vector<MCValueVersion> MCVersionsOf(const MCOptionCapability& option, int32_t value);

/// <summary>
/// Port: the version of <paramref name="option"/>'s <paramref name="value"/> a room plays whose games all play by
/// <paramref name="roomRules"/>: the latest whose rules they have (none: the room can't play it).
/// </summary>
std::optional<MCValueVersion> MCRoomVersion(const MCOptionCapability& option, int32_t value, uint32_t roomRules);

/// <summary>
/// Port: of the values the host's <paramref name="chosen"/> options need of every game (MCChosenValue) that the room
/// plays (<paramref name="roomRules"/>: MCRoomVersion), the options whose value a joining game with
/// <paramref name="rules"/> can't play at the room's version: why it is refused (none: it may come in). The map is
/// <paramref name="map"/> (the game's, or a test's).
/// </summary>
std::vector<MCMatchOption> MCOptionsRefusing(const MCMatchOptions& chosen, bool prefsBraking, uint32_t roomRules,
                                             uint32_t rules,
                                             std::span<const MCOptionCapability> map = MCOptionCapabilities);

/// <summary>
/// Port: <paramref name="text"/> (a player's name, which may hold any byte) in capitals, as the game's letters show it.
/// </summary>
std::string MCUpperText(std::string_view text);

/// <summary>
/// Port: what a joining game puts in its player's data for the host's check at the door (MCSessionManager::PlayerData):
/// a tag, then <paramref name="rules"/>, the rules it plays by; port-only (Redux HD): then the player it was in the room
/// it joins again (<paramref name="was"/>, its id; 0 none), every game's room taking it back as itself
/// (network/MCLobbyUpdate.h); then the features it has (<paramref name="features"/>, MCMatchFeature bits). An older
/// build's player has no data, the tag and rules alone, or those and the player it was.
/// </summary>
std::vector<uint8_t> MCJoinCard(uint32_t rules, uint32_t was = 0, uint32_t features = 0);

/// <summary>
/// Port-only (Redux HD): this build's join card (<see cref="MCJoinCard"/>): its rules and features, and the player it
/// was in the room it joins again (<paramref name="was"/>; 0 none).
/// </summary>
std::vector<uint8_t> MCOwnJoinCard(uint32_t was = 0);

/// <summary>
/// Port-only (Redux HD): the features a joining player's data says its game has (<see cref="MCJoinCard"/>): none for an
/// older build's card, or no card.
/// </summary>
uint32_t MCJoinCardFeatures(std::span<const uint8_t> data);

/// <summary>
/// Port-only (Redux HD): the player a joining player's data says it was in the room (<see cref="MCJoinCard"/>): 0 none;
/// nothing, if its card doesn't say (an older build's, or none).
/// </summary>
std::optional<uint32_t> MCJoinCardWas(std::span<const uint8_t> data);

/// <summary>Port: the rules a joining player's data holds (<see cref="MCJoinCard"/>); none, if it holds no card.</summary>
std::optional<uint32_t> MCJoinCardRules(std::span<const uint8_t> data);

/// <summary>
/// Port: what a game refused at the door says, the host's reason (<paramref name="options"/>, the options its game
/// lacks, as the host names them) kept to the letters a line shows.
/// </summary>
std::string MCRefusedText(std::string_view options);

/// <summary>
/// Port: the names (<paramref name="nameOf"/>) of those of <paramref name="players"/> that <paramref name="wanted"/>
/// takes, a comma between: the players a message or the log names.
/// </summary>
template <std::ranges::input_range Players, typename Wanted, typename NameOf>
std::string MCNamedPlayers(const Players& players, Wanted wanted, NameOf nameOf)
{
    std::string names;

    for (const auto& player : players)
    {
        if (wanted(player))
        {
            names += std::format("{}{}", names.empty() ? "" : ", ", nameOf(player));
        }
    }

    return names;
}

/// <summary>
/// Port-only (SPEC-menus.md's stage 4): the same as a sentence lists them, as typed: "Ann", "Ann and Bob", "Ann, Bob and
/// Cal".
/// </summary>
template <std::ranges::input_range Players, typename Wanted, typename NameOf>
std::string MCNamedInSentence(const Players& players, Wanted wanted, NameOf nameOf)
{
    std::vector<std::string> names;

    for (const auto& player : players)
    {
        if (wanted(player))
        {
            names.emplace_back(nameOf(player));
        }
    }

    std::string joined;

    for (size_t at = 0; at < names.size(); at++)
    {
        joined += std::format("{}{}", at == 0 ? "" : at + 1 == names.size() ? " and " : ", ", names[at]);
    }

    return joined;
}

/// <summary>
/// Port: sets the rules the mission being played plays by (MCScenario::Load: its match's, MCMultiPlayer::Played; none
/// outside a match).
/// </summary>
void MCSetMatchRulesInForce(uint32_t rules);

/// <summary>Port: whether the mission being played plays by every one of <paramref name="rules"/>.</summary>
bool MCMatchPlays(uint32_t rules);

/// <summary>
/// Port-only (Redux HD): sets the features the mission being played has (MCMatchFeature bits; MCScenario::Load: what its
/// match's map needs, MCMatchOptions::Features; none outside a match).
/// </summary>
void MCSetMatchFeaturesInForce(uint32_t features);

/// <summary>Port-only (Redux HD): whether the mission being played has every one of <paramref name="features"/>.</summary>
bool MCMatchHas(uint32_t features);

/// <summary>
/// Port-only (Redux HD): those of <paramref name="players"/> whose game lacks one of <paramref name="features"/>, as
/// their rules messages or join cards said (<paramref name="said"/>, by player id); a player whose game said none is one.
/// </summary>
std::vector<uint32_t> MCPlayersLacking(uint32_t features, std::span<const uint32_t> players,
                                       const std::map<uint32_t, uint32_t>& said);

/// <summary>
/// Port-only (Redux HD): the features a game has: those it says (<paramref name="features"/>, its join card's or rules
/// message's), and those it has by a rule it plays by (<paramref name="rules"/>): the weather's play
/// (MCMatchFeature::WeatherPlay) and the night lights (MCMatchFeature::NightLights), which an earlier Redux HD's game
/// plays without a word for them.
/// </summary>
uint32_t MCFeaturesHad(uint32_t features, uint32_t rules);

/// <summary>
/// Port: the rules a host wants of its <paramref name="chosen"/> ones (none: braking as its PREFS,
/// <paramref name="prefsBraking"/>; MCMatchRule::BrakingFromPrefs the same, with the others chosen). Braking is wanted
/// with its latest version's rules (MCMatchRule::BrakingV2), so the match plays the latest every build plays.
/// </summary>
uint32_t MCWantedRules(std::optional<uint32_t> chosen, bool prefsBraking);

/// <summary>
/// Port: of the rules <paramref name="wanted"/>, those every one of <paramref name="players"/> plays by, as its rules
/// message (<paramref name="said"/>, by player id) said; a player whose build sent none plays by none.
/// </summary>
uint32_t MCAgreedRules(uint32_t wanted, std::span<const uint32_t> players, const std::map<uint32_t, uint32_t>& said);

/// <summary>
/// Port: <paramref name="rules"/> named for the log, as MCMatchRule names them: a whole group by its name
/// ("WeaponBans"), else its bits; bits no name covers in hex; "none" for none.
/// </summary>
std::string MCRulesText(uint32_t rules);

/// <summary>
/// Port: those of <paramref name="players"/> whose build doesn't play by <paramref name="rule"/>, as their rules messages
/// (<paramref name="said"/>) said; a player whose build sent none is one.
/// </summary>
std::vector<uint32_t> MCPlayersWithout(uint32_t rule, std::span<const uint32_t> players,
                                       const std::map<uint32_t, uint32_t>& said);

/// <summary>
/// Port: what a match plays of the host's <paramref name="chosen"/> options and the rules it wants
/// (<paramref name="wantedRules"/>), with <paramref name="agreed"/> the rules every player's build plays by: its weather
/// and time of day only if every build plays the host's (else the mission's own; the time of day's sight with it, a
/// rule), the rules wanted that every build plays by.
/// </summary>
MCMatchOptions MCPlayedOptions(const MCMatchOptions& chosen, uint32_t wantedRules, uint32_t agreed);

/// <summary>The game's DirectPlay application GUID.</summary>
inline constexpr _GUID MultiPlayerAppGuid{0x09608800, 0x4815, 0x11d2, {0x92, 0xd2, 0x00, 0x60, 0x97, 0x3c, 0xfb, 0x2c}};

/// <summary>Whether a multiplayer game is set up by a lobby (SetupLobbyGame).</summary>
extern bool IsMPlayerGame;
/// <summary>Consecutive "session lost" system messages during a mission's start-up; over 10 ends the game.</summary>
extern int32_t BadSessionCounter;
/// <summary>The number of players in a LAN game (1 outside multiplayer).</summary>
extern int32_t NumLanPlayers;
/// <summary>The connection type of the last game, kept for the next session screen.</summary>
extern MCNetProtocol LastConnectionType;
/// <summary>The multiplayer game speed factor ("WarpFactor" of the Multiplayer block), used by mech and vehicle moves.</summary>
extern float WarpFactor;

/// <summary>A player's DPID and the team it joined (MultiPlayer::PlayerTeams).</summary>
struct MCMPPlayerTeam
{
    uint32_t PlayerID = 0;
    int32_t Team = 0;
};

/// <summary>
/// The multiplayer game: the session, the players' check-in and teams, the synchronised rosters, the queues of
/// outgoing chunks and the update timers.
/// </summary>
class MCMultiPlayer
{
public:
    /// <summary>The movers one machine controls: a mover group message packs them into 12 bits.</summary>
    static constexpr int32_t MaxLocalMovers = 12;
    /// <summary>
    /// The synchronised movers 1998's messages number: the start-scenario message has a flag byte for each of 24, and
    /// the weapon fire and critical hit updates a count byte each (from a first mover they name).
    /// </summary>
    static constexpr int32_t MaxMovers1998 = 24;
    /// <summary>
    /// Port-only (Redux HD): the synchronised movers of a match whose map needs MCMatchFeature::ManyUnits. Its bound is
    /// the weapon fire chunk's word (object/MCWeaponFireChunk.h): a shot at a missile's target fills bits 0-30, leaving
    /// bit 31 for the sixth bit of the target's roster index. The rest number more: a weapon hit's index has bits 27-31
    /// spare, the status chunk's, an order's and a pilot's kill's sit at their word's top; the start flags go on after
    /// the mission's name, the fire and critical hits in pages of <see cref="MaxMovers1998"/>, the mover update in the
    /// wide mover update (network/MCWideMoverMessages.h).
    /// </summary>
    static constexpr int32_t MaxManyMovers = 64;
    /// <summary>
    /// Port-only (Redux HD): the synchronised movers of a match whose map needs MCMatchFeature::MoreUnits (SPEC-editor.md:
    /// 256 a match, the players' included), whose messages name a mover in 16 bits (network/MCMoreUnitsMessages.h). What
    /// bounds it is the server's frame (its brains, MCBrainSchedule) and a match's bytes, not the messages.
    /// </summary>
    static constexpr int32_t MaxMovers = 256;
    /// <summary>
    /// Port-only (Redux HD): the bits of a mover's roster index where a status chunk, an order or a pilot's kill names
    /// one, read in 16 bits (each writes it unmasked at its word's top, so a roster of 24 or 64 packs as before), and
    /// where a MoreUnits message names one.
    /// </summary>
    static constexpr uint32_t MoverIndexBits = 0xffff;
    /// <summary>
    /// Port-only (Redux HD): the bits of a mover's roster index a ManyUnits weapon fire or hit chunk's word holds: six.
    /// </summary>
    static constexpr uint32_t ManyMoverIndexBits = MaxManyMovers - 1;
    /// <summary>The bits of a mover's roster index 1998's chunks hold where they name one.</summary>
    static constexpr uint32_t MoverIndexBits1998 = 0x1f;
    /// <summary>
    /// The synchronised turrets 1998's turret messages number: a turret weapon-fire entry holds the roster index in 6
    /// bits. Port-only (Redux HD): a match whose map needs MCMatchFeature::ManyTurrets sends the wide turret messages
    /// in their place (network/MCWideTurretMessages.h), which number up to <see cref="MaxWideTurrets"/>.
    /// </summary>
    static constexpr int32_t MaxTurrets1998 = 64;
    /// <summary>
    /// Port-only (Redux HD): the synchronised turrets the wide turret messages number, in 16 bits. What a match holds
    /// short of that is the map's objects and the turrets' time in the server's frame.
    /// </summary>
    static constexpr int32_t MaxWideTurrets = 0x10000;
    /// <summary>The most bytes a message carries (MCSessionManager::SendPlainMessage sends no more).</summary>
    static constexpr size_t MaxWireMessage = 0x200;
    /// <summary>The bytes a message is built in.</summary>
    static constexpr size_t MsgBufferSize = 0x1400;

    /// <summary>A game with no session, the chat handler and the startup parameters set.</summary>
    MCMultiPlayer();
    /// <summary>Deletes the SessionManager.</summary>
    ~MCMultiPlayer();

    MCMultiPlayer(const MCMultiPlayer&) = delete;
    MCMultiPlayer& operator=(const MCMultiPlayer&) = delete;

    /// <summary>
    /// Makes the SessionManager (if there is none), points its home directory at the working directory, installs the
    /// message callbacks and clears the message buffer.
    /// </summary>
    /// <remarks>The original's <c>init(heapSize, maxMessageSize, maxMessages)</c>; its arguments were not used.</remarks>
    int32_t Start();

    /// <summary>
    /// Reads the mover, turret and world-state update periods from prefs.cfg's Multiplayer block; a missing one or one
    /// outside 0-5 seconds takes the default for the connection (0.2/0.5/0.33 on a LAN outside a lobby, else
    /// 0.33/1/0.75).
    /// </summary>
    void InitUpdateFrequencies();

    /// <summary>
    /// Reads a scripted game's Multiplayer block (Server, NumPlayers, CheckInId, HomeTeam, frequencies, Protocol,
    /// SessionName, PlayerName) and connects.
    /// </summary>
    /// <returns>0, or SetupLobbyConnection's result.</returns>
    int32_t StartScriptedGame(MCFitIniFile& file);

    /// <summary>The number of players (the session's in a lobby game, else NumLanPlayers).</summary>
    int32_t NumPlayers() const;

    /// <summary>Connects the lobby's session; the server creates the groups and sends its setup.</summary>
    int32_t SetupLobbyGame();

    /// <summary>
    /// Port: SetupLobbyGame once the lobby's session is joined or hosted (also a guest's rejoin, network/MCLobbyUpdate.h):
    /// this game's part, and the server's groups and setup.
    /// </summary>
    void StartLobbyGame();

    /// <summary>Adds a mover this machine controls (at most 12); stores its index in the mover.</summary>
    void AddToLocalMovers(std::shared_ptr<MCMover> mover);

    /// <summary>
    /// Adds a mover to the synchronised roster (at most <see cref="RosterLimit"/>); stores its index in the mover.
    /// </summary>
    void AddToMoverRoster(std::shared_ptr<MCMover> mover);

    /// <summary>
    /// The synchronised movers the match being played holds: <see cref="MaxMovers1998"/>; port-only (Redux HD),
    /// <see cref="MaxManyMovers"/> where its map needs MCMatchFeature::ManyUnits, <see cref="MaxMovers"/> where it needs
    /// MCMatchFeature::MoreUnits.
    /// </summary>
    static int32_t RosterLimit();

    /// <summary>Adds a mover to player <paramref name="playerNumber"/>'s roster (first free of 12 slots).</summary>
    void AddToPlayerMoverRoster(int32_t playerNumber, std::shared_ptr<MCMover> mover);

    /// <summary>
    /// Adds a turret to the synchronised roster (at most <see cref="MaxTurrets1998"/>; port-only (Redux HD): at most
    /// <see cref="MaxWideTurrets"/> in a match with MCMatchFeature::ManyTurrets); stores its index in the turret.
    /// </summary>
    void AddToTurretRoster(std::shared_ptr<MCTurret> turret);

    /// <summary>The mover at <paramref name="index"/> of the synchronised roster; null past <see cref="NumMovers"/>.</summary>
    /// <remarks>Issue #25: the index comes from another machine's message.</remarks>
    std::shared_ptr<MCMover> RosterMover(int32_t index) const;

    /// <summary>The turret at <paramref name="index"/> of the synchronised roster; null past <see cref="NumTurrets"/>.</summary>
    /// <remarks>Issue #25: the index comes from another machine's message.</remarks>
    std::shared_ptr<MCTurret> RosterTurret(int32_t index) const;

    /// <summary>Packs <paramref name="chunk"/> (checking it unpacks the same) and queues it.</summary>
    /// <returns>The number queued.</returns>
    int32_t AddWorldStateChunk(MCWorldStateChunk& chunk);

    int32_t AddMissionScriptMessageChunk(int32_t message, int32_t value);

    int32_t AddArtilleryChunk(int32_t commanderId, int32_t strikeType, const MCVector3D& location, int32_t seconds);

    int32_t AddMineChunk(int32_t tileRow, int32_t tileCol, int32_t teamId, int32_t mineState, int32_t explosionType);

    /// <summary>Queues a terrain fire (only buildings, trees, misc terrain objects and tree buildings burn).</summary>
    int32_t AddLightOnFireChunk(MCGameObject& object, int32_t seconds);

    int32_t AddPilotKillStat(MCMover& mover, int32_t killType);

    /// <summary>Packs <paramref name="chunk"/> (checking it unpacks the same) and queues it.</summary>
    int32_t AddWeaponHitChunk(MCWeaponHitChunk& chunk);

    /// <summary>
    /// Builds a weapon-hit chunk for a shot at <paramref name="target"/> and queues it. <paramref name="hitFlag"/> goes
    /// through WeaponHitChunk::Build to BuildMoverTarget.
    /// </summary>
    int32_t AddWeaponHitChunk(MCGameObject& target, MCWeaponShotInfo& shotInfo, int hitFlag);

    /// <summary>Moves up to <paramref name="chunks"/>' size of the queued weapon-hit words into it.</summary>
    /// <returns>How many.</returns>
    size_t GrabWeaponHitChunks(std::span<uint32_t> chunks);

    int32_t ConnectIpx() const;

    /// <summary>Hosts a session named <paramref name="sessionName"/> for <paramref name="maxPlayers"/>.</summary>
    int32_t CreateSession(std::string_view sessionName, std::string_view playerName, int32_t maxPlayers);

    /// <summary>Hosts a session under the scripted game's names.</summary>
    int32_t CreateSession(int32_t maxPlayers);

    /// <summary>Joins session <paramref name="sessionName"/> as <paramref name="playerName"/>.</summary>
    int32_t JoinSession(std::string_view sessionName, std::string_view playerName);

    /// <summary>Joins the scripted game's session under its player name.</summary>
    int32_t JoinSession();

    /// <summary>
    /// Runs the SessionManager's message pump. Port-only (Redux HD): then works on this game's hashing, a share of the
    /// frame (MCDataHashSlice): its inquiry held (<see cref="SendFileInquiry"/>), then the file report owed the host
    /// (<see cref="OweFileReport"/>).
    /// </summary>
    int32_t ProcessReceiveList();

    /// <summary>
    /// Sends chat <paramref name="text"/> to <paramref name="toID"/> (0 = everyone). Port-only (Redux HD): marked as
    /// <paramref name="kind"/> (a player's line, or the game's notice), after its NUL (MCChatKind).
    /// </summary>
    int32_t SendChat(uint32_t toID, std::string_view text, MCChatKind kind = MCChatKind::Said);

    /// <summary>Port: first sends the server this build's rules (<see cref="SendPlayerRules"/>).</summary>
    int32_t SendPlayerCheckIn();

    /// <summary>
    /// Port: sends the server the rules this build plays by (MCMatchRule::Supported): as the session screen opens, with
    /// its answer to a file inquiry and at check-in. Port-only (Redux HD): and after them, the features it has
    /// (MCMatchFeature::Supported).
    /// </summary>
    int32_t SendPlayerRules();

    /// <summary>
    /// Port, the server: sends everyone the rules the match plays by, and plays by them (<see cref="AgreedRules"/> of
    /// those its match options last played, <see cref="Played"/>; without any sent, of <see cref="WantedRules"/>).
    /// </summary>
    int32_t SendMatchRules();

    /// <summary>Port: the rules the server wants: the host's choice (<see cref="MatchOptions"/>), else its own PREFS.</summary>
    uint32_t WantedRules() const;

    /// <summary>
    /// Port, the host: sends everyone what the match plays of its <see cref="MatchOptions"/> (the session screen's
    /// MATCH OPTIONS; <see cref="PlayedOptions"/>), and keeps it as <see cref="Played"/>.
    /// </summary>
    int32_t SendMatchOptions();

    /// <summary>
    /// Port, the host: sends everyone the rules each player's build plays by as it heard them (<see cref="PlayerRules"/>,
    /// its own with them), as one comes: a guest's MATCH OPTIONS then names whose game lacks an option as the host's
    /// does.
    /// </summary>
    void SendPlayersRules();

    /// <summary>
    /// Port: keeps <paramref name="rules"/> as <paramref name="playerId"/>'s (<see cref="PlayerRules"/>), heard by way
    /// of <paramref name="source"/> (its join card, its rules message, the host's word), and logs the player's
    /// capabilities when they're new or changed from <paramref name="before"/> (the rules as they were);
    /// <paramref name="name"/> names a player the session doesn't have yet.
    /// </summary>
    void LearnRules(uint32_t playerId, uint32_t rules, std::string_view source,
                    const std::map<uint32_t, uint32_t>& before, std::string_view name = {});

    /// <summary>Port: LearnRules against <see cref="PlayerRules"/> as they stand.</summary>
    void LearnRules(uint32_t playerId, uint32_t rules, std::string_view source, std::string_view name = {});

    /// <summary>
    /// Port-only (Redux HD): keeps <paramref name="features"/> as <paramref name="playerId"/>'s
    /// (<see cref="PlayerFeatures"/>), heard by way of <paramref name="source"/>, and logs them when they're new or
    /// changed from <paramref name="before"/>.
    /// </summary>
    void LearnFeatures(uint32_t playerId, uint32_t features, std::string_view source,
                       const std::map<uint32_t, uint32_t>& before);

    /// <summary>Port-only (Redux HD): LearnFeatures against <see cref="PlayerFeatures"/> as they stand.</summary>
    void LearnFeatures(uint32_t playerId, uint32_t features, std::string_view source);

    /// <summary>
    /// Port-only (Redux HD): every player's rules and features forgotten (a room left, or hosted again): the next room's
    /// players say theirs again.
    /// </summary>
    void ForgetPlayersRules();

    /// <summary>
    /// Port, the host: sends its match options again (<see cref="SendMatchOptions"/>) when what the match plays of them
    /// has changed: a player's rules came, or a player left.
    /// </summary>
    void UpdateMatchOptions();

    /// <summary>
    /// Port, the host: what the match plays of its <see cref="MatchOptions"/> among the session's players now
    /// (MCPlayedOptions).
    /// </summary>
    MCMatchOptions PlayedOptions() const;

    /// <summary>
    /// Port: MCAgreedRules among the session's other players (with a number); this build plays by its own
    /// (MCMatchRule::Supported).
    /// </summary>
    uint32_t AgreedRules(uint32_t wanted) const;

    /// <summary>
    /// Port, the host: why a game joining with <paramref name="rules"/> and <paramref name="features"/> is refused at
    /// the door: <see cref="RowsRefusing"/>, named as a line names them. None: it comes in.
    /// </summary>
    std::optional<std::string> RefusalFor(uint32_t rules, uint32_t features) const;

    /// <summary>
    /// Port, the host: the MATCH OPTIONS rows a game joining with <paramref name="rules"/> can't play (MCOptionsRefusing
    /// among the room's players), by their names; port-only (Redux HD): and with <paramref name="features"/>, what of the
    /// room's map's needs it lacks, as players see them (MCFeaturesShown). None: it comes in.
    /// </summary>
    std::vector<std::string> RowsRefusing(uint32_t rules, uint32_t features) const;

    /// <summary>
    /// Port-only (hotfix 0.8.1; you: "So B. Then the room has a chance to change and re invite"), the host: why player
    /// <paramref name="name"/>'s game, which MCO's relay carried, was refused at the door (its join card
    /// <paramref name="data"/>, if any), said in the MCO room where its player waits (MCMcoSeats::Said).
    /// </summary>
    void SayRefusedInMco(std::string_view name, std::span<const uint8_t> data) const;

    /// <summary>
    /// Port, the host: its say on player <paramref name="name"/> joining with <paramref name="data"/> (its join card, if
    /// any; MCSessionManager::Admission): <see cref="RefusalFor"/> its rules (none without a card), and a refusal said in
    /// the host's chat.
    /// </summary>
    std::optional<std::string> AdmitJoiner(std::string_view name, std::span<const uint8_t> data) const;

    /// <summary>Port: MCPlayersWithout among the session's other players (with a number).</summary>
    std::vector<uint32_t> PlayersWithout(uint32_t rule) const;

    /// <summary>
    /// Port-only (Redux HD): MCPlayersLacking among the session's other players (with a number), each game's features
    /// those it has (<see cref="FeaturesOf"/>).
    /// </summary>
    std::vector<uint32_t> PlayersLacking(uint32_t features) const;

    /// <summary>
    /// Port-only (Redux HD): the features player <paramref name="playerId"/>'s game has (MCFeaturesHad of what it said,
    /// <see cref="PlayerFeatures"/>, and its rules, <see cref="PlayerRules"/>); none for a game that said neither.
    /// </summary>
    uint32_t FeaturesOf(uint32_t playerId) const;

    /// <summary>
    /// Port-only (Redux HD), the host: the room's map's starting values (<see cref="RoomMap"/>'s) into its match
    /// options, over its own (<see cref="OwnOptions"/>), when the map is another than the one whose values they last
    /// took (<see cref="MapOptionsFrom"/>): a room loading the same map again (shown again, a rematch's picks) keeps the
    /// host's changes. Says whether they took them.
    /// </summary>
    bool TakeMapOptions();

    /// <summary>
    /// Port-only (Redux HD): of <paramref name="features"/>, those every one of the session's other players' games has
    /// (this build has its own, MCMatchFeature::Supported).
    /// </summary>
    uint32_t AgreedFeatures(uint32_t features) const;

    /// <summary>The server's setup message to <paramref name="toID"/> (0 = everyone): the group ids.</summary>
    int32_t SendPlayerSetup(uint32_t toID, uint32_t innerSphereGroupID, uint32_t clanGroupID);

    int32_t SendStartPlanning();

    int32_t SendReadyForBattle();

    int32_t SendPrepareScenario();

    /// <summary>
    /// Records the new server <paramref name="serverID"/>; a machine that just became server announces it and takes
    /// over the movers' orders.
    /// </summary>
    void SetServer(uint32_t serverID);

    /// <summary>The server starts the scenario on every machine.</summary>
    int32_t SendStartScenario(std::span<const int32_t> playerValues, std::string_view missionName);

    int32_t SendEndScenario(int32_t result);

    /// <summary>Sends a player's tactical order for its movers or groups to the server.</summary>
    /// <summary>
    /// Port-only (Redux HD): player <paramref name="checkInId"/>'s <paramref name="units"/>' headlights
    /// <paramref name="on"/> or off (MCMPMessageType::Lights): a client's to the server, the server's to everyone.
    /// </summary>
    int32_t SendLights(int32_t checkInId, std::span<const std::shared_ptr<MCMover>> units, bool on);
    int32_t SendPlayerOrder(MCTacticalOrder& order, bool queued, std::span<const int32_t> moverParts,
                            std::span<const std::weak_ptr<MCMoverGroup>> groups, bool fromGroup);

    int32_t SendPlayerMoverGroup(int32_t groupId, std::span<const std::shared_ptr<MCMover>> movers, int32_t pointIndex);

    int32_t SendPlayerArtillery(int32_t strikeType, const MCVector3D& location, int32_t seconds);

    /// <summary>Broadcasts every rostered mover's move chunk, status chunk and its pilot's order id.</summary>
    int32_t SendMoverUpdate();

    /// <summary>
    /// Port-only: whether a rostered mover's last move chunk said its move goes on past it and its pilot's paths have
    /// changed since (MCMoveChunk::AwaitsMore): its next path or leg planned, or its wait over. The server then sends the
    /// next mover update now, not at its time, so the guests' mechs don't reach that chunk's end first and stop there.
    /// </summary>
    bool MoverCellsAwaited() const;

    /// <summary>
    /// The turrets' targets to everyone: 1998's TurretUpdate, or (port-only, Redux HD) in a match with
    /// MCMatchFeature::ManyTurrets the wide turret update's messages, each numbered as an update.
    /// </summary>
    int32_t SendTurretUpdate();

    int32_t SendMoverWeaponFireUpdate();

    /// <summary>
    /// The turrets' weapon fire to everyone: 1998's TurretWeaponFireUpdate, or (port-only, Redux HD) in a match with
    /// MCMatchFeature::ManyTurrets the wide turret weapon fire's messages.
    /// </summary>
    int32_t SendTurretWeaponFireUpdate();

    int32_t SendMoverCriticalHitUpdate();

    int32_t SendWeaponHitUpdate();

    int32_t SendWorldStateUpdate();

    /// <summary>
    /// Port-only (Redux HD; the workspace's SPEC-coop.md, "The script"): a co-op host's script effects made since the last
    /// (MCAblEffects::TakeKept), to every guest (MCMPMessageType::CoopEffects).
    /// </summary>
    void SendCoopEffects();

    /// <summary>
    /// Port-only (Redux HD; the workspace's SPEC-coop.md, "Drift"): a co-op host's digest of its units and objectives,
    /// to every guest (MCMPMessageType::CoopDigest).
    /// </summary>
    void SendCoopDigest();

    /// <summary>Port-only (Redux HD): a co-op guest's ask for what drifted, to the host (MCMPMessageType::CoopDrift).</summary>
    void SendCoopDrift(const MCCoopDriftReport& report);

    /// <summary>
    /// Port-only (Redux HD): a co-op host's resend of the roster's units <paramref name="indexes"/> (those in it), to
    /// player <paramref name="to"/>, or every guest (MCMPMessageType::CoopUnits).
    /// </summary>
    void SendCoopUnits(std::optional<uint32_t> to, std::span<const uint16_t> indexes);

    /// <summary>Port-only (Redux HD): the digest of each roster unit's state (MCCoopUnitDigest), 0 for one gone.</summary>
    std::vector<uint32_t> CoopUnitDigests();

    /// <summary>
    /// Port-only (Redux HD; the workspace's SPEC-coop.md, "Drift"): a co-op guest's game, each frame, looks for the
    /// host's last digest in its own state; at the round's end it asks for what it didn't find in two rounds running.
    /// </summary>
    void CheckCoopDrift();

    /// <summary>Port-only (Redux HD): the digest of the scenario's objectives (MCCoopObjectivesDigest).</summary>
    static uint64_t CoopObjectivesDigest();

    /// <summary>
    /// Asks every player (port-only, Redux HD: or player <paramref name="to"/> alone, a newcomer given the room) whether it
    /// has mission file <paramref name="fileName"/>. Port: first works out this game's own hash of it
    /// (<see cref="AskedFileHash"/>), for the answers to be checked against. Port-only (Redux HD): the inquiry is held
    /// meanwhile (<see cref="HeldInquiry"/>), its hash worked out a slice of each frame (<see cref="ProcessReceiveList"/>):
    /// asked again meanwhile, the same file's goes to the players of both, another file's takes its place.
    /// </summary>
    int32_t SendFileInquiry(std::string_view fileName, std::optional<uint32_t> to = std::nullopt);

    /// <summary>
    /// Port-only (Redux HD): sends the inquiry about mission file <paramref name="fileName"/>, its hash worked out: to
    /// every player (<paramref name="to"/> none), else to each of <paramref name="to"/> still in the session.
    /// </summary>
    void SendHeldInquiry(std::string_view fileName, const std::optional<std::set<uint32_t>>& to);

    /// <summary>
    /// Port-only (Redux HD): owes player <paramref name="to"/> (the host that asked) a report on mission file
    /// <paramref name="fileName"/>, its data's hash worked out a slice of each frame (<see cref="ProcessReceiveList"/>),
    /// where the inquiry's handler hashed it whole in its frame. It takes the place of a report still owed: only the
    /// latest check is answered.
    /// </summary>
    void OweFileReport(uint32_t to, std::string_view fileName);

    /// <summary>Sends player <paramref name="to"/> the report <paramref name="value"/> on mission file <paramref name="fileName"/>.</summary>
    void SendFileReport(uint32_t to, std::string_view fileName, uint32_t value);

    /// <summary>
    /// Port, the host: what player <paramref name="playerId"/>'s file report (<paramref name="value"/>) says of the file
    /// last asked about: 0 none; from a build that hashes its data (its rules message has MCMatchRule::DataHashV2) the
    /// same data only as <see cref="AskedFileHash"/>; from any other, the file is there, unchecked.
    /// </summary>
    [[nodiscard]] MCFileCheck CheckFileReport(uint32_t playerId, uint32_t value) const;

    /// <summary>The server's per-frame sends: world state and weapons, movers and turrets, each on its timer.</summary>
    int32_t UpdateClients();

    int PlayersInSession() const;

    /// <summary>The ids of the players in this machine's team group, or none without the group.</summary>
    std::optional<std::vector<uint32_t>> PlayersOnHomeTeam() const;

    /// <summary>The ids of the players in the other team's group, or none without the group.</summary>
    std::optional<std::vector<uint32_t>> PlayersOnEnemyTeam() const;

    bool IsMyTeammate(uint32_t playerID) const;

    /// <summary>Whether every numbered player has checked in.</summary>
    bool AllPlayersCheckedIn();

    void SwitchServers();

    /// <summary>
    /// Handles player <paramref name="playerID"/> leaving: host and server hand-over, messages, ending a lone game. Port-only
    /// (Redux HD): in a mission the server hands its units on to a teammate (network/MCMechHandover.h).
    /// </summary>
    void PlayerLeftGame(uint32_t playerID);

    void LeaveSession();

    /// <summary>Clears the rosters, check-ins, teams, timers and queues for the next game.</summary>
    void ResetForNewGame();

    /// <summary>Clears everything <see cref="ResetForNewGame"/> does and the groups, ids, names and roles.</summary>
    void InitStartupParameters();

    /// <summary>Starts a guaranteed message of <paramref name="type"/> in the message buffer.</summary>
    void StartGuaranteedMessage(MCMPMessageType type);

    /// <summary>
    /// Starts a guaranteed message of <paramref name="type"/> in the message buffer and returns it as a
    /// <typeparamref name="T"/>, for <see cref="PutMessage"/> once its fields are set.
    /// </summary>
    /// <remarks>
    /// The fields hold what the buffer holds: the original wrote only the fields it set, so the others keep the bytes of
    /// the last message built there.
    /// </remarks>
    template <class T> T StartGuaranteedMessage(MCMPMessageType type)
    {
        StartGuaranteedMessage(type);
        return ReadLinkupMessage<T>(MsgBuffer);
    }

    /// <summary>Starts a plain message of <paramref name="type"/> in the message buffer.</summary>
    void StartPlainMessage(MCMPMessageType type);

    /// <summary>Writes the message layout <paramref name="message"/> at the start of the message buffer.</summary>
    template <class T> void PutMessage(const T& message)
    {
        static_assert(std::is_trivially_copyable_v<T> && sizeof(T) <= MsgBufferSize);
        std::memcpy(MsgBuffer.data(), &message, sizeof(T));
    }

    /// <summary>The first <paramref name="size"/> bytes of the message buffer.</summary>
    std::span<const uint8_t> Built(size_t size) const { return std::span(MsgBuffer).first(size); }

    /// <summary>
    /// The first <paramref name="size"/> bytes of the message buffer, for a send (which may set its flags). Port
    /// (personal): the send's type and size go in the reports' black box.
    /// </summary>
    std::span<uint8_t> Outgoing(size_t size);

    std::unique_ptr<MCSessionManager> SessionManager;
    /// <summary>Where messages are built.</summary>
    std::array<uint8_t, MsgBufferSize> MsgBuffer{};
    uint32_t AllPlayerGroupID = 0;
    uint32_t InnerSphereGroupID = 0;
    uint32_t ClanGroupID = 0;
    /// <summary>The group of this machine's team (one of the two above).</summary>
    uint32_t HomeTeamGroupID = 0;
    uint32_t EnemyTeamGroupID = 0;
    /// <summary>The server's DPID.</summary>
    uint32_t ServerID = 0;
    /// <summary>The host's DPID (SendToHost; the server takes over when the host leaves).</summary>
    uint32_t HostID = 0;
    int32_t NumLocalMovers = 0;
    int32_t NumMovers = 0;
    int32_t NumTurrets = 0;
    /// <summary>The movers this machine controls.</summary>
    std::array<std::weak_ptr<MCMover>, MaxLocalMovers> LocalMovers{};
    /// <summary>Every synchronised mover, by roster index.</summary>
    std::array<std::weak_ptr<MCMover>, MaxMovers> MoverRoster{};
    /// <summary>
    /// Per player number: its movers, by slot (an order names them so). Port-only (Redux HD): a dropped player's go into
    /// a teammate's free slots (network/MCMechHandover.h), its own left empty.
    /// </summary>
    std::array<std::array<std::weak_ptr<MCMover>, MaxLocalMovers>, MaxLinkupPlayers> PlayerMoverRoster{};
    /// <summary>Every synchronised turret, by roster index (<see cref="AddToTurretRoster"/>'s limit).</summary>
    std::vector<std::weak_ptr<MCTurret>> TurretRoster;
    /// <summary>
    /// Set around a send to have this machine also handle the message itself (the host's own chat, setup, start
    /// planning, ...).
    /// </summary>
    bool HandleOwnMessages = false;
    /// <summary>Whether this machine is the server.</summary>
    bool IsServer = false;
    /// <summary>Whether this machine hosted the session.</summary>
    bool IsHost = false;
    /// <summary>Set when the host left and the server took over.</summary>
    bool HostLeft = false;
    /// <summary>This machine's check-in id (player slot; -1 until known, 0 on a scripted server).</summary>
    int32_t CheckInId = -1;
    /// <summary>This machine's team (-1 until chosen).</summary>
    int32_t HomeTeam = -1;
    /// <summary>
    /// Port: who is on each team, the tech bases and the points pools the mech bay starts from. Set as the match starts
    /// (the session screen's start, or a configured match's); the mech bay reads it, never the session screen.
    /// </summary>
    MPMatchState Match;
    std::string SessionName;
    std::string PlayerName;
    /// <summary>Per player number: checked in (the DPID on a scripted server).</summary>
    std::array<int32_t, MaxLinkupPlayers> PlayerCheckedIn{};
    /// <summary>Per player number: set by message 45 (MCRoomModel::SomeoneCheckedIn).</summary>
    std::array<int32_t, MaxLinkupPlayers> PlayerSessionCheckIn{};
    /// <summary>Port: the rules each player's build plays by (its rules message), by player id.</summary>
    std::map<uint32_t, uint32_t> PlayerRules;
    /// <summary>
    /// Port-only (Redux HD): the features each player's build has (MCMatchFeature bits: its join card, its rules
    /// message, the host's word), by player id; a player its build said none of (an older build's) has none.
    /// </summary>
    std::map<uint32_t, uint32_t> PlayerFeatures;
    /// <summary>
    /// Port-only (Redux HD): what the room's map needs of every game (its room packet's, MCRoomModel::LoadMission; a
    /// configured match's, MPBeginConfiguredMatch): checked at the door (<see cref="RefusalFor"/>), and the match's
    /// features (MCMatchOptions::Features). None without a map.
    /// </summary>
    MCMatchNeeds RoomNeeds;
    /// <summary>
    /// Port-only (Redux HD): what the room's map says of itself (its mission's own time of day, weather and time limit,
    /// its starting values for the match options), read as the room loads it (MCRoomModel::LoadMission), on a guest
    /// too: MATCH OPTIONS' MISSION'S names its own, and a guest that takes the room over has them. None without a map.
    /// </summary>
    MCRoomMap RoomMap;
    /// <summary>
    /// Port-only (Redux HD), the host: the room packet whose starting values its match options last took
    /// (<see cref="TakeMapOptions"/>) in this room; empty: none (a room hosted afresh, CreateSession). A rematch's room
    /// and a room taken over set it to their map.
    /// </summary>
    std::string MapOptionsFrom;
    /// <summary>
    /// Port: this game's MCMissionDataHash of the mission file it last asked the players about (SendFileInquiry), as the
    /// inquiry went out; 0 before.
    /// </summary>
    uint32_t AskedFileHash = 0;

    /// <summary>
    /// Port-only (Redux HD): an inquiry held while this game works out its own hash of the mission file
    /// (<see cref="SendFileInquiry"/>): whom it goes to (none: every player; else the newcomers asked alone), and the work.
    /// </summary>
    struct MCHeldInquiry
    {
        std::optional<std::set<uint32_t>> To;
        MCDataHashJob Job;
    };

    /// <summary>Port-only (Redux HD): the inquiry held, if one is.</summary>
    std::optional<MCHeldInquiry> HeldInquiry;

    /// <summary>Port-only (Redux HD): a file report owed (<see cref="OweFileReport"/>): to whom, and its work.</summary>
    struct MCOwedReport
    {
        uint32_t To = 0;
        MCDataHashJob Job;
    };

    /// <summary>Port-only (Redux HD): the file report owed the host, if one is.</summary>
    std::optional<MCOwedReport> OwedReport;
    /// <summary>
    /// Port-only (Redux HD): when <see cref="ProcessReceiveList"/> last ran (once a frame), for the frame's share its
    /// hashing takes.
    /// </summary>
    std::optional<std::chrono::steady_clock::time_point> LastReceived;
    /// <summary>
    /// Port: the rules the match plays by (MCMatchRule bits; the server's rules message): none, the original's game,
    /// until the server sends them.
    /// </summary>
    uint32_t MatchRules = 0;
    /// <summary>
    /// Port, the host: its match options, as it chose them (from its command line's, until it changes them); what the
    /// match plays of them is <see cref="Played"/>.
    /// </summary>
    MCMatchOptions MatchOptions = GameConfiguration.Options;
    /// <summary>
    /// Port-only (Redux HD), the host: its own match options: its command line's, with each change it made in MATCH
    /// OPTIONS (a room taken over: what the room played). The rows a room's map leaves out start at these
    /// (<see cref="TakeMapOptions"/>).
    /// </summary>
    MCMatchOptions OwnOptions = GameConfiguration.Options;
    /// <summary>
    /// Port: the match options the match plays (MCScenarioLoad, the session screen's MATCH OPTIONS): those the host last
    /// sent, on a guest its last match options message; none (the mission's own, no rules) until then.
    /// </summary>
    MCMatchOptions Played;
    /// <summary>Set by the start-planning message: the players are in logistics.</summary>
    bool InLogistics = false;
    /// <summary>Whether a mission runs (UpdateClients only sends then).</summary>
    bool InMission = false;
    /// <summary>
    /// Set by the prepare-scenario message and cleared once the scenario starts: a dropped connection then ends the
    /// scenario instead of going back to the session screen.
    /// </summary>
    bool PrepareScenarioReceived = false;
    /// <summary>
    /// Port-only (Redux HD): the session was lost while the scenario started up, when the original only counted the
    /// word (DPSYS_SESSIONLOST), which the port's DirectPlay gives once: the scenario takes it as it waits for the host's
    /// start, or once its start-up turns have ended (TakeHeldSessionLoss).
    /// </summary>
    bool SessionLostHeld = false;
    /// <summary>The scenario result the end-scenario message carried.</summary>
    int32_t ScenarioResult = 0;
    /// <summary>Each player's DPID and team.</summary>
    std::array<MCMPPlayerTeam, MaxLinkupPlayers> PlayerTeams{};
    /// <summary>The chat handler (HandleAppChat; the logistics screens and the mission install their own).</summary>
    std::function<void(MCFidpMessage& msg)> ChatCallback;
    /// <summary>scenarioTime of the next mover update.</summary>
    float NextMoverUpdateTime = 0;
    /// <summary>Seconds between mover updates.</summary>
    float MoverUpdateFrequency = 0;
    /// <summary>
    /// Port-only: the share of <see cref="MoverUpdateFrequency"/> since the last mover update before a mover awaiting
    /// more of its move (<see cref="MoverCellsAwaited"/>) has the next sent early: at most three a regular interval.
    /// </summary>
    static constexpr float EarlyMoverUpdateShare = 1.0f / 3.0f;
    /// <summary>The number of the next mover update (receivers drop older ones, by MCSerialBefore).</summary>
    uint16_t MoverUpdateSequence = 0;
    float NextTurretUpdateTime = 0;
    float TurretUpdateFrequency = 0;
    /// <summary>The number of the next turret update (receivers drop older ones, by MCSerialBefore).</summary>
    uint16_t TurretUpdateSequence = 0;
    float NextWorldStateUpdateTime = 0;
    float WorldStateUpdateFrequency = 0;

    /// <summary>Port-only (Redux HD; the workspace's SPEC-coop.md, "Drift"): a co-op mission's check, from its start.</summary>
    struct MCCoopCheck
    {
        /// <summary>The host's: when, in the mission's seconds, it sends its next digest.</summary>
        float NextDigestTime = MCCoopDigestSeconds;
        /// <summary>A guest's: the host's last digest of each roster unit, and whether it's been found here.</summary>
        std::vector<uint32_t> HostUnits;
        std::vector<MCCoopMatch> Matches;
        /// <summary>A guest's: the host's last digest of the objectives, and whether it's been found here.</summary>
        std::optional<uint64_t> HostObjectives;
        bool ObjectivesFound = false;
        /// <summary>A guest's: when, in the mission's seconds, its look for the host's last digest ends; none open.</summary>
        std::optional<float> RoundEnd;
        /// <summary>A guest's: the roster's units not found in the last digest (asked for on the second).</summary>
        std::vector<uint8_t> DifferedLast;
        /// <summary>A guest's: whether the objectives weren't found in the last digest.</summary>
        bool ObjectivesDifferedLast = false;
        /// <summary>A guest's: whether this mission's drift went in its report (once a mission).</summary>
        bool Reported = false;
        /// <summary>A guest's: how many units, and the objectives, it asked the host for this mission.</summary>
        uint32_t Asked = 0;
    };

    MCCoopCheck CoopCheck;
    /// <summary>
    /// Port-only (Redux HD): the co-op mission's instance number (MCCoopMissionBits wide), counted by the host at each
    /// start and taken by its guests from the start's message: its in-mission messages carry it (network/MCCoopMessages.h).
    /// </summary>
    uint16_t CoopMission = 0;
    /// <summary>
    /// The update periods in seconds, as InitUpdateFrequencies settled them: mover updates, turret updates, world-state
    /// (and weapon) updates.
    /// </summary>
    std::array<float, 3> BroadcastFrequencies{};
    /// <summary>Queued packed weapon-hit chunks.</summary>
    std::vector<uint32_t> WeaponHitChunks;
    /// <summary>Queued packed world-state chunks.</summary>
    std::vector<uint32_t> WorldStateChunks;
    /// <summary>Per world-state type: how many were queued since the last update (statistics).</summary>
    std::array<int32_t, MCWorldStateChunk::NumTypes> WorldStateChunkTally{};
};

/// <summary>The multiplayer game, or null in a single-player game.</summary>
std::shared_ptr<MCMultiPlayer> MultiPlayer();

/// <summary>
/// Player <paramref name="name"/> left the session screen: says so, and (OK, or 15 seconds) back to the main menu, or
/// out of a lobby's game.
/// </summary>
void ShowPlayerLeft(std::string_view name);

/// <summary>Shows <paramref name="text"/> in <paramref name="dialog"/> with one OK button, which runs <paramref name="exit"/>.</summary>
void ShowOkDialog(MCMenuDialog& dialog, std::string_view text, std::function<void()> exit);

/// <summary>Shows <paramref name="text"/> in the logistics screen's message dialog with no button: the game waits.</summary>
void ShowWaitingDialog(std::string_view text);

/// <summary>Shows the "connecting" dialog of the logistics screen (a waiting dialog), drawn at once.</summary>
void ShowConnectStatus();

/// <summary>Hides the "connecting" dialog.</summary>
void DestroyConnectStatusWindow();

/// <summary>Reads the Multiplayer block of the game system file (WarpFactor).</summary>
int32_t LoadMultiplayerGameSystem(MCFitIniFile& file);
