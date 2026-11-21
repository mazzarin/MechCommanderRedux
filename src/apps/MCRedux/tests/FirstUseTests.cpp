#include "stdafx.h"
#include "MCTest.h"
#include "MCTestGuest.h"
#include "RemadeScreens.h"
#include "ScreenInput.h"
#include "TestGame.h"
#include "fakes/MCNullAudioDevice.h"
#include "MCScratchFolder.h"
#include "camera/MCCamera.h"
#include "lib/MCFirstUse.h"
#include "main/MCGameContext.h"
#include "main/MCHdSettings.h"
#include "logistics/MCCampaignMenu.h"
#include "logistics/MCLogisticsTabs.h"
#include "logistics/MCMainMenuModel.h"
#include "logistics/MCMenuScreens.h"
#include "logistics/MCPauseScreen.h"
#include "logistics/MCSavesMenu.h"
#include "main/MCLogistics.h"
#include "main/MCMissionGlobals.h"
#include "mission/MCMission.h"
#include "mission/MCResultsMenu.h"
#include "mission/MCScenario.h"
#include "mission/MCStagedBattle.h"
#include "mission/MCTrailerMission.h"
#include "object/MCArtillery.h"
#include "object/MCCommander.h"
#include "object/MCForces.h"
#include "object/MCMover.h"
#include "platform/MCDisplay.h"
#include "platform/MCFileSystem.h"
#include "platform/MCFrameLog.h"
#include "platform/MCInput.h"
#include "platform/MCMemoryLedger.h"
#include "platform/MCMemoryRoom.h"
#include "platform/MCRenderer.h"
#include "sound/MCHdAudio.h"
#include "sprite/MCHdArt.h"
#include "sprite/MCOpeningLists.h"
#include "ui/MCRmlArt.h"
#include "ui/MCRmlFlow.h"
#include "ui/MCRmlMenus.h"

#include <condition_variable>

// Port-only (the workspace's SPEC-first-use.md, its guard: lib/MCFirstUse.h): once a mission's load is over, the
// game's thread reads, unpacks and waits on nothing for the first time. The guard's tests play a mission's battle as a
// player's game would, with the HD settings a player's are, and fail on any first use the game's thread made in play;
// the tool (--first-uses) plays any mission and lists them, each with its cost.

namespace
{
    /// <summary>A frame of a mission played as the game plays it (15 a second).</summary>
    constexpr float PlayFrameSeconds = 1.0f / 15.0f;
    /// <summary>A frame of a staged battle (MCBattleSpec::FramesPerSecond).</summary>
    constexpr float BattleFrameSeconds = 1.0f / MCBattleSpec::FramesPerSecond;
    /// <summary>How often the player's units are sent at their nearest enemies again, in frames of play.</summary>
    constexpr int32_t OrderEveryFrames = 45;
    /// <summary>When the player's strikes are called, in frames of play (once the fight has begun).</summary>
    constexpr int32_t StrikesAtFrame = 450;
    /// <summary>Bytes in a megabyte, for the output.</summary>
    constexpr double BytesPerMb = 1024.0 * 1024.0;
    /// <summary>A player's window: the view sees as much of the map as at 1080p.</summary>
    constexpr int PlayerWindowWidth = 1920;
    constexpr int PlayerWindowHeight = 1080;
    /// <summary>The strike kinds a commander keeps a count of (CallArtillery's 0-3: small, large, sensor, camera).</summary>
    constexpr int32_t StrikeKinds = 4;
    /// <summary>The first uses a failing guard lists.</summary>
    constexpr size_t ListedUses = 40;

    /// <summary>
    /// The HD settings a player's are (the app's defaults), with the pack <paramref name="pack"/> (none: the original's
    /// art alone, HD audio off).
    /// </summary>
    void UsePlayersHd(const std::filesystem::path& pack)
    {
        UseHdByDefault();
        MCHdSettings::UseDefaults();

        if (pack.empty())
        {
            GHdArt = 0;
            GHdAudio = HdAudioOff;
        }

        MCHdArt::SetPackFolder(pack);
    }

    /// <summary>
    /// Boots mission <paramref name="mission"/> as a player's game: a player's window, the HD settings a player's are
    /// (the app's defaults) set before the load, the pack <paramref name="pack"/> (none: the original's art alone), and
    /// HD audio into a device that plays nothing; with <paramref name="menus"/>, the remade menus running before the load,
    /// as the app's are (from its main menu).
    /// </summary>
    void StartAsPlayer(MCTestContextScope& scope, int32_t mission, const std::filesystem::path& pack,
                       bool menus = false)
    {
        scope.Context().SetAudio(std::make_unique<MCNullAudioDevice>());
        MCTestGame::BootOptions.Sound = true;
        // The menus' pictures made as the app makes them, on their readers.
        MCTestGame::BootOptions.PicturesAtOnce = false;
        MCTestGame::BootOptions.WindowWidth = PlayerWindowWidth;
        MCTestGame::BootOptions.WindowHeight = PlayerWindowHeight;
        MCTestGame::BootOptions.FixedZoomHeight = 0.0f;
        MCTestGame::BootOptions.Started = [pack, menus]
        {
            UsePlayersHd(pack);

            if (menus)
            {
                MCRmlFlow::Menus();
            }
        };

        MCRenderer::RequestGpuDrawing(MCGpuDrawing::On);
        REQUIRE(MCTestGame::StartMission(mission));
    }

    /// <summary>Whether <paramref name="mover"/> fights against the player (not the player's team nor its allies).</summary>
    bool PlayersEnemy(MCMover& mover)
    {
        const std::shared_ptr<MCTeam> team = mover.GetTeam();
        return team != nullptr && team != HomeTeam() && team != AlliedTeam();
    }

    /// <summary>The live movers of the player's team, and the live movers fighting it.</summary>
    std::pair<std::vector<std::shared_ptr<MCMover>>, std::vector<std::shared_ptr<MCMover>>> Sides()
    {
        std::vector<std::shared_ptr<MCMover>> players;
        std::vector<std::shared_ptr<MCMover>> enemies;

        for (int32_t partId = MCMover::FirstPartId; partId < MCMover::EndPartId; ++partId)
        {
            if (std::shared_ptr<MCMover> mover = GetMoverFromPartId(partId);
                mover != nullptr && mover->IsDisabled() == 0)
            {
                if (mover->GetTeam() == HomeTeam())
                {
                    players.push_back(std::move(mover));
                }
                else if (PlayersEnemy(*mover))
                {
                    enemies.push_back(std::move(mover));
                }
            }
        }

        return {std::move(players), std::move(enemies)};
    }

    /// <summary>The square of the ground distance between two movers.</summary>
    float DistanceSquared(MCMover& one, MCMover& other)
    {
        const MCVector3D a = one.GetPosition();
        const MCVector3D b = other.GetPosition();
        return (a.X - b.X) * (a.X - b.X) + (a.Y - b.Y) * (a.Y - b.Y);
    }

    /// <summary>
    /// The player's units each sent at the enemy nearest it, the camera on the first of them; false when either side
    /// has no one left standing.
    /// </summary>
    bool SendPlayersAtNearest()
    {
        const auto [players, enemies] = Sides();

        if (players.empty() || enemies.empty())
        {
            return false;
        }

        for (const std::shared_ptr<MCMover>& player : players)
        {
            const auto nearest = std::ranges::min_element(enemies, {}, [&](const std::shared_ptr<MCMover>& enemy)
                                                          { return DistanceSquared(*player, *enemy); });
            MCStaging::Attack(*player, *nearest);
        }

        Eye()->ChangeTarget(players.front(), true);
        return true;
    }

    /// <summary>Each kind of strike the player has left called once, on the enemy nearest the player's first unit.</summary>
    void CallPlayersStrikes()
    {
        const auto [players, enemies] = Sides();
        const std::shared_ptr<MCCommander> commander = HomeCommander();

        if (players.empty() || enemies.empty() || commander == nullptr)
        {
            return;
        }

        const auto nearest = std::ranges::min_element(enemies, {}, [&](const std::shared_ptr<MCMover>& enemy)
                                                      { return DistanceSquared(*players.front(), *enemy); });
        const std::array<int32_t, StrikeKinds> left = {commander->NumSmallStrikes, commander->NumLargeStrikes,
                                                       commander->NumSensorStrikes, commander->NumCameraDrones};

        for (int32_t kind = 0; kind < StrikeKinds; ++kind)
        {
            if (left.at(static_cast<size_t>(kind)) > 0)
            {
                CallArtillery(commander->Id, kind, (*nearest)->GetPosition(), -1, 0);
            }
        }
    }

    /// <summary>
    /// The HD art's memory on the CPU through a play, taken after each frame: its frames' records and colours, those
    /// let go of that something still holds, those read ahead and the unpacked streams kept (not the hold's, which a
    /// mission holds whole); and the most mechs up at once, for its cost per mech.
    /// </summary>
    struct HdMemory
    {
        static constexpr std::array Holders{MCMemoryLedger::MCHolder::HdFrames, MCMemoryLedger::MCHolder::HdColors,
                                            MCMemoryLedger::MCHolder::HdFramesLetGo,
                                            MCMemoryLedger::MCHolder::HdReadAhead,
                                            MCMemoryLedger::MCHolder::HdKeptStreams};

        int64_t Peak = 0;
        double Sum = 0.0;
        int64_t Samples = 0;
        size_t Mechs = 0;

        void Sample()
        {
            int64_t bytes = 0;

            for (const MCMemoryLedger::MCHolder holder : Holders)
            {
                bytes += MCMemoryLedger::Of(holder).Payload;
            }

            Peak = std::max(Peak, bytes);
            Sum += static_cast<double>(bytes);
            ++Samples;
            size_t mechs = 0;

            for (int32_t partId = MCMover::FirstPartId; partId < MCMover::EndPartId; ++partId)
            {
                const std::shared_ptr<MCMover> mover = GetMoverFromPartId(partId);
                mechs += mover != nullptr && mover->ObjectClass == MCObjectClass::BattleMech && mover->IsDisabled() == 0
                             ? 1
                             : 0;
            }

            Mechs = std::max(Mechs, mechs);
        }

        double Mean() const { return Samples > 0 ? Sum / static_cast<double>(Samples) : 0.0; }
    };

    /// <summary>
    /// Plays the mission up for <paramref name="frames"/> frames as a player would: the player's units sent at their
    /// nearest enemies every few seconds, the camera on the fight, the player's strikes called once the fight is on.
    /// Ends early once a side has no one left.
    /// </summary>
    /// <returns>The frames played.</returns>
    int32_t PlayBattle(int32_t frames, HdMemory& memory)
    {
        int32_t frame = 0;

        for (; frame < frames; ++frame)
        {
            if (frame % OrderEveryFrames == 0 && !SendPlayersAtNearest())
            {
                break;
            }

            if (frame == StrikesAtFrame)
            {
                CallPlayersStrikes();
            }

            MCTestGame::RunFrame(PlayFrameSeconds);
            memory.Sample();
        }

        return frame;
    }

    /// <summary>The trailer's canyon battle (MCBattleSpec::BuiltIn), staged for <paramref name="frames"/> frames.</summary>
    MCBattleSpec CanyonSpec(int32_t frames)
    {
        const std::optional<std::string_view> text = MCBattleSpec::BuiltIn("canyon");
        REQUIRE(text.has_value());
        std::expected<MCBattleSpec, std::string> spec = MCBattleSpec::Parse(*text);
        REQUIRE(spec.has_value());
        spec->Frames = frames;
        return std::move(*spec);
    }

    /// <summary>Plays the staged battle <paramref name="spec"/>, its mission up, for its frames.</summary>
    void PlayStaged(const MCBattleSpec& spec, HdMemory& memory)
    {
        MCStagedBattle battle(spec, [](MCBattleLine, std::string_view) {});
        const std::expected<void, std::string> begun = battle.Begin();
        REQUIRE(begun.has_value());

        for (int32_t frame = 0; frame < spec.Frames; ++frame)
        {
            battle.Stage(frame);
            MCTestGame::RunFrame(BattleFrameSeconds);
            battle.Staged(frame);
            memory.Sample();
        }
    }

    /// <summary>A first use as a line: its frame, kind, milliseconds, bytes and what.</summary>
    std::string UseLine(const MCFirstUse& use)
    {
        return std::format("{}\t{}\t{:.3f}\t{}\t{}", use.Frame, MCFirstUses::KindName(use.Kind), use.Ms, use.Bytes,
                           use.What);
    }

    /// <summary>
    /// A kind of first use in play still open, until the PLAN.md item named closes it: a use of its kind whose What holds
    /// its text. The guard passes these and fails on any other, so a new gap (an effect not loaded, a file read on first
    /// show) fails the suite at once. The list only shrinks: an item's entry goes when it lands.
    /// </summary>
    struct MCOpenFirstUse
    {
        MCFirstUseKind Kind;
        std::string_view Text;
        std::string_view Item;
    };

    /// <summary>The music's files, as their first uses name them (its own PLAN.md item).</summary>
    constexpr std::string_view MusicFiles = "sound/music";
    constexpr std::string_view StereoMusicFiles = "stereo/MUSIC";
    constexpr std::string_view MusicItem = "music starts read on the game's thread";
    /// <summary>
    /// The interface's HD line art and glyphs taken from the pack as each is first shown (MCSharpPictures::Take), its
    /// own item: about 4 us a picture, 0.1-0.2 ms in play's first frames (19 Nov; with the player's pack, 32-41 in
    /// play's first frame, 21 Nov).
    /// </summary>
    constexpr std::string_view SharpPictures = "sharp pictures ";
    constexpr std::string_view SharpPicturesItem = "the interface's line art taken from the pack as first shown";

    constexpr auto OpenFirstUses = std::to_array<MCOpenFirstUse>({
        {MCFirstUseKind::Unpack, SharpPictures, SharpPicturesItem},
        {MCFirstUseKind::Open, MusicFiles, MusicItem},
        {MCFirstUseKind::Read, MusicFiles, MusicItem},
        {MCFirstUseKind::Open, StereoMusicFiles, MusicItem},
        {MCFirstUseKind::Read, StereoMusicFiles, MusicItem},
        {MCFirstUseKind::Wait, "a frame being read: ", "HD art's reads late (step 5)"},
        {MCFirstUseKind::Wait, "an archive being opened: ", "HD art's reads late (step 5)"},
        {MCFirstUseKind::Unpack, ".hda ", "HD art's held entries unpacked on the game's thread (step 5)"},
        {MCFirstUseKind::Movie, "first frame: ", "HD movies' first frame waited for"},
        {MCFirstUseKind::Movie, "opened: ", "HD movies opened on the game's thread"},
    });

    /// <summary>Whether <paramref name="use"/> is of a kind still open (<see cref="OpenFirstUses"/>).</summary>
    bool StillOpen(const MCFirstUse& use)
    {
        return std::ranges::any_of(OpenFirstUses, [&use](const MCOpenFirstUse& open)
                                   { return open.Kind == use.Kind && use.What.contains(open.Text); });
    }

    /// <summary>
    /// The first ListedUses of <paramref name="uses"/> but those <paramref name="passed"/> passes, each a line, failed as
    /// the game's thread's first uses <paramref name="when"/>.
    /// </summary>
    void RequireNoGaps(const std::vector<MCFirstUse>& uses, const std::function<bool(const MCFirstUse&)>& passed,
                       std::string_view when)
    {
        std::vector<MCFirstUse> gaps;
        std::ranges::copy_if(uses, std::back_inserter(gaps), [&passed](const MCFirstUse& use) { return !passed(use); });
        std::string listed;

        for (size_t i = 0; i < std::min(gaps.size(), ListedUses); ++i)
        {
            listed += "\n  " + UseLine(gaps.at(i));
        }

        if (!gaps.empty())
        {
            FAIL_CHECK(std::format("the game's thread's first uses {} ({} in all, {} passed; frame, kind, ms, bytes, "
                                   "what):{}",
                                   when, gaps.size(), uses.size() - gaps.size(), listed));
        }

        CHECK(MCFirstUses::Dropped() == 0);
    }

    /// <summary>
    /// The guard's check: no first use in play but those of kinds still open; else the first ListedUses of the others,
    /// each a line.
    /// </summary>
    void RequireNoFirstUses(const std::vector<MCFirstUse>& uses)
    {
        RequireNoGaps(uses, StillOpen, "in play, of no kind still open");
    }

    /// <summary>
    /// Port-only (SPEC-memory.md's "Under the loading bar": the opening view): the frames counted from play's start
    /// (MCFirstUse::Frame) whose draws the load prepared: the one play starts in and the two after it, the first drawn
    /// among them (the test game's start-up turns then run on, a mech's next gestures read ahead as in play).
    /// </summary>
    constexpr int32_t OpeningFrames = 3;

    /// <summary>A crater or footprint a unit makes in play, its own item (SPEC-first-use.md's craters, step5-fill).</summary>
    constexpr std::string_view Craters = "craters.hda ";

    /// <summary>
    /// Whether <paramref name="use"/> is one the opening's check passes: the music's start, an HD movie's (a pilot's
    /// video the mission opens with), the interface's line art or a crater made in play (each its own item), not the
    /// opening view's.
    /// </summary>
    bool OpeningPasses(const MCFirstUse& use)
    {
        const bool music = (use.Kind == MCFirstUseKind::Open || use.Kind == MCFirstUseKind::Read) &&
                           (use.What.contains(MusicFiles) || use.What.contains(StereoMusicFiles));
        const bool made = use.What.starts_with(SharpPictures) || use.What.contains(Craters);
        return music || use.Kind == MCFirstUseKind::Movie || (use.Kind == MCFirstUseKind::Unpack && made);
    }

    /// <summary>
    /// The opening's check: nothing in play's first frames read, unpacked, waited on, decoded or opened for the first
    /// time on the game's thread, not even of the kinds still open in play (HD art's held entries unpacked among them),
    /// the music's and HD movies' starts, the interface's line art and craters made in play aside (OpeningPasses); else
    /// the first ListedUses, each a line.
    /// </summary>
    void RequireOpeningUsesNothing(const std::vector<MCFirstUse>& uses)
    {
        RequireNoGaps(
            uses, [](const MCFirstUse& use) { return use.Frame >= OpeningFrames || OpeningPasses(use); },
            "in play's first frames, not the music's, movies', line art's or craters'");
    }

    /// <summary>The app's name for its player's folder, as SDL keeps it (Main.cpp's PlayerFolder).</summary>
    constexpr const char* PlayerFolderName = "MechCommander Redux";

    /// <summary>
    /// The pack the guard plays with: --hd-pack's (absolute: the game works in the install's folder), else the one this
    /// machine's player plays with (the HD pack in the app's own player folder, as the game finds it there), else none:
    /// the original's art alone. Port-only (21 Nov): without --hd-pack the suite's guard played with no pack, so it caught
    /// no HD first use.
    /// </summary>
    std::filesystem::path GuardPack()
    {
        if (const std::optional<std::string_view> pack = MCTest::Option("hd-pack"); pack.has_value())
        {
            return std::filesystem::absolute(std::filesystem::path(*pack));
        }

        const std::unique_ptr<char, decltype(&SDL_free)> player(SDL_GetPrefPath(nullptr, PlayerFolderName), &SDL_free);

        if (player == nullptr)
        {
            return {};
        }

        const std::filesystem::path pack = MCFileSystem::FromUtf8(player.get()) / MCHdArt::DefaultFolder;
        std::error_code error;
        return std::filesystem::is_directory(pack, error) ? pack : std::filesystem::path();
    }

    /// <summary>The frames of play the guard's missions run: a minute of the game's.</summary>
    constexpr int32_t GuardPlayFrames = 900;
    /// <summary>The frames of the canyon's battle the guard stages: its first 40 seconds, the fight's first waves.</summary>
    constexpr int32_t GuardCanyonFrames = 1200;

    /// <summary>The guard: mission <paramref name="mission"/> played a minute as a player's, no first use in play.</summary>
    void GuardMission(int32_t mission)
    {
        if (!MCTestGame::Available())
        {
            return;
        }

        MCTestContextScope scope;
        StartAsPlayer(scope, mission, GuardPack());
        HdMemory memory;
        PlayBattle(GuardPlayFrames, memory);
        RequireNoFirstUses(MCFirstUses::Take());
    }

    /// <summary>
    /// The HD trace's use lines (MCHdArt's TraceUse): their mark, and their fields: the mark, the time, how, the folder,
    /// the frame's name and its microseconds.
    /// </summary>
    constexpr std::string_view TraceUseMark = "U\t";
    constexpr size_t TraceUseFields = 6;
    constexpr size_t TraceUseHow = 2;
    constexpr size_t TraceUseFolder = 3;
    /// <summary>How a use line says a frame was first drawn: kept as read ahead, taken from a reader, or read then.</summary>
    constexpr auto FirstDrawUses = std::to_array<std::string_view>({"kept", "taken", "read"});
    /// <summary>The opening list's lines (sprite/MCOpeningLists.h): a folder of the mission's, a packet of the player's mechs.</summary>
    constexpr std::string_view OpeningFolderLine = "F";
    constexpr std::string_view OpeningLanceLine = "L";

    /// <summary>Whether <paramref name="folder"/> is a packet's: its last part a number (<c>objects/shapes/614/0</c>).</summary>
    bool NumberedFolder(std::string_view folder)
    {
        const std::string_view last = folder.substr(folder.rfind('/') + 1);
        return !last.empty() && std::ranges::all_of(last, [](unsigned char c) { return std::isdigit(c) != 0; });
    }

    /// <summary>
    /// Port-only (the opening's list, sprite/MCOpeningLists.h): writes to <c>&lt;folder&gt;/&lt;mission&gt;.txt</c> the
    /// pack's packets the play that the HD trace <paramref name="trace"/> records first drew, in that order, each once:
    /// a folder of the mission's <c>F &lt;folder&gt;</c>, a packet of the player's mechs <c>L &lt;its part's PAK
    /// folder&gt; &lt;place&gt; &lt;packet&gt;</c> (a mech part's archive the mission's list lacks, as it leaves the
    /// player's out: MCScenario::HoldList), its place its archive's among the player's of that PAK in
    /// MCHdArt::OpeningLance's order (none, <c>L &lt;PAK&gt; &lt;packet&gt;</c>, where it isn't there). Only packets'
    /// folders, not the ground's or the interface's. Gives the lines written.
    /// </summary>
    size_t WriteOpening(const std::filesystem::path& trace, const std::filesystem::path& folder)
    {
        const std::string mission = Mission()->Scenarios.at(static_cast<size_t>(Mission()->CurrentScenario));
        std::unordered_set<std::string> missionMechs;

        for (const std::string& listed : Scenario()->HoldList(mission).Folders)
        {
            if (std::optional<std::string> archive = MCHdArt::MechPartArchive(listed); archive.has_value())
            {
                missionMechs.insert(std::move(*archive));
            }
        }

        // Each of the player's mechs' archives' place among those of its PAK.
        std::unordered_map<std::string, size_t> places;
        std::unordered_map<std::string, size_t> paks;

        for (const std::string& archive : MCHdArt::OpeningLance())
        {
            places.emplace(archive, paks[archive.substr(0, archive.rfind('/'))]++);
        }

        std::ifstream in(trace);
        REQUIRE(in.good());
        std::unordered_set<std::string> written;
        std::string lines;

        for (std::string line; std::getline(in, line);)
        {
            if (!line.starts_with(TraceUseMark))
            {
                continue;
            }

            std::vector<std::string_view> fields;

            for (const auto part : std::views::split(std::string_view(line), '\t'))
            {
                fields.emplace_back(part.begin(), part.end());
            }

            if (fields.size() < TraceUseFields || !std::ranges::contains(FirstDrawUses, fields[TraceUseHow]) ||
                !NumberedFolder(fields[TraceUseFolder]))
            {
                continue;
            }

            const std::string at(fields[TraceUseFolder]);
            const std::optional<std::string> archive = MCHdArt::MechPartArchive(at);
            // A packet of the archive's own, its number alone past it (mechs/legs90/7/51).
            const bool lance = archive.has_value() && !missionMechs.contains(*archive) && at.size() > archive->size() &&
                               at.find('/', archive->size() + 1) == std::string::npos;
            std::string row = std::format("{} {}", OpeningFolderLine, at);

            if (lance)
            {
                const std::string pak = archive->substr(0, archive->rfind('/'));
                const std::string packet = at.substr(archive->size() + 1);
                const auto place = places.find(*archive);
                row = place != places.end() && place->second < MCOpeningLists::AnyPlace
                          ? std::format("{} {} {} {}", OpeningLanceLine, pak, place->second, packet)
                          : std::format("{} {} {}", OpeningLanceLine, pak, packet);
            }

            if (written.insert(row).second)
            {
                lines += row + '\n';
            }
        }

        std::filesystem::create_directories(folder);
        std::ofstream(folder / MCFileSystem::FromUtf8(mission + ".txt"), std::ios::binary) << lines;
        return written.size();
    }
}

TEST_CASE_ISOLATED("game: in mission 1's battle the game's thread reads and unpacks nothing after the load")
{
    GuardMission(1);
}

TEST_CASE_ISOLATED("game: in mission 10's battle the game's thread reads and unpacks nothing after the load")
{
    GuardMission(10);
}

TEST_CASE_ISOLATED("game: in the canyon's battle the game's thread reads and unpacks nothing after the load")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCBattleSpec spec = CanyonSpec(GuardCanyonFrames);
    const std::expected<void, std::string> put = MCTrailerMission::Put(spec.Force);
    REQUIRE(put.has_value());
    MCTestContextScope scope;
    StartAsPlayer(scope, spec.Mission, GuardPack());
    HdMemory memory;
    PlayStaged(spec, memory);
    RequireNoFirstUses(MCFirstUses::Take());
}

namespace
{
    /// <summary>
    /// What a picture's first use names (SPEC-menus.md: no late read): one the menus read, made or waited for on the
    /// game's thread (MCRmlArt names its own, the game's TGAs among them), an app's PNG read, a briefing map's 1998
    /// file read, an HD copy read from the pack (or its archive's directory). Not the 1998 palette's TGA
    /// (MCLogistics::ShowLogScreen's, as the main menu shows again): the game's own, listed.
    /// </summary>
    constexpr auto PictureMarks =
        std::to_array<std::string_view>({"menus' picture", ".png", ".log.tga", "menus.hda", "maps.hda"});
    /// <summary>
    /// What the campaign's load reads at NEW CAMPAIGN's press besides its mission: its first map's 1998 file, for the
    /// map's size (MCLogisticsCampaign's ReadZoneMarks): the game's own, listed.
    /// </summary>
    constexpr auto CampaignLoadMarks = std::to_array<std::string_view>({".log.tga"});
    /// <summary>
    /// What a menus' document's first use names (SPEC-menus.md: no stutter): its file read on the game's thread
    /// (MCRmlFiles), or the document read or styled there (MCRmlScreen).
    /// </summary>
    constexpr auto MenusFileMarks = std::to_array<std::string_view>({"menus' file"});
    constexpr auto DocumentMarks = std::to_array<std::string_view>({"menus' file", "menus' document"});

    /// <summary>Whether <paramref name="use"/> names any of <paramref name="marks"/>, in any case.</summary>
    bool UseNames(const MCFirstUse& use, std::span<const std::string_view> marks)
    {
        std::string what = use.What;
        std::ranges::transform(what, what.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return std::ranges::any_of(marks, [&what](std::string_view mark) { return what.contains(mark); });
    }

    /// <summary>
    /// <paramref name="uses"/> listed, each a line led by <paramref name="when"/>; failed when one is a picture's read
    /// or decode on the game's thread (PictureMarks), but the game's own <paramref name="games"/> names (the menus'
    /// documents' reads are listed, their own item).
    /// </summary>
    void RequireNoPictureUses(const std::vector<MCFirstUse>& uses, std::string_view when,
                              std::span<const std::string_view> games = {})
    {
        for (const MCFirstUse& use : uses)
        {
            std::cout << std::format("  {}: {}\n", when, UseLine(use));
        }

        RequireNoGaps(
            uses, [games](const MCFirstUse& use) { return !UseNames(use, PictureMarks) || UseNames(use, games); },
            when);
    }

    /// <summary>The mission the results' test plays (mission 1: three pilots, a 'Mech each).</summary>
    constexpr int32_t ResultsMission = 1;
    /// <summary>The frames the results are watched for: the count's first second.</summary>
    constexpr int32_t ResultsFrames = 15;
}

/// <summary>
/// Port-only (SPEC-menus.md: no late read): the remade results come up the frame a mission's end is decided, with no
/// lead for a read; their pictures (the pilots' faces, their 'Mechs' outlines' colours, the objectives' marks) were
/// read and made as the mission's interface started (MCResultsMenu::ReadPicturesAhead), so their first frames read and
/// decode none on the game's thread. With the player's pack when there (GuardPack), else the 1998 art.
/// </summary>
TEST_CASE_ISOLATED("game: the remade results' first frames read and decode no picture on the game's thread")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCTestContextScope scope;
    StartAsPlayer(scope, ResultsMission, GuardPack(), true);
    MCFirstUses::Take();
    MCResultsMenu::Show();

    for (int32_t frame = 0; frame < ResultsFrames; ++frame)
    {
        MCTestGame::RunFrame(PlayFrameSeconds);
    }

    REQUIRE(MCResultsMenu::Up());
    RequireNoPictureUses(MCFirstUses::Take(), "as the results came up");
    MCResultsMenu::Close();
}

namespace
{
    /// <summary>
    /// The frames a screen is watched for once its change is over: its fade's end and its first second.
    /// </summary>
    constexpr int32_t ScreenFrames = 15;

    /// <summary>
    /// The game's thread's first uses from a press (<paramref name="press"/>) through its change of screen and the new
    /// screen's first frames, listed as <paramref name="name"/>'s; failed on a picture's (RequireNoPictureUses), but
    /// the game's own <paramref name="games"/> names.
    /// </summary>
    void PressReadsNoPicture(std::string_view name, const std::function<void()>& press,
                             std::span<const std::string_view> games = {})
    {
        MCFirstUses::PlayStarted();
        press();
        REQUIRE(MCTestGame::FinishChanges());

        for (int32_t frame = 0; frame < ScreenFrames; ++frame)
        {
            MCTestGame::RunFrame(PlayFrameSeconds);
        }

        std::vector<MCFirstUse> uses = MCFirstUses::Take();
        MCFirstUses::PlayEnded();
        RequireNoPictureUses(uses, std::format("after {}'s press", name), games);
    }

    /// <summary>The longest a screen's hidden pictures are waited for (the menus' readers', in real time).</summary>
    constexpr std::chrono::seconds MostHiddenWait{10};

    /// <summary>Frames run until <paramref name="screen"/>'s hidden pictures are in (at most MostHiddenWait).</summary>
    void WaitForHiddenPictures(const MCRmlScreen& screen)
    {
        const auto start = std::chrono::steady_clock::now();

        while (!screen.HiddenPicturesIn() && std::chrono::steady_clock::now() - start < MostHiddenWait)
        {
            MCTestGame::RunFrame(PlayFrameSeconds);
        }

        REQUIRE(screen.HiddenPicturesIn());
    }
}

/// <summary>
/// Port-only (SPEC-menus.md: a screen fades in once its first frame is whole, every picture in, no late read): each
/// remade screen the main menu opens (PREFERENCES, LOAD GAME, CAMPAIGNS, SOLO MISSIONS), back to the main menu, and the
/// campaign's BRIEFING (NEW CAMPAIGN's) and its other tabs, as a player's app shows them (the player's pack when there,
/// GuardPack), read and decode no picture on the game's thread from the press on: their pictures were read ahead as
/// each was prepared, its fade waiting for those it shows. The documents' reads are listed (their own item).
/// </summary>
TEST_CASE_ISOLATED("menus: each remade screen's press reads and decodes no picture on the game's thread")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const std::filesystem::path pack = GuardPack();
    MCTestGame::BootOptions.Started = [pack] { UsePlayersHd(pack); };
    MCTestGame::BootOptions.PicturesAtOnce = false;
    MCRenderer::RequestGpuDrawing(MCGpuDrawing::On);
    REQUIRE(MCTestGame::StartLogistics());

    const auto through = [](MCScreenFlow::MCScreenId id) { return [id] { REQUIRE(MCScreenFlow::Open(id)); }; };
    const auto back = [] { REQUIRE(MCScreenFlow::Back()); };
    PressReadsNoPicture("PREFERENCES", through(MCMenuScreens::Preferences()));
    PressReadsNoPicture("PREFERENCES' BACK", back);
    PressReadsNoPicture("LOAD GAME", through(MCMenuScreens::Load()));
    PressReadsNoPicture("LOAD GAME's BACK", back);
    PressReadsNoPicture("CAMPAIGNS", through(MCMenuScreens::Campaigns()));
    PressReadsNoPicture("CAMPAIGNS' BACK", back);
    PressReadsNoPicture("SOLO MISSIONS", through(MCMenuScreens::Solo()));
    PressReadsNoPicture("SOLO MISSIONS' BACK", back);
    PressReadsNoPicture(
        "NEW CAMPAIGN", [] { MCMainMenuModel::NewCampaign(MCSaves::MCCampaign::Original); }, CampaignLoadMarks);

    // BRIEFING's other tabs: their pictures were read ahead with it, hidden (MCRmlArt::HiddenSourcesOf).
    const MCOptionalRef<MCCampaignScreen> campaign = MCCampaignMenu::Screen();
    REQUIRE(campaign.has_value());
    MCCampaignScreen& screen = campaign->get();
    WaitForHiddenPictures(screen);
    PressReadsNoPicture("PURCHASING", [&screen] { screen.ChooseTab(MCCampaignScreen::MCTab::Purchasing); });
    // Shown at the press, its pictures in (a tab waits only for those not in yet).
    CHECK(screen.Tab() == MCCampaignScreen::MCTab::Purchasing);

    // PURCHASING's other kinds, whose rows are made as each is chosen: their pictures read ahead with the screen's
    // hidden ones (MCCampaignScreen::LaterPictures), COMPONENTS' 21 icons among them.
    using MCKind = MCLogisticsTabs::MCKind;
    WaitForHiddenPictures(screen);

    for (const auto& [kind, name] : {std::pair{MCKind::Components, "PURCHASING's COMPONENTS"},
                                     std::pair{MCKind::MechWarriors, "PURCHASING's MECHWARRIORS"},
                                     std::pair{MCKind::Vehicles, "PURCHASING's VEHICLES"}})
    {
        PressReadsNoPicture(name, [&screen, kind] { screen.Logistics().ChooseKind(kind); });
    }

    PressReadsNoPicture("MECH BAY", [&screen] { screen.ChooseTab(MCCampaignScreen::MCTab::MechBay); });
    CHECK(screen.Tab() == MCCampaignScreen::MCTab::MechBay);
}

namespace
{
    /// <summary>The longest the menus' readers are held (a test's REQUIRE failing before it lets them go).</summary>
    constexpr std::chrono::seconds MostHold{10};
    /// <summary>The frames a tab pressed is watched for with the readers held: well under its longest wait.</summary>
    constexpr int32_t HeldFrames = 5;

    /// <summary>
    /// The menus' readers held, as a slow disk holds them: each runs a wait until <see cref="Open"/> (or MostHold),
    /// so the pictures asked of them after wait their turn.
    /// </summary>
    class MCHeldReaders
    {
    public:
        MCHeldReaders()
        {
            for (size_t reader = 0; reader < MCRmlArt::MenusReaders; ++reader)
            {
                MCRmlArt::OnReader(
                    [gate = _Gate]
                    {
                        std::unique_lock lock(gate->Lock);
                        ++gate->Holding;
                        gate->Changed.notify_all();
                        gate->Changed.wait_for(lock, MostHold, [&gate] { return gate->Open; });
                    });
            }
        }

        ~MCHeldReaders() { Open(); }

        MCHeldReaders(const MCHeldReaders&) = delete;
        MCHeldReaders& operator=(const MCHeldReaders&) = delete;

        /// <summary>Whether every reader is held (waited for, at most MostHold).</summary>
        bool Holding()
        {
            std::unique_lock lock(_Gate->Lock);
            return _Gate->Changed.wait_for(lock, MostHold, [this] { return _Gate->Holding == MCRmlArt::MenusReaders; });
        }

        /// <summary>The readers let go.</summary>
        void Open()
        {
            {
                const std::scoped_lock lock(_Gate->Lock);
                _Gate->Open = true;
            }

            _Gate->Changed.notify_all();
        }

    private:
        struct MCGate
        {
            std::mutex Lock;
            std::condition_variable Changed;
            size_t Holding = 0;
            bool Open = false;
        };

        // Shared with the readers' waits, which may outlive the test's frame.
        std::shared_ptr<MCGate> _Gate = std::make_shared<MCGate>();
    };

    /// <summary>
    /// The work given the menus' readers done (each then runs a wait of the test's, let go at once): no read runs on as
    /// the test's process ends.
    /// </summary>
    void WaitForReaders()
    {
        MCHeldReaders idle;
        REQUIRE(idle.Holding());
    }
}

/// <summary>
/// Port-only (the WIP 14 review): a campaign tab pressed before its pictures are in (a disk slower than the click:
/// the menus' readers held, what was read ahead forgotten) keeps the tab shown until they are, then shows, its first
/// frames reading and decoding no picture on the game's thread. Before, it showed at once and its first frame finished
/// the reads there. The WIP 15 review's: its pictures listed once as it was pressed, not again each frame it waits.
/// </summary>
TEST_CASE_ISOLATED("menus: a campaign tab pressed before its pictures are in keeps the tab shown until they are")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    using MCTab = MCCampaignScreen::MCTab;
    const std::filesystem::path pack = GuardPack();
    MCTestGame::BootOptions.Started = [pack] { UsePlayersHd(pack); };
    MCTestGame::BootOptions.PicturesAtOnce = false;
    MCRenderer::RequestGpuDrawing(MCGpuDrawing::On);
    REQUIRE(MCTestGame::StartLogistics());
    MCMainMenuModel::NewCampaign(MCSaves::MCCampaign::Original);
    REQUIRE(MCTestGame::FinishChanges());
    const MCOptionalRef<MCCampaignScreen> campaign = MCCampaignMenu::Screen();
    REQUIRE(campaign.has_value());
    MCCampaignScreen& screen = campaign->get();
    WaitForHiddenPictures(screen);
    REQUIRE(screen.Tab() == MCTab::Briefing);

    MCHeldReaders held;
    REQUIRE(held.Holding());
    MCRmlArt::Forget();
    MCFirstUses::PlayStarted();
    const size_t lists = screen.PictureLists();
    screen.ChooseTab(MCTab::MechBay);

    for (int32_t frame = 0; frame < HeldFrames; ++frame)
    {
        MCTestGame::RunFrame(PlayFrameSeconds);
    }

    CHECK(screen.Tab() == MCTab::Briefing);
    CHECK(screen.WantedTab() == MCTab::MechBay);
    CHECK_EQ(screen.PictureLists(), lists + 1);
    held.Open();
    const auto start = std::chrono::steady_clock::now();

    while (screen.Tab() != MCTab::MechBay && std::chrono::steady_clock::now() - start < MostHiddenWait)
    {
        MCTestGame::RunFrame(PlayFrameSeconds);
    }

    REQUIRE(screen.Tab() == MCTab::MechBay);
    CHECK(!screen.WantedTab().has_value());

    for (int32_t frame = 0; frame < ScreenFrames; ++frame)
    {
        MCTestGame::RunFrame(PlayFrameSeconds);
    }

    std::vector<MCFirstUse> uses = MCFirstUses::Take();
    MCFirstUses::PlayEnded();
    RequireNoPictureUses(uses, "after MECH BAY's early press");
    WaitForReaders();
}

namespace
{
    /// <summary>
    /// The campaign begun anew as a player's app shows it (the player's pack when there, GuardPack), on PURCHASING with
    /// every picture read ahead for it in.
    /// </summary>
    MCCampaignScreen& StartOnPurchasing()
    {
        const std::filesystem::path pack = GuardPack();
        MCTestGame::BootOptions.Started = [pack] { UsePlayersHd(pack); };
        MCTestGame::BootOptions.PicturesAtOnce = false;
        MCRenderer::RequestGpuDrawing(MCGpuDrawing::On);
        REQUIRE(MCTestGame::StartLogistics());
        MCMainMenuModel::NewCampaign(MCSaves::MCCampaign::Original);
        REQUIRE(MCTestGame::FinishChanges());
        const MCOptionalRef<MCCampaignScreen> campaign = MCCampaignMenu::Screen();
        REQUIRE(campaign.has_value());
        MCCampaignScreen& screen = campaign->get();
        WaitForHiddenPictures(screen);
        screen.ChooseTab(MCCampaignScreen::MCTab::Purchasing);
        REQUIRE(screen.Tab() == MCCampaignScreen::MCTab::Purchasing);
        WaitForHiddenPictures(screen);
        // PURCHASING drawn once, so what it draws (its parts' dots, which BRIEFING doesn't) is in before a test forgets
        // what was read ahead: the waits above run no frame when the pictures were in already.
        MCTestGame::RunFrame(PlayFrameSeconds);
        REQUIRE(screen.Logistics().Kind() == MCLogisticsTabs::MCKind::Mechs);
        return screen;
    }
}

/// <summary>
/// Port-only (the WIP 15 review): a kind chosen on PURCHASING before its pictures are in (the store changed since they
/// were read ahead, or a disk slower than the click: the menus' readers held, what was read ahead forgotten) keeps the
/// kind shown until they are, as a tab pressed does, its pictures listed once; then shows, its first frames reading and
/// decoding no picture on the game's thread. Before, it showed at once and its first frame read them there.
/// </summary>
TEST_CASE_ISOLATED("menus: a kind chosen on PURCHASING before its pictures are in keeps the kind shown until they are")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    using MCKind = MCLogisticsTabs::MCKind;
    MCCampaignScreen& screen = StartOnPurchasing();
    const MCCampaignScreen::MCKindChoice components{.Stock = false, .Choice = static_cast<int>(MCKind::Components)};
    REQUIRE(!screen.Logistics().PicturesOf(MCKind::Components).empty());

    MCHeldReaders held;
    REQUIRE(held.Holding());
    MCRmlArt::Forget();
    MCFirstUses::PlayStarted();
    const size_t lists = screen.PictureLists();
    screen.ChooseKind(components);

    for (int32_t frame = 0; frame < HeldFrames; ++frame)
    {
        MCTestGame::RunFrame(PlayFrameSeconds);
    }

    CHECK(screen.Logistics().Kind() == MCKind::Mechs);
    CHECK(screen.WantedKind() == components);
    CHECK_EQ(screen.PictureLists(), lists + 1);
    held.Open();
    const auto start = std::chrono::steady_clock::now();

    while (screen.Logistics().Kind() != MCKind::Components && std::chrono::steady_clock::now() - start < MostHiddenWait)
    {
        MCTestGame::RunFrame(PlayFrameSeconds);
    }

    REQUIRE(screen.Logistics().Kind() == MCKind::Components);
    CHECK(!screen.WantedKind().has_value());

    for (int32_t frame = 0; frame < ScreenFrames; ++frame)
    {
        MCTestGame::RunFrame(PlayFrameSeconds);
    }

    std::vector<MCFirstUse> uses = MCFirstUses::Take();
    MCFirstUses::PlayEnded();
    RequireNoPictureUses(uses, "after COMPONENTS' early choice");
    WaitForReaders();
}

/// <summary>
/// Port-only (the WIP 15 review): PURCHASING brought back by RETURN TO GAME (what was read ahead forgotten on the main
/// menu) shows with its lists' other kinds' pictures in, checked in the change's dark as a tab pressed is: COMPONENTS
/// chosen at once reads and decodes no picture on the game's thread. It was set up without the tab's check, those
/// pictures read ahead unwaited, so a quick COMPONENTS drew icons still being read.
/// </summary>
TEST_CASE_ISOLATED("menus: PURCHASING brought back by RETURN TO GAME shows with its other kinds' pictures in")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    using MCKind = MCLogisticsTabs::MCKind;
    REQUIRE(!StartOnPurchasing().Logistics().PicturesOf(MCKind::Components).empty());
    MCMenuScreens::LeaveCampaign();
    REQUIRE(MCTestGame::FinishChanges());
    MCRmlArt::Forget();
    MCTestGuest::ClickOn(MCMainPanel::Main, "return");
    const MCOptionalRef<MCCampaignScreen> campaign = MCCampaignMenu::Screen();
    REQUIRE(campaign.has_value());
    MCCampaignScreen& screen = campaign->get();
    const auto start = std::chrono::steady_clock::now();

    while (!screen.Shown() && std::chrono::steady_clock::now() - start < MostHiddenWait)
    {
        MCTestGame::RunFrame(PlayFrameSeconds);
    }

    REQUIRE(screen.Shown());
    REQUIRE(screen.Tab() == MCCampaignScreen::MCTab::Purchasing);
    const MCOptionalRef<MCRmlMenus> menus = MCRmlMenus::Running();
    REQUIRE(menus.has_value());
    CHECK(MCRmlArt::Drawable(screen.Logistics().PicturesOf(MCKind::Components), menus->get().Hd()));
    CHECK(MCRmlArt::Drawable(screen.Logistics().PicturesOf(MCKind::MechWarriors), menus->get().Hd()));

    // COMPONENTS chosen as it shows (the lists' own choice, no kind's wait).
    MCFirstUses::PlayStarted();
    screen.Logistics().ChooseKind(MCKind::Components);

    for (int32_t frame = 0; frame < ScreenFrames; ++frame)
    {
        MCTestGame::RunFrame(PlayFrameSeconds);
    }

    std::vector<MCFirstUse> uses = MCFirstUses::Take();
    MCFirstUses::PlayEnded();
    RequireNoPictureUses(uses, "after COMPONENTS chosen as PURCHASING came back");
    WaitForReaders();
}

namespace
{
    /// <summary>The missions LOAD GAME's pick test saves the campaign at, a save each (their maps differ).</summary>
    constexpr std::array<int32_t, 3> PickedMissions = {0, 1, 2};
    /// <summary>The longest a picked save's map is waited for (the menus' readers', in real time).</summary>
    constexpr std::chrono::seconds MostMapWait{10};
}

/// <summary>
/// Port-only (SPEC-menus.md: no late read): LOAD GAME's pick moved from save to save, as a player's app shows it (the
/// player's pack when there, GuardPack), reads and decodes no map on the game's thread: each picked save's map is read
/// and decoded on the menus' readers, its HD copy asked for from what they decode, and drawn once made. The pick read
/// and decoded it on the game's thread, and the map's draw read it again there.
/// </summary>
TEST_CASE_ISOLATED("menus: LOAD GAME's pick moved from save to save reads and decodes no map on the game's thread")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const std::filesystem::path pack = GuardPack();
    MCTestGame::BootOptions.Started = [pack] { UsePlayersHd(pack); };
    MCTestGame::BootOptions.PicturesAtOnce = false;
    MCRenderer::RequestGpuDrawing(MCGpuDrawing::On);
    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));

    // A save of the campaign at each of three missions, then the main menu.
    MCMainMenuModel::NewCampaign(MCSaves::MCCampaign::Original);
    REQUIRE(MCTestGame::FinishChanges());
    const std::shared_ptr<MCLogistics> logistics = GlobalLog();
    const int32_t mission = logistics->CurrentMission;

    for (const int32_t picked : PickedMissions)
    {
        logistics->CurrentMission = picked;
        REQUIRE_EQ(MCLogistics::SaveCampaign(std::format("Mission {}", picked)), 0);
    }

    logistics->CurrentMission = mission;
    MCMenuScreens::LeaveCampaign();
    REQUIRE(MCTestGame::FinishChanges());
    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Load()));
    REQUIRE(MCTestGame::FinishChanges());
    REQUIRE(MCSavesMenu::Screen().has_value());
    MCSavesScreen& screen = MCSavesMenu::Screen()->get();
    REQUIRE_EQ(screen.Saves().size(), PickedMissions.size());

    // Each row picked in turn (the newest, picked as it opened, last): its map drawn once made, none read here.
    for (int row = 1; row <= static_cast<int>(PickedMissions.size()); ++row)
    {
        const int picked = row % static_cast<int>(PickedMissions.size());
        MCTest::Scope entry(screen.Saves()[static_cast<size_t>(picked)]);
        MCFirstUses::PlayStarted();
        screen.Pick(picked);
        REQUIRE(!screen.MapSource().empty());
        const auto start = std::chrono::steady_clock::now();

        while (screen.MapShown() != screen.MapSource() && std::chrono::steady_clock::now() - start < MostMapWait)
        {
            MCTestGame::RunFrame(PlayFrameSeconds);
        }

        CHECK_EQ(screen.MapShown(), screen.MapSource());

        for (int32_t frame = 0; frame < ScreenFrames; ++frame)
        {
            MCTestGame::RunFrame(PlayFrameSeconds);
        }

        std::vector<MCFirstUse> uses = MCFirstUses::Take();
        MCFirstUses::PlayEnded();
        RequireNoPictureUses(uses, std::format("after picking {}", screen.Saves()[static_cast<size_t>(picked)]));
    }
}

/// <summary>
/// LOAD GAME's pick moved on to another save of the same mission before the first one's map is in (the usual list: a
/// mission's saves side by side): the map read for the first is kept and drawn once made, none read on the game's
/// thread. The second pick asked for a read of its own, which skipped the map being read and dropped the first's read,
/// so the map's draw read and decoded it on the game's thread.
/// </summary>
TEST_CASE_ISOLATED("menus: LOAD GAME's pick moved to another save of the same mission keeps its map's read")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const std::filesystem::path pack = GuardPack();
    MCTestGame::BootOptions.Started = [pack] { UsePlayersHd(pack); };
    MCTestGame::BootOptions.PicturesAtOnce = false;
    MCRenderer::RequestGpuDrawing(MCGpuDrawing::On);
    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));

    // Two saves of a mission whose map nothing has drawn, and one of the mission the campaign opened on.
    constexpr std::string_view First = "Mission 1";
    constexpr std::string_view Second = "Mission 1 again";
    constexpr std::string_view Opening = "Mission 0";
    MCMainMenuModel::NewCampaign(MCSaves::MCCampaign::Original);
    REQUIRE(MCTestGame::FinishChanges());
    const std::shared_ptr<MCLogistics> logistics = GlobalLog();
    const int32_t mission = logistics->CurrentMission;
    logistics->CurrentMission = 1;
    REQUIRE_EQ(MCLogistics::SaveCampaign(std::string(First)), 0);
    REQUIRE_EQ(MCLogistics::SaveCampaign(std::string(Second)), 0);
    logistics->CurrentMission = 0;
    REQUIRE_EQ(MCLogistics::SaveCampaign(std::string(Opening)), 0);
    logistics->CurrentMission = mission;
    MCMenuScreens::LeaveCampaign();
    REQUIRE(MCTestGame::FinishChanges());
    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Load()));
    REQUIRE(MCTestGame::FinishChanges());
    REQUIRE(MCSavesMenu::Screen().has_value());
    MCSavesScreen& screen = MCSavesMenu::Screen()->get();
    const auto rowOf = [&screen](std::string_view name)
    {
        const auto found = std::ranges::find(screen.Saves(), name);
        REQUIRE(found != screen.Saves().end());
        return static_cast<int>(std::distance(screen.Saves().begin(), found));
    };

    // The opening mission's save picked and its map drawn, then the two saves of the other, one frame apart from none.
    const auto waitForMap = [&screen]
    {
        const auto start = std::chrono::steady_clock::now();

        while (screen.MapShown() != screen.MapSource() && std::chrono::steady_clock::now() - start < MostMapWait)
        {
            MCTestGame::RunFrame(PlayFrameSeconds);
        }

        CHECK_EQ(screen.MapShown(), screen.MapSource());
    };

    screen.Pick(rowOf(Opening));
    waitForMap();
    const std::string opening = screen.MapSource();
    MCFirstUses::PlayStarted();
    screen.Pick(rowOf(First));
    const std::string map = screen.MapSource();
    REQUIRE(map != opening);
    screen.Pick(rowOf(Second));
    REQUIRE_EQ(screen.MapSource(), map);
    CHECK(screen.MapShown() != map);
    waitForMap();

    for (int32_t frame = 0; frame < ScreenFrames; ++frame)
    {
        MCTestGame::RunFrame(PlayFrameSeconds);
    }

    std::vector<MCFirstUse> uses = MCFirstUses::Take();
    MCFirstUses::PlayEnded();
    RequireNoPictureUses(uses, "after picking two saves of one mission");
}

namespace
{
    /// <summary>The longest a change of screen is watched for, a frame at a time (its fades and its dark).</summary>
    constexpr int32_t MostChangeFrames = 600;

    /// <summary>
    /// The change of screen <paramref name="press"/> starts, run a frame at a time to its end: failed when the
    /// document of the screen <paramref name="made"/> names is read while the screen before still shows (fading out),
    /// or when a menus' file is read on the game's thread (MCRmlFiles::ReadAhead read them), listed as
    /// <paramref name="name"/>'s.
    /// </summary>
    void PressReadsDocumentInTheDark(std::string_view name, const std::function<void()>& press,
                                     const std::function<bool()>& made)
    {
        MCFirstUses::PlayStarted();
        press();
        REQUIRE(MCScreenChange::Running());
        bool readLive = false;
        int32_t frames = 0;

        for (; frames < MostChangeFrames && MCScreenChange::Running(); ++frames)
        {
            readLive = readLive || (MCScreenChange::Phase() == MCScreenChange::MCPhase::Out && made());
            MCTestGame::RunFrame(PlayFrameSeconds);
        }

        REQUIRE(!MCScreenChange::Running());
        CHECK(made());

        if (readLive)
        {
            FAIL_CHECK(std::format("{}: its document was read as the screen before faded out", name));
        }

        std::vector<MCFirstUse> uses = MCFirstUses::Take();
        MCFirstUses::PlayEnded();

        for (const MCFirstUse& use : uses)
        {
            std::cout << std::format("  after {}'s press: {}\n", name, UseLine(use));
        }

        RequireNoGaps(
            uses, [](const MCFirstUse& use) { return !UseNames(use, MenusFileMarks); },
            std::format("after {}'s press, a menus' file", name));
    }
}

/// <summary>
/// Port-only (SPEC-menus.md: no stutter): a screen whose document is read at its press reads it in frames no one sees,
/// once the screen before has faded out whole, and its files on the menus' readers from the press (MCRmlFiles::
/// ReadAhead), none on the game's thread: Preferences, made afresh at each press (2.3-4.8 ms on the M4 Pro before,
/// 28 Nov), and the campaign's screens, at NEW CAMPAIGN (5.7 ms).
/// </summary>
TEST_CASE_ISOLATED("menus: Preferences and the campaign's screens read their documents only once the screen before "
                   "is dark")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCTestGame::BootOptions.PicturesAtOnce = false;
    MCRenderer::RequestGpuDrawing(MCGpuDrawing::On);
    REQUIRE(MCTestGame::StartLogistics());
    REQUIRE(MCTestGame::FinishChanges());

    PressReadsDocumentInTheDark(
        "PREFERENCES", [] { REQUIRE(MCScreenFlow::Open(MCMenuScreens::Preferences())); },
        []
        {
            const MCGuiHandle<MCRmlScreen> prefs = MCRmlFlow::Made("preferences");
            return prefs && prefs->Document().has_value();
        });
    REQUIRE(MCScreenFlow::Back());
    REQUIRE(MCTestGame::FinishChanges());
    // Made afresh: read again at the next press, in the dark again.
    PressReadsDocumentInTheDark(
        "PREFERENCES again", [] { REQUIRE(MCScreenFlow::Open(MCMenuScreens::Preferences())); },
        []
        {
            const MCGuiHandle<MCRmlScreen> prefs = MCRmlFlow::Made("preferences");
            return prefs && prefs->Document().has_value();
        });
    REQUIRE(MCScreenFlow::Back());
    REQUIRE(MCTestGame::FinishChanges());
    PressReadsDocumentInTheDark(
        "NEW CAMPAIGN", [] { MCMainMenuModel::NewCampaign(MCSaves::MCCampaign::Original); },
        []
        {
            const MCOptionalRef<MCCampaignScreen> campaign = MCCampaignMenu::Screen();
            return campaign.has_value() && campaign->get().Document().has_value();
        });
    CHECK(MCCampaignMenu::Shown());
}

/// <summary>
/// Port-only (SPEC-menus.md: no stutter): the pause and its ALL PREFERENCES, read and laid out under the mission's
/// loading bar (MCPauseScreen::ReadAhead) and kept hidden between their opens, open in a battle (and again after CANCEL
/// and RESUME) reading, styling and laying out no document and reading no file or picture on the game's thread (the
/// pause 9.0-9.6 ms there on the M4 Pro before, 28 Nov; Preferences, several times its size, was built at each press).
/// With the player's pack when there (GuardPack), else the 1998 art.
/// </summary>
TEST_CASE_ISOLATED("game: the pause key and its ALL PREFERENCES in a battle read no document, file or picture on the "
                   "game's thread")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCTestContextScope scope;
    StartAsPlayer(scope, ResultsMission, GuardPack(), true);
    MCFirstUses::Take();

    for (int32_t open = 0; open < 2; ++open)
    {
        MCPauseScreen::OpenOverMission();
        REQUIRE(MCPauseScreen::Shows());
        const auto runFrames = []
        {
            for (int32_t frame = 0; frame < ScreenFrames; ++frame)
            {
                MCTestGame::RunFrame(PlayFrameSeconds);
            }
        };

        runFrames();
        const std::shared_ptr<MCPauseScreen> pause = MCRemadeTest::OnTop<MCPauseScreen>(MCRemadeTest::MCLayer::Mission);
        REQUIRE(pause != nullptr);
        REQUIRE(MCRemadeTest::Press(*pause, "all"));
        REQUIRE(MCRemadeTest::OnTop<MCPrefsScreen>(MCRemadeTest::MCLayer::Mission) != nullptr);
        runFrames();
        // CANCEL (Escape): the pause again; RESUME (Escape): the battle.
        MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
        REQUIRE(MCRemadeTest::OnTop<MCPauseScreen>(MCRemadeTest::MCLayer::Mission) == pause);
        runFrames();
        MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
        REQUIRE(!MCPauseScreen::Shows());
        MCTestGame::RunFrame(PlayFrameSeconds);
    }

    const std::vector<MCFirstUse> uses = MCFirstUses::Take();

    for (const MCFirstUse& use : uses)
    {
        std::cout << std::format("  as the pause opened: {}\n", UseLine(use));
    }

    RequireNoGaps(
        uses, [](const MCFirstUse& use) { return !UseNames(use, PictureMarks) && !UseNames(use, DocumentMarks); },
        "as the pause and its Preferences opened in the battle");
    MCPauseScreen::MissionEnding();
}

/// <summary>
/// Port-only (the opening view's test): the campaign mission it plays, whose opening view holds map objects release 9
/// drew from the pack in play's first frame (waited on: 6.9 ms, 19 Nov).
/// </summary>
constexpr int32_t OpeningMission = 3;

/// <summary>
/// Port-only (SPEC-memory.md's "Under the loading bar": the opening view): play's first frames in mission 3, as a
/// player's, with the guard's pack (GuardPack), read, unpack and wait on nothing on the game's thread: the load read and
/// unpacked what its view and the ring around it draw, and put it on the GPU.
/// </summary>
TEST_CASE_ISOLATED("game: play's first frames in mission 3 read and unpack nothing on the game's thread")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCTestContextScope scope;
    StartAsPlayer(scope, OpeningMission, GuardPack());
    HdMemory memory;
    PlayBattle(OpeningFrames, memory);
    RequireOpeningUsesNothing(MCFirstUses::Take());
}

/// <summary>
/// Port-only (SPEC-memory.md's "Under the loading bar": the opening view): a player's load of mission 3 with the guard's
/// pack reads no frame's colours again: the opening view's frames that went up under the bar (or from the briefing) let
/// go of theirs, and the frame log's count of them comes from their sizes (22 Nov: it read each one's again to count it).
/// </summary>
TEST_CASE_ISOLATED("game: a load reads no frame's colours again to count its opening view")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const std::filesystem::path pack = GuardPack();

    if (pack.empty())
    {
        return;
    }

    constexpr std::string_view OpeningNote = "the opening view: ";
    MCTestContextScope scope;
    const MCScratchFolder folder("mc_first_use_tests", "opening-view-count");
    const std::filesystem::path log = folder.Path() / "load.framelog";
    REQUIRE(MCFrameLog::Open(log));
    const size_t again = MCHdArt::ColorsReadAgain();
    StartAsPlayer(scope, OpeningMission, pack);
    const size_t readAgain = MCHdArt::ColorsReadAgain() - again;
    const MCHdArt::GpuFill fill = MCHdArt::GpuFillNow();
    // The test game's frames don't move the log's on: its first frame, which the notes so far go to, then written.
    MCFrameLog::NextFrame();
    MCFrameLog::NextFrame();
    MCFrameLog::Close();
    std::ifstream in(log);
    const std::string text((std::istreambuf_iterator<char>(in)), {});
    const size_t note = text.find(OpeningNote);
    REQUIRE(note != std::string::npos);
    std::cout << "  " << text.substr(note, text.find('\n', note) - note) << "; " << fill.Up << " frames up, "
              << (fill.Fits ? "the mission whole" : "its opening") << "\n";
    CHECK(fill.Up > 0);
    CHECK_EQ(readAgain, 0);
}

/// <summary>
/// Port-only (the opening view): the same for the canyon's battle, its staged force as the benchmark plays it, at the
/// zoom play opens at: the battle's own zoom from its first frame (540 lines, eased) is the zoom's read-ahead's, as a
/// player's is.
/// </summary>
TEST_CASE_ISOLATED("game: play's first frames in the canyon read and unpack nothing on the game's thread")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCBattleSpec spec = CanyonSpec(OpeningFrames);
    spec.Zoom = 0;
    const std::expected<void, std::string> put = MCTrailerMission::Put(spec.Force);
    REQUIRE(put.has_value());
    MCTestContextScope scope;
    StartAsPlayer(scope, spec.Mission, GuardPack());
    HdMemory memory;
    PlayStaged(spec, memory);
    RequireOpeningUsesNothing(MCFirstUses::Take());
}

namespace
{
    /// <summary>
    /// The screen's targets (the GPU textures a shown view's world and its kept ground draw into, MCHolder::GpuTargets)
    /// at play's first frame shown and once the test game's start-up has run on (turn 30), in a player's mission 3 with
    /// the guard's pack, play's first view drawn under the bar or not (MCMission::DrawsFirstView).
    /// </summary>
    struct PlayTargets
    {
        std::optional<int64_t> AtStart;
        int64_t Later = 0;
        /// <summary>Each change seen at a present in play: the turn and the bytes made (or let go of, negative).</summary>
        std::vector<std::pair<int32_t, int64_t>> Changes;
        int64_t Seen = 0;

        /// <summary>The changes, a line each, for a failing check.</summary>
        std::string Listed() const
        {
            std::string listed;

            for (const auto& [turn, bytes] : Changes)
            {
                listed += std::format("\n  turn {}: {:+.2f} MB", turn, static_cast<double>(bytes) / BytesPerMb);
            }

            return listed;
        }
    };

    PlayTargets TargetsInPlay(bool firstView)
    {
        struct Hooked
        {
            explicit Hooked(std::function<void()> hook) { MCTestGame::OnPresent = std::move(hook); }
            ~Hooked()
            {
                MCTestGame::OnPresent = nullptr;
                MCMission::DrawsFirstView = true;
            }

            Hooked(const Hooked&) = delete;
            Hooked& operator=(const Hooked&) = delete;
        };

        PlayTargets targets;
        MCMission::DrawsFirstView = firstView;
        const Hooked hooked(
            [&targets]
            {
                const std::shared_ptr<MCMission> mission = Mission();

                if (mission == nullptr || mission->State != MCMissionState::Scenario)
                {
                    return;
                }

                const int64_t now = MCMemoryLedger::Of(MCMemoryLedger::MCHolder::GpuTargets).Allocated;

                if (!targets.AtStart.has_value())
                {
                    targets.AtStart = now;
                }
                else if (now != targets.Seen)
                {
                    targets.Changes.emplace_back(Turn, now - targets.Seen);
                }

                targets.Seen = now;
            });
        MCTestContextScope scope;
        StartAsPlayer(scope, OpeningMission, GuardPack());
        const std::shared_ptr<MCDisplay> display = MCInput::Display();
        REQUIRE(display != nullptr);
        // The last frame presented ahead drawn, so what it made is counted.
        display->ShowPresented();
        targets.Later = MCMemoryLedger::Of(MCMemoryLedger::MCHolder::GpuTargets).Allocated;
        REQUIRE(targets.AtStart.has_value());
        return targets;
    }
}

/// <summary>
/// Port-only (SPEC-memory.md's "Under the loading bar": the first view): play's first frames make none of the screen's
/// targets: the load drew the first view under the bar (MCMission::DrawFirstView), so the world's first frame in play
/// finds its surface and kept ground made at the sizes it shows them (on the A10 their making and first drawing made
/// one of play's first frames a refresh late).
/// </summary>
TEST_CASE_ISOLATED("game: play's first frames make none of the screen's targets: the load drew the first view")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const PlayTargets targets = TargetsInPlay(true);
    CHECK(*targets.AtStart > 0);

    if (targets.Later != *targets.AtStart)
    {
        FAIL_CHECK(std::format("play made {:.2f} MB of the screen's targets after its first frame:{}",
                               static_cast<double>(targets.Later - *targets.AtStart) / BytesPerMb, targets.Listed()));
    }
}

/// <summary>The control: without the first view drawn under the bar, play's first frames with the world make them.</summary>
TEST_CASE_ISOLATED("game: without the first view drawn under the bar, play's first frames make the screen's targets")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const PlayTargets targets = TargetsInPlay(false);
    CHECK(targets.Later > *targets.AtStart);
    std::cout << std::format("  play made {:.2f} MB of the screen's targets after its first frame:{}\n",
                             static_cast<double>(targets.Later - *targets.AtStart) / BytesPerMb, targets.Listed());
}

/// <summary>
/// Tool (the first-use check, SPEC-first-use.md): <c>--first-uses &lt;file&gt;</c> plays <c>--mission &lt;n&gt;</c>
/// (default 1) as a player's game for <c>--first-uses-seconds &lt;s&gt;</c> of the game's time (default 240), or with
/// <c>--first-uses-battle canyon</c> the trailer's staged battle, with the HD pack <c>--hd-pack &lt;folder&gt;</c> (none:
/// the original's art), and appends each first use the game's thread made in play to the file, a line each: the
/// mission, the frame, the kind, its milliseconds, its bytes and what. Its count and cost go to the output, with the HD
/// art's memory at most and on average (HdMemory's) and the most mechs up at once. With
/// <c>--first-uses-framelog</c>, <c>--first-uses-trace</c> and <c>--first-uses-memory &lt;GB&gt;</c>: the run's frame log,
/// its HD trace, and its plan as a machine with that much memory; with <c>--first-uses-card &lt;MB&gt;</c>, drawn on a
/// card of its own whose driver gives the game that much (MCMemoryRoom::SetCardBytes: the GPU's use there the pictures'
/// alone, so they may take 90% of it), the output saying whether the whole mission went on the GPU; with <c>--first-uses-first-frames off</c>, a mech's
/// gestures to come read without the frames they start on sooner (MCHdArt::ReaderSettings::FirstFramesSoon), to
/// measure them.
/// </summary>
/// <summary>
/// Port-only (20 Nov, the A10: play's first frames with the world waited 16 and 20 ms for the GPU, still busy with the
/// load's last copies): a mission's load ends once the GPU has done all it was given (MCMission's
/// WaitForTheLoadsGpuWork), its frame log's note before "mission started".
/// </summary>
TEST_CASE_ISOLATED("game: a mission's load ends once the GPU has done the load's work")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    constexpr std::string_view DoneNote = "the load's GPU work done: ";
    const MCScratchFolder folder("mc_first_use_tests", "load-gpu-work");
    const std::filesystem::path log = folder.Path() / "load.framelog";
    REQUIRE(MCFrameLog::Open(log));
    REQUIRE(MCTestGame::StartMission(1));
    // The test game's frames don't move the log's on: its first frame, which the notes so far go to, then written.
    MCFrameLog::NextFrame();
    MCFrameLog::NextFrame();
    MCFrameLog::Close();
    std::ifstream in(log);
    const std::string text((std::istreambuf_iterator<char>(in)), {});
    const size_t done = text.find(DoneNote);
    REQUIRE(done != std::string::npos);
    CHECK(done < text.find("mission started"));
    CHECK(text.find(DoneNote, done + 1) == std::string::npos);
    std::cout << "  " << text.substr(done, text.find('\n', done) - done) << "\n";
}

TEST_CASE_ISOLATED("tool: --first-uses plays a mission as a player's and lists the game's thread's first uses")
{
    const std::optional<std::string_view> out = MCTest::Option("first-uses");

    if (!out.has_value() || !MCTestGame::Available())
    {
        return;
    }

    int32_t mission = 1;
    int32_t seconds = 240;

    if (const std::optional<std::string_view> given = MCTest::Option("mission"); given.has_value())
    {
        std::from_chars(given->data(), given->data() + given->size(), mission);
    }

    if (const std::optional<std::string_view> given = MCTest::Option("first-uses-seconds"); given.has_value())
    {
        std::from_chars(given->data(), given->data() + given->size(), seconds);
    }

    const bool canyon = MCTest::Option("first-uses-battle") == std::optional<std::string_view>("canyon");
    const MCBattleSpec spec = CanyonSpec(seconds * MCBattleSpec::FramesPerSecond);

    if (canyon)
    {
        const std::expected<void, std::string> put = MCTrailerMission::Put(spec.Force);
        REQUIRE(put.has_value());
        mission = spec.Mission;
    }

    // --first-uses-framelog <file>: the frame log of the run (the load's "original packets" note, the memory ledger).
    if (const std::optional<std::string_view> log = MCTest::Option("first-uses-framelog"); log.has_value())
    {
        REQUIRE(MCFrameLog::Open(std::filesystem::path(*log)));
    }

    // --first-uses-trace <file>: the HD trace of the run (MCHdArt::OpenTrace: each read asked, each frame's first use).
    if (const std::optional<std::string_view> trace = MCTest::Option("first-uses-trace"); trace.has_value())
    {
        REQUIRE(MCHdArt::OpenTrace(std::filesystem::path(*trace)));
    }

    // --first-uses-memory <GB>: planned as a machine with that much memory (MCMemoryRoom::SetMachineBytes).
    if (const std::optional<std::string_view> gb = MCTest::Option("first-uses-memory"); gb.has_value())
    {
        constexpr int BytesPerGbShift = 30;
        uint64_t planned = 0;
        std::from_chars(gb->data(), gb->data() + gb->size(), planned);
        REQUIRE(planned > 0);
        MCMemoryRoom::SetMachineBytes(planned << BytesPerGbShift);
    }

    // --first-uses-card <MB>: drawn on a card of its own whose driver gives the game that much.
    if (const std::optional<std::string_view> mb = MCTest::Option("first-uses-card"); mb.has_value())
    {
        constexpr int BytesPerMbShift = 20;
        uint64_t card = 0;
        std::from_chars(mb->data(), mb->data() + mb->size(), card);
        REQUIRE(card > 0);
        MCMemoryRoom::SetCardBytes(card << BytesPerMbShift);
    }

    // --first-uses-first-frames off: a mech's gestures to come read without the frames they start on sooner, to measure
    // them.
    if (MCTest::Option("first-uses-first-frames") == std::optional<std::string_view>("off"))
    {
        MCHdArt::ReaderSettings settings = MCHdArt::GetReaderSettings();
        settings.FirstFramesSoon = false;
        MCHdArt::SetReaderSettings(settings);
    }

    MCTestContextScope scope;
    const auto started = std::chrono::steady_clock::now();
    StartAsPlayer(scope, mission, GuardPack());
    const double loadSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    int32_t played = 0;
    HdMemory memory;

    if (canyon)
    {
        PlayStaged(spec, memory);
        played = spec.Frames;
    }
    else
    {
        played = PlayBattle(static_cast<int32_t>(std::lround(static_cast<float>(seconds) / PlayFrameSeconds)), memory);
    }

    const std::vector<MCFirstUse> uses = MCFirstUses::Take();
    std::ofstream file(std::string(*out), std::ios::app);
    REQUIRE(file.good());
    double ms = 0.0;

    for (const MCFirstUse& use : uses)
    {
        file << mission << '\t' << UseLine(use) << '\n';
        ms += use.Ms;
    }

    const auto [players, enemies] = Sides();
    const MCHdArt::GpuFill fill = MCHdArt::GpuFillNow();
    std::cout << std::format(
        "  mission {}: up in {:.1f} s, {} frames played ({} of the player's and {} enemies left), "
        "{} first uses in play ({:.1f} ms), {} past the list; the HD art's memory at most "
        "{:.1f} MB (on average {:.1f}), {} mechs up at most; the mission on the GPU {} ({:.1f} MB; the fill asked {} "
        "frames and put {} up; the opening {:.1f} MB walked, {} folders asked{})\n",
        mission, loadSeconds, played, players.size(), enemies.size(), uses.size(), ms, MCFirstUses::Dropped(),
        static_cast<double>(memory.Peak) / BytesPerMb, memory.Mean() / BytesPerMb, memory.Mechs,
        fill.Fits ? "whole" : "not whole", static_cast<double>(fill.MissionBytes) / BytesPerMb, fill.Asked, fill.Up,
        static_cast<double>(fill.OpeningBytes) / BytesPerMb, fill.OpeningAsked, fill.OpeningDone ? "" : ", not done");
    MCFrameLog::Close();
    MCHdArt::CloseTrace();
    MCMemoryRoom::SetMachineBytes(std::nullopt);
    MCMemoryRoom::SetCardBytes(std::nullopt);

    // --first-uses-opening <folder>: the mission's opening, as its trace (--first-uses-trace) records the play first drew
    // it (WriteOpening), for --opening-lists-table. A staged battle has none: it's no mission's.
    if (const std::optional<std::string_view> opening = MCTest::Option("first-uses-opening");
        opening.has_value() && !canyon)
    {
        const std::optional<std::string_view> trace = MCTest::Option("first-uses-trace");
        REQUIRE(trace.has_value());
        const size_t lines = WriteOpening(MCFileSystem::FromUtf8(*trace), MCFileSystem::FromUtf8(*opening));
        std::cout << std::format("  the opening: {} packets first drawn, to {}\n", lines, *opening);
        CHECK(lines > 0);
    }
}

namespace
{
    /// <summary>
    /// The opening table's preamble and its types (sprite/MCOpeningLists.h), as --opening-lists-table writes them ahead of
    /// the tables.
    /// </summary>
    constexpr std::string_view OpeningTableHead = R"(#pragma once

// Port-only (SPEC-memory.md's "The GPU from the briefing": the opening): the HD pack's packets each mission's play
// draws first, in the order a recorded play first drew them, which the fill puts on the GPU first (MCHdArt's
// opening). Worked out by playing each mission a minute with mc_tests --first-uses --first-uses-opening
// (tests/FirstUseTests.cpp) and written by mc_tests --opening-lists-table. Don't edit it.

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

// clang-format off
namespace MCOpeningLists
{
/// <summary>An Entry's Packet for a folder of the mission's own, and its Place for a packet of every player's mech.</summary>
inline constexpr uint16_t NoPacket = 0xffff;
inline constexpr uint8_t AnyPlace = 0xff;

/// <summary>
/// A packet a mission's play draws first: a folder of Folders whole (Packet NoPacket), or a packet of the player's mechs
/// (Folders names its part's PAK, "mechs/legs90"; every packet number names one gesture at one facing on any mech): that
/// of the mech at Place among the player's mechs whose part is that PAK's (MCHdArt::OpeningLance's order), or of each.
/// </summary>
struct Entry
{
    uint16_t Folder = 0;
    uint16_t Packet = 0;
    uint8_t Place = AnyPlace;
};

/// <summary>A mission (its file's name, lower case) and its entries, in the order its play first drew them.</summary>
struct Mission
{
    std::string_view Name;
    std::span<const Entry> Entries;
};

)";

    /// <summary>The doc of the table's AnyMission (OpeningTableHead's types).</summary>
    constexpr std::string_view AnyMissionDoc = R"(/// <summary>
/// The player's mechs' packets for a mission with no list of its own (a match's map, a mod's): those most missions'
/// plays drew first, in their order on average.
/// </summary>
)";

    /// <summary>
    /// --opening-lists-table's: a packet of the player's mechs common enough for AnyMission, in a quarter of the missions'
    /// openings at least; the table's rows, so many entries or names a line.
    /// </summary>
    constexpr size_t AnyMissionShare = 4;
    constexpr size_t OpeningRowEntries = 8;

    /// <summary>
    /// A line of an opening's list (WriteOpening): its folder, and the packet of a line of the player's mechs and its
    /// mech's place.
    /// </summary>
    struct OpeningLine
    {
        std::string Folder;
        std::optional<uint16_t> Packet;
        std::optional<uint8_t> Place;
    };

    /// <summary>An entry of the table's arrays: its folder's index in Folders, its Packet and its Place (none: AnyPlace).</summary>
    struct OpeningRow
    {
        size_t Folder = 0;
        uint16_t Packet = MCOpeningLists::NoPacket;
        std::optional<uint8_t> Place;
    };

    /// <summary>The opening's list WriteOpening wrote at <paramref name="path"/>, its lines in order.</summary>
    std::vector<OpeningLine> ReadOpening(const std::filesystem::path& path)
    {
        std::ifstream file(path);
        std::vector<OpeningLine> lines;

        for (std::string line; std::getline(file, line);)
        {
            std::istringstream words(line);
            std::string kind;
            std::string folder;
            words >> kind >> folder;
            // A lance line's numbers: its packet, or its place and its packet.
            std::vector<uint32_t> numbers;

            for (uint32_t number = 0; words >> number;)
            {
                numbers.push_back(number);
            }

            if (kind == OpeningFolderLine && !folder.empty() && numbers.empty())
            {
                lines.push_back(OpeningLine{std::move(folder), std::nullopt, std::nullopt});
            }
            else if (kind == OpeningLanceLine && (numbers.size() == 1 || numbers.size() == 2))
            {
                const uint32_t packet = numbers.back();
                REQUIRE(packet < MCOpeningLists::NoPacket);
                REQUIRE(numbers.front() < MCOpeningLists::AnyPlace);
                lines.push_back(
                    OpeningLine{std::move(folder), static_cast<uint16_t>(packet),
                                numbers.size() == 2 ? std::optional<uint8_t>(numbers.front()) : std::nullopt});
            }
            else
            {
                FAIL_CHECK(std::format("{}: a line neither a folder's nor a packet's: \"{}\"", path.string(), line));
            }
        }

        return lines;
    }

    /// <summary>
    /// The entries of the table's array, OpeningRowEntries a line, each as its Entry (Folder, Packet, and Place where
    /// it has one).
    /// </summary>
    std::string OpeningRows(std::span<const OpeningRow> entries)
    {
        std::string rows;

        for (size_t at = 0; at < entries.size(); ++at)
        {
            const OpeningRow& entry = entries[at];
            rows += (at % OpeningRowEntries == 0 ? "    " : " ") +
                    (entry.Place.has_value() ? std::format("{{{}, {}, {}}},", entry.Folder, entry.Packet, *entry.Place)
                                             : std::format("{{{}, {}}},", entry.Folder, entry.Packet)) +
                    (at % OpeningRowEntries == OpeningRowEntries - 1 || at + 1 == entries.size() ? "\n" : "");
        }

        return rows;
    }

    /// <summary>A table's <c>std::array</c> of <paramref name="type"/> named <paramref name="name"/> with its rows.</summary>
    std::string OpeningArray(std::string_view type, std::string_view name, size_t count, const std::string& rows)
    {
        return count == 0
                   ? std::format("inline constexpr std::array<{}, 0> {}{{}};\n", type, name)
                   : std::format("inline constexpr std::array<{}, {}> {}{{{{\n{}}}}};\n", type, count, name, rows);
    }
}

/// <summary>
/// Tool (SPEC-memory.md's "The GPU from the briefing": the opening): <c>--opening-lists-table &lt;folder&gt;</c> reads the
/// openings --first-uses-opening wrote there (<c>&lt;mission&gt;.txt</c> each) and writes sprite/MCOpeningLists.h, the
/// openings the program carries, to <c>--opening-lists-out &lt;file&gt;</c> (<c>&lt;folder&gt;/MCOpeningLists.h</c> by
/// default): each folder once, each mission's entries as indices into them, the missions by name, and for a mission with
/// none the player's mechs' packets a quarter of the missions' openings or more hold, in their order on average.
/// </summary>
TEST_CASE("tool: --opening-lists-table writes the missions' openings as the table the program carries")
{
    const std::optional<std::string_view> in = MCTest::Option("opening-lists-table");

    if (!in.has_value())
    {
        return;
    }

    const std::filesystem::path folder = MCFileSystem::FromUtf8(*in);
    const std::filesystem::path out = MCTest::Option("opening-lists-out").has_value()
                                          ? MCFileSystem::FromUtf8(*MCTest::Option("opening-lists-out"))
                                          : folder / "MCOpeningLists.h";
    std::map<std::string, std::vector<OpeningLine>> missions;

    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(folder))
    {
        if (entry.path().extension() == ".txt")
        {
            std::string name = MCFileSystem::ToUtf8(entry.path().stem());
            std::ranges::transform(name, name.begin(),
                                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            missions[name] = ReadOpening(entry.path());
        }
    }

    REQUIRE(!missions.empty());
    std::vector<std::string> folders;
    std::unordered_map<std::string, size_t> indices;
    const auto indexOf = [&](const std::string& name)
    {
        const auto [found, fresh] = indices.try_emplace(name, folders.size());

        if (fresh)
        {
            folders.push_back(name);
        }

        return found->second;
    };

    // Each packet of the player's mechs: the missions whose openings hold it, and its places among theirs (0 to 1).
    std::map<std::pair<std::string, uint16_t>, std::pair<size_t, double>> lance;
    std::string arrays;
    std::string table;
    size_t entries = 0;

    for (const auto& [name, lines] : missions)
    {
        std::string identifier = name;
        std::ranges::replace_if(identifier, [](unsigned char c) { return std::isalnum(c) == 0; }, '_');
        const auto lanceLines = static_cast<size_t>(
            std::ranges::count_if(lines, [](const OpeningLine& line) { return line.Packet.has_value(); }));
        std::vector<OpeningRow> rows;
        size_t lanceAt = 0;
        // A packet counted once a mission, at its first place there, whichever mech's.
        std::set<std::pair<std::string, uint16_t>> counted;

        for (const OpeningLine& line : lines)
        {
            rows.push_back(
                OpeningRow{indexOf(line.Folder), line.Packet.value_or(MCOpeningLists::NoPacket), line.Place});

            if (!line.Packet.has_value())
            {
                continue;
            }

            const double at = static_cast<double>(lanceAt++) / static_cast<double>(lanceLines);

            if (counted.emplace(line.Folder, *line.Packet).second)
            {
                auto& [count, places] = lance[{line.Folder, *line.Packet}];
                ++count;
                places += at;
            }
        }

        arrays += OpeningArray("Entry", "Opening_" + identifier, rows.size(), OpeningRows(rows)) + "\n";
        table += std::format("    {{\"{}\", Opening_{}}},\n", name, identifier);
        entries += rows.size();
    }

    std::vector<std::tuple<double, std::string, uint16_t>> common;

    for (const auto& [key, tally] : lance)
    {
        if (tally.first * AnyMissionShare >= missions.size())
        {
            common.emplace_back(tally.second / static_cast<double>(tally.first), key.first, key.second);
        }
    }

    std::ranges::sort(common);
    // Every player's mech's packets (no place): a match's lance is no list's.
    std::vector<OpeningRow> any;

    for (const auto& [place, part, packet] : common)
    {
        any.push_back(OpeningRow{indexOf(part), packet, std::nullopt});
    }

    REQUIRE(folders.size() < MCOpeningLists::NoPacket);
    std::string names;

    for (size_t at = 0; at < folders.size(); ++at)
    {
        names += std::format("    \"{}\",\n", folders[at]);
    }

    const std::string text =
        std::string(OpeningTableHead) + OpeningArray("std::string_view", "Folders", folders.size(), names) + "\n" +
        arrays + OpeningArray("Mission", "Missions", missions.size(), table) + "\n" + std::string(AnyMissionDoc) +
        OpeningArray("Entry", "AnyMission", any.size(), OpeningRows(any)) + "}\n\n// clang-format on\n";
    std::ofstream(out, std::ios::binary) << text;
    std::cout << std::format(
        "  {} missions' openings, {} entries, {} folders, {} packets of the player's mechs for any "
        "mission, to {}\n",
        missions.size(), entries, folders.size(), any.size(), MCFileSystem::ToUtf8(out));
}
