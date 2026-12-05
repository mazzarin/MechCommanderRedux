#include "stdafx.h"
#include "MCTest.h"
#include "MCMenusPictures.h"
#include "MCScratchFolder.h"
#include "MCTestGuest.h"
#include "RemadeScreens.h"
#include "TestGame.h"
#include "ai/MCMoveSystem.h"
#include "ai/MCScenarioMap.h"
#include "ai/MCTacticalOrder.h"
#include "gui/MCGuiChatWindow.h"
#include "gui/MCGuiSystem.h"
#include "iface/MCCommandParser.h"
#include "iface/MCTacticalInterface.h"
#include "lib/MCFile.h"
#include "lib/MCPacketFile.h"
#include "linkup/MCFidpGroup.h"
#include "linkup/MCSessionManager.h"
#include "logistics/MCCampaignMenu.h"
#include "logistics/MCDeploy.h"
#include "logistics/MCMenuScreens.h"
#include "logistics/MCRoomScreen.h"
#include "main/MCGamePaths.h"
#include "main/MCLogMechList.h"
#include "main/MCLogistics.h"
#include "main/MCMissionGlobals.h"
#include "mission/MCMission.h"
#include "mission/MCResultsMenu.h"
#include "mission/MCScenario.h"
#include "network/MCMatchFeatures.h"
#include "network/MCMultiPlayer.h"
#include "object/MCBattleMech.h"
#include "object/MCForces.h"
#include "object/MCGameObject.h"
#include "object/MCMasterComponent.h"
#include "object/MCMechGameSystem.h"
#include "object/MCMechWarrior.h"
#include "object/MCMover.h"
#include "object/MCObjectQueue.h"
#include "object/MCObjectSystem.h"
#include "object/MCTurret.h"
#include "object/MCTurretType.h"
#include "object/MCWeaponShotInfo.h"
#include "platform/MCDisplay.h"
#include "platform/MCFrameLog.h"
#include "platform/MCInput.h"
#include <ctime>
#include <csignal>
#if defined(__APPLE__)
#include <execinfo.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <unistd.h>
#endif
#include "platform/MCFileSystem.h"
#include "terrain/MCTacticalMap.h"
#include "terrain/MCTerrain.h"
#include "vfx/MCVfx.h"

// A LAN match between two games, each a process of its own, on the loopback: the room, the load, a minute's battle, the
// results and the way back. The other tests of a match have one game, and a guest of the tests' own that plays none.

namespace
{
    /// <summary>The test's own options: the guest's role (the folder the two games share), another map than the default
    /// and another port (runs beside each other: the workspace's tools/fan-maps/match_test.py), and how many 'Mechs each
    /// player fields (a map whose own units outgun the default's two).</summary>
    constexpr std::string_view GuestFolderOption = "match-guest-folder";
    constexpr std::string_view MapOption = "match-map";
    constexpr std::string_view PortOption = "match-port";
    constexpr std::string_view MechsOption = "match-mechs";
    constexpr std::string_view DefaultMap = "ARENA";
    constexpr std::string_view DefaultPort = "29031";

    constexpr std::string_view HostName = "BOB";
    constexpr std::string_view GuestName = "ANN";
    constexpr std::string_view GameName = "Two games";

    /// <summary>The files the two games signal by: the host's room is open; its test has ended; where the guest's game has
    /// the units after the battle; its results' players by kills.</summary>
    constexpr std::string_view HostingSignal = "hosting";
    constexpr std::string_view HostEndedSignal = "host-ended";
    constexpr std::string_view GuestUnitsFile = "guest-units";
    constexpr std::string_view GuestPlacesFile = "guest-places";
    /// <summary>What the guest's game saw the map's computer units do (MCComputerWatch).</summary>
    constexpr std::string_view GuestComputerFile = "guest-computer";
    /// <summary>Whom the guest's game saw the turrets and the Renegades' guards fire at (MCRenegadesWatch).</summary>
    constexpr std::string_view GuestRenegadesFile = "guest-renegades";

    /// <summary>How long a game waits for the other, which boots and loads beside it on a loaded machine.</summary>
    constexpr std::chrono::seconds PeerWait{90};
    /// <summary>The battle's length, and its first part, the units only sent forward, in the match's seconds.</summary>
    constexpr float BattleSeconds = 60.0f;
    constexpr float AdvanceSeconds = 10.0f;
    /// <summary>An attack's fire range as a click gives it: each unit's own best (MCTacOrderAttackParams::Range).</summary>
    constexpr int32_t OptimalRange = -4;
    /// <summary>How long the units have to stand still once stopped, in the match's seconds: past what one game's match
    /// may be behind the other's.</summary>
    constexpr float StandingSeconds = 10.0f;
    /// <summary>How long the mission's script has to end the match once a side is gone, in the match's seconds.</summary>
    constexpr float ScriptEndSeconds = 30.0f;
    /// <summary>The shots that destroy a unit at the match's end: nearly the most a shot carries (255), and more of them
    /// than any 'Mech stands.</summary>
    constexpr float ShotDamage = 250.0f;
    constexpr int32_t MostShots = 8;
    /// <summary>
    /// How far apart the two games may have a map's computer unit that is still on the move when both look, in tiles:
    /// the guest sees the server's units a mover update late.
    /// </summary>
    constexpr float MovingApartTiles = 4.0f;
    /// <summary>The window --shots draws the briefing at.</summary>
    constexpr MCMenusPictures::MCWindowSize ShotWindow{1920, 1080};
    /// <summary>The 'Mechs each player buys and drops, unless --match-mechs says otherwise.</summary>
    constexpr size_t Mechs = 2;

    /// <summary>
    /// The number the option <paramref name="name"/> gives, from <paramref name="least"/> to <paramref name="most"/>; none
    /// when not given.
    /// </summary>
    std::optional<int32_t> NumberOption(std::string_view name, int32_t least, int32_t most)
    {
        const std::optional<std::string_view> given = MCTest::Option(name);

        if (!given.has_value())
        {
            return std::nullopt;
        }

        int32_t number = 0;
        const auto [end, error] = std::from_chars(given->data(), given->data() + given->size(), number);

        if (error != std::errc() || end != given->data() + given->size() || number < least || number > most)
        {
            FAIL(std::format("--{} takes {} to {}, not \"{}\"", name, least, most, *given));
        }

        return number;
    }

    /// <summary>The 'Mechs each player buys and drops: --match-mechs (1 to a drop zone's 4), else <see cref="Mechs"/>.</summary>
    size_t MechsFielded()
    {
        constexpr int32_t MostMechs = 4;
        return static_cast<size_t>(NumberOption(MechsOption, 1, MostMechs).value_or(static_cast<int32_t>(Mechs)));
    }

    /// <summary>The match's players: the host and the guest.</summary>
    constexpr size_t Players = 2;

    /// <summary>The match's seconds in one of the clock's, the same in both games, and the least time a frame takes.</summary>
    constexpr float MatchSpeed = 4.0f;
    constexpr std::chrono::milliseconds LeastFrame{16};

    /// <summary>A match's result with neither side the winner (MCMissionEnd).</summary>
    constexpr uint32_t BothSidesLost = 3;
    /// <summary>A match's result with the Clan (team 2, the guest's) the winner.</summary>
    constexpr uint32_t ClanWon = 2;

    /// <summary>
    /// Port-only (Redux HD): the Starbase's hold (SPEC-starbase-hold.md) played in place of the minute's battle, to the
    /// time limit this gives in the match's seconds, in place of the map's twenty minutes:
    /// <c>--match-map STARBASE --match-hold 480</c>.
    /// </summary>
    constexpr std::string_view HoldOption = "match-hold";
    /// <summary>The Starbase's own time limit (its mission's TimeLeft), in seconds.</summary>
    constexpr int32_t StarbaseLimit = 1200;

    /// <summary>
    /// Port-only (Redux HD): a match map's third side (SPEC-editor.md, "The third side") played on a map the test makes
    /// from the --match-map's (MCThirdSideMap; not game data): <c>--match-map STARBASE --match-third-side team1</c> its
    /// side alongside Team 1, <c>team2</c> alongside Team 2, <c>enemy</c> both teams' enemy, each under a name of its own.
    /// </summary>
    constexpr std::string_view ThirdSideOption = "match-third-side";

    /// <summary>Port-only (Redux HD): a third side as a match plays it: its run's word, its name, and its ally.</summary>
    struct MCThirdSideRun
    {
        std::string_view Word;
        std::string_view Name;
        /// <summary>The team it fights alongside (the mission's ThirdSideAlly): 0 Team 1's, 1 Team 2's; none, both's enemy.</summary>
        std::optional<int32_t> Ally;
    };

    /// <summary>Port-only (Redux HD): --match-third-side's runs.</summary>
    constexpr std::array<MCThirdSideRun, 3> ThirdSideRuns = {{
        {.Word = "enemy", .Name = "Pirates", .Ally = std::nullopt},
        {.Word = "team1", .Name = "Star League Guard", .Ally = 0},
        {.Word = "team2", .Name = "Mercenaries", .Ally = 1},
    }};

    /// <summary>Port-only (Redux HD): the room packet and mission the test makes, by name (in each game's user folder).</summary>
    constexpr std::string_view ThirdSideMapName = "THIRDSD";

    /// <summary>Port-only (Redux HD): the run --match-third-side asks for; none without it.</summary>
    std::optional<MCThirdSideRun> ThirdSideRun()
    {
        const std::optional<std::string_view> word = MCTest::Option(ThirdSideOption);

        if (!word.has_value())
        {
            return std::nullopt;
        }

        const auto run = std::ranges::find(ThirdSideRuns, *word, &MCThirdSideRun::Word);

        if (run == ThirdSideRuns.end())
        {
            FAIL(std::format("--{} takes enemy, team1 or team2, not \"{}\"", ThirdSideOption, *word));
        }

        return *run;
    }

    /// <summary>
    /// Port-only (Redux HD): <paramref name="text"/> with the value of its <c>st</c> key <paramref name="key"/> (the first
    /// line naming it) made <paramref name="value"/>.
    /// </summary>
    std::string WithFitText(std::string text, std::string_view key, std::string_view value)
    {
        const size_t line = text.find(std::format("st {}", key));
        REQUIRE(line != std::string::npos);
        const size_t open = text.find('"', line);
        const size_t close = open != std::string::npos ? text.find('"', open + 1) : std::string::npos;
        REQUIRE(close != std::string::npos);
        text.replace(open + 1, close - open - 1, value);
        return text;
    }

    /// <summary>Port-only (Redux HD): the value of <paramref name="text"/>'s <c>st</c> key <paramref name="key"/>.</summary>
    std::string FitText(std::string_view text, std::string_view key)
    {
        const size_t line = text.find(std::format("st {}", key));
        REQUIRE(line != std::string_view::npos);
        const size_t open = text.find('"', line);
        const size_t close = open != std::string_view::npos ? text.find('"', open + 1) : std::string_view::npos;
        REQUIRE(close != std::string_view::npos);
        return std::string(text.substr(open + 1, close - open - 1));
    }

    /// <summary>
    /// Port-only (Redux HD): a third side's map the test makes in this game's user folder from a map's own
    /// (<paramref name="from"/>, read as the game reads it): its mission with the [Teams] block naming the side and, alongside
    /// a team, its ally (the keys the map editor writes); its room packet naming that mission, needing AlliedSide too
    /// alongside a team. Each game of the match makes the same. Gone when the test ends.
    /// </summary>
    class MCThirdSideMap
    {
        /// <summary>A file the map makes in the user folder, gone with it (made or not: a failed making leaves none).</summary>
        struct MCMadeFile
        {
            std::string Path;

            ~MCMadeFile() { MCFileSystem::RemoveFile(Path); }
        };

    public:
        MCThirdSideMap(std::string_view from, const MCThirdSideRun& run)
            : _Room{GamePath(SavePath, ThirdSideMapName, ".mpk")}
            , _Mission{GamePath(MissionPath, ThirdSideMapName, ".fit")}
        {
            // The room packet's packets, the first naming the made mission and what the map needs.
            MCPacketFile room;
            REQUIRE_EQ(room.Open(GamePath(SavePath, from, ".mpk")), 0);
            std::vector<std::vector<uint8_t>> packets;

            for (int32_t packet = 0; packet < room.GetNumPackets(); ++packet)
            {
                REQUIRE_EQ(room.SeekPacket(packet), 0);
                std::vector<uint8_t>& bytes = packets.emplace_back(static_cast<size_t>(room.GetPacketSize()));
                REQUIRE_EQ(room.ReadPacket(packet, bytes), static_cast<int32_t>(bytes.size()));
            }

            room.Close();
            REQUIRE(!packets.empty());
            std::string text(packets.front().begin(), packets.front().end());
            const std::string mission = FitText(text, "MissionName");
            text = WithFitText(std::move(text), "MissionName", ThirdSideMapName);
            const std::string needs = FitText(text, MCMatchNeedsKey);
            text = WithFitText(std::move(text), MCMatchNeedsKey,
                               run.Ally.has_value() ? std::format("{} AlliedSide", needs) : needs);
            packets.front().assign(text.begin(), text.end());
            MCPacketFile made;
            REQUIRE_EQ(made.Create(_Room.Path), 0);
            made.Reserve(static_cast<int32_t>(packets.size()));

            for (size_t packet = 0; packet < packets.size(); ++packet)
            {
                made.WritePacket(static_cast<int32_t>(packet), packets[packet], MCPacketStorage::Raw);
            }

            REQUIRE_EQ(made.Finish(), 0);

            // The mission, its [Teams] block naming the side and its ally.
            MCFile source;
            REQUIRE_EQ(source.Open(GamePath(MissionPath, mission, ".fit")), 0);
            std::vector<uint8_t> bytes(source.GetLength());
            REQUIRE_EQ(source.Read(bytes), static_cast<int32_t>(bytes.size()));
            source.Close();
            std::string fit(bytes.begin(), bytes.end());
            const size_t teams = fit.find("[Teams]");
            REQUIRE(teams != std::string::npos);
            const size_t after = fit.find('\n', teams);
            REQUIRE(after != std::string::npos);
            std::string keys = std::format("st {} = \"{}\"\r\n", MCThirdSideKey, run.Name);

            if (run.Ally.has_value())
            {
                keys += std::format("st {} = \"{}\"\r\n", MCThirdSideAllyKey,
                                    MCThirdSideAllies[static_cast<size_t>(*run.Ally)]);
            }

            fit.insert(after + 1, keys);
            MCFile written;
            REQUIRE_EQ(written.Create(_Mission.Path), 0);
            REQUIRE_EQ(written.Write(std::span(reinterpret_cast<const uint8_t*>(fit.data()), fit.size())),
                       static_cast<int32_t>(fit.size()));
            written.Close();
            std::cout << std::format("  made {} from {}'s mission {}: the third side \"{}\"{}; needs \"{}\"\n",
                                     ThirdSideMapName, from, mission, run.Name,
                                     run.Ally.has_value() ? std::format(" alongside team {}", *run.Ally + 1) : "",
                                     FitText(text, MCMatchNeedsKey));
        }

        MCThirdSideMap(const MCThirdSideMap&) = delete;
        MCThirdSideMap& operator=(const MCThirdSideMap&) = delete;

    private:
        MCMadeFile _Room;
        MCMadeFile _Mission;
    };

    /// <summary>
    /// Port-only (Redux HD): the third side's map this game plays, made for --match-third-side from --match-map's (which
    /// it needs) and gone when <paramref name="made"/> is; none without the option.
    /// </summary>
    void MakeThirdSideMap(std::optional<MCThirdSideMap>& made)
    {
        if (const std::optional<MCThirdSideRun> run = ThirdSideRun(); run.has_value())
        {
            const std::optional<std::string_view> from = MCTest::Option(MapOption);
            REQUIRE(from.has_value());
            made.emplace(*from, *run);
        }
    }

    /// <summary>
    /// The landing pad's air control tower, where the Starbase's script finds it (getTerrainObjectPartId(41,141)), and the
    /// pad's middle, which its garrison guards and the alarm and the waves walk to, in world units.
    /// </summary>
    constexpr float TowerX = -2368.0f;
    constexpr float TowerY = 6720.0f;
    constexpr float PadX = -1858.0f;
    constexpr float PadY = 6259.0f;
    /// <summary>The teams' sides: the host's (team 1, the Inner Sphere) and the guest's (team 2, the Clan).</summary>
    constexpr int32_t HostSide = 1;
    constexpr int32_t GuestSide = -1;
    /// <summary>
    /// The brains (their MechWarriors' "Brain") of the Renegades' groups the hold is about: the pad's garrison, the
    /// patrols at the teams' landings (four groups, their brains' names so begun), the three groups the alarm sends to
    /// the pad, and the two waves.
    /// </summary>
    constexpr std::string_view GarrisonBrain = "sbpad";
    constexpr std::string_view PatrolBrain = "m0506patrol";
    constexpr std::array<std::string_view, 3> AlarmBrains = {"sbveh", "sbgate", "sbnorth"};
    constexpr std::string_view WaveBrain = "sbwave";
    /// <summary>The 'Mechs in each of the two waves.</summary>
    constexpr size_t WaveUnits = 4;
    /// <summary>The script's lines on the chat page: a team took the tower (its own, the other's); a wave comes.</summary>
    constexpr std::string_view OursLine = "Your team holds the tower.";
    constexpr std::string_view TheirsLine = "The enemy holds the tower.";
    constexpr std::string_view WaveLine = "Renegade reinforcements head for the tower.";
    /// <summary>
    /// How far from the tower a team's 'Mechs are set down to capture it: on the pad past its walled yard (about 90
    /// meters out on the line to the pad's middle), so a capture walks in through the yard's gap to end 30 meters from
    /// it. The spacing between units set down, and the step out from a spot that isn't open ground, in meters.
    /// </summary>
    constexpr float CapturersMeters = 100.0f;
    constexpr float AbreastMeters = 20.0f;
    constexpr float OpenStepMeters = 5.0f;
    /// <summary>
    /// A guard blocking a capture is set down at this share of the range a guard blocks within: in the tower's yard.
    /// </summary>
    constexpr float GuardShare = 0.5f;
    /// <summary>
    /// How long a capture order is watched being refused, in the match's seconds: a refusal is the order's own (as it's
    /// given), and the guard fires at the capturers meanwhile.
    /// </summary>
    constexpr float RefusedSeconds = 3.0f;
    /// <summary>
    /// The hold's signals: the host's word that the guest's 'Mechs stand by the tower, to order its capture (the first
    /// try a guard blocks, the second goes through), and the guest's that it has; the try's number follows.
    /// </summary>
    constexpr std::string_view HoldCaptureSignal = "hold-capture-";
    constexpr std::string_view HoldOrderedSignal = "hold-ordered-";
    constexpr int32_t BlockedTry = 1;
    constexpr int32_t ClearTry = 2;

    /// <summary>Whether <paramref name="mover"/> is one of the map's computer units (its commander no player's).</summary>
    bool IsComputerUnit(MCMover& mover)
    {
        return !MCForces::IsPlayerCommander(mover.GetCommanderId());
    }

    /// <summary>The match's computer units, in the roster's order.</summary>
    std::vector<std::shared_ptr<MCMover>> ComputerUnits()
    {
        std::vector<std::shared_ptr<MCMover>> units;

        for (int32_t i = 0; i < MultiPlayer()->NumMovers; ++i)
        {
            if (const std::shared_ptr<MCMover> mover = MultiPlayer()->RosterMover(i);
                mover != nullptr && IsComputerUnit(*mover))
            {
                units.push_back(mover);
            }
        }

        return units;
    }

    /// <summary>The sides a shot's shooter and target are counted by: the two teams', the Renegades', and anything else.</summary>
    constexpr std::array<int32_t, 3> ShotSides = {1, -1, MCRenegadesAlignment};
    constexpr size_t InnerSphereShots = 0;
    constexpr size_t ClanShots = 1;
    constexpr size_t RenegadeShots = 2;
    constexpr size_t OtherSide = ShotSides.size();
    constexpr size_t ShotSideCount = ShotSides.size() + 1;
    static_assert(ShotSides[InnerSphereShots] == 1 && ShotSides[ClanShots] == -1 &&
                  ShotSides[RenegadeShots] == MCRenegadesAlignment);

    /// <summary>The index in <see cref="ShotSides"/> of <paramref name="object"/>'s side; <see cref="OtherSide"/> for none.</summary>
    size_t ShotSideOf(const std::shared_ptr<MCGameObject>& object)
    {
        if (object == nullptr)
        {
            return OtherSide;
        }

        const auto side = std::ranges::find(ShotSides, object->GetAlignment());
        return side != ShotSides.end() ? static_cast<size_t>(std::distance(ShotSides.begin(), side)) : OtherSide;
    }

    /// <summary>
    /// Port-only (Redux HD): whom a game sees shot at, on a map with the Renegades (MCMatchFeature::Renegades), frame by
    /// frame from the battle's start: each turret's shots (its weapon's recycle started) by the turret's side and its
    /// target's, and the Renegades' guards' (their pilots' last targets), by their target's side.
    /// </summary>
    struct MCRenegadesWatch
    {
        bool Watching = false;
        std::map<int32_t, float> TurretReady;
        std::array<std::array<int32_t, ShotSideCount>, ShotSideCount> TurretShots{};
        std::array<int32_t, ShotSideCount> GuardShots{};

        void Begin()
        {
            // Port-only (Redux HD): a map's third side, whichever team it fights alongside.
            Watching = MCMatchHas(MCMatchFeature::Renegades);
            Look(false);
        }

        void Look(bool count)
        {
            if (!Watching)
            {
                return;
            }

            for (int32_t i = 0; i < MultiPlayer()->NumTurrets; ++i)
            {
                const std::shared_ptr<MCTurret> turret = MultiPlayer()->RosterTurret(i);

                if (turret == nullptr)
                {
                    continue;
                }

                float& seen = TurretReady[turret->PartId];

                if (count && turret->ReadyTime != seen)
                {
                    ++TurretShots[ShotSideOf(turret)][ShotSideOf(LockObject(turret->Target))];
                }

                seen = turret->ReadyTime;
            }
        }

        /// <summary>
        /// A guard of the map's third side (<paramref name="unit"/>: its commander's) fired: counted by its pilot's last
        /// target.
        /// </summary>
        void GuardFired(MCMover& unit)
        {
            if (Watching && unit.GetCommanderId() == MCForces::RenegadesCommander)
            {
                const std::shared_ptr<MCMechWarrior> pilot = unit.GetPilot();
                ++GuardShots[ShotSideOf(pilot != nullptr ? LockObject(pilot->LastTarget) : nullptr)];
            }
        }

        std::string Said() const
        {
            std::string said;

            for (const std::array<int32_t, ShotSideCount>& row : TurretShots)
            {
                for (const int32_t shots : row)
                {
                    said += std::format("{} ", shots);
                }
            }

            for (const int32_t shots : GuardShots)
            {
                said += std::format("{} ", shots);
            }

            return said;
        }

        std::string Described() const
        {
            const auto at = [](const std::array<int32_t, ShotSideCount>& row)
            {
                return std::format("{} at the Inner Sphere's, {} at the Clans', {} at the Renegades', {} at none",
                                   row[InnerSphereShots], row[ClanShots], row[RenegadeShots], row[OtherSide]);
            };

            return std::format("turrets of the Inner Sphere: {}; of the Clans: {}; of the Renegades: {}; the "
                               "Renegades' guards: {}",
                               at(TurretShots[InnerSphereShots]), at(TurretShots[ClanShots]),
                               at(TurretShots[RenegadeShots]), at(GuardShots));
        }
    };

    MCRenegadesWatch RenegadesWatch;

    /// <summary>
    /// Port-only (Redux HD): whether the match's map has the Renegades (MCMatchFeature::Renegades), its third side both
    /// teams' enemy.
    /// </summary>
    bool RenegadesMatch = false;

    /// <summary>Port-only (Redux HD): the name of the match's map's third side, as this game loaded it; none without one.</summary>
    std::optional<std::string> ThirdSideShown;

    /// <summary>
    /// Port-only (Redux HD): how long a turret holds its aim before a turret update surely carries it (two of a LAN
    /// match's 0.5 s apart, and more), in the match's seconds.
    /// </summary>
    constexpr float AimHeldSeconds = 2.0f;
    /// <summary>
    /// Port-only (Redux HD): the last of a battle's seconds whose shots and aims the host's game doesn't hold the guest's
    /// to seeing: the guest sees the server's a mover update late, and its clock runs apart from the host's.
    /// </summary>
    constexpr float UnseenSeconds = 5.0f;
    /// <summary>Port-only (Redux HD): a streak weapon's bit in its master component's flags.</summary>
    constexpr uint8_t StreakFlag = 1;

    /// <summary>
    /// What a game sees a map's computer units do, frame by frame from the battle's start: the ones that went more than a
    /// tile from where they started, and the shots they fired (a weapon's recycle started, by the server's own fire or,
    /// in a guest's game, the server's fire it replays; a streak's only as far as its ammo went down, for a streak
    /// without a lock starts its recycle and fires nothing, 1998's FireWeapon); by roster index, so a match with more units than 1998's
    /// messages number (MCMatchFeature::ManyUnits) shows those past its 24 apart, and one with more than ManyUnits'
    /// (MCMatchFeature::MoreUnits) those past 64: each one's shots, and the turrets' aims at them.
    /// </summary>
    struct MCComputerWatch
    {
        bool Watching = false;
        std::map<int32_t, MCVector3D> Start;
        std::map<std::pair<int32_t, int32_t>, float> Ready;
        std::set<int32_t> Moved;
        std::set<int32_t> Fired;
        int32_t Shots = 0;
        /// <summary>Port-only (Redux HD): each unit's shots' match seconds, by roster index.</summary>
        std::map<int32_t, std::vector<float>> ShotTimes;
        /// <summary>Port-only (Redux HD): the mover each roster turret aims at (its roster index, or -1), and since when.</summary>
        std::map<int32_t, std::pair<int32_t, float>> Aiming;
        /// <summary>Port-only (Redux HD): every turret's aim seen (turret, mover; roster indexes).</summary>
        std::set<std::pair<int32_t, int32_t>> Aims;
        /// <summary>Port-only (Redux HD): the aims held <see cref="AimHeldSeconds"/>, by when each such hold began.</summary>
        std::map<std::pair<int32_t, int32_t>, float> HeldAims;
        /// <summary>Port-only (Redux HD): the match seconds of its last look (the battle's end, if the Renegades end it).</summary>
        float LastLook = 0.0f;
        /// <summary>Port-only (Redux HD): each unit's ammo of each type at the last look (part id, ammo index).</summary>
        std::map<std::pair<int32_t, int32_t>, int32_t> Ammo;

        /// <summary>How many of <paramref name="units"/> (roster indexes) are past 1998's 24.</summary>
        static size_t Past1998(const std::set<int32_t>& units)
        {
            return static_cast<size_t>(
                std::ranges::count_if(units, [](int32_t index) { return index >= MCMultiPlayer::MaxMovers1998; }));
        }

        /// <summary>Port-only (Redux HD): how many of <paramref name="units"/> (roster indexes) are past ManyUnits' 64.</summary>
        static size_t PastMany(const std::set<int32_t>& units)
        {
            return static_cast<size_t>(
                std::ranges::count_if(units, [](int32_t index) { return index >= MCMultiPlayer::MaxManyMovers; }));
        }

        void Begin()
        {
            Watching = true;

            for (const std::shared_ptr<MCMover>& unit : ComputerUnits())
            {
                Start[unit->PartId] = unit->GetPosition();
            }

            Look(false);
        }

        /// <summary>A shot of <paramref name="unit"/>'s seen.</summary>
        void Shot(MCMover& unit)
        {
            ++Shots;
            Fired.insert(unit.NetRosterIndex);
            ShotTimes[unit.NetRosterIndex].push_back(Scenario()->RunningTime);
            RenegadesWatch.GuardFired(unit);
        }

        void Look(bool count)
        {
            for (const std::shared_ptr<MCMover>& unit : ComputerUnits())
            {
                if ((unit->GetPosition() - Start[unit->PartId]).Magnitude() > MCTerrain::MetersPerVertex)
                {
                    Moved.insert(unit->NetRosterIndex);
                }

                // Port-only (Redux HD): by ammo type, the rounds spent since the last look that no other weapon's shot
                // took, and its streaks' recycles started: a streak's shot spends a round, a streak without a lock none.
                std::map<int32_t, int32_t> spent;
                std::map<int32_t, int32_t> streaks;

                for (int32_t weapon = unit->NumOther; weapon < unit->NumOther + unit->NumWeapons; ++weapon)
                {
                    const MCInventoryItem& item = unit->Inventory[static_cast<size_t>(weapon)];
                    const MCMasterComponent& fired = MasterComponentList[item.MasterID];
                    // Weapons without ammo (energy) never run out (MCMover::GetWeaponShots).
                    const bool rounds = fired.MissileType != 0;

                    if (rounds && !spent.contains(item.AmmoIndex))
                    {
                        const int32_t now = unit->GetAmmoTypeTotal(item.AmmoIndex);
                        int32_t& was = Ammo.try_emplace({unit->PartId, item.AmmoIndex}, now).first->second;
                        spent[item.AmmoIndex] = was - now;
                        was = now;
                    }

                    float& seen = Ready[{unit->PartId, weapon}];

                    if (count && item.ReadyTime != seen)
                    {
                        if (rounds && (fired.WeaponFlags & StreakFlag) != 0)
                        {
                            ++streaks[item.AmmoIndex];
                        }
                        else
                        {
                            Shot(*unit);

                            if (rounds)
                            {
                                --spent[item.AmmoIndex];
                            }
                        }
                    }

                    seen = item.ReadyTime;
                }

                for (const auto& [ammo, started] : streaks)
                {
                    for (int32_t shot = 0; shot < std::min(started, spent[ammo]); ++shot)
                    {
                        Shot(*unit);
                    }
                }
            }

            LookAtTurrets();
        }

        /// <summary>Port-only (Redux HD): what each roster turret aims at now.</summary>
        void LookAtTurrets()
        {
            const float now = Scenario()->RunningTime;
            LastLook = now;

            for (int32_t i = 0; i < MultiPlayer()->NumTurrets; ++i)
            {
                const std::shared_ptr<MCTurret> turret = MultiPlayer()->RosterTurret(i);
                const auto target =
                    turret != nullptr ? std::dynamic_pointer_cast<MCMover>(LockObject(turret->Target)) : nullptr;
                const int32_t aim = target != nullptr ? target->NetRosterIndex : -1;
                const auto [aiming, first] = Aiming.try_emplace(i, aim, now);

                if (!first && aiming->second.first != aim)
                {
                    aiming->second = {aim, now};
                }

                if (aim >= 0)
                {
                    Aims.insert({i, aim});

                    if (now - aiming->second.second >= AimHeldSeconds)
                    {
                        HeldAims.try_emplace({i, aim}, aiming->second.second);
                    }
                }
            }
        }

        /// <summary>
        /// Its counts; then each unit's shots (how many units, then each one's roster index and shots); then the aims seen
        /// (how many, then each turret's and mover's roster indexes).
        /// </summary>
        std::string Said() const
        {
            std::string said = std::format("{} {} {} {} {}\n{}", Moved.size(), Fired.size(), Shots, Past1998(Moved),
                                           Past1998(Fired), ShotTimes.size());

            for (const auto& [index, times] : ShotTimes)
            {
                said += std::format(" {} {}", index, times.size());
            }

            said += std::format("\n{}", Aims.size());

            for (const auto& [turret, mover] : Aims)
            {
                said += std::format(" {} {}", turret, mover);
            }

            return said + "\n";
        }
    };

    MCComputerWatch Watch;
}

// SCRATCH probe (units past 64, from perf-2c's): the match's pace and each game's cost files.
extern std::array<uint64_t, 0x400> MCProbeSentBytes;
extern std::array<uint64_t, 0x400> MCProbeBuiltBytes;
extern std::array<uint64_t, 0x400> MCProbeSentMessages;
extern std::array<uint64_t, 0x400> MCProbeLargest;
extern std::array<uint64_t, 0x400> MCProbeCut;
namespace MCFrameLog
{
    std::map<std::string, double, std::less<>> ProbeTakeFrameMs();
}
extern int64_t MCProbeBrainRuns;

namespace
{
    /// <summary>SCRATCH: MC_PROBE_SPEED, the match's seconds in one of the clock's (the test's own otherwise).</summary>
    std::optional<float> ProbeSpeed()
    {
        static const std::optional<float> speed = []() -> std::optional<float>
        {
            const char* given = std::getenv("MC_PROBE_SPEED");
            return given != nullptr ? std::optional<float>(std::strtof(given, nullptr)) : std::nullopt;
        }();
        return speed;
    }

    /// <summary>SCRATCH: MC_PROBE_LEASTFRAME_US, the least a frame takes (the test's own otherwise).</summary>
    std::chrono::microseconds ProbeLeastFrame()
    {
        static const std::chrono::microseconds least = []
        {
            const char* given = std::getenv("MC_PROBE_LEASTFRAME_US");
            return given != nullptr ? std::chrono::microseconds(std::strtol(given, nullptr, 10))
                                    : std::chrono::duration_cast<std::chrono::microseconds>(LeastFrame);
        }();
        return least;
    }

    /// <summary>SCRATCH: the parts a frame's line carries, by the frame log's scope names (a prefix sums).</summary>
    constexpr std::array<std::string_view, 8> ProbeParts = {"logic.objects", "probe.brains", "logic.collisions",
                                                            "logic.paths",   "logic.sensors", "logic.network",
                                                            "logic.script",  "draw"};

    /// <summary>SCRATCH: each game's cost of the battle's frames (MC_PROBE_MATCHCOST=<file>).</summary>
    struct MCCostProbe
    {
        struct Frame
        {
            float Second;
            double WorkMs;
            double CpuMs;
            int32_t Shots;
            int64_t Brains;
            std::array<double, ProbeParts.size()> Parts;
        };

        bool On = false;
        std::vector<Frame> Frames;
        std::array<uint64_t, 0x400> Bytes{};
        std::array<uint64_t, 0x400> Built{};
        std::array<uint64_t, 0x400> Messages{};
        std::array<uint64_t, 0x400> Cut{};
        float StartTime = 0.0f;
        std::string File;

        static double ThreadCpuMs()
        {
#if defined(_WIN32)
            return 0.0; // SCRATCH: the Mac's probe only
#else
            timespec t{};
            clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
            return static_cast<double>(t.tv_sec) * 1e3 + static_cast<double>(t.tv_nsec) / 1e6;
#endif
        }

        void Begin()
        {
            const char* file = std::getenv("MC_PROBE_MATCHCOST");

            if (file == nullptr || MultiPlayer() == nullptr)
            {
                return;
            }

            On = true;
            File = std::string(file) + (MultiPlayer()->IsServer ? ".host" : ".guest");
            Frames.clear();
            Bytes = MCProbeSentBytes;
            Built = MCProbeBuiltBytes;
            Messages = MCProbeSentMessages;
            Cut = MCProbeCut;
            MCProbeLargest.fill(0);
            StartTime = Scenario()->RunningTime;
            MCFrameLog::Open(std::filesystem::path(File + ".framelog"));
            static_cast<void>(MCFrameLog::ProbeTakeFrameMs());
            MCProbeBrainRuns = 0;

            // MC_PROBE_NOVSYNC: the test window's presents never wait for the screen, so a frame takes its work alone.
            if (std::getenv("MC_PROBE_NOVSYNC") != nullptr && MCInput::Display() != nullptr)
            {
                MCInput::Display()->SetVSync(false);
            }
        }

        void Take(float second, double workMs, double cpuMs, int32_t shots)
        {
            Frame frame{second, workMs, cpuMs, shots, MCProbeBrainRuns, {}};

            // Each part by its own name (a parent's time, draw's, holds its children's).
            const std::map<std::string, double, std::less<>> parts = MCFrameLog::ProbeTakeFrameMs();

            for (size_t i = 0; i < ProbeParts.size(); ++i)
            {
                if (const auto part = parts.find(ProbeParts[i]); part != parts.end())
                {
                    frame.Parts[i] = part->second;
                }
            }

            MCProbeBrainRuns = 0;
            Frames.push_back(frame);
        }

        void End(const std::set<int32_t>& moved, const std::set<int32_t>& fired, size_t watched, bool over)
        {
            if (!On)
            {
                return;
            }

            On = false;
            MCFrameLog::Close();
            {
                std::ofstream frames(File + ".frames");

                for (const Frame& frame : Frames)
                {
                    frames << std::format("{:.3f} {:.3f} {:.3f} {} {}", frame.Second, frame.WorkMs, frame.CpuMs,
                                          frame.Shots, frame.Brains);

                    for (const double ms : frame.Parts)
                    {
                        frames << std::format(" {:.3f}", ms);
                    }

                    frames << "\n";
                }
            }

            std::ofstream out(File);
            const double seconds = Scenario()->RunningTime - StartTime;
            int32_t inPlay = 0;
            int32_t computer = 0;

            for (int32_t i = 0; i < MultiPlayer()->NumMovers; ++i)
            {
                if (const std::shared_ptr<MCMover> mover = MultiPlayer()->RosterMover(i))
                {
                    inPlay += mover->GetExists() != 0 ? 1 : 0;
                    computer += IsComputerUnit(*mover) ? 1 : 0;
                }
            }

            // The copies added to the Starbase (roster 40 on, before its two waves' 8, which the variants put last): how
            // many moved and fired.
            constexpr int32_t FirstAdded = 40;
            constexpr int32_t Waves = 8;
            const int32_t endAdded = MultiPlayer()->NumMovers - Waves;
            const auto past = [endAdded](const std::set<int32_t>& units)
            {
                return std::ranges::count_if(units, [endAdded](int32_t index)
                                             { return index >= FirstAdded && index < endAdded; });
            };
            out << std::format("units {} computer {} in_play {} watched {} moved {} fired {} added_moved {} added_fired {} "
                               "frames {} match_seconds {:.1f} speed {} least_us {} over {}\n",
                               MultiPlayer()->NumMovers, computer, inPlay, watched, moved.size(), fired.size(),
                               past(moved), past(fired), Frames.size(), seconds, ProbeSpeed().value_or(MatchSpeed),
                               ProbeLeastFrame().count(), over ? 1 : 0);
            uint64_t allBytes = 0;
            uint64_t allMessages = 0;

            for (size_t type = 0; type < Bytes.size(); ++type)
            {
                const uint64_t bytes = MCProbeSentBytes[type] - Bytes[type];
                const uint64_t built = MCProbeBuiltBytes[type] - Built[type];
                const uint64_t messages = MCProbeSentMessages[type] - Messages[type];
                const uint64_t cut = MCProbeCut[type] - Cut[type];
                allBytes += bytes;
                allMessages += messages;

                if (messages != 0)
                {
                    out << std::format("type {} messages {} bytes {} built {} largest {} cut {} per_match_second {:.0f}\n",
                                       type, messages, bytes, built, MCProbeLargest[type], cut,
                                       static_cast<double>(bytes) / seconds);
                }
            }

            out << std::format("all messages {} bytes {} per_match_second {:.0f}\n", allMessages, allBytes,
                               static_cast<double>(allBytes) / seconds);
        }
    };

    MCCostProbe Probe;

#if defined(__APPLE__)
    /// <summary>SCRATCH: where a crash's report also goes (the cost file's path, ".crash.", the pid), made at start.</summary>
    std::array<char, 1024> ProbeCrashPath{};

    /// <summary>
    /// SCRATCH: a crash's faulting address, pc and lr (the frame the backtrace skips) and its frames, with the image's slide
    /// for atos; to stderr (the guest's reaches the host's log only when the host's test ends) and to ProbeCrashPath.
    /// </summary>
    void ProbeCrash(int signal, siginfo_t* info, void* context)
    {
        const auto* machine = static_cast<ucontext_t*>(context)->uc_mcontext;
        std::array<char, 320> line{};
        const int length = std::snprintf(
            line.data(), line.size(), "PROBE CRASH signal %d addr %p pc 0x%llx lr 0x%llx fp 0x%llx slide 0x%lx\n", signal,
            info->si_addr, static_cast<unsigned long long>(arm_thread_state64_get_pc(machine->__ss)),
            static_cast<unsigned long long>(arm_thread_state64_get_lr(machine->__ss)),
            static_cast<unsigned long long>(arm_thread_state64_get_fp(machine->__ss)),
            static_cast<long>(_dyld_get_image_vmaddr_slide(0)));
        std::array<void*, 64> frames{};
        const int count = backtrace(frames.data(), static_cast<int>(frames.size()));
        const int file = ProbeCrashPath[0] != 0 ? open(ProbeCrashPath.data(), O_WRONLY | O_CREAT | O_TRUNC, 0644) : -1;

        for (const int fd : {2, file})
        {
            if (fd >= 0)
            {
                static_cast<void>(write(fd, line.data(), static_cast<size_t>(length)));
                backtrace_symbols_fd(frames.data(), count, fd);
            }
        }

        _exit(128 + signal);
    }

    const bool ProbeCrashInstalled = []
    {
        if (const char* cost = std::getenv("MC_PROBE_MATCHCOST"); cost != nullptr)
        {
            std::snprintf(ProbeCrashPath.data(), ProbeCrashPath.size(), "%s.crash.%d", cost, static_cast<int>(getpid()));
        }

        // Its own stack, so an overflow's crash is reported too.
        static std::array<char, 1 << 16> stack{};
        stack_t alternate{};
        alternate.ss_sp = stack.data();
        alternate.ss_size = stack.size();
        sigaltstack(&alternate, nullptr);
        struct sigaction action{};
        action.sa_sigaction = ProbeCrash;
        action.sa_flags = SA_SIGINFO | SA_ONSTACK;
        sigaction(SIGSEGV, &action, nullptr);
        sigaction(SIGBUS, &action, nullptr);
        return true;
    }();
#endif

    /// <summary>
    /// Runs a frame as long as the clock's time since the last (at <see cref="MatchSpeed"/>), so that both games' matches
    /// go on together: the tests' frames are a fixed length, however fast each game runs them.
    /// </summary>
    void PlayFrame()
    {
        static std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
        std::this_thread::sleep_until(last + ProbeLeastFrame());
        const auto now = std::chrono::steady_clock::now();
        const float seconds = std::chrono::duration<float>(now - last).count() * ProbeSpeed().value_or(MatchSpeed);
        last = now;
        const double cpuBefore = MCCostProbe::ThreadCpuMs();
        const auto wallBefore = std::chrono::steady_clock::now();
        MCTestGame::RunFrame(std::min(seconds, MCScenario::MaxFrameLength));
        const double workMs =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - wallBefore).count();
        const double cpuMs = MCCostProbe::ThreadCpuMs() - cpuBefore;

        if (Watch.Watching && MultiPlayer() != nullptr && MultiPlayer()->InMission && Scenario() != nullptr)
        {
            Watch.Look(true);
            RenegadesWatch.Look(true);
        }

        if (const std::shared_ptr<MCScenario> scenario = Scenario(); Probe.On && scenario != nullptr)
        {
            int32_t shots = Watch.Shots;

            for (const auto& row : RenegadesWatch.TurretShots)
            {
                for (const int32_t count : row)
                {
                    shots += count;
                }
            }

            Probe.Take(scenario->RunningTime, workMs, cpuMs, shots);
            MCFrameLog::NextFrame();
        }
    }

    /// <summary>The guest's: the host's word that its test has ended (none in the host's own game).</summary>
    std::filesystem::path HostEnded;

    /// <summary>
    /// Plays until <paramref name="done"/>, for <see cref="PeerWait"/> at most, and no longer than the host's test: whether
    /// it did.
    /// </summary>
    bool PlayUntil(const std::function<bool()>& done)
    {
        const auto deadline = std::chrono::steady_clock::now() +
                              PeerWait * static_cast<int>(std::ceil(MatchSpeed / ProbeSpeed().value_or(MatchSpeed)));

        while (!done())
        {
            if (std::chrono::steady_clock::now() >= deadline ||
                (!HostEnded.empty() && std::filesystem::exists(HostEnded)))
            {
                return false;
            }

            PlayFrame();
        }

        return true;
    }

    /// <summary>
    /// Plays until <paramref name="done"/>, ending the test when that doesn't come, saying <paramref name="what"/> was
    /// waited for and what the game's dialog says.
    /// </summary>
    void PlayTo(std::string_view what, const std::function<bool()>& done)
    {
        if (!PlayUntil(done))
        {
            FAIL(std::format("waited for {}; the dialog says \"{}\"", what, MCTestGuest::DialogText()));
        }
    }

    /// <summary>Whether the match is over in this game.</summary>
    bool Over()
    {
        return Mission()->State == MCMissionState::Results;
    }

    /// <summary>Where a game has a unit of the match.</summary>
    struct MCUnit
    {
        int32_t PartId = 0;
        MCVector3D At;
    };

    /// <summary>The match's units (the roster both games keep in the same order) where this game has them.</summary>
    std::vector<MCUnit> Units()
    {
        std::vector<MCUnit> units;

        for (int32_t i = 0; i < MultiPlayer()->NumMovers; ++i)
        {
            if (const std::shared_ptr<MCMover> mover = MultiPlayer()->RosterMover(i); mover != nullptr)
            {
                units.push_back({.PartId = mover->PartId, .At = mover->GetPosition()});
            }
        }

        return units;
    }

    /// <summary>
    /// The match's movers that are this game's player's (<paramref name="mine"/>), or the other player's (not the map's
    /// computer units).
    /// </summary>
    std::vector<std::shared_ptr<MCMover>> Side(bool mine)
    {
        std::vector<std::shared_ptr<MCMover>> side;

        for (int32_t i = 0; i < MultiPlayer()->NumMovers; ++i)
        {
            if (const std::shared_ptr<MCMover> mover = MultiPlayer()->RosterMover(i);
                mover != nullptr && !IsComputerUnit(*mover) &&
                (mover->GetCommanderId() == MultiPlayer()->CheckInId) == mine)
            {
                side.push_back(mover);
            }
        }

        return side;
    }

    /// <summary>Port-only (Redux HD): this game's player's name, the owner line of its units.</summary>
    std::string_view PlayerName()
    {
        return MultiPlayer()->IsServer != 0 ? HostName : GuestName;
    }

    /// <summary>
    /// Port-only (Redux HD): the match map's third side as this game loaded it (SPEC-editor.md, "The third side"), against
    /// --match-third-side's (the map's own Renegades without it): its name and ally; its units under its commander, on its
    /// team (their own, or their ally's) and side, off the teams' rosters (a team's end is its players'), the cursor's
    /// owner line naming it (this player's units, the player); its turrets (the script's side 3) on its side. Where the
    /// map has none, nothing of it.
    /// </summary>
    void CheckThirdSideLoaded()
    {
        CHECK_EQ(MCOwnerLineName(*Side(true).front()), PlayerName());

        if (!MCMatchHas(MCMatchFeature::Renegades))
        {
            ThirdSideShown.reset();
            CHECK(RenegadesTeam() == nullptr);
            return;
        }

        const std::optional<MCThirdSideRun> run = ThirdSideRun();
        const MCThirdSide& side = Forces().ThirdSide;
        ThirdSideShown = side.Name;
        CHECK_EQ(side.Name, run.has_value() ? run->Name : MCRenegadesName);
        CHECK(side.Ally == (run.has_value() ? run->Ally : std::optional<int32_t>()));
        CHECK_EQ(RenegadesTeam() != nullptr, !side.Ally.has_value());
        const std::shared_ptr<MCTeam> team = ThirdSideTeam();
        REQUIRE(team != nullptr);
        size_t units = 0;

        for (const std::shared_ptr<MCMover>& unit : ComputerUnits())
        {
            if (unit->GetCommanderId() != MCForces::RenegadesCommander)
            {
                continue;
            }

            MCTest::Scope scope(std::format("the third side's unit {}", unit->PartId));
            ++units;
            CHECK(unit->GetTeam() == team);
            CHECK_EQ(unit->GetAlignment(), side.Alignment());
            CHECK(!std::ranges::contains(InnerSphereTeam()->GetRoster(), unit));
            CHECK(!std::ranges::contains(ClanTeam()->GetRoster(), unit));
            CHECK_EQ(MCOwnerLineName(*unit), side.Name);
        }

        size_t turrets = 0;
        size_t renegadeTurrets = 0;
        size_t sideTurrets = 0;

        for (int32_t i = 0; i < MultiPlayer()->NumTurrets; ++i)
        {
            if (const std::shared_ptr<MCTurret> turret = MultiPlayer()->RosterTurret(i); turret != nullptr)
            {
                ++turrets;
                renegadeTurrets += turret->GetAlignment() == MCRenegadesAlignment ? 1 : 0;
                sideTurrets += turret->GetAlignment() == side.Alignment() ? 1 : 0;
            }
        }

        std::cout << std::format(
            "  the third side \"{}\"{}: {} units on side {}; of {} turrets, {} on side 3 and {} on "
            "its side\n",
            side.Name, side.Ally.has_value() ? std::format(" alongside team {}", *side.Ally + 1) : "", units,
            side.Alignment(), turrets, renegadeTurrets, sideTurrets);
        CHECK(units > 0);
        // The script's side 3 is its side.
        CHECK(sideTurrets > 0);
        CHECK_EQ(renegadeTurrets > 0, !side.Ally.has_value());
    }

    /// <summary>Port-only (Redux HD): whether <paramref name="object"/> is the map's third side's: its unit, or on side 3.</summary>
    bool OnThirdSide(MCGameObject& object)
    {
        auto* unit = dynamic_cast<MCMover*>(&object);
        return object.GetAlignment() == MCRenegadesAlignment ||
               (unit != nullptr && unit->GetCommanderId() == MCForces::RenegadesCommander);
    }

    /// <summary>
    /// Port-only (Redux HD): the minimap as this game draws it now (MCTacticalMap::DrawObjects onto canvases of the map's
    /// pane, as the frame draws it on the MFD), <paramref name="when"/>. The dots, drawn without the sensor rings (a
    /// home sensor's ring may cross a contact's dot, as in 1998): the third side's units' in its ally colour where they
    /// fight alongside this player's team, and otherwise unseen, an unidentified contact's yellow or its enemy colour;
    /// nobody else's in either, nor the third side's in the other. Units within a few pixels of another side's dot are
    /// left out (the last drawn covers the rest). With the rings: alongside this player's team, the third side's rings
    /// in its colour too; as contacts, none in it while none is identified. On a map without a third side, nothing in
    /// either. With --shots, the window as the player sees it then, and both canvases.
    /// </summary>
    void CheckThirdSideDots(std::string_view when)
    {
        // An unidentified contact's yellow (MCTacticalMap::DrawObjects).
        constexpr uint8_t UnidentifiedColor = 10;
        // How near another dot (pixels, either way) a unit's may be covered.
        constexpr int32_t CoveredWithin = 3;
        // --shots keeps the window as the player sees it, its frame run first, so the canvases show what it shows.
        const std::optional<std::filesystem::path> shot = MCMenusPictures::ShotPath(std::format(
            "match {} minimap {} {}", PlayerName(), MCTest::Option(ThirdSideOption).value_or("renegades"), when));

        if (shot.has_value())
        {
            CHECK(MCTestGame::SaveWholeWindow(*shot));
        }

        MCTacticalMap& map = *TacticalMap();
        const MCPane kept = map.MapPane;
        const bool ranges = map.ShowRanges;
        const auto drawnWith = [&map, &kept](bool rings)
        {
            const std::shared_ptr<MCWindow> canvas = MCWindow::Make(kept.X1 + 1, kept.Y1 + 1);
            const bool shown = map.ShowRanges;
            map.ShowRanges = rings;
            map.MapPane = MCPane{canvas, kept.X0, kept.Y0, kept.X1, kept.Y1};
            map.DrawObjects();
            map.MapPane = kept;
            map.ShowRanges = shown;
            return canvas;
        };

        const std::shared_ptr<MCWindow> drawn = drawnWith(ranges);
        const std::shared_ptr<MCWindow> dotsOnly = drawnWith(false);
        const auto colored = [](const MCWindow& canvas, uint8_t color)
        { return static_cast<size_t>(std::ranges::count(canvas.Bytes(), color)); };
        const auto pixelOf = [&map](MCGameObject& object)
        {
            MCVector3D at(object.GetPosition().X, object.GetPosition().Y, 0.0f);
            map.WorldToTacMap(at, true);
            return std::pair(static_cast<int32_t>(std::floor(at.X)), static_cast<int32_t>(std::floor(at.Y)));
        };

        const auto inPane = [&kept](std::pair<int32_t, int32_t> pixel)
        {
            return pixel.first >= kept.X0 && pixel.first <= kept.X1 && pixel.second >= kept.Y0 &&
                   pixel.second <= kept.Y1;
        };

        const auto dotAt = [&dotsOnly](std::pair<int32_t, int32_t> pixel)
        {
            return dotsOnly->Bytes()[static_cast<size_t>(pixel.second) * static_cast<size_t>(dotsOnly->XMax + 1) +
                                     static_cast<size_t>(pixel.first)];
        };

        if (!ThirdSideShown.has_value())
        {
            CHECK_EQ(colored(*drawn, MCTacticalMap::ThirdSideAllyColor), 0u);
            CHECK_EQ(colored(*drawn, MCTacticalMap::ThirdSideEnemyColor), 0u);
            return;
        }

        // Every dot that may be drawn: the units standing, in play, and the turrets this player's team has in sight.
        std::vector<std::shared_ptr<MCBigGameObject>> contacts = HomeTeam()->GetSensorContacts();
        std::ranges::copy(HomeTeam()->GetLosContacts(), std::back_inserter(contacts));
        std::vector<std::pair<std::shared_ptr<MCGameObject>, std::pair<int32_t, int32_t>>> dots;
        std::vector<std::shared_ptr<MCMover>> units = Side(true);
        std::ranges::copy(Side(false), std::back_inserter(units));
        std::ranges::copy(ComputerUnits(), std::back_inserter(units));

        for (const std::shared_ptr<MCMover>& unit : units)
        {
            if (unit->IsDisabled() == 0 && unit->GetExists() != 0 && unit->GetAwake() != 0)
            {
                dots.emplace_back(unit, pixelOf(*unit));
            }
        }

        for (const std::shared_ptr<MCBigGameObject>& contact : contacts)
        {
            if (const auto turret = std::dynamic_pointer_cast<MCTurret>(contact); turret != nullptr)
            {
                dots.emplace_back(turret, pixelOf(*turret));
            }
        }

        const bool alongside = ThirdSideTeam() == HomeTeam();
        // Cyan where it fights alongside this player's team, orange where it fights it; never the other.
        const uint8_t expected = alongside ? MCTacticalMap::ThirdSideAllyColor : MCTacticalMap::ThirdSideEnemyColor;
        const uint8_t other = alongside ? MCTacticalMap::ThirdSideEnemyColor : MCTacticalMap::ThirdSideAllyColor;
        size_t thirdSide = 0;
        size_t seen = 0;

        for (const auto& [object, pixel] : dots)
        {
            const auto unit = std::dynamic_pointer_cast<MCMover>(object);

            if (unit == nullptr || !inPane(pixel) ||
                std::ranges::any_of(dots,
                                    [&object, &pixel](const auto& other)
                                    {
                                        return OnThirdSide(*other.first) != OnThirdSide(*object) &&
                                               std::abs(other.second.first - pixel.first) <= CoveredWithin &&
                                               std::abs(other.second.second - pixel.second) <= CoveredWithin;
                                    }))
            {
                continue;
            }

            MCTest::Scope scope(
                std::format("{}: unit {}'s dot at {},{}", when, unit->PartId, pixel.first, pixel.second));
            const uint8_t color = dotAt(pixel);

            if (!OnThirdSide(*unit))
            {
                CHECK((color != MCTacticalMap::ThirdSideAllyColor && color != MCTacticalMap::ThirdSideEnemyColor));
                continue;
            }

            ++thirdSide;
            seen += color == expected ? 1 : 0;

            if (alongside)
            {
                CHECK_EQ(color, expected);
            }
            else
            {
                CHECK((color == 0 || color == UnidentifiedColor || color == expected));
            }
        }

        std::cout << std::format(
            "  {}'s minimap {}: {} of the third side's {} dots apart in its colour ({}); {} pixels "
            "in it, {} with the rings\n",
            PlayerName(), when, seen, thirdSide, alongside ? "alongside" : "as contacts", colored(*dotsOnly, expected),
            colored(*drawn, expected));
        CHECK_EQ(colored(*drawn, other), 0u);

        if (alongside)
        {
            CHECK(thirdSide > 0);
            CHECK(!ranges || colored(*drawn, expected) > colored(*dotsOnly, expected));
        }
        else if (colored(*dotsOnly, expected) == 0)
        {
            // None identified: their rings say nothing of whose they are either.
            CHECK_EQ(colored(*drawn, expected), 0u);
        }

        // --shots: both canvases (their palette indices, a byte a pixel at the window's own coordinates), which tell a
        // dot from a ring for a picture of the colours before the third side had its own.
        if (shot.has_value())
        {
            for (const auto& [canvas, kind] : {std::pair(drawn, "drawn"), std::pair(dotsOnly, "dots")})
            {
                std::filesystem::path bytes = *shot;
                bytes.replace_extension(std::format("{} {}x{}.bin", kind, canvas->XMax + 1, canvas->YMax + 1));
                std::ofstream(bytes, std::ios::binary)
                    .write(reinterpret_cast<const char*>(canvas->Bytes().data()),
                           static_cast<std::streamsize>(canvas->Bytes().size()));
            }
        }
    }

    /// <summary>
    /// From the room's BEGIN PLANNING to the battle, as each player goes: the 'Mechs and MechWarriors bought, the drop
    /// filled, BEGIN MISSION, the load, and the match started by the host once both are in.
    /// </summary>
    void IntoTheBattle()
    {
        PlayTo("the match's briefing", [] { return MCCampaignMenu::Shown(); });
        MCCampaignScreen& screen = MCRemadeTest::CampaignScreen(MCCampaignScreen::MCTab::Briefing);

        // A map may bring each side's force, already in the drop.
        if (!MCDeploy::CanBegin())
        {
            MCRemadeTest::FieldMechs(screen, MechsFielded());
        }

        screen.ChooseTab(MCCampaignScreen::MCTab::Briefing);
        PlayFrame();

        // --shots keeps the briefing each game shows before the drop.
        if (MCTest::Option("shots").has_value())
        {
            static_cast<void>(MCMenusPictures::MenusDrawnAt(
                ShotWindow, std::format("match {} briefing", HostEnded.empty() ? HostName : GuestName)));
        }

        for (const std::shared_ptr<MCLogPart>& unit : MCDeploy::ReadyUnits())
        {
            CHECK(MCDeploy::Lift(*unit) == MCDeploy::MCRefusal::None);
            CHECK(MCDeploy::Send(*unit, std::nullopt) == MCDeploy::MCRefusal::None);
        }

        PlayFrame();
        REQUIRE(MCDeploy::CanBegin());
        screen.PressBegin();
        PlayTo("the battle",
               [] { return MultiPlayer()->InMission && Scenario() != nullptr && !Scenario()->StartingUp && Turn > 1; });
        CHECK(MCTestGuest::DialogText().empty());
        // Port-only (Redux HD): a map's third side, where it has one.
        CheckThirdSideLoaded();
        CheckThirdSideDots("at the start");
    }

    /// <summary><paramref name="order"/> given to this player's units, as a click or a key in the battle gives it.</summary>
    void OrderMine(const MCTacticalOrder& order)
    {
        MCCommandParser& parser = *TacticalInterface()->CommandParser;
        parser.ClearSubjects();

        for (const std::shared_ptr<MCMover>& mover : Side(true))
        {
            REQUIRE(parser.AddSubject(mover->PartId));
        }

        REQUIRE(parser.SendTacOrder(order, false));
    }

    /// <summary>Plays until <paramref name="seconds"/> of the match are over, or the match is.</summary>
    void PlayToSecond(float seconds)
    {
        PlayTo(std::format("the match's second {}", seconds),
               [seconds] { return Over() || Scenario()->RunningTime >= seconds; });
    }

    /// <summary>The map's computer unit against <paramref name="unit"/>'s team nearest it, standing; null for none.</summary>
    std::shared_ptr<MCMover> NearestComputerEnemy(MCMover& unit)
    {
        const MCVector3D from = unit.GetPosition();
        std::shared_ptr<MCMover> nearest;

        for (const std::shared_ptr<MCMover>& other : ComputerUnits())
        {
            if (other->GetTeam() != unit.GetTeam() && other->IsDisabled() == 0 &&
                (nearest == nullptr ||
                 (other->GetPosition() - from).Magnitude() < (nearest->GetPosition() - from).Magnitude()))
            {
                nearest = other;
            }
        }

        return nearest;
    }

    /// <summary>
    /// The unit this game's player attacks: the nearest of the map's computer units against it, where the map has some
    /// (they fight back), or else the other player's first.
    /// </summary>
    std::shared_ptr<MCMover> Enemy()
    {
        const std::shared_ptr<MCMover> nearest = NearestComputerEnemy(*Side(true).front());
        return nearest != nullptr ? nearest : Side(false).front();
    }

    /// <summary>Port-only (Redux HD): how many of the map's third side's guards stand (not disabled), whoever's side.</summary>
    int32_t RenegadesStanding()
    {
        return static_cast<int32_t>(std::ranges::count_if(
            ComputerUnits(), [](const std::shared_ptr<MCMover>& unit)
            { return unit->GetCommanderId() == MCForces::RenegadesCommander && unit->IsDisabled() == 0; }));
    }

    /// <summary>
    /// Port-only (Redux HD): the Renegades' captureable buildings (a script puts them on the Renegades' side,
    /// captureable): the one nearest <paramref name="near"/>, and how many there are.
    /// </summary>
    std::pair<std::shared_ptr<MCGameObject>, size_t> NearestRenegadesCaptureable(const MCVector3D& near)
    {
        std::set<int32_t> parts;
        static_cast<void>(ObjectList()->FindIf(
            [&parts](MCBaseObject& object)
            {
                auto* building = dynamic_cast<MCGameObject*>(&object);

                if (building != nullptr &&
                    (building->ObjectClass == MCObjectClass::Building ||
                     building->ObjectClass == MCObjectClass::TreeBuilding) &&
                    building->GetAlignment() == MCRenegadesAlignment && building->IsCaptureable() != 0)
                {
                    parts.insert(building->PartId);
                }

                return false;
            }));
        REQUIRE(!parts.empty());
        std::shared_ptr<MCGameObject> nearest;

        for (const int32_t part : parts)
        {
            const auto control = std::dynamic_pointer_cast<MCGameObject>(ObjectList()->FindObjectFromPart(part));

            if (control != nullptr && (nearest == nullptr || (control->GetPosition() - near).Magnitude() <
                                                                 (nearest->GetPosition() - near).Magnitude()))
            {
                nearest = control;
            }
        }

        return {nearest, parts.size()};
    }

    /// <summary>
    /// Port-only (Redux HD): the server captures for this game's player the Renegades' turret control nearest
    /// <paramref name="near"/> (<paramref name="what"/>), as a capture order ends (MCTacticalOrder: the building captured,
    /// on the capturer's side and commander). The map's script then turns that control's turrets to the side, in every
    /// game.
    /// </summary>
    void CaptureControlNear(const MCVector3D& near, std::string_view what)
    {
        const auto [nearest, count] = NearestRenegadesCaptureable(near);
        REQUIRE(nearest != nullptr);
        const std::shared_ptr<MCMover> mine = Side(true).front();
        nearest->SetCaptured();
        nearest->SetAlignment(mine->GetAlignment());
        nearest->SetCommanderId(mine->GetCommanderId());
        std::cout << std::format("  captured the Renegades' turret control {} (of {}) for side {}, {:.0f} from {}\n",
                                 nearest->PartId, count, mine->GetAlignment(),
                                 (nearest->GetPosition() - near).Magnitude(), what);
    }

    /// <summary>
    /// Port-only (Redux HD): the Renegades' standing turret nearest <paramref name="unit"/>, where a side walking at their
    /// base first comes under fire; null for none.
    /// </summary>
    std::shared_ptr<MCTurret> NearestRenegadesTurret(MCMover& unit)
    {
        const MCVector3D from = unit.GetPosition();
        std::shared_ptr<MCTurret> nearest;

        for (int32_t i = 0; i < MultiPlayer()->NumTurrets; ++i)
        {
            const std::shared_ptr<MCTurret> turret = MultiPlayer()->RosterTurret(i);

            if (turret != nullptr && !turret->Destroyed && turret->GetAlignment() == MCRenegadesAlignment &&
                (nearest == nullptr ||
                 (turret->GetPosition() - from).Magnitude() < (nearest->GetPosition() - from).Magnitude()))
            {
                nearest = turret;
            }
        }

        return nearest;
    }

    /// <summary>
    /// Port-only (Redux HD): the Renegades' turret with one of their guards deepest in its reach (its type's attack
    /// radius), and that guard; nulls for none.
    /// </summary>
    std::pair<std::shared_ptr<MCTurret>, std::shared_ptr<MCMover>> TurretOverGuard()
    {
        std::pair<std::shared_ptr<MCTurret>, std::shared_ptr<MCMover>> deepest;
        // A guard's distance as a share of the turret's reach: under 1, in it.
        float deepestShare = 1.0f;

        for (int32_t i = 0; i < MultiPlayer()->NumTurrets; ++i)
        {
            const std::shared_ptr<MCTurret> turret = MultiPlayer()->RosterTurret(i);

            if (turret == nullptr || turret->Destroyed || turret->GetAlignment() != MCRenegadesAlignment)
            {
                continue;
            }

            const float reach = turret->TypeAs<MCTurretType>().AttackRadius;

            for (const std::shared_ptr<MCMover>& guard : ComputerUnits())
            {
                if (reach <= 0.0f || guard->GetTeam() != RenegadesTeam() || guard->IsDisabled() != 0)
                {
                    continue;
                }

                const float share =
                    static_cast<float>((guard->GetPosition() - turret->GetPosition()).Magnitude()) / reach;

                if (share < deepestShare)
                {
                    deepestShare = share;
                    deepest = {turret, guard};
                }
            }
        }

        return deepest;
    }

    /// <summary>
    /// Port-only (Redux HD): the server captures two of the Renegades' turret controls for this game's player, as a player
    /// takes a control to turn its turrets on an enemy: the one nearest the other player's units, and the one nearest the
    /// turret with a guard deepest in its reach (a map's control has the turrets nearest it).
    /// </summary>
    void CaptureControls()
    {
        CaptureControlNear(Side(false).front()->GetPosition(), "the other player's first unit");
        const auto [turret, guard] = TurretOverGuard();
        REQUIRE(turret != nullptr);
        CaptureControlNear(turret->GetPosition(),
                           std::format("turret {}, {:.0f} from guard {}", turret->PartId,
                                       (guard->GetPosition() - turret->GetPosition()).Magnitude(), guard->PartId));
    }

    /// <summary>
    /// A minute's battle as a player fights it: the units sent at the other side (on a map with the Renegades, at the
    /// nearest of their turrets), then at its first unit (or the map's nearest computer unit against them), then stopped
    /// and given the time to stand still. Where this game has the match's units at its end.
    /// </summary>
    std::vector<MCUnit> Battle()
    {
        const std::vector<MCUnit> start = Units();
        REQUIRE(!Side(true).empty());
        REQUIRE_EQ(Side(false).size(), Side(true).size());
        REQUIRE_EQ(start.size(), Side(true).size() * Players + ComputerUnits().size());
        std::cout << std::format("  {} units, {} of them the map's computer units\n", start.size(),
                                 ComputerUnits().size());
        Watch.Begin();
        RenegadesWatch.Begin();
        Probe.Begin();
        // Port-only (Redux HD): their base walked at and its controls captured only where the third side is both teams'
        // enemy: alongside a team its turrets and controls are that team's.
        RenegadesMatch = RenegadesTeam() != nullptr;

        if (!MCTest::Option(MapOption).has_value())
        {
            REQUIRE_EQ(Side(true).size(), MechsFielded());
        }

        const std::shared_ptr<MCMover> enemy = Enemy();
        // Port-only (Redux HD): on a map with the Renegades, each side walks first at their base, whose turrets stand
        // between its landing zone and the guards (the Starbase lands both teams out of the turrets' reach).
        const std::shared_ptr<MCTurret> base = RenegadesMatch ? NearestRenegadesTurret(*Side(true).front()) : nullptr;
        const MCWayPathPoint point{base != nullptr ? base->GetPosition() : enemy->GetPosition(), true};
        MCTacticalOrder advance;
        advance.Reset(MCOrderOrigin::Player, MCTacticalOrderCode::MoveToPoint, 0);
        advance.InitWayPath(std::span(&point, 1));
        advance.MoveParams.Wait = 0;
        OrderMine(advance);
        PlayToSecond(AdvanceSeconds);

        if (!Over())
        {
            CheckThirdSideDots("in the battle");
        }

        if (!Over())
        {
            MCTacticalOrder attack;
            attack.Reset(MCOrderOrigin::Player, MCTacticalOrderCode::AttackObject, 0);
            // Port-only (Redux HD): the Renegades' guards walk their patrols: the nearest as the attack goes in.
            attack.Target = RenegadesMatch ? Enemy() : enemy;
            attack.AttackParams.Type = 1;
            attack.AttackParams.Range = OptimalRange;
            OrderMine(attack);

            // Port-only (Redux HD): on a map with the Renegades, the server captures turret controls as the attack goes
            // in, for the battle's rest.
            if (RenegadesMatch && MultiPlayer()->IsServer)
            {
                CaptureControls();
            }

            PlayToSecond(BattleSeconds);
        }

        if (!Over())
        {
            MCTacticalOrder stop;
            stop.Reset(MCOrderOrigin::Player, MCTacticalOrderCode::Stop, 0);
            OrderMine(stop);
            PlayToSecond(BattleSeconds + StandingSeconds);
        }

        Probe.End(Watch.Moved, Watch.Fired, Watch.Start.size(), Over());

        if (RenegadesWatch.Watching)
        {
            std::cout << std::format("  the third side's guards: {} of {} moved, {} fired {} shots; shots seen: {}\n",
                                     Watch.Moved.size(), Watch.Start.size(), Watch.Fired.size(), Watch.Shots,
                                     RenegadesWatch.Described());
        }

        if (!Over())
        {
            CheckThirdSideDots("after the battle");
        }

        if (Over())
        {
            std::cout << std::format("  the match ended in battle at its second {:.0f}, result {}\n",
                                     Scenario()->RunningTime, ScenarioResult);
            return {};
        }

        const std::vector<MCUnit> end = Units();
        REQUIRE_EQ(end.size(), start.size());

        for (size_t i = 0; i < end.size(); ++i)
        {
            const double went = (end[i].At - start[i].At).Magnitude();
            std::cout << std::format("  unit {} went {:.0f}\n", end[i].PartId, went);

            // Another map's units may have only a jump out of where they drop.
            if (!MCTest::Option(MapOption).has_value())
            {
                CHECK(went > MCTerrain::MetersPerVertex);
            }
        }

        if (!Watch.Start.empty())
        {
            std::cout << std::format(
                "  the map's computer units: {} of {} moved, {} fired {} shots; past 1998's 24, {} "
                "moved and {} fired\n",
                Watch.Moved.size(), Watch.Start.size(), Watch.Fired.size(), Watch.Shots,
                MCComputerWatch::Past1998(Watch.Moved), MCComputerWatch::Past1998(Watch.Fired));
        }

        return end;
    }

    /// <summary>Writes <paramref name="text"/> as the file <paramref name="path"/>, whole once it's there.</summary>
    void Say(const std::filesystem::path& path, std::string_view text)
    {
        std::filesystem::path unfinished = path;
        unfinished += ".part";
        std::ofstream(unfinished) << text;
        std::filesystem::rename(unfinished, path);
    }

    /// <summary>
    /// The match's results, then DONE: back at the LAN games, nothing said over them. The results' players by kills.
    /// </summary>
    std::string Leave()
    {
        PlayTo("the results", [] { return Over() && Mission()->ResultsUp(); });
        const auto results = MCRemadeTest::OnTop<MCResultsScreen>(MCRemadeTest::MCLayer::Mission);
        REQUIRE(results != nullptr);
        // Port-only (Redux HD): and the third side's line under its name, where the map has one.
        CHECK_EQ(results->Places().size(), Players + (ThirdSideShown.has_value() ? 1 : 0));
        CHECK_EQ(std::ranges::count_if(results->Places(), [](const MCResultsScreen::MCPlaceRow& place)
                                       { return ThirdSideShown.has_value() && place.Name == *ThirdSideShown; }),
                 ThirdSideShown.has_value() ? 1 : 0);
        std::string places;

        for (const MCResultsScreen::MCPlaceRow& place : results->Places())
        {
            places += std::format("{} {} {} {}\n", place.At, place.Name, place.Kills, place.Side);
        }

        std::cout << std::format("  the results:\n{}", places);

        // Each side's pilots in the twelve boxes, a side at a time: this game's player's first, C the enemy's, round.
        REQUIRE_EQ(results->Pages().size(), 2u);
        CHECK_EQ(results->PageShown(), 0u);

        for (const size_t page : {1u, 0u})
        {
            CHECK(!results->Pilots().empty());
            CHECK(std::ranges::all_of(results->Pilots(), [](const MCResultsScreen::MCPilotCard& card)
                                      { return card.Shown && !card.Name.empty() && !card.Promoted; }));
            MCScreenInput::RealKey(SDL_SCANCODE_C);
            MCTestGame::RunFrame(MCRemadeTest::FrameSeconds);
            CHECK_EQ(results->PageShown(), page);
        }

        results->MoveOn();
        PlayTo("the LAN games", [] { return MCTestGuest::OnLan(); });
        CHECK(Scenario() == nullptr);
        CHECK(MCTestGuest::DialogText().empty());
        return places;
    }

    /// <summary>
    /// Where this game had the units at the battle's end (<paramref name="units"/>) against where the guest's had them
    /// then: the players' within a tile, standing still; the map's computer units, which may be on the move, within
    /// <see cref="MovingApartTiles"/>.
    /// </summary>
    void CompareUnits(const std::filesystem::path& file, const std::vector<MCUnit>& units)
    {
        std::ifstream theirs(file);

        for (const MCUnit& unit : units)
        {
            MCUnit seen;
            REQUIRE(theirs >> seen.PartId >> seen.At.X >> seen.At.Y);
            CHECK_EQ(seen.PartId, unit.PartId);
            const auto mover = std::dynamic_pointer_cast<MCMover>(ObjectList()->FindObjectFromPart(unit.PartId));
            const bool computer = mover != nullptr && IsComputerUnit(*mover);
            const float apart = std::hypot(unit.At.X - seen.At.X, unit.At.Y - seen.At.Y);
            std::cout << std::format("  {} {} stands {:.0f} apart in the two games\n",
                                     computer ? "computer unit" : "unit", unit.PartId, apart);
            CHECK(apart < MCTerrain::MetersPerVertex * (computer ? MovingApartTiles : 1.0f));
        }
    }

    /// <summary>
    /// That both games saw the map's computer units move and fight (this one's <see cref="Watch"/>, the guest's in
    /// <paramref name="file"/>): some went more than a tile, and some fired.
    /// </summary>
    void CompareComputerUnits(const std::filesystem::path& file)
    {
        size_t moved = 0;
        size_t fired = 0;
        int32_t shots = 0;
        size_t movedPast = 0;
        size_t firedPast = 0;
        std::ifstream theirs(file);
        REQUIRE(theirs >> moved >> fired >> shots >> movedPast >> firedPast);
        std::cout << std::format(
            "  the guest's game saw {} of them move, {} fire {} shots; past 1998's 24, {} move and "
            "{} fire\n",
            moved, fired, shots, movedPast, firedPast);
        CHECK(!Watch.Moved.empty());
        CHECK(!Watch.Fired.empty());
        CHECK(moved > 0);
        CHECK(fired > 0);

        // More units than 1998's messages number: both games saw those past its 24 move and fire.
        if (MultiPlayer()->NumMovers > MCMultiPlayer::MaxMovers1998)
        {
            CHECK(MCComputerWatch::Past1998(Watch.Moved) > 0);
            CHECK(MCComputerWatch::Past1998(Watch.Fired) > 0);
            CHECK(movedPast > 0);
            CHECK(firedPast > 0);
        }

        std::map<int32_t, size_t> shotsSeen;
        size_t units = 0;
        REQUIRE(theirs >> units);

        for (size_t i = 0; i < units; ++i)
        {
            int32_t index = 0;
            REQUIRE(theirs >> index);
            REQUIRE(theirs >> shotsSeen[index]);
        }

        std::set<std::pair<int32_t, int32_t>> aimsSeen;
        size_t aims = 0;
        REQUIRE(theirs >> aims);

        for (size_t i = 0; i < aims; ++i)
        {
            std::pair<int32_t, int32_t> aim;
            REQUIRE(theirs >> aim.first >> aim.second);
            aimsSeen.insert(aim);
        }

        // Port-only (Redux HD): more units than ManyUnits' messages number (MCMatchFeature::MoreUnits): both games saw
        // those past its 64 move and fire; the guest saw every shot of theirs the host's did, and every turret's aim at
        // one of them the host's held, but in the battle's last seconds.
        if (MultiPlayer()->NumMovers > MCMultiPlayer::MaxManyMovers)
        {
            CHECK(MCComputerWatch::PastMany(Watch.Moved) > 0);
            CHECK(MCComputerWatch::PastMany(Watch.Fired) > 0);
            // What the host's game saw by the battle's end (its minute and the guards' standing, or when the Renegades
            // ended it), but its last seconds, which may not have reached the guest's game.
            const float seenBy = std::min(BattleSeconds + StandingSeconds, Watch.LastLook) - UnseenSeconds;
            size_t firing = 0;
            size_t hostShots = 0;
            size_t guestShots = 0;
            // The units under 64, whose shots ManyUnits' messages carry, for the watch's own misses beside them.
            size_t hostShotsUnder = 0;
            size_t guestShotsUnder = 0;

            for (const auto& [index, times] : Watch.ShotTimes)
            {
                const auto shots =
                    static_cast<size_t>(std::ranges::count_if(times, [seenBy](float at) { return at < seenBy; }));

                if (index < MCMultiPlayer::MaxManyMovers)
                {
                    hostShotsUnder += shots;
                    guestShotsUnder += std::min(shots, shotsSeen[index]);
                    continue;
                }

                if (shots == 0)
                {
                    continue;
                }

                MCTest::Scope scope(std::format("unit {}: {} shots", index, shots));
                ++firing;
                hostShots += shots;
                guestShots += std::min(shots, shotsSeen[index]);
                CHECK(shotsSeen[index] >= shots);
            }

            size_t held = 0;

            for (const auto& [aim, since] : Watch.HeldAims)
            {
                if (aim.second >= MCMultiPlayer::MaxManyMovers && since + AimHeldSeconds < seenBy)
                {
                    MCTest::Scope scope(std::format("turret {} at unit {} from {:.1f}", aim.first, aim.second, since));
                    ++held;
                    CHECK(aimsSeen.contains(aim));
                }
            }

            std::cout << std::format(
                "  past ManyUnits' 64: {} units fired {} shots, the guest saw {} of them (under 64: {} of {}); the "
                "turrets held {} aims at them, the guest saw {} turrets' aims at them\n",
                firing, hostShots, guestShots, guestShotsUnder, hostShotsUnder, held,
                std::ranges::count_if(aimsSeen, [](const std::pair<int32_t, int32_t>& aim)
                                      { return aim.second >= MCMultiPlayer::MaxManyMovers; }));
            CHECK(firing > 0);
            CHECK(held > 0);
        }
    }

    /// <summary>
    /// Port-only (Redux HD): that a game (<paramref name="who"/>'s) saw the turrets and the Renegades' guards fight as the
    /// Renegades do: theirs at both teams' units and never at each other; the turrets the host captured for its side,
    /// the Inner Sphere (team 1), at the guest's and at the guards; a team's turrets never at their own team.
    /// </summary>
    void CheckRenegadesShots(std::string_view who, const MCRenegadesWatch& watch)
    {
        MCTest::Scope scope(std::format("{}'s game: {}", who, watch.Described()));
        const std::array<int32_t, ShotSideCount>& renegadeTurrets = watch.TurretShots[RenegadeShots];
        CHECK(renegadeTurrets[InnerSphereShots] > 0);
        CHECK(renegadeTurrets[ClanShots] > 0);
        CHECK_EQ(renegadeTurrets[RenegadeShots], 0);
        CHECK(watch.GuardShots[InnerSphereShots] > 0);
        CHECK(watch.GuardShots[ClanShots] > 0);
        CHECK_EQ(watch.GuardShots[RenegadeShots], 0);
        CHECK(watch.TurretShots[InnerSphereShots][ClanShots] > 0);
        CHECK(watch.TurretShots[InnerSphereShots][RenegadeShots] > 0);
        CHECK_EQ(watch.TurretShots[InnerSphereShots][InnerSphereShots], 0);
        CHECK_EQ(watch.TurretShots[ClanShots][ClanShots], 0);
    }

    /// <summary>
    /// Port-only (Redux HD): that a game (<paramref name="who"/>'s) saw a third side alongside team
    /// <paramref name="ally"/> (0 or 1) fight as that team: its guards never at it nor at side 3, no turret on side 3, a
    /// team's turrets never at their own team.
    /// </summary>
    void CheckAlliedShots(std::string_view who, const MCRenegadesWatch& watch, int32_t ally)
    {
        MCTest::Scope scope(std::format("{}'s game: {}", who, watch.Described()));
        const size_t friendly = ally == 0 ? InnerSphereShots : ClanShots;
        CHECK_EQ(watch.GuardShots[friendly], 0);
        CHECK_EQ(watch.GuardShots[RenegadeShots], 0);
        CHECK(std::ranges::all_of(watch.TurretShots[RenegadeShots], [](int32_t shots) { return shots == 0; }));
        CHECK_EQ(watch.TurretShots[InnerSphereShots][InnerSphereShots], 0);
        CHECK_EQ(watch.TurretShots[ClanShots][ClanShots], 0);
    }

    /// <summary>
    /// Port-only (Redux HD): both games' shots of the third side, the guest's from <paramref name="file"/>: as the
    /// Renegades' (<see cref="CheckRenegadesShots"/>), or alongside a team (<see cref="CheckAlliedShots"/>) and, between
    /// the two games, its guards' at that team's enemy.
    /// </summary>
    void CompareRenegades(const std::filesystem::path& file)
    {
        MCRenegadesWatch theirs;
        std::ifstream said(file);

        for (std::array<int32_t, ShotSideCount>& row : theirs.TurretShots)
        {
            for (int32_t& shots : row)
            {
                REQUIRE(said >> shots);
            }
        }

        for (int32_t& shots : theirs.GuardShots)
        {
            REQUIRE(said >> shots);
        }

        std::cout << std::format("  the guest's game saw: {}\n", theirs.Described());

        if (const std::optional<int32_t> ally = Forces().ThirdSide.Ally; ally.has_value())
        {
            const size_t enemy = *ally == 0 ? ClanShots : InnerSphereShots;
            CheckAlliedShots(HostName, RenegadesWatch, *ally);
            CheckAlliedShots(GuestName, theirs, *ally);
            CHECK(RenegadesWatch.GuardShots[enemy] + theirs.GuardShots[enemy] > 0);
            return;
        }

        CheckRenegadesShots(HostName, RenegadesWatch);
        CheckRenegadesShots(GuestName, theirs);
    }

    /// <summary>
    /// Destroys <paramref name="units"/> as weapon fire from this game's first unit does, on the server, which sends the
    /// hits to the other game.
    /// </summary>
    void Destroy(const std::vector<std::shared_ptr<MCMover>>& units)
    {
        for (const std::shared_ptr<MCMover>& unit : units)
        {
            MCWeaponShotInfo shot;
            const int32_t location = unit->ObjectClass == MCObjectClass::BattleMech ? MechCenterTorso : 0;

            for (int32_t shots = 0; shots < MostShots && unit->IsDisabled() == 0; ++shots)
            {
                shot.Init(Side(true).front(), 0, ShotDamage, location, 0.0f);
                unit->HandleWeaponHit(shot, 1);
            }

            CHECK(unit->IsDisabled() != 0);
        }
    }

    /// <summary>
    /// The match ended as its server ends it: the guest's units destroyed, its mission's script saying so; a map whose
    /// script goes on (its objectives are others) ended with neither side the winner, as a script's end is sent.
    /// </summary>
    void EndTheMatch()
    {
        const std::vector<std::shared_ptr<MCMover>> guests = Side(false);
        Destroy(guests);
        std::vector<std::shared_ptr<MCMover>> guards;
        std::ranges::copy_if(ComputerUnits(), std::back_inserter(guards),
                             [&guests](const std::shared_ptr<MCMover>& unit)
                             {
                                 return unit->GetTeam() == guests.front()->GetTeam() && unit->IsDisabled() == 0 &&
                                        unit->GetCommanderId() != MCForces::RenegadesCommander;
                             });

        // Port-only (Redux HD): the map's computer units fight for the guest's side, and its script counts them with it:
        // the side stands while they do.
        if (!guards.empty())
        {
            const float standing = Scenario()->RunningTime + ScriptEndSeconds;
            PlayTo("the side's computer units standing for it",
                   [standing] { return Over() || Scenario()->RunningTime >= standing; });
            CHECK(!Over());
            std::cout << std::format("  the guest's side stands by its {} computer units; they're destroyed too\n",
                                     guards.size());
            Destroy(guards);
        }

        // Port-only (Redux HD): a map's third side is no player's side, alongside a team or not: the script ends the match
        // with its guards standing.
        const int32_t standing = RenegadesStanding();
        const float until = Scenario()->RunningTime + ScriptEndSeconds;
        PlayTo("the script's end", [until] { return Over() || Scenario()->RunningTime >= until; });
        std::cout << (Over() ? std::format("  the script ended the match, result {}\n", ScenarioResult)
                             : std::string("  the script went on with a side gone: the test ends the match\n"));

        if (RenegadesWatch.Watching)
        {
            std::cout << std::format("  {} of the third side's guards stood as the guest's side fell\n", standing);
            CHECK(standing > 0);
            CHECK(Over());
        }

        if (!Over())
        {
            ScenarioResult = BothSidesLost;
            MultiPlayer()->SendEndScenario(static_cast<int32_t>(ScenarioResult));
        }
    }

    /// <summary>Port-only (Redux HD): the time limit --match-hold gives the Starbase's hold, in the match's seconds.</summary>
    std::optional<int32_t> HoldLimit()
    {
        return NumberOption(HoldOption, 1, StarbaseLimit - 1);
    }

    /// <summary>
    /// Port-only (Redux HD): the hold's tower, once found; weak, so the game's teardown frees it (a strong one would
    /// destroy it at exit, after the game's appearance lists).
    /// </summary>
    std::weak_ptr<MCGameObject> HoldTower;

    /// <summary>
    /// Port-only (Redux HD): the players' units as this game has them: each one's part, how far from the tower (meters),
    /// its pilot's order, and whether it's disabled; the tower's side and the chat page's lines.
    /// </summary>
    std::string DescribePlayers()
    {
        std::string text;

        for (const bool mine : {true, false})
        {
            for (const std::shared_ptr<MCMover>& unit : Side(mine))
            {
                const MCVector3D at = unit->GetPosition();
                const std::shared_ptr<MCMechWarrior> pilot = unit->GetPilot();
                text += std::format(" {} {:.0f}m order {}{};", unit->PartId,
                                    std::hypot(at.X - TowerX, at.Y - TowerY) / WorldUnitsPerMeter,
                                    pilot != nullptr ? std::to_underlying(pilot->CurTacOrder.Code) : -1,
                                    unit->IsDisabled() != 0 ? " disabled" : "");
            }
        }

        if (const std::shared_ptr<MCGameObject> tower = HoldTower.lock(); tower != nullptr)
        {
            text += std::format(" the tower {} side {}, captured {};", tower->PartId, tower->GetAlignment(),
                                tower->IsCaptured());
        }

        for (const MCGuiChatWindow::ChatLine& line : TacticalMap()->ChatWindow->ChatLines)
        {
            text += std::format(" \"{}\"", line.Text);
        }

        return std::format("at the match's second {:.0f}:{}", Scenario()->RunningTime, text);
    }

    /// <summary>Port-only (Redux HD): plays until <paramref name="done"/> as <see cref="PlayTo"/>, the match not to end first.</summary>
    void PlayToInHold(std::string_view what, const std::function<bool()>& done)
    {
        PlayTo(what, [&done] { return Over() || done(); });

        if (Over())
        {
            FAIL(std::format("the match ended, result {}, before {}; the players' units {}", ScenarioResult, what,
                             DescribePlayers()));
        }
    }

    /// <summary>Port-only (Redux HD): how far <paramref name="unit"/> stands from the pad's middle, in world units.</summary>
    float FromPad(MCMover& unit)
    {
        const MCVector3D at = unit.GetPosition();
        return std::hypot(at.X - PadX, at.Y - PadY);
    }

    /// <summary>
    /// Port-only (Redux HD): the Renegades' standing units whose MechWarriors' brains are named <paramref name="brain"/> (or
    /// begin so), by part id; a wave's too before the script brings it into play.
    /// </summary>
    std::vector<std::shared_ptr<MCMover>> RenegadesBy(std::string_view brain)
    {
        std::vector<std::shared_ptr<MCMover>> units;

        for (const std::shared_ptr<MCMover>& unit : ComputerUnits())
        {
            const std::shared_ptr<MCMechWarrior> pilot = unit->GetPilot();

            if (unit->GetTeam() == RenegadesTeam() && unit->IsDisabled() == 0 && pilot != nullptr &&
                pilot->BrainStr.starts_with(brain))
            {
                units.push_back(unit);
            }
        }

        std::ranges::sort(units, {}, &MCMover::PartId);
        return units;
    }

    /// <summary>Port-only (Redux HD): whether the script has brought every unit of <paramref name="wave"/> into play.</summary>
    bool InPlay(std::span<const std::shared_ptr<MCMover>> wave)
    {
        return std::ranges::all_of(wave, [](const std::shared_ptr<MCMover>& unit) { return unit->GetExists() != 0; });
    }

    /// <summary>
    /// Port-only (Redux HD): sets <paramref name="units"/> down by the tower on its line to the pad's middle, the first
    /// <paramref name="meters"/> out (or further, on open ground), each next <see cref="AbreastMeters"/> past the last. On
    /// the server, whose moves the other game's units warp to (MCBattleMech: a move chunk far from where a mech stands).
    /// </summary>
    void SetDownByTower(const std::vector<std::shared_ptr<MCMover>>& units, float meters)
    {
        const float length = std::hypot(PadX - TowerX, PadY - TowerY);
        const float mostMeters = length / WorldUnitsPerMeter;
        const auto spotAt = [length](float out)
        {
            const float along = out * WorldUnitsPerMeter / length;
            return MCVector3D(TowerX + (PadX - TowerX) * along, TowerY + (PadY - TowerY) * along, 0.0f);
        };

        float out = meters;

        for (const std::shared_ptr<MCMover>& unit : units)
        {
            MCVector3D spot = spotAt(out);

            while (!GameMap().CellPassable(spot) && out < mostMeters)
            {
                out += OpenStepMeters;
                spot = spotAt(out);
            }

            REQUIRE(GameMap().CellPassable(spot));
            spot.Z = MCTerrain::GetTerrainElevation(spot);
            unit->SetPosition(spot);
            std::cout << std::format("  unit {} set down {:.0f} meters from the tower\n", unit->PartId, out);
            out += AbreastMeters;
        }
    }

    /// <summary>
    /// Port-only (Redux HD): <paramref name="units"/> set down again where they stood in <paramref name="start"/> (the
    /// match's units as the hold began), on the server.
    /// </summary>
    void SetBack(const std::vector<std::shared_ptr<MCMover>>& units, const std::vector<MCUnit>& start)
    {
        for (const std::shared_ptr<MCMover>& unit : units)
        {
            const auto was = std::ranges::find(start, unit->PartId, &MCUnit::PartId);
            REQUIRE(was != start.end());
            MCVector3D at = was->At;
            unit->SetPosition(at);
        }
    }

    /// <summary>Port-only (Redux HD): this player's units ordered to capture <paramref name="prize"/>, as a click on it orders.</summary>
    void OrderCapture(const std::shared_ptr<MCGameObject>& prize)
    {
        MCTacticalOrder capture;
        capture.Reset(MCOrderOrigin::Player, MCTacticalOrderCode::Capture, 0);
        capture.Target = prize;
        capture.MoveParams.WayPath.Mode[0] = 1;
        OrderMine(capture);
    }

    /// <summary>Port-only (Redux HD): the chat page's last line as the window keeps it (its colour codes first).</summary>
    std::string LastChatLine()
    {
        const std::vector<MCGuiChatWindow::ChatLine>& lines = TacticalMap()->ChatWindow->ChatLines;
        return lines.empty() ? std::string() : lines.back().Text;
    }

    /// <summary>
    /// Port-only (Redux HD): plays until <paramref name="tower"/> is on <paramref name="side"/> and the chat page's last line
    /// says so as this game's team (<paramref name="mine"/>) sees it.
    /// </summary>
    void PlayToTowerHeld(MCGameObject& tower, int32_t side, int32_t mine)
    {
        const std::string_view line = side == mine ? OursLine : TheirsLine;
        PlayToInHold(std::format("the tower held by side {}, \"{}\" on the chat page", side, line),
                     [&tower, side, line] { return tower.GetAlignment() == side && LastChatLine().ends_with(line); });
        std::cout << std::format("  the tower held by side {} at the match's second {:.0f}: \"{}\"\n", side,
                                 Scenario()->RunningTime, line);
    }

    /// <summary>Port-only (Redux HD): the hold's signal <paramref name="signal"/> for try <paramref name="attempt"/>.</summary>
    std::filesystem::path HoldSignal(const std::filesystem::path& folder, std::string_view signal, int32_t attempt)
    {
        return folder / std::format("{}{}", signal, attempt);
    }

    /// <summary>
    /// Port-only (Redux HD): of <paramref name="units"/> (by part id, how far from the pad's middle each stood), how many
    /// came more than a tile nearer it, standing or where they fell.
    /// </summary>
    size_t CameNearer(const std::map<int32_t, float>& units)
    {
        return static_cast<size_t>(std::ranges::count_if(
            units,
            [](const std::pair<const int32_t, float>& unit)
            {
                const auto mover = std::dynamic_pointer_cast<MCMover>(ObjectList()->FindObjectFromPart(unit.first));
                return mover != nullptr && FromPad(*mover) < unit.second - MCTerrain::MetersPerVertex;
            }));
    }

    /// <summary>Port-only (Redux HD): how far from the pad's middle each of <paramref name="units"/> stands, by part id.</summary>
    std::map<int32_t, float> FromPadByPart(std::span<const std::shared_ptr<MCMover>> units)
    {
        std::map<int32_t, float> from;

        for (const std::shared_ptr<MCMover>& unit : units)
        {
            from.emplace(unit->PartId, FromPad(*unit));
        }

        return from;
    }

    /// <summary>
    /// Port-only (Redux HD): the Starbase's hold as both teams play it, to the time limit --match-hold gives, the server's
    /// part done in the host's game: the pad's garrison destroyed as the host's 'Mechs would, and the patrols at the
    /// landings, where the teams' 'Mechs wait out the hold. The host's 'Mechs, set down by the tower, capture it with a
    /// player's order, walking into its walled yard through the gap; both games see it change side, each team's line on
    /// the chat page, and the alarm send its three
    /// groups toward the pad. The first wave three minutes on, in both games; the alarm's groups destroyed, as the
    /// holders would; the guest's capture refused with a guard set down by the tower, let through once no guard is near; the second wave three minutes after the first, the first on
    /// its way; and at time-out, the guest's team, holding the tower, wins.
    /// </summary>
    void Hold(const std::filesystem::path& folder)
    {
        const std::optional<int32_t> limit = HoldLimit();
        REQUIRE(limit.has_value());
        const bool server = MultiPlayer()->IsServer != 0;
        const int32_t mine = server ? HostSide : GuestSide;
        RenegadesMatch = RenegadesTeam() != nullptr;
        REQUIRE(RenegadesMatch);
        CHECK_EQ(Scenario()->TimeLimit, StarbaseLimit);
        Scenario()->TimeLimit = *limit;
        const MCVector3D towerAt(TowerX, TowerY, 0.0f);
        const std::shared_ptr<MCGameObject> tower = NearestRenegadesCaptureable(towerAt).first;
        REQUIRE(tower != nullptr);
        HoldTower = tower;
        std::cout << std::format(
            "  the tower: part {}, {:.0f} from where the script finds it; a guard blocks a capture "
            "within {:.0f} meters\n",
            tower->PartId, std::hypot(tower->GetPosition().X - TowerX, tower->GetPosition().Y - TowerY),
            BlockCaptureRange);
        const std::vector<std::shared_ptr<MCMover>> waves = RenegadesBy(WaveBrain);
        REQUIRE_EQ(waves.size(), WaveUnits * 2);
        const std::span<const std::shared_ptr<MCMover>> waveOne(waves.data(), WaveUnits);
        const std::span<const std::shared_ptr<MCMover>> waveTwo(waves.data() + WaveUnits, WaveUnits);
        CHECK(!InPlay(waveOne));
        CHECK(!InPlay(waveTwo));
        const std::vector<MCUnit> start = Units();

        if (server)
        {
            Destroy(RenegadesBy(GarrisonBrain));
            Destroy(RenegadesBy(PatrolBrain));
            SetDownByTower(Side(true), CapturersMeters);

            if (const std::shared_ptr<MCGameObject> blocker = tower->GetCaptureBlocker(HostSide); blocker != nullptr)
            {
                std::cout << std::format("  unit {} blocks the host's capture\n", blocker->PartId);
            }

            REQUIRE(tower->GetCaptureBlocker(HostSide) == nullptr);
            OrderCapture(tower);
            std::cout << std::format("  the players' units as the host's capture is ordered {}\n", DescribePlayers());
            const float look = Scenario()->RunningTime + RefusedSeconds;
            PlayToInHold("the capture's first seconds", [look, &tower]
                         { return Scenario()->RunningTime >= look || tower->GetAlignment() == HostSide; });
            std::cout << std::format("  the players' units {}\n", DescribePlayers());
        }

        PlayToTowerHeld(*tower, HostSide, mine);
        std::array<std::map<int32_t, float>, AlarmBrains.size()> alarm;

        for (size_t group = 0; group < AlarmBrains.size(); ++group)
        {
            alarm[group] = FromPadByPart(RenegadesBy(AlarmBrains[group]));
            CHECK(!alarm[group].empty());
        }

        if (server)
        {
            SetBack(Side(true), start);
        }

        PlayToInHold("the first wave", [&waveOne] { return InPlay(waveOne); });
        std::cout << std::format("  the first wave at the match's second {:.0f}\n", Scenario()->RunningTime);
        CHECK(!InPlay(waveTwo));
        CHECK(LastChatLine().ends_with(WaveLine));

        for (size_t group = 0; group < AlarmBrains.size(); ++group)
        {
            const size_t nearer = CameNearer(alarm[group]);
            std::cout << std::format("  the alarm's {} group: {} of {} came nearer the pad\n", AlarmBrains[group],
                                     nearer, alarm[group].size());
            CHECK(nearer > 0);
        }

        const std::map<int32_t, float> waveFrom = FromPadByPart(waveOne.subspan(1));

        if (server)
        {
            // The alarm's groups destroyed, as the team holding the pad would, before the guest's team comes at it.
            for (const std::string_view brain : AlarmBrains)
            {
                Destroy(RenegadesBy(brain));
            }

            SetDownByTower({waveOne.front()}, BlockCaptureRange * GuardShare);
            SetDownByTower(Side(false), CapturersMeters);
            REQUIRE(tower->GetCaptureBlocker(GuestSide) != nullptr);
            Say(HoldSignal(folder, HoldCaptureSignal, BlockedTry), "1");
            const std::filesystem::path ordered = HoldSignal(folder, HoldOrderedSignal, BlockedTry);
            PlayToInHold("the guest's first capture order", [&ordered] { return std::filesystem::exists(ordered); });
            const float refused = Scenario()->RunningTime + RefusedSeconds;
            PlayToInHold("the refused capture's wait", [refused] { return Scenario()->RunningTime >= refused; });
            std::cout << std::format("  the players' units after the refused capture {}\n", DescribePlayers());
            CHECK_EQ(tower->GetAlignment(), HostSide);

            // Every guard near enough to block it destroyed.
            for (size_t guards = 0; guards < ComputerUnits().size(); ++guards)
            {
                const std::shared_ptr<MCGameObject> guard = tower->GetCaptureBlocker(GuestSide);

                if (guard == nullptr)
                {
                    break;
                }

                Destroy({std::static_pointer_cast<MCMover>(guard)});
            }

            REQUIRE(tower->GetCaptureBlocker(GuestSide) == nullptr);
            Say(HoldSignal(folder, HoldCaptureSignal, ClearTry), "1");
        }
        else
        {
            // Each try once this game sees what the host's did: a guard by the tower, then none.
            for (const int32_t attempt : {BlockedTry, ClearTry})
            {
                const std::filesystem::path word = HoldSignal(folder, HoldCaptureSignal, attempt);
                const bool guarded = attempt == BlockedTry;
                PlayToInHold(std::format("the host's word for capture try {}, {} by the tower", attempt,
                                         guarded ? "a guard" : "no guard"),
                             [&word, &tower, guarded]
                             {
                                 return std::filesystem::exists(word) &&
                                        (tower->GetCaptureBlocker(GuestSide) != nullptr) == guarded;
                             });
                CHECK_EQ(tower->GetAlignment(), HostSide);
                OrderCapture(tower);
                Say(HoldSignal(folder, HoldOrderedSignal, attempt), "1");
            }
        }

        PlayToTowerHeld(*tower, GuestSide, mine);

        if (server)
        {
            SetBack(Side(false), start);
        }

        PlayToInHold("the second wave", [&waveTwo] { return InPlay(waveTwo); });
        std::cout << std::format(
            "  the second wave at the match's second {:.0f}; {} of the first's came nearer the pad\n",
            Scenario()->RunningTime, CameNearer(waveFrom));
        CHECK(LastChatLine().ends_with(WaveLine));
        CHECK(CameNearer(waveFrom) > 0);

        PlayTo("the time limit's result", Over);
        std::cout << std::format("  the match ended at its second {:.0f}, result {}\n", Scenario()->RunningTime,
                                 ScenarioResult);
        CHECK_EQ(ScenarioResult, ClanWon);
    }

    /// <summary>
    /// The host's minute's battle (<see cref="Battle"/>), then the units, the computer units and the Renegades' shots
    /// against what the guest's game saw, in <paramref name="folder"/>, and the match ended.
    /// </summary>
    void HostBattle(const std::filesystem::path& folder)
    {
        const std::vector<MCUnit> end = Battle();

        if (!Over())
        {
            const std::filesystem::path guestUnits = folder / GuestUnitsFile;
            PlayTo("the guest's units", [&guestUnits] { return std::filesystem::exists(guestUnits) || Over(); });

            if (!Over())
            {
                CompareUnits(guestUnits, end);

                if (!Watch.Start.empty())
                {
                    CompareComputerUnits(folder / GuestComputerFile);
                }

                if (RenegadesWatch.Watching)
                {
                    CompareRenegades(folder / GuestRenegadesFile);
                }

                EndTheMatch();
            }
        }
        else if (RenegadesWatch.Watching)
        {
            // Port-only (Redux HD): the third side ended the battle, a players' team gone to its guards and turrets: the
            // script ended the match with guards standing.
            const int32_t standing = RenegadesStanding();
            std::cout << std::format("  {} of the third side's guards stand\n", standing);
            CHECK(standing > 0);
            const std::filesystem::path guestSaw = folder / GuestRenegadesFile;
            PlayTo("the guest's shots seen", [&guestSaw] { return std::filesystem::exists(guestSaw); });
            CompareRenegades(guestSaw);

            if (!Watch.Start.empty())
            {
                CompareComputerUnits(folder / GuestComputerFile);
            }
        }
    }

    /// <summary>The guest's game: joins the host's room, plays, and says where its game has the match's units.</summary>
    void PlayAsGuest(const std::filesystem::path& folder, std::string_view port)
    {
        HostEnded = folder / HostEndedSignal;
        REQUIRE(MCTestGame::StartLogistics());
        // Port-only (Redux HD): the host's map, made here too.
        std::optional<MCThirdSideMap> made;
        MakeThirdSideMap(made);
        MCTestGuest::OpenLan();
        PlayTo("the host's room", [&folder] { return std::filesystem::exists(folder / HostingSignal); });
        MCTestGuest::JoinFromLan(port, GuestName);
        IntoTheBattle();

        // Port-only (Redux HD): the Starbase's hold in place of the minute's battle.
        if (HoldLimit().has_value())
        {
            Hold(folder);
            Say(folder / GuestPlacesFile, Leave());
            return;
        }

        const std::vector<MCUnit> end = Battle();

        // Port-only (Redux HD): what it saw of the computer units and the third side, however the battle ended (they
        // may end it); the computer units' first, for the host waits on the third side's.
        Say(folder / GuestComputerFile, Watch.Said());

        if (RenegadesWatch.Watching)
        {
            Say(folder / GuestRenegadesFile, RenegadesWatch.Said());
        }

        if (!Over())
        {
            std::string units;

            for (const MCUnit& unit : end)
            {
                units += std::format("{} {} {}\n", unit.PartId, unit.At.X, unit.At.Y);
            }

            Say(folder / GuestUnitsFile, units);
        }

        Say(folder / GuestPlacesFile, Leave());
    }
}

/// <summary>A match map's ready-made force may name a 'Mech version the game never had (the fan map GSKothDM's Loki).</summary>
TEST_CASE_ISOLATED("logistics: a mech version the game never had is its mech's standard one")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    CHECK_EQ(MCLogMechList::ProfileOrStandard("PM205101"), std::string("PM205100"));
    CHECK_EQ(MCLogMechList::ProfileOrStandard("PM204101"), std::string("PM204101"));
    CHECK_EQ(MCLogMechList::ProfileOrStandard("PM205100"), std::string("PM205100"));
}

/// <summary>
/// Two games play a LAN match, the guest's this test in its role: the host's room on the loopback, the map's data
/// checked on both, each player's 'Mechs bought and dropped, the load, a minute's battle (the units sent at each
/// other's, standing at its end in the same places on both), the guest's units destroyed and the match ended, the same
/// results on both, and each back at the LAN games. Port-only (Redux HD): on a map with the Renegades
/// (MCMatchFeature::Renegades, --match-map), both games see their turrets and guards fire at both teams and never at each
/// other, turret controls the host captures turn their turrets on the guest's side and the guards, the match end with
/// guards standing, and the Renegades' line in the results. With --match-third-side, the map's third side named and
/// alongside a team or both teams' enemy (MCThirdSideMap): its units on that side, the owner line and the results' line
/// under its name, its dots on the minimap in its colour; none of it on 1998's maps. With --match-hold, the Starbase's
/// hold in place of the battle (Hold).
/// </summary>
TEST_CASE_ISOLATED("game: two games play a LAN match, from the room to the results and back")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const std::string port(MCTest::Option(PortOption).value_or(DefaultPort));
    const std::string map(MCTest::Option(MapOption).value_or(DefaultMap));

    if (const auto folder = MCTest::Option(GuestFolderOption); folder.has_value())
    {
        PlayAsGuest(MCFileSystem::FromUtf8(*folder), port);
        return;
    }

    MCScratchFolder folder("mc_tests_match", port);
    // Before this game opens its sockets, which the peer would hold too.
    MCTestGuest::PeerProcess ann(GuestName, {{std::string(GuestFolderOption), MCFileSystem::ToUtf8(folder.Path())}});
    // Says this game's test is over when it ends, so a test that fails doesn't leave ANN's game waiting for it.
    struct MCHostEnd
    {
        std::filesystem::path Signal;
        ~MCHostEnd() { std::ofstream(Signal).put('1'); }
    } const ended{folder.Path() / HostEndedSignal};
    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    MCTestGuest::HostFromLan(std::format("127.0.0.1:{}", port), HostName, GameName, Players);
    PlayTo("the room", MCTestGuest::InRoom);
    std::ofstream(folder.Path() / HostingSignal).put('1');

    // ANN's game in the room, and in the group the host's inquiries go to.
    PlayTo("the guest", [&ann] { return MCTestGuest::PlayerNamed(GuestName) != nullptr || ann.Ended(); });
    REQUIRE(MCTestGuest::PlayerNamed(GuestName) != nullptr);
    const uint32_t guest = MCTestGuest::PlayerNamed(GuestName)->Id;
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    PlayTo("the guest in the room",
           [&]
           {
               const std::shared_ptr<MCFidpGroup> everyone = manager.GetGroup(MultiPlayer()->AllPlayerGroupID);
               return MCTestGuest::RoomShowsReady(guest) && everyone != nullptr &&
                      std::ranges::contains(everyone->Players, guest);
           });

    // The map picked, its file and the game's data the same on both.
    MCRoomModel& room = GlobalLog()->Room;
    room.Assign(manager.MyPlayerID, 1, 0);
    room.Assign(guest, 2, 0);
    // Port-only (Redux HD): or a third side's map made from it (--match-third-side), in each game.
    std::optional<MCThirdSideMap> made;
    MakeThirdSideMap(made);
    room.ChooseMission(made.has_value() ? std::string(ThirdSideMapName) : map);
    PlayTo("the map's data check", [&room] { return room.CanStart && MCTestGuest::DialogText().empty(); });
    CHECK(!room.MissionFile.empty());
    const MCGuiHandle<MCRoomScreen> screen = RoomScreen();
    REQUIRE(screen);
    PlayTo("BEGIN PLANNING", [&screen] { return screen->Seen().CanBegin; });
    screen->PressBegin();

    IntoTheBattle();

    // Port-only (Redux HD): the Starbase's hold in place of the minute's battle.
    if (HoldLimit().has_value())
    {
        Hold(folder.Path());
    }
    else
    {
        HostBattle(folder.Path());
    }

    const std::string places = Leave();
    CHECK(ann.Passed(MCTest::Option(MapOption).has_value()));
    std::ifstream guestPlaces(folder.Path() / GuestPlacesFile);
    CHECK_EQ(std::string(std::istreambuf_iterator<char>(guestPlaces), {}), places);
}
