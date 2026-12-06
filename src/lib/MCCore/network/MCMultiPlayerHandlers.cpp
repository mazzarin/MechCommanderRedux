#include "stdafx.h"
#include "gui/MCScreenFlow.h"
#include "logistics/MCCoopRoom.h"
#include "logistics/MCMenuScreens.h"
#include "network/MCMultiPlayerHandlers.h"
#include "network/MCMultiPlayer.h"
#include "network/MCLobbyUpdate.h"
#include "network/MCMcoSeats.h"
#include "network/MCRoomEnd.h"
#include "network/MCCoopDrift.h"
#include "network/MCCoopMessages.h"
#include "network/MCMoreUnitsMessages.h"
#include "network/MCWideMoverMessages.h"
#include "network/MCWideTurretMessages.h"
#include "abl/MCAblDebugger.h"
#include "ai/MCMoveSystem.h"
#include "ai/MCRefit.h"
#include "ai/MCScenarioMap.h"
#include "ai/MCTacticalOrder.h"
#include "gui/MCGuiSystem.h"
#include "iface/MCCommandParser.h"
#include "lib/MCFatal.h"
#include "linkup/MCFidpMessage.h"
#include "linkup/MCFidpPlayer.h"
#include "logistics/MCMenuDialog.h"
#include "network/MCMPGameConfiguration.h"
#include "network/MCMechHandover.h"
#include "main/MCGameSession.h"
#include "main/MCGameStrings.h"
#include "main/MCLogistics.h"
#include "main/MCTelemetry.h"
#include "main/MCMissionGlobals.h"
#include "mission/MCCoopIds.h"
#include "mission/MCMission.h"
#include "mission/MCNightLights.h"
#include "mission/MCScenario.h"
#include "object/MCArtillery.h"
#include "object/MCArtilleryChunk.h"
#include "object/MCBuilding.h"
#include "object/MCExplosion.h"
#include "object/MCExplosionType.h"
#include "object/MCForces.h"
#include "object/MCMechGameSystem.h"
#include "object/MCMechWarrior.h"
#include "object/MCMiscTerrainObject.h"
#include "object/MCMover.h"
#include "object/MCMoverGroup.h"
#include "object/MCObjectSystem.h"
#include "object/MCTree.h"
#include "object/MCTreeBuilding.h"
#include "object/MCTurret.h"
#include "object/MCWeaponShotInfo.h"
#include "platform/MCFileSystem.h"
#include "sound/MCSoundSystem.h"
#include "sprite/MCWeather.h"
#include "terrain/MCTerrain.h"

// The handlers of the game's messages: what the server tells the clients (scenario start and end, the movers',
// turrets' and weapons' updates, the world's events), what the clients tell the server (check-ins, orders, artillery)
// and the session screen's own messages, and the SessionManager callbacks that dispatch to them.

namespace
{
    /// <summary>The entry angle of a weapon hit (WeaponHitChunk::EntryAngle) in degrees.</summary>
    constexpr std::array<float, 4> HitEntryAngles = {0.0f, 180.0f, -90.0f, 90.0f};

    /// <summary>The radio message a pilot sends for a kill, by kill kind.</summary>
    /// <remarks>
    /// The original's table has six entries; kinds 6 and 7 (allowed by BuildPilotKillStat) read on into the next
    /// data, 0 and the bytes of a string.
    /// </remarks>
    constexpr std::array<int32_t, 8> KillRadioMessages = {19, 19, 19, 19, 18, 17, 0, 0};

    /// <summary>The multiplayer game (the handlers only run with one).</summary>
    MCMultiPlayer& Game()
    {
        return *MultiPlayer();
    }

    /// <summary>Whether a mission is running a multiplayer game with company (every in-mission handler's check).</summary>
    bool InMultiplayerMission()
    {
        return Scenario() != nullptr && EventsToMissionResultsScreen == 0 && Game().NumPlayers() > 1;
    }

    /// <summary>The value at <paramref name="offset"/> of <paramref name="bytes"/> (zero past their end).</summary>
    template <class T> T Get(std::span<const uint8_t> bytes, size_t offset)
    {
        return bytes.size() > offset ? ReadLinkupMessage<T>(bytes.subspan(offset)) : T{};
    }

    /// <summary>The byte at <paramref name="offset"/> of <paramref name="bytes"/> (0 past their end).</summary>
    uint8_t ByteAt(std::span<const uint8_t> bytes, size_t offset)
    {
        return offset < bytes.size() ? bytes[offset] : 0;
    }

    /// <summary>
    /// <paramref name="count"/> packed weapon fire chunks from <paramref name="offset"/> of <paramref name="bytes"/>, a
    /// word each as 1998's messages carry them (MCWeaponFireChunk::Data's low word, all a chunk of a roster of 64 holds).
    /// </summary>
    std::vector<uint64_t> FireChunkWords(std::span<const uint8_t> bytes, size_t offset, size_t count)
    {
        std::vector<uint64_t> chunks(count);

        for (size_t i = 0; i < count; i++)
        {
            chunks[i] = Get<uint32_t>(bytes, offset + i * sizeof(uint32_t));
        }

        return chunks;
    }

    /// <summary>
    /// <paramref name="count"/> bytes from <paramref name="offset"/> of <paramref name="bytes"/>, as many as there are.
    /// </summary>
    std::span<const uint8_t> BytesAt(std::span<const uint8_t> bytes, size_t offset, size_t count)
    {
        return offset < bytes.size() ? bytes.subspan(offset, std::min(count, bytes.size() - offset))
                                     : std::span<const uint8_t>();
    }

    // Issue #25: every message comes from another machine, which can send anything. The checks below keep its indexes,
    // ids and names to what the game can take; a message that fails one is dropped and logged.

    /// <summary>Logs a message dropped because of what it held.</summary>
    void Dropped(std::string_view what, uint32_t fromID)
    {
        SDL_Log("MCMultiPlayer: dropped %.*s from player %u", static_cast<int>(what.size()), what.data(), fromID);
    }

    /// <summary>
    /// Port: how many updates a game awaiting update <paramref name="awaited"/> missed before update
    /// <paramref name="sequence"/>, one not older (MCSerialBefore), its numbers counted round their 16 bits (OB-274).
    /// </summary>
    int32_t UpdatesMissed(uint16_t sequence, uint16_t awaited)
    {
        return static_cast<uint16_t>(sequence - awaited);
    }

    /// <summary>
    /// Gives the movers from roster index <paramref name="first"/> on (a client's) what a mover update says of them:
    /// each its move chunk, then each its status chunk (<paramref name="updateAge"/> updates after the last one taken),
    /// then each pilot its order id. A roster slot whose mover is gone is skipped (the original went on through the
    /// null). Port-only (Redux HD): so is the chunks' mover not in play here (a match map's computer unit its script
    /// hasn't brought in yet, which the server sends empty chunks for: MCMultiPlayer::SendMoverUpdate).
    /// </summary>
    void HandOutMoverStates(const MCMultiPlayer& game, int32_t first, int32_t updateAge,
                            std::span<const MCMoverState> movers)
    {
        for (size_t i = 0; i < movers.size(); i++)
        {
            const std::shared_ptr<MCMover> mover = game.RosterMover(first + static_cast<int32_t>(i));
            Assert(mover != nullptr, 0, " handleAppMoveUpdate: No Mover ");

            if (mover != nullptr && mover->GetExists() != 0)
            {
                mover->HandleMoveChunk(movers[i].Move);
            }
        }

        for (size_t i = 0; i < movers.size(); i++)
        {
            if (const std::shared_ptr<MCMover> mover = game.RosterMover(first + static_cast<int32_t>(i));
                mover != nullptr && mover->GetExists() != 0)
            {
                mover->HandleStatusChunk(updateAge, movers[i].Status);
            }
        }

        for (size_t i = 0; i < movers.size(); i++)
        {
            if (const std::shared_ptr<MCMover> mover = game.RosterMover(first + static_cast<int32_t>(i));
                mover != nullptr && mover->GetPilot() != nullptr)
            {
                mover->GetPilot()->UpdateClientOrderQueue(movers[i].Order);
            }
        }
    }

    /// <summary>
    /// Sets roster mover <paramref name="index"/>'s pilot's escape by ejecting from its <paramref name="flag"/> in the
    /// start-scenario message.
    /// </summary>
    void SetEscapeFlag(const MCMultiPlayer& game, int32_t index, uint8_t flag)
    {
        if (const std::shared_ptr<MCMover> mover = game.RosterMover(index);
            mover != nullptr && mover->GetPilot() != nullptr)
        {
            mover->GetPilot()->EscapesThruEjection = (flag & 1) != 0 ? 1 : 0;
        }
    }

    /// <summary>
    /// Points roster turret <paramref name="index"/> (a client's) at what <paramref name="target"/>, its byte in a turret
    /// update, names.
    /// </summary>
    void AimRosterTurret(const MCMultiPlayer& game, int32_t index, uint8_t target)
    {
        if (const std::shared_ptr<MCTurret> turret = game.RosterTurret(index))
        {
            // Original behaviour (OB-106): -1 is no target, 0-127 a mover of the roster. The original's third case (a
            // part id from 0x80248 down) can't be reached with a signed byte, so building targets are misread. An index
            // past the roster (the original read past it) is no target.
            turret->Target = game.RosterMover(static_cast<int8_t>(target));
        }
    }

    /// <summary>
    /// Port-only (Redux HD): points roster turret <paramref name="index"/> (a client's) at roster mover
    /// <paramref name="target"/>, its 16 bits in a MoreUnits turret update: MCMoreUnitsNoTarget, or an index past the
    /// roster, is no target.
    /// </summary>
    void AimRosterTurretAt(const MCMultiPlayer& game, int32_t index, uint16_t target)
    {
        if (const std::shared_ptr<MCTurret> turret = game.RosterTurret(index))
        {
            turret->Target = target == MCMoreUnitsNoTarget ? nullptr : game.RosterMover(target);
        }
    }

    /// <summary>The player number of <paramref name="fromID"/> (-1 when it has none).</summary>
    int32_t PlayerNumberOf(uint32_t fromID)
    {
        const auto player = Game().SessionManager != nullptr ? Game().SessionManager->GetPlayer(fromID) : nullptr;
        return player != nullptr && player->PlayerNumber >= 0 && player->PlayerNumber < MaxLinkupPlayers
                   ? player->PlayerNumber
                   : -1;
    }

    /// <summary>
    /// Whether <paramref name="checkInId"/>, a check-in id or commander id in a message, is its sender's own: a player
    /// checks in, orders and calls artillery only for itself (the game numbers check-ins as the session numbers its
    /// players).
    /// </summary>
    bool IsSendersOwn(uint32_t fromID, int32_t checkInId)
    {
        return checkInId >= 0 && checkInId == PlayerNumberOf(fromID);
    }

    /// <summary>Whether world point <paramref name="point"/> (x and y) is on the game map.</summary>
    bool OnMap(const MCVector3D& point)
    {
        if (!std::isfinite(point.X) || !std::isfinite(point.Y))
        {
            return false;
        }

        int32_t tileR = 0;
        int32_t tileC = 0;
        MCScenarioMap::WorldToMapTilePos(point, tileR, tileC);
        return GameMap().OnMap(tileR, tileC);
    }

    /// <summary>Whether map cell (<paramref name="cellR"/>, <paramref name="cellC"/>) is on the game map.</summary>
    bool CellOnMap(int32_t cellR, int32_t cellC)
    {
        return cellR >= 0 && cellC >= 0 && GameMap().OnMap(cellR / MapCellDim, cellC / MapCellDim);
    }

    /// <summary>
    /// Whether <paramref name="name"/>, a file name from another machine, stays in the game's folders: relative, with
    /// no "..", drive or stream, and (with <paramref name="bare"/>) no folder at all. With
    /// <paramref name="extension"/>, it must end in it (case ignored).
    /// </summary>
    bool IsGameFileName(std::string_view name, bool bare, std::string_view extension = {})
    {
        if (!MCFileSystem::IsContainedPath(name) || (bare && name.find_first_of("\\/") != std::string_view::npos))
        {
            return false;
        }

        return extension.empty() || (name.size() >= extension.size() &&
                                     MCPort::StrICmp(name.substr(name.size() - extension.size()), extension) == 0);
    }
}

MCWeaponHitChunk EmptyWeaponHitChunk()
{
    MCWeaponHitChunk chunk;
    chunk.HitLocation = -1;
    return chunk;
}

void HandleSysCreatePlayer(const DPMSG_CREATEPLAYERORGROUP& msg, std::span<const uint8_t> message)
{
    MCMultiPlayer& game = Game();
    // The joiner's join card: its player's data, at dwDataOffset in the message.
    const size_t offset = msg.dwDataOffset;
    const size_t size = msg.dwDataSize;
    const std::span<const uint8_t> card = size != 0 && offset <= message.size() && size <= message.size() - offset
                                              ? message.subspan(offset, size)
                                              : std::span<const uint8_t>();

    // Port: the host has a joiner's rules from its join card, before its rules message, and tells everyone.
    if (game.IsHost != 0 && !card.empty())
    {
        if (const std::optional<uint32_t> rules = MCJoinCardRules(card); rules.has_value())
        {
            constexpr std::string_view source = "its join card";
            game.LearnRules(msg.dpId, *rules & MCMatchRule::Supported, source,
                            MCDirectPlayMessageName(message, msg.dpnName).ShortName.value_or(""));
            // Port-only (Redux HD): and its features (none on an earlier build's card).
            game.LearnFeatures(msg.dpId, MCJoinCardFeatures(card) & MCMatchFeature::Supported, source);
            game.SendPlayersRules();
        }
    }

    if (game.SessionManager->CurrentConnection != MCNetProtocol::Lobby)
    {
        NumLanPlayers++;
    }

    if (game.IsServer)
    {
        game.SendPlayerSetup(msg.dpId, game.InnerSphereGroupID, game.ClanGroupID);
    }

    // Port (personal): a guest back from its update (network/MCLobbyUpdate.h), by the player its card says it was.
    MCLobbyUpdate::PlayerJoined(msg.dpId, MCJoinCardWas(card));
}

void HandleSysAddPlayerToGroup(const DPMSG_ADDPLAYERTOGROUP& msg)
{
    MCMultiPlayer& game = Game();
    const auto player = game.SessionManager->GetPlayer(msg.dpIdPlayer);

    if (player != nullptr && player->PlayerNumber >= 0 && player->PlayerNumber < MaxLinkupPlayers)
    {
        game.PlayerTeams[player->PlayerNumber] = {msg.dpIdPlayer, static_cast<int32_t>(msg.dpIdGroup)};
    }
}

void HandleAppChat(MCFidpMessage& msg)
{
    const auto player = Game().SessionManager->GetPlayer(msg.FromID);
    // Port fix: a sender already gone from the session has no name; the original read through the null player.
    const std::string line = std::format("{}: {}", player != nullptr ? player->Name : std::string(),
                                         MessageText(msg.Bytes(), sizeof(MCMPChatMessage)));

    if (AblGetDebugger() != nullptr)
    {
        // The original formatted it into 256 bytes.
        AblGetDebugger()->Print(std::string_view(line).substr(0, 0xff));
    }
}

void HandleAppNewServer(uint32_t, std::span<const uint8_t> msg)
{
    Game().SetServer(static_cast<uint32_t>(ReadLinkupMessage<MCMPLongMessage>(msg).Value));
}

void HandleAppPlayerCheckIn(uint32_t fromID, std::span<const uint8_t> msg)
{
    const auto checkIn = ReadLinkupMessage<MCMPPlayerCheckInMessage>(msg);
    MCMultiPlayer& game = Game();

    if (!IsSendersOwn(fromID, checkIn.CheckInId))
    {
        Dropped("a check-in for another player", fromID);
        return;
    }

    if (GlobalLog() != nullptr && GlobalLog()->PlayerLights != nullptr)
    {
        GlobalLog()->PlayerLights->SetPlayerStatus(fromID, 2);
    }

    if (game.IsServer)
    {
        game.PlayerCheckedIn[static_cast<size_t>(checkIn.CheckInId)] = static_cast<int32_t>(fromID);

        if (game.AllPlayersCheckedIn())
        {
            game.HandleOwnMessages = true;
            game.SendStartScenario(game.PlayerCheckedIn, "");
            game.HandleOwnMessages = false;
        }
    }
}

void HandleAppPlayerSetup(uint32_t, std::span<const uint8_t> msg)
{
    const auto setup = ReadLinkupMessage<MCMPPlayerSetupMessage>(msg);
    MCMultiPlayer& game = Game();
    MCSessionManager& sessionManager = *game.SessionManager;

    if (game.CheckInId == -1)
    {
        game.CheckInId = sessionManager.MyPlayer()->PlayerNumber;
    }

    game.InitUpdateFrequencies();
    game.HostID = sessionManager.ServerID;
    game.ServerID = game.HostID;
    game.AllPlayerGroupID = setup.AllPlayerGroupID;
    game.ClanGroupID = setup.ClanGroupID;
    game.InnerSphereGroupID = setup.InnerSphereGroupID;

    if (game.HomeTeam == 0)
    {
        sessionManager.AddPlayerToGroup(game.InnerSphereGroupID, 0);
        game.HomeTeamGroupID = game.InnerSphereGroupID;
        game.EnemyTeamGroupID = game.ClanGroupID;
    }
    else if (game.HomeTeam == 1)
    {
        sessionManager.AddPlayerToGroup(game.ClanGroupID, 0);
        game.HomeTeamGroupID = game.ClanGroupID;
        game.EnemyTeamGroupID = game.InnerSphereGroupID;
    }

    sessionManager.AddPlayerToGroup(game.AllPlayerGroupID, 0);
}

void HandleAppPlayerCheckInReceipt(uint32_t fromID, std::span<const uint8_t> msg)
{
    const int32_t checkInId = ReadLinkupMessage<MCMPLongMessage>(msg).Value;
    MCMultiPlayer& game = Game();

    if (!IsSendersOwn(fromID, checkInId))
    {
        Dropped("a check-in receipt for another player", fromID);
        return;
    }

    game.PlayerCheckedIn[static_cast<size_t>(checkInId)] = static_cast<int32_t>(fromID);

    if (game.AllPlayersCheckedIn())
    {
        game.HandleOwnMessages = true;
        game.SendStartPlanning();
        game.HandleOwnMessages = false;
    }
}

void HandleAppStartPlanning(uint32_t, std::span<const uint8_t>)
{
    Game().InLogistics = true;
}

void HandleAppReadyForBattle(uint32_t fromID, std::span<const uint8_t> msg)
{
    const auto ready = ReadLinkupMessage<MCMPPlayerCheckInMessage>(msg);
    MCMultiPlayer& game = Game();

    if (GlobalLog() == nullptr)
    {
        return;
    }

    if (!IsSendersOwn(fromID, ready.CheckInId))
    {
        Dropped("a ready-for-battle for another player", fromID);
        return;
    }

    if (GlobalLog()->PlayerLights != nullptr)
    {
        GlobalLog()->PlayerLights->SetPlayerStatus(fromID, 2);
    }

    if (game.IsHost)
    {
        game.PlayerCheckedIn[static_cast<size_t>(ready.CheckInId)] = static_cast<int32_t>(fromID);

        if (game.AllPlayersCheckedIn())
        {
            game.SendPrepareScenario();
        }
    }
}

void HandleAppJoinTeam(uint32_t, std::span<const uint8_t> msg)
{
    const auto join = ReadLinkupMessage<MCMPJoinTeamMessage>(msg);

    if (GlobalLog() != nullptr && GlobalLog()->Room.Made())
    {
        GlobalLog()->Room.AssignPlayer(join.PlayerID, join.Team, join.Slot, false);
    }
}

void HandleAppRPUpdate(uint32_t, std::span<const uint8_t> msg)
{
    const auto update = ReadLinkupMessage<MCMPTwoLongMessage>(msg);

    if (GlobalLog() == nullptr || !GlobalLog()->Room.Made())
    {
        return;
    }

    GlobalLog()->Room.TakePoints(update.Value1, update.Value2);
}

void HandleAppTechbaseChange(uint32_t, std::span<const uint8_t> msg)
{
    const auto change = ReadLinkupMessage<MCMPTwoLongMessage>(msg);

    if (GlobalLog() != nullptr && GlobalLog()->Room.Made())
    {
        GlobalLog()->Room.SetTeamTechBase(static_cast<int8_t>(change.Value1), static_cast<int8_t>(change.Value2));
    }
}

void HandleAppSwitchScreen(uint32_t, std::span<const uint8_t> msg)
{
    if (ReadLinkupMessage<MCMPTwoLongMessage>(msg).Value1 == 1 && GlobalLog() != nullptr)
    {
        // Port-only (SPEC-menus.md's stage 2): set up at once, shown through the flow, with the one fade.
        MCMenuScreens::OpenRoom("room");
    }
}

void HandleAppPlayersRules(uint32_t fromID, std::span<const uint8_t> msg)
{
    if (msg.size() < sizeof(MCMPPlayersRulesMessage))
    {
        Dropped("a short players' rules message", fromID);
        return;
    }

    // The host's word for every player's (a guest hears no other's); the bits this build doesn't know left out.
    // Port-only (Redux HD): each player's features after them, from a host that sends them (none from an earlier one).
    const auto said = ReadLinkupMessage<MCMPPlayersRulesMessage>(msg);
    const std::optional<MCMPPlayersFeaturesMessage> withFeatures =
        msg.size() >= sizeof(MCMPPlayersFeaturesMessage)
            ? std::optional(ReadLinkupMessage<MCMPPlayersFeaturesMessage>(msg))
            : std::nullopt;
    MCMultiPlayer& game = Game();
    const std::map<uint32_t, uint32_t> before = std::move(game.PlayerRules);
    const std::map<uint32_t, uint32_t> featuresBefore = std::move(game.PlayerFeatures);
    game.PlayerRules.clear();
    game.PlayerFeatures.clear();
    constexpr std::string_view source = "the host's word";
    const size_t count = std::min<size_t>(said.Count, said.Players.size());

    for (size_t at = 0; at < count; ++at)
    {
        // Copied first: the map's [] takes its key by reference, and the message's packed fields aren't aligned.
        const uint32_t playerId = said.Players[at].PlayerId;
        game.LearnRules(playerId, said.Players[at].Rules & MCMatchRule::Supported, source, before);
        const uint32_t features = withFeatures.has_value() ? withFeatures->Features[at] : 0;
        game.LearnFeatures(playerId, features & MCMatchFeature::Supported, source, featuresBefore);
    }
}

void HandleAppMatchOptions(uint32_t fromID, std::span<const uint8_t> msg)
{
    if (msg.size() < sizeof(MCMPMatchOptionsMessage))
    {
        Dropped("a short match options message", fromID);
        return;
    }

    const auto options = ReadLinkupMessage<MCMPMatchOptionsMessage>(msg);
    MCMatchOptions& match = Game().Played;
    match.Weather = options.Weather >= 0 && options.Weather <= static_cast<int8_t>(MCWeatherKind::Blizzard)
                        ? std::optional(static_cast<MCWeatherKind>(options.Weather))
                        : std::nullopt;
    match.TimeOfDay = options.TimeOfDay >= 0 && options.TimeOfDay <= static_cast<int8_t>(MCTimeOfDay::Night)
                          ? std::optional(static_cast<MCTimeOfDay>(options.TimeOfDay))
                          : std::nullopt;
    match.Rules = options.Rules & MCMatchRule::Supported;
    // Port-only (Redux HD): what the map needs, from a host that says it (none from an earlier one).
    match.Features = msg.size() >= sizeof(MCMPMatchFeaturesMessage)
                         ? ReadLinkupMessage<MCMPMatchFeaturesMessage>(msg).Features & MCMatchFeature::Supported
                         : 0;
}

void HandleAppStartScenario(uint32_t fromID, std::span<const uint8_t> msg)
{
    const auto start = ReadLinkupMessage<MCMPStartScenarioMessage>(msg);
    MCMultiPlayer& game = Game();

    // A start with no scenario loaded is ignored (the original went on through a null scenario).
    if (Scenario() == nullptr)
    {
        Dropped("a scenario start outside a scenario", fromID);
        return;
    }

    for (uint32_t i = 1; i <= Scenario()->NumParts(); i++)
    {
        const auto player = game.SessionManager->GetPlayerNumber(Scenario()->Parts[i].CommanderId);

        if (player != nullptr)
        {
            if (const auto mover = std::dynamic_pointer_cast<MCMover>(LockObject(Scenario()->Parts[i].Object)))
            {
                mover->NetOwnerID = player->Id;
                // The original copied at most 255 characters into the name's buffer.
                mover->NetName = player->Name.substr(0, 0xff);
            }
        }
    }

    for (int32_t i = 0; i < std::min(game.NumMovers, static_cast<int32_t>(start.MoverFlags.size())); i++)
    {
        SetEscapeFlag(game, i, start.MoverFlags[static_cast<size_t>(i)]);
    }

    // Port-only (Redux HD): the flags of the movers past 1998's 24 (MCMatchFeature::ManyUnits), after the name.
    const std::span<const uint8_t> pastFlags = MCStartFlagsPast1998(msg);

    for (size_t i = 0; i < pastFlags.size() && MCMultiPlayer::MaxMovers1998 + static_cast<int32_t>(i) < game.NumMovers;
         i++)
    {
        SetEscapeFlag(game, MCMultiPlayer::MaxMovers1998 + static_cast<int32_t>(i), pastFlags[i]);
    }

    // Port-only (Redux HD): a co-op guest plays the mission the host's start names, its check from its start.
    if (MCCoopIds::InForce())
    {
        game.CoopMission = MCCoopMissionOf(LinkupHeaderOf(msg));
        game.CoopCheck = {};
    }

    game.InMission = true;
    game.PrepareScenarioReceived = false;

    if (AblGetDebugger() != nullptr)
    {
        AblGetDebugger()->Print(MessageText(msg, sizeof(MCMPStartScenarioMessage)));
    }
}

void HandleAppEndScenario(uint32_t, std::span<const uint8_t> msg)
{
    Game().ScenarioResult = ReadLinkupMessage<MCMPLongMessage>(msg).Value;
}

void HandleAppLights(uint32_t fromID, std::span<const uint8_t> msg)
{
    if (msg.size() < sizeof(MCMPLightsMessage) || !InMultiplayerMission())
    {
        return;
    }

    const auto message = ReadLinkupMessage<MCMPLightsMessage>(msg);
    MCMultiPlayer& game = Game();

    // A player's own units, from the player to the server; from the server to everyone, in a match that plays the rule.
    if ((game.Played.Rules.value_or(0) & MCMatchRule::NightLights) == 0)
    {
        Dropped("lights in a match without them", fromID);
        return;
    }

    if (game.IsServer ? !IsSendersOwn(fromID, message.CheckInId) : fromID != game.ServerID)
    {
        Dropped("lights for another player's units", fromID);
        return;
    }

    std::vector<std::shared_ptr<MCMover>> units;

    for (const uint16_t part : std::span(message.Parts).first(std::min<size_t>(message.Count, message.Parts.size())))
    {
        const auto unit = std::dynamic_pointer_cast<MCMover>(ObjectList()->FindObjectFromPart(part));

        // Port-only (Redux HD): a player's own, or on the server one handed to it (network/MCMechHandover.h); the server
        // sends them on by their commander's (MCMultiPlayer::SendLights), as every game takes them.
        if (unit == nullptr || (unit->GetCommanderId() != message.CheckInId &&
                                !(game.IsServer && MCMechHandover::Commands(game, message.CheckInId, *unit))))
        {
            Dropped("lights for a unit not the player's", fromID);
            return;
        }

        units.push_back(unit);
    }

    MCNightLights::SetLights(units, message.On != 0);

    if (game.IsServer)
    {
        game.SendLights(message.CheckInId, units, message.On != 0);
    }
}

void HandleAppHandover(uint32_t fromID, std::span<const uint8_t> msg)
{
    if (msg.size() < sizeof(MCMPHandoverMessage) || !InMultiplayerMission())
    {
        return;
    }

    // The server moves them as it sends this (network/MCMechHandover.h).
    if (Game().IsServer)
    {
        Dropped("a handover to the server", fromID);
        return;
    }

    const auto message = ReadLinkupMessage<MCMPHandoverMessage>(msg);
    std::vector<MCMechHandover::MCHanded> units;

    for (const MCMPHandoverMessage::Unit& unit :
         std::span(message.Units).first(std::min<size_t>(message.Count, message.Units.size())))
    {
        units.push_back({.Part = unit.Part, .Player = unit.Player, .Slot = unit.Slot});
    }

    MCMechHandover::Apply(Game(), message.Leaver, units);
}

void HandleAppPlayerOrder(uint32_t fromID, std::span<const uint8_t> msg)
{
    const auto message = ReadLinkupMessage<MCMPPlayerOrderMessage>(msg);

    if (!InMultiplayerMission())
    {
        return;
    }

    std::shared_ptr<MCCommander> commander = CommanderById(message.CheckInId);

    if (!Game().IsServer)
    {
        return;
    }

    if (!IsSendersOwn(fromID, message.CheckInId) || commander == nullptr)
    {
        Dropped("an order for another player's units", fromID);
        return;
    }

    MCTacticalOrder order;
    order.Reset();
    order.Data[0] = message.PackedOrder[0];
    order.Data[1] = message.PackedOrder[1];
    order.Unpack();
    MCVector3D wayPoint;
    wayPoint.X = std::bit_cast<float>(message.OrderParam1);
    wayPoint.Y = std::bit_cast<float>(message.OrderParam2);

    // The order, its aim and the point it goes to must be ones the game has: an aim goes straight to the target's armor
    // tables. The message's way point is a move or jump order's alone: for any other, an older guest's game leaves the
    // last message's bytes there, and the packed order says all.
    const auto aimTarget = std::dynamic_pointer_cast<MCMover>(LockObject(order.Target));
    const bool aimValid =
        order.AttackParams.AimLocation == -1 || (order.AttackParams.AimLocation >= 0 && aimTarget != nullptr &&
                                                 aimTarget->IsHitLocation(order.AttackParams.AimLocation));
    const bool wayPointValid = !order.IsToPoint() || OnMap(wayPoint);
    const bool targetPointValid =
        order.Code != MCTacticalOrderCode::AttackPoint || OnMap(order.AttackParams.TargetPoint);

    if (order.Code >= MCTacticalOrderCode::Count || !aimValid || !wayPointValid || !targetPointValid)
    {
        Dropped("an order the game can't carry out", fromID);
        return;
    }

    if (order.IsToPoint())
    {
        wayPoint.Z = MCTerrain::GetTerrainElevation(wayPoint);
        order.SetWayPoint(0, wayPoint);
    }

    // A jump-attack (method 1) becomes a jump to the target's position, as Parser::SendTacOrder does locally.
    if (order.Code == MCTacticalOrderCode::AttackObject && order.AttackParams.Method == 1)
    {
        order.Code = MCTacticalOrderCode::JumpToObject;
        order.MoveParams.Wait = 0;
        order.MoveParams.WayPath.Mode[0] = 0;

        if (LockObject(order.Target) != nullptr)
        {
            order.SetWayPoint(0, LockObject(order.Target)->GetPosition());
        }
    }

    if (order.Code == MCTacticalOrderCode::JumpToObject)
    {
        order.Code = MCTacticalOrderCode::JumpToPoint;
        Assert(LockObject(order.Target) != nullptr, 0, " JumpToObject is NULL ");

        // A jump to a target that isn't there is dropped (the original went on through the null target).
        if (LockObject(order.Target) == nullptr)
        {
            Dropped("a jump to no target", fromID);
            return;
        }

        order.SetWayPoint(0, LockObject(order.Target)->GetPosition());
    }

    std::array<std::shared_ptr<MCMover>, MCMultiPlayer::MaxLocalMovers> movers{};
    std::shared_ptr<MCMover> point;
    const int32_t numMovers = order.GetGroup(message.CheckInId, movers, point);
    std::array<MCVector3D, 72> jumpGoals{};
    // Bits 1-4: the order goes to group (bit - 1) of the commander too.
    auto groupFlagged = [&](int32_t groupId) { return (message.Flags & (2 << groupId)) != 0; };

    if (order.Code == MCTacticalOrderCode::JumpToPoint)
    {
        int32_t numGoals = numMovers;

        for (int32_t groupId = 0; groupId < 4; groupId++)
        {
            if (groupFlagged(groupId))
            {
                numGoals += commander->GetGroup(groupId)->NumMovers();
            }
        }

        CalcJumpGoals(order.GetWayPoint(0), std::min(numGoals, static_cast<int32_t>(jumpGoals.size())), jumpGoals,
                      order.GetJumpTarget());
    }

    const int fromGroup = (message.Flags & 0x20) != 0 ? 1 : 0;

    if (numMovers > 0)
    {
        // Original behaviour (OB-105): the client sends its sort flag in bit 0, but the server reads bit 4, group 3's
        // bit.
        const bool sortMovers = (message.Flags & 0x10) != 0;

        if (sortMovers)
        {
            SortMoverList(std::span<const std::shared_ptr<MCMover>>(movers).first(static_cast<size_t>(numMovers)),
                          order.GetWayPoint(0));
        }

        for (int32_t i = 0; i < numMovers; i++)
        {
            const std::shared_ptr<MCMover>& mover = movers[i];

            if (mover == nullptr || mover == LockObject(order.Target))
            {
                continue;
            }

            if (sortMovers)
            {
                order.SelectionIndex = mover->SelectionIndex;
            }

            if (order.Code == MCTacticalOrderCode::JumpToPoint)
            {
                order.SetWayPoint(0, jumpGoals[i]);
            }

            mover->HandleTacticalOrder(order, 1, fromGroup);
        }
    }

    int32_t goalIndex = numMovers;

    for (int32_t groupId = 0; groupId < 4; groupId++)
    {
        if (!groupFlagged(groupId))
        {
            continue;
        }

        std::span<const MCVector3D> destinations;

        if (order.Code == MCTacticalOrderCode::JumpToPoint)
        {
            destinations = std::span<const MCVector3D>(jumpGoals).subspan(
                std::min(static_cast<size_t>(goalIndex), jumpGoals.size()));
            goalIndex += commander->GetGroup(groupId)->NumMovers();
        }

        commander->GetGroup(groupId)->HandleTacticalOrder(order, 1, destinations, fromGroup);
    }
}

void HandleAppPlayerMoverGroup(uint32_t fromID, std::span<const uint8_t> msg)
{
    const auto message = ReadLinkupMessage<MCMPPlayerMoverGroupMessage>(msg);

    if (!InMultiplayerMission())
    {
        return;
    }

    const std::shared_ptr<MCCommander> commander = CommanderById(message.CheckInId);

    if (!IsSendersOwn(fromID, message.CheckInId) || commander == nullptr || message.GroupId < 0 ||
        message.GroupId >= MCCommander::MaxGroups)
    {
        Dropped("a group for another player's units", fromID);
        return;
    }

    const std::array<std::weak_ptr<MCMover>, MCMultiPlayer::MaxLocalMovers>& playerMovers =
        Game().PlayerMoverRoster[static_cast<size_t>(message.CheckInId)];
    uint32_t memberBits = message.Members >> 4;
    std::vector<std::shared_ptr<MCMover>> movers;

    for (const std::weak_ptr<MCMover>& mover : playerMovers)
    {
        // A slot whose mover is gone isn't added (the original added the null).
        if ((memberBits & 1) != 0 && LockObject(mover) != nullptr)
        {
            movers.push_back(LockObject(mover));
        }

        memberBits >>= 1;
    }

    const auto numMovers = static_cast<int32_t>(movers.size());

    int32_t pointIndex = message.Members & 0xf;
    int32_t i = 0;

    // A point past the 12 slots (from the message) is no mover (the original read past them).
    const std::shared_ptr<MCMover> pointMover = pointIndex < MCMultiPlayer::MaxLocalMovers
                                                    ? LockObject(playerMovers[static_cast<size_t>(pointIndex)])
                                                    : nullptr;

    for (; i < numMovers; i++)
    {
        if (pointMover == movers[i])
        {
            pointIndex = i;
            break;
        }
    }

    Assert(i < numMovers, 0, " handleAppPlayerMoverGroup: bad pointMover ");
    commander->SetGroup(message.GroupId, movers, pointIndex);
}

void HandleAppPlayerArtillery(uint32_t fromID, std::span<const uint8_t> msg)
{
    const auto message = ReadLinkupMessage<MCMPPlayerArtilleryMessage>(msg);

    if (!InMultiplayerMission() || !Game().IsServer)
    {
        return;
    }

    MCArtilleryChunk chunk;
    chunk.CommanderId = -1;
    chunk.StrikeType = -1;
    chunk.CellRow = -1;
    chunk.CellCol = -1;
    chunk.Seconds = -1;
    chunk.Data = message.ArtilleryData;
    chunk.Unpack();
    MCVector3D location;
    location.X = message.TargetX;
    location.Y = message.TargetY;

    // The strike is the sender's own, with a side here, on the map (its type is three bits, all of them kinds of
    // strike).
    if (!IsSendersOwn(fromID, chunk.CommanderId) || !HasArtillerySide(chunk.CommanderId) || !OnMap(location))
    {
        Dropped("an artillery call for another player, with no side here or off the map", fromID);
        return;
    }

    location.Z = MCTerrain::GetTerrainElevation(location);
    CallArtillery(chunk.CommanderId, chunk.StrikeType, location, chunk.Seconds, 0);
}

void HandleAppMoverUpdate(uint32_t, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();
    const auto sequence = Get<uint16_t>(msg, 2);

    // OB-274 (fixed): an update is older than the one awaited as a serial number is, its number counted round its 16 bits
    // (MCSerialBefore). The original took any number below the one awaited for older, so a game that missed the last
    // update before the number came round to 0 (lost on the way; in the port, never passed on by a host that dropped
    // out) dropped every update after it, and its units stood still for the rest of the match.
    if (!InMultiplayerMission() || MCSerialBefore(sequence, game.MoverUpdateSequence))
    {
        return;
    }

    if (!game.IsServer)
    {
        const size_t statusOffset = 4 + static_cast<size_t>(game.NumMovers) * 4;
        const size_t orderOffset = statusOffset + static_cast<size_t>(game.NumMovers) * 4;
        std::vector<MCMoverState> movers(static_cast<size_t>(std::max(game.NumMovers, 0)));

        for (size_t i = 0; i < movers.size(); i++)
        {
            movers[i] = {.Move = Get<uint32_t>(msg, 4 + i * 4),
                         .Status = Get<uint32_t>(msg, statusOffset + i * 4),
                         .Order = ByteAt(msg, orderOffset + i)};
        }

        HandOutMoverStates(game, 0, UpdatesMissed(sequence, game.MoverUpdateSequence), movers);
    }

    game.MoverUpdateSequence = static_cast<uint16_t>(sequence + 1);
}

void HandleAppWideMoverUpdate(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();
    const std::optional<MCWideMoverUpdate> update = MCReadWideMoverUpdate(msg);

    if (!update.has_value())
    {
        Dropped("a wide mover update shorter than its movers", fromID);
        return;
    }

    // OB-274 (fixed), as HandleAppMoverUpdate's.
    if (!InMultiplayerMission() || MCSerialBefore(update->Sequence, game.MoverUpdateSequence))
    {
        return;
    }

    if (update->First + std::ssize(update->Movers) > game.NumMovers)
    {
        Dropped("a wide mover update past the roster", fromID);
        return;
    }

    if (!game.IsServer)
    {
        HandOutMoverStates(game, update->First, UpdatesMissed(update->Sequence, game.MoverUpdateSequence),
                           update->Movers);
    }

    game.MoverUpdateSequence = static_cast<uint16_t>(update->Sequence + 1);
}

void HandleAppTurretUpdate(uint32_t, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();
    const auto sequence = Get<uint16_t>(msg, 2);

    // OB-274 (fixed), as HandleAppMoverUpdate's.
    if (!InMultiplayerMission() || MCSerialBefore(sequence, game.TurretUpdateSequence))
    {
        return;
    }

    if (!game.IsServer)
    {
        for (int32_t i = 0; i < game.NumTurrets; i++)
        {
            Assert(game.RosterTurret(i) != nullptr, 0, " handleAppTurretUpdate: No Turret ");
            AimRosterTurret(game, i, ByteAt(msg, 4 + static_cast<size_t>(i)));
        }
    }

    game.TurretUpdateSequence = static_cast<uint16_t>(sequence + 1);
}

void HandleAppWideTurretUpdate(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();
    const std::optional<MCWideTurretUpdate> update = MCReadWideTurretUpdate(msg);

    if (!update.has_value())
    {
        Dropped("a short wide turret update", fromID);
        return;
    }

    // OB-274 (fixed), as HandleAppMoverUpdate's.
    if (!InMultiplayerMission() || MCSerialBefore(update->Sequence, game.TurretUpdateSequence))
    {
        return;
    }

    if (!game.IsServer)
    {
        for (size_t i = 0; i < update->Targets.size(); i++)
        {
            AimRosterTurret(game, update->First + static_cast<int32_t>(i), update->Targets[i]);
        }
    }

    game.TurretUpdateSequence = static_cast<uint16_t>(update->Sequence + 1);
}

void HandleAppMoverWeaponFireUpdate(uint32_t, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();

    if (!InMultiplayerMission() || game.IsServer)
    {
        return;
    }

    const auto firstMover = static_cast<int8_t>(ByteAt(msg, 8));
    const auto numMovers = static_cast<int8_t>(ByteAt(msg, 9));
    size_t chunkIndex = 0;

    for (int32_t i = 0; i < numMovers; i++)
    {
        const uint8_t numChunks = ByteAt(msg, 10 + static_cast<size_t>(i));

        // A mover past the roster, or gone, gets nothing (the original wrote through the slot).
        if (const std::shared_ptr<MCMover> mover = game.RosterMover(firstMover + i))
        {
            mover->AddWeaponFireChunks(1, FireChunkWords(msg, 0x22 + chunkIndex * 4, numChunks));
        }

        chunkIndex += numChunks;
    }
}

void HandleAppTurretWeaponFireUpdate(uint32_t, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();

    if (!InMultiplayerMission() || game.IsServer)
    {
        return;
    }

    const auto numTurrets = static_cast<int8_t>(ByteAt(msg, 8));
    size_t chunkIndex = 0;

    for (int32_t i = 0; i < numTurrets; i++)
    {
        // Each turret's byte: its roster index (bits 2-7) and its number of chunks (bits 0-1).
        const uint8_t entry = ByteAt(msg, 9 + static_cast<size_t>(i));
        const size_t numChunks = entry & 3;

        // A turret past the roster, or gone, gets nothing (the original wrote through the slot).
        if (const std::shared_ptr<MCTurret> turret = game.RosterTurret(entry >> 2))
        {
            turret->AddWeaponFireChunks(
                1, FireChunkWords(msg, 9 + static_cast<size_t>(numTurrets) + chunkIndex * 4, numChunks));
        }

        chunkIndex += numChunks;
    }
}

void HandleAppWideTurretFire(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();

    if (!InMultiplayerMission() || game.IsServer)
    {
        return;
    }

    const std::optional<std::vector<MCUnitFire>> fire = MCReadFireMessage(msg);

    if (!fire.has_value())
    {
        Dropped("a wide turret weapon fire shorter than its entries", fromID);
        return;
    }

    for (const MCUnitFire& turret : *fire)
    {
        // A turret past the roster, or gone, gets nothing.
        if (const std::shared_ptr<MCTurret> rostered = game.RosterTurret(turret.Index))
        {
            rostered->AddWeaponFireChunks(1, turret.Chunks);
        }
    }
}

void HandleAppMoreUnitsMoverFire(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();

    if (!InMultiplayerMission() || game.IsServer)
    {
        return;
    }

    const std::optional<std::vector<MCUnitFire>> fire = MCReadFireMessage(msg);

    if (!fire.has_value())
    {
        Dropped("a mover weapon fire shorter than its entries", fromID);
        return;
    }

    for (const MCUnitFire& mover : *fire)
    {
        // A mover past the roster, or gone, gets nothing.
        if (const std::shared_ptr<MCMover> rostered = game.RosterMover(mover.Index))
        {
            rostered->AddWeaponFireChunks(1, mover.Chunks);
        }
    }
}

void HandleAppMoverCriticalHitUpdate(uint32_t, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();

    if (!InMultiplayerMission() || game.IsServer)
    {
        return;
    }

    const auto firstMover = static_cast<int8_t>(ByteAt(msg, 8));
    const auto numMovers = static_cast<int8_t>(ByteAt(msg, 9));
    size_t chunkIndex = 0;

    for (int32_t i = 0; i < numMovers; i++)
    {
        // A mover past the roster, or gone, gets nothing (the original wrote through the slot); its bytes are still
        // stepped over.
        const std::shared_ptr<MCMover> mover = game.RosterMover(firstMover + i);
        const uint32_t numCriticalHits = ByteAt(msg, 10 + static_cast<size_t>(i));
        Assert(numCriticalHits < 0x81, numCriticalHits, " handleAppMoverCritHits: bad numCH ");

        if (numCriticalHits != 0)
        {
            if (mover != nullptr)
            {
                mover->AddCriticalHitChunks(1, BytesAt(msg, 0x3a + chunkIndex, numCriticalHits));
            }

            chunkIndex += numCriticalHits;
        }

        const uint32_t numRadio = ByteAt(msg, 0x22 + static_cast<size_t>(i));
        Assert(numRadio < 8, numRadio, " handleAppMoverCritHits: bad numRDO ");

        if (numRadio != 0)
        {
            if (mover != nullptr)
            {
                mover->AddRadioChunks(1, BytesAt(msg, 0x3a + chunkIndex, numRadio));
            }

            chunkIndex += numRadio;
        }
    }
}

void HandleAppMoreUnitsCriticalHits(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();

    if (!InMultiplayerMission() || game.IsServer)
    {
        return;
    }

    const std::optional<std::vector<MCUnitCriticalHits>> movers = MCReadMoreUnitsCriticalHits(msg);

    if (!movers.has_value())
    {
        Dropped("a critical hit update shorter than its entries", fromID);
        return;
    }

    for (const MCUnitCriticalHits& hits : *movers)
    {
        // A mover past the roster, or gone, gets nothing; 1998's bounds on a mover's bytes hold (the most each queue
        // keeps).
        const std::shared_ptr<MCMover> mover = game.RosterMover(hits.Index);

        if (mover == nullptr || std::ssize(hits.CriticalHits) > MCMover::MaxWeaponFireChunks ||
            std::ssize(hits.Radio) > MCMover::MaxRadioChunks)
        {
            Dropped("a critical hit update's mover", fromID);
            continue;
        }

        if (!hits.CriticalHits.empty())
        {
            mover->AddCriticalHitChunks(1, hits.CriticalHits);
        }

        if (!hits.Radio.empty())
        {
            mover->AddRadioChunks(1, hits.Radio);
        }
    }
}

void HandleAppCoopEffects(uint32_t fromID, std::span<const uint8_t> msg)
{
    const std::optional<std::vector<MCAblEffect>> effects = MCReadCoopEffects(msg);

    if (!effects.has_value())
    {
        Dropped("a malformed co-op effects message", fromID);
        return;
    }

    if (!InMultiplayerMission() || Game().IsServer || !MCCoopIds::InForce())
    {
        Dropped("co-op effects outside a co-op guest's mission", fromID);
        return;
    }

    for (const MCAblEffect& effect : *effects)
    {
        MCAblEffects::Apply(effect);
    }
}

namespace
{
    /// <summary>
    /// Whether a thing that differs now (<paramref name="differs"/>) is asked for: on its second digest running, the
    /// first perhaps a change still on its way. <paramref name="last"/> keeps whether it differed and isn't asked yet.
    /// </summary>
    template <class Flag> bool AskOnSecond(Flag& last, bool differs)
    {
        const bool ask = differs && last;
        last = differs && !ask;
        return ask;
    }
}

void HandleAppCoopDigest(uint32_t fromID, std::span<const uint8_t> msg)
{
    const std::optional<MCCoopDigest> digest = MCReadCoopDigest(msg);

    if (!digest.has_value())
    {
        Dropped("a malformed co-op digest", fromID);
        return;
    }

    MCMultiPlayer& game = Game();

    if (!InMultiplayerMission() || game.IsServer || !MCCoopIds::InForce())
    {
        Dropped("a co-op digest outside a co-op guest's mission", fromID);
        return;
    }

    const std::vector<uint32_t> own = game.CoopUnitDigests();

    if (digest->First + digest->Units.size() > own.size())
    {
        Dropped("a co-op digest of units past the roster", fromID);
        return;
    }

    MCMultiPlayer::MCCoopCheck& check = game.CoopCheck;
    check.DifferedLast.resize(own.size());
    MCCoopDriftReport report;

    // The objectives' digest rides every page of a digest: compared on its first alone.
    if (digest->First == 0)
    {
        report.Objectives =
            AskOnSecond(check.ObjectivesDifferedLast, digest->Objectives != MCMultiPlayer::CoopObjectivesDigest());
    }

    for (size_t i = 0; i < digest->Units.size(); i++)
    {
        const size_t index = digest->First + i;

        if (AskOnSecond(check.DifferedLast[index], digest->Units[i] != own[index]))
        {
            report.Units.push_back(static_cast<uint16_t>(index));
        }
    }

    if (!report.Objectives && report.Units.empty())
    {
        return;
    }

    if (!check.Reported)
    {
        MCTelemetry::CoopDrift();
        check.Reported = true;
    }

    game.SendCoopDrift(report);
}

void HandleAppCoopDrift(uint32_t fromID, std::span<const uint8_t> msg)
{
    const std::optional<MCCoopDriftReport> report = MCReadCoopDrift(msg);

    if (!report.has_value())
    {
        Dropped("a malformed co-op drift", fromID);
        return;
    }

    MCMultiPlayer& game = Game();

    if (!InMultiplayerMission() || !game.IsServer || !MCCoopIds::InForce())
    {
        Dropped("a co-op drift outside a co-op host's mission", fromID);
        return;
    }

    game.SendCoopUnits(fromID, report->Units);

    // The objectives go as the script's own effects, to every guest with the next (idempotent where they agree).
    if (report->Objectives && Scenario() != nullptr)
    {
        const MCObjectiveList& objectives = Scenario()->Objectives;

        for (int32_t i = 0; i < objectives.Count(); i++)
        {
            MCAblEffects::Keep({.Routine = MCAblRoutineKey::SetObjectiveType,
                                .Integers = {i, static_cast<int32_t>(objectives.Type(i))}});
            MCAblEffects::Keep({.Routine = MCAblRoutineKey::SetObjectiveStatus,
                                .Integers = {i, static_cast<int32_t>(objectives.Status(i))}});
        }
    }
}

void HandleAppCoopUnits(uint32_t fromID, std::span<const uint8_t> msg)
{
    const std::optional<std::vector<MCCoopUnitState>> units = MCReadCoopUnits(msg);

    if (!units.has_value())
    {
        Dropped("a malformed co-op resend", fromID);
        return;
    }

    MCMultiPlayer& game = Game();

    if (!InMultiplayerMission() || game.IsServer || !MCCoopIds::InForce())
    {
        Dropped("a co-op resend outside a co-op guest's mission", fromID);
        return;
    }

    for (const MCCoopUnitState& state : *units)
    {
        const std::shared_ptr<MCMover> mover =
            state.Index < game.NumMovers ? LockObject(game.MoverRoster[state.Index]) : nullptr;

        if (mover == nullptr || !MCCoopSetState(*mover, state))
        {
            Dropped(std::format("a co-op resend of unit {}, not this game's", state.Index), fromID);
        }
    }
}

void HandleAppMoreUnitsTurretUpdate(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();
    const std::optional<MCMoreUnitsTurretUpdate> update = MCReadMoreUnitsTurretUpdate(msg);

    if (!update.has_value())
    {
        Dropped("a short turret update", fromID);
        return;
    }

    // OB-274 (fixed), as HandleAppMoverUpdate's.
    if (!InMultiplayerMission() || MCSerialBefore(update->Sequence, game.TurretUpdateSequence))
    {
        return;
    }

    if (!game.IsServer)
    {
        for (size_t i = 0; i < update->Targets.size(); i++)
        {
            AimRosterTurretAt(game, update->First + static_cast<int32_t>(i), update->Targets[i]);
        }
    }

    game.TurretUpdateSequence = static_cast<uint16_t>(update->Sequence + 1);
}

void HandleAppWeaponHitUpdate(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();

    if (!InMultiplayerMission() || game.IsServer)
    {
        return;
    }

    const uint8_t numChunks = ByteAt(msg, 8);

    for (size_t i = 0; i < numChunks; i++)
    {
        MCWeaponHitChunk chunk = EmptyWeaponHitChunk();
        chunk.Data = Get<uint32_t>(msg, 9 + i * 4);
        chunk.Unpack();

        // The target is a mover of the roster (type 0) or the object a part id names (1 and 2); one that isn't there,
        // or isn't the kind the chunk needs, or an armor location the target doesn't have, is skipped. The original
        // read past the roster, cast whatever it found, and was fatal on type 3.
        std::shared_ptr<MCGameObject> target;

        if (chunk.TargetType == 0)
        {
            target = game.RosterMover(chunk.TargetId);
        }
        else if (chunk.TargetType == 1 || chunk.TargetType == 2)
        {
            target = std::dynamic_pointer_cast<MCGameObject>(ObjectList()->FindObjectFromPart(chunk.TargetId));
        }

        const auto mover = std::dynamic_pointer_cast<MCMover>(target);

        if (target == nullptr || (chunk.Refit != 0 && mover == nullptr) ||
            (chunk.Refit == 0 && mover != nullptr && !mover->IsHitLocation(chunk.HitLocation)))
        {
            Dropped("a weapon hit on no target", fromID);
            continue;
        }

        if (chunk.Refit == 0)
        {
            MCWeaponShotInfo shotInfo;
            shotInfo.Attacker.reset();
            shotInfo.MasterId = chunk.Cause;
            shotInfo.Damage = chunk.Damage;
            shotInfo.HitLocation = chunk.HitLocation;
            shotInfo.EntryAngle = HitEntryAngles[chunk.EntryAngle];
            target->HandleWeaponHit(shotInfo, 0);
            continue;
        }

        float pointsUsed = 0.0f;
        DoRefit(*mover, chunk.Damage, pointsUsed, chunk.Damage == -6.0f ? 1 : 0);
    }
}

namespace
{
    /// <summary>A mine chunk: the tile's mine layout (the Clan's or the Inner Sphere's), and an explosion when set off.</summary>
    void ApplyMine(const MCWorldStateChunk& chunk)
    {
        const int32_t tileR = chunk.TileRow / 3;
        const int32_t tileC = chunk.TileCol / 3;
        const int32_t layout = std::min(chunk.Param2, 3);

        // A mine off the map (from the server's message) is ignored; the original wrote past it.
        if (!GameMap().OnMap(tileR, tileC))
        {
            return;
        }

        MCMapTile& tile = GameMap().TileAt(tileR, tileC);

        if (chunk.Param1 == 1)
        {
            tile.Overlay = (tile.Overlay & 0xffff9fff) | (layout << 13);
        }
        else
        {
            tile.Overlay = (tile.Overlay & 0xffffe7ff) | (layout << 11);
        }

        if (chunk.Param2 <= 3)
        {
            return;
        }

        MCVector3D position = MapCellToWorldPos(chunk.TileRow, chunk.TileCol);
        position.Z = MCTerrain::GetTerrainElevation(position);

        if (chunk.Param2 == 4)
        {
            CreateExplosion(MineExplosion, position, 0.0f, 0.0f);
        }
        else if (chunk.Param2 == 5)
        {
            CreateExplosion(MineExplosion, position, MineSplashDamage, MineSplashRange * WorldUnitsPerMeter);
        }
    }

    /// <summary>A terrain fire chunk: the object it names is set on fire.</summary>
    void ApplyTerrainFire(const MCWorldStateChunk& chunk)
    {
        auto object = std::static_pointer_cast<MCGameObject>(ObjectList()->FindObjectFromPart(chunk.ObjectWid));

        if (object == nullptr || object->GetObjectType() == nullptr)
        {
            return;
        }

        const auto seconds = static_cast<float>(chunk.Param1);

        switch (object->ObjectClass)
        {
            case MCObjectClass::Building:
            {
                static_cast<MCBuilding&>(*object).LightOnFire(seconds);
                break;
            }

            case MCObjectClass::Tree:
            {
                static_cast<MCTree&>(*object).LightOnFire(seconds);
                break;
            }

            case MCObjectClass::MiscTerrainObject:
            {
                static_cast<MCMiscTerrainObject&>(*object).LightOnFire(seconds);
                break;
            }

            case MCObjectClass::TreeBuilding:
            {
                static_cast<MCTreeBuilding&>(*object).LightOnFire(seconds);
                break;
            }

            default:
            {
                // The part id came from the server's message; an object that can't burn is left alone (the original was
                // fatal).
                break;
            }
        }
    }
}

void HandleAppWorldStateUpdate(uint32_t fromID, std::span<const uint8_t> msg)
{
    MCMultiPlayer& game = Game();

    if (!InMultiplayerMission() || game.IsServer)
    {
        return;
    }

    const uint8_t numChunks = ByteAt(msg, 8);

    for (size_t i = 0; i < numChunks; i++)
    {
        MCWorldStateChunk chunk;
        chunk.Data = Get<uint32_t>(msg, 10 + i * 4);

        // A type the game doesn't have is dropped (the original was fatal).
        if (!chunk.Unpack())
        {
            Dropped("a world event of no known type", fromID);
            continue;
        }

        switch (chunk.Type)
        {
            case MCWorldStateChunk::Mine:
            {
                ApplyMine(chunk);
                break;
            }

            case MCWorldStateChunk::TerrainFire:
            {
                ApplyTerrainFire(chunk);
                break;
            }

            case MCWorldStateChunk::MissionScriptMessage:
            {
                Scenario()->HandleMultiplayMessage(chunk.Param1, chunk.Param2);
                break;
            }

            case MCWorldStateChunk::PilotKillStat:
            {
                // A mover past the roster, or a kill kind past the pilot's seven counts, is dropped (the original read
                // past the roster and counted past the table).
                const std::shared_ptr<MCMover> mover = game.RosterMover(chunk.Param1);
                const std::shared_ptr<MCMechWarrior> pilot = mover != nullptr ? mover->GetPilot() : nullptr;

                if (pilot != nullptr && chunk.Param2 >= 0 &&
                    chunk.Param2 < static_cast<int32_t>(std::size(pilot->NumKilled)))
                {
                    pilot->NumKilled[chunk.Param2][1]++;

                    if (pilot->OnHomeTeam() != 0)
                    {
                        pilot->RadioMessage(KillRadioMessages[static_cast<size_t>(chunk.Param2)], 0);
                    }
                }

                break;
            }

            default:
            {
                // A strike off the map, or by a commander not in the game or with no side here, is dropped.
                const int32_t commanderId = MCWorldStateChunk::ArtilleryCommander(chunk.Type);

                if (!CellOnMap(chunk.TileRow, chunk.TileCol) || !HasArtillerySide(commanderId))
                {
                    Dropped("an artillery strike off the map or with no side here", fromID);
                    break;
                }

                MCVector3D location = MapCellToWorldPos(chunk.TileRow, chunk.TileCol);
                location.Z = MCTerrain::GetTerrainElevation(location);
                CallArtillery(commanderId, chunk.Param1, location, chunk.Param2, 0);
                break;
            }
        }
    }
}

void HandleAppPlayerUpdate(uint32_t, std::span<const uint8_t>)
{
    Assert(Game().IsServer, 0, " Sending player update to non-server ");
}

void HandleAppFileInquiry(uint32_t fromID, std::span<const uint8_t> msg)
{
    // The inquiry's name starts at +0x8 (SendFileInquiry writes it there), not at a file-name message's +0xc.
    const std::string fileName(MessageText(msg, sizeof(MCFIGuaranteedMessageHeader)));
    MCMultiPlayer& game = Game();
    // Port: this build's rules first, so that a configured match's host has them when every report is in.
    game.SendPlayerRules();

    // Issue #25: only a mission file in the game's folders is looked at; anything else is reported missing (the
    // original opened any path and sent back its first four bytes).
    if (!IsGameFileName(fileName, false, ".mpk"))
    {
        Dropped("an inquiry about a file outside the game", fromID);
        game.SendFileReport(fromID, fileName, 0);
        return;
    }

    // Port-only (Redux HD; the workspace's SPEC-coop.md): a co-op room's packet, written here when this game lacks it.
    MCCoopRoom::Provide(fileName);
    // Port: the hash of the mission's and the shared gameplay data (MCMatchRule::DataHashV2; 0 still none), where the
    // original sent the file's first four bytes, which told little more than that it was there. Port-only (Redux HD):
    // worked out over the frames that follow, the latest inquiry's alone (MCMultiPlayer::OweFileReport).
    game.OweFileReport(fromID, fileName);
}

void HandleAppFileReport(uint32_t fromID, std::span<const uint8_t> msg)
{
    // Port: a player whose mission or gameplay data differ from this game's is as good as without the file; one whose
    // build says nothing of them (an older one) has it, unchecked.
    const auto value = static_cast<uint32_t>(ReadLinkupMessage<MCMPLongMessage>(msg).Value);
    const MCFileCheck check = Game().CheckFileReport(fromID, value);

    if (check == MCFileCheck::Differs)
    {
        SDL_Log("Multiplayer: player %u's mission or game data differ from this game's", fromID);
    }

    // Port: a configured match asked (it has no session screen to count the answers).
    if (MPConfiguredMatchFileReport(fromID, check))
    {
        return;
    }

    // Port-only (Redux HD): with the file it names, the room's last inquiry's or one retired since.
    if (GlobalLog() != nullptr && GlobalLog()->Room.Made())
    {
        GlobalLog()->Room.FileReport(fromID, check, MessageText(msg, sizeof(MCMPFileNameMessage)));
    }
}

void HandleAppLoadMission(uint32_t fromID, std::span<const uint8_t> msg)
{
    const std::string_view fileName = MessageText(msg, sizeof(MCMPFileNameMessage));

    // Issue #25: only a mission file in the game's folders is opened (the original opened any path the host sent).
    if (!IsGameFileName(fileName, false, ".mpk"))
    {
        Dropped("a mission outside the game's folders", fromID);
        return;
    }

    if (GlobalLog() != nullptr && GlobalLog()->Room.Made())
    {
        // Port-only (Redux HD): a co-op room's packet, written here when this game lacks it (MCCoopRoom).
        MCCoopRoom::Provide(fileName);
        GlobalLog()->Room.LoadMission(fileName);
    }
}

void HandleAppStart(uint32_t fromID, std::span<const uint8_t> msg)
{
    const std::string_view missionName = MessageText(msg, sizeof(MCMPFileNameMessage));

    // Issue #25: the host sends the mission's bare name (LoadCampaign adds the folder and extension); anything else is
    // dropped, as is a start with no session screen to leave.
    if (!IsGameFileName(missionName, true) || GlobalLog() == nullptr || !GlobalLog()->Room.Made())
    {
        Dropped("a start of a mission outside the game's folders", fromID);
        return;
    }

    GlobalLog()->Room.StopTick();
    Game().SessionManager->SendLatencyInfo();
    SoundSystem()->PlayBettySample(0x19);
    // Port-only (the personal build): a guest still away updating leaves its team first (network/MCLobbyUpdate.h).
    MCLobbyUpdate::MatchStarts();
    GlobalLog()->Room.PublishMatchState();

    if (!GlobalLog()->LoadMatchMission(missionName))
    {
        LeaveUnloadedMatch();
    }
}

void LostConnectionDialogExit()
{
    if (!LaunchedFromLobby)
    {
        MCGameContext::Current().SetMultiPlayer(nullptr);
    }
    else
    {
        KillTheGame(1);
    }
}

namespace
{
    /// <summary>What a game whose match's mission wouldn't load says as it leaves (LeaveUnloadedMatch).</summary>
    constexpr std::string_view UnloadedHostMissionText = "COULDN'T LOAD THE HOST'S MISSION.";
    constexpr std::string_view UnloadedMissionText = "COULDN'T LOAD THE MISSION.";

    /// <summary>
    /// The original's way out of a room outside a match: the multiplayer screens' own freed, the session left, back to
    /// the main menu.
    /// </summary>
    void LeaveToMainMenu(MCMultiPlayer& game)
    {
        game.InLogistics = false;
        GlobalLog()->DestroyMultiplayer();

        // Port-only (SPEC-menus.md's stage 2): through the flow, with the one fade.
        MCScreenFlow::Change("main menu",
                             [] { MCMenuScreens::ShowBack(MCMenuScreens::Main(), MCMenuScreens::MCBackWay::InPlace); });
        game.LeaveSession();
    }
}

void LeaveUnloadedMatch()
{
    MCMultiPlayer& game = Game();
    const std::string_view line = game.IsHost ? UnloadedMissionText : UnloadedHostMissionText;
    SDL_Log("MCMultiPlayer: the match's mission wouldn't load; leaving its room");
    // A host's room ends with it: no guest takes over a start whose mission its host couldn't load.
    game.SessionManager->HandsOn = false;

    if (MCRoomEnd::LeaveRoomSaying(line))
    {
        return;
    }

    LeaveToMainMenu(game);
    ShowOkDialog(*GlobalLog()->Message, std::string(line), LostConnectionDialogExit);
}

void HandleLocalPlayerRemoved()
{
    MCMultiPlayer& game = Game();
    LastConnectionType = game.SessionManager->CurrentConnection;

    // Port-only (SPEC-menus.md's stage 2): a launcher's guest, its room the stack's end, says why the game ends
    // ("BOB CLOSED THE GAME."); its OK ends the game, as the original's message's did.
    const std::string line = LaunchedFromLobby && !game.IsHost ? MCRoomEnd::GuestLine() : LoadGameString(0x369, 0xfe);

    // Port-only (Redux HD): at the results the battle is over, and a game the menus took to its room goes back to its
    // games screen, saying why (network/MCRoomEnd.h).
    if (MCRoomEnd::SessionLost())
    {
        return;
    }

    if (!game.PrepareScenarioReceived && !game.InMission)
    {
        LeaveToMainMenu(game);
    }
    else
    {
        game.InMission = false;
        game.LeaveSession();
        Mission()->EndScenario();
    }

    ShowOkDialog(*GlobalLog()->Message, line, LostConnectionDialogExit);
}

void TakeHeldSessionLoss()
{
    const std::shared_ptr<MCMultiPlayer> game = MultiPlayer();

    if (game == nullptr || !game->SessionLostHeld)
    {
        return;
    }

    if (const std::shared_ptr<MCScenario> scenario = Scenario();
        game->InMission && scenario != nullptr && scenario->StartingUp)
    {
        return;
    }

    game->SessionLostHeld = false;
    HandleLocalPlayerRemoved();
}

void MultiPlayerSystemCallback(MCFidpMessage& msg)
{
    const std::span<const uint8_t> buffer = std::as_const(msg).Buffer();

    switch (ReadLinkupMessage<DPMSG_GENERIC>(buffer).dwType)
    {
        case DPSYS_CREATEPLAYERORGROUP:
        {
            const auto create = ReadLinkupMessage<DPMSG_CREATEPLAYERORGROUP>(buffer);

            if (create.dwPlayerType == DPPLAYERTYPE_PLAYER)
            {
                HandleSysCreatePlayer(create, buffer);
            }

            break;
        }

        case DPSYS_DESTROYPLAYERORGROUP:
        {
            const auto destroy = ReadLinkupMessage<DPMSG_DESTROYPLAYERORGROUP>(buffer);

            if (destroy.dwPlayerType == DPPLAYERTYPE_PLAYER)
            {
                Game().PlayerLeftGame(destroy.dpId);
            }

            break;
        }

        case DPSYS_ADDPLAYERTOGROUP:
        {
            HandleSysAddPlayerToGroup(ReadLinkupMessage<DPMSG_ADDPLAYERTOGROUP>(buffer));
            break;
        }

        case DPSYS_SESSIONLOST:
        {
            if (Scenario() == nullptr || Scenario()->StartingUp == 0)
            {
                HandleLocalPlayerRemoved();
            }
            else
            {
                // Port-only (Redux HD): held for the scenario to take (TakeHeldSessionLoss), where only the count was
                // kept: the original's DirectPlay may have said it again and again, the port's says it once.
                Game().SessionLostHeld = true;
                BadSessionCounter++;

                if (BadSessionCounter > 10)
                {
                    KillTheGame(1);
                }
            }

            break;
        }

        default:
        {
            break;
        }
    }
}

namespace
{
    /// <summary>
    /// Whether <paramref name="fromID"/> may send a message of <paramref name="type"/>: what runs the game (the
    /// session's set-up, the scenario's start and end, every in-mission update, the session screen's choices) comes
    /// only from the server or the session's host; the players' own messages from anyone, checked by their handlers.
    /// </summary>
    /// <remarks>
    /// Issue #25: the original took every message from anyone, so any player could start, end or rewrite the game on
    /// the others' machines. The host relays every message and vouches for its sender.
    /// </remarks>
    bool MaySend(MCMPMessageType type, uint32_t fromID)
    {
        switch (type)
        {
            case MCMPMessageType::PlayerSetup:
            case MCMPMessageType::StartPlanning:
            case MCMPMessageType::StartScenario:
            case MCMPMessageType::EndScenario:
            case MCMPMessageType::MoverUpdate:
            case MCMPMessageType::TurretUpdate:
            case MCMPMessageType::MoverWeaponFireUpdate:
            case MCMPMessageType::TurretWeaponFireUpdate:
            case MCMPMessageType::WideTurretUpdate:
            case MCMPMessageType::WideTurretFire:
            case MCMPMessageType::WideMoverUpdate:
            case MCMPMessageType::MoreUnitsMoverUpdate:
            case MCMPMessageType::MoreUnitsMoverFire:
            case MCMPMessageType::MoreUnitsTurretFire:
            case MCMPMessageType::MoreUnitsCriticalHits:
            case MCMPMessageType::MoreUnitsTurretUpdate:
            case MCMPMessageType::CoopEffects:
            case MCMPMessageType::CoopDigest:
            case MCMPMessageType::CoopUnits:
            case MCMPMessageType::MoverCriticalHitUpdate:
            case MCMPMessageType::WeaponHitUpdate:
            case MCMPMessageType::WorldStateUpdate:
            case MCMPMessageType::PrepareScenario:
            case MCMPMessageType::FileInquiry:
            case MCMPMessageType::LoadMission:
            case MCMPMessageType::Start:
            case MCMPMessageType::JoinTeam:
            case MCMPMessageType::SwitchScreen:
            case MCMPMessageType::RPUpdate:
            case MCMPMessageType::TechbaseChange:
            case MCMPMessageType::StartMatch:
            case MCMPMessageType::MatchRules:
            case MCMPMessageType::MatchOptions:
            case MCMPMessageType::PlayersRules:
            case MCMPMessageType::Handover:
            {
                const MCMultiPlayer& game = Game();
                return fromID == game.ServerID || fromID == game.HostID ||
                       (game.SessionManager != nullptr && game.SessionManager->SpeaksForSession(fromID));
            }

            default:
            {
                return true;
            }
        }
    }
}

void MultiPlayerApplicationCallback(MCFidpMessage& msg)
{
    const uint32_t fromID = msg.FromID;
    const std::span<const uint8_t> bytes = msg.Bytes();
    MCMultiPlayer& game = Game();
    const auto type = static_cast<MCMPMessageType>(msg.Type());
    // Port (personal): its type and size go in the reports' black box (main/MCTelemetry.h).
    MCTelemetry::MessageIn(msg.Type(), bytes.size());

    if (!MaySend(type, fromID))
    {
        Dropped(std::format("message {} (the server's or host's)", static_cast<uint32_t>(type)), fromID);
        return;
    }

    // Port-only (Redux HD; the workspace's SPEC-coop.md, "Drift"): a co-op mission's message from one before, late.
    if (MCCoopInMission(type) && MCCoopIds::InForce() && bytes.size() >= sizeof(MCFIMessageHeader) &&
        MCCoopMissionOf(LinkupHeaderOf(bytes)) != game.CoopMission)
    {
        Dropped(std::format("message {} of another co-op mission", static_cast<uint32_t>(type)), fromID);
        return;
    }

    switch (type)
    {
        case MCMPMessageType::NewServer:
        {
            HandleAppNewServer(fromID, bytes);
            break;
        }

        case MCMPMessageType::PlayerRemoved:
        {
            HandleLocalPlayerRemoved();
            break;
        }

        case MCMPMessageType::Latency:
        {
            if (game.SessionManager->ReadyToChooseServer())
            {
                game.SwitchServers();
            }

            break;
        }

        case MCMPMessageType::Chat:
        {
            // Port fix: a chat message shorter than its header (another machine's) is dropped; the chat windows read its
            // team flag and its text past the header (the original read past the message).
            if (bytes.size() >= sizeof(MCMPChatMessage))
            {
                game.ChatCallback(msg);
            }

            break;
        }

        case MCMPMessageType::PlayerCheckIn:
        {
            HandleAppPlayerCheckIn(fromID, bytes);
            break;
        }

        case MCMPMessageType::PlayerSetup:
        {
            HandleAppPlayerSetup(fromID, bytes);
            break;
        }

        case MCMPMessageType::PlayerCheckInReceipt:
        {
            HandleAppPlayerCheckInReceipt(fromID, bytes);
            break;
        }

        case MCMPMessageType::StartPlanning:
        {
            HandleAppStartPlanning(fromID, bytes);
            break;
        }

        case MCMPMessageType::StartScenario:
        {
            HandleAppStartScenario(fromID, bytes);
            break;
        }

        case MCMPMessageType::EndScenario:
        {
            HandleAppEndScenario(fromID, bytes);
            break;
        }

        case MCMPMessageType::PlayerOrder:
        {
            HandleAppPlayerOrder(fromID, bytes);
            break;
        }

        case MCMPMessageType::Handover:
        {
            // Port-only (Redux HD): a dropped player's units handed to its teammates (network/MCMechHandover.h).
            HandleAppHandover(fromID, bytes);
            break;
        }

        case MCMPMessageType::Lights:
        {
            // Port-only (Redux HD): a player's LIGHTS (mission/MCNightLights.h).
            HandleAppLights(fromID, bytes);
            break;
        }

        case MCMPMessageType::PlayerMoverGroup:
        {
            HandleAppPlayerMoverGroup(fromID, bytes);
            break;
        }

        case MCMPMessageType::PlayerArtillery:
        {
            HandleAppPlayerArtillery(fromID, bytes);
            break;
        }

        case MCMPMessageType::MoverUpdate:
        {
            HandleAppMoverUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::TurretUpdate:
        {
            HandleAppTurretUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::MoverWeaponFireUpdate:
        {
            HandleAppMoverWeaponFireUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::TurretWeaponFireUpdate:
        {
            HandleAppTurretWeaponFireUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::WideTurretUpdate:
        {
            HandleAppWideTurretUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::WideTurretFire:
        case MCMPMessageType::MoreUnitsTurretFire:
        {
            HandleAppWideTurretFire(fromID, bytes);
            break;
        }

        case MCMPMessageType::WideMoverUpdate:
        case MCMPMessageType::MoreUnitsMoverUpdate:
        {
            HandleAppWideMoverUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::MoreUnitsMoverFire:
        {
            HandleAppMoreUnitsMoverFire(fromID, bytes);
            break;
        }

        case MCMPMessageType::MoreUnitsCriticalHits:
        {
            HandleAppMoreUnitsCriticalHits(fromID, bytes);
            break;
        }

        case MCMPMessageType::MoreUnitsTurretUpdate:
        {
            HandleAppMoreUnitsTurretUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::CoopEffects:
        {
            HandleAppCoopEffects(fromID, bytes);
            break;
        }

        case MCMPMessageType::CoopDigest:
        {
            HandleAppCoopDigest(fromID, bytes);
            break;
        }

        case MCMPMessageType::CoopDrift:
        {
            HandleAppCoopDrift(fromID, bytes);
            break;
        }

        case MCMPMessageType::CoopUnits:
        {
            HandleAppCoopUnits(fromID, bytes);
            break;
        }

        case MCMPMessageType::MoverCriticalHitUpdate:
        {
            HandleAppMoverCriticalHitUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::WeaponHitUpdate:
        {
            HandleAppWeaponHitUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::WorldStateUpdate:
        {
            HandleAppWorldStateUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::DeployForce:
        {
            // The bytes received, not the whole buffer: the handler reads no further than the message (issue #25).
            if (GlobalLog() != nullptr)
            {
                GlobalLog()->HandleDeployForceMessage(fromID, bytes);
            }

            break;
        }

        case MCMPMessageType::RemoveForce:
        {
            if (GlobalLog() != nullptr)
            {
                GlobalLog()->HandleRemoveForceMessage(fromID, bytes);
            }

            break;
        }

        case MCMPMessageType::PlayerUpdate:
        {
            HandleAppPlayerUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::PrepareScenario:
        {
            game.PlayerCheckedIn.fill(0);

            // Port fix: refused with no match's mission loaded (MCLogistics::HandlePrepareScenarioMessage).
            if (GlobalLog() != nullptr && !GlobalLog()->HandlePrepareScenarioMessage())
            {
                Dropped("a scenario's start with no mission loaded", fromID);
                break;
            }

            game.PrepareScenarioReceived = true;
            break;
        }

        case MCMPMessageType::ReadyForBattle:
        {
            HandleAppReadyForBattle(fromID, bytes);
            break;
        }

        case MCMPMessageType::FileInquiry:
        {
            HandleAppFileInquiry(fromID, bytes);
            break;
        }

        case MCMPMessageType::FileReport:
        {
            HandleAppFileReport(fromID, bytes);
            break;
        }

        case MCMPMessageType::LoadMission:
        {
            HandleAppLoadMission(fromID, bytes);
            break;
        }

        case MCMPMessageType::Start:
        {
            HandleAppStart(fromID, bytes);
            break;
        }

        case MCMPMessageType::JoinTeam:
        {
            HandleAppJoinTeam(fromID, bytes);
            break;
        }

        case MCMPMessageType::SwitchScreen:
        {
            HandleAppSwitchScreen(fromID, bytes);
            break;
        }

        case MCMPMessageType::RPUpdate:
        {
            HandleAppRPUpdate(fromID, bytes);
            break;
        }

        case MCMPMessageType::TechbaseChange:
        {
            HandleAppTechbaseChange(fromID, bytes);
            break;
        }

        case MCMPMessageType::StartMatch:
        {
            MPHandleStartMatch(fromID, bytes);
            break;
        }

        case MCMPMessageType::PlayerRules:
        case MCMPMessageType::MatchRules:
        {
            // Port: a short message is dropped; the bits this build doesn't know are left out.
            if (bytes.size() < sizeof(MCMPLongMessage))
            {
                Dropped("a short rules message", fromID);
                break;
            }

            const auto rules = static_cast<uint32_t>(ReadLinkupMessage<MCMPLongMessage>(bytes).Value);

            if (type == MCMPMessageType::PlayerRules)
            {
                constexpr std::string_view source = "its rules message";
                game.LearnRules(fromID, rules, source);
                // Port-only (Redux HD): its features after the rules; an earlier build's message has none.
                game.LearnFeatures(fromID,
                                   bytes.size() >= sizeof(MCMPPlayerRulesMessage)
                                       ? ReadLinkupMessage<MCMPPlayerRulesMessage>(bytes).Features &
                                             MCMatchFeature::Supported
                                       : 0,
                                   source);

                // Port: and the host tells everyone, so every player's MATCH OPTIONS names whose game lacks one.
                if (game.IsHost)
                {
                    game.SendPlayersRules();
                }
            }
            else
            {
                game.MatchRules = rules & MCMatchRule::Supported;
            }

            break;
        }

        case MCMPMessageType::MatchOptions:
        {
            HandleAppMatchOptions(fromID, bytes);
            break;
        }

        case MCMPMessageType::PlayersRules:
        {
            HandleAppPlayersRules(fromID, bytes);
            break;
        }

        case MCMPMessageType::Updating:
        {
            // Port (personal): the sender's game restarts into an update and comes back (network/MCLobbyUpdate.h).
            MCLobbyUpdate::Updating(fromID);
            break;
        }

        case MCMPMessageType::RestartOff:
        {
            // Port (personal): the sender's restart is off after all: it stays (network/MCLobbyUpdate.h).
            MCLobbyUpdate::RestartOff(fromID);
            break;
        }

        case MCMPMessageType::RoomEnds:
        {
            // Port-only (Redux HD): the host's room ends (network/MCRoomEnd.h): closed, this game leaves as it does
            // when the session is lost, saying why.
            if (bytes.size() >= sizeof(MCMPLongMessage) &&
                MCRoomEnd::HostSaid(fromID, ReadLinkupMessage<MCMPLongMessage>(bytes).Value))
            {
                HandleLocalPlayerRemoved();
            }

            break;
        }

        case MCMPMessageType::McoRoom:
        {
            // Port-only (Redux HD): the host's internet game is an MCO room too: this guest sits in it quietly.
            MCMcoSeats::HostSaidRoom(fromID, bytes);
            break;
        }

        case MCMPMessageType::McoWaiting:
        {
            // Port-only (Redux HD): who waits in the host's MCO room: the room's WAITING cards (network/MCMcoSeats.h).
            MCMcoSeats::HostSaidWaiting(fromID, bytes);
            break;
        }

        case MCMPMessageType::McoChat:
        {
            // Port-only (Redux HD): a line of the host's MCO room, in the room's chat (network/MCMcoSeats.h).
            MCMcoSeats::HostSaidChat(fromID, bytes);
            break;
        }

        case MCMPMessageType::McoSeat:
        {
            // Port-only (Redux HD): a guest's seat in the host's MCO room (network/MCMcoSeats.h).
            MCMcoSeats::GuestSaidSeat(fromID, bytes);
            break;
        }

        case MCMPMessageType::SeatsInPlace:
        {
            // Port-only (Redux HD): the guest seats a newcomer itself (MCRoomModel::WatchRoom). Kept by its id: the word
            // can come before the host has taken in the guest's arrival.
            if (Game().SessionManager->IsHost && GlobalLog() != nullptr)
            {
                GlobalLog()->Room.GuestSeatsInPlace(fromID);
            }

            break;
        }

        case MCMPMessageType::SessionCheckIn:
        {
            // A sender without a number (gone, or not yet numbered) is ignored; the original read through the null
            // player or wrote before the table (issue #25).
            const int32_t playerNumber = PlayerNumberOf(fromID);
            Assert(playerNumber >= 0 && playerNumber <= 5, 0, "PNUM BAD");

            if (playerNumber < 0)
            {
                Dropped("a session check-in from no player", fromID);
                break;
            }

            game.PlayerSessionCheckIn[static_cast<size_t>(playerNumber)] = 1;

            if (GlobalLog() != nullptr && GlobalLog()->Room.Made())
            {
                GlobalLog()->Room.SomeoneCheckedIn();
            }

            break;
        }

        default:
        {
            break;
        }
    }
}
