#include "stdafx.h"
#include "main/MCMissionGlobals.h"
#include "logistics/MCMenuScreens.h"
#include "network/MCMultiPlayer.h"
#include "ui/MCRmlDialog.h"
#include "network/MCLobbyUpdate.h"
#include "network/MCMechHandover.h"
#include "network/MCMultiPlayerHandlers.h"
#include "network/MCMcoSeats.h"
#include "network/MCRemove.h"
#include "gui/MCUpdateDisplay.h"
#include "gui/MCGuiGlobals.h"
#include "lib/MCFatal.h"
#include "lib/MCFitIniFile.h"
#include "linkup/MCFidpGroup.h"
#include "linkup/MCFidpMessage.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCFidpSession.h"
#include "logistics/MCLogChat.h"
#include "logistics/MCChatView.h"
#include "logistics/MCMenuDialog.h"
#include "main/MCGameContext.h"
#include "main/MCGameStrings.h"
#include "main/MCTelemetry.h"
#include "main/MCLogistics.h"
#include "main/MCSystemConfig.h"
#include "mission/MCMission.h"
#include "object/MCGameObject.h"
#include "object/MCMechWarrior.h"
#include "object/MCMover.h"
#include "object/MCTurret.h"
#include "platform/MCFileSystem.h"
#include "sprite/MCMechStops.h"

// The multiplayer game's life, its rosters and chunk queues, its session, and the server hand-over. The sends are in
// MCMultiPlayerSend.cpp, the handlers of what arrives in MCMultiPlayerHandlers.cpp.

bool IsMPlayerGame = false;
int32_t BadSessionCounter = 0;
int32_t NumLanPlayers = 1;
MCNetProtocol LastConnectionType = MCNetProtocol::None;
float WarpFactor = 1.0f;

namespace
{
    /// <summary>The names of the three groups the server makes.</summary>
    constexpr std::string_view AllPlayerGroupName = "AllPlayerGroup";
    constexpr std::string_view InnerSphereGroupName = "InnerSphereGroup";
    constexpr std::string_view ClanGroupName = "ClanGroup";

    /// <summary>
    /// Reads <paramref name="name"/> as the original's ReadId calls did: the value on success, 0 when the entry is
    /// missing, unchanged otherwise.
    /// </summary>
    /// <returns>Whether it was read.</returns>
    template <MCFitValue T> bool ReadEntry(MCFitIniFile& file, std::string_view name, T& value)
    {
        const MCFitResult<T> result = file.Read<T>(name);

        if (result.has_value())
        {
            value = *result;
            return true;
        }

        if (result.error() == MCFitError::VariableNotFound)
        {
            value = T{};
        }

        return false;
    }

    /// <summary>
    /// A machine that just became the server takes over the movers: each gets the server's control (SetControl 2) and
    /// its pilot's current order is cleared. Its updates to the guests run from now (OB-194).
    /// </summary>
    /// <remarks>Inline in the original (SetServer and PlayerLeftGame).</remarks>
    void TakeOverMovers(MCMultiPlayer& multiPlayer)
    {
        // OB-194 (fixed): the original left a guest's update times as the match began them (0), and UpdateClients moves
        // each on by its interval once a frame, so a game that became the server sent every update it had never sent,
        // one a frame, until they caught up: ten minutes in, 1,800-3,000 of the movers' (3 to 5 a second), one each frame
        // for up to 12.5 s at 240 frames a second. Now the next of each goes at once and the rest at their intervals.
        multiPlayer.NextWorldStateUpdateTime = ScenarioTime;
        multiPlayer.NextMoverUpdateTime = ScenarioTime;
        multiPlayer.NextTurretUpdateTime = ScenarioTime;

        for (int32_t i = 0; i < multiPlayer.NumMovers; i++)
        {
            const std::shared_ptr<MCMover> mover = LockObject(multiPlayer.MoverRoster[i]);

            if (mover == nullptr)
            {
                continue;
            }

            if (const int32_t result = mover->SetControl(2, 0xffffffff, -1); result != 0)
            {
                Fatal(result, " MPlayer.setServer: unable to set control ");
            }

            if (std::shared_ptr<MCMechWarrior> pilot = mover->GetPilot(); pilot != nullptr)
            {
                pilot->ClearCurTacOrder(0, 0);
                pilot->OrderState = MCOrderState::General;
            }
        }
    }

    /// <summary>The session's players with a number, but for this machine's.</summary>
    std::vector<uint32_t> OtherPlayers(MCSessionManager& manager)
    {
        const std::shared_ptr<MCFidpPlayer> me = manager.MyPlayer();
        std::vector<uint32_t> players;

        for (const auto& player : manager.GetPlayers(nullptr))
        {
            if (player->HasPlayerNumber && player != me)
            {
                players.push_back(player->Id);
            }
        }

        return players;
    }
}

std::shared_ptr<MCMultiPlayer> MultiPlayer()
{
    return MCGameContext::Current().MultiPlayer();
}

// ---- lifetime ------------------------------------------------------------------------------------------------------

MCMultiPlayer::MCMultiPlayer()
{
    if (GlobalLog() != nullptr)
    {
        GlobalLog()->CurrentMission = -1;
    }

    BadSessionCounter = 0;
    ChatCallback = HandleAppChat;
    InitStartupParameters();
    IsMPlayerGame = false;
}

MCMultiPlayer::~MCMultiPlayer() = default;

int32_t MCMultiPlayer::Start()
{
    if (SessionManager == nullptr)
    {
        SessionManager = std::make_unique<MCSessionManager>(MultiPlayerAppGuid);
    }

    // The original also set the session manager's home directory (_getcwd) and installed empty file-sent and
    // file-received handlers; the port has no file transfers.
    SessionManager->ApplicationCallback = MultiPlayerApplicationCallback;
    SessionManager->SystemCallback = MultiPlayerSystemCallback;
    // Port: this game's rules go with its player as it joins, and as host it checks a joiner's at the door.
    SessionManager->PlayerData = MCOwnJoinCard();
    SessionManager->Admission = [](std::string_view name, std::span<const uint8_t> data,
                                   uint32_t ip) -> std::optional<std::string>
    {
        // Port-only (Redux HD; SPEC-mco-hosting.md's "REMOVE"): a removed player's computer kept out a while.
        if (std::optional<std::string> keptOut = MCRemove::AtDoor(ip); keptOut.has_value())
        {
            return keptOut;
        }

        const std::shared_ptr<MCMultiPlayer> game = MultiPlayer();
        std::optional<std::string> refusal = game != nullptr ? game->AdmitJoiner(name, data) : std::nullopt;

        // Port-only (hotfix 0.8.1): a game MCO's relay carried is told why in MCO's room, where its player waits.
        if (refusal.has_value() && MCMcoSeats::JoinName(ip).has_value())
        {
            game->SayRefusedInMco(name, data);
        }

        return refusal;
    };

    // Port-only (Redux HD; SPEC-mco-hosting.md's "LET IN and the match"): MCO's players join under MCO's match's name.
    SessionManager->JoinName = MCMcoSeats::JoinName;

    MsgBuffer.fill(0);
    return 0;
}

void MCMultiPlayer::InitUpdateFrequencies()
{
    MoverUpdateFrequency = -1.0f;
    TurretUpdateFrequency = -1.0f;
    WorldStateUpdateFrequency = -1.0f;
    MCFitIniFile prefsFile;
    Assert(prefsFile.Open(MCFileSystem::SettingsToRead(PrefsFile)) == 0, 0, "Could not open prefs.cfg");

    if (prefsFile.SeekBlock("Multiplayer") == 0)
    {
        for (const auto& [name, frequency] : {std::pair{"MoverUpdateFrequency", &MoverUpdateFrequency},
                                              std::pair{"TurretUpdateFrequency", &TurretUpdateFrequency},
                                              std::pair{"WorldStateUpdateFrequency", &WorldStateUpdateFrequency}})
        {
            if (!ReadEntry(prefsFile, name, *frequency))
            {
                *frequency = -1.0f;
            }
        }
    }

    prefsFile.Close();

    // A period outside 0-5 seconds (or missing) takes the default: shorter ones on a LAN (IPX or TCP/IP) outside a
    // lobby.
    const bool lan = SessionManager->CurrentConnection == MCNetProtocol::Ipx ||
                     SessionManager->CurrentConnection == MCNetProtocol::TcpIp;
    const bool fast = lan && !LaunchedFromLobby;
    auto settle = [](float& frequency, float fallback)
    {
        if (frequency < 0.0f || frequency > 5.0f)
        {
            frequency = fallback;
        }
    };

    settle(MoverUpdateFrequency, fast ? 0.2f : 0.33f);
    settle(WorldStateUpdateFrequency, fast ? 0.33f : 0.75f);
    settle(TurretUpdateFrequency, fast ? 0.5f : 1.0f);
    BroadcastFrequencies = {MoverUpdateFrequency, TurretUpdateFrequency, WorldStateUpdateFrequency};
}

int32_t MCMultiPlayer::StartScriptedGame(MCFitIniFile& file)
{
    Assert(ReadEntry(file, "Server", IsServer), 0, " could not find Multiplayer:Server ");

    if (!LaunchedFromLobby)
    {
        Assert(ReadEntry(file, "NumPlayers", NumLanPlayers), 0, " could not find Multiplayer:NumPlayers ");
    }

    if (!StartupPakFile.empty() || !ReadEntry(file, "CheckInId", CheckInId))
    {
        CheckInId = IsServer ? 0 : -1;
    }

    Assert(ReadEntry(file, "HomeTeam", HomeTeam), 0, " could not find Multiplayer:HomeTeam ");
    const uint32_t connectResult = SessionManager->SetupLobbyConnection(nullptr, nullptr);
    auto readFrequencies = [&]
    {
        Assert(ReadEntry(file, "MoverUpdateFrequency", MoverUpdateFrequency), 0,
               " could not find Multiplayer:MoverUpdateFrequency ");
        Assert(ReadEntry(file, "WorldStateUpdateFrequency", WorldStateUpdateFrequency), 0,
               " could not find Multiplayer:WorldStateUpdateFrequency ");
    };

    if (connectResult == 0)
    {
        IsServer = SessionManager->IsHost;

        if (IsServer)
        {
            PlayerCheckedIn[CheckInId] = static_cast<int32_t>(SessionManager->MyPlayer()->Id);
            SessionManager->CreateGroup(AllPlayerGroupID, AllPlayerGroupName, {}, 0);
            SessionManager->CreateGroup(InnerSphereGroupID, InnerSphereGroupName, {}, 0);
            SessionManager->CreateGroup(ClanGroupID, ClanGroupName, {}, 0);
            readFrequencies();
        }
    }
    else if (connectResult == DPERR_NOTLOBBIED)
    {
        if (IsServer)
        {
            readFrequencies();
        }

        uint32_t protocol = 0;
        Assert(ReadEntry(file, "Protocol", protocol), 0, " could not find protocol in Multiplayer info file");
        Assert(ReadEntry(file, "SessionName", SessionName), 0, " could not find Multiplayer:SessionName ");
        Assert(ReadEntry(file, "PlayerName", PlayerName), 0, " could not find Multiplayer:PlayerName ");
        Assert((SessionManager->AvailableProtocols & protocol) != 0, 0,
               "Connection protocol specified is not available");
        const int32_t result = SessionManager->SetCurrentConnection(static_cast<MCNetProtocol>(protocol));
        Assert(result == 0, 0, "Could not connect.");
    }

    return static_cast<int32_t>(connectResult);
}

int32_t MCMultiPlayer::NumPlayers() const
{
    if (LaunchedFromLobby)
    {
        return static_cast<int32_t>(SessionManager->GetPlayers(nullptr).size());
    }

    return NumLanPlayers;
}

int32_t MCMultiPlayer::SetupLobbyGame()
{
    // Port-only (Redux HD): a guest's start again into its room says the player it was there, for this join alone.
    SessionManager->PlayerData = MCOwnJoinCard(std::exchange(LobbyLaunchArgs.WasPlayer, 0));
    const uint32_t result = SessionManager->SetupLobbyConnection(ShowConnectStatus, DestroyConnectStatusWindow);
    SessionManager->PlayerData = MCOwnJoinCard();

    if (result == 0)
    {
        StartLobbyGame();
    }

    return static_cast<int32_t>(result);
}

void MCMultiPlayer::StartLobbyGame()
{
    IsMPlayerGame = true;
    IsServer = SessionManager->IsHost;
    IsHost = IsServer;

    if (SessionManager->MyPlayer() != nullptr)
    {
        if (IsServer)
        {
            ServerID = SessionManager->MyPlayer()->Id;
            HostID = ServerID;
        }
        else
        {
            ServerID = SessionManager->ServerID;
        }
    }

    if (SessionManager->CurrentConnection != MCNetProtocol::Lobby)
    {
        NumLanPlayers = static_cast<int32_t>(SessionManager->GetPlayers(nullptr).size());
    }

    if (IsServer)
    {
        SessionManager->CreateGroup(AllPlayerGroupID, AllPlayerGroupName, {}, 0);
        SessionManager->CreateGroup(InnerSphereGroupID, InnerSphereGroupName, {}, 0);
        SessionManager->CreateGroup(ClanGroupID, ClanGroupName, {}, 0);

        if (HomeTeam == 0)
        {
            SessionManager->AddPlayerToGroup(InnerSphereGroupID, 0);
            HomeTeamGroupID = InnerSphereGroupID;
            EnemyTeamGroupID = ClanGroupID;
        }
        else if (HomeTeam == 1)
        {
            SessionManager->AddPlayerToGroup(ClanGroupID, 0);
            HomeTeamGroupID = ClanGroupID;
            EnemyTeamGroupID = InnerSphereGroupID;
        }

        if (CheckInId == -1)
        {
            CheckInId = 0;
        }

        InitUpdateFrequencies();
        HandleOwnMessages = true;
        SendPlayerSetup(0, InnerSphereGroupID, ClanGroupID);
        HandleOwnMessages = false;
    }
}

// ---- rosters -------------------------------------------------------------------------------------------------------

void MCMultiPlayer::AddToLocalMovers(std::shared_ptr<MCMover> mover)
{
    if (NumLocalMovers == MaxLocalMovers)
    {
        Fatal(0, " Too many local movers for network ");
    }

    LocalMovers[NumLocalMovers] = mover;
    mover->NetPlayerId = NumLocalMovers;
    NumLocalMovers++;
}

int32_t MCMultiPlayer::RosterLimit()
{
    if (MCMatchHas(MCMatchFeature::MoreUnits))
    {
        return MaxMovers;
    }

    return MCMatchHas(MCMatchFeature::ManyUnits) ? MaxManyMovers : MaxMovers1998;
}

void MCMultiPlayer::AddToMoverRoster(std::shared_ptr<MCMover> mover)
{
    // Port-only (Redux HD): as many as the match's messages number.
    if (const int32_t limit = RosterLimit(); NumMovers == limit)
    {
        Fatal(NumMovers, limit == MaxMovers ? " Too many movers for a match: a map holds 256 units at most "
                         : limit == MaxManyMovers
                             ? " Too many movers for multiplay: a map with more than 64 needs MoreUnits "
                             : " Too many movers for multiplay: a map with more than 24 needs ManyUnits ");
    }

    MoverRoster[NumMovers] = mover;
    mover->NetRosterIndex = NumMovers;
    NumMovers++;
}

void MCMultiPlayer::AddToPlayerMoverRoster(int32_t playerNumber, std::shared_ptr<MCMover> mover)
{
    std::array<std::weak_ptr<MCMover>, MaxLocalMovers>& roster = PlayerMoverRoster[playerNumber];
    const auto free =
        std::ranges::find_if(roster, [](const std::weak_ptr<MCMover>& slot) { return LockObject(slot) == nullptr; });
    Assert(free != roster.end(), 0, " MultiPlayer.addToPlayerMoverRoster: Too many local movers ");

    if (free != roster.end())
    {
        *free = mover;
    }
}

void MCMultiPlayer::AddToTurretRoster(std::shared_ptr<MCTurret> turret)
{
    // Port-only (Redux HD): as many as the match's turret messages number.
    const bool wide = MCMatchHas(MCMatchFeature::ManyTurrets);

    if (NumTurrets == (wide ? MaxWideTurrets : MaxTurrets1998))
    {
        Fatal(NumTurrets,
              wide ? " Too many turrets for the wide turret messages " : " Too many turrets for multiplay ");
    }

    TurretRoster.push_back(turret);
    turret->NetRosterIndex = NumTurrets;
    NumTurrets++;
}

std::shared_ptr<MCMover> MCMultiPlayer::RosterMover(int32_t index) const
{
    return index >= 0 && index < NumMovers ? LockObject(MoverRoster[static_cast<size_t>(index)]) : nullptr;
}

std::shared_ptr<MCTurret> MCMultiPlayer::RosterTurret(int32_t index) const
{
    return index >= 0 && index < NumTurrets ? LockObject(TurretRoster[static_cast<size_t>(index)]) : nullptr;
}

// ---- chunk queues --------------------------------------------------------------------------------------------------

int32_t MCMultiPlayer::AddWorldStateChunk(MCWorldStateChunk& chunk)
{
    chunk.Pack();
    MCWorldStateChunk check;
    check.Data = chunk.Data;
    check.Unpack();

    if (!chunk.EqualTo(check))
    {
        Fatal(0, " MultiPlayer.addWorldStateChunk: WorldState Chunks don't match ");
    }

    WorldStateChunkTally[chunk.Type]++;
    WorldStateChunks.push_back(chunk.Data);
    return static_cast<int32_t>(WorldStateChunks.size());
}

int32_t MCMultiPlayer::AddMissionScriptMessageChunk(int32_t message, int32_t value)
{
    MCWorldStateChunk chunk;
    chunk.BuildMissionScriptMessage(message, value);
    return AddWorldStateChunk(chunk);
}

int32_t MCMultiPlayer::AddArtilleryChunk(int32_t commanderId, int32_t strikeType, const MCVector3D& location,
                                         int32_t seconds)
{
    MCWorldStateChunk chunk;
    chunk.BuildArtillery(commanderId, strikeType, location, seconds);
    return AddWorldStateChunk(chunk);
}

int32_t MCMultiPlayer::AddMineChunk(int32_t tileRow, int32_t tileCol, int32_t teamId, int32_t mineState,
                                    int32_t explosionType)
{
    MCWorldStateChunk chunk;
    chunk.BuildMine(tileRow, tileCol, teamId, mineState, explosionType);
    return AddWorldStateChunk(chunk);
}

int32_t MCMultiPlayer::AddLightOnFireChunk(MCGameObject& object, int32_t seconds)
{
    MCWorldStateChunk chunk;

    if (object.GetObjectType() != nullptr)
    {
        switch (object.ObjectClass)
        {
            case MCObjectClass::Building:
            case MCObjectClass::Tree:
            case MCObjectClass::MiscTerrainObject:
            case MCObjectClass::TreeBuilding:
            {
                chunk.BuildTerrainFire(object, seconds);
                break;
            }

            default:
            {
                Fatal(0, " MultiPlayer.addLightOnFireChunk: bad fire victim ");
            }
        }
    }

    // A victim without a type queues the empty chunk (a mine at cell -1, -1).
    return AddWorldStateChunk(chunk);
}

int32_t MCMultiPlayer::AddPilotKillStat(MCMover& mover, int32_t killType)
{
    MCWorldStateChunk chunk;
    chunk.BuildPilotKillStat(mover.NetRosterIndex, killType, NumMovers);
    return AddWorldStateChunk(chunk);
}

int32_t MCMultiPlayer::AddWeaponHitChunk(MCWeaponHitChunk& chunk)
{
    chunk.Pack();
    MCWeaponHitChunk check = EmptyWeaponHitChunk();
    check.Data = chunk.Data;
    check.Unpack();

    if (chunk.EqualTo(check) == 0)
    {
        Fatal(0, " MultiPlayer.addWeaponHitChunk: WeaponHit chunks don't match (save whchunk.dbg file) ");
    }

    WeaponHitChunks.push_back(chunk.Data);
    return static_cast<int32_t>(WeaponHitChunks.size());
}

int32_t MCMultiPlayer::AddWeaponHitChunk(MCGameObject& target, MCWeaponShotInfo& shotInfo, int hitFlag)
{
    MCWeaponHitChunk chunk = EmptyWeaponHitChunk();
    chunk.Build(target, shotInfo, hitFlag);
    return AddWeaponHitChunk(chunk);
}

size_t MCMultiPlayer::GrabWeaponHitChunks(std::span<uint32_t> chunks)
{
    const size_t count = std::min(chunks.size(), WeaponHitChunks.size());
    std::copy_n(WeaponHitChunks.begin(), count, chunks.begin());
    WeaponHitChunks.erase(WeaponHitChunks.begin(), WeaponHitChunks.begin() + static_cast<ptrdiff_t>(count));
    return count;
}

// ---- the session ---------------------------------------------------------------------------------------------------

int32_t MCMultiPlayer::ConnectIpx() const
{
    if (SessionManager == nullptr)
    {
        return -1;
    }

    SessionManager->SetCurrentConnection(MCNetProtocol::Ipx);
    return 0;
}

int32_t MCMultiPlayer::CreateSession(int32_t maxPlayers)
{
    return CreateSession(std::string(SessionName), std::string(PlayerName), maxPlayers);
}

int32_t MCMultiPlayer::CreateSession(std::string_view sessionName, std::string_view playerName, int32_t maxPlayers)
{
    if (SessionManager == nullptr)
    {
        return -1;
    }

    MCFidpSession session(MultiPlayerAppGuid);
    session.SetName(sessionName);
    session.SessionDesc.dwMaxPlayers = static_cast<uint32_t>(maxPlayers);

    if (SessionManager->HostSession(session, playerName) != 0)
    {
        return -1;
    }

    IsServer = true;
    IsHost = true;
    ServerID = SessionManager->MyPlayer()->Id;
    HostID = ServerID;
    // Port-only (Redux HD): a room hosted afresh takes the starting values of the first map it loads, whichever map the
    // last room had (a rematch's room says its map's were taken: MCRoomEnd's OpenAgain).
    MapOptionsFrom.clear();
    SessionManager->CreateGroup(AllPlayerGroupID, AllPlayerGroupName, {}, 0);
    SessionManager->CreateGroup(InnerSphereGroupID, InnerSphereGroupName, {}, 0);
    SessionManager->CreateGroup(ClanGroupID, ClanGroupName, {}, 0);

    if (HomeTeam == 0)
    {
        SessionManager->AddPlayerToGroup(InnerSphereGroupID, 0);
        HomeTeamGroupID = InnerSphereGroupID;
        EnemyTeamGroupID = ClanGroupID;
    }
    else if (HomeTeam == 1)
    {
        SessionManager->AddPlayerToGroup(ClanGroupID, 0);
        HomeTeamGroupID = ClanGroupID;
        EnemyTeamGroupID = InnerSphereGroupID;
    }

    if (CheckInId == -1)
    {
        CheckInId = 0;
    }

    InitUpdateFrequencies();
    return 0;
}

int32_t MCMultiPlayer::JoinSession()
{
    return JoinSession(std::string(SessionName), std::string(PlayerName));
}

int32_t MCMultiPlayer::JoinSession(std::string_view sessionName, std::string_view playerName)
{
    if (SessionManager == nullptr)
    {
        return -1;
    }

    const std::optional<std::vector<std::shared_ptr<MCFidpSession>>> sessions = SessionManager->GetSessions();

    if (!sessions.has_value() || sessions->empty())
    {
        return -1;
    }

    for (const auto& session : *sessions)
    {
        if (session->Name == sessionName)
        {
            if (SessionManager->JoinSession(session->SessionDesc.guidInstance, playerName) != 0)
            {
                return -2;
            }

            ServerID = SessionManager->ServerID;
            return 0;
        }
    }

    return -1;
}

int32_t MCMultiPlayer::ProcessReceiveList()
{
    Assert(SessionManager != nullptr, 0);
    SessionManager->ProcessMessages();

    // Port-only (Redux HD): this game's hashing, a share of the frame (MCDataHashSlice: a whole read of the shared data
    // took 60-110 ms in one frame): the inquiry held, sent once its hash is worked out, then the report owed, sent so.
    using Clock = std::chrono::steady_clock;
    const Clock::time_point now = Clock::now();
    const Clock::duration frame = LastReceived.has_value() ? now - *LastReceived : Clock::duration::zero();
    LastReceived = now;
    const Clock::time_point until = now + MCDataHashSlice(frame);
    const auto left = [until] { return std::max(Clock::duration::zero(), until - Clock::now()); };

    if (HeldInquiry.has_value())
    {
        if (const std::optional<uint32_t> hash = HeldInquiry->Job.Step(left()); hash.has_value())
        {
            const MCHeldInquiry held = std::move(*HeldInquiry);
            HeldInquiry.reset();
            AskedFileHash = *hash;
            SendHeldInquiry(held.Job.MissionFile(), held.To);
        }
    }

    if (OwedReport.has_value())
    {
        if (const std::optional<uint32_t> value = OwedReport->Job.Step(left()); value.has_value())
        {
            const MCOwedReport owed = std::move(*OwedReport);
            OwedReport.reset();
            SendFileReport(owed.To, owed.Job.MissionFile(), *value);
        }
    }

    return 0;
}

int MCMultiPlayer::PlayersInSession() const
{
    return static_cast<int>(SessionManager->GetPlayers(nullptr).size());
}

std::optional<std::vector<uint32_t>> MCMultiPlayer::PlayersOnHomeTeam() const
{
    const auto group = SessionManager->GetGroup(HomeTeamGroupID);
    return group != nullptr ? std::optional(group->Players) : std::nullopt;
}

std::optional<std::vector<uint32_t>> MCMultiPlayer::PlayersOnEnemyTeam() const
{
    const auto group = SessionManager->GetGroup(EnemyTeamGroupID);
    return group != nullptr ? std::optional(group->Players) : std::nullopt;
}

bool MCMultiPlayer::IsMyTeammate(uint32_t playerID) const
{
    const std::optional<std::vector<uint32_t>> players = PlayersOnHomeTeam();
    return players.has_value() && std::ranges::contains(*players, playerID);
}

namespace
{
    /// <summary>The rules the mission being played plays by (MCSetMatchRulesInForce).</summary>
    uint32_t& RulesInForce()
    {
        static uint32_t rules = 0;
        return rules;
    }
}

void MCSetMatchRulesInForce(uint32_t rules)
{
    RulesInForce() = rules;
}

bool MCMatchPlays(uint32_t rules)
{
    return (RulesInForce() & rules) == rules;
}

namespace
{
    /// <summary>The features the mission being played has (MCSetMatchFeaturesInForce).</summary>
    uint32_t& FeaturesInForce()
    {
        static uint32_t features = 0;
        return features;
    }
}

void MCSetMatchFeaturesInForce(uint32_t features)
{
    FeaturesInForce() = features;
}

bool MCMatchHas(uint32_t features)
{
    return (FeaturesInForce() & features) == features;
}

namespace
{
    /// <summary>Port-only (Redux HD): a feature a game has by a rule it plays by (MCFeaturesHad).</summary>
    struct MCFeatureByRule
    {
        uint32_t Feature = 0;
        uint32_t Rule = 0;
    };

    constexpr std::array FeaturesByRule = {
        MCFeatureByRule{.Feature = MCMatchFeature::WeatherPlay, .Rule = MCMatchRule::WeatherPlay},
        MCFeatureByRule{.Feature = MCMatchFeature::NightLights, .Rule = MCMatchRule::NightLights}};
}

uint32_t MCFeaturesHad(uint32_t features, uint32_t rules)
{
    for (const MCFeatureByRule& byRule : FeaturesByRule)
    {
        features |= (rules & byRule.Rule) == byRule.Rule ? byRule.Feature : 0;
    }

    return features;
}

std::vector<uint32_t> MCPlayersLacking(uint32_t features, std::span<const uint32_t> players,
                                       const std::map<uint32_t, uint32_t>& said)
{
    std::vector<uint32_t> lacking;

    for (const uint32_t player : players)
    {
        const auto has = said.find(player);
        const uint32_t theirs = has == said.end() ? 0 : has->second;

        if ((theirs & features) != features)
        {
            lacking.push_back(player);
        }
    }

    return lacking;
}

uint32_t MCWantedRules(std::optional<uint32_t> chosen, bool prefsBraking)
{
    // SCRATCH probe: MC_PROBE_BRAKING has a host's match brake, as Redux HD's own defaults have it.
    prefsBraking = prefsBraking || SDL_getenv("MC_PROBE_BRAKING") != nullptr;
    const uint32_t rules = chosen.value_or(MCMatchRule::BrakingFromPrefs);
    const uint32_t wanted = (rules & MCMatchRule::BrakingFromPrefs) == 0
                                ? rules
                                : (rules & ~(MCMatchRule::BrakingFromPrefs | MCMatchRule::MechBraking)) |
                                      (prefsBraking ? MCMatchRule::MechBraking : 0);
    // Braking with its latest version's rules (MCOptionVersions::Braking), which the match keeps as far as every
    // player's build plays them; none without braking (a host's choices are made from the rules it wanted before).
    return (wanted & MCMatchRule::MechBraking) != 0 ? wanted | MCMatchRule::BrakingV2
                                                    : wanted & ~MCMatchRule::BrakingV2;
}

uint32_t MCAgreedRules(uint32_t wanted, std::span<const uint32_t> players, const std::map<uint32_t, uint32_t>& said)
{
    uint32_t rules = wanted & MCMatchRule::Supported;

    for (const uint32_t player : players)
    {
        const auto rulesSaid = said.find(player);
        rules &= rulesSaid != said.end() ? rulesSaid->second : 0;
    }

    return rules;
}

namespace
{
    struct MCRuleName
    {
        uint32_t Bits;
        std::string_view Name;
    };

    /// <summary>The rules' names for the log, each group before its bits (a whole group is named once).</summary>
    constexpr std::array RuleNames = {
        MCRuleName{MCMatchRule::MechBraking, "MechBraking"},
        MCRuleName{MCMatchRule::WeatherRules, "WeatherRules"},
        MCRuleName{MCMatchRule::MatchWeather, "MatchWeather"},
        MCRuleName{MCMatchRule::WeatherPlay, "WeatherPlay"},
        MCRuleName{MCMatchRule::TimeOfDayRules, "TimeOfDayRules"},
        MCRuleName{MCMatchRule::MatchTimeOfDay, "MatchTimeOfDay"},
        MCRuleName{MCMatchRule::TimeOfDaySight, "TimeOfDaySight"},
        MCRuleName{MCMatchRule::NoArtillery, "NoArtillery"},
        MCRuleName{MCMatchRule::NoSensors, "NoSensors"},
        MCRuleName{MCMatchRule::NoMines, "NoMines"},
        MCRuleName{MCMatchRule::NoProbes, "NoProbes"},
        MCRuleName{MCMatchRule::PilotRanks, "PilotRanks"},
        MCRuleName{MCMatchRule::NoElitePilots, "NoElitePilots"},
        MCRuleName{MCMatchRule::NoVeteranPilots, "NoVeteranPilots"},
        MCRuleName{MCMatchRule::NoRegularPilots, "NoRegularPilots"},
        MCRuleName{MCMatchRule::WeaponBans, "WeaponBans"},
        MCRuleName{MCMatchRule::NoLrms, "NoLrms"},
        MCRuleName{MCMatchRule::NoSrms, "NoSrms"},
        MCRuleName{MCMatchRule::NoThunderbolts, "NoThunderbolts"},
        MCRuleName{MCMatchRule::NoPpcs, "NoPpcs"},
        MCRuleName{MCMatchRule::NoLasers, "NoLasers"},
        MCRuleName{MCMatchRule::NoPulseLasers, "NoPulseLasers"},
        MCRuleName{MCMatchRule::NoFlamers, "NoFlamers"},
        MCRuleName{MCMatchRule::NoAutocannons, "NoAutocannons"},
        MCRuleName{MCMatchRule::NoGaussRifles, "NoGaussRifles"},
        MCRuleName{MCMatchRule::NoMachineGuns, "NoMachineGuns"},
        MCRuleName{MCMatchRule::NoLongToms, "NoLongToms"},
        MCRuleName{MCMatchRule::DataHash, "DataHash"},
        MCRuleName{MCMatchRule::DataHashV2, "DataHashV2"},
        MCRuleName{MCMatchRule::RejoinsHost, "RejoinsHost"},
        MCRuleName{MCMatchRule::NightLights, "NightLights"},
        MCRuleName{MCMatchRule::MechHandover, "MechHandover"},
        MCRuleName{MCMatchRule::Rematch, "Rematch"},
        MCRuleName{MCMatchRule::BrakingV2, "BrakingV2"},
        MCRuleName{MCMatchRule::BrakingFromPrefs, "BrakingFromPrefs"},
    };
} // namespace

std::string MCRulesText(uint32_t rules)
{
    std::string text;
    uint32_t left = rules;

    for (const MCRuleName& rule : RuleNames)
    {
        if ((left & rule.Bits) == rule.Bits)
        {
            text += std::format("{}{}", text.empty() ? "" : " ", rule.Name);
            left &= ~rule.Bits;
        }
    }

    if (left != 0)
    {
        text += std::format("{}0x{:x}", text.empty() ? "" : " ", left);
    }

    return text.empty() ? std::string("none") : text;
}

std::vector<uint32_t> MCPlayersWithout(uint32_t rule, std::span<const uint32_t> players,
                                       const std::map<uint32_t, uint32_t>& said)
{
    std::vector<uint32_t> without;

    for (const uint32_t player : players)
    {
        if (MCAgreedRules(rule, std::span(&player, 1), said) != rule)
        {
            without.push_back(player);
        }
    }

    return without;
}

std::optional<int32_t> MCChosenValue(const MCMatchOptions& chosen, const MCOptionCapability& option, bool prefsBraking)
{
    switch (option.Option)
    {
        case MCMatchOption::Weather:
            return chosen.Weather.has_value() ? std::optional(static_cast<int32_t>(*chosen.Weather)) : std::nullopt;
        case MCMatchOption::TimeOfDay:
            return chosen.TimeOfDay.has_value() ? std::optional(static_cast<int32_t>(*chosen.TimeOfDay)) : std::nullopt;
        default:
            break;
    }

    // A rule the host turned on that a room with no choices plays without (whose braking is its PREFS'); a rule turned
    // off is the original's, which every game plays.
    const bool turnedOn = (MCWantedRules(chosen.Rules, prefsBraking) & option.Rules) != 0 &&
                          (MCWantedRules(std::nullopt, prefsBraking) & option.Rules) == 0;
    return turnedOn ? std::optional(1) : std::nullopt;
}

std::vector<MCValueVersion> MCVersionsOf(const MCOptionCapability& option, int32_t value)
{
    const auto changed =
        std::ranges::find_if(option.Changed, [value](const MCValueVersions& entry) { return entry.Value == value; });

    if (changed != option.Changed.end())
    {
        return {changed->Versions.begin(), changed->Versions.end()};
    }

    // Unchanged since its first version: what every value needs.
    return {MCValueVersion{.Version = 1, .Rules = option.Rules}};
}

std::optional<MCValueVersion> MCRoomVersion(const MCOptionCapability& option, int32_t value, uint32_t roomRules)
{
    std::optional<MCValueVersion> played;

    for (const MCValueVersion& version : MCVersionsOf(option, value))
    {
        if ((roomRules & version.Rules) == version.Rules)
        {
            played = version;
        }
    }

    return played;
}

std::vector<MCMatchOption> MCOptionsRefusing(const MCMatchOptions& chosen, bool prefsBraking, uint32_t roomRules,
                                             uint32_t rules, std::span<const MCOptionCapability> map)
{
    std::vector<MCMatchOption> refusing;

    for (const MCOptionCapability& entry : map)
    {
        const std::optional<int32_t> value = MCChosenValue(chosen, entry, prefsBraking);
        const std::optional<MCValueVersion> room =
            value.has_value() ? MCRoomVersion(entry, *value, roomRules) : std::nullopt;

        if (room.has_value() && (rules & room->Rules) != room->Rules)
        {
            refusing.push_back(entry.Option);
        }
    }

    return refusing;
}

std::string MCNamesJoined(std::span<const std::string> names)
{
    std::string joined = names.empty() ? std::string() : names.front();

    for (size_t i = 1; i < names.size(); i++)
    {
        joined += std::format("{}{}", i + 1 == names.size() ? " AND " : ", ", names[i]);
    }

    return joined;
}

std::string MCUpperText(std::string_view text)
{
    // Port-only (the WIP 16 review): Latin-1's small letters in capitals too, in UTF-8 (U+00E0-U+00FE: C3 A0-BE) and in
    // the chat's 1998 bytes (E0-FE), the division sign kept; any other UTF-8 sequence (a lead byte followed by a
    // continuation) as it is.
    constexpr unsigned char FirstMultiByte = 0x80;
    constexpr unsigned char LastContinuation = 0xbf;
    constexpr unsigned char Latin1Lead = 0xc3;
    constexpr unsigned char FirstUtf8Small = 0xa0;
    constexpr unsigned char LastUtf8Small = 0xbe;
    constexpr unsigned char Utf8Division = 0xb7;
    constexpr unsigned char FirstSmall = 0xe0;
    constexpr unsigned char LastSmall = 0xfe;
    constexpr unsigned char Division = 0xf7;
    constexpr unsigned char CaseGap = 0x20;
    std::string upper(text);

    for (size_t at = 0; at < upper.size(); ++at)
    {
        const auto c = static_cast<unsigned char>(upper[at]);
        const auto next = at + 1 < upper.size() ? static_cast<unsigned char>(upper[at + 1]) : 0;

        if (c < FirstMultiByte)
        {
            // Through unsigned char: toupper takes only those and EOF.
            upper[at] = static_cast<char>(std::toupper(c));
        }
        else if (c == Latin1Lead && next >= FirstUtf8Small && next <= LastUtf8Small && next != Utf8Division)
        {
            upper[++at] = static_cast<char>(next - CaseGap);
        }
        else if (c >= FirstSmall && c <= LastSmall && c != Division &&
                 !(next >= FirstMultiByte && next <= LastContinuation))
        {
            upper[at] = static_cast<char>(c - CaseGap);
        }
    }

    return upper;
}

namespace
{
    /// <summary>A join card's tag (MCJoinCard): "MCRJ" in a little-endian word.</summary>
    constexpr uint32_t JoinCardTag = 0x4a52434d;
    /// <summary>
    /// Port-only (Redux HD): a join card's words (the tag, the rules, the player it was, the features), and where the
    /// last two are; an older build's has the first two or three, and reads only those.
    /// </summary>
    constexpr size_t JoinCardWords = 4;
    constexpr size_t JoinCardWasAt = 2 * sizeof(uint32_t);
    constexpr size_t JoinCardFeaturesAt = 3 * sizeof(uint32_t);
    /// <summary>The most of a host's refusal a refused game shows (MCRefusedText): what the dialog's lines hold.</summary>
    constexpr size_t MostRefusalText = 96;
    /// <summary>The words round a refusal's options, as the refused game shows them (MCRefusedText).</summary>
    constexpr std::string_view RefusedFormat = "YOUR GAME DOESN'T HAVE THIS MATCH'S {}. UPDATE YOUR GAME TO JOIN.";
    /// <summary>
    /// Port-only (hotfix 0.8.1): the line for a game the host refused at the door (RefusedLine), in the host's chat
    /// (MCMultiPlayer::AdmitJoiner) and in MCO's room for one its relay carried
    /// (MCMultiPlayer::SayRefusedInMco): its player's name, the rows as a sentence names them, "needs" or "need" (one
    /// row, or more or a map feature's plural: "TURRETS need"), and the game that plays them: Redux HD, or a newer one
    /// for a Redux HD game (one with a join card).
    /// </summary>
    constexpr std::string_view RefusedLineFormat = "{} can't join: this match's {} {} {}.";
    constexpr std::string_view OneRowNeeds = "needs";
    constexpr std::string_view RowsNeed = "need";
    constexpr std::string_view ReduxHdNeeded = "Redux HD";
    constexpr std::string_view NewerReduxHdNeeded = "a newer Redux HD";

    /// <summary>
    /// The line for <paramref name="name"/>'s game refused for <paramref name="rows"/> (RefusedLineFormat); its join
    /// card's rules, if it had one, <paramref name="card"/>.
    /// </summary>
    std::string RefusedLine(std::string_view name, std::span<const std::string> rows,
                            const std::optional<uint32_t>& card)
    {
        const std::string named = MCNamedInSentence(
            rows, [](const std::string&) { return true; }, [](const std::string& row) { return row; });
        const bool singular = rows.size() == 1 && !MCIsPluralRow(rows.front());
        return std::format(RefusedLineFormat, name, named, singular ? OneRowNeeds : RowsNeed,
                           card.has_value() ? NewerReduxHdNeeded : ReduxHdNeeded);
    }
}

std::vector<uint8_t> MCJoinCard(uint32_t rules, uint32_t was, uint32_t features)
{
    std::vector<uint8_t> card(JoinCardWords * sizeof(uint32_t));
    std::memcpy(card.data(), &JoinCardTag, sizeof(uint32_t));
    std::memcpy(card.data() + sizeof(uint32_t), &rules, sizeof(uint32_t));
    std::memcpy(card.data() + JoinCardWasAt, &was, sizeof(uint32_t));
    std::memcpy(card.data() + JoinCardFeaturesAt, &features, sizeof(uint32_t));
    return card;
}

std::vector<uint8_t> MCOwnJoinCard(uint32_t was)
{
    return MCJoinCard(MCMatchRule::Supported, was, MCMatchFeature::Supported);
}

std::optional<uint32_t> MCJoinCardWas(std::span<const uint8_t> data)
{
    if (!MCJoinCardRules(data).has_value() || data.size() < JoinCardWasAt + sizeof(uint32_t))
    {
        return std::nullopt;
    }

    uint32_t was = 0;
    std::memcpy(&was, data.data() + JoinCardWasAt, sizeof(uint32_t));
    return was;
}

uint32_t MCJoinCardFeatures(std::span<const uint8_t> data)
{
    if (!MCJoinCardRules(data).has_value() || data.size() < JoinCardFeaturesAt + sizeof(uint32_t))
    {
        return 0;
    }

    uint32_t features = 0;
    std::memcpy(&features, data.data() + JoinCardFeaturesAt, sizeof(uint32_t));
    return features;
}

std::optional<uint32_t> MCJoinCardRules(std::span<const uint8_t> data)
{
    uint32_t tag = 0;
    uint32_t rules = 0;

    if (data.size() < 2 * sizeof(uint32_t))
    {
        return std::nullopt;
    }

    std::memcpy(&tag, data.data(), sizeof(uint32_t));
    std::memcpy(&rules, data.data() + sizeof(uint32_t), sizeof(uint32_t));
    return tag == JoinCardTag ? std::optional(rules) : std::nullopt;
}

std::string MCRefusedText(std::string_view options)
{
    // The host's words, to the letters the game's font shows and no longer than the dialog holds.
    std::string shown = MCUpperText(options.substr(0, MostRefusalText));
    std::erase_if(shown, [](unsigned char c) { return c < ' ' || c > '~'; });
    return std::format(RefusedFormat, shown.empty() ? std::string("OPTIONS") : shown);
}

namespace
{
    /// <summary>Each rank's ban, from the most skilled down: a rank is for hire while neither it nor one under it is banned.</summary>
    constexpr std::array<std::pair<MCPilotRank, uint32_t>, 3> RankBans = {
        std::pair{MCPilotRank::Elite, MCMatchRule::NoElitePilots},
        std::pair{MCPilotRank::Veteran, MCMatchRule::NoVeteranPilots},
        std::pair{MCPilotRank::Regular, MCMatchRule::NoRegularPilots}};
}

MCPilotRank MCMostSkilledPilot(uint32_t rules)
{
    // The rank under the lowest banned.
    MCPilotRank most = MCPilotRank::Elite;

    for (const auto& [rank, ban] : RankBans)
    {
        if ((rules & ban) != 0)
        {
            most = static_cast<MCPilotRank>(static_cast<int32_t>(rank) - 1);
        }
    }

    return most;
}

uint32_t MCPilotRankRules(MCPilotRank rank)
{
    uint32_t rules = 0;

    for (const auto& [banned, ban] : RankBans)
    {
        rules |= banned > rank ? ban : 0;
    }

    return rules;
}

MCMatchOptions MCPlayedOptions(const MCMatchOptions& chosen, uint32_t wantedRules, uint32_t agreed)
{
    // The host's weather and time of day play at the latest version every player's build plays (the capability map's),
    // the time of day's rules with it, not with what the host wants; the weather's play and the night's lights with
    // every player's build playing them, whatever the weather and time (the mission's own too).
    const MCOptionCapability& weather = MCCapabilityOf(MCMatchOption::Weather);
    const MCOptionCapability& time = MCCapabilityOf(MCMatchOption::TimeOfDay);
    constexpr uint32_t alwaysAgreed = MCMatchRule::WeatherPlay | MCMatchRule::NightLights;
    uint32_t optionRules = weather.Rules | time.Rules;

    for (const MCOptionCapability* option : {&weather, &time})
    {
        for (const MCValueVersions& changed : option->Changed)
        {
            for (const MCValueVersion& version : changed.Versions)
            {
                optionRules |= version.Rules;
            }
        }
    }

    const auto version = [agreed](const MCOptionCapability& option, std::optional<int32_t> value)
    { return value.has_value() ? MCRoomVersion(option, *value, agreed) : std::nullopt; };
    const std::optional<MCValueVersion> weatherPlayed = version(weather, MCChosenValue(chosen, weather, false));
    const std::optional<MCValueVersion> timePlayed = version(time, MCChosenValue(chosen, time, false));
    MCMatchOptions played;
    played.Weather = weatherPlayed.has_value() ? chosen.Weather : std::nullopt;
    played.TimeOfDay = timePlayed.has_value() ? chosen.TimeOfDay : std::nullopt;
    played.Rules = (wantedRules & agreed & ~(optionRules | alwaysAgreed)) |
                   (timePlayed.has_value() ? timePlayed->Rules : 0) | (agreed & alwaysAgreed);
    return played;
}

uint32_t MCMultiPlayer::AgreedRules(uint32_t wanted) const
{
    return MCAgreedRules(wanted, OtherPlayers(*SessionManager), PlayerRules);
}

void MCMultiPlayer::LearnRules(uint32_t playerId, uint32_t rules, std::string_view source,
                               const std::map<uint32_t, uint32_t>& before, std::string_view name)
{
    // Asked before the rules are kept: before may be PlayerRules itself.
    const auto known = before.find(playerId);
    const bool changed = known == before.end() || known->second != rules;
    PlayerRules[playerId] = rules;

    if (!changed)
    {
        return;
    }

    const std::shared_ptr<MCFidpPlayer> player =
        SessionManager != nullptr ? SessionManager->GetPlayer(playerId) : nullptr;
    const std::string shown = player != nullptr ? player->Name : std::string(name);
    SDL_Log("MultiPlayer: %s (player %u) can play %s (0x%x), by %.*s", shown.empty() ? "a player" : shown.c_str(),
            playerId, MCRulesText(rules).c_str(), rules, static_cast<int>(source.size()), source.data());
}

void MCMultiPlayer::LearnRules(uint32_t playerId, uint32_t rules, std::string_view source, std::string_view name)
{
    LearnRules(playerId, rules, source, PlayerRules, name);
}

void MCMultiPlayer::LearnFeatures(uint32_t playerId, uint32_t features, std::string_view source,
                                  const std::map<uint32_t, uint32_t>& before)
{
    // Asked before the features are kept: before may be PlayerFeatures itself.
    const auto known = before.find(playerId);
    const bool changed = known == before.end() || known->second != features;
    PlayerFeatures[playerId] = features;

    if (changed)
    {
        SDL_Log("MultiPlayer: player %u's game has features 0x%x, by %.*s", playerId, features,
                static_cast<int>(source.size()), source.data());
    }
}

void MCMultiPlayer::LearnFeatures(uint32_t playerId, uint32_t features, std::string_view source)
{
    LearnFeatures(playerId, features, source, PlayerFeatures);
}

void MCMultiPlayer::ForgetPlayersRules()
{
    PlayerRules.clear();
    PlayerFeatures.clear();
}

std::vector<uint32_t> MCMultiPlayer::PlayersWithout(uint32_t rule) const
{
    return MCPlayersWithout(rule, OtherPlayers(*SessionManager), PlayerRules);
}

std::vector<uint32_t> MCMultiPlayer::PlayersLacking(uint32_t features) const
{
    const std::vector<uint32_t> players = OtherPlayers(*SessionManager);
    std::map<uint32_t, uint32_t> had;

    for (const uint32_t player : players)
    {
        had[player] = FeaturesOf(player);
    }

    return MCPlayersLacking(features, players, had);
}

uint32_t MCMultiPlayer::FeaturesOf(uint32_t playerId) const
{
    const auto features = PlayerFeatures.find(playerId);
    const auto rules = PlayerRules.find(playerId);
    return MCFeaturesHad(features != PlayerFeatures.end() ? features->second : 0,
                         rules != PlayerRules.end() ? rules->second : 0);
}

bool MCMultiPlayer::TakeMapOptions()
{
    if (!IsHost || RoomMap.Packet.empty() || MCIEquals(RoomMap.Packet, MapOptionsFrom))
    {
        return false;
    }

    MapOptionsFrom = RoomMap.Packet;
    MatchOptions = MCMapOptionsOver(OwnOptions, RoomMap.Options);
    SDL_Log("MultiPlayer: the match options start at %s's (%s), the host's own besides", MapOptionsFrom.c_str(),
            RoomMap.Options.Set != 0 ? MCRulesText(RoomMap.Options.Set).c_str() : "none of its own");
    return true;
}

uint32_t MCMultiPlayer::AgreedFeatures(uint32_t features) const
{
    uint32_t agreed = features & MCMatchFeature::Supported;

    for (const MCMatchFeatureName& feature : MCMatchFeatureNames)
    {
        if ((agreed & feature.Bit) != 0 && !PlayersLacking(feature.Bit).empty())
        {
            agreed &= ~feature.Bit;
        }
    }

    return agreed;
}

std::vector<std::string> MCMultiPlayer::RowsRefusing(uint32_t rules, uint32_t features) const
{
    // The joiner isn't in the session yet: the session's players are the room's.
    std::vector<std::string> names;

    for (const MCMatchOption option :
         MCOptionsRefusing(MatchOptions, GMechBraking != 0, AgreedRules(MCMatchRule::Supported), rules))
    {
        names.emplace_back(MCCapabilityOf(option).Name);
    }

    // Port-only (Redux HD): what the room's map needs that the joiner's game lacks, a row each as players see it, once
    // (the map's WEATHER as the host's); a need this build doesn't know is the host's own to lack, and keeps no one out.
    for (std::string& row : MCFeatureRows(RoomNeeds.Features & ~MCFeaturesHad(features, rules)))
    {
        if (!std::ranges::contains(names, row))
        {
            names.push_back(std::move(row));
        }
    }

    return names;
}

std::optional<std::string> MCMultiPlayer::RefusalFor(uint32_t rules, uint32_t features) const
{
    const std::vector<std::string> names = RowsRefusing(rules, features);
    return names.empty() ? std::nullopt : std::optional(MCNamesJoined(names));
}

void MCMultiPlayer::SayRefusedInMco(std::string_view name, std::span<const uint8_t> data) const
{
    const std::optional<uint32_t> rules = MCJoinCardRules(data);
    const std::vector<std::string> rows = RowsRefusing(rules.value_or(0), MCJoinCardFeatures(data));

    if (rows.empty())
    {
        return;
    }

    const std::string line = RefusedLine(name, rows, rules);
    SDL_Log("MultiPlayer: MCO's room told: %s", line.c_str());
    MCMcoSeats::Said(line);
}

std::optional<std::string> MCMultiPlayer::AdmitJoiner(std::string_view name, std::span<const uint8_t> data) const
{
    const std::optional<uint32_t> rules = MCJoinCardRules(data);
    const uint32_t features = MCJoinCardFeatures(data);
    std::optional<std::string> refusal = RefusalFor(rules.value_or(0), features);

    if (!refusal.has_value())
    {
        return std::nullopt;
    }

    const std::string player(name);
    SDL_Log("MultiPlayer: refused %s at the door: its game (rules 0x%x, features 0x%x%s) lacks the match's %s",
            player.c_str(), rules.value_or(0), features, rules.has_value() ? "" : ", no card", refusal->c_str());

    if (GlobalLog() != nullptr && GlobalLog()->Chat != nullptr)
    {
        // Port-only (the WIP 15 review): the name in the chat's 1998 bytes, as a said line's sender's (MCChatView).
        // Port-only (hotfix 0.8.1): the line MCO's room is told (RefusedLine), the name as its player wrote it; not in
        // capitals, which the menus' chat shows as a sentence (MCRmlDialogs::AsSentence), its names and "Redux HD" in
        // small letters.
        GlobalLog()->Chat->AddLine(
            RefusedLine(MCChatView::AsNameBytes(name), RowsRefusing(rules.value_or(0), features), rules));
    }

    return refusal;
}

MCMatchOptions MCMultiPlayer::PlayedOptions() const
{
    MCMatchOptions played = MCPlayedOptions(MatchOptions, WantedRules(), AgreedRules(MCMatchRule::Supported));
    // Port-only (Redux HD): the map's needs every game has; the room starts only when that is all of them.
    played.Features = AgreedFeatures(RoomNeeds.Features);
    return played;
}

MCFileCheck MCMultiPlayer::CheckFileReport(uint32_t playerId, uint32_t value) const
{
    if (value == 0)
    {
        return MCFileCheck::Missing;
    }

    // A build without the hash sends the original's "checksum" (the file's first four bytes): the file is there. One
    // with the hash at version 1 alone (Redux HD's releases 2-8) hashes other files: unchecked too.
    if (const auto said = PlayerRules.find(playerId);
        said == PlayerRules.end() || (said->second & MCMatchRule::DataHashV2) == 0)
    {
        return MCFileCheck::Unchecked;
    }

    return value == AskedFileHash ? MCFileCheck::Same : MCFileCheck::Differs;
}

bool MCMultiPlayer::AllPlayersCheckedIn()
{
    return std::ranges::all_of(SessionManager->GetPlayers(nullptr),
                               [this](const auto& player)
                               {
                                   if (!player->HasPlayerNumber)
                                   {
                                       return true;
                                   }

                                   Assert(player->PlayerNumber >= 0 && player->PlayerNumber <= 5, 0,
                                          "Invalid player number");
                                   return PlayerCheckedIn[player->PlayerNumber] != 0;
                               });
}

void MCMultiPlayer::SwitchServers()
{
    if (IsServer)
    {
        SessionManager->SwitchServers();
        ServerID = SessionManager->ServerID;
        IsServer = SessionManager->IsHost;
    }
}

void MCMultiPlayer::SetServer(uint32_t newServerID)
{
    ServerID = newServerID;
    const bool wasServer = IsServer;
    IsServer = SessionManager->IsHost;

    if (IsServer && !wasServer)
    {
        const std::shared_ptr<MCFidpPlayer> me = SessionManager->MyPlayer();
        HandleOwnMessages = true;
        // Port-only (the WIP 15 review): the name in the chat's 1998 bytes, as a said line's sender's (MCChatView).
        SendChat(0, MCFormatPrintf(LoadGameString(0x378, 0xfe).c_str(), MCChatView::AsNameBytes(me->Name).c_str()),
                 MCChatKind::Notice);
        HandleOwnMessages = false;
        PlayerCheckedIn.fill(0);
    }

    if (InMission && IsServer && !wasServer)
    {
        TakeOverMovers(*this);
    }
}

void MCMultiPlayer::PlayerLeftGame(uint32_t playerID)
{
    // Port (personal): the match's report counts the players lost (main/MCTelemetry.h).
    MCTelemetry::PlayerLost();

    if (SessionManager->CurrentConnection != MCNetProtocol::Lobby)
    {
        NumLanPlayers--;
    }

    if (EventsToMissionResultsScreen != 0)
    {
        return;
    }

    const bool wasServer = IsServer;
    const bool wasHost = IsHost;
    // Port-only (Redux HD): the leaver's number, for the handover below (the session keeps the player until the leave is
    // handled, its number no longer counted).
    const std::shared_ptr<MCFidpPlayer> leaving = SessionManager->GetPlayer(playerID);
    const int32_t leaverNumber = leaving != nullptr ? leaving->PlayerNumber : -1;

    if (playerID == HostID)
    {
        HostID = SessionManager->ServerID;
        HostLeft = true;
        IsHost = SessionManager->IsHost;
    }

    if (SessionManager->IsHost)
    {
        IsServer = true;

        // Port (personal): a player away updating hasn't left: the room was told it is updating (network/MCLobbyUpdate.h).
        if (const auto player = SessionManager->GetPlayer(playerID);
            player != nullptr && !MCLobbyUpdate::LeftToUpdate(playerID))
        {
            HandleOwnMessages = true;
            // Port-only (Redux HD): marked the game's notice, as is the new server's line (MCChatKind); the name in the
            // chat's 1998 bytes (the WIP 15 review), as a said line's sender's.
            SendChat(0,
                     MCFormatPrintf(LoadGameString(0x382, 0xfe).c_str(), MCChatView::AsNameBytes(player->Name).c_str()),
                     MCChatKind::Notice);

            // Port-only (Redux HD): the new server says so on a line of its own, the original's for a new server
            // (SetServer's, as DirectPlay's games said it), where the original ran "I have become the server." on.
            if (!wasServer)
            {
                SendChat(0, LoadGameString(0x378, 0xfe), MCChatKind::Notice);
            }

            HandleOwnMessages = false;
        }
    }

    if (playerID == ServerID && InLogistics && PrepareScenarioReceived)
    {
        SendPlayerCheckIn();
    }

    ServerID = SessionManager->ServerID;

    if (!LaunchedFromLobby ? NumPlayers() < 2 : NumPlayers() == 2)
    {
        Mission()->EndScenarioRequested = 1;
    }

    if (InMission)
    {
        if (IsServer && !wasServer)
        {
            TakeOverMovers(*this);
        }

        // Port-only (Redux HD): the server hands the player's units on to a teammate still playing; so does a game that
        // has just become the server (network/MCMechHandover.h).
        if (IsServer)
        {
            MCMechHandover::HandOn(*this, leaverNumber);
        }

        return;
    }

    if (!InLogistics)
    {
        // Port (personal): a player restarting into an update comes back (network/MCLobbyUpdate.h); gone meanwhile, it
        // no longer counts for START.
        MCLobbyUpdate::PlayerLeft(playerID);

        // The room (CHOOSE MAP over it too).
        if (MCMenuScreens::Top() == MCMenuScreens::Room() && !MCLobbyUpdate::LeftToUpdate(playerID))
        {
            // Port-only (the personal build): the room goes on without the player, who is taken off every game's
            // screen (the host's chat said it left); a host left alone waits for others. The original ended the room
            // for everyone ("... has left the game").
            GlobalLog()->Room.RemovePlayer(playerID);

            // Port-only (Redux HD): the room's host gone, its session rolled over to this game (MCDirectPlay.h): the
            // room is this game's now, as everyone picked it.
            if (IsHost && !wasHost && MCMenuScreens::Top() == MCMenuScreens::Room())
            {
                GlobalLog()->Room.TakeOverRoom();
            }
        }

        return;
    }

    if (GlobalLog() != nullptr)
    {
        bool onHomeTeam = false;

        if (const auto team = std::ranges::find(PlayerTeams, playerID, &MCMPPlayerTeam::PlayerID);
            team != PlayerTeams.end())
        {
            onHomeTeam = static_cast<uint32_t>(team->Team) == HomeTeamGroupID;
        }

        GlobalLog()->HandleLostPlayer(playerID, onHomeTeam ? 1 : 0);
    }

    if (IsServer && AllPlayersCheckedIn() && PrepareScenarioReceived)
    {
        HandleOwnMessages = true;
        SendStartScenario(PlayerCheckedIn, "");
        HandleOwnMessages = false;
    }
}

void MCMultiPlayer::LeaveSession()
{
    SessionManager->LeaveSession();
    InitStartupParameters();
    // Port-only (Redux HD): no report is owed the host left, nor an inquiry held for its players.
    OwedReport.reset();
    HeldInquiry.reset();
}

void MCMultiPlayer::ResetForNewGame()
{
    if (HomeTeamGroupID != 0)
    {
        SessionManager->RemovePlayerFromGroup(HomeTeamGroupID, 0);
    }

    HomeTeamGroupID = 0;
    EnemyTeamGroupID = 0;
    NumLocalMovers = 0;
    NumMovers = 0;
    NumTurrets = 0;
    TurretRoster.clear();
    HandleOwnMessages = false;
    HostLeft = false;
    HomeTeam = -1;
    PlayerCheckedIn.fill(0);
    PlayerMoverRoster = {};
    InLogistics = false;
    InMission = false;
    PrepareScenarioReceived = false;
    SessionLostHeld = false;
    ScenarioResult = 0;
    MoverRoster.fill({});
    PlayerTeams = {};
    NextMoverUpdateTime = 0.0f;
    MoverUpdateSequence = 0;
    NextTurretUpdateTime = 0.0f;
    TurretUpdateSequence = 0;
    NextWorldStateUpdateTime = 0.0f;
    WeaponHitChunks.clear();
    WorldStateChunks.clear();
}

void MCMultiPlayer::InitStartupParameters()
{
    AllPlayerGroupID = 0;
    InnerSphereGroupID = 0;
    ClanGroupID = 0;
    ServerID = 0;
    HomeTeamGroupID = 0;
    EnemyTeamGroupID = 0;
    HostID = 0;
    NumLocalMovers = 0;
    NumMovers = 0;
    NumTurrets = 0;
    TurretRoster.clear();
    HandleOwnMessages = false;
    HostLeft = false;
    IsHost = false;
    IsServer = false;
    CheckInId = -1;
    NumLanPlayers = 1;
    HomeTeam = -1;
    SessionName.clear();
    PlayerName.clear();
    // Port-only (Redux HD): the next room's map says its own needs and settings.
    RoomNeeds = {};
    RoomMap = {};
    PlayerCheckedIn.fill(0);
    PlayerMoverRoster = {};
    InLogistics = false;
    InMission = false;
    PrepareScenarioReceived = false;
    SessionLostHeld = false;
    ScenarioResult = 0;
    MoverRoster.fill({});
    PlayerTeams = {};
    NextMoverUpdateTime = 0.0f;
    MoverUpdateSequence = 0;
    NextTurretUpdateTime = 0.0f;
    TurretUpdateSequence = 0;
    NextWorldStateUpdateTime = 0.0f;
    WeaponHitChunks.clear();
    WorldStateChunks.clear();
}

void MCMultiPlayer::StartGuaranteedMessage(MCMPMessageType type)
{
    MCFIGuaranteedMessageHeader header;
    header.Header = GuaranteedHeader(type);
    PutMessage(header);
}

void MCMultiPlayer::StartPlainMessage(MCMPMessageType type)
{
    PutMessage(PlainHeader(type));
}

// ---- the lobby's status dialog -------------------------------------------------------------------------------------

void ShowPlayerLeft(std::string_view name)
{
    const std::string reason = LoadGameString(!LaunchedFromLobby ? 0x35f : 0x365, 0xfe);
    MCMenuDialog& dialog = *GlobalLog()->Message;
    dialog.SetText(std::format("{} {}", name, reason));
    dialog.SetTwoButton(false);
    dialog.Callback = CancelBool;
    dialog.Ok.Exec = nullptr;
    dialog.Ok.SetPictures("bh_okay.tga", "bg_okay.tga");
    dialog.Ok.Disabled = false;
    dialog.Timeout = 15000;
    dialog.Activate();
}

void ShowOkDialog(MCMenuDialog& dialog, std::string_view text, std::function<void()> exit)
{
    dialog.SetText(text);
    dialog.SetTwoButton(false);
    dialog.Callback = nullptr;
    dialog.Ok.Exec = std::move(exit);
    dialog.Ok.SetPictures("bh_okay.tga", "bg_okay.tga");
    dialog.Ok.Disabled = false;
    dialog.Activate();
}

void ShowWaitingDialog(std::string_view text)
{
    if (GlobalLog() == nullptr)
    {
        return;
    }

    // Port-only (SPEC-menus.md's stage 3): the remade dialog's wait, in the message's place; the message's Deactivate
    // ends it (MCMenuDialog::Deactivate).
    MCRmlDialogs::Waiting(text);
}

void ShowConnectStatus()
{
    ShowWaitingDialog(LoadGameString(0x354, 0xfe));
    UpdateDisplay(false, false, 0, false, 0);
}

void DestroyConnectStatusWindow()
{
    if (GlobalLog() == nullptr)
    {
        return;
    }

    MCMenuDialog& dialog = *GlobalLog()->Message;
    dialog.Deactivate(0);
    dialog.Ok.Shown = true;
    dialog.Cancel.Shown = true;
    dialog.SetTwoButton(true);
}

int32_t LoadMultiplayerGameSystem(MCFitIniFile& file)
{
    if (const int32_t result = file.SeekBlock("Multiplayer"); result != 0)
    {
        return result;
    }

    const MCFitResult<float> warp = file.Read<float>("WarpFactor");

    if (warp.has_value())
    {
        WarpFactor = *warp;
        return 0;
    }

    if (warp.error() == MCFitError::VariableNotFound)
    {
        WarpFactor = 0.0f;
    }

    return std::to_underlying(warp.error());
}
