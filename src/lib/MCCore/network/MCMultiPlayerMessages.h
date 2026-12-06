#pragma once

// Original source: mcx\network\multplyr.cpp: the game's message types and the fixed layouts its send functions build
// in MultiPlayer's message buffer. The struct names are the port's (the original wrote through raw pointers). The
// update messages (mover, turret, weapon fire, hits, world state) are arrays of packed chunks and are built in place.

#include "linkup/MCLinkupMessages.h"
#include <algorithm>
#include <array>
#include <optional>
#include <span>

/// <summary>
/// The game's message types (bits 0-9 of the linkup header), handled by MultiPlayerApplicationCallback. 6, 9 and 12
/// are the linkup layer's, passed on.
/// </summary>
/// <remarks>The names are the port's (after the handlers); the values are the original's (wire format).</remarks>
enum class MCMPMessageType : uint16_t
{
    NewServer = 6,
    PlayerRemoved = 9,
    Latency = 12,
    Chat = 13,
    PlayerCheckIn = 15,
    PlayerSetup = 16,
    PlayerCheckInReceipt = 17,
    StartPlanning = 19,
    StartScenario = 20,
    EndScenario = 21,
    PlayerOrder = 22,
    PlayerMoverGroup = 23,
    PlayerArtillery = 24,
    MoverUpdate = 25,
    TurretUpdate = 26,
    MoverWeaponFireUpdate = 27,
    TurretWeaponFireUpdate = 28,
    MoverCriticalHitUpdate = 29,
    WeaponHitUpdate = 30,
    WorldStateUpdate = 31,
    DeployForce = 32,
    RemoveForce = 33,
    PlayerUpdate = 34,
    PrepareScenario = 35,
    ReadyForBattle = 36,
    FileInquiry = 37,
    FileReport = 38,
    LoadMission = 39,
    Start = 40,
    JoinTeam = 41,
    SwitchScreen = 42,
    RPUpdate = 43,
    TechbaseChange = 44,
    SessionCheckIn = 45,
    /// <summary>Port: a configured match (<c>MPGameConfiguration</c>): teams, tech bases, points and the mission in one.</summary>
    StartMatch = 46,
    /// <summary>
    /// Port: a player's build's gameplay rules beyond the original and the match options it plays (<c>MCMatchRule</c>
    /// bits, a long), to the server as the session screen opens, with its answer to a file inquiry and before its
    /// check-in. A build without them sends none, and ignores both rule messages. Port-only (Redux HD): then the
    /// features it has (<c>MCMPPlayerRulesMessage</c>), which an earlier build doesn't read.
    /// </summary>
    PlayerRules = 47,
    /// <summary>
    /// Port: the rules the match plays by (a long), from the server before the scenario starts: its own choices that
    /// every player's build plays by.
    /// </summary>
    MatchRules = 48,
    /// <summary>
    /// Port: what the match plays of the host's match options (<c>MCMPMatchOptionsMessage</c>), to everyone as it
    /// changes and before the match starts. A build without them ignores it, and shows the mission's own weather and
    /// time of day.
    /// </summary>
    MatchOptions = 49,
    /// <summary>
    /// Port: the rules each player's build plays by as the host heard them (<c>MCMPPlayersRulesMessage</c>), to everyone
    /// as they come: every player's MATCH OPTIONS names whose game lacks an option. A build without it ignores it.
    /// </summary>
    PlayersRules = 50,
    /// <summary>
    /// Port: the sender's game restarts into an update and joins again (a guest) or hosts the room again (the host):
    /// the room keeps its place (network/MCLobbyUpdate.h). A header alone. The host sends it to the guests whose rules
    /// have MCMatchRule::RejoinsHost; a build without it ignores it.
    /// </summary>
    Updating = 51,
    /// <summary>
    /// Port: the sender's restart into an update is off after its Updating (the update failed, or the match started
    /// first): it stays, and the room no longer keeps its place (network/MCLobbyUpdate.h). A header alone; a build
    /// without it ignores it.
    /// </summary>
    RestartOff = 52,
    /// <summary>
    /// Port-only (Redux HD): a player's LIGHTS (<c>MCMPLightsMessage</c>), to the server, which turns them and sends it on
    /// to everyone (mission/MCNightLights.h). Sent only in a match whose rules have MCMatchRule::NightLights, so every
    /// game in it knows it.
    /// </summary>
    Lights = 53,
    /// <summary>
    /// Port-only (Redux HD): a dropped player's units handed to its teammates (<c>MCMPHandoverMessage</c>), from the
    /// server to everyone as the player's leave reaches it in a mission (network/MCMechHandover.h): each unit's new
    /// player and slot. A build without it ignores it, and goes on showing the units as the dropped player's.
    /// </summary>
    Handover = 54,
    /// <summary>
    /// Port-only (Redux HD): the host's room ends (<c>MCMPLongMessage</c>, its value an <c>MCRoomEnd::MCHow</c>): the host
    /// closes it (its EXIT), or hosts it again for a rematch (REMATCH at the results), which its guests join again
    /// (network/MCRoomEnd.h). Sent to everyone; a build without MCMatchRule::Rematch ignores it.
    /// </summary>
    RoomEnds = 55,
    /// <summary>
    /// Port-only (Redux HD; SPEC-mco-hosting.md): the host's internet game is an MCO room too
    /// (<c>MCMPMcoRoomMessage</c>), to each guest whose build has MCMatchRule::Rematch (Redux HD's), which sits in it
    /// quietly (network/MCMcoSeats.h). A build without seats ignores it.
    /// </summary>
    McoRoom = 56,
    /// <summary>
    /// Port-only (Redux HD): a guest's seat in its host's MCO room (<c>MCMPMcoSeatMessage</c>), to the host: asked for
    /// as the room's word comes, then taken (its MCO id) or not as MCO answers.
    /// </summary>
    McoSeat = 57,
    /// <summary>
    /// Port-only (Redux HD): MCO's players waiting in the host's internet game's room (<c>MCMPMcoWaitingMessage</c>), to
    /// each guest told the room as they change: the room's WAITING cards.
    /// </summary>
    McoWaiting = 58,
    /// <summary>
    /// Port-only (Redux HD): a line of the host's MCO room in its session's chat (<c>MCMPMcoChatMessage</c>), to each
    /// Redux HD guest: a waiting player's line, or MCO's own about one (SPEC-mco-hosting.md's "The chat").
    /// </summary>
    McoChat = 59,
    /// <summary>
    /// Port-only (Redux HD): a guest's word to its host, as its room opens (<c>MCFIGuaranteedMessageHeader</c> alone),
    /// that it seats a player who joins after itself: the host then gives a newcomer the room as it stands, and nobody
    /// else's room opens again (MCRoomModel::WatchRoom). A host without it ignores it; a guest without it is shown the
    /// room again with everyone, by the 1998 game's messages.
    /// </summary>
    SeatsInPlace = 60,
    /// <summary>
    /// Port-only (Redux HD): the turret update of a match whose map needs MCMatchFeature::ManyTurrets
    /// (<c>MCMPWideTurretUpdateMessage</c>): 1998's TurretUpdate from a 16-bit roster index on, as many turrets as a
    /// message holds, each message numbered as an update of its own. Sent only in such a match, so every game in it
    /// knows it.
    /// </summary>
    WideTurretUpdate = 61,
    /// <summary>
    /// Port-only (Redux HD): the turret weapon fire of such a match (<c>MCMPWideTurretFireMessage</c>): each firing
    /// turret's 16-bit roster index and number of chunks, then the chunks, in as many messages as it takes.
    /// </summary>
    WideTurretFire = 62,
    /// <summary>
    /// Port-only (Redux HD): the mover update of a match whose map needs MCMatchFeature::ManyUnits
    /// (<c>MCMPWideMoverUpdateMessage</c>): 1998's MoverUpdate for the movers from a roster index on, as many as a
    /// message holds, each message numbered as an update of its own. Sent only in such a match, so every game in it
    /// knows it.
    /// </summary>
    WideMoverUpdate = 63,
    /// <summary>
    /// Port-only (Redux HD): the mover update of a match whose map needs MCMatchFeature::MoreUnits
    /// (<c>MCMPMoreUnitsMoverUpdateMessage</c>): the wide mover update with its first mover and count in 16 bits. This and
    /// the four after it are sent only in such a match, so every game in it knows them (network/MCMoreUnitsMessages.h).
    /// </summary>
    MoreUnitsMoverUpdate = 64,
    /// <summary>
    /// Port-only (Redux HD): the movers' weapon fire of such a match (<c>MCMPWideTurretFireMessage</c>'s layout): each
    /// firing mover's 16-bit roster index and number of chunks, then the chunks, each its word and its index's rest
    /// (MCMoreUnitsChunkBytes), in as many messages as it takes.
    /// </summary>
    MoreUnitsMoverFire = 65,
    /// <summary>Port-only (Redux HD): the turrets' weapon fire of such a match, as its movers' (MoreUnitsMoverFire).</summary>
    MoreUnitsTurretFire = 66,
    /// <summary>
    /// Port-only (Redux HD): the movers' critical hits and radio lines of such a match
    /// (<c>MCMPMoreUnitsCriticalHitsMessage</c>): each mover's 16-bit roster index and its critical hit and radio counts,
    /// then their bytes, in as many messages as it takes.
    /// </summary>
    MoreUnitsCriticalHits = 67,
    /// <summary>
    /// Port-only (Redux HD): the turret update of such a match (<c>MCMPWideTurretUpdateMessage</c>'s head): each turret's
    /// target as a 16-bit mover roster index (MCMoreUnitsNoTarget for none), from a 16-bit roster index on.
    /// </summary>
    MoreUnitsTurretUpdate = 68,
    /// <summary>
    /// Port-only (Redux HD; the workspace's SPEC-coop.md, "The script"): a co-op mission's script's effects, the host's
    /// to its guests (<c>MCMPCoopEffectsMessage</c>, network/MCCoopMessages.h).
    /// </summary>
    CoopEffects = 69,
    /// <summary>
    /// Port-only (Redux HD; the workspace's SPEC-coop.md, "Drift"): a co-op host's digest of the objectives and each
    /// unit's state (<c>MCMPCoopDigestMessage</c>, network/MCCoopDrift.h), every few seconds.
    /// </summary>
    CoopDigest = 70,
    /// <summary>Port-only (Redux HD): a co-op guest's ask for the units that drifted (<c>MCMPCoopDriftMessage</c>).</summary>
    CoopDrift = 71,
    /// <summary>Port-only (Redux HD): a co-op host's resend of units' states in full (<c>MCMPCoopUnitsMessage</c>).</summary>
    CoopUnits = 72
};

/// <summary>The header word of a guaranteed game message of <paramref name="type"/>.</summary>
constexpr uint16_t GuaranteedHeader(MCMPMessageType type)
{
    return static_cast<uint16_t>(FIMSG_GUARANTEED | static_cast<uint16_t>(type));
}

/// <summary>The header word of a plain game message of <paramref name="type"/>.</summary>
constexpr uint16_t PlainHeader(MCMPMessageType type)
{
    return static_cast<uint16_t>(type);
}

#pragma pack(push, 1)

/// <summary>Chat (guaranteed): a flag, then the zero-terminated text; sent as strlen(text) + 10 bytes.</summary>
/// <remarks>Fixed layout; the text follows it.</remarks>
struct MCMPChatMessage : public MCFIGuaranteedMessageHeader
{
    /// <summary>1 when sent to everyone (receiver 0).</summary>
    uint8_t ToAll = 0;
};

static_assert(sizeof(MCMPChatMessage) == 9);

/// <summary>
/// Port-only (Redux HD): what a chat line is, said in two bytes after its text's NUL (<see cref="MCChatTrailerMark"/>,
/// then the kind): a player's line, or the game's own notice sent as its player's line ("Ann has left the game."),
/// which the room shows as the game's, with no sender. Every receiver (1998's, upstream's, earlier Redux HD's) reads
/// the text to its NUL, so takes none of it; a line without them (from those builds) is read by its text, as before.
/// </summary>
enum class MCChatKind : uint8_t
{
    Said = 'S',
    Notice = 'N',
};

/// <summary>The first of the two bytes after a chat line's NUL that say its kind (<see cref="MCChatKind"/>).</summary>
inline constexpr uint8_t MCChatTrailerMark = 0xc7;
/// <summary>The bytes after a chat line's NUL: the mark, then the kind.</summary>
inline constexpr size_t MCChatTrailerSize = 2;

/// <summary>
/// The kind <paramref name="message"/> (a chat message, its header too) says after its text's NUL; none without it (an
/// earlier build's or 1998's line, or bytes that aren't a kind).
/// </summary>
inline std::optional<MCChatKind> MCChatKindOf(std::span<const uint8_t> message)
{
    if (message.size() <= sizeof(MCMPChatMessage))
    {
        return std::nullopt;
    }

    const std::span<const uint8_t> text = message.subspan(sizeof(MCMPChatMessage));
    const auto end = std::ranges::find(text, uint8_t{0});

    if (static_cast<size_t>(text.end() - end) <= MCChatTrailerSize || end[1] != MCChatTrailerMark)
    {
        return std::nullopt;
    }

    const auto kind = static_cast<MCChatKind>(end[2]);
    return kind == MCChatKind::Said || kind == MCChatKind::Notice ? std::optional(kind) : std::nullopt;
}

/// <summary>Player check-in and ready-for-battle (guaranteed): the sender's check-in id and home team.</summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPPlayerCheckInMessage : public MCFIGuaranteedMessageHeader
{
    int8_t CheckInId = 0;
    int8_t HomeTeam = 0;
};

static_assert(sizeof(MCMPPlayerCheckInMessage) == 10);

/// <summary>Player setup (guaranteed): the server's group ids.</summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPPlayerSetupMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t AllPlayerGroupID = 0;
    uint32_t ClanGroupID = 0;
    uint32_t InnerSphereGroupID = 0;
};

static_assert(sizeof(MCMPPlayerSetupMessage) == 0x14);

/// <summary>
/// Port-only (Redux HD): MCMPMessageType::McoRoom: the MCO room's id, its name, password (a private game's code) and
/// most players, as the host hosted it; each text zero-terminated in its field.
/// </summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPMcoRoomMessage : public MCFIGuaranteedMessageHeader
{
    std::array<char, 33> RoomId{};
    std::array<char, 25> Name{};
    std::array<char, 9> Password{};
    int8_t MaxPlayers = 0;
};

static_assert(sizeof(MCMPMcoRoomMessage) == 0x4c);

/// <summary>
/// Port-only (Redux HD): MCMPMessageType::McoSeat: the guest's seat (an <c>MCMcoSeats::MCSeat</c>) and, taken, its MCO
/// id, zero-terminated.
/// </summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPMcoSeatMessage : public MCFIGuaranteedMessageHeader
{
    uint8_t Seat = 0;
    std::array<char, 33> ClientId{};
};

static_assert(sizeof(MCMPMcoSeatMessage) == 0x2a);

/// <summary>
/// Port-only (Redux HD): MCMPMessageType::McoWaiting: how many of MCO's players wait, each its MCO name (zero-terminated)
/// and whether it's READY.
/// </summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPMcoWaitingMessage : public MCFIGuaranteedMessageHeader
{
    struct Player
    {
        std::array<char, 17> Name{};
        uint8_t Ready = 0;
    };

    uint8_t Count = 0;
    std::array<Player, 6> Players{};
};

static_assert(sizeof(MCMPMcoWaitingMessage) == 0x75);

/// <summary>
/// Port-only (Redux HD): MCMPMessageType::McoChat: the line as the chat holds it (the 1998 bytes, no SMUTI codes),
/// zero-terminated: the chat's longest (MCLogChat::MaxLength) and its zero.
/// </summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPMcoChatMessage : public MCFIGuaranteedMessageHeader
{
    std::array<char, 256> Line{};
};

static_assert(sizeof(MCMPMcoChatMessage) == 0x108);

/// <summary>Check-in receipt (guaranteed, to the server): the check-in id; also end scenario: the result.</summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPLongMessage : public MCFIGuaranteedMessageHeader
{
    int32_t Value = 0;
};

static_assert(sizeof(MCMPLongMessage) == 0xc);

/// <summary>
/// Port-only (Redux HD): a player's rules message (MCMPMessageType::PlayerRules) with its second word, the features its
/// build has (<c>MCMatchFeature</c> bits). A build that reads the rules alone (MCMPLongMessage) reads the first word and
/// leaves the rest; an earlier build's message, the first word alone, says no feature.
/// </summary>
struct MCMPPlayerRulesMessage : public MCMPLongMessage
{
    uint32_t Features = 0;
};

static_assert(sizeof(MCMPPlayerRulesMessage) == 0x10);

/// <summary>
/// Port: what the match plays of the host's match options (guaranteed, <c>MCMatchOptions</c>, as far as every player's
/// build plays them): the weather and time of day every player sees (<see cref="MissionOwn"/>: the mission's own; else an
/// <c>MCWeatherKind</c>, an <c>MCTimeOfDay</c>) and the rules (<c>MCMatchRule</c> bits). A longer message (a later
/// build's) is read as far as this one goes.
/// </summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPMatchOptionsMessage : public MCFIGuaranteedMessageHeader
{
    /// <summary>The weather or time of day of a mission's own choosing.</summary>
    static constexpr int8_t MissionOwn = -1;

    int8_t Weather = MissionOwn;
    int8_t TimeOfDay = MissionOwn;
    uint32_t Rules = 0;
};

static_assert(sizeof(MCMPMatchOptionsMessage) == 0xe);

/// <summary>
/// Port-only (Redux HD): the match options message with what the match's map needs of every game after it
/// (MCMatchOptions::Features, <c>MCMatchFeature</c> bits); an earlier build reads the options and leaves it, and an
/// earlier host's message says none.
/// </summary>
struct MCMPMatchFeaturesMessage : public MCMPMatchOptionsMessage
{
    uint32_t Features = 0;
};

static_assert(sizeof(MCMPMatchFeaturesMessage) == 0x12);

/// <summary>Port: the players' rules as the host heard them (MCMPMessageType::PlayersRules), the first Count used.</summary>
struct MCMPPlayersRulesMessage : public MCFIGuaranteedMessageHeader
{
    /// <summary>A player's id and its build's rules (MCMatchRule bits).</summary>
    struct Said
    {
        uint32_t PlayerId = 0;
        uint32_t Rules = 0;
    };

    uint8_t Count = 0;
    std::array<Said, MaxLinkupPlayers> Players{};
};

static_assert(sizeof(MCMPPlayersRulesMessage) == 0x39);

/// <summary>
/// Port-only (Redux HD): the players' rules message with each player's features after it (<c>MCMatchFeature</c> bits),
/// in the players' order; an earlier build reads the rules and leaves them, and an earlier host's message says none.
/// </summary>
struct MCMPPlayersFeaturesMessage : public MCMPPlayersRulesMessage
{
    std::array<uint32_t, MaxLinkupPlayers> Features{};
};

static_assert(sizeof(MCMPPlayersFeaturesMessage) == 0x51);

/// <summary>The most units a Lights message names: a player's movers (MCMultiPlayer::MaxLocalMovers).</summary>
inline constexpr size_t MaxLightsParts = 12;

/// <summary>Port-only: a player's units' headlights turned on or off (MCMPMessageType::Lights), the first Count used.</summary>
struct MCMPLightsMessage : public MCFIGuaranteedMessageHeader
{
    /// <summary>The player whose units they are.</summary>
    int8_t CheckInId = 0;
    /// <summary>1: on; 0: off.</summary>
    uint8_t On = 0;
    uint8_t Count = 0;
    /// <summary>The units' part ids.</summary>
    std::array<uint16_t, MaxLightsParts> Parts{};
};

static_assert(sizeof(MCMPLightsMessage) == 0x23);

/// <summary>The most units a Handover message names: a player's movers (MCMultiPlayer::MaxLocalMovers).</summary>
inline constexpr size_t MaxHandoverUnits = 12;

/// <summary>
/// Port-only: player <see cref="Leaver"/>'s units handed on (MCMPMessageType::Handover), the first Count used: each
/// by its part id, with its new player (number) and slot in that player's roster.
/// </summary>
struct MCMPHandoverMessage : public MCFIGuaranteedMessageHeader
{
    struct Unit
    {
        uint16_t Part = 0;
        int8_t Player = 0;
        int8_t Slot = 0;
    };

    /// <summary>The player who left (its number).</summary>
    int8_t Leaver = 0;
    uint8_t Count = 0;
    std::array<Unit, MaxHandoverUnits> Units{};
};

static_assert(sizeof(MCMPHandoverMessage) == 0x3a);

/// <summary>Player order (guaranteed, to the server): a tactical order packed into two words.</summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPPlayerOrderMessage : public MCFIGuaranteedMessageHeader
{
    int8_t CheckInId = 0;
    /// <summary>Bit 0: queued; bit 5: the order came from a group; bits 1-4: 1 &lt;&lt; (group id + 1) per group.</summary>
    uint8_t Flags = 0;
    /// <summary>
    /// The way point of an order to a point (MCTacticalOrder::IsToPoint), its x and y as float bits; any other order's
    /// hold nothing: zeros, or an older game's leftover bytes.
    /// </summary>
    uint32_t OrderParam1 = 0;
    uint32_t OrderParam2 = 0;
    /// <summary>TacticalOrder::Pack's two words.</summary>
    std::array<uint32_t, 2> PackedOrder{};
};

static_assert(sizeof(MCMPPlayerOrderMessage) == 0x1a);

/// <summary>Player mover group (guaranteed): which movers form a group and its point man.</summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPPlayerMoverGroupMessage : public MCFIGuaranteedMessageHeader
{
    int8_t CheckInId = 0;
    int8_t GroupId = 0;
    /// <summary>(1 &lt;&lt; local index per mover) &lt;&lt; 4 | the point man's local index.</summary>
    uint16_t Members = 0;
};

static_assert(sizeof(MCMPPlayerMoverGroupMessage) == 0xc);

/// <summary>Player artillery (guaranteed): the target's x and y and the packed ArtilleryChunk.</summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPPlayerArtilleryMessage : public MCFIGuaranteedMessageHeader
{
    float TargetX = 0;
    float TargetY = 0;
    uint32_t ArtilleryData = 0;
};

static_assert(sizeof(MCMPPlayerArtilleryMessage) == 0x14);

/// <summary>
/// Start scenario (guaranteed, to everyone): per player a value (the caller's array), per mover a flag byte (bit 0:
/// the pilot escapes by ejecting), then the mission name; sent as strlen(name) + 0x39 bytes.
/// </summary>
/// <remarks>Fixed layout; the name follows it.</remarks>
struct MCMPStartScenarioMessage : public MCFIGuaranteedMessageHeader
{
    std::array<int32_t, MaxLinkupPlayers> PlayerValues{};
    std::array<uint8_t, 24> MoverFlags{};
};

static_assert(sizeof(MCMPStartScenarioMessage) == 0x38);

/// <summary>
/// Load mission, start and file report (guaranteed): a word, then a file name; sent as strlen(name) + 0xd bytes.
/// The word is a file report's checksum and is not written by the others.
/// </summary>
/// <remarks>Fixed layout; the name follows it.</remarks>
struct MCMPFileNameMessage : public MCFIGuaranteedMessageHeader
{
    int32_t Value = 0;
};

static_assert(sizeof(MCMPFileNameMessage) == 0xc);

/// <summary>Join team (guaranteed, from the host): the player, the team (0 = none) and the slot on it.</summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPJoinTeamMessage : public MCFIGuaranteedMessageHeader
{
    uint32_t PlayerID = 0;
    int8_t Team = 0;
    int8_t Slot = 0;
};

static_assert(sizeof(MCMPJoinTeamMessage) == 0xe);

/// <summary>
/// Two longs (guaranteed, from the session screen): switch screen (the screen; the second unused), RP update (the
/// points, then the team) and tech base change (the team, then the tech base).
/// </summary>
/// <remarks>Fixed layout.</remarks>
struct MCMPTwoLongMessage : public MCFIGuaranteedMessageHeader
{
    int32_t Value1 = 0;
    int32_t Value2 = 0;
};

static_assert(sizeof(MCMPTwoLongMessage) == 0x10);

/// <summary>One player of a configured match: the id, the team (1 or 2) and the slot on it.</summary>
struct MCMPMatchPlayer
{
    uint32_t PlayerID = 0;
    int8_t Team = 0;
    int8_t Slot = 0;
};

static_assert(sizeof(MCMPMatchPlayer) == 6);

/// <summary>
/// Start match (guaranteed, from the host): the whole of a configured match. A guest that gets it puts the players on
/// their teams, sets the tech bases and points and goes to the mech bay, without the session screen.
/// </summary>
/// <remarks>Fixed layout; the mission's bare name (zero-terminated) follows it.</remarks>
struct MCMPStartMatchMessage : public MCFIGuaranteedMessageHeader
{
    static constexpr size_t MaxMatchPlayers = 6;

    /// <summary>Each team's resource point pool.</summary>
    int32_t Team1Points = 0;
    int32_t Team2Points = 0;
    int8_t Team1TechBase = 1;
    int8_t Team2TechBase = -1;
    uint8_t NumPlayers = 0;
    std::array<MCMPMatchPlayer, MaxMatchPlayers> Players{};
};

static_assert(sizeof(MCMPStartMatchMessage) == 0x37);

/// <summary>
/// Port-only (Redux HD): a wide turret update's head (MCMPMessageType::WideTurretUpdate, plain): then, to the message's
/// end, a byte per turret from roster index <see cref="First"/> on, as 1998's TurretUpdate has for each from 0.
/// </summary>
struct MCMPWideTurretUpdateMessage
{
    uint16_t Header = 0;
    /// <summary>The message's number (receivers drop older ones, as 1998's update's).</summary>
    uint16_t Sequence = 0;
    uint16_t First = 0;
};

static_assert(sizeof(MCMPWideTurretUpdateMessage) == 6);

/// <summary>
/// Port-only (Redux HD): a wide turret weapon fire's head (MCMPMessageType::WideTurretFire): then <see cref="Count"/>
/// entries (<c>MCMPWideTurretFireEntry</c>), then their chunks in the entries' order.
/// </summary>
struct MCMPWideTurretFireMessage : public MCFIGuaranteedMessageHeader
{
    uint16_t Count = 0;
};

static_assert(sizeof(MCMPWideTurretFireMessage) == 0xa);

/// <summary>Port-only (Redux HD): a firing turret in a wide turret weapon fire: its roster index and its chunks' number.</summary>
struct MCMPWideTurretFireEntry
{
    uint16_t Index = 0;
    uint8_t Chunks = 0;
};

static_assert(sizeof(MCMPWideTurretFireEntry) == 3);

/// <summary>
/// Port-only (Redux HD): a wide mover update's head (MCMPMessageType::WideMoverUpdate, plain): then, as 1998's
/// MoverUpdate has them for every mover, the move chunks of the <see cref="Count"/> movers from roster index
/// <see cref="First"/> on (a word each), their status chunks (a word each) and their pilots' order ids (a byte each).
/// </summary>
struct MCMPWideMoverUpdateMessage
{
    uint16_t Header = 0;
    /// <summary>The message's number (receivers drop older ones, as 1998's update's).</summary>
    uint16_t Sequence = 0;
    uint8_t First = 0;
    uint8_t Count = 0;
};

static_assert(sizeof(MCMPWideMoverUpdateMessage) == 6);

/// <summary>
/// Port-only (Redux HD): a MoreUnits match's mover update's head (MCMPMessageType::MoreUnitsMoverUpdate, plain): the wide
/// mover update's, its first mover and count in 16 bits; then the movers as it has them.
/// </summary>
struct MCMPMoreUnitsMoverUpdateMessage
{
    uint16_t Header = 0;
    /// <summary>The message's number (receivers drop older ones, as 1998's update's).</summary>
    uint16_t Sequence = 0;
    uint16_t First = 0;
    uint16_t Count = 0;
};

static_assert(sizeof(MCMPMoreUnitsMoverUpdateMessage) == 8);

/// <summary>
/// Port-only (Redux HD): a MoreUnits match's critical hits' head (MCMPMessageType::MoreUnitsCriticalHits): then
/// <see cref="Count"/> entries (<c>MCMPMoreUnitsCriticalHitsEntry</c>), then each entry's critical hit bytes and radio
/// bytes in the entries' order.
/// </summary>
struct MCMPMoreUnitsCriticalHitsMessage : public MCFIGuaranteedMessageHeader
{
    uint16_t Count = 0;
};

static_assert(sizeof(MCMPMoreUnitsCriticalHitsMessage) == 0xa);

/// <summary>
/// Port-only (Redux HD): a mover in a MoreUnits match's critical hits: its roster index, then how many critical hit
/// bytes and radio bytes it has, as 1998's update counts them.
/// </summary>
struct MCMPMoreUnitsCriticalHitsEntry
{
    uint16_t Index = 0;
    uint8_t CriticalHits = 0;
    uint8_t Radio = 0;
};

static_assert(sizeof(MCMPMoreUnitsCriticalHitsEntry) == 4);

/// <summary>
/// Port-only (Redux HD): co-op's effects message's head (MCMPMessageType::CoopEffects): then <see cref="Count"/> effects,
/// each its routine (16 bits) and the numbers it carries (network/MCCoopMessages.h).
/// </summary>
struct MCMPCoopEffectsMessage : public MCFIGuaranteedMessageHeader
{
    uint16_t Count = 0;
};

static_assert(sizeof(MCMPCoopEffectsMessage) == 0xa);

/// <summary>
/// Port-only (Redux HD): co-op's digest (MCMPMessageType::CoopDigest): the objectives' digest, then <see cref="Count"/>
/// units' 32-bit digests from roster index <see cref="First"/> on.
/// </summary>
struct MCMPCoopDigestMessage : public MCFIMessageHeader
{
    uint64_t Objectives = 0;
    uint16_t First = 0;
    uint16_t Count = 0;
};

static_assert(sizeof(MCMPCoopDigestMessage) == 0xe);

/// <summary>
/// Port-only (Redux HD): a co-op guest's ask (MCMPMessageType::CoopDrift): whether the objectives drifted, then
/// <see cref="Count"/> 16-bit roster indexes.
/// </summary>
struct MCMPCoopDriftMessage : public MCFIGuaranteedMessageHeader
{
    uint8_t Objectives = 0;
    uint16_t Count = 0;
};

static_assert(sizeof(MCMPCoopDriftMessage) == 0xb);

/// <summary>
/// Port-only (Redux HD): a co-op host's resend (MCMPMessageType::CoopUnits): then <see cref="Count"/> units' states
/// (network/MCCoopDrift.h).
/// </summary>
struct MCMPCoopUnitsMessage : public MCFIGuaranteedMessageHeader
{
    uint16_t Count = 0;
};

static_assert(sizeof(MCMPCoopUnitsMessage) == 0xa);

#pragma pack(pop)

/// <summary>A zero-terminated text at <paramref name="offset"/> of a message, read no further than its end.</summary>
inline std::string_view MessageText(std::span<const uint8_t> bytes, size_t offset)
{
    if (bytes.size() <= offset)
    {
        return {};
    }

    const std::string_view rest(reinterpret_cast<const char*>(bytes.data()) + offset, bytes.size() - offset);
    return rest.substr(0, rest.find('\0'));
}
