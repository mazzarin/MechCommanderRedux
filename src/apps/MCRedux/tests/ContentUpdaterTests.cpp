#include "stdafx.h"
#include "MCContentFixture.h"
#include "MCFakeUpdaterBackend.h"
#include "MCMenusPictures.h"
#include "../MCContentAtStart.h"
#include "../MCFirstStart.h"
#include "../MCGameFolder.h"
#include "../MCHttpGet.h"
#include "MCTest.h"
#include "MCTestGuest.h"
#include "RemadeScreens.h"
#include "ScreenInput.h"
#include "TestGame.h"
#include "gui/MCGuiFont.h"
#include "gui/MCGuiGlobals.h"
#include "logistics/MCMainMenuModel.h"
#include "logistics/MCMainMenuScreen.h"
#include "logistics/MCMenuScreens.h"
#include "logistics/MCPrefsScreen.h"
#include "logistics/MCQuestionWindow.h"
#include "logistics/MCMenuDialog.h"
#include "logistics/MCSettingsModel.h"
#include "logistics/MCUpdateModel.h"
#include "logistics/MCUpdateScreen.h"
#include "main/MCFanCampaign.h"
#include "main/MCGameContext.h"
#include "main/MCLogistics.h"
#include "main/MCUpdater.h"
#include "network/MCIntroNote.h"
#include "network/MCMultiPlayer.h"
#include "network/MCRejoinNote.h"
#include "platform/MCDisplay.h"
#include "platform/MCFileSystem.h"
#include "platform/MCServices.h"
#include "platform/MCInput.h"
#include "platform/MCSocket.h"
#include "update/MCContentRemoval.h"
#include "update/MCContentSwap.h"
#include "update/MCContentUpdater.h"
#include "update/MCHttpSource.h"
#include "update/MCProgramSwap.h"
#include "update/MCSetupBackend.h"
#include "update/MCSyncedFolder.h"
#include "update/MCUpdatePlace.h"
#include "update/MCUpdateWork.h"
#include "update/MCUpdateDisk.h"
#include "update/MCUpdateLock.h"
#include "ui/MCRmlChecks.h"
#include "ui/MCRmlLayer.h"
#include "ui/MCRmlMenus.h"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementUtilities.h>
#include <condition_variable>
#include <fstream>
#include <mutex>
#include <thread>

// The game's own updater (update/MCContentUpdater.h, main/MCUpdater.h) and its locks (update/MCUpdateLock.h): a
// release hosted in a folder as the release script lays it out, checked against the root key, planned, staged and
// armed; the program's backend (Sparkle on the Mac) held to release.json's build and armed with the content, neither
// half going in without the other; a skip kept; another copy kept from swapping under a running one, and from staging
// beside it. The HD pack got and removed at the release installed (HD OPTIONS), an update planned for the sets chosen,
// and the first start's install into a folder an installer prepared, with its window (MCFirstStart.h). The art a
// program installed alone came for (a list in a format its old game couldn't read), not fetched before the game opens
// and downloaded by itself once it's open; while it isn't in, the main menu's foot and a notice at a mission's briefing
// or a match's room say the game shows the old art.

namespace
{
    using namespace MCContentFixture;
    using MCUpdater::MCAnswer;
    using MCUpdater::MCStage;

    constexpr std::string_view Group = "mc_content_updater_tests";

    /// <summary>The build the tests run as, a newer one, and its program's size.</summary>
    constexpr uint64_t RunningBuild = 500;
    constexpr uint64_t NewerBuild = 600;
    constexpr uint64_t ProgramSize = 7'000'000;
    constexpr std::string_view RunningShown = "0.2.1 (500)";
    constexpr std::string_view ReleaseVersion = "0.2.2";
    constexpr std::string_view ReleaseNotes = "New missions.";

    /// <summary>How long a test waits for the updater's work, and how often it looks.</summary>
    constexpr std::chrono::seconds WorkWait{30};
    constexpr std::chrono::milliseconds LookAgain{5};

    /// <summary>The Mac archive's signature the hosted release.json gives (Sparkle's own checks are the backend's).</summary>
    constexpr MCReleaseFile::MCEdSignature MacSignature = []
    {
        MCReleaseFile::MCEdSignature signature{};
        signature.fill(9);
        return signature;
    }();

    /// <summary>
    /// Release 2 hosted as the release script lays it out (keys.json and release.json signed, the list under lists/),
    /// over a copy of release 1 that records it, and the copy's user folder.
    /// </summary>
    struct MCHostedRelease : MCRelease
    {
        explicit MCHostedRelease(std::string_view name)
            : MCRelease(Group, name), User(Group, std::string(name) + "-user"), ListText(MCContentList::Write(List))
        {
            Write(Host.Path() / "lists" / (MCSha256::Hex(MCSha256::Of(ListText)) + ".json"), ListText);
            Write(Host.Path() / "keys.json", KeyList(Root, 1, {ReleaseKey.Public}));
            Write(Game.Path() / "Redux update" / "installed.json", MCInstalled::Text(Installed));
            Publish(1, 2, RunningBuild);
        }

        /// <summary>
        /// release.json at <paramref name="issue"/>: release <paramref name="number"/> with the list, its program at
        /// <paramref name="build"/> (the Mac's with its archive's signature unless <paramref name="macSigned"/> is false),
        /// and the lowest release a copy may stay on, <paramref name="required"/>.
        /// </summary>
        void Publish(uint64_t issue, uint64_t number, uint64_t build, bool macSigned = true,
                     std::optional<MCReleaseFile::MCRequired> required = std::nullopt) const
        {
            MCReleaseFile::MCRelease release{.Number = number,
                                             .Version = std::string(ReleaseVersion),
                                             .Notes = std::string(ReleaseNotes),
                                             .List = MCSha256::Of(ListText),
                                             .ListSize = ListText.size()};
            release.Programs["mac"] = {.Build = build,
                                       .Size = ProgramSize,
                                       .EdSignatures = macSigned ? std::vector{MacSignature}
                                                                 : std::vector<MCReleaseFile::MCEdSignature>{}};
            release.Programs["windows"] = {.Build = build, .Size = ProgramSize};
            const MCReleaseFile::MCReleases releases{
                .Format = 1, .Issue = issue, .Current = release, .Required = std::move(required)};
            Write(Host.Path() / "release.json",
                  ReleaseKey.Envelope(MCSignedFile::ReleaseType, MCReleaseFile::ReleasesPayload(releases)));
        }

        MCContentUpdater::MCSetup Setup() const
        {
            return {.GameFolder = Game.Path(),
                    .UserFolder = User.Path(),
                    .RootKeys = {Root.Public},
                    .Platform = "mac",
                    .RunningBuild = Build,
                    .RunningVersion = Build == RunningBuild ? std::string(RunningShown)
                                                            : std::format("{}.0 ({})", ReleaseVersion, Build),
                    .Machine = Machine};
        }

        /// <summary>
        /// The release's list is now <paramref name="list"/>, hosted, and release.json names it, at
        /// <paramref name="issue"/>, as release <paramref name="number"/>.
        /// </summary>
        void SetList(MCContentList::MCList list, uint64_t issue = 1, uint64_t number = 2)
        {
            List = std::move(list);
            ListText = MCContentList::Write(List);
            Write(Host.Path() / "lists" / (MCSha256::Hex(MCSha256::Of(ListText)) + ".json"), ListText);
            Publish(issue, number, RunningBuild);
        }

        /// <summary>The machine the copy runs on (its memory not known: the full HD art).</summary>
        MCContentUpdater::MCMachine Machine;

        /// <summary>The build the copy runs (a test puts the new program in by changing it).</summary>
        uint64_t Build = RunningBuild;

        /// <summary>Whether an update is armed, waiting for the next start.</summary>
        bool Armed() const { return MCContentSwap::Waiting(*MakeDisk(), Game.Path()) == true; }

        /// <summary>What the content downloads.</summary>
        uint64_t ContentBytes() { return Plan().DownloadBytes; }

        KeyPair Root{20};
        KeyPair ReleaseKey{21};
        MCScratchFolder User;
        std::string ListText;
    };

    /// <summary>The sets with HD, and without.</summary>
    const MCContentUpdater::MCSets WithHd = {"game", "hd"};
    const MCContentUpdater::MCSets WithoutHd = {"game"};

    /// <summary>The HD file's bytes in release 2.</summary>
    std::string Terrain()
    {
        return Text(MCFilePatchFixture::PatchNew());
    }

    /// <summary>Stages, arms and swaps in <paramref name="offer"/>, as INSTALL and the next start do.</summary>
    void PutInPlace(const MCHostedRelease& release, const MCContentUpdater::MCOffer& offer)
    {
        MCFolderSource source(release.Host.Path());
        const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
        REQUIRE(MCContentUpdater::Stage(release.Setup(), *disk, source, offer, GoOn).has_value());
        REQUIRE(MCContentUpdater::Arm(release.Setup(), *disk, offer).has_value());
        REQUIRE(MCContentSwap::Run(*disk, release.Game.Path()).Outcome == MCContentSwap::MCOutcome::Swapped);
    }

    /// <summary>The copy brought to release 2, checked and put in place.</summary>
    void UpdateToRelease2(const MCHostedRelease& release)
    {
        MCFolderSource source(release.Host.Path());
        const auto offer = MCContentUpdater::Check(release.Setup(), *MakeDisk(), source);
        REQUIRE(offer.has_value());
        REQUIRE(offer->has_value());
        PutInPlace(release, **offer);
    }

    /// <summary>
    /// <paramref name="sets"/> chosen (the HD art's size by <paramref name="picked"/>), planned against the release
    /// installed, and put in place.
    /// </summary>
    void ChangeSets(const MCHostedRelease& release, const MCContentUpdater::MCSets& sets,
                    MCContentUpdater::MCPicked picked = MCContentUpdater::MCPicked::Machine)
    {
        const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
        REQUIRE(MCContentUpdater::Choose(*disk, release.Game.Path(), sets, picked).has_value());
        MCFolderSource source(release.Host.Path());
        const auto change = MCContentUpdater::CheckSets(release.Setup(), *disk, source);
        REQUIRE(change.has_value());
        REQUIRE(change->has_value());
        PutInPlace(release, **change);
    }

    /// <summary>The sets the copy's record has.</summary>
    MCContentUpdater::MCSets InstalledSets(const MCHostedRelease& release)
    {
        const auto record = MCInstalled::Read(release.Game.Path());
        REQUIRE(record.has_value());
        return record->Sets;
    }

    /// <summary>A download held until the test lets it go, or until the work is stopped.</summary>
    struct MCGate
    {
        std::atomic<bool> Open = false;
        std::atomic<bool> Reached = false;
    };

    /// <summary>The release's files hosted in a folder, each download held at its gate.</summary>
    class MCHeldSource final : public MCContentStage::MCSource
    {
    public:
        MCHeldSource(std::filesystem::path folder, std::shared_ptr<MCGate> gate)
            : _Inner(std::move(folder)), _Gate(std::move(gate))
        {
        }

        std::expected<void, std::string> Fetch(std::string_view name, const std::filesystem::path& to, uint64_t size,
                                               const std::function<bool(std::span<const char>)>& received) override
        {
            _Gate->Reached = true;

            while (!_Gate->Open)
            {
                if (!received({}))
                {
                    return std::unexpected("stopped");
                }

                std::this_thread::sleep_for(LookAgain);
            }

            return _Inner.Fetch(name, to, size, received);
        }

        std::expected<std::string, std::string> Read(std::string_view name, size_t most) override
        {
            return _Inner.Read(name, most);
        }

    private:
        MCFolderSource _Inner;
        std::shared_ptr<MCGate> _Gate;
    };

    /// <summary>A transfer stalled on the network: its downloads wait, saying nothing, until it's cancelled.</summary>
    struct MCStall
    {
        std::mutex Mutex;
        std::condition_variable Changed;
        bool Reached = false;
        bool Cancelled = false;
    };

    /// <summary>The release's files hosted in a folder, each download stalled until the transfer is cancelled.</summary>
    class MCStalledSource final : public MCContentStage::MCSource
    {
    public:
        MCStalledSource(std::filesystem::path folder, std::shared_ptr<MCStall> stall)
            : _Inner(std::move(folder)), _Stall(std::move(stall))
        {
        }

        std::expected<void, std::string> Fetch(std::string_view, const std::filesystem::path&, uint64_t,
                                               const std::function<bool(std::span<const char>)>&) override
        {
            std::unique_lock lock(_Stall->Mutex);
            _Stall->Reached = true;
            _Stall->Changed.notify_all();

            // Never the bytes callback: only a cancel ends it (or the test's own wait, failing it).
            if (!_Stall->Changed.wait_for(lock, WorkWait, [&] { return _Stall->Cancelled; }))
            {
                return std::unexpected("the stalled download was never cancelled");
            }

            return std::unexpected("stopped");
        }

        std::expected<std::string, std::string> Read(std::string_view name, size_t most) override
        {
            return _Inner.Read(name, most);
        }

        void Cancel() override
        {
            const std::lock_guard lock(_Stall->Mutex);
            _Stall->Cancelled = true;
            _Stall->Changed.notify_all();
        }

    private:
        MCFolderSource _Inner;
        std::shared_ptr<MCStall> _Stall;
    };

    /// <summary>
    /// The updater with the release's content and, with <paramref name="program"/>, a stand-in program backend, for the
    /// test's length; RESTART's quits counted.
    /// </summary>
    class MCUpdaterScope
    {
    public:
        MCUpdaterScope(const MCHostedRelease& release, bool program, MCUpdater::MCSourceMaker source = nullptr)
        {
            if (program)
            {
                MCUpdater::SetBackend(std::make_unique<MCTestUpdater::MCFakeBackend>(Program, RunningShown));
            }

            MCUpdater::SetContent(
                release.Setup(), source != nullptr ? std::move(source) : [host = release.Host.Path()]
                                     { return std::make_unique<MCFolderSource>(host); });
            MCUpdater::SetQuit([quits = Quits] { ++*quits; });
        }

        ~MCUpdaterScope()
        {
            MCUpdater::ClearContent();
            MCUpdater::SetBackend(nullptr);
            MCUpdater::SetQuit(nullptr);
        }

        MCUpdaterScope(const MCUpdaterScope&) = delete;
        MCUpdaterScope& operator=(const MCUpdaterScope&) = delete;

        std::shared_ptr<MCTestUpdater::MCBackendLog> Program = std::make_shared<MCTestUpdater::MCBackendLog>();
        std::shared_ptr<int32_t> Quits = std::make_shared<int32_t>(0);
    };

    /// <summary>
    /// Runs the updater's frames until <paramref name="done"/>, as the game does; false if it isn't within
    /// <paramref name="wait"/>.
    /// </summary>
    bool FramesUntil(const std::function<bool()>& done, std::chrono::seconds wait = WorkWait)
    {
        const auto until = std::chrono::steady_clock::now() + wait;

        while (!done())
        {
            if (std::chrono::steady_clock::now() > until)
            {
                return false;
            }

            MCUpdater::Frame();
            std::this_thread::sleep_for(LookAgain);
        }

        return true;
    }

    /// <summary>Runs the updater's frames until its work is done.</summary>
    bool FramesUntilIdle()
    {
        return FramesUntil([] { return !MCUpdater::Working(); });
    }

    MCStage Stage()
    {
        return MCUpdater::Status().Stage;
    }

    /// <summary>Whether a copy could take the staging lock now (none stages).</summary>
    bool StagingFree(const std::filesystem::path& game)
    {
        const std::unique_ptr<MCUpdateLock> lock = MCUpdateLock::Open(game, MCUpdateLock::StagingLock);
        return lock != nullptr && lock->TryExclusive();
    }

    /// <summary>The release found, its program the build <paramref name="build"/> when the backend is to look for it.</summary>
    void CheckUntilFound(MCUpdaterScope& scope, std::optional<uint64_t> build)
    {
        MCUpdater::CheckAtStart();

        if (build)
        {
            REQUIRE(FramesUntil([&] { return !scope.Program->Checks.empty(); }));
            CHECK(scope.Program->Checks.front() == build);
            CHECK(Stage() == MCStage::None);
            MCUpdater::Found(std::format("{}.0 ({})", ReleaseVersion, *build), "Sparkle's own notes.");
        }

        REQUIRE(FramesUntil([] { return Stage() == MCStage::Found; }));
    }
}

TEST_CASE("update lock: running copies share the game's lock and keep the swap out; one copy stages at a time")
{
    MCScratchFolder game(Group, "locks");
    const std::unique_ptr<MCUpdateLock> first = MCUpdateLock::Open(game.Path(), MCUpdateLock::GameLock);
    const std::unique_ptr<MCUpdateLock> second = MCUpdateLock::Open(game.Path(), MCUpdateLock::GameLock);
    REQUIRE(first != nullptr);
    REQUIRE(second != nullptr);
    CHECK(std::filesystem::exists(game.Path() / "Redux update" / "game.lock"));

    // A running copy keeps the swap out, and another runs beside it.
    REQUIRE(first->TryShared());
    CHECK(!second->TryExclusive());
    CHECK(second->TryShared());
    CHECK(!first->TryExclusive());

    // Alone, a copy swaps; meanwhile no other copy swaps.
    first->Release();
    CHECK(second->TryExclusive());
    CHECK(!first->TryExclusive());
    second->Release();

    // One copy stages at a time; one that quits lets go.
    std::unique_ptr<MCUpdateLock> stagingA = MCUpdateLock::Open(game.Path(), MCUpdateLock::StagingLock);
    const std::unique_ptr<MCUpdateLock> stagingB = MCUpdateLock::Open(game.Path(), MCUpdateLock::StagingLock);
    REQUIRE(stagingA != nullptr);
    REQUIRE(stagingB != nullptr);
    CHECK(stagingA->TryExclusive());
    CHECK(!stagingB->TryExclusive());
    stagingA.reset();
    CHECK(stagingB->TryExclusive());
}

TEST_CASE("content swap at a start: another copy running holds the update for a later start; a swap stopped midway "
          "is waited for")
{
    MCRelease release(Group, "start-lock");
    const std::filesystem::path& game = release.Game.Path();
    const MCContentPlan::MCPlan plan = release.Plan();
    MCFolderSource source(release.Host.Path());
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    REQUIRE(MCContentStage::Stage(*disk, source, game, plan, release.List, GoOn).has_value());
    REQUIRE(MCContentStage::Arm(*disk, game, plan).has_value());

    const std::unique_ptr<MCUpdateLock> running = MCUpdateLock::Open(game, MCUpdateLock::GameLock);
    const std::unique_ptr<MCUpdateLock> starting = MCUpdateLock::Open(game, MCUpdateLock::GameLock);
    REQUIRE(running != nullptr);
    REQUIRE(starting != nullptr);
    REQUIRE(running->TryShared());

    // Another copy runs on (past the start's deadline): the update waits, and the start plays the files as they are,
    // holding the lock shared.
    constexpr std::chrono::milliseconds shortWait{300};
    const MCContentSwap::MCResult held =
        MCContentSwap::RunAtStart(*disk, game, *starting, RunningBuild, std::chrono::steady_clock::now() + shortWait);
    CHECK(held.Outcome == MCContentSwap::MCOutcome::PutBack);
    CHECK(held.Error.find("another copy") != std::string::npos);
    CHECK(MCContentSwap::Waiting(*disk, game) == true);
    CHECK_EQ(Read(game / "data" / "changed.fit"), std::string("changed v1"));
    running->Release();
    CHECK(!running->TryExclusive());
    starting->Release();

    // A swap stopped midway, with another copy still holding the lock: waited for, then stuck past the deadline.
    REQUIRE(disk->Rename(game / "Redux update" / "ready.json", game / "Redux update" / "journal.json"));
    REQUIRE(running->TryShared());
    const MCContentSwap::MCResult stuck =
        MCContentSwap::RunAtStart(*disk, game, *starting, RunningBuild, std::chrono::steady_clock::now() + shortWait);
    CHECK(stuck.Outcome == MCContentSwap::MCOutcome::Stuck);
    running->Release();
    starting->Release();

    // Alone, the start finishes it, and holds the lock shared: another copy runs beside it, none swaps under it.
    CHECK(MCContentSwap::RunAtStart(*disk, game, *starting, RunningBuild).Outcome == MCContentSwap::MCOutcome::Swapped);
    release.CheckIsRelease2();
    CHECK(!running->TryExclusive());
    CHECK(running->TryShared());
}

TEST_CASE("content swap at a start: a copy quitting as the start begins (RESTART) is waited for, then the update "
          "swaps in")
{
    MCRelease release(Group, "start-quitting");
    const std::filesystem::path& game = release.Game.Path();
    const MCContentPlan::MCPlan plan = release.Plan();
    MCFolderSource source(release.Host.Path());
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    REQUIRE(MCContentStage::Stage(*disk, source, game, plan, release.List, GoOn).has_value());
    REQUIRE(MCContentStage::Arm(*disk, game, plan).has_value());

    const std::unique_ptr<MCUpdateLock> quitting = MCUpdateLock::Open(game, MCUpdateLock::GameLock);
    const std::unique_ptr<MCUpdateLock> starting = MCUpdateLock::Open(game, MCUpdateLock::GameLock);
    REQUIRE(quitting != nullptr);
    REQUIRE(starting != nullptr);
    REQUIRE(quitting->TryShared());
    constexpr std::chrono::milliseconds closing{200};
    std::jthread ends(
        [&]
        {
            std::this_thread::sleep_for(closing);
            quitting->Release();
        });
    CHECK(MCContentSwap::RunAtStart(*disk, game, *starting, RunningBuild).Outcome == MCContentSwap::MCOutcome::Swapped);
    release.CheckIsRelease2();
}

TEST_CASE("content updater: release.json checked, the content planned, staged, armed only when asked, swapped in")
{
    MCHostedRelease release("check");
    MCFolderSource source(release.Host.Path());
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    const MCContentUpdater::MCSetup setup = release.Setup();

    const auto offer = MCContentUpdater::Check(setup, *disk, source);
    REQUIRE(offer.has_value());
    REQUIRE(offer->has_value());
    const MCContentUpdater::MCOffer& found = **offer;
    CHECK_EQ(found.Release.Number, uint64_t{2});
    CHECK(!found.ProgramBuild.has_value());
    REQUIRE(found.Content != nullptr);
    CHECK_EQ(found.ContentBytes(), release.ContentBytes());
    CHECK(!found.Quiet());
    CHECK_EQ(found.ShownVersion(RunningBuild), std::string("0.2.2 (500)"));

    // update.json keeps the issues read and the copy's rollout number, the same at every check.
    const auto kept = MCReleaseFile::ReadKept(Read(release.User.Path() / "update.json"));
    REQUIRE(kept.has_value());
    CHECK_EQ(kept->KeyListIssue, uint64_t{1});
    CHECK_EQ(kept->ReleaseIssue, uint64_t{1});
    REQUIRE(kept->RolloutNumber.has_value());

    // Staged, nothing waits for the next start until it's armed (the program's half comes in first).
    REQUIRE(MCContentUpdater::Stage(setup, *disk, source, found, GoOn).has_value());
    CHECK(!release.Armed());
    REQUIRE(MCContentUpdater::Arm(setup, *disk, found).has_value());
    CHECK(release.Armed());

    // While it waits, the check offers nothing more.
    const auto waiting = MCContentUpdater::Check(setup, *disk, source);
    REQUIRE(waiting.has_value());
    CHECK(!waiting->has_value());
    CHECK(MCContentSwap::Run(*disk, release.Game.Path()).Outcome == MCContentSwap::MCOutcome::Swapped);
    release.CheckIsRelease2();

    // Installed: nothing new.
    const auto again = MCContentUpdater::Check(setup, *disk, source);
    REQUIRE(again.has_value());
    CHECK(!again->has_value());
    const auto keptAgain = MCReleaseFile::ReadKept(Read(release.User.Path() / "update.json"));
    REQUIRE(keptAgain.has_value());
    CHECK(keptAgain->RolloutNumber == kept->RolloutNumber);

    // A newer program for the same content: the program alone.
    release.Publish(2, 2, NewerBuild);
    const auto program = MCContentUpdater::Check(setup, *disk, source);
    REQUIRE(program.has_value());
    REQUIRE(program->has_value());
    CHECK((*program)->ProgramBuild == NewerBuild);
    CHECK_EQ((*program)->ProgramBytes, ProgramSize);
    CHECK((*program)->Content == nullptr);
    CHECK_EQ((*program)->ShownVersion(RunningBuild), std::string("0.2.2 (600)"));

    // A list bigger than release.json signs for isn't read past that (the host's read refuses it).
    {
        MCHostedRelease padded("check-padded");
        Write(padded.Host.Path() / "lists" / (MCSha256::Hex(MCSha256::Of(padded.ListText)) + ".json"),
              padded.ListText + std::string(SendBytes, ' '));
        MCFolderSource paddedSource(padded.Host.Path());
        const auto refused = MCContentUpdater::Check(padded.Setup(), *disk, paddedSource);
        CHECK(refused.error_or("").find("too big") != std::string::npos);
    }

    // An older release.json served again is refused.
    release.Publish(1, 2, RunningBuild);
    const auto older = MCContentUpdater::Check(setup, *disk, source);
    REQUIRE(!older.has_value());
    CHECK(older.error().find("older") != std::string::npos);
}

TEST_CASE("content updater: a skip is kept and a higher release offered; files already the release's go in unasked; "
          "a folder this account can't write is never offered")
{
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();

    {
        MCHostedRelease release("skip");
        MCFolderSource source(release.Host.Path());
        const MCContentUpdater::MCSetup setup = release.Setup();
        const auto offer = MCContentUpdater::Check(setup, *disk, source);
        REQUIRE(offer.has_value());
        REQUIRE(offer->has_value());
        REQUIRE(MCContentUpdater::Skip(setup, *disk, **offer).has_value());

        const auto skipped = MCContentUpdater::Check(setup, *disk, source);
        REQUIRE(skipped.has_value());
        CHECK(!skipped->has_value());

        release.Publish(2, 3, RunningBuild);
        const auto higher = MCContentUpdater::Check(setup, *disk, source);
        REQUIRE(higher.has_value());
        REQUIRE(higher->has_value());
        CHECK_EQ((*higher)->Release.Number, uint64_t{3});
    }

    {
        // A copy whose files are already release 2's, with no record: nothing to fetch or ask.
        MCHostedRelease release("quiet");
        const std::filesystem::path& game = release.Game.Path();
        Write(game / "HD" / "terrain.hda", Text(MCFilePatchFixture::PatchNew()));
        Write(game / "data" / "changed.fit", "changed v2");
        Write(game / "data" / "missions" / "new.fit", "a new mission");
        std::filesystem::remove(game / "data" / "removed.fit");
        std::filesystem::remove(game / "Redux update" / "installed.json");
        MCFolderSource source(release.Host.Path());
        const auto offer = MCContentUpdater::Check(release.Setup(), *disk, source);
        REQUIRE(offer.has_value());
        REQUIRE(offer->has_value());
        CHECK((*offer)->Quiet());
        CHECK_EQ((*offer)->ContentBytes(), uint64_t{0});
    }

#ifndef _WIN32
    {
        // Another account's copy: it plays, and isn't offered what it can't install.
        MCHostedRelease release("not-writable");
        const std::filesystem::path& game = release.Game.Path();
        std::filesystem::permissions(game, std::filesystem::perms::owner_write, std::filesystem::perm_options::remove);
        MCFolderSource source(release.Host.Path());
        const auto offer = MCContentUpdater::Check(release.Setup(), *disk, source);
        std::filesystem::permissions(game, std::filesystem::perms::owner_write, std::filesystem::perm_options::add);
        REQUIRE(!offer.has_value());
        CHECK(offer.error().find("can't write") != std::string::npos);
    }
#endif
}

TEST_CASE("content updater: a copy with no record hashes its files once; later checks take the hashes kept while each "
          "file stays as found")
{
    MCHostedRelease release("hashes");
    const std::filesystem::path& game = release.Game.Path();
    const std::filesystem::path hashesFile = game / MCFileSystem::FromUtf8(MCContentPlan::HashesFile);
    std::filesystem::remove(game / "Redux update" / "installed.json");
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    MCFolderSource source(release.Host.Path());
    const MCContentUpdater::MCSetup setup = release.Setup();
    const auto hashedAtCheck = [&]()
    {
        const auto offer = MCContentUpdater::Check(setup, *disk, source);
        REQUIRE(offer.has_value());
        REQUIRE(offer->has_value());
        REQUIRE((*offer)->Content != nullptr);
        return (*offer)->Content->Plan.HashedFiles;
    };

    // The three listed files the copy has (release 1's) hashed at the first check, none at the next.
    CHECK_EQ(hashedAtCheck(), size_t{3});
    CHECK_EQ(hashedAtCheck(), size_t{0});

    // One whose time moved on is hashed again, alone.
    const std::filesystem::path same = game / "data" / "same.fit";
    std::filesystem::last_write_time(same, std::filesystem::last_write_time(same) + std::chrono::seconds(5));
    CHECK_EQ(hashedAtCheck(), size_t{1});
    CHECK_EQ(hashedAtCheck(), size_t{0});

    // A file gone keeps no hash.
    std::filesystem::remove(game / "data" / "changed.fit");
    CHECK_EQ(hashedAtCheck(), size_t{0});
    const auto kept = MCContentPlan::ReadHashes(Read(hashesFile));
    REQUIRE(kept.has_value());
    CHECK_EQ(kept->size(), size_t{2});
    CHECK(!kept->contains("data/changed.fit"));
    CHECK(kept->contains("data/same.fit"));

    // Hashes that can't be read start again.
    Write(hashesFile, "not json");
    CHECK_EQ(hashedAtCheck(), size_t{2});
    CHECK_EQ(hashedAtCheck(), size_t{0});
}

TEST_CASE("content updater: a stop while a check, a change of sets or an install plans ends it at once, as stopped; "
          "nothing is hashed on, fetched or armed")
{
    MCHostedRelease release("plan-stop");
    const std::filesystem::path& game = release.Game.Path();
    const std::filesystem::path hashesFile = game / MCFileSystem::FromUtf8(MCContentPlan::HashesFile);
    // No record: every file found is hashed, as at a copy's first check.
    std::filesystem::remove(game / "Redux update" / "installed.json");
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    const MCContentUpdater::MCSetup setup = release.Setup();
    int asked = 0;
    const auto stopAtOnce = [&]
    {
        ++asked;
        return false;
    };

    MCFolderSource source(release.Host.Path());
    const auto checked = MCContentUpdater::Check(setup, *disk, source, stopAtOnce);
    CHECK_EQ(checked.error_or(""), std::string(MCSha256::StoppedError));
    CHECK_EQ(asked, 1);
    CHECK(!std::filesystem::exists(hashesFile));

    // HD OPTIONS' REMOVE, planned from the record: the same.
    MCInstalled::MCRecord withHd = release.Installed;

    for (auto& [folded, file] : withHd.Files)
    {
        file.Set = file.Path.starts_with("HD/") ? "hd" : "game";
    }

    Write(game / "Redux update" / "installed.json", MCInstalled::Text(withHd));
    REQUIRE(MCContentUpdater::Choose(*disk, game, WithoutHd).has_value());
    asked = 0;
    const auto removal = MCContentUpdater::CheckSets(setup, *disk, source, stopAtOnce);
    CHECK_EQ(removal.error_or(""), std::string(MCSha256::StoppedError));
    CHECK_EQ(asked, 1);

    // The first start's window closed while it hashes: nothing is downloaded but what plans it, nothing armed.
    std::filesystem::remove(game / "Redux update" / "installed.json");
    REQUIRE(MCContentUpdater::Choose(*disk, game, WithHd).has_value());
    MCFolderSource installing(release.Host.Path());
    const auto installed = MCContentUpdater::Install(setup, *disk, installing,
                                                     [](const MCUpdateWork::MCProgressReport&) { return false; });
    CHECK_EQ(installed.error_or(MCUpdateWork::MCFailure{}).Reason, std::string(MCSha256::StoppedError));
    CHECK(std::ranges::none_of(installing.Asked(), [](const std::string& name) { return name.ends_with(".zip"); }));
    CHECK(!release.Armed());
}

TEST_CASE("content updater: the record is read from the disk it's given: one it can't read fails the check, the "
          "change of sets and REPAIR, saying why")
{
    MCHostedRelease release("record-disk");
    const std::filesystem::path& game = release.Game.Path();
    MCTestDisk disk;
    disk.Unread = game / MCFileSystem::FromUtf8(MCInstalled::RecordPath);
    MCFolderSource source(release.Host.Path());
    CHECK(MCContentUpdater::Check(release.Setup(), disk, source).error_or("").find("the test's disk") !=
          std::string::npos);
    REQUIRE(MCContentUpdater::Choose(disk, game, WithoutHd).has_value());
    CHECK(MCContentUpdater::CheckSets(release.Setup(), disk, source).error_or("").find("the test's disk") !=
          std::string::npos);
    // REPAIR too, before it gives anything up.
    CHECK(MCContentUpdater::Repair(release.Setup(), disk, source, GoOn)
              .error_or(MCUpdateWork::MCFailure{})
              .Reason.find("the test's disk") != std::string::npos);

    // An installer's answer with a record of no release that can't be read: not taken for a first start.
    Write(game / MCFileSystem::FromUtf8(MCInstalled::RecordPath), MCInstalled::Text(MCInstalled::MCRecord{}));
    CHECK(MCContentUpdater::AwaitsInstall(*MakeDisk(), game));
    CHECK(!MCContentUpdater::AwaitsInstall(disk, game));
}

TEST_CASE("updater: content alone is checked off the main thread, staged on INSTALL, ready once armed, and RESTART "
          "starts the game again")
{
    MCHostedRelease release("updater-content");
    MCUpdaterScope scope(release, false);
    CHECK(MCUpdater::Available());
    CHECK_EQ(MCUpdater::RunningVersion(), std::string(RunningShown));
    CheckUntilFound(scope, std::nullopt);
    CHECK_EQ(MCUpdater::Status().Version, std::string("0.2.2 (500)"));
    CHECK_EQ(MCUpdater::Status().Notes, std::string(ReleaseNotes));
    CHECK_EQ(MCUpdater::Status().Expected, release.ContentBytes());

    MCUpdater::Answer(MCAnswer::Install);
    CHECK(Stage() == MCStage::Downloading);
    REQUIRE(FramesUntil([] { return Stage() != MCStage::Downloading; }));
    REQUIRE(Stage() == MCStage::Ready);
    CHECK(release.Armed());
    CHECK_EQ(MCUpdater::Status().Received, MCUpdater::Status().Expected);
    CHECK(StagingFree(release.Game.Path()));

    MCUpdater::Answer(MCAnswer::Install);
    CHECK(Stage() == MCStage::Installing);
    CHECK_EQ(*scope.Quits, 1);
    CHECK(MCUpdater::RestartWanted());
}

namespace
{
    /// <summary>A launcher's match as MechCommander Online starts a guest's game (SPEC's A launcher's game folder).</summary>
    constexpr std::string_view LauncherJoin = "-player ANN -join 127.0.0.1:28800";

    /// <summary>
    /// A launcher's own copy of the game beside <paramref name="install"/> (a copy that holds the game too, so
    /// MCGameFolder::Played plays the install): its own copies of the install's files, a mod and a map.
    /// </summary>
    struct MCLauncherCopy
    {
        MCLauncherCopy(std::string_view name, const std::filesystem::path& install)
            : Folder(Group, std::string(name) + "-launcher")
        {
            Write(install / "SYSTEM.CFG", "FITini\nFITend\n");
            Write(Folder.Path() / "SYSTEM.CFG", "FITini\nFITend\n");
            Write(Folder.Path() / "data" / "changed.fit", "the launcher's own");
            Write(Folder.Path() / "MOD.FST", "a mod");
            Write(Folder.Path() / "data" / "savegame" / "duel.mpk", "a map");
            Before = FolderContents(Folder.Path());
        }

        /// <summary>The folders a start with <paramref name="install"/>'s program plays.</summary>
        MCGameFolder::MCPlayed Played(const std::filesystem::path& install) const
        {
            return MCGameFolder::Played(*MakeDisk(), Folder.Path(), true, LauncherJoin, install);
        }

        /// <summary>Whether nothing was written into the launcher's copy (no lock, no update's file, no change).</summary>
        bool Untouched() const { return FolderContents(Folder.Path()) == Before; }

        MCScratchFolder Folder;
        std::map<std::string, std::string> Before;
    };
}

/// <summary>
/// A launcher's match plays the program's install: the install's staged update swaps in at the start, holding the
/// install's game lock (shared for the run, so no other copy swaps under it), well within a lobby's start; the
/// launcher's copy isn't written.
/// </summary>
TEST_CASE("launcher's match: the install's staged update swaps in at the start under the install's lock")
{
    MCRelease release(Group, "launcher-start");
    const std::filesystem::path& install = release.Game.Path();
    const MCLauncherCopy launcher("launcher-start", install);
    const MCContentPlan::MCPlan plan = release.Plan();
    MCFolderSource source(release.Host.Path());
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    REQUIRE(MCContentStage::Stage(*disk, source, install, plan, release.List, GoOn).has_value());
    REQUIRE(MCContentStage::Arm(*disk, install, plan).has_value());

    const MCGameFolder::MCPlayed played = launcher.Played(install);
    REQUIRE(played.Game == install);
    CHECK(played.Launcher == launcher.Folder.Path());
    const std::unique_ptr<MCUpdateLock> lock = MCUpdateLock::Open(played.Game, MCUpdateLock::GameLock);
    REQUIRE(lock != nullptr);
    const auto began = std::chrono::steady_clock::now();
    CHECK(MCContentAtStart::SwapStaged({.GameFolder = played.Game, .RunningBuild = RunningBuild}, LauncherJoin, *lock));
    CHECK(std::chrono::steady_clock::now() - began < MCContentSwap::LobbyStartTime);
    release.CheckIsRelease2();

    const std::unique_ptr<MCUpdateLock> other = MCUpdateLock::Open(install, MCUpdateLock::GameLock);
    REQUIRE(other != nullptr);
    CHECK(!other->TryExclusive());
    CHECK(other->TryShared());
    CHECK(launcher.Untouched());
}

/// <summary>
/// A launcher's match's UPDATE page (the session screen's update line opens it) checks, plans, stages and arms against
/// the program's install, so the next match the launcher starts plays the new release; the launcher's copy isn't
/// written.
/// </summary>
TEST_CASE("launcher's match: the UPDATE page checks, plans and stages against the install; the next match plays it")
{
    MCHostedRelease release("launcher-update");
    const MCLauncherCopy launcher("launcher-update", release.Game.Path());
    const MCGameFolder::MCPlayed played = launcher.Played(release.Game.Path());
    REQUIRE(played.Game == release.Game.Path());

    // The updater as the start sets it (Main.cpp's ContentSetup): the copy is the game folder played.
    MCContentUpdater::MCSetup setup = release.Setup();
    setup.GameFolder = played.Game;
    MCUpdater::SetContent(setup, [host = release.Host.Path()] { return std::make_unique<MCFolderSource>(host); });

    struct MCContentReset
    {
        ~MCContentReset() { MCUpdater::ClearContent(); }
    } reset;

    MCUpdater::CheckAtStart();
    REQUIRE(FramesUntil([] { return Stage() == MCStage::Found; }));
    CHECK_EQ(MCUpdater::Status().Expected, release.ContentBytes());
    MCUpdater::Answer(MCAnswer::Install);
    REQUIRE(FramesUntil([] { return Stage() != MCStage::Downloading; }));
    REQUIRE(Stage() == MCStage::Ready);
    CHECK(release.Armed());
    CHECK(launcher.Untouched());

    // The next match the launcher starts swaps it in.
    const std::unique_ptr<MCUpdateLock> lock = MCUpdateLock::Open(played.Game, MCUpdateLock::GameLock);
    REQUIRE(lock != nullptr);
    CHECK(MCContentAtStart::SwapStaged(
        {.GameFolder = launcher.Played(release.Game.Path()).Game, .RunningBuild = RunningBuild}, LauncherJoin, *lock));
    release.CheckIsRelease2();
    CHECK(launcher.Untouched());
}

TEST_CASE("updater: the program held to release.json's build; the content stages first and is armed the moment the "
          "program is ready")
{
    MCHostedRelease release("updater-program");
    release.Publish(1, 2, NewerBuild);
    MCUpdaterScope scope(release, true);
    CheckUntilFound(scope, NewerBuild);

    // release.json's version and notes, and the whole download's size.
    CHECK_EQ(MCUpdater::Status().Version, std::string("0.2.2 (600)"));
    CHECK_EQ(MCUpdater::Status().Notes, std::string(ReleaseNotes));
    const uint64_t contentBytes = release.ContentBytes();
    CHECK_EQ(MCUpdater::Status().Expected, contentBytes + ProgramSize);

    // The program waits for the content to be staged.
    MCUpdater::Answer(MCAnswer::Install);
    CHECK(scope.Program->Answers.empty());
    REQUIRE(FramesUntil([&] { return !scope.Program->Answers.empty(); }));
    CHECK(scope.Program->Answers.back() == MCAnswer::Install);
    CHECK(!release.Armed());

    constexpr uint64_t programIn = 1000;
    MCUpdater::Downloading(programIn, ProgramSize);
    CHECK(Stage() == MCStage::Downloading);
    CHECK_EQ(MCUpdater::Status().Received, contentBytes + programIn);
    CHECK_EQ(MCUpdater::Status().Expected, contentBytes + ProgramSize);

    // The program's installer armed: the content is armed with it, on the work's thread (the frame never waits for its
    // journal's writes), and READY only once it is; the program's ready answer waits.
    MCUpdater::Ready();
    CHECK(Stage() == MCStage::Downloading);
    CHECK(MCUpdater::Working());
    REQUIRE(FramesUntil([] { return Stage() != MCStage::Downloading; }));
    CHECK(Stage() == MCStage::Ready);
    CHECK_EQ(scope.Program->Answers.size(), size_t{1});
    CHECK(release.Armed());
    CHECK(StagingFree(release.Game.Path()));

    // RESTART is the program's installer's: it starts the new version, whose start swaps the content in.
    MCUpdater::Answer(MCAnswer::Install);
    CHECK(Stage() == MCStage::Installing);
    CHECK(scope.Program->Answers.back() == MCAnswer::Install);
    CHECK_EQ(*scope.Quits, 0);
    CHECK(!MCUpdater::RestartWanted());
}

TEST_CASE("updater: the program's download fails: the content stays staged, unarmed")
{
    MCHostedRelease release("program-fails");
    release.Publish(1, 2, NewerBuild);
    MCUpdaterScope scope(release, true);
    CheckUntilFound(scope, NewerBuild);
    MCUpdater::Answer(MCAnswer::Install);
    REQUIRE(FramesUntil([&] { return !scope.Program->Answers.empty(); }));
    MCUpdater::Failed("the download was cut off");
    CHECK(Stage() == MCStage::Failed);
    CHECK(MCUpdater::Status().Error.find("cut off") != std::string::npos);
    CHECK(!release.Armed());
    CHECK(StagingFree(release.Game.Path()));
}

#ifndef _WIN32
TEST_CASE("updater: the content can't be armed: the program's install is cancelled")
{
    MCHostedRelease release("arm-fails");
    release.Publish(1, 2, NewerBuild);
    MCUpdaterScope scope(release, true);
    CheckUntilFound(scope, NewerBuild);
    MCUpdater::Answer(MCAnswer::Install);
    REQUIRE(FramesUntil([&] { return !scope.Program->Answers.empty(); }));
    const std::filesystem::path update = release.Game.Path() / "Redux update";
    std::filesystem::permissions(update, std::filesystem::perms::owner_write, std::filesystem::perm_options::remove);
    MCUpdater::Ready();
    const bool ended = FramesUntil([] { return Stage() != MCStage::Downloading; });
    std::filesystem::permissions(update, std::filesystem::perms::owner_write, std::filesystem::perm_options::add);
    REQUIRE(ended);
    CHECK(scope.Program->Answers.back() == MCAnswer::Skip);
    CHECK(Stage() == MCStage::Failed);
    CHECK(!release.Armed());
    CHECK(StagingFree(release.Game.Path()));
}

TEST_CASE("updater: quitting while the content is armed waits for it; content that can't be armed cancels the "
          "program's install")
{
    MCHostedRelease release("arm-fails-quitting");
    release.Publish(1, 2, NewerBuild);
    MCUpdaterScope scope(release, true);
    CheckUntilFound(scope, NewerBuild);
    MCUpdater::Answer(MCAnswer::Install);
    REQUIRE(FramesUntil([&] { return !scope.Program->Answers.empty(); }));
    const std::filesystem::path update = release.Game.Path() / "Redux update";
    std::filesystem::permissions(update, std::filesystem::perms::owner_write, std::filesystem::perm_options::remove);
    MCUpdater::Ready();
    MCUpdater::Quit();
    std::filesystem::permissions(update, std::filesystem::perms::owner_write, std::filesystem::perm_options::add);
    CHECK(scope.Program->Answers.back() == MCAnswer::Skip);
    CHECK(!MCUpdater::Working());
    CHECK(!release.Armed());
    CHECK(StagingFree(release.Game.Path()));
}
#endif

TEST_CASE("updater: a skip: kept, and the program's backend let go for now")
{
    MCHostedRelease release("skipped");
    release.Publish(1, 2, NewerBuild);

    {
        MCUpdaterScope scope(release, true);
        CheckUntilFound(scope, NewerBuild);
        MCUpdater::Answer(MCAnswer::Skip);
        CHECK(Stage() == MCStage::None);
        CHECK(scope.Program->Answers.back() == MCAnswer::Later);
        const auto kept = MCReleaseFile::ReadKept(Read(release.User.Path() / "update.json"));
        REQUIRE(kept.has_value());
        CHECK_EQ(kept->Skipped, uint64_t{2});
    }

    // The next start offers nothing, and asks the program's backend for nothing.
    MCUpdaterScope next(release, true);
    MCUpdater::CheckAtStart();
    REQUIRE(FramesUntilIdle());
    CHECK(Stage() == MCStage::None);
    CHECK(next.Program->Checks.empty());
}

TEST_CASE("updater: the program's build isn't out yet: nothing is offered")
{
    MCHostedRelease release("not-out");
    release.Publish(1, 2, NewerBuild);
    MCUpdaterScope scope(release, true);
    MCUpdater::CheckAtStart();
    REQUIRE(FramesUntil([&] { return !scope.Program->Checks.empty(); }));
    MCUpdater::Closed();
    MCUpdater::Found("0.2.2 (600)", "late");
    CHECK(Stage() == MCStage::None);
}

TEST_CASE("updater: another copy stages: INSTALL fails, saying so")
{
    MCHostedRelease release("other-copy");
    release.Publish(1, 2, NewerBuild);
    MCUpdaterScope scope(release, true);
    CheckUntilFound(scope, NewerBuild);
    const std::unique_ptr<MCUpdateLock> other = MCUpdateLock::Open(release.Game.Path(), MCUpdateLock::StagingLock);
    REQUIRE(other != nullptr);
    REQUIRE(other->TryExclusive());
    MCUpdater::Answer(MCAnswer::Install);
    CHECK(Stage() == MCStage::Failed);
    CHECK(MCUpdater::Status().Error.find("another copy") != std::string::npos);
    CHECK(scope.Program->Answers.back() == MCAnswer::Later);
    CHECK(!release.Armed());
}

TEST_CASE("updater: the program alone holds the staging lock from INSTALL until READY; another copy installing it "
          "fails INSTALL, saying so")
{
    MCHostedRelease release("program-alone");
    const std::filesystem::path& game = release.Game.Path();
    UpdateToRelease2(release);
    release.Publish(2, 2, NewerBuild);

    {
        MCUpdaterScope scope(release, true);
        CheckUntilFound(scope, NewerBuild);
        CHECK_EQ(MCUpdater::Status().Expected, ProgramSize);
        const std::unique_ptr<MCUpdateLock> other = MCUpdateLock::Open(game, MCUpdateLock::StagingLock);
        REQUIRE(other != nullptr);
        REQUIRE(other->TryExclusive());
        MCUpdater::Answer(MCAnswer::Install);
        CHECK(Stage() == MCStage::Failed);
        CHECK(MCUpdater::Status().Error.find("another copy") != std::string::npos);
        REQUIRE(!scope.Program->Answers.empty());
        CHECK(scope.Program->Answers.back() == MCAnswer::Later);
    }

    MCUpdaterScope scope(release, true);
    CheckUntilFound(scope, NewerBuild);
    MCUpdater::Answer(MCAnswer::Install);
    REQUIRE(!scope.Program->Answers.empty());
    CHECK(scope.Program->Answers.back() == MCAnswer::Install);
    CHECK(!StagingFree(game));
    MCUpdater::Ready();
    REQUIRE(FramesUntil([] { return Stage() != MCStage::Downloading; }));
    CHECK(Stage() == MCStage::Ready);
    CHECK(StagingFree(game));
}

TEST_CASE(
    "content updater: below the lowest release a copy may stay on, the program comes alone and forced, skipped or "
    "not; at it, the update is as ever; a forced program arms no content and notes none due")
{
    MCHostedRelease release("forced-check");
    const std::filesystem::path& game = release.Game.Path();
    const MCReleaseFile::MCRequired required{.Release = 2, .Builds = {{"mac", NewerBuild}, {"windows", NewerBuild}}};
    release.Publish(1, 2, NewerBuild, true, required);

    // The player skipped release 2 before it was required: the program comes anyway.
    {
        const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
        MCFolderSource source(release.Host.Path());
        const auto offer = MCContentUpdater::Check(release.Setup(), *disk, source);
        REQUIRE(offer.has_value());
        REQUIRE(offer->has_value());
        REQUIRE(MCContentUpdater::Skip(release.Setup(), *disk, **offer).has_value());
    }

    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    MCFolderSource source(release.Host.Path());
    const auto forced = MCContentUpdater::Check(release.Setup(), *disk, source);
    REQUIRE(forced.has_value());
    REQUIRE(forced->has_value());
    CHECK((*forced)->Forced);
    CHECK((*forced)->ProgramBuild == std::optional<uint64_t>(NewerBuild));
    CHECK((*forced)->Content == nullptr);
    CHECK_EQ((*forced)->ContentBytes(), uint64_t{0});

    // Armed, it leaves the content as it is: nothing waits for the next start, and the new program's start fetches
    // nothing before anything opens.
    REQUIRE(MCContentUpdater::Arm(release.Setup(), *disk, **forced).has_value());
    CHECK(!release.Armed());
    CHECK(!MCInstalled::ReadDue(*disk, game).has_value());
    const auto record = MCInstalled::Read(game);
    REQUIRE(record.has_value());
    CHECK_EQ(record->Release, uint64_t{1});
    CHECK(MCInstalled::AtStart(*disk, game, *record, NewerBuild, 0) == MCInstalled::MCStartNeed::Nothing);

    // At the lowest release's build, nothing is forced: the skip holds again.
    release.Publish(2, 2, NewerBuild, true, MCReleaseFile::MCRequired{.Release = 2, .Builds = {{"mac", RunningBuild}}});
    const auto atIt = MCContentUpdater::Check(release.Setup(), *disk, source);
    REQUIRE(atIt.has_value());
    CHECK(!atIt->has_value());

    // The new program on the old content: the release the player skipped stays skipped (only its program was
    // forced), and the next release's update offers the content, as ever, the player's to take.
    release.Build = NewerBuild;
    const auto stillSkipped = MCContentUpdater::Check(release.Setup(), *disk, source);
    REQUIRE(stillSkipped.has_value());
    CHECK(!stillSkipped->has_value());
    release.Publish(3, 3, NewerBuild, true, required);
    const auto content = MCContentUpdater::Check(release.Setup(), *disk, source);
    REQUIRE(content.has_value());
    REQUIRE(content->has_value());
    CHECK(!(*content)->Forced);
    CHECK(!(*content)->ProgramBuild.has_value());
    REQUIRE((*content)->Content != nullptr);
    CHECK((*content)->Content->Plan.Changes());
}

TEST_CASE("content updater: a Mac copy below the lowest release whose program release.json gives no signature for "
          "isn't forced: its update plans the content as ever")
{
    MCHostedRelease release("forced-unsigned");
    release.Publish(1, 2, NewerBuild, false, MCReleaseFile::MCRequired{.Release = 2, .Builds = {{"mac", NewerBuild}}});
    MCFolderSource source(release.Host.Path());
    const auto offer = MCContentUpdater::Check(release.Setup(), *MakeDisk(), source);
    REQUIRE(offer.has_value());
    REQUIRE(offer->has_value());
    CHECK(!(*offer)->Forced);
    CHECK(!(*offer)->ProgramBuild.has_value());
    CHECK((*offer)->Content != nullptr);
}

TEST_CASE("updater: below the lowest release a copy may stay on, the program downloads by itself and goes in as the "
          "game quits, the content left as it was; the new program's start offers the content, the player's to take")
{
    MCHostedRelease release("forced-updater");
    release.Publish(1, 2, NewerBuild, true,
                    MCReleaseFile::MCRequired{.Release = 2, .Builds = {{"mac", NewerBuild}, {"windows", NewerBuild}}});

    {
        MCUpdaterScope scope(release, true);
        MCUpdater::CheckAtStart();
        REQUIRE(FramesUntil([&] { return !scope.Program->Checks.empty(); }));
        CHECK(scope.Program->Checks.front() == std::optional<uint64_t>(NewerBuild));

        // Found: no question; it downloads from the next frame, the page showing it (no SKIP to press).
        MCUpdater::Found(std::format("{}.0 ({})", ReleaseVersion, NewerBuild), "Sparkle's own notes.");
        CHECK(Stage() == MCStage::Downloading);
        CHECK(scope.Program->Answers.empty());
        REQUIRE(FramesUntil([&] { return !scope.Program->Answers.empty(); }));
        CHECK(scope.Program->Answers.back() == MCAnswer::Install);
        CHECK_EQ(MCUpdater::Status().Expected, ProgramSize);
        CHECK(!StagingFree(release.Game.Path()));

        // Ready: in as the game quits; nothing of the content armed or noted due.
        MCUpdater::Ready();
        REQUIRE(FramesUntil([] { return Stage() != MCStage::Downloading; }));
        CHECK(Stage() == MCStage::Ready);
        CHECK(MCUpdater::Status().GoesIn == MCUpdater::MCGoesIn::AsItQuits);
        CHECK(!release.Armed());
        CHECK(!MCInstalled::ReadDue(*MakeDisk(), release.Game.Path()).has_value());
        CHECK(StagingFree(release.Game.Path()));
        CHECK_EQ(*scope.Quits, 0);
        MCUpdater::Quit();
    }

    // The next start runs the new program on the old content: the update shows the content, waiting for INSTALL.
    release.Build = NewerBuild;
    MCUpdaterScope next(release, true);
    CheckUntilFound(next, std::nullopt);
    CHECK(next.Program->Checks.empty());
    CHECK_EQ(MCUpdater::Status().Expected, release.ContentBytes());
    CHECK(!release.Armed());
}

TEST_CASE("updater: Sparkle installing without its ready step (an update it downloaded before) arms the content too")
{
    MCHostedRelease release("installs-at-once");
    release.Publish(1, 2, NewerBuild);
    MCUpdaterScope scope(release, true);
    CheckUntilFound(scope, NewerBuild);
    MCUpdater::Answer(MCAnswer::Install);
    REQUIRE(FramesUntil([&] { return !scope.Program->Answers.empty(); }));
    MCUpdater::Installing();
    CHECK(Stage() == MCStage::Installing);
    CHECK(release.Armed());
    CHECK(StagingFree(release.Game.Path()));
}

#ifndef _WIN32
TEST_CASE("updater: Sparkle installing without its ready step with content that can't be armed: the update stays "
          "failed")
{
    MCHostedRelease release("installs-at-once-arm-fails");
    release.Publish(1, 2, NewerBuild);
    MCUpdaterScope scope(release, true);
    CheckUntilFound(scope, NewerBuild);
    MCUpdater::Answer(MCAnswer::Install);
    REQUIRE(FramesUntil([&] { return !scope.Program->Answers.empty(); }));
    const std::filesystem::path update = release.Game.Path() / "Redux update";
    std::filesystem::permissions(update, std::filesystem::perms::owner_write, std::filesystem::perm_options::remove);
    MCUpdater::Installing();
    std::filesystem::permissions(update, std::filesystem::perms::owner_write, std::filesystem::perm_options::add);
    CHECK(Stage() == MCStage::Failed);
    CHECK(!MCUpdater::Status().Error.empty());
    CHECK(!release.Armed());
    CHECK(StagingFree(release.Game.Path()));
}
#endif

TEST_CASE("updater: Sparkle ending its session while the update is shown fails it rather than wait; INSTALL then "
          "looks again")
{
    MCHostedRelease release("session-ends");
    release.Publish(1, 2, NewerBuild);
    MCUpdaterScope scope(release, true);
    CheckUntilFound(scope, NewerBuild);
    MCUpdater::Closed();
    CHECK(Stage() == MCStage::Failed);
    CHECK(scope.Program->Answers.empty());
    CHECK(!release.Armed());

    // INSTALL: the check again, and the program's backend asked for its build again; nothing passed on to it yet.
    MCUpdater::Answer(MCAnswer::Install);
    CHECK(Stage() == MCStage::Downloading);
    REQUIRE(FramesUntil([&] { return scope.Program->Checks.size() == 2; }));
    CHECK(scope.Program->Checks.back() == NewerBuild);
    CHECK(scope.Program->Answers.empty());
    CHECK(Stage() == MCStage::Downloading);
}

TEST_CASE(
    "content updater: HD removed and got again at the release installed, its size recorded; removed, the player's "
    "version of an HD file is deleted too, a file of their own left")
{
    MCHostedRelease release("sets");
    const std::filesystem::path& game = release.Game.Path();
    UpdateToRelease2(release);
    const auto record = MCInstalled::Read(game);
    REQUIRE(record.has_value());
    CHECK_EQ(record->SetBytes.at("hd"), uint64_t{Terrain().size()});
    CHECK_EQ(record->SetBytes.at("game"), uint64_t{10 + 13 + 12});

    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    MCFolderSource source(release.Host.Path());
    const MCContentUpdater::MCSetup setup = release.Setup();

    // Nothing chosen apart from what the copy has: no change.
    CHECK(!MCContentUpdater::Chosen(*disk, game).has_value());
    const auto none = MCContentUpdater::CheckSets(setup, *disk, source);
    REQUIRE(none.has_value());
    CHECK(!none->has_value());

    // HD removed: nothing downloaded, its file moved out at the swap, its emptied folder gone; a second change waits
    // for the start that puts the first in place.
    REQUIRE(MCContentUpdater::Choose(*disk, game, WithoutHd).has_value());
    CHECK(MCContentUpdater::Chosen(*disk, game) == WithoutHd);
    const auto removal = MCContentUpdater::CheckSets(setup, *disk, source);
    REQUIRE(removal.has_value());
    REQUIRE(removal->has_value());
    CHECK_EQ((*removal)->ContentBytes(), uint64_t{0});
    CHECK_EQ((*removal)->Release.Number, uint64_t{2});
    REQUIRE(MCContentUpdater::Stage(setup, *disk, source, **removal, GoOn).has_value());
    REQUIRE(MCContentUpdater::Arm(setup, *disk, **removal).has_value());
    const auto waits = MCContentUpdater::CheckSets(setup, *disk, source);
    REQUIRE(!waits.has_value());
    CHECK(waits.error().find("next start") != std::string::npos);
    REQUIRE(MCContentSwap::Run(*disk, game).Outcome == MCContentSwap::MCOutcome::Swapped);
    CHECK(!std::filesystem::exists(game / "HD"));
    CHECK_EQ(Read(game / "data" / "same.fit"), std::string("same in both"));
    CHECK(InstalledSets(release) == WithoutHd);

    // HD got again: its file fetched from its zip.
    ChangeSets(release, WithHd);
    CHECK(Read(game / "HD" / "terrain.hda") == Terrain());
    CHECK(InstalledSets(release) == WithHd);
    CHECK_EQ(MCInstalled::Read(game)->Files.size(), size_t{4});

    // HD removed deletes the player's version of an HD file too, keeping nothing (GET downloads it again); a file of
    // their own in the folder stays, and so does the folder.
    Write(game / "HD" / "terrain.hda", "my own terrain");
    Write(game / "HD" / "mine.hda", "added by the player");
    ChangeSets(release, WithoutHd);
    CHECK(!std::filesystem::exists(game / "HD" / "terrain.hda"));
    CHECK(!std::filesystem::exists(game / "Redux backup"));
    CHECK_EQ(Read(game / "HD" / "mine.hda"), std::string("added by the player"));
    CHECK(InstalledSets(release) == WithoutHd);

    // A sets file that can't be read is left aside: the copy keeps the sets its record has.
    Write(game / "Redux update" / "sets.json", "not json");
    CHECK(!MCContentUpdater::Chosen(*disk, game).has_value());
    Write(game / "Redux update" / "sets.json", R"({"format": 1, "sets": ["game", 2]})");
    CHECK(!MCContentUpdater::Chosen(*disk, game).has_value());
    CHECK(MCContentUpdater::Wanted(release.Setup(), *disk, *MCInstalled::Read(game)) == WithoutHd);
}

TEST_CASE("content updater: lists are kept: read again unfetched, fetched again when damaged, HD removed offline; only "
          "the installed release's and the newest stay")
{
    MCHostedRelease release("kept-lists");
    const std::filesystem::path& game = release.Game.Path();
    const std::filesystem::path lists = game / MCFileSystem::FromUtf8(MCContentUpdater::KeptListsFolder);
    const std::string listName = MCSha256::Hex(MCSha256::Of(release.ListText)) + ".json";
    const std::string hostedList = std::format("{}/{}", MCContentUpdater::ListsFolder, listName);
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    const MCContentUpdater::MCSetup setup = release.Setup();
    const auto listsKept = [&]() { return std::distance(std::filesystem::directory_iterator(lists), {}); };
    const auto fetchesAtCheck = [&]()
    {
        MCFolderSource source(release.Host.Path());
        const auto offer = MCContentUpdater::Check(setup, *disk, source);
        REQUIRE(offer.has_value());
        REQUIRE(offer->has_value());
        return std::ranges::count(source.Asked(), hostedList);
    };

    // Kept before: the installed release's list, and an older one.
    const std::string installedName = MCSha256::Hex(release.Installed.List) + ".json";
    Write(lists / installedName, "release 1's list");
    Write(lists / (MCSha256::Hex(MCSha256::Of("an older list")) + ".json"), "an older list");

    // Fetched once and kept, beside the installed release's alone; read from there while the update waits.
    CHECK_EQ(fetchesAtCheck(), 1);
    CHECK_EQ(Read(lists / listName), release.ListText);
    CHECK(std::filesystem::exists(lists / installedName));
    CHECK_EQ(listsKept(), 2);
    CHECK_EQ(fetchesAtCheck(), 0);

    // One kept that isn't what its name says is fetched again.
    Write(lists / listName, "damaged");
    CHECK_EQ(fetchesAtCheck(), 1);
    CHECK_EQ(Read(lists / listName), release.ListText);

    // Installed, HD taken out, then got again: planned with the host out of reach, from the installed release's list
    // kept (only its download needs the host).
    UpdateToRelease2(release);
    ChangeSets(release, WithoutHd);
    REQUIRE(MCContentUpdater::Choose(*disk, game, WithHd).has_value());
    MCFolderSource offline(release.Host.Path() / "out-of-reach");
    const auto addition = MCContentUpdater::CheckSets(setup, *disk, offline);
    REQUIRE(addition.has_value());
    REQUIRE(addition->has_value());
    CHECK(offline.Asked().empty());
    CHECK((*addition)->ContentBytes() > 0);
}

TEST_CASE("content updater: HD OPTIONS' REMOVE is planned from the record alone, with no host and no list kept")
{
    MCHostedRelease release("remove-offline");
    const std::filesystem::path& game = release.Game.Path();
    const std::filesystem::path lists = game / MCFileSystem::FromUtf8(MCContentUpdater::KeptListsFolder);
    UpdateToRelease2(release);
    std::filesystem::remove_all(lists);
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    const MCContentUpdater::MCSetup setup = release.Setup();

    REQUIRE(MCContentUpdater::Choose(*disk, game, WithoutHd).has_value());
    MCFolderSource offline(release.Host.Path() / "out-of-reach");
    const auto removal = MCContentUpdater::CheckSets(setup, *disk, offline);
    REQUIRE(removal.has_value());
    REQUIRE(removal->has_value());
    CHECK_EQ((*removal)->ContentBytes(), uint64_t{0});
    REQUIRE(MCContentUpdater::Stage(setup, *disk, offline, **removal, GoOn).has_value());
    REQUIRE(MCContentUpdater::Arm(setup, *disk, **removal).has_value());
    CHECK(offline.Asked().empty());
    CHECK(!std::filesystem::exists(lists));
    REQUIRE(MCContentSwap::Run(*disk, game).Outcome == MCContentSwap::MCOutcome::Swapped);
    CHECK(!std::filesystem::exists(game / "HD"));

    // The game's files stay as recorded, with the release, its list and HD's size, for GET.
    const auto record = MCInstalled::Read(game);
    REQUIRE(record.has_value());
    CHECK(record->Sets == WithoutHd);
    CHECK_EQ(record->Files.size(), size_t{3});
    CHECK(!record->Files.contains("HD/TERRAIN.HDA"));
    CHECK_EQ(record->Release, uint64_t{2});
    CHECK(record->List == MCSha256::Of(release.ListText));
    CHECK_EQ(record->SetBytes.at("hd"), uint64_t{Terrain().size()});
    CHECK_EQ(Read(game / "data" / "same.fit"), std::string("same in both"));

    // Got again, from the host.
    ChangeSets(release, WithHd);
    CHECK(Read(game / "HD" / "terrain.hda") == Terrain());
    CHECK(InstalledSets(release) == WithHd);
}

namespace
{
    /// <summary>The sets with the HD pack's 2x art.</summary>
    const MCContentUpdater::MCSets WithHd2x = {"game", "hd", "hd2x"};

    /// <summary>Machines whose default HD art is the 2x set (8 GB) and the full set (16 GB).</summary>
    const MCContentUpdater::MCMachine SmallMachine{.MemoryBytes = uint64_t{8} << 30};
    const MCContentUpdater::MCMachine BigMachine{.MemoryBytes = uint64_t{16} << 30};

    /// <summary>The terrain's bytes in the 2x set, and HD's palette, the same in both sets.</summary>
    constexpr std::string_view TerrainAt2x = "the terrain at 2x";
    constexpr std::string_view Palette = "the HD palette";

    /// <summary>
    /// Release 2 with the 2x set: the terrain's variant at its path (its own zip), and a palette in both sets (the HD
    /// set's zip), as the release script lists them.
    /// </summary>
    void AddTwoX(MCHostedRelease& release)
    {
        const std::string shared = StoredZip({{"HD/palette.rgb", std::string(Palette)}});
        const std::string twoX = StoredZip({{"HD/terrain.hda", std::string(TerrainAt2x)}});
        Write(release.Host.Path() / "hd-2.zip", shared);
        Write(release.Host.Path() / "hd2x-2.zip", twoX);
        MCContentList::MCList list = release.List;
        list.Zips.push_back({"hd-2.zip", shared.size(), MCSha256::Of(shared)});
        list.Zips.push_back({"hd2x-2.zip", twoX.size(), MCSha256::Of(twoX)});
        list.Files.push_back({.Path = "HD/palette.rgb",
                              .Set = "hd",
                              .Size = Palette.size(),
                              .Sha256 = MCSha256::Of(Palette),
                              .Zip = "hd-2.zip"});
        list.Variants.push_back({.Path = "HD/terrain.hda",
                                 .Set = "hd2x",
                                 .Size = TerrainAt2x.size(),
                                 .Sha256 = MCSha256::Of(TerrainAt2x),
                                 .Zip = "hd2x-2.zip"});
        release.SetList(std::move(list));
    }

    /// <summary>The sets the update <paramref name="release"/>'s copy is offered plans for.</summary>
    MCContentUpdater::MCSets OfferedSets(const MCHostedRelease& release)
    {
        MCFolderSource source(release.Host.Path());
        const auto offer = MCContentUpdater::Check(release.Setup(), *MakeDisk(), source);
        REQUIRE(offer.has_value());
        REQUIRE(offer->has_value());
        REQUIRE((*offer)->Content != nullptr);
        return (*offer)->Content->Plan.Record.Sets;
    }
}

TEST_CASE("content updater: where the player didn't pick the HD art's size, an update takes the machine's: the 2x art "
          "under 12 GB, the full art above; a size the player picked holds on any machine; sets.json from before is "
          "the machine's")
{
    MCHostedRelease release("two-x-machine");
    AddTwoX(release);
    const std::filesystem::path& game = release.Game.Path();
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();

    // An installer's answer from before the 2x set (no "picked"): the machine's.
    Write(game / "Redux update" / "sets.json", R"({"format": 1, "sets": ["game", "hd"]})");
    const auto before = MCContentUpdater::Choice(*disk, game);
    REQUIRE(before.has_value());
    CHECK(before->Picked == MCContentUpdater::MCPicked::Machine);
    release.Machine = SmallMachine;
    CHECK(OfferedSets(release) == WithHd2x);
    release.Machine = BigMachine;
    CHECK(OfferedSets(release) == WithHd);

    // Kept, the copy keeps the size it has (the full art here), whatever the machine: nothing switches by itself.
    release.Machine = SmallMachine;
    const auto record = MCInstalled::Read(game);
    REQUIRE(record.has_value());
    CHECK(MCContentUpdater::Wanted(release.Setup(), *disk, *record) == WithHd);
    CHECK(MCContentUpdater::Wanted(release.Setup(), *disk, *record, MCContentUpdater::MCFor::Downloading) == WithHd2x);

    // The player's pick holds on either machine.
    REQUIRE(MCContentUpdater::Choose(*disk, game, WithHd, MCContentUpdater::MCPicked::Player).has_value());
    CHECK(OfferedSets(release) == WithHd);
    REQUIRE(MCContentUpdater::Choose(*disk, game, WithHd2x, MCContentUpdater::MCPicked::Player).has_value());
    release.Machine = BigMachine;
    CHECK(OfferedSets(release) == WithHd2x);
    const auto picked = MCContentUpdater::Choice(*disk, game);
    REQUIRE(picked.has_value());
    CHECK(picked->Sets == WithHd2x);
    CHECK(picked->Picked == MCContentUpdater::MCPicked::Player);

    // The 2x art goes only with HD: without HD, none; the 2x set alone brings HD with it.
    REQUIRE(MCContentUpdater::Choose(*disk, game, {"game", "hd2x"}, MCContentUpdater::MCPicked::Player).has_value());
    CHECK(OfferedSets(release) == WithHd2x);
    REQUIRE(MCContentUpdater::Choose(*disk, game, WithoutHd).has_value());
    release.Machine = SmallMachine;
    CHECK(OfferedSets(release) == WithoutHd);

    // A pick that isn't the machine's or the player's leaves the copy with the sets it has.
    Write(game / "Redux update" / "sets.json", R"({"format": 1, "sets": ["game"], "picked": "someone"})");
    CHECK(!MCContentUpdater::Choice(*disk, game).has_value());

    // The machine's default: memory under 12 GB, a card of its own under 4 GB (3.5 GiB), or no BC7.
    CHECK(MCContentUpdater::Takes2x(SmallMachine));
    CHECK(!MCContentUpdater::Takes2x(BigMachine));
    CHECK(!MCContentUpdater::Takes2x({}));
    CHECK(MCContentUpdater::Takes2x({.MemoryBytes = uint64_t{32} << 30, .CardBytes = uint64_t{3} << 30}));
    CHECK(!MCContentUpdater::Takes2x({.MemoryBytes = uint64_t{32} << 30, .CardBytes = uint64_t{4000} << 20}));
    CHECK(MCContentUpdater::Takes2x({.MemoryBytes = uint64_t{32} << 30, .SamplesBc7 = false}));
}

TEST_CASE("content updater: the 2x art and the full art switch at the release installed: the 2x files in its place, "
          "the shared ones kept; back to the full art, the 2x files replaced and none kept; HD out, every file of both")
{
    MCHostedRelease release("two-x-switch");
    AddTwoX(release);
    const std::filesystem::path& game = release.Game.Path();
    release.Machine = BigMachine;
    UpdateToRelease2(release);
    CHECK(Read(game / "HD" / "terrain.hda") == Terrain());
    CHECK_EQ(Read(game / "HD" / "palette.rgb"), std::string(Palette));
    CHECK(InstalledSets(release) == WithHd);
    const auto full = MCInstalled::Read(game);
    REQUIRE(full.has_value());
    // Release 2's four files and the palette.
    CHECK_EQ(full->Files.size(), size_t{5});
    CHECK_EQ(full->SetBytes.at("hd"), uint64_t{Terrain().size() + Palette.size()});
    CHECK_EQ(full->SetBytes.at("hd2x"), uint64_t{TerrainAt2x.size() + Palette.size()});

    // The player picks the 2x art: only the terrain's 2x copy is fetched, the palette stays.
    {
        const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
        REQUIRE(MCContentUpdater::Choose(*disk, game, WithHd2x, MCContentUpdater::MCPicked::Player).has_value());
        MCFolderSource source(release.Host.Path());
        const auto change = MCContentUpdater::CheckSets(release.Setup(), *disk, source);
        REQUIRE(change.has_value());
        REQUIRE(change->has_value());
        CHECK_EQ((*change)->ContentBytes(), uint64_t{std::filesystem::file_size(release.Host.Path() / "hd2x-2.zip")});
        PutInPlace(release, **change);
    }

    CHECK_EQ(Read(game / "HD" / "terrain.hda"), std::string(TerrainAt2x));
    CHECK_EQ(Read(game / "HD" / "palette.rgb"), std::string(Palette));
    CHECK(InstalledSets(release) == WithHd2x);
    CHECK(!std::filesystem::exists(game / "Redux backup" / "HD" / "terrain.hda"));

    // Back to the full art: fetched again (not a removal planned from the record), the 2x copy not kept.
    ChangeSets(release, WithHd, MCContentUpdater::MCPicked::Player);
    CHECK(Read(game / "HD" / "terrain.hda") == Terrain());
    CHECK(InstalledSets(release) == WithHd);
    CHECK(!std::filesystem::exists(game / "Redux backup" / "HD" / "terrain.hda"));

    // With the 2x art again, HD out: every HD file goes, kept nowhere.
    ChangeSets(release, WithHd2x, MCContentUpdater::MCPicked::Player);
    ChangeSets(release, WithoutHd);
    CHECK(!std::filesystem::exists(game / "HD" / "terrain.hda"));
    CHECK(!std::filesystem::exists(game / "HD" / "palette.rgb"));
    CHECK(!std::filesystem::exists(game / "Redux backup" / "HD"));
    CHECK(InstalledSets(release) == WithoutHd);
}

TEST_CASE("content updater: the first start takes the machine's HD art where the player didn't pick it, and the "
          "player's where they did")
{
    MCHostedRelease release("two-x-first");
    AddTwoX(release);
    const std::filesystem::path& game = release.Game.Path();
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();

    const auto install = [&](const MCContentUpdater::MCSets& sets, MCContentUpdater::MCPicked picked)
    {
        std::filesystem::remove_all(game);
        std::filesystem::create_directories(game);
        REQUIRE(MCContentUpdater::Choose(*disk, game, sets, picked).has_value());
        MCFolderSource source(release.Host.Path());
        REQUIRE(MCContentUpdater::Install(release.Setup(), *disk, source, GoOn).has_value());
        REQUIRE(MCContentSwap::Run(*disk, game).Outcome == MCContentSwap::MCOutcome::Swapped);
        return InstalledSets(release);
    };

    release.Machine = SmallMachine;
    CHECK(install(WithHd, MCContentUpdater::MCPicked::Machine) == WithHd2x);
    CHECK_EQ(Read(game / "HD" / "terrain.hda"), std::string(TerrainAt2x));
    CHECK_EQ(Read(game / "HD" / "palette.rgb"), std::string(Palette));
    CHECK(install(WithHd, MCContentUpdater::MCPicked::Player) == WithHd);
    CHECK(Read(game / "HD" / "terrain.hda") == Terrain());
    release.Machine = BigMachine;
    CHECK(install(WithHd, MCContentUpdater::MCPicked::Machine) == WithHd);
    CHECK(install(WithHd2x, MCContentUpdater::MCPicked::Player) == WithHd2x);
}

TEST_CASE("updater: HD OPTIONS shows the HD art's size and both sets' sizes; the player's pick of the 2x art is kept "
          "and put in at the next start; with an update shown, the update is planned again with it")
{
    MCHostedRelease release("two-x-updater");
    AddTwoX(release);
    const std::filesystem::path& game = release.Game.Path();
    release.Machine = BigMachine;
    UpdateToRelease2(release);

    {
        MCUpdaterScope scope(release, false);
        CHECK(MCUpdater::HdPack().Installed);
        CHECK(!MCUpdater::HdPack().TwoX);
        CHECK(!MCUpdater::HdPack().TwoXChosen);
        CHECK_EQ(MCUpdater::HdPack().Bytes, uint64_t{Terrain().size() + Palette.size()});
        CHECK_EQ(MCUpdater::HdPack().TwoXBytes, uint64_t{TerrainAt2x.size() + Palette.size()});
        MCUpdater::CheckAtStart();
        REQUIRE(FramesUntilIdle());
        CHECK(!MCUpdater::CanRestartForHd());

        MCUpdater::ChooseHdArt(true);
        CHECK(MCUpdater::HdPack().TwoXChosen);
        REQUIRE(FramesUntil([] { return MCUpdater::HdPack().Stage == MCStage::Ready; }));
        CHECK(release.Armed());
        // RESTART (HD OPTIONS, Preferences' HD pack) restarts now, its intro note left (not called: it quits).
        CHECK(MCUpdater::CanRestartForHd());
        const MCOptionalRef<const MCSettingsModel::MCSetting> pack = MCSettingsModel::Find("hd-pack");
        REQUIRE(pack.has_value());
        CHECK_EQ(pack->get().Word(), "Restart");
        CHECK_EQ(pack->get().Line(), "Downloaded. Restart the game to see it.");

        // Under a launcher whose game can't start a copy of itself: no RESTART, which would only quit; the line says the
        // art comes at the next start.
        {
            struct MCInAJob
            {
                MCInAJob() { MCUpdater::SetCanStartAgain(false); }
                MCInAJob(const MCInAJob&) = delete;
                MCInAJob& operator=(const MCInAJob&) = delete;
                ~MCInAJob() { MCUpdater::SetCanStartAgain(true); }
            } job;

            CHECK(!MCUpdater::CanRestartForHd());
            CHECK_EQ(pack->get().Word(), "");
            CHECK_EQ(pack->get().Line(), "Downloaded. It shows when the game next starts.");
        }

        CHECK(MCUpdater::CanRestartForHd());
        const auto choice = MCContentUpdater::Choice(*MakeDisk(), game);
        REQUIRE(choice.has_value());
        CHECK(choice->Picked == MCContentUpdater::MCPicked::Player);
    }

    REQUIRE(MCContentSwap::Run(*MakeDisk(), game).Outcome == MCContentSwap::MCOutcome::Swapped);
    CHECK(InstalledSets(release) == WithHd2x);

    // An update shown (another copy, at release 1 with the full art): the player's pick of the 2x art plans it again.
    MCHostedRelease shown("two-x-shown");
    AddTwoX(shown);
    shown.Machine = BigMachine;
    MCUpdaterScope scope(shown, false);
    CheckUntilFound(scope, std::nullopt);
    const uint64_t withFull = MCUpdater::Status().Expected;
    CHECK(!MCUpdater::HdPack().WithUpdate);
    MCUpdater::ChooseHdArt(true);
    CHECK(Stage() == MCStage::None);
    REQUIRE(FramesUntil([] { return Stage() == MCStage::Found; }));
    CHECK(MCUpdater::HdPack().WithUpdate);
    CHECK(MCUpdater::Status().Expected != withFull);
    MCUpdater::Answer(MCAnswer::Install);
    REQUIRE(FramesUntil([] { return Stage() != MCStage::Downloading; }));
    REQUIRE(Stage() == MCStage::Ready);
    REQUIRE(MCContentSwap::Run(*MakeDisk(), shown.Game.Path()).Outcome == MCContentSwap::MCOutcome::Swapped);
    CHECK(InstalledSets(shown) == WithHd2x);
    CHECK_EQ(Read(shown.Game.Path() / "HD" / "terrain.hda"), std::string(TerrainAt2x));
}

namespace
{
    /// <summary>
    /// Release 2's content noted due, as a game that can't read its list's format leaves it when it arms the program
    /// alone (MCContentUpdater::Arm): the art that program came for, the program the copy runs now taking it.
    /// </summary>
    void NoteRelease2Due(const MCHostedRelease& release)
    {
        REQUIRE(MCInstalled::NoteDue(*MakeDisk(), release.Game.Path(), {.Release = 2, .LowestProgram = release.Build})
                    .has_value());
    }

    /// <summary>
    /// The release's files hosted in a folder, each zip's download stalled after its first bytes until the gate opens
    /// or the work stops (the player quitting midway); the patches come whole.
    /// </summary>
    class MCStallingSource final : public MCContentStage::MCSource
    {
    public:
        MCStallingSource(std::filesystem::path folder, std::shared_ptr<MCGate> gate)
            : _Inner(std::move(folder)), _Gate(std::move(gate))
        {
        }

        std::expected<void, std::string> Fetch(std::string_view name, const std::filesystem::path& to, uint64_t size,
                                               const std::function<bool(std::span<const char>)>& received) override
        {
            if (!name.ends_with(".zip"))
            {
                return _Inner.Fetch(name, to, size, received);
            }

            uint64_t sent = 0;
            return _Inner.Fetch(name, to, size,
                                [&](std::span<const char> bytes)
                                {
                                    sent += bytes.size();

                                    if (!received(bytes))
                                    {
                                        return false;
                                    }

                                    while (sent >= SendBytes && !_Gate->Open)
                                    {
                                        _Gate->Reached = true;

                                        if (!received({}))
                                        {
                                            return false;
                                        }

                                        std::this_thread::sleep_for(LookAgain);
                                    }

                                    return true;
                                });
        }

        std::expected<std::string, std::string> Read(std::string_view name, size_t most) override
        {
            return _Inner.Read(name, most);
        }

    private:
        MCFolderSource _Inner;
        std::shared_ptr<MCGate> _Gate;
    };

    /// <summary>What release 2's update downloads for a copy of release 1 with HD: the terrain's patch and a zip.</summary>
    uint64_t UpdateBytes(const MCHostedRelease& release)
    {
        return std::filesystem::file_size(release.Host.Path() / "patches" / "terrain-1-2.hdiff") +
               std::filesystem::file_size(release.Host.Path() / "update-2.zip");
    }
}

TEST_CASE("content updater: a list of format 2, with the 2x set, is read, and one of format 1 still is; a list of a "
          "format newer than the game reads brings the program alone, its release's content noted due")
{
    MCHostedRelease release("list-formats");
    AddTwoX(release);
    release.Machine = SmallMachine;
    const std::filesystem::path& game = release.Game.Path();
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    MCFolderSource source(release.Host.Path());

    // Format 2, a list with the 2x set (release 9's on): planned, the 2x art in its place on a small machine.
    MCContentList::MCList list = release.List;
    list.Format = 2;
    release.SetList(list);
    const auto two = MCContentUpdater::Check(release.Setup(), *disk, source);
    REQUIRE(two.has_value());
    REQUIRE(two->has_value());
    REQUIRE((*two)->Content != nullptr);
    CHECK_EQ((*two)->Content->List.Format, uint64_t{2});
    CHECK((*two)->Content->Plan.Record.Sets == WithHd2x);

    // Format 1 (release 8's): as ever.
    list.Format = 1;
    release.SetList(list);
    const auto one = MCContentUpdater::Check(release.Setup(), *disk, source);
    REQUIRE(one.has_value());
    REQUIRE(one->has_value());
    REQUIRE((*one)->Content != nullptr);
    CHECK_EQ((*one)->Content->List.Format, uint64_t{1});

    // A format newer than this game reads: the program alone, which takes the release's content; armed, it notes that
    // content due, for the new program to get.
    list.Format = MCContentList::KnownFormat + 1;
    release.SetList(list);
    release.Publish(2, 2, NewerBuild);
    const auto newer = MCContentUpdater::Check(release.Setup(), *disk, source);
    REQUIRE(newer.has_value());
    REQUIRE(newer->has_value());
    CHECK((*newer)->Content == nullptr);
    CHECK((*newer)->ProgramBuild == std::optional<uint64_t>(NewerBuild));
    REQUIRE(MCContentUpdater::Arm(release.Setup(), *disk, **newer).has_value());
    CHECK(!release.Armed());
    const MCInstalled::MCDue due{.Release = 2, .LowestProgram = NewerBuild};
    CHECK(MCInstalled::ReadDue(*disk, game) == due);
}

TEST_CASE("updater: the art a program installed alone came for downloads by itself even where the player skipped its "
          "release")
{
    MCHostedRelease release("due-skipped");

    // The release skipped (an earlier offer of it), then its program installed alone (another copy's INSTALL, say).
    {
        const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
        MCFolderSource source(release.Host.Path());
        const auto offer = MCContentUpdater::Check(release.Setup(), *disk, source);
        REQUIRE(offer.has_value());
        REQUIRE(offer->has_value());
        REQUIRE(MCContentUpdater::Skip(release.Setup(), *disk, **offer).has_value());
    }

    NoteRelease2Due(release);
    MCUpdaterScope scope(release, false);
    MCUpdater::CheckAtStart();
    REQUIRE(FramesUntil([] { return Stage() == MCStage::Ready; }));
    CHECK(release.Armed());
    REQUIRE(MCContentSwap::Run(*MakeDisk(), release.Game.Path()).Outcome == MCContentSwap::MCOutcome::Swapped);
    release.CheckIsRelease2();
    CHECK(!MCInstalled::ReadDue(*MakeDisk(), release.Game.Path()).has_value());
}

TEST_CASE("updater: the art a program installed alone came for, quit midway, downloads by itself again at the next "
          "start, counting from its first report what's in hand (the staged patch, the cut zip resumed by its range)")
{
    MCHostedRelease release("due-quit");
    const std::filesystem::path& game = release.Game.Path();
    NoteRelease2Due(release);
    const uint64_t inHand =
        std::filesystem::file_size(release.Host.Path() / "patches" / "terrain-1-2.hdiff") + uint64_t{SendBytes};

    // The first start: the download starts by itself and stalls in the update zip; the player quits.
    {
        const auto stall = std::make_shared<MCGate>();
        MCUpdaterScope scope(release, false, [host = release.Host.Path(), stall]
                             { return std::make_unique<MCStallingSource>(host, stall); });
        MCUpdater::CheckAtStart();
        REQUIRE(FramesUntil([&] { return stall->Reached && MCUpdater::Status().Received == inHand; }));
        CHECK(Stage() == MCStage::Downloading);
        MCUpdater::Quit();
    }

    REQUIRE_EQ(std::filesystem::file_size(game / "Redux update" / "download" / "update-2.zip"), uint64_t{SendBytes});
    CHECK(!release.Armed());

    // The next start: by itself again, counting what's in hand from the first, out of the whole.
    const auto gate = std::make_shared<MCGate>();
    MCUpdaterScope next(release, false,
                        [host = release.Host.Path(), gate] { return std::make_unique<MCHeldSource>(host, gate); });
    MCUpdater::CheckAtStart();
    REQUIRE(FramesUntil([&] { return gate->Reached && MCUpdater::Status().Received != 0; }));
    CHECK(Stage() == MCStage::Downloading);
    CHECK_EQ(MCUpdater::Status().Received, inHand);
    CHECK_EQ(MCUpdater::Status().Expected, UpdateBytes(release));
    gate->Open = true;
    REQUIRE(FramesUntil([] { return Stage() == MCStage::Ready; }));
    CHECK(release.Armed());
    REQUIRE(MCContentSwap::Run(*MakeDisk(), game).Outcome == MCContentSwap::MCOutcome::Swapped);
    release.CheckIsRelease2();
}

TEST_CASE("content updater: an update is planned for the sets chosen")
{
    MCHostedRelease release("update-sets");
    const std::filesystem::path& game = release.Game.Path();
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    REQUIRE(MCContentUpdater::Choose(*disk, game, WithoutHd).has_value());
    MCFolderSource source(release.Host.Path());
    const auto offer = MCContentUpdater::Check(release.Setup(), *disk, source);
    REQUIRE(offer.has_value());
    REQUIRE(offer->has_value());

    // The HD file isn't patched but removed; only the update zip is downloaded.
    CHECK_EQ((*offer)->ContentBytes(), uint64_t{std::filesystem::file_size(release.Host.Path() / "update-2.zip")});
    PutInPlace(release, **offer);
    CHECK(!std::filesystem::exists(game / "HD"));
    CHECK_EQ(Read(game / "data" / "changed.fit"), std::string("changed v2"));
    CHECK(InstalledSets(release) == WithoutHd);
}

TEST_CASE("content updater: the first start installs the sets chosen into a folder an installer prepared, a cut "
          "download resumed; one copy at a time; content needing a newer program refused")
{
    MCHostedRelease release("first");
    const std::filesystem::path& game = release.Game.Path();
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    const MCContentUpdater::MCSetup setup = release.Setup();

    // An empty folder an installer prepared: its answer, and nothing else.
    std::filesystem::remove_all(game);
    std::filesystem::create_directories(game);
    CHECK(!MCContentUpdater::AwaitsInstall(*disk, game));
    REQUIRE(MCContentUpdater::Choose(*disk, game, WithHd).has_value());
    CHECK(MCContentUpdater::AwaitsInstall(*disk, game));

    // Another copy downloading it: this one waits.
    {
        const std::unique_ptr<MCUpdateLock> other = MCUpdateLock::Open(game, MCUpdateLock::StagingLock);
        REQUIRE(other != nullptr);
        REQUIRE(other->TryExclusive());
        MCFolderSource source(release.Host.Path());
        const auto held = MCContentUpdater::Install(setup, *disk, source, GoOn);
        REQUIRE(!held.has_value());
        CHECK(held.error().Reason.find("another copy") != std::string::npos);
    }

    // Cut off midway, then again: it resumes, and the swap puts release 2 in place.
    MCFolderSource cut(release.Host.Path());
    cut.CutAfter(SendBytes);
    REQUIRE(!MCContentUpdater::Install(setup, *disk, cut, GoOn).has_value());
    CHECK(MCContentUpdater::AwaitsInstall(*disk, game));
    MCFolderSource source(release.Host.Path());
    std::vector<std::pair<uint64_t, uint64_t>> progress;
    REQUIRE(MCContentUpdater::Install(setup, *disk, source,
                                      [&](const MCUpdateWork::MCProgressReport& report)
                                      {
                                          progress.emplace_back(report.Received, report.Expected);
                                          return true;
                                      })
                .has_value());
    REQUIRE(!progress.empty());
    CHECK_EQ(progress.back().first, progress.back().second);
    CHECK(MCContentUpdater::AwaitsInstall(*disk, game));
    REQUIRE(MCContentSwap::Run(*disk, game).Outcome == MCContentSwap::MCOutcome::Swapped);
    CHECK(!MCContentUpdater::AwaitsInstall(*disk, game));
    release.CheckIsRelease2();
    CHECK(InstalledSets(release) == WithHd);

    // Without HD chosen, its files never come.
    std::filesystem::remove_all(game);
    std::filesystem::create_directories(game);
    REQUIRE(MCContentUpdater::Choose(*disk, game, WithoutHd).has_value());
    REQUIRE(MCContentUpdater::Install(setup, *disk, source, GoOn).has_value());
    REQUIRE(MCContentSwap::Run(*disk, game).Outcome == MCContentSwap::MCOutcome::Swapped);
    CHECK(!std::filesystem::exists(game / "HD"));
    CHECK_EQ(Read(game / "data" / "same.fit"), std::string("same in both"));

    // Content that needs a newer program than the one running isn't installed.
    std::filesystem::remove_all(game);
    std::filesystem::create_directories(game);
    REQUIRE(MCContentUpdater::Choose(*disk, game, WithoutHd).has_value());
    release.List.LowestProgram = NewerBuild;
    release.ListText = MCContentList::Write(release.List);
    Write(release.Host.Path() / "lists" / (MCSha256::Hex(MCSha256::Of(release.ListText)) + ".json"), release.ListText);
    release.Publish(2, 2, NewerBuild);
    const auto newer = MCContentUpdater::CheckInstall(setup, *disk, source);
    REQUIRE(!newer.has_value());
    CHECK(newer.error().find("newer than") != std::string::npos);
}

TEST_CASE("content updater: update.json that can't be read stops the check and a skip, left as it is; issues kept that "
          "can't be written stop the check")
{
    MCHostedRelease release("kept-closed");
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    const MCContentUpdater::MCSetup setup = release.Setup();
    const std::filesystem::path kept = release.User.Path() / MCFileSystem::FromUtf8(MCReleaseFile::KeptFile);
    MCFolderSource source(release.Host.Path());

    // Damaged: never taken for none, which would lower the issues kept at the next write.
    const std::string damaged = R"({"keyListIssue": 1, "releaseIssue": )";
    Write(kept, damaged);
    const auto unread = MCContentUpdater::Check(setup, *disk, source);
    REQUIRE(!unread.has_value());
    CHECK(unread.error().find("update.json") != std::string::npos);
    const MCContentUpdater::MCOffer skipped{.Release = {.Number = 2}};
    CHECK(!MCContentUpdater::Skip(setup, *disk, skipped).has_value());
    CHECK_EQ(Read(kept), damaged);

    // Higher issues kept than the host's: refused, and what's kept stays.
    const std::string higher = MCReleaseFile::KeptText({.KeyListIssue = 1, .ReleaseIssue = 5, .RolloutNumber = 7});
    Write(kept, higher);
    const auto older = MCContentUpdater::Check(setup, *disk, source);
    REQUIRE(!older.has_value());
    CHECK(older.error().find("older") != std::string::npos);
    CHECK_EQ(Read(kept), higher);

#ifndef _WIN32
    // What's kept can't be written: the check fails before the game acts on the release.
    std::filesystem::remove(kept);
    std::filesystem::permissions(release.User.Path(), std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::remove);
    const auto unwritten = MCContentUpdater::Check(setup, *disk, source);
    std::filesystem::permissions(release.User.Path(), std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::add);
    REQUIRE(!unwritten.has_value());
    CHECK(unwritten.error().find("can't be written") != std::string::npos);
    CHECK(!std::filesystem::exists(kept));
#endif
}

TEST_CASE("content updater: REPAIR and the first start never install a release older than the one installed; after a "
          "stolen key's release numbered too high, the root's next epoch is taken over it")
{
    MCHostedRelease release("never-older");
    const std::filesystem::path& game = release.Game.Path();
    const std::filesystem::path record = game / MCFileSystem::FromUtf8(MCInstalled::RecordPath);
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    const MCContentUpdater::MCSetup setup = release.Setup();
    MCFolderSource source(release.Host.Path());

    // The copy has release 3: the hosted release 2 is older.
    MCInstalled::MCRecord three = release.Installed;
    three.Release = 3;
    Write(record, MCInstalled::Text(three));
    const auto installed = MCContentUpdater::Install(setup, *disk, source, GoOn);
    REQUIRE(!installed.has_value());
    CHECK(installed.error().Reason.find("older") != std::string::npos);
    const auto repaired = MCContentUpdater::Repair(setup, *disk, source, GoOn);
    REQUIRE(!repaired.has_value());
    CHECK(repaired.error().Reason.find("older") != std::string::npos);
    CHECK(!release.Armed());
    CHECK_EQ(Read(record), MCInstalled::Text(three));
    const auto nothing = MCContentUpdater::Check(setup, *disk, source);
    REQUIRE(nothing.has_value());
    CHECK(!nothing->has_value());

    // A copy that took a stolen key's release.json and release, numbered too high to outbid: the epoch's files refused.
    constexpr uint64_t TooHigh = std::numeric_limits<uint64_t>::max() - 1;
    MCInstalled::MCRecord poisoned = release.Installed;
    poisoned.Release = TooHigh;
    Write(record, MCInstalled::Text(poisoned));
    const std::filesystem::path kept = release.User.Path() / MCFileSystem::FromUtf8(MCReleaseFile::KeptFile);
    Write(kept, MCReleaseFile::KeptText({.KeyListIssue = 1, .ReleaseIssue = TooHigh, .RolloutNumber = 7}));
    CHECK(!MCContentUpdater::Check(setup, *disk, source).has_value());

    // The root's key list of the next epoch: its release.json, issue 1, and its release 2 are taken over them.
    Write(release.Host.Path() / "keys.json", KeyList(release.Root, 2, {release.ReleaseKey.Public}, 2, 1));
    const auto offer = MCContentUpdater::Check(setup, *disk, source);
    REQUIRE(offer.has_value());
    REQUIRE(offer->has_value());
    CHECK_EQ((*offer)->Release.Number, uint64_t{2});
    CHECK_EQ((*offer)->Release.Epoch, uint64_t{1});
    REQUIRE((*offer)->Content != nullptr);
    PutInPlace(release, **offer);
    const auto now = MCInstalled::Read(game);
    REQUIRE(now.has_value());
    CHECK_EQ(now->Release, uint64_t{2});
    CHECK_EQ(now->Epoch, uint64_t{1});
    const auto keptNow = MCReleaseFile::ReadKept(Read(kept));
    REQUIRE(keptNow.has_value());
    CHECK_EQ(keptNow->Epoch, uint64_t{1});
    CHECK_EQ(keptNow->ReleaseIssue, uint64_t{1});
    const auto installedAgain = MCContentUpdater::Check(setup, *disk, source);
    REQUIRE(installedAgain.has_value());
    CHECK(!installedAgain->has_value());

    // The earlier epoch's key list served again is refused.
    Write(release.Host.Path() / "keys.json", KeyList(release.Root, 3, {release.ReleaseKey.Public}));
    const auto earlier = MCContentUpdater::Check(setup, *disk, source);
    REQUIRE(!earlier.has_value());
    CHECK(earlier.error().find("epoch") != std::string::npos);
}

TEST_CASE(
    "content updater: a Mac program release.json gives no archive signature for isn't offered; Windows' needs none")
{
    MCHostedRelease release("mac-unsigned");
    UpdateToRelease2(release);
    release.Publish(2, 2, NewerBuild, false);
    MCFolderSource source(release.Host.Path());
    const auto mac = MCContentUpdater::Check(release.Setup(), *MakeDisk(), source);
    REQUIRE(mac.has_value());
    CHECK(!mac->has_value());

    MCContentUpdater::MCSetup windows = release.Setup();
    windows.Platform = MCReleaseFile::WindowsPlatform;
    const auto program = MCContentUpdater::Check(windows, *MakeDisk(), source);
    REQUIRE(program.has_value());
    REQUIRE(program->has_value());
    CHECK((*program)->ProgramBuild == NewerBuild);
}

TEST_CASE("content updater: on Windows the first start leaves the setup's launcher and editor in MCX.EXE's and "
          "MCEditor.exe's places; on the Mac they're the release's")
{
    MCHostedRelease release("program-files");
    const std::filesystem::path& game = release.Game.Path();
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    const std::string zip = StoredZip({{"MCX.EXE", "the original game"}, {"MCEditor.exe", "the original editor"}});
    Write(release.Host.Path() / "program-2.zip", zip);
    release.List.Zips.push_back({"program-2.zip", zip.size(), MCSha256::Of(zip)});

    for (const std::string_view path : {"MCX.EXE", "MCEditor.exe"})
    {
        const std::string_view bytes = path == "MCX.EXE" ? "the original game" : "the original editor";
        release.List.Files.push_back({.Path = std::string(path),
                                      .Set = "game",
                                      .Size = bytes.size(),
                                      .Sha256 = MCSha256::Of(bytes),
                                      .Zip = "program-2.zip"});
    }

    release.ListText = MCContentList::Write(release.List);
    Write(release.Host.Path() / "lists" / (MCSha256::Hex(MCSha256::Of(release.ListText)) + ".json"), release.ListText);
    release.Publish(1, 2, RunningBuild);

    // A folder the setup prepared: the launcher and Redux's editor, and its HD answer.
    const auto installFor = [&](std::string_view platform)
    {
        std::filesystem::remove_all(game);
        Write(game / "MCX.EXE", "the launcher");
        Write(game / "MCEditor.exe", "Redux's editor");
        REQUIRE(MCContentUpdater::Choose(*disk, game, WithoutHd).has_value());
        MCContentUpdater::MCSetup setup = release.Setup();
        setup.Platform = platform;
        MCFolderSource source(release.Host.Path());
        REQUIRE(MCContentUpdater::Install(setup, *disk, source, GoOn).has_value());
        REQUIRE(MCContentSwap::Run(*disk, game).Outcome == MCContentSwap::MCOutcome::Swapped);
        CHECK_EQ(Read(game / "data" / "same.fit"), std::string("same in both"));
        const auto record = MCInstalled::Read(game);
        REQUIRE(record.has_value());
        return *record;
    };

    const MCInstalled::MCRecord windows = installFor(MCReleaseFile::WindowsPlatform);
    CHECK_EQ(Read(game / "MCX.EXE"), std::string("the launcher"));
    CHECK_EQ(Read(game / "MCEditor.exe"), std::string("Redux's editor"));
    CHECK(!std::filesystem::exists(game / "Redux backup" / "MCX.EXE"));
    CHECK(!windows.Files.contains("MCX.EXE"));
    CHECK(!windows.Files.contains("MCEDITOR.EXE"));

    const MCInstalled::MCRecord mac = installFor(MCReleaseFile::MacPlatform);
    CHECK_EQ(Read(game / "MCX.EXE"), std::string("the original game"));
    CHECK_EQ(Read(game / "MCEditor.exe"), std::string("the original editor"));
    CHECK_EQ(Read(game / "Redux backup" / "MCX.EXE"), std::string("the launcher"));
    CHECK(mac.Files.contains("MCX.EXE"));
}

namespace
{
    /// <summary>The Windows setup a release names, as hosted, and the arguments that run it silently.</summary>
    constexpr std::string_view ProgramsAddress = "https://example.test/programs";
    constexpr std::string_view SetupName = "MechCommander-Redux-Setup-600.exe";
    constexpr std::string_view SetupArguments = "/VERYSILENT /SUPPRESSMSGBOXES /NORESTART";
    constexpr std::string_view SetupBytes = "a stand-in for the setup";
    constexpr std::string_view Blocked = "Windows blocked the update (Smart App Control, error 4551)";

    /// <summary>release.json naming <paramref name="setup"/> as Windows' program for build 600 (its hash, unless given).</summary>
    void PublishSetup(const MCHostedRelease& release, std::string_view setup,
                      std::optional<MCSha256::MCDigest> hash = std::nullopt)
    {
        Write(release.Host.Path() / "programs" / SetupName, setup);
        MCReleaseFile::MCRelease entry{.Number = 2,
                                       .Version = std::string(ReleaseVersion),
                                       .Notes = std::string(ReleaseNotes),
                                       .List = MCSha256::Of(release.ListText),
                                       .ListSize = release.ListText.size()};
        entry.Programs["windows"] = {.Build = NewerBuild,
                                     .Size = setup.size(),
                                     .Sha256 = hash.value_or(MCSha256::Of(setup)),
                                     .Url = std::format("{}/{}", ProgramsAddress, SetupName),
                                     .Silent = std::string(SetupArguments)};
        const MCReleaseFile::MCReleases releases{.Format = 1, .Issue = 1, .Current = entry};
        Write(release.Host.Path() / "release.json",
              release.ReleaseKey.Envelope(MCSignedFile::ReleaseType, MCReleaseFile::ReleasesPayload(releases)));
    }

    /// <summary>What the stand-in for Windows was asked: the setups judged and started, the quits.</summary>
    struct MCSetupLog
    {
        std::vector<std::filesystem::path> Judged;
        std::vector<std::tuple<std::filesystem::path, std::string, bool>> Started;
        int32_t Quits = 0;
        /// <summary>Why it won't run a setup (empty: it runs it).</summary>
        std::string Refusal;
        /// <summary>Whether the setup installed the copy (its uninstall entry names the folder), and the folders asked.</summary>
        bool SetupOwns = true;
        std::vector<std::filesystem::path> OwnsAsked;
    };

    /// <summary>The arguments the setup runs with for the copy: release.json's, and the copy's folder.</summary>
    std::string ArgumentsFor(const std::filesystem::path& game)
    {
        return std::format("{} /DIR=\"{}\"", SetupArguments, MCFileSystem::ToUtf8(MCSetupBackend::NamedFolder(game)));
    }

    /// <summary>The stand-in's answer whether the setup installed a copy: <see cref="MCSetupLog::SetupOwns"/>.</summary>
    MCProgramSwap::MCSetupOwns OwnsFrom(const std::shared_ptr<MCSetupLog>& log)
    {
        return [log](const std::filesystem::path& folder)
        {
            log->OwnsAsked.push_back(folder);
            return log->SetupOwns;
        };
    }

    MCSetupBackend::MCPlatform FakeWindows(const std::shared_ptr<MCSetupLog>& log)
    {
        return {.Runnable =
                    [log](const std::filesystem::path& setup)
                {
                    log->Judged.push_back(setup);
                    return log->Refusal;
                },
                .Start =
                    [log](const std::filesystem::path& setup, std::string_view arguments, bool restart)
                {
                    log->Started.emplace_back(setup, std::string(arguments), restart);
                    return std::string();
                },
                .Quit = [log] { log->Quits++; },
                .SetupOwns = OwnsFrom(log)};
    }

    /// <summary>The updater on Windows for the test's length: the content's, and the setup's backend.</summary>
    class MCSetupScope
    {
    public:
        explicit MCSetupScope(const MCHostedRelease& release)
        {
            MCSetupBackend::MCSourceFor programs = [host = release.Host.Path()](std::string_view folder)
                -> std::expected<std::unique_ptr<MCContentStage::MCSource>, std::string>
            {
                if (folder != ProgramsAddress)
                {
                    return std::unexpected(std::format("{} isn't hosted", folder));
                }

                return std::make_unique<MCFolderSource>(host / "programs");
            };

            MCContentUpdater::MCSetup setup = release.Setup();
            setup.Platform = "windows";
            setup.SetupOwns = OwnsFrom(Log);
            MCUpdater::SetBackend(
                MCSetupBackend::Make(release.Game.Path(), std::string(RunningShown), programs, FakeWindows(Log)));
            MCUpdater::SetContent(setup,
                                  [host = release.Host.Path()] { return std::make_unique<MCFolderSource>(host); });
        }

        ~MCSetupScope()
        {
            MCUpdater::ClearContent();
            MCUpdater::SetBackend(nullptr);
        }

        MCSetupScope(const MCSetupScope&) = delete;
        MCSetupScope& operator=(const MCSetupScope&) = delete;

        std::shared_ptr<MCSetupLog> Log = std::make_shared<MCSetupLog>();
    };

    std::filesystem::path Downloaded(const MCHostedRelease& release)
    {
        return release.Game.Path() / "Redux update" / "program" / "setup-600.exe";
    }

    std::filesystem::path ArmedRecord(const MCHostedRelease& release)
    {
        return release.Game.Path() / "Redux update" / "program" / "armed.json";
    }

    /// <summary>The update found, then INSTALL: on to READY, or a failure.</summary>
    void InstallUntilDone()
    {
        MCUpdater::CheckAtStart();
        REQUIRE(FramesUntil([] { return Stage() == MCStage::Found; }));
        MCUpdater::Answer(MCAnswer::Install);
        REQUIRE(FramesUntil([] { return Stage() == MCStage::Ready || Stage() == MCStage::Failed; }));
    }
}

TEST_CASE("updater on Windows: the setup release.json names is downloaded, checked and armed with the content; RESTART "
          "runs it as the game ends, asking it to start the game again")
{
    MCHostedRelease release("setup-backend");
    PublishSetup(release, SetupBytes);
    MCSetupScope scope(release);
    MCUpdater::CheckAtStart();
    REQUIRE(FramesUntil([] { return Stage() == MCStage::Found; }));
    CHECK_EQ(MCUpdater::Status().Version, std::string("0.2.2 (600)"));
    CHECK_EQ(MCUpdater::Status().Expected, release.ContentBytes() + SetupBytes.size());

    MCUpdater::Answer(MCAnswer::Install);
    REQUIRE(FramesUntil([] { return Stage() == MCStage::Ready || Stage() == MCStage::Failed; }));
    REQUIRE(Stage() == MCStage::Ready);
    CHECK(release.Armed());
    CHECK_EQ(Read(Downloaded(release)), std::string(SetupBytes));
    CHECK(std::filesystem::exists(ArmedRecord(release)));
    CHECK(scope.Log->Judged == std::vector{Downloaded(release)});

    // RESTART: the game quits, and the setup starts as it ends.
    MCUpdater::Answer(MCAnswer::Install);
    CHECK(Stage() == MCStage::Installing);
    CHECK_EQ(scope.Log->Quits, 1);
    CHECK(scope.Log->Started.empty());
    MCUpdater::Quit();
    REQUIRE_EQ(scope.Log->Started.size(), size_t{1});
    CHECK(std::get<0>(scope.Log->Started.front()) == Downloaded(release));
    CHECK_EQ(std::get<1>(scope.Log->Started.front()), ArgumentsFor(release.Game.Path()));
    CHECK(std::get<2>(scope.Log->Started.front()));
    CHECK(!std::filesystem::exists(ArmedRecord(release)));
}

TEST_CASE("updater on Windows: a setup that isn't release.json's, or that Windows won't run, fails the update, saying "
          "why; nothing is armed")
{
    {
        MCHostedRelease release("setup-not-named");
        PublishSetup(release, SetupBytes, MCSha256::Of("another setup"));
        MCSetupScope scope(release);
        InstallUntilDone();
        CHECK(Stage() == MCStage::Failed);
        CHECK(MCUpdater::Status().Error.find("isn't the one release.json names") != std::string::npos);
        CHECK(!release.Armed());
        CHECK(!std::filesystem::exists(Downloaded(release)));
        CHECK(scope.Log->Judged.empty());
        MCUpdater::Quit();
        CHECK(scope.Log->Started.empty());
    }

    MCHostedRelease release("setup-blocked");
    PublishSetup(release, SetupBytes);
    MCSetupScope scope(release);
    scope.Log->Refusal = Blocked;
    InstallUntilDone();
    CHECK(Stage() == MCStage::Failed);
    CHECK_EQ(MCUpdater::Status().Error, std::string(Blocked));
    CHECK(!release.Armed());
    CHECK(!std::filesystem::exists(ArmedRecord(release)));
    MCUpdater::Quit();
    CHECK(scope.Log->Started.empty());
}

TEST_CASE("updater on Windows: quitting with the update ready runs the setup; one armed and never run (the game ended "
          "first) runs at the next start, once, when no other copy runs; once in, its files go")
{
    MCHostedRelease release("setup-quit");
    PublishSetup(release, SetupBytes);

    {
        MCSetupScope scope(release);
        InstallUntilDone();
        REQUIRE(Stage() == MCStage::Ready);
        MCUpdater::Quit();
        REQUIRE_EQ(scope.Log->Started.size(), size_t{1});
        CHECK(!std::get<2>(scope.Log->Started.front()));
    }

    // Armed, and the game ended before it quit: the next start runs it, asking for the game again; a start after that
    // doesn't (it ran once).
    std::filesystem::remove_all(release.Game.Path() / "Redux update");
    Write(release.Game.Path() / "Redux update" / "installed.json", MCInstalled::Text(release.Installed));

    {
        MCSetupScope scope(release);
        InstallUntilDone();
        REQUIRE(Stage() == MCStage::Ready);
    }

    REQUIRE(std::filesystem::exists(ArmedRecord(release)));
    const auto log = std::make_shared<MCSetupLog>();

    // Another copy running (at its own READY, or playing on): the setup waits for it to quit.
    {
        const std::unique_ptr<MCUpdateLock> running = MCUpdateLock::Open(release.Game.Path(), MCUpdateLock::GameLock);
        REQUIRE(running != nullptr);
        REQUIRE(running->TryShared());
        CHECK(!MCSetupBackend::RunLeftOver(release.Game.Path(), RunningBuild, FakeWindows(log)));
        CHECK(log->Started.empty());
        CHECK(std::filesystem::exists(ArmedRecord(release)));
    }

    // Alone, it runs, the game's lock held exclusive until the setup has started: no copy plays meanwhile.
    MCSetupBackend::MCPlatform probing = FakeWindows(log);
    bool heldWhileStarting = false;
    probing.Start = [start = probing.Start, &heldWhileStarting, &release](const std::filesystem::path& setup,
                                                                          std::string_view arguments, bool restart)
    {
        const std::unique_ptr<MCUpdateLock> other = MCUpdateLock::Open(release.Game.Path(), MCUpdateLock::GameLock);
        heldWhileStarting = other != nullptr && !other->TryShared();
        return start(setup, arguments, restart);
    };

    CHECK(MCSetupBackend::RunLeftOver(release.Game.Path(), RunningBuild, probing));
    CHECK(heldWhileStarting);
    REQUIRE_EQ(log->Started.size(), size_t{1});
    CHECK(std::get<0>(log->Started.front()) == Downloaded(release));
    CHECK_EQ(std::get<1>(log->Started.front()), ArgumentsFor(release.Game.Path()));
    CHECK(std::get<2>(log->Started.front()));
    CHECK(!MCSetupBackend::RunLeftOver(release.Game.Path(), RunningBuild, FakeWindows(log)));
    CHECK_EQ(log->Started.size(), size_t{1});
    CHECK(std::filesystem::exists(Downloaded(release)));

    // The new build's start: the setup's folder goes.
    CHECK(!MCSetupBackend::RunLeftOver(release.Game.Path(), NewerBuild, FakeWindows(log)));
    CHECK(!std::filesystem::exists(release.Game.Path() / "Redux update" / "program"));
}

namespace
{
    /// <summary>The Windows program's files, each build's bytes; the README the same in both.</summary>
    constexpr std::array<std::pair<std::string_view, std::string_view>, 3> OldProgram{
        {{"MCRedux.exe", "the game, build 500"}, {"SDL3.dll", "SDL, build 500"}, {"README.txt", "the README"}}};
    constexpr std::array<std::pair<std::string_view, std::string_view>, 3> NewProgram{
        {{"MCRedux.exe", "the game, build 600"}, {"SDL3.dll", "SDL, build 600"}, {"README.txt", "the README"}}};
    constexpr std::string_view ProgramZipName = "MechCommander-Redux-600-windows-program.zip";

    /// <summary>
    /// release.json naming the setup and, at setup level <paramref name="level"/>, the program's files and their zip;
    /// the copy's setup at <paramref name="copyLevel"/>, its program build 500's.
    /// </summary>
    void PublishProgram(const MCHostedRelease& release, uint64_t level, uint64_t copyLevel,
                        std::optional<MCReleaseFile::MCRequired> required = std::nullopt)
    {
        PublishSetup(release, SetupBytes);
        std::vector<std::pair<std::string, std::string>> entries;
        MCReleaseFile::MCProgram program;

        for (const auto& [name, bytes] : NewProgram)
        {
            entries.emplace_back(name, bytes);
            program.Files.push_back({.Name = std::string(name), .Size = bytes.size(), .Sha256 = MCSha256::Of(bytes)});
        }

        const std::string zip = StoredZip(entries);
        Write(release.Host.Path() / "programs" / ProgramZipName, zip);
        MCReleaseFile::MCRelease entry{.Number = 2,
                                       .Version = std::string(ReleaseVersion),
                                       .Notes = std::string(ReleaseNotes),
                                       .List = MCSha256::Of(release.ListText),
                                       .ListSize = release.ListText.size()};
        program.Build = NewerBuild;
        program.Size = SetupBytes.size();
        program.Sha256 = MCSha256::Of(SetupBytes);
        program.Url = std::format("{}/{}", ProgramsAddress, SetupName);
        program.Silent = std::string(SetupArguments);
        program.Zip = MCReleaseFile::MCHostedFile{.Url = std::format("{}/{}", ProgramsAddress, ProgramZipName),
                                                  .Size = zip.size(),
                                                  .Sha256 = MCSha256::Of(zip)};
        program.SetupLevel = level;
        entry.Programs["windows"] = program;
        const MCReleaseFile::MCReleases releases{
            .Format = 1, .Issue = 1, .Current = entry, .Required = std::move(required)};
        Write(release.Host.Path() / "release.json",
              release.ReleaseKey.Envelope(MCSignedFile::ReleaseType, MCReleaseFile::ReleasesPayload(releases)));

        for (const auto& [name, bytes] : OldProgram)
        {
            Write(release.Game.Path() / name, bytes);
        }

        Write(release.Game.Path() / MCFileSystem::FromUtf8(MCProgramSwap::SetupFile),
              std::format(R"({{"level": {}}})", copyLevel));
    }

    /// <summary>Whether the copy's program is <paramref name="program"/>'s files.</summary>
    template <typename T> bool ProgramIs(const MCHostedRelease& release, const T& program)
    {
        return std::ranges::all_of(program, [&](const auto& file)
                                   { return Read(release.Game.Path() / file.first) == file.second; });
    }

    std::filesystem::path StagedProgram(const MCHostedRelease& release, std::string_view name)
    {
        return release.Game.Path() / MCFileSystem::FromUtf8(MCProgramSwap::StagedFolder) / "600" /
               MCFileSystem::FromUtf8(name);
    }

    /// <summary>For the test's length, what the game starts ends with it (a lobby's job).</summary>
    struct MCInAJob
    {
        MCInAJob() { MCUpdater::SetCanStartAgain(false); }
        ~MCInAJob() { MCUpdater::SetCanStartAgain(true); }
        MCInAJob(const MCInAJob&) = delete;
        MCInAJob& operator=(const MCInAJob&) = delete;
    };
}

TEST_CASE("updater on Windows: a release at the copy's setup level fetches the program's zip and swaps its files in "
          "before the content is armed; the next start plays it, RESTART starting the game itself, no setup run")
{
    MCHostedRelease release("swap-backend");
    PublishProgram(release, 1, 1);
    MCSetupScope scope(release);
    const auto quits = std::make_shared<int32_t>(0);
    MCUpdater::SetQuit([quits] { ++*quits; });
    MCUpdater::CheckAtStart();
    REQUIRE(FramesUntil([] { return Stage() == MCStage::Found; }));
    CHECK_EQ(MCUpdater::Status().Expected,
             release.ContentBytes() + std::filesystem::file_size(release.Host.Path() / "programs" / ProgramZipName));

    MCUpdater::Answer(MCAnswer::Install);
    REQUIRE(FramesUntil([] { return Stage() == MCStage::Ready || Stage() == MCStage::Failed; }));
    REQUIRE_EQ(MCUpdater::Status().Error, std::string());
    REQUIRE(Stage() == MCStage::Ready);
    CHECK(MCUpdater::Status().GoesIn == MCUpdater::MCGoesIn::NextStart);
    CHECK(release.Armed());
    CHECK(ProgramIs(release, NewProgram));
    CHECK(!std::filesystem::exists(Downloaded(release)));
    CHECK(scope.Log->Judged == std::vector{StagedProgram(release, "MCRedux.exe")});

    // RESTART: the game quits and starts itself again; no setup runs as it ends.
    MCUpdater::Answer(MCAnswer::Install);
    CHECK_EQ(*quits, 1);
    CHECK(MCUpdater::RestartWanted());
    MCUpdater::Quit();
    CHECK(scope.Log->Started.empty());
    CHECK_EQ(scope.Log->Quits, 0);
    MCUpdater::SetQuit(nullptr);
}

TEST_CASE(
    "updater on Windows: below the lowest release a copy may stay on, the program's zip downloads and swaps in by "
    "itself, the content left as it was; the next start plays the new program")
{
    MCHostedRelease release("forced-swap");
    PublishProgram(release, 1, 1, MCReleaseFile::MCRequired{.Release = 2, .Builds = {{"windows", NewerBuild}}});
    MCSetupScope scope(release);
    MCUpdater::CheckAtStart();
    REQUIRE(FramesUntil([] { return Stage() == MCStage::Ready || Stage() == MCStage::Failed; }));
    REQUIRE_EQ(MCUpdater::Status().Error, std::string());
    CHECK(MCUpdater::Status().GoesIn == MCUpdater::MCGoesIn::NextStart);
    CHECK(ProgramIs(release, NewProgram));
    CHECK(!release.Armed());
    CHECK(!MCInstalled::ReadDue(*MakeDisk(), release.Game.Path()).has_value());
    CHECK(scope.Log->Started.empty());
    MCUpdater::Quit();
    CHECK(scope.Log->Started.empty());
}

TEST_CASE("updater on Windows: Windows refusing the new program fails the update before anything changes; the content "
          "isn't armed")
{
    MCHostedRelease release("swap-refused");
    PublishProgram(release, 1, 1);
    MCSetupScope scope(release);
    scope.Log->Refusal = Blocked;
    InstallUntilDone();
    CHECK(Stage() == MCStage::Failed);
    CHECK_EQ(MCUpdater::Status().Error, std::string(Blocked));
    CHECK(!release.Armed());
    CHECK(ProgramIs(release, OldProgram));
    MCUpdater::Quit();
    CHECK(scope.Log->Started.empty());
}

TEST_CASE("updater on Windows: a release whose setup level is above the copy's runs its setup; in a job that ends what "
          "the game starts, it waits armed, with no RESTART, for a start that can run it")
{
    MCHostedRelease release("setup-level");
    PublishProgram(release, 2, 1);
    MCInAJob job;

    {
        MCSetupScope scope(release);
        InstallUntilDone();
        REQUIRE_EQ(MCUpdater::Status().Error, std::string());
        REQUIRE(Stage() == MCStage::Ready);
        CHECK(MCUpdater::Status().GoesIn == MCUpdater::MCGoesIn::PlayersStart);
        CHECK_EQ(Read(Downloaded(release)), std::string(SetupBytes));
        CHECK(ProgramIs(release, OldProgram));

        // RESTART isn't taken, and quitting starts nothing: the setup would end with the game.
        MCUpdater::Answer(MCAnswer::Install);
        CHECK(Stage() == MCStage::Ready);
        CHECK_EQ(scope.Log->Quits, 0);
        MCUpdater::Quit();
        CHECK(scope.Log->Started.empty());
    }

    REQUIRE(std::filesystem::exists(ArmedRecord(release)));
    const auto log = std::make_shared<MCSetupLog>();
    CHECK(!MCSetupBackend::RunLeftOver(release.Game.Path(), RunningBuild, FakeWindows(log), false));
    CHECK(log->Started.empty());
    CHECK(std::filesystem::exists(ArmedRecord(release)));

    // A start the player makes runs it.
    CHECK(MCSetupBackend::RunLeftOver(release.Game.Path(), RunningBuild, FakeWindows(log), true));
    REQUIRE_EQ(log->Started.size(), size_t{1});
    CHECK(std::get<0>(log->Started.front()) == Downloaded(release));
}

TEST_CASE("updater on Windows: the setup is told the copy's folder in full, with no separator at its end")
{
    // A folder in full on this system ("C:\..." on Windows, "/..." on the Mac).
    const std::filesystem::path full = std::filesystem::temp_directory_path().lexically_normal();
    const std::filesystem::path redux = full / "games" / "redux";
    CHECK(MCSetupBackend::NamedFolder("games/redux") == std::filesystem::current_path() / "games" / "redux");
    CHECK(MCSetupBackend::NamedFolder(redux / "") == redux);
    CHECK(MCSetupBackend::NamedFolder(full / "games" / "." / "old" / ".." / "redux") == redux);
    CHECK(MCSetupBackend::NamedFolder(full.root_path()) == full.root_path());
}

TEST_CASE("updater on Windows: a copy the setup didn't install (a player's own, with no record or an install's) takes "
          "the program's files in place at any setup level; no setup is fetched or run, so none installs elsewhere")
{
    // With an install's record at a lower level (a folder copied from an install), and with none (copied by hand).
    for (const bool record : {true, false})
    {
        MCHostedRelease release(record ? "own-copy-record" : "own-copy-bare");
        PublishProgram(release, 2, 1);

        if (!record)
        {
            std::filesystem::remove(release.Game.Path() / MCFileSystem::FromUtf8(MCProgramSwap::SetupFile));
        }

        MCSetupScope scope(release);
        scope.Log->SetupOwns = false;
        MCUpdater::CheckAtStart();
        REQUIRE(FramesUntil([] { return Stage() == MCStage::Found; }));
        CHECK_EQ(MCUpdater::Status().Expected,
                 release.ContentBytes() +
                     std::filesystem::file_size(release.Host.Path() / "programs" / ProgramZipName));
        CHECK(std::ranges::all_of(scope.Log->OwnsAsked,
                                  [&](const std::filesystem::path& folder) { return folder == release.Game.Path(); }));
        CHECK(!scope.Log->OwnsAsked.empty());

        MCUpdater::Answer(MCAnswer::Install);
        REQUIRE(FramesUntil([] { return Stage() == MCStage::Ready || Stage() == MCStage::Failed; }));
        REQUIRE_EQ(MCUpdater::Status().Error, std::string());
        REQUIRE(Stage() == MCStage::Ready);
        CHECK(MCUpdater::Status().GoesIn == MCUpdater::MCGoesIn::NextStart);
        CHECK(release.Armed());
        CHECK(ProgramIs(release, NewProgram));
        CHECK(!std::filesystem::exists(Downloaded(release)));
        CHECK(!std::filesystem::exists(ArmedRecord(release)));
        MCUpdater::Quit();
        CHECK(scope.Log->Started.empty());
    }
}

TEST_CASE("update place: every path an update installs, stages, downloads and sets aside is held to Windows' limit; "
          "a folder no client syncs passes")
{
    MCHostedRelease release("place");
    const std::filesystem::path& game = release.Game.Path();
    const MCContentPlan::MCPlan plan = release.Plan();
    CHECK(MCUpdatePlace::FitPaths(game, plan, MCUpdatePlace::WindowsFileLimit, MCUpdatePlace::WindowsFolderLimit));

    // The patch's download is the longest: a limit just under it refuses the plan, naming it.
    const std::string patch = MCFileSystem::ToUtf8(std::filesystem::absolute(game) / "Redux update" / "download" /
                                                   "patches" / "terrain-1-2.hdiff");
    const auto under = MCUpdatePlace::FitPaths(game, plan, patch.size() - 1, patch.size());
    REQUIRE(!under.has_value());
    CHECK(under.error().find("terrain-1-2.hdiff's path is too long for Windows") != std::string::npos);
    CHECK(MCUpdatePlace::FitPaths(game, plan, patch.size(), patch.size()));
    CHECK(!MCSyncedBy(game).has_value());
}

TEST_CASE("content removal: the uninstaller's removal takes what updates placed, leaves what a copy taken over had in "
          "place, its backup and the player's own, and waits for running copies")
{
    MCHostedRelease release("removal");
    const std::filesystem::path& game = release.Game.Path();
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();

    // The player's copy, taken over: one file as the release has it, one the player modded (replaced, and kept in the
    // backup), one they added.
    std::filesystem::remove_all(game);
    Write(game / "data" / "same.fit", "same in both");
    Write(game / "data" / "changed.fit", "the player's mod");
    Write(game / "data" / "mine.fit", "the player's own");
    REQUIRE(MCContentUpdater::Choose(*disk, game, WithoutHd).has_value());
    MCFolderSource source(release.Host.Path());
    REQUIRE(MCContentUpdater::Install(release.Setup(), *disk, source, GoOn).has_value());
    REQUIRE(MCContentSwap::Run(*disk, game).Outcome == MCContentSwap::MCOutcome::Swapped);
    REQUIRE(std::filesystem::exists(game / "data" / "missions" / "new.fit"));
    const auto record = MCInstalled::Read(game);
    REQUIRE(record.has_value());
    CHECK(!record->Files.at("DATA/SAME.FIT").Placed);
    CHECK(record->Files.at("DATA/MISSIONS/NEW.FIT").Placed);
    CHECK(record->Files.at("DATA/CHANGED.FIT").Placed);

    // A copy of the game running: removal waits for it, then gives up, removing nothing, and says a copy runs.
    {
        const std::unique_ptr<MCUpdateLock> running = MCUpdateLock::Open(game, MCUpdateLock::GameLock);
        REQUIRE(running != nullptr);
        REQUIRE(running->TryShared());
        const auto held = MCContentRemoval::Remove(*disk, game, std::chrono::milliseconds(200));
        REQUIRE(!held.has_value());
        CHECK(held.error().Reason.find("running") != std::string::npos);
        CHECK(held.error().CopyRunning);
        CHECK(std::filesystem::exists(game / "data" / "missions" / "new.fit"));
    }

    // One swapping or removing (the lock held exclusive) is never removed from under, even when asked.
    {
        const std::unique_ptr<MCUpdateLock> swapping = MCUpdateLock::Open(game, MCUpdateLock::GameLock);
        REQUIRE(swapping != nullptr);
        REQUIRE(swapping->TryExclusive());
        const auto held = MCContentRemoval::Remove(*disk, game, std::chrono::milliseconds(200),
                                                   MCContentRemoval::MCRunningCopies::RemoveAnyway);
        REQUIRE(!held.has_value());
        CHECK(held.error().Reason.find("update") != std::string::npos);
        CHECK(!held.error().CopyRunning);
        CHECK(std::filesystem::exists(game / "data" / "missions" / "new.fit"));
    }

    // Asked to remove anyway (under Wine, a copy left running out of sight in another prefix), it goes from under one
    // only running, with no wait. Windows keeps a folder whose file another copy holds open, so there it has let go.
    std::unique_ptr<MCUpdateLock> running = MCUpdateLock::Open(game, MCUpdateLock::GameLock);
    REQUIRE(running != nullptr);
    REQUIRE(running->TryShared());
#ifdef _WIN32
    running.reset();
#endif
    const auto before = std::chrono::steady_clock::now();
    const auto removed =
        MCContentRemoval::Remove(*disk, game, std::chrono::minutes(1), MCContentRemoval::MCRunningCopies::RemoveAnyway);
    CHECK(std::chrono::steady_clock::now() - before < std::chrono::seconds(30));
    running.reset();
    REQUIRE(removed.has_value());
    CHECK_EQ(removed->Removed, size_t{2});
    CHECK_EQ(removed->Kept, size_t{1});
    CHECK_EQ(Read(game / "data" / "same.fit"), std::string("same in both"));
    CHECK(!std::filesystem::exists(game / "data" / "changed.fit"));
    CHECK_EQ(Read(game / "Redux backup" / "data" / "changed.fit"), std::string("the player's mod"));
    CHECK_EQ(Read(game / "data" / "mine.fit"), std::string("the player's own"));
    CHECK(!std::filesystem::exists(game / "data" / "missions"));
    CHECK(!std::filesystem::exists(game / "Redux update"));

    // Nothing left to remove: a second run does nothing.
    const auto again = MCContentRemoval::Remove(*disk, game);
    REQUIRE(again.has_value());
    CHECK_EQ(again->Removed, size_t{0});

    // Downloaded into an empty folder, every file goes, with the folders, and a file the player changed stays.
    std::filesystem::remove_all(game);
    REQUIRE(MCContentUpdater::Choose(*disk, game, WithHd).has_value());
    REQUIRE(MCContentUpdater::Install(release.Setup(), *disk, source, GoOn).has_value());
    REQUIRE(MCContentSwap::Run(*disk, game).Outcome == MCContentSwap::MCOutcome::Swapped);
    Write(game / "data" / "same.fit", "changed by the player");
    const auto downloaded = MCContentRemoval::Remove(*disk, game);
    REQUIRE(downloaded.has_value());
    CHECK_EQ(downloaded->Removed, size_t{3});
    CHECK_EQ(downloaded->Kept, size_t{1});
    CHECK(!std::filesystem::exists(game / "HD"));
    CHECK(!std::filesystem::exists(game / "data" / "missions"));
    CHECK_EQ(Read(game / "data" / "same.fit"), std::string("changed by the player"));
}

TEST_CASE("updater: the HD pack's state is told from the record the start read, which isn't read again")
{
    MCHostedRelease release("updater-record");
    constexpr uint64_t HdBytes = 12345;
    MCInstalled::MCRecord record = release.Installed;
    record.SetBytes[std::string(MCContentList::HdSet)] = HdBytes;
    MCUpdater::SetContent(
        release.Setup(), [host = release.Host.Path()] { return std::make_unique<MCFolderSource>(host); }, record);
    CHECK(MCUpdater::HdPack().Installed);
    CHECK_EQ(MCUpdater::HdPack().Bytes, HdBytes);
    MCUpdater::ClearContent();
}

TEST_CASE("updater: HD OPTIONS' choice takes HD out at the next start, and a later start gets it back as chosen")
{
    MCHostedRelease release("updater-hd");
    const std::filesystem::path& game = release.Game.Path();
    UpdateToRelease2(release);

    {
        MCUpdaterScope scope(release, false);
        CHECK(MCUpdater::HdPack().Managed);
        CHECK(MCUpdater::HdPack().Installed);
        CHECK(MCUpdater::HdPack().Chosen);
        CHECK_EQ(MCUpdater::HdPack().Bytes, uint64_t{Terrain().size()});
        MCUpdater::CheckAtStart();
        CHECK(MCUpdater::HdPack().Hold == MCUpdater::MCHdHold::Looking);
        REQUIRE(FramesUntilIdle());
        CHECK(Stage() == MCStage::None);
        CHECK(MCUpdater::HdPack().Hold == MCUpdater::MCHdHold::None);
        CHECK(MCUpdater::HdPack().Stage == MCStage::None);

        MCUpdater::ChooseHd(false);
        CHECK(!MCUpdater::HdPack().Chosen);
        REQUIRE(FramesUntil([] { return MCUpdater::HdPack().Stage != MCStage::Downloading; }));
        CHECK(MCUpdater::HdPack().Stage == MCStage::Ready);
        CHECK(MCUpdater::HdPack().Hold == MCUpdater::MCHdHold::NextStart);
        CHECK(release.Armed());
        CHECK(StagingFree(game));

        // The UPDATE button stays as it was: this is no update.
        CHECK(Stage() == MCStage::None);
        CHECK(!MCUpdater::Waiting());

        // Chosen again this run: kept, for a later start.
        MCUpdater::ChooseHd(true);
        CHECK(MCUpdater::HdPack().Chosen);
        CHECK(!MCUpdater::Working());
        CHECK(MCContentUpdater::Chosen(*MakeDisk(), game) == WithHd);
    }

    // The next start: the swap takes HD out; the start's check finds no update, and HD comes back as chosen.
    REQUIRE(MCContentSwap::Run(*MakeDisk(), game).Outcome == MCContentSwap::MCOutcome::Swapped);
    CHECK(!std::filesystem::exists(game / "HD"));

    {
        MCUpdaterScope scope(release, false);
        CHECK(!MCUpdater::HdPack().Installed);
        CHECK(MCUpdater::HdPack().Chosen);
        MCUpdater::CheckAtStart();
        REQUIRE(FramesUntil([] { return MCUpdater::HdPack().Stage == MCStage::Ready; }));
        CHECK(MCUpdater::HdPack().Expected > 0);
        CHECK_EQ(MCUpdater::HdPack().Received, MCUpdater::HdPack().Expected);
    }

    REQUIRE(MCContentSwap::Run(*MakeDisk(), game).Outcome == MCContentSwap::MCOutcome::Swapped);
    CHECK(Read(game / "HD" / "terrain.hda") == Terrain());
    CHECK(InstalledSets(release) == WithHd);
}

TEST_CASE("updater: HD gotten while another copy runs: RESTART leaves it for a later start, and HD OPTIONS says why")
{
    MCHostedRelease release("updater-hd-held");
    const std::filesystem::path& game = release.Game.Path();
    UpdateToRelease2(release);
    ChangeSets(release, WithoutHd);

    {
        MCUpdaterScope scope(release, false);
        MCUpdater::ChooseHd(true);
        REQUIRE(FramesUntil([] { return MCUpdater::HdPack().Stage == MCStage::Ready; }));
        CHECK(release.Armed());
    }

    // RESTART, another copy still running (one left out of sight in another Wine prefix, say): the start can't put HD
    // in, and leaves it for a later one.
    const std::unique_ptr<MCUpdateLock> other = MCUpdateLock::Open(game, MCUpdateLock::GameLock);
    REQUIRE(other != nullptr);
    REQUIRE(other->TryShared());
    const std::unique_ptr<MCUpdateLock> started = MCUpdateLock::Open(game, MCUpdateLock::GameLock);
    REQUIRE(started != nullptr);
    const MCContentSwap::MCResult held =
        MCContentSwap::RunAtStart(*MakeDisk(), game, *started, RunningBuild, std::chrono::steady_clock::now());
    CHECK(held.Outcome == MCContentSwap::MCOutcome::PutBack);
    CHECK(held.CopyRunning);

    // The started copy's updater shows the change waiting, ready, and why; it downloads nothing again (which failed:
    // "an update waits for the game's next start").
    MCUpdater::NoteCopyRunningAtStart();

    {
        MCUpdaterScope scope(release, false);
        MCUpdater::CheckAtStart();
        REQUIRE(FramesUntilIdle());
        CHECK(MCUpdater::HdPack().Stage == MCStage::Ready);
        CHECK(MCUpdater::HdPack().Hold == MCUpdater::MCHdHold::NextStart);
        CHECK(MCUpdater::HdPack().CopyRunning);
        CHECK(MCUpdater::HdPack().Error.empty());
        CHECK(release.Armed());
    }

    // That copy closed, the next start puts HD in, and nothing is said of a copy running.
    started->Release();
    other->Release();
    CHECK(MCContentSwap::RunAtStart(*MakeDisk(), game, *started, RunningBuild).Outcome ==
          MCContentSwap::MCOutcome::Swapped);
    CHECK(Read(game / "HD" / "terrain.hda") == Terrain());

    {
        MCUpdaterScope scope(release, false);
        CHECK(MCUpdater::HdPack().Installed);
        CHECK(!MCUpdater::HdPack().CopyRunning);
        MCUpdater::CheckAtStart();
        REQUIRE(FramesUntilIdle());
        CHECK(MCUpdater::HdPack().Stage == MCStage::None);
    }
}

TEST_CASE("updater: HD's choice changed while it downloads stops the download for the new choice; back to what's "
          "installed, what it staged and downloaded goes")
{
    MCHostedRelease release("updater-hd-stop");
    const std::filesystem::path& game = release.Game.Path();
    UpdateToRelease2(release);
    ChangeSets(release, WithoutHd);
    const auto gate = std::make_shared<MCGate>();
    MCUpdaterScope scope(release, false,
                         [host = release.Host.Path(), gate] { return std::make_unique<MCHeldSource>(host, gate); });
    CHECK(!MCUpdater::HdPack().Installed);
    CHECK(!MCUpdater::HdPack().Chosen);

    MCUpdater::ChooseHd(true);
    REQUIRE(FramesUntil([&] { return gate->Reached.load(); }));
    CHECK(MCUpdater::HdPack().Stage == MCStage::Downloading);
    CHECK(MCUpdater::HdPack().Hold == MCUpdater::MCHdHold::None);

    // What it has staged and downloaded so far.
    const std::filesystem::path staged = game / "Redux update" / "staged";
    const std::filesystem::path download = game / "Redux update" / "download";
    Write(staged / "HD" / "terrain.hda", "half the terrain");
    Write(download / "hd-2.zip", "half the zip");

    MCUpdater::ChooseHd(false);
    CHECK(MCUpdater::HdPack().Stopping);
    REQUIRE(FramesUntilIdle());
    CHECK(MCUpdater::HdPack().Stage == MCStage::None);
    CHECK(!MCUpdater::HdPack().Stopping);
    CHECK(!MCUpdater::HdPack().Chosen);
    CHECK(!release.Armed());
    CHECK(StagingFree(game));
    CHECK(MCContentUpdater::Chosen(*MakeDisk(), game) == WithoutHd);
    CHECK(!std::filesystem::exists(staged));
    CHECK(!std::filesystem::exists(download));
}

TEST_CASE("updater: STOP while the HD art's size changes keeps the pack at the size it has, nothing planned and what "
          "it downloaded gone; STOP during HD's first download plans no HD; the page says it stops until it has")
{
    // Held at its first download with something staged and downloaded, STOP pressed: it says it stops until the work
    // has (never STARTING THE DOWNLOAD again), and nothing is armed or left behind.
    const auto stop = [](const MCHostedRelease& release, const MCGate& gate)
    {
        const std::filesystem::path& game = release.Game.Path();
        REQUIRE(FramesUntil([&] { return gate.Reached.load(); }));
        CHECK(MCUpdater::HdPack().Stage == MCStage::Downloading);
        const std::filesystem::path staged = game / "Redux update" / "staged";
        const std::filesystem::path download = game / "Redux update" / "download";
        Write(staged / "HD" / "terrain.hda", "half the terrain");
        Write(download / "hd2x-2.zip", "half the zip");

        MCUpdater::StopHd();
        CHECK(MCUpdater::HdPack().Stopping);
        REQUIRE(FramesUntil(
            []
            {
                const MCUpdater::MCHdPack& pack = MCUpdater::HdPack();
                return pack.Stage != MCStage::Downloading || !pack.Stopping;
            }));
        CHECK(MCUpdater::HdPack().Stage == MCStage::None);
        REQUIRE(FramesUntilIdle());
        CHECK(MCUpdater::HdPack().Stage == MCStage::None);
        CHECK(!MCUpdater::HdPack().Stopping);
        CHECK(!release.Armed());
        CHECK(StagingFree(game));
        CHECK(!std::filesystem::exists(staged));
        CHECK(!std::filesystem::exists(download));
    };

    {
        MCHostedRelease release("updater-hd-size-stop");
        AddTwoX(release);
        release.Machine = BigMachine;
        UpdateToRelease2(release);
        const std::filesystem::path& game = release.Game.Path();
        const auto gate = std::make_shared<MCGate>();
        MCUpdaterScope scope(release, false,
                             [host = release.Host.Path(), gate] { return std::make_unique<MCHeldSource>(host, gate); });
        REQUIRE(MCUpdater::HdPack().Installed);
        REQUIRE(!MCUpdater::HdPack().TwoX);

        MCUpdater::ChooseHdArt(true);
        stop(release, *gate);
        CHECK(MCUpdater::HdPack().Installed);
        CHECK(MCUpdater::HdPack().Chosen);
        CHECK(!MCUpdater::HdPack().TwoXChosen);
        CHECK(MCContentUpdater::Chosen(*MakeDisk(), game) == WithHd);
        CHECK(InstalledSets(release) == WithHd);
        CHECK(Read(game / "HD" / "terrain.hda") == Terrain());
    }

    MCHostedRelease release("updater-hd-get-stop");
    UpdateToRelease2(release);
    ChangeSets(release, WithoutHd);
    const auto gate = std::make_shared<MCGate>();
    MCUpdaterScope scope(release, false,
                         [host = release.Host.Path(), gate] { return std::make_unique<MCHeldSource>(host, gate); });
    MCUpdater::ChooseHd(true);
    stop(release, *gate);
    CHECK(!MCUpdater::HdPack().Chosen);
    CHECK(MCContentUpdater::Chosen(*MakeDisk(), release.Game.Path()) == WithoutHd);
    CHECK(InstalledSets(release) == WithoutHd);
}

namespace
{
    /// <summary>Runs the updater's frames a while, as the game does, with no end looked for.</summary>
    void SomeFrames()
    {
        constexpr int32_t Frames = 20;

        for (int32_t frame = 0; frame < Frames; frame++)
        {
            MCUpdater::Frame();
            std::this_thread::sleep_for(LookAgain);
        }
    }

    /// <summary>
    /// A match's mission begins while <paramref name="gate"/>'s download waits: it stops, and stays stopped however long
    /// the mission plays, then goes on once it's over (the gate open by then).
    /// </summary>
    void PauseAndResume(MCGate& gate)
    {
        MCUpdater::PauseWork(true);
        REQUIRE(FramesUntilIdle());
        gate.Reached = false;
        gate.Open = true;
        SomeFrames();
        CHECK(!MCUpdater::Working());
        CHECK(!gate.Reached);
        MCUpdater::PauseWork(false);
        CHECK(MCUpdater::Working());
    }
}

TEST_CASE("updater: the program's backend failing while the content stages stops the staging before the staging lock "
          "goes")
{
    MCHostedRelease release("fails-while-staging");
    release.Publish(1, 2, NewerBuild);
    const auto gate = std::make_shared<MCGate>();
    MCUpdaterScope scope(release, true,
                         [host = release.Host.Path(), gate] { return std::make_unique<MCHeldSource>(host, gate); });
    CheckUntilFound(scope, NewerBuild);
    MCUpdater::Answer(MCAnswer::Install);
    REQUIRE(FramesUntil([&] { return gate->Reached.load(); }));
    CHECK(!StagingFree(release.Game.Path()));

    MCUpdater::Failed("Sparkle's session ended");
    CHECK(Stage() == MCStage::Failed);
    CHECK(!MCUpdater::Working());
    CHECK(StagingFree(release.Game.Path()));

    // Nothing stages on after it, nor goes in.
    gate->Open = true;
    SomeFrames();
    CHECK(Stage() == MCStage::Failed);
    CHECK(!release.Armed());
    CHECK(scope.Program->Answers.empty());
}

namespace
{
    /// <summary>The release's files hosted in a folder, every download failing as a lost connection does.</summary>
    class MCCutSource final : public MCContentStage::MCSource
    {
    public:
        explicit MCCutSource(std::filesystem::path folder) : _Inner(std::move(folder)) {}

        std::expected<void, std::string> Fetch(std::string_view, const std::filesystem::path&, uint64_t,
                                               const std::function<bool(std::span<const char>)>&) override
        {
            return std::unexpected("the connection was lost");
        }

        std::expected<std::string, std::string> Read(std::string_view name, size_t most) override
        {
            return _Inner.Read(name, most);
        }

    private:
        MCFolderSource _Inner;
    };
}

TEST_CASE("updater: after a failed download INSTALL tries again: a fresh check, then the update it finds installs")
{
    MCHostedRelease release("install-again");

    // The first staging's downloads are cut off; every other transfer works.
    const auto made = std::make_shared<int32_t>(0);
    constexpr int32_t cutTransfer = 2;
    MCUpdaterScope scope(release, false,
                         [host = release.Host.Path(), made]() -> std::unique_ptr<MCContentStage::MCSource>
                         {
                             if (++*made == cutTransfer)
                             {
                                 return std::make_unique<MCCutSource>(host);
                             }

                             return std::make_unique<MCFolderSource>(host);
                         });
    CheckUntilFound(scope, std::nullopt);
    MCUpdater::Answer(MCAnswer::Install);
    REQUIRE(FramesUntil([] { return Stage() != MCStage::Downloading; }));
    REQUIRE(Stage() == MCStage::Failed);
    CHECK(MCUpdater::Status().Retry);
    CHECK(StagingFree(release.Game.Path()));

    // INSTALL: it shows downloading while the check runs, and goes on to READY with no second INSTALL.
    MCUpdater::Answer(MCAnswer::Install);
    CHECK(Stage() == MCStage::Downloading);
    CHECK_EQ(MCUpdater::Status().Version, std::string("0.2.2 (500)"));
    REQUIRE(FramesUntil([] { return Stage() != MCStage::Downloading; }));
    CHECK(Stage() == MCStage::Ready);
    CHECK(release.Armed());
    CHECK_EQ(*made, cutTransfer + 2);
}

TEST_CASE("updater: quitting cancels a download stalled on the network and waits for its end; nothing is left running")
{
    MCHostedRelease release("stalled-quit");
    const auto stall = std::make_shared<MCStall>();
    MCUpdaterScope scope(release, false, [host = release.Host.Path(), stall]
                         { return std::make_unique<MCStalledSource>(host, stall); });
    CheckUntilFound(scope, std::nullopt);
    MCUpdater::Answer(MCAnswer::Install);

    {
        std::unique_lock lock(stall->Mutex);
        REQUIRE(stall->Changed.wait_for(lock, WorkWait, [&] { return stall->Reached; }));
    }

    // A cancel ends it at once, well before the stall's own wait.
    constexpr std::chrono::seconds prompt{5};
    const auto began = std::chrono::steady_clock::now();
    MCUpdater::Quit();
    CHECK(std::chrono::steady_clock::now() - began < prompt);
    CHECK(stall->Cancelled);
    CHECK(!MCUpdater::Working());
    CHECK(StagingFree(release.Game.Path()));
    CHECK(!release.Armed());
}

TEST_CASE("update work: a piece of work's transfer is cancelled when it's asked to stop; with none it fails, saying so")
{
    MCHostedRelease release("work-source");
    const auto stall = std::make_shared<MCStall>();
    MCUpdateWork::MCWork<void> work(
        "a test's download",
        [host = release.Host.Path(), stall](MCUpdateWork::MCContext& context)
        {
            return MCUpdateWork::WithSource<void>(
                [&] { return std::make_unique<MCStalledSource>(host, stall); }, context.Stop,
                [](MCContentStage::MCSource& source)
                { return source.Fetch("update-2.zip", {}, 1, [](std::span<const char>) { return true; }); });
        });

    {
        std::unique_lock lock(stall->Mutex);
        REQUIRE(stall->Changed.wait_for(lock, WorkWait, [&] { return stall->Reached; }));
    }

    CHECK(!work.Finished());
    work.Stop();
    const std::expected<void, std::string> stopped = work.Join();
    REQUIRE(!stopped.has_value());
    CHECK_EQ(stopped.error(), std::string("stopped"));
    CHECK(stall->Cancelled);

    // Stopped before its transfer is made, the transfer is cancelled as it's made.
    const auto early = std::make_shared<MCStall>();
    std::stop_source stop;
    stop.request_stop();
    const MCUpdateWork::MCWorkSource cancelled(
        [&] { return std::make_unique<MCStalledSource>(release.Host.Path(), early); }, stop.get_token());
    CHECK(early->Cancelled);

    // No transfer: the work fails, saying why.
    const auto none = MCUpdateWork::WithSource<void>(
        [] { return std::unique_ptr<MCContentStage::MCSource>(); }, std::stop_token(),
        [](MCContentStage::MCSource&) -> std::expected<void, std::string> { return {}; });
    REQUIRE(!none.has_value());
    CHECK_EQ(none.error(), std::string(MCUpdateWork::NoSourceError));

    // Progress reported, until the stop.
    MCUpdateWork::MCProgress progress;
    std::stop_source reporting;
    const auto report = MCUpdateWork::Reporter(progress, reporting.get_token());
    CHECK(report({.Received = 3, .Expected = 10, .Checking = true}));
    CHECK((progress.Get() == std::pair<uint64_t, uint64_t>{3, 10}));
    CHECK(progress.Report().Checking);
    reporting.request_stop();
    CHECK(!report({.Received = 4, .Expected = 10}));
}

TEST_CASE("updater: an update's download stops while a match's mission plays, and goes on after it")
{
    MCHostedRelease release("updater-paused");
    const auto gate = std::make_shared<MCGate>();
    MCUpdaterScope scope(release, false,
                         [host = release.Host.Path(), gate] { return std::make_unique<MCHeldSource>(host, gate); });
    CheckUntilFound(scope, std::nullopt);
    MCUpdater::Answer(MCAnswer::Install);
    REQUIRE(FramesUntil([&] { return gate->Reached.load(); }));

    PauseAndResume(*gate);
    CHECK(Stage() == MCStage::Downloading);
    REQUIRE(FramesUntil([] { return Stage() != MCStage::Downloading; }));
    CHECK(Stage() == MCStage::Ready);
    CHECK(release.Armed());
    CHECK(StagingFree(release.Game.Path()));
}

TEST_CASE("updater: the HD pack's download stops while a match's mission plays, and goes on after it")
{
    MCHostedRelease release("updater-hd-paused");
    UpdateToRelease2(release);
    ChangeSets(release, WithoutHd);
    const auto gate = std::make_shared<MCGate>();
    MCUpdaterScope scope(release, false,
                         [host = release.Host.Path(), gate] { return std::make_unique<MCHeldSource>(host, gate); });
    MCUpdater::ChooseHd(true);
    REQUIRE(FramesUntil([&] { return gate->Reached.load(); }));

    PauseAndResume(*gate);
    CHECK(MCUpdater::HdPack().Stage == MCStage::Downloading);
    REQUIRE(FramesUntilIdle());
    CHECK(MCUpdater::HdPack().Stage == MCStage::Ready);
    CHECK(release.Armed());
}

/// <summary>
/// Port-only (SPEC-menus.md's UPDATE, STOP and RESUME): STOP holds an update's content download where it is, however
/// long, and a match's mission ending meanwhile doesn't let it go; RESUME goes on from there to READY.
/// </summary>
TEST_CASE("updater: STOP holds an update's download where it is until RESUME, then it goes on")
{
    MCHostedRelease release("updater-stopped");
    const auto gate = std::make_shared<MCGate>();
    MCUpdaterScope scope(release, false,
                         [host = release.Host.Path(), gate] { return std::make_unique<MCHeldSource>(host, gate); });
    CheckUntilFound(scope, std::nullopt);
    CHECK(!MCUpdater::CanStopDownload());
    MCUpdater::Answer(MCAnswer::Install);
    REQUIRE(FramesUntil([&] { return gate->Reached.load(); }));
    REQUIRE(MCUpdater::CanStopDownload());

    MCUpdater::StopDownload();
    CHECK(MCUpdater::DownloadStopped());
    CHECK(!MCUpdater::CanStopDownload());
    // Port-only (Redux HD): the line a lobby's room and the main menu show says it stopped, as UPDATE does.
    CHECK_EQ(UpdateLineText(), std::format("DOWNLOAD OF VERSION {} ({}) STOPPED", ReleaseVersion, RunningBuild));
    REQUIRE(FramesUntilIdle());
    gate->Reached = false;
    gate->Open = true;
    SomeFrames();
    MCUpdater::PauseWork(false);
    SomeFrames();
    CHECK(!MCUpdater::Working());
    CHECK(!gate->Reached);
    CHECK(Stage() == MCStage::Downloading);
    CHECK(MCUpdater::DownloadStopped());

    MCUpdater::ResumeDownload();
    CHECK(!MCUpdater::DownloadStopped());
    CHECK(MCUpdater::Working());
    CHECK_EQ(UpdateLineText(), std::format("DOWNLOADING VERSION {} ({})", ReleaseVersion, RunningBuild));
    REQUIRE(FramesUntil([] { return Stage() != MCStage::Downloading; }));
    CHECK(Stage() == MCStage::Ready);
    CHECK(release.Armed());
    CHECK(StagingFree(release.Game.Path()));
}

TEST_CASE("updater: with an update shown, HD's choice plans the update again with it; Sparkle lets its update go and "
          "finds it again")
{
    {
        MCHostedRelease release("updater-hd-update");
        MCUpdaterScope scope(release, false);
        CheckUntilFound(scope, std::nullopt);
        const uint64_t withHd = MCUpdater::Status().Expected;
        CHECK(!MCUpdater::HdPack().WithUpdate);

        MCUpdater::ChooseHd(false);
        REQUIRE(FramesUntil([] { return Stage() == MCStage::Found; }));
        CHECK(MCUpdater::Status().Expected < withHd);
        CHECK(MCUpdater::HdPack().WithUpdate);
        CHECK(MCUpdater::HdPack().Hold == MCUpdater::MCHdHold::None);

        MCUpdater::Answer(MCAnswer::Install);
        REQUIRE(FramesUntil([] { return Stage() != MCStage::Downloading; }));
        REQUIRE(Stage() == MCStage::Ready);
        CHECK(MCUpdater::HdPack().Hold == MCUpdater::MCHdHold::UpdateReady);
        REQUIRE(MCContentSwap::Run(*MakeDisk(), release.Game.Path()).Outcome == MCContentSwap::MCOutcome::Swapped);
        CHECK(!std::filesystem::exists(release.Game.Path() / "HD"));
        CHECK(InstalledSets(release) == WithoutHd);
    }

    {
        MCHostedRelease release("updater-hd-program");
        release.Publish(1, 2, NewerBuild);
        MCUpdaterScope scope(release, true);
        CheckUntilFound(scope, NewerBuild);

        // Sparkle is told to let its update go; the program is looked for again only once its session has ended, so
        // that end isn't taken for the new look's.
        MCUpdater::ChooseHd(false);
        REQUIRE(!scope.Program->Answers.empty());
        CHECK(scope.Program->Answers.back() == MCAnswer::Later);
        REQUIRE(FramesUntilIdle());
        CHECK_EQ(scope.Program->Checks.size(), size_t{1});
        MCUpdater::Closed();
        REQUIRE_EQ(scope.Program->Checks.size(), size_t{2});
        CHECK(scope.Program->Checks.back() == NewerBuild);
        MCUpdater::Found(std::format("{}.0 ({})", ReleaseVersion, NewerBuild), "Sparkle's own notes.");
        CHECK(Stage() == MCStage::Found);
        CHECK(MCUpdater::HdPack().WithUpdate);
    }
}

TEST_CASE("content updater: REPAIR gives up an update stopped partway and installs the release over the files as "
          "they are, keeping the player's file it set aside")
{
    MCHostedRelease release("repair");
    const std::filesystem::path& game = release.Game.Path();
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    MCFolderSource source(release.Host.Path());

    // The player's own mission where release 2 adds one; release 2 staged and armed.
    Write(game / "data" / "missions" / "new.fit", "the player's own mission");
    const auto offer = MCContentUpdater::Check(release.Setup(), *disk, source);
    REQUIRE(offer.has_value());
    REQUIRE(offer->has_value());
    REQUIRE(MCContentUpdater::Stage(release.Setup(), *disk, source, **offer, GoOn).has_value());
    REQUIRE(MCContentUpdater::Arm(release.Setup(), *disk, **offer).has_value());

    // Stopped partway: the old files and the player's mission set aside, the changed file moved in, the big file's
    // staged copy lost.
    const std::filesystem::path update = game / "Redux update";
    std::filesystem::rename(update / "ready.json", update / "journal.json");

    for (const std::string_view path :
         {"data/changed.fit", "HD/terrain.hda", "data/removed.fit", "data/missions/new.fit"})
    {
        const std::filesystem::path aside = update / "replaced" / path;
        std::filesystem::create_directories(aside.parent_path());
        std::filesystem::rename(game / path, aside);
    }

    std::filesystem::rename(update / "staged" / "data" / "changed.fit", game / "data" / "changed.fit");
    std::filesystem::remove(update / "staged" / "HD" / "terrain.hda");

    // Offline, or the release's list neither kept nor hosted, nothing is given up: TRY AGAIN can still finish the
    // update.
    const auto unchanged = [&]()
    {
        CHECK(std::filesystem::exists(update / "journal.json"));
        CHECK(MCContentSwap::Repairing(*disk, game) == false);
        CHECK_EQ(Read(update / "replaced" / "data" / "missions" / "new.fit"), std::string("the player's own mission"));
        CHECK_EQ(Read(update / "replaced" / "data" / "removed.fit"), std::string("removed in v2"));
    };

    MCFolderSource offline(release.Host.Path() / "nowhere");
    REQUIRE(!MCContentUpdater::Repair(release.Setup(), *disk, offline, GoOn).has_value());
    unchanged();
    const std::filesystem::path lists = release.Host.Path() / "lists";
    const std::filesystem::path listsAway = release.Host.Path() / "lists-away";
    std::filesystem::rename(lists, listsAway);
    std::filesystem::remove_all(game / MCFileSystem::FromUtf8(MCContentUpdater::KeptListsFolder));
    REQUIRE(!MCContentUpdater::Repair(release.Setup(), *disk, source, GoOn).has_value());
    unchanged();
    std::filesystem::rename(listsAway, lists);

    REQUIRE(MCContentUpdater::Repair(release.Setup(), *disk, source, GoOn).has_value());
    CHECK(MCContentSwap::Repairing(*disk, game) == true);
    REQUIRE(MCContentSwap::Run(*disk, game).Outcome == MCContentSwap::MCOutcome::Swapped);
    CHECK(MCContentSwap::Repairing(*disk, game) == false);
    release.CheckIsRelease2();

    // The player's mission kept; the update's own files, and the release's already in place, recorded as placed.
    CHECK_EQ(Read(game / "Redux backup" / "data" / "missions" / "new.fit"), std::string("the player's own mission"));
    CHECK(!std::filesystem::exists(game / "Redux backup" / "data" / "changed.fit"));
    CHECK(!std::filesystem::exists(game / "Redux backup" / "HD"));
    const auto record = MCInstalled::Read(game);
    REQUIRE(record.has_value());

    for (const auto& [folded, file] : record->Files)
    {
        CHECK(file.Placed);
    }
}

TEST_CASE_ISOLATED("first start: the window shows the work's progress and ends with it; closing it stops the work")
{
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS))
    {
        std::cout << "  (skipped: no video: " << SDL_GetError() << ")\n";
        return;
    }

    // Halfway through 6 GB, saved as a shot with --shots.
    MCFirstStart::MCWindowOptions options{.Hidden = true};

    if (const std::optional<std::string_view> shots = MCTest::Option("shots"))
    {
        options.Shot = MCFileSystem::FromUtf8(*shots) / "first start window.bmp";
    }

    constexpr uint64_t Whole = 6'000'000'000;
    constexpr std::chrono::milliseconds Shown{200};
    const auto done = MCFirstStart::Run(
        "GETTING THE GAME READY",
        [&](MCFirstStart::MCProgress& progress, std::stop_token) -> std::expected<void, MCFirstStart::MCFailure>
        {
            progress.Set(Whole / 2, Whole);
            std::this_thread::sleep_for(Shown);
            return {};
        },
        options);

    if (!done && done.error().Reason.find("can't open") != std::string::npos)
    {
        std::cout << "  (skipped: " << done.error().Reason << ")\n";
        SDL_Quit();
        return;
    }

    REQUIRE(done.has_value());
    CHECK(*done);

    // A failure comes back as it is.
    const auto failed =
        MCFirstStart::Run("GETTING THE GAME READY",
                          [](MCFirstStart::MCProgress&, std::stop_token) -> std::expected<void, MCFirstStart::MCFailure>
                          {
                              return std::unexpected(MCFirstStart::MCFailure{
                                  .Kind = MCUpdateWork::MCFailureKind::Unreachable, .Reason = "no connection"});
                          },
                          {.Hidden = true});
    REQUIRE(!failed.has_value());
    CHECK(failed.error().Kind == MCUpdateWork::MCFailureKind::Unreachable);
    CHECK_EQ(failed.error().Reason, std::string("no connection"));

    // Closed (the system's quit): the work is asked to stop, and the player wasn't failed.
    SDL_Event quit{};
    quit.type = SDL_EVENT_QUIT;
    REQUIRE(SDL_PushEvent(&quit));
    bool stopped = false;
    const auto closed = MCFirstStart::Run(
        "GETTING THE GAME READY",
        [&](MCFirstStart::MCProgress&, std::stop_token stop) -> std::expected<void, MCFirstStart::MCFailure>
        {
            while (!stop.stop_requested())
            {
                std::this_thread::sleep_for(LookAgain);
            }

            stopped = true;
            return std::unexpected(MCFirstStart::MCFailure{.Reason = "stopped"});
        },
        {.Hidden = true});
    REQUIRE(closed.has_value());
    CHECK(!*closed);
    CHECK(stopped);
    SDL_Quit();
}

namespace
{
    using namespace std::chrono_literals;
    using MCUpdateWork::MCFailure;
    using MCUpdateWork::MCFailureKind;

    /// <summary>A port on this machine that nothing listens on: a connection to it is refused.</summary>
    uint16_t ClosedPort()
    {
        MCSocketTransport net;
        REQUIRE(net.Startup());
        const MCSocket::Handle listener = net.ListenTcp(0);
        REQUIRE(listener != MCSocket::InvalidHandle);
        const uint16_t port = net.LocalPort(listener);
        net.Close(listener);
        return port;
    }

    /// <summary>The release's host over http at a port nothing listens on, tried again only briefly.</summary>
    std::unique_ptr<MCContentStage::MCSource> UnreachableSource()
    {
        const MCHttpSource::MCRetries quick{.First = 10ms, .Longest = 10ms, .RideOut = 20ms};
        auto source =
            MCHttpSource::Make(std::format("http://127.0.0.1:{}/content", ClosedPort()), MCMakeHttpGet, quick);
        REQUIRE(source.has_value());
        return std::move(*source);
    }

    /// <summary>The release's copy emptied for its first start: the installer's answer (HD) and nothing else.</summary>
    void PrepareFirstStart(const MCHostedRelease& release)
    {
        const std::filesystem::path& game = release.Game.Path();
        std::filesystem::remove_all(game);
        std::filesystem::create_directories(game);
        REQUIRE(MCContentUpdater::Choose(*MakeDisk(), game, WithHd).has_value());
        REQUIRE(MCContentUpdater::AwaitsInstall(*MakeDisk(), game));
    }

    /// <summary>A source that passes everything to one the test keeps, so what it was asked stays to look at.</summary>
    class MCBorrowedSource final : public MCContentStage::MCSource
    {
    public:
        explicit MCBorrowedSource(MCContentStage::MCSource& inner) : _Inner(inner) {}

        std::expected<void, std::string> Fetch(std::string_view name, const std::filesystem::path& to, uint64_t size,
                                               const std::function<bool(std::span<const char>)>& received) override
        {
            return _Inner.Fetch(name, to, size, received);
        }

        std::expected<std::string, std::string> Read(std::string_view name, size_t most) override
        {
            return _Inner.Read(name, most);
        }

    private:
        MCContentStage::MCSource& _Inner;
    };

    /// <summary>What the first start's window says when it can't reach the host.</summary>
    constexpr std::string_view UnreachableText =
        "CAN'T REACH THE DOWNLOAD SERVER. CHECK YOUR INTERNET CONNECTION, THEN TRY AGAIN.";

    /// <summary>The first start's windows for the tests: hidden, saved with --shots as <paramref name="shot"/>.</summary>
    MCFirstStart::MCWindowOptions TestWindow(std::optional<size_t> answer, std::string_view shot = {})
    {
        MCFirstStart::MCWindowOptions options{.Hidden = true, .Answer = answer};

        if (const std::optional<std::string_view> shots = MCTest::Option("shots"); shots && !shot.empty())
        {
            options.Shot = MCFileSystem::FromUtf8(*shots) / std::format("{}.bmp", shot);
        }

        return options;
    }

    /// <summary>Whether a hidden window can open here (logged when it can't, and the test skipped).</summary>
    bool WindowsOpen()
    {
        if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS))
        {
            std::cout << "  (skipped: no video: " << SDL_GetError() << ")\n";
            return false;
        }

        return true;
    }
}

TEST_CASE("first start: the window's line says what's going on: looking at what's needed, checking what's here, how "
          "much is in")
{
    CHECK_EQ(MCFirstStart::AmountLine({}, false), std::string("LOOKING AT WHAT'S NEEDED."));
    CHECK_EQ(MCFirstStart::AmountLine({.Received = 1'200'000'000, .Expected = 6'500'000'000, .Checking = true}, false),
             std::string("CHECKING WHAT'S ALREADY DOWNLOADED."));
    CHECK_EQ(MCFirstStart::AmountLine({.Received = 1'200'000'000, .Expected = 6'500'000'000}, false),
             std::string("1.2 GB OF 6.5 GB"));
    CHECK_EQ(MCFirstStart::AmountLine({.Received = 350'200'000, .Expected = 6'500'000'000}, false),
             std::string("350.2 MB OF 6.5 GB"));
    CHECK_EQ(MCFirstStart::AmountLine({.Received = 1, .Expected = 2}, true), std::string("STOPPING."));
}

TEST_CASE("first start: a failed download is told by its kind, in plain words, its detail left to the log: the host "
          "out of reach, a full disk with the space needed, a newer program needed, anything else")
{
    MCHostedRelease release("kinds");
    const MCContentUpdater::MCSetup setup = release.Setup();
    PrepareFirstStart(release);
    const auto failure = [&](MCUpdateDisk& disk, MCContentStage::MCSource& source)
    {
        auto installed = MCContentUpdater::Install(setup, disk, source, GoOn);
        REQUIRE(!installed.has_value());
        return std::move(installed.error());
    };

    // Nothing listens where the host is, as long as it's tried.
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    const std::unique_ptr<MCContentStage::MCSource> nowhere = UnreachableSource();
    const MCFailure unreachable = failure(*disk, *nowhere);
    CHECK(unreachable.Kind == MCFailureKind::Unreachable);
    CHECK(!unreachable.Reason.empty());
    CHECK_EQ(MCFirstStart::ProblemText(unreachable), std::string(UnreachableText));

    // The host there, but without the release's files: anything else.
    MCFolderSource empty(release.Host.Path() / "nowhere");
    const MCFailure other = failure(*disk, empty);
    CHECK(other.Kind == MCFailureKind::Other);
    CHECK_EQ(MCFirstStart::ProblemText(other),
             std::string("SOMETHING WENT WRONG. TRY AGAIN, OR QUIT AND START THE GAME LATER."));

    // No room: the bytes short, all of them on a full disk, and as many as are missing on one nearly big enough.
    MCFolderSource source(release.Host.Path());
    MCTestDisk full(0);
    const MCFailure noRoom = failure(full, source);
    REQUIRE(noRoom.Kind == MCFailureKind::DiskFull);
    REQUIRE(noRoom.BytesShort > 0);
    constexpr uint64_t Short = 1000;
    MCTestDisk nearly(noRoom.BytesShort - Short);
    const MCFailure nearlyRoom = failure(nearly, source);
    CHECK(nearlyRoom.Kind == MCFailureKind::DiskFull);
    CHECK_EQ(nearlyRoom.BytesShort, Short);
    // What it needs free in all: on the full disk, all of it short (the UPDATE screen's "needed" and "free").
    CHECK_EQ(noRoom.BytesNeeded, noRoom.BytesShort);
    CHECK_EQ(nearlyRoom.BytesNeeded, noRoom.BytesNeeded);
    CHECK_EQ(MCFirstStart::ProblemText(noRoom),
             std::format("NOT ENOUGH DISK SPACE: THE DOWNLOAD NEEDS {} MORE. FREE SOME UP, THEN TRY AGAIN.",
                         MCUpdateWork::SizeText(noRoom.BytesShort)));

    // Content that needs a newer program: the newest installer brings one.
    release.List.LowestProgram = NewerBuild;
    release.ListText = MCContentList::Write(release.List);
    Write(release.Host.Path() / "lists" / (MCSha256::Hex(MCSha256::Of(release.ListText)) + ".json"), release.ListText);
    release.Publish(2, 2, NewerBuild);
    const MCFailure newer = failure(*disk, source);
    CHECK(newer.Kind == MCFailureKind::NewerProgram);
    CHECK_EQ(MCFirstStart::ProblemText(newer), std::string("THIS VERSION OF MECHCOMMANDER REDUX HD IS TOO OLD FOR THE "
                                                           "GAME'S FILES. DOWNLOAD THE NEWEST INSTALLER."));

    // The detail is the log's alone.
    for (const MCFailure& failed : {unreachable, other, noRoom, newer})
    {
        CHECK(MCFirstStart::ProblemText(failed).find(failed.Reason) == std::string::npos);
    }
}

/// <summary>
/// Port-only (SPEC-menus.md's UPDATE): an update's staging that fails keeps its failure's kind in the status, as the
/// UPDATE screen words it: the host out of reach once INSTALL is pressed ("Couldn't reach the update server.", RETRY).
/// </summary>
TEST_CASE("updater: a staging that can't reach the host fails as Unreachable, to try again")
{
    MCHostedRelease release("updater-unreachable");
    // The check reads the host; the staging after INSTALL finds nothing listening.
    const auto made = std::make_shared<std::atomic<int32_t>>(0);
    MCUpdaterScope scope(release, false,
                         [host = release.Host.Path(), made]() -> std::unique_ptr<MCContentStage::MCSource>
                         {
                             if (made->fetch_add(1) == 0)
                             {
                                 return std::make_unique<MCFolderSource>(host);
                             }

                             return UnreachableSource();
                         });
    CheckUntilFound(scope, std::nullopt);
    MCUpdater::Answer(MCAnswer::Install);
    REQUIRE(FramesUntil([] { return Stage() == MCStage::Failed; }));
    CHECK(MCUpdater::Status().Failure == MCUpdateWork::MCFailureKind::Unreachable);
    CHECK(MCUpdater::Status().Retry);
    CHECK(StagingFree(release.Game.Path()));
}

TEST_CASE("first start: a start after a cut-off download shows what's in hand from its first report while it checks "
          "it; the speed counts only what then comes over the network")
{
    MCHostedRelease release("in-hand");
    const std::filesystem::path& game = release.Game.Path();
    const MCContentUpdater::MCSetup setup = release.Setup();
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    PrepareFirstStart(release);

    // Cut off in the second zip: the first's file staged, part of the second downloaded.
    MCFolderSource cut(release.Host.Path());
    cut.CutAfter(SendBytes);
    REQUIRE(!MCContentUpdater::Install(setup, *disk, cut, GoOn).has_value());
    const std::filesystem::path partial = game / "Redux update" / "download" / "update-2.zip";
    REQUIRE_EQ(std::filesystem::file_size(partial), uint64_t{SendBytes});
    const uint64_t base = std::filesystem::file_size(release.Host.Path() / "base-1.zip");
    const uint64_t update = std::filesystem::file_size(release.Host.Path() / "update-2.zip");
    const uint64_t inHand = base + SendBytes;

    MCUpdateWork::MCProgress progress;
    MCFolderSource hosted(release.Host.Path());
    const std::unique_ptr<MCContentStage::MCSource> counted =
        MCUpdateWork::Counted([&] { return std::make_unique<MCBorrowedSource>(hosted); }, progress)();
    REQUIRE(counted != nullptr);
    std::vector<MCUpdateWork::MCProgressReport> reports;
    REQUIRE(MCContentUpdater::Install(setup, *disk, *counted,
                                      [&](const MCUpdateWork::MCProgressReport& report)
                                      {
                                          reports.push_back(report);
                                          return true;
                                      })
                .has_value());

    // The bar starts where the last start stopped, and never goes back; it checks first, then downloads.
    const auto first = std::ranges::find_if(reports, [](const auto& report) { return report.Expected > 0; });
    REQUIRE(first != reports.end());
    CHECK(first->Checking);
    CHECK_EQ(first->Received, inHand);
    CHECK_EQ(first->Expected, base + update);
    CHECK(std::all_of(first, reports.end(), [&](const auto& report) { return report.Received >= inHand; }));
    const auto downloading = std::find_if(first, reports.end(), [](const auto& report) { return !report.Checking; });
    REQUIRE(downloading != reports.end());
    CHECK(std::none_of(downloading, reports.end(), [](const auto& report) { return report.Checking; }));
    CHECK_EQ(reports.back().Received, reports.back().Expected);

    // Over the network: the signed files read again and the rest of the second zip, resumed by its range.
    uint64_t read = 0;

    for (const std::string& name : hosted.Asked())
    {
        if (!name.ends_with(".zip"))
        {
            read += std::filesystem::file_size(release.Host.Path() / MCFileSystem::FromUtf8(name));
        }
    }

    CHECK((hosted.Asked() | std::views::filter([](const std::string& name) { return name.ends_with(".zip"); }) |
           std::ranges::to<std::vector>()) == std::vector<std::string>{"update-2.zip"});
    CHECK_EQ(hosted.Sent(), update - SendBytes);
    CHECK_EQ(progress.Network(), hosted.Sent() + read);
}

TEST_CASE_ISOLATED("first start: a failed download says so in the same window over TRY AGAIN and QUIT; TRY AGAIN runs "
                   "the work again, QUIT ends it")
{
    if (!WindowsOpen())
    {
        return;
    }

    int32_t tries = 0;
    const MCFirstStart::MCWork failsOnce = [&](MCFirstStart::MCProgress& progress,
                                               std::stop_token) -> std::expected<void, MCFailure>
    {
        constexpr uint64_t Whole = 6'500'000'000;
        progress.Set(Whole / 4, Whole);

        if (++tries == 1)
        {
            return std::unexpected(MCFailure{.Kind = MCFailureKind::Unreachable,
                                             .Reason = "zips/base-1-12.zip didn't download: WinHTTP error 12029"});
        }

        return {};
    };

    const std::expected<bool, std::string> again =
        MCFirstStart::RunAsking("GETTING THE GAME READY", failsOnce, TestWindow(0));

    if (!again)
    {
        std::cout << "  (skipped: " << again.error() << ")\n";
        SDL_Quit();
        return;
    }

    CHECK(*again);
    CHECK_EQ(tries, 2);

    // QUIT: the work isn't run again. The window's last frame is the question, saved with --shots.
    tries = 0;
    const std::expected<bool, std::string> quit =
        MCFirstStart::RunAsking("GETTING THE GAME READY", failsOnce, TestWindow(1, "first start problem"));
    REQUIRE(quit.has_value());
    CHECK(!*quit);
    CHECK_EQ(tries, 1);
    SDL_Quit();
}

TEST_CASE_ISOLATED("first start: --get-content gets what a first start gets and exits 0 once it's in place; 0 at once "
                   "with nothing to get; 1 when the player quits, or closes the window")
{
    if (!WindowsOpen())
    {
        return;
    }

    MCHostedRelease release("get-content");
    const std::filesystem::path& game = release.Game.Path();
    std::deque<MCFolderSource> made;
    bool cutFirst = false;
    const MCContentAtStart::MCStart start{.GameFolder = game,
                                          .RunningBuild = RunningBuild,
                                          .Content = release.Setup(),
                                          .Source = [&]() -> std::unique_ptr<MCContentStage::MCSource>
                                          {
                                              made.emplace_back(release.Host.Path());

                                              if (std::exchange(cutFirst, false))
                                              {
                                                  made.back().CutAfter(SendBytes);
                                              }

                                              return std::make_unique<MCBorrowedSource>(made.back());
                                          },
                                          .Window = TestWindow(1)};

    // The copy has its content: nothing is asked of the host, and no window opens.
    CHECK_EQ(MCContentAtStart::GetContentOnly(start), 0);
    CHECK(made.empty());

    // A first start's copy: the content comes and goes in place, under the game's lock.
    PrepareFirstStart(release);
    {
        const std::unique_ptr<MCUpdateLock> lock = MCUpdateLock::Open(game, MCUpdateLock::GameLock);
        REQUIRE(lock != nullptr);
        CHECK_EQ(MCContentAtStart::GetContentOnly(start, *lock), 0);
    }

    CHECK(!MCContentUpdater::AwaitsInstall(*MakeDisk(), game));
    const auto record = MCInstalled::Read(game);
    REQUIRE(record.has_value());
    CHECK_EQ(record->Release, uint64_t{2});
    CHECK_EQ(Read(game / "data" / "same.fit"), std::string("same in both"));
    CHECK(Read(game / "HD" / "terrain.hda") == Terrain());

    // Cut off, and QUIT: 1, and the next start carries on.
    PrepareFirstStart(release);
    made.clear();
    cutFirst = true;
    CHECK_EQ(MCContentAtStart::GetContentOnly(start), 1);
    CHECK(MCContentUpdater::AwaitsInstall(*MakeDisk(), game));
    REQUIRE_EQ(made.size(), size_t{1});

    // TRY AGAIN carries on in the same process: what came stays, the cut-off zip resumed.
    PrepareFirstStart(release);
    MCContentAtStart::MCStart again = start;
    again.Window = TestWindow(0);
    made.clear();
    cutFirst = true;
    CHECK_EQ(MCContentAtStart::GetContentOnly(again), 0);
    CHECK(!MCContentUpdater::AwaitsInstall(*MakeDisk(), game));
    REQUIRE_EQ(made.size(), size_t{2});
    CHECK(std::ranges::count(made.back().Asked(), std::string("base-1.zip")) == 0);
    CHECK_EQ(made.back().Sent(), std::filesystem::file_size(release.Host.Path() / "update-2.zip") - SendBytes);

    // The window closed while it downloads: 1.
    PrepareFirstStart(release);
    const auto gate = std::make_shared<MCGate>();
    MCContentAtStart::MCStart closing = start;
    closing.Source = [&] { return std::make_unique<MCHeldSource>(release.Host.Path(), gate); };
    SDL_Event quit{};
    quit.type = SDL_EVENT_QUIT;
    REQUIRE(SDL_PushEvent(&quit));
    CHECK_EQ(MCContentAtStart::GetContentOnly(closing), 1);
    CHECK(MCContentUpdater::AwaitsInstall(*MakeDisk(), game));
    SDL_Quit();
}

TEST_CASE_ISOLATED("content at a start: the art a program installed alone came for isn't fetched before the game "
                   "opens; once it's open, its download starts by itself, at the machine's HD art size, and goes in at "
                   "the next start")
{
    if (!WindowsOpen())
    {
        return;
    }

    MCHostedRelease release("due-start");
    AddTwoX(release);
    release.Machine = SmallMachine;
    const std::filesystem::path& game = release.Game.Path();
    NoteRelease2Due(release);
    std::deque<MCFolderSource> made;
    const MCContentAtStart::MCStart start{.GameFolder = game,
                                          .RunningBuild = RunningBuild,
                                          .Content = release.Setup(),
                                          .Source = [&]() -> std::unique_ptr<MCContentStage::MCSource>
                                          {
                                              made.emplace_back(release.Host.Path());
                                              return std::make_unique<MCBorrowedSource>(made.back());
                                          },
                                          .Window = TestWindow(1)};

    // The start: nothing asked of the host and no window; the game opens on the files it has.
    auto record = MCInstalled::Read(game);
    REQUIRE(record.has_value());
    CHECK(MCContentAtStart::BeforeOpening(start, {}, std::nullopt, *record) == MCContentAtStart::MCOutcome::Play);
    CHECK(made.empty());
    CHECK_EQ(record->Release, uint64_t{1});
    CHECK(!release.Armed());
    CHECK(MCInstalled::ReadDue(*MakeDisk(), game).has_value());

    // Open, its check downloads the release unasked, the 2x art on this small machine; RESTART then.
    {
        MCUpdaterScope scope(release, false);
        MCUpdater::CheckAtStart();
        REQUIRE(FramesUntil([] { return Stage() == MCStage::Ready; }));
        CHECK(MCUpdater::Status().GoesIn == MCUpdater::MCGoesIn::NextStart);
        CHECK(release.Armed());
    }

    REQUIRE(MCContentSwap::Run(*MakeDisk(), game).Outcome == MCContentSwap::MCOutcome::Swapped);
    CHECK(InstalledSets(release) == WithHd2x);
    CHECK_EQ(Read(game / "HD" / "terrain.hda"), std::string(TerrainAt2x));
    CHECK_EQ(Read(game / "HD" / "palette.rgb"), std::string(Palette));
    CHECK(!MCInstalled::ReadDue(*MakeDisk(), game).has_value());

    // HD OPTIONS has both sizes to show, not one.
    const auto installed = MCInstalled::Read(game);
    REQUIRE(installed.has_value());
    CHECK_EQ(installed->SetBytes.at("hd2x"), uint64_t{TerrainAt2x.size() + Palette.size()});
    SDL_Quit();
}

TEST_CASE("recovery screen: its text wraps between words, a word too long within it; past 12 lines the step to take "
          "still shows whole")
{
    constexpr size_t Width = 10;
    CHECK((MCFirstStart::Wrapped("ONE TWO THREE", Width) == std::vector<std::string>{"ONE TWO", "THREE"}));
    CHECK((MCFirstStart::Wrapped("TENLETTERS FITS", Width) == std::vector<std::string>{"TENLETTERS", "FITS"}));
    CHECK((MCFirstStart::Wrapped("ELEVENLETTERS", Width) == std::vector<std::string>{"ELEVENLETT", "ERS"}));
    CHECK((MCFirstStart::Wrapped("A\n\nB", Width) == std::vector<std::string>{"A", "", "B"}));

    // A problem of 20 long words: it's cut short, and the step after it shows whole.
    std::string text;

    for (int word = 0; word < 20; ++word)
    {
        text += "ABCDEFGH ";
    }

    text += "\n\nCLOSE IT, THEN TRY AGAIN.";
    const std::vector<std::string> lines = MCFirstStart::Wrapped(text, Width);
    REQUIRE_EQ(lines.size(), size_t{12});
    CHECK_EQ(lines[7], std::string("ABCDEFG..."));
    CHECK_EQ(lines[8], std::string());
    CHECK_EQ(lines[9], std::string("CLOSE IT,"));
    CHECK_EQ(lines[10], std::string("THEN TRY"));
    CHECK_EQ(lines[11], std::string("AGAIN."));

    // A step too long to show whole is cut at the end, as any text.
    const std::vector<std::string> one = MCFirstStart::Wrapped(text.substr(0, 20 * 9), Width);
    REQUIRE_EQ(one.size(), size_t{12});
    CHECK_EQ(one.back(), std::string("ABCDEFG..."));
}

TEST_CASE_ISOLATED("recovery screen: the question wraps its text over its buttons; Enter, the arrows, Escape and the "
                   "mouse press them")
{
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS))
    {
        std::cout << "  (skipped: no video: " << SDL_GetError() << ")\n";
        return;
    }

    constexpr std::string_view Heading = "THE UPDATE STOPPED PARTWAY.";
    constexpr std::string_view Text =
        "HD/TERRAIN.HDA'S STAGED COPY IS MISSING OR THE WRONG SIZE; THEN HD/TAKEN/OUT.HDA CAN'T BE PUT BACK.\n\nCLOSE "
        "ANY PROGRAM USING THE GAME'S FOLDER, THEN TRY AGAIN. REPAIR DOWNLOADS ANY FILE THAT'S WRONG OR MISSING.";
    constexpr std::array<std::string_view, 3> Buttons = {"TRY AGAIN", "REPAIR", "QUIT"};

    // REPAIR lit, saved as a shot with --shots.
    MCFirstStart::MCWindowOptions options{.Hidden = true, .Answer = 1};

    if (const std::optional<std::string_view> shots = MCTest::Option("shots"))
    {
        options.Shot = MCFileSystem::FromUtf8(*shots) / "recovery screen.bmp";
    }

    const std::optional<size_t> shown = MCFirstStart::Ask(Heading, Text, Buttons, options);

    if (!shown)
    {
        std::cout << "  (skipped: the window can't open)\n";
        SDL_Quit();
        return;
    }

    CHECK_EQ(*shown, size_t{1});

    const auto pressed = [&](std::initializer_list<SDL_Keycode> keys)
    {
        for (const SDL_Keycode key : keys)
        {
            SDL_Event event{};
            event.type = SDL_EVENT_KEY_DOWN;
            event.key.key = key;
            event.key.down = true;
            REQUIRE(SDL_PushEvent(&event));
        }

        return MCFirstStart::Ask(Heading, Text, Buttons, {.Hidden = true});
    };

    CHECK(pressed({SDLK_RETURN}) == std::optional<size_t>(0));
    CHECK(pressed({SDLK_RIGHT, SDLK_RETURN}) == std::optional<size_t>(1));
    CHECK(pressed({SDLK_LEFT, SDLK_RETURN}) == std::optional<size_t>(2));
    CHECK(pressed({SDLK_ESCAPE}) == std::optional<size_t>(2));

    // Enter held from before the window opened repeats, which isn't a press.
    SDL_Event held{};
    held.type = SDL_EVENT_KEY_DOWN;
    held.key.key = SDLK_RETURN;
    held.key.down = true;
    held.key.repeat = true;
    REQUIRE(SDL_PushEvent(&held));
    CHECK(pressed({SDLK_ESCAPE}) == std::optional<size_t>(2));

    // The mouse, in the window's points: one line of text puts the buttons' middles 120 down, REPAIR's 272 across and
    // QUIT's 392. A click is a press and a release on one button.
    const auto clicked = [&](std::initializer_list<std::pair<float, float>> downUp, std::string_view text)
    {
        bool down = true;

        for (const auto& [x, y] : downUp)
        {
            SDL_Event event{};
            event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
            event.button.button = SDL_BUTTON_LEFT;
            event.button.down = down;
            event.button.x = x;
            event.button.y = y;
            REQUIRE(SDL_PushEvent(&event));
            down = !down;
        }

        return MCFirstStart::Ask(Heading, text, Buttons, {.Hidden = true});
    };

    constexpr float ButtonsMiddle = 120;
    constexpr float RepairMiddle = 272;
    constexpr float QuitMiddle = 392;
    CHECK(clicked({{RepairMiddle, ButtonsMiddle}, {RepairMiddle, ButtonsMiddle}}, "ONE LINE.") ==
          std::optional<size_t>(1));
    CHECK(clicked({{RepairMiddle, ButtonsMiddle},
                   {QuitMiddle, ButtonsMiddle},
                   {QuitMiddle, ButtonsMiddle},
                   {QuitMiddle, ButtonsMiddle}},
                  "ONE LINE.") == std::optional<size_t>(2));

    // Closed: no answer.
    SDL_Event quit{};
    quit.type = SDL_EVENT_QUIT;
    REQUIRE(SDL_PushEvent(&quit));
    CHECK(!MCFirstStart::Ask(Heading, Text, Buttons, {.Hidden = true}).has_value());
    SDL_Quit();
}

namespace
{
    /// <summary>Runs a few frames, as a player's screen would between inputs.</summary>
    void ScreenFrames()
    {
        constexpr int32_t frames = 3;

        for (int32_t frame = 0; frame < frames; frame++)
        {
            MCTestGame::RunFrame(1.0f / 15.0f);
        }
    }

    /// <summary>Preferences' rows of the HD pack (a button) and HD ART SIZE (a switch).</summary>
    const std::string HdPackRow = "hd-pack";
    const std::string HdArtSizeRow = "hd-art-size";

    /// <summary>The line under the name of Preferences' row of setting <paramref name="id"/> (why it's held, when it is).</summary>
    std::string Line(const MCPrefsScreen& prefs, const std::string& id)
    {
        return MCRemadeTest::Words(prefs, "line-" + id);
    }

    /// <summary>Whether Preferences' row of setting <paramref name="id"/> is held (greyed, its line saying why).</summary>
    bool Held(const MCPrefsScreen& prefs, const std::string& id)
    {
        const Rml::Element* row = MCRemadeTest::Find(prefs, "row-" + id);
        REQUIRE(row != nullptr);
        return row->IsClassSet("held");
    }

    /// <summary>The HD pack's button's word; empty when it shows none.</summary>
    std::string HdPackButton(const MCPrefsScreen& prefs)
    {
        return MCRemadeTest::Visible(prefs, HdPackRow) ? MCRemadeTest::Words(prefs, HdPackRow) : std::string();
    }

    /// <summary>
    /// Preferences' HD section open from the main menu, once the main menu's check at the start found nothing newer
    /// (until then the HD pack is held for it).
    /// </summary>
    std::shared_ptr<MCPrefsScreen> OpenHdOptions()
    {
        std::shared_ptr<MCPrefsScreen> prefs = MCRemadeTest::OpenPreferences(MCSettingsModel::MCSection::Hd);
        REQUIRE(prefs != nullptr);
        REQUIRE(MCRemadeTest::Find(*prefs, HdPackRow) != nullptr);
        CHECK(Held(*prefs, HdPackRow));
        CHECK_EQ(Line(*prefs, HdPackRow), "Looking for an update.");
        REQUIRE(FramesUntilIdle());
        ScreenFrames();
        CHECK(!Held(*prefs, HdPackRow));
        return prefs;
    }

    /// <summary>The question asked over Preferences, which must show saying <paramref name="heading"/>, answered: its act or CANCEL.</summary>
    void Answer(std::string_view heading, bool act)
    {
        const std::shared_ptr<MCQuestionWindow> question = MCRemadeTest::OnTop<MCQuestionWindow>();
        REQUIRE(question != nullptr);
        CHECK_EQ(MCRemadeTest::Words(*question, "heading"), heading);
        REQUIRE(MCRemadeTest::Press(*question, act ? "yes" : "no"));
        ScreenFrames();
        CHECK(MCRemadeTest::OnTop<MCQuestionWindow>() == nullptr);
    }

    /// <summary>Runs the game's frames until the HD pack's change is <paramref name="stage"/>.</summary>
    bool ScreenFramesUntil(MCStage stage)
    {
        return FramesUntil(
            [&]
            {
                MCTestGame::RunFrame(1.0f / 15.0f);
                return MCUpdater::HdPack().Stage == stage;
            });
    }
}

TEST_CASE_ISOLATED("game: HD OPTIONS' HD PACK button gets HD with its size shown, then RESTART puts it in")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCHostedRelease release("hd-options-get");
    UpdateToRelease2(release);
    ChangeSets(release, WithoutHd);
    MCUpdaterScope scope(release, false);
    REQUIRE(MCTestGame::StartLogistics());
    const std::shared_ptr<MCPrefsScreen> prefs = OpenHdOptions();
    CHECK_EQ(Line(*prefs, HdPackRow), std::format("{} to download.", MCUpdateWork::SizeText(Terrain().size())));
    CHECK_EQ(HdPackButton(*prefs), "Get");
    CHECK(Held(*prefs, HdArtSizeRow));
    CHECK_EQ(Line(*prefs, HdArtSizeRow), "Get the HD pack first.");

    // GET downloads it at once, while the game goes on; RESTART then. This release's HD art has one size.
    REQUIRE(MCRemadeTest::Press(*prefs, HdPackRow));
    ScreenFrames();
    CHECK(MCUpdater::HdPack().Chosen);
    CHECK_EQ(Line(*prefs, HdArtSizeRow), "This release has one size of HD art.");
    REQUIRE(ScreenFramesUntil(MCStage::Ready));
    ScreenFrames();
    CHECK(release.Armed());
    CHECK_EQ(Line(*prefs, HdPackRow), "Downloaded. Restart the game to see it.");
    REQUIRE_EQ(HdPackButton(*prefs), "Restart");
    REQUIRE(MCRemadeTest::Press(*prefs, HdPackRow));
    ScreenFrames();
    CHECK_EQ(*scope.Quits, 1);
    CHECK(MCUpdater::RestartWanted());
}

TEST_CASE_ISOLATED("game: HD OPTIONS' HD ART SIZE shows the machine's pick until the player picks, in HD PACK's "
                   "button's column; 2X asks first, saying its size, then downloads as GET's change does")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCHostedRelease release("hd-options-art-size");
    AddTwoX(release);
    release.Machine = BigMachine;
    UpdateToRelease2(release);
    MCUpdaterScope scope(release, false);
    REQUIRE(MCTestGame::StartLogistics());
    const std::shared_ptr<MCPrefsScreen> prefs = OpenHdOptions();
    CHECK(!Held(*prefs, HdArtSizeRow));
    CHECK_EQ(MCRemadeTest::ChosenWords(*prefs, HdArtSizeRow), "Full");
    const std::string full = MCUpdateWork::SizeText(Terrain().size() + Palette.size());
    const std::string twoX = MCUpdateWork::SizeText(TerrainAt2x.size() + Palette.size());
    CHECK_EQ(Line(*prefs, HdArtSizeRow),
             std::format("Picked for this computer. Full {}, 2x {} and half the memory.", full, twoX));

    // The HD pack's REMOVE and the size's switch end in one column.
    CHECK_EQ(HdPackButton(*prefs), "Remove");
    const auto rightOf = [&prefs](const std::string& id)
    {
        Rml::Element* control = MCRemadeTest::Find(*prefs, id);
        REQUIRE(control != nullptr);
        return control->GetAbsoluteOffset(Rml::BoxArea::Border).x + control->GetBox().GetSize(Rml::BoxArea::Border).x;
    };

    CHECK_EQ(std::lround(rightOf(HdPackRow)), std::lround(rightOf(HdArtSizeRow)));

    // A click on 2X asks first, saying how much it downloads: CANCEL keeps the full art.
    const std::string asked = std::format("Download the 2x HD art ({})?", twoX);
    REQUIRE(MCRemadeTest::ClickChoice(*prefs, HdArtSizeRow, 1));
    Answer(asked, false);
    CHECK(!MCUpdater::HdPack().TwoXChosen);
    CHECK(!MCUpdater::Working());
    CHECK_EQ(MCRemadeTest::ChosenWords(*prefs, HdArtSizeRow), "Full");

    // DOWNLOAD: 2X, the player's pick, downloaded while the game goes on; RESTART then.
    REQUIRE(MCRemadeTest::ClickChoice(*prefs, HdArtSizeRow, 1));
    Answer(asked, true);
    CHECK(MCUpdater::HdPack().TwoXChosen);
    CHECK(MCUpdater::HdPack().PlayerPicked);
    CHECK_EQ(MCRemadeTest::ChosenWords(*prefs, HdArtSizeRow), "2x");
    CHECK_EQ(Line(*prefs, HdArtSizeRow), std::format("Full {}, 2x {} and half the memory.", full, twoX));
    REQUIRE(ScreenFramesUntil(MCStage::Ready));
    ScreenFrames();
    CHECK(release.Armed());
    CHECK_EQ(Line(*prefs, HdPackRow), "Downloaded. Restart the game to see it.");
    CHECK_EQ(HdPackButton(*prefs), "Restart");
    const std::optional<MCContentUpdater::MCChoice> choice = MCContentUpdater::Choice(*MakeDisk(), release.Game.Path());
    REQUIRE(choice.has_value());
    CHECK(choice->Picked == MCContentUpdater::MCPicked::Player);
}

/// <summary>
/// A change of the HD art that fails says so in a player's words, with the button that tries again: it showed the
/// failure's own text, a file's path cut off at the panel's edge (the 2X art of an unpublished build, 20 Nov playtest).
/// </summary>
TEST_CASE_ISOLATED("game: HD OPTIONS says a failed HD art download in a player's words, GET trying again")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCHostedRelease release("hd-options-art-size-failed");
    AddTwoX(release);
    release.Machine = BigMachine;
    UpdateToRelease2(release);
    MCUpdaterScope scope(release, false);
    REQUIRE(MCTestGame::StartLogistics());
    const std::shared_ptr<MCPrefsScreen> prefs = OpenHdOptions();

    // The 2X art's archive gone from the release's host, as a build's not yet published: 2X, asked and taken, fails.
    std::error_code error;
    REQUIRE(std::filesystem::remove(release.Host.Path() / "hd2x-2.zip", error));
    REQUIRE(MCRemadeTest::ClickChoice(*prefs, HdArtSizeRow, 1));
    Answer(std::format("Download the 2x HD art ({})?", MCUpdateWork::SizeText(TerrainAt2x.size() + Palette.size())),
           true);
    REQUIRE(ScreenFramesUntil(MCStage::Failed));
    ScreenFrames();
    CHECK_EQ(Line(*prefs, HdPackRow), "The download failed. Please try again.");
    CHECK_EQ(HdPackButton(*prefs), "Get");
}

/// <summary>
/// HD that a start couldn't put in, another copy of the game running from the folder (one left out of sight in another
/// Wine prefix: the fork's issue 5), says so, with RESTART to try again: it said the download failed, and GET failed
/// again, the change being ready already.
/// </summary>
TEST_CASE_ISOLATED("game: HD OPTIONS says another copy of the game kept HD out at the start, RESTART trying again")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCHostedRelease release("hd-options-copy-running");
    UpdateToRelease2(release);
    ChangeSets(release, WithoutHd);

    {
        MCUpdaterScope scope(release, false);
        MCUpdater::ChooseHd(true);
        REQUIRE(FramesUntil([] { return MCUpdater::HdPack().Stage == MCStage::Ready; }));
    }

    MCUpdater::NoteCopyRunningAtStart();
    MCUpdaterScope scope(release, false);
    REQUIRE(MCTestGame::StartLogistics());
    const std::shared_ptr<MCPrefsScreen> prefs = OpenHdOptions();
    REQUIRE(ScreenFramesUntil(MCStage::Ready));
    ScreenFrames();
    CHECK(release.Armed());
    CHECK_EQ(Line(*prefs, HdPackRow), "Another copy of the game is running. Close it, then restart.");
    CHECK_EQ(HdPackButton(*prefs), "Restart");
}

TEST_CASE_ISOLATED("game: HD OPTIONS' REMOVE asks first, then RESTART takes HD out")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCHostedRelease release("hd-options-remove");
    UpdateToRelease2(release);
    MCUpdaterScope scope(release, false);
    REQUIRE(MCTestGame::StartLogistics());
    const std::shared_ptr<MCPrefsScreen> prefs = OpenHdOptions();
    CHECK_EQ(Line(*prefs, HdPackRow), std::format("{}, installed.", MCUpdateWork::SizeText(Terrain().size())));
    REQUIRE_EQ(HdPackButton(*prefs), "Remove");

    // Asked first: CANCEL keeps it.
    REQUIRE(MCRemadeTest::Press(*prefs, HdPackRow));
    Answer("Remove the HD pack?", false);
    CHECK(MCUpdater::HdPack().Chosen);
    CHECK(!MCUpdater::Working());

    // REMOVE: it goes at the restart.
    REQUIRE(MCRemadeTest::Press(*prefs, HdPackRow));
    Answer("Remove the HD pack?", true);
    CHECK(!MCUpdater::HdPack().Chosen);
    REQUIRE(ScreenFramesUntil(MCStage::Ready));
    ScreenFrames();
    CHECK_EQ(Line(*prefs, HdPackRow), "Restart the game to remove it.");
    CHECK_EQ(HdPackButton(*prefs), "Restart");
}

namespace
{
    /// <summary>The words of the first change the remade UPDATE's notes list; empty without one.</summary>
    std::string FirstNote(const MCUpdateScreen& update)
    {
        Rml::Element* list = MCRemadeTest::Find(update, "note-list");
        REQUIRE(list != nullptr);
        Rml::ElementList notes;
        list->GetElementsByClassName(notes, "note");

        if (notes.empty() || notes.front()->GetNumChildren() == 0)
        {
            return {};
        }

        const Rml::Element* words = notes.front()->GetChild(notes.front()->GetNumChildren() - 1);
        return Rml::StringUtilities::DecodeRml(words->GetInnerRML());
    }
}

TEST_CASE_ISOLATED("game: the art a program installed alone came for shows its download from its first bytes: the main "
                   "menu's foot says it beside UPDATE, and UPDATE's page what's in of the whole with the version and "
                   "notes, no INSTALL or SKIP; then RESTART")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCHostedRelease release("due-page");
    NoteRelease2Due(release);
    const auto stall = std::make_shared<MCGate>();
    MCUpdaterScope scope(release, false, [host = release.Host.Path(), stall]
                         { return std::make_unique<MCStallingSource>(host, stall); });
    REQUIRE(MCTestGame::StartLogistics());
    const uint64_t inHand =
        std::filesystem::file_size(release.Host.Path() / "patches" / "terrain-1-2.hdiff") + uint64_t{SendBytes};
    REQUIRE(FramesUntil(
        [&]
        {
            MCTestGame::RunFrame(1.0f / 15.0f);
            return stall->Reached && MCUpdater::Status().Received == inHand;
        }));
    REQUIRE(MCTestGame::FinishChanges());
    ScreenFrames();

    // The main menu's foot says it, UPDATE lit beside it from its first bytes (SPEC-install-and-updates.md's Forced
    // art), a bare "Update" (the art alone names no release to update to); its page shows the download under way,
    // nothing to answer.
    REQUIRE(MCMainMenuScreens::MainOnTop());
    CHECK(MCRemadeTest::Visible(MCTestGuest::Panel(MCMainPanel::Main), "art"));
    REQUIRE(MCRemadeTest::Visible(MCTestGuest::Panel(MCMainPanel::Main), "update"));
    MCTestGuest::ClickOn(MCMainPanel::Main, "update");
    REQUIRE(MCTestGame::FinishChanges());
    const std::shared_ptr<MCUpdateScreen> update = MCRemadeTest::OnTop<MCUpdateScreen>();
    REQUIRE(update != nullptr);
    ScreenFrames();
    CHECK_EQ(MCRemadeTest::Words(*update, "status"),
             std::format("Downloading: {} of {}.", MCUpdateWork::SizeText(inHand),
                         MCUpdateWork::SizeText(UpdateBytes(release))));
    CHECK_EQ(MCUpdater::Status().Version, std::format("{} ({})", ReleaseVersion, RunningBuild));
    CHECK_EQ(MCRemadeTest::Words(*update, "version"), std::format("Version {}", ReleaseVersion));
    CHECK_EQ(FirstNote(*update), std::string(ReleaseNotes));
    CHECK(!MCRemadeTest::Visible(*update, "act"));
    CHECK(!(MCRemadeTest::Visible(*update, "second") && MCRemadeTest::Words(*update, "second") == "Skip"));

    // In and checked: RESTART.
    stall->Open = true;
    REQUIRE(FramesUntil(
        [&]
        {
            MCTestGame::RunFrame(1.0f / 15.0f);
            return Stage() == MCStage::Ready;
        }));
    ScreenFrames();
    CHECK(release.Armed());
    CHECK_EQ(MCRemadeTest::Words(*update, "status"),
             std::format("Version {} is in. Restart to play it.", ReleaseVersion));
    CHECK(MCRemadeTest::Visible(*update, "act"));
    CHECK_EQ(MCRemadeTest::Words(*update, "act"), "Restart");
}

namespace
{
    /// <summary>
    /// What the remade main menu's foot and a lobby's room's line say of the new HD art a program installed alone came
    /// for: what's in of the whole, then that it's in.
    /// </summary>
    constexpr std::string_view FootArtDownloading = "HD art: {}";
    constexpr std::string_view FootArtIn = "New HD art is in";

    /// <summary>The foot's UPDATE for that art alone: it names no release.</summary>
    constexpr std::string_view FootBareUpdate = "Update";

    /// <summary>The notice at a mission's briefing or in a match's room: while that art downloads, then once it's in.</summary>
    constexpr std::string_view DueArtDownloadingNotice =
        "The new HD art is still downloading. Until you restart with it, the game shows the old art.";
    constexpr std::string_view DueArtReadyNotice =
        "The new HD art is ready. Until you restart with it, the game shows the old art.";
    /// <summary>The notice once that art's download is stopped (STOP), as the main menu's foot says.</summary>
    constexpr std::string_view DueArtStoppedNotice =
        "The new HD art's download is stopped. Until it's in and you restart, the game shows the old art.";
    constexpr std::string_view FootArtStopped = "HD art stopped at {}";

    /// <summary>Release 9's full HD art as a download's whole: the widest figures the line writes.</summary>
    constexpr uint64_t ReleaseNineHdBytes = 7'400'000'000;

    /// <summary>The port the room's test hosts its lobby game on.</summary>
    constexpr uint16_t DueRoomPort = 28961;

    /// <summary>Runs the game's frames, and the updater's with them, until <paramref name="done"/>; false if it never is.</summary>
    bool GameFramesUntil(const std::function<bool()>& done)
    {
        return FramesUntil(
            [&]
            {
                MCTestGame::RunFrame(1.0f / 15.0f);
                return done();
            });
    }

    /// <summary>Two seconds of the game's frames: a screen change's wipe settles.</summary>
    void SettleScreen()
    {
        constexpr int32_t frames = 30;

        for (int32_t frame = 0; frame < frames; frame++)
        {
            MCTestGame::RunFrame(1.0f / 15.0f);
        }
    }

    /// <summary>The release's files, its zip's download stalled from its first bytes until <paramref name="stall"/> opens.</summary>
    MCUpdater::MCSourceMaker StallAt(const MCHostedRelease& release, const std::shared_ptr<MCGate>& stall)
    {
        return [host = release.Host.Path(), stall] { return std::make_unique<MCStallingSource>(host, stall); };
    }

    /// <summary>What's in when the download stalls (<see cref="StallAt"/>): the terrain's patch and the zip's first bytes.</summary>
    uint64_t StalledBytes(const MCHostedRelease& release)
    {
        return std::filesystem::file_size(release.Host.Path() / "patches" / "terrain-1-2.hdiff") + uint64_t{SendBytes};
    }

    /// <summary>The remade main menu's foot's <paramref name="id"/> (version, art, restart, update): its words while it shows, else none.</summary>
    std::string FootWords(const char* id)
    {
        const MCMainMenuScreen& main = MCTestGuest::Panel(MCMainPanel::Main);
        return MCRemadeTest::Visible(main, id) ? MCRemadeTest::Words(main, id) : std::string();
    }

    /// <summary>
    /// Whether the foot's art line could say <paramref name="words"/> beside what else the foot shows: the version line
    /// gives up the room it has past its words.
    /// </summary>
    bool FootFits(std::string_view words)
    {
        const MCMainMenuScreen& main = MCTestGuest::Panel(MCMainPanel::Main);
        Rml::Element* art = MCTestGuest::ElementOf(main, "art");
        Rml::Element* version = MCTestGuest::ElementOf(main, "version");
        REQUIRE(art != nullptr);
        REQUIRE(version != nullptr);
        const int wider = Rml::ElementUtilities::GetStringWidth(art, std::string(words)) -
                          Rml::ElementUtilities::GetStringWidth(art, MCRemadeTest::Words(main, "art"));
        const float spare =
            version->GetBox().GetSize(Rml::BoxArea::Content).x -
            static_cast<float>(Rml::ElementUtilities::GetStringWidth(version, MCRemadeTest::Words(main, "version")));
        return static_cast<float>(wider) <= spare;
    }

    /// <summary>
    /// The menus' screen on top, <paramref name="screen"/> (main_menu, room), laid out with nothing spilling or cut and
    /// every text over the floor at the frames' windows, as tests/RemadeDialogTests.cpp checks a dialog (with
    /// <c>--shots</c> each saved as <c>&lt;screen&gt;_&lt;name&gt;_WxH</c>).
    /// </summary>
    void CheckLaidOutAtFrames(std::string_view screen, std::string_view name)
    {
        const MCRmlLayer& layer = MCMenusPictures::GameMenus().Menus();
        MCDisplay& display = *MCInput::Display();

        for (const MCMenusPictures::MCWindowSize& window : MCMenusPictures::FrameWindows)
        {
            REQUIRE(MCMenusPictures::SetWindowPixels(display, window.Width, window.Height));
            ScreenFrames();
            const std::string where = std::format("{} {} at {}x{}: ", screen, name, window.Width, window.Height);
            CHECK_EQ(where + MCRmlChecks::BoxProblems(layer.Context()) +
                         MCRmlChecks::Illegible(layer.Context(), layer.Unit()),
                     where);
            MCScreenInput::SaveWindowShot(std::format("{}_{}_{}x{}", screen, name, window.Width, window.Height));
        }
    }

    /// <summary>The main menu laid out at the frames' windows (<see cref="CheckLaidOutAtFrames"/>).</summary>
    void CheckFootLaidOut(std::string_view name)
    {
        CheckLaidOutAtFrames("main_menu", name);
    }

    /// <summary>
    /// Whether the room's update line could say <paramref name="words"/>: the room's foot gives it the room between LEAVE
    /// and what stands right of it (the space before the line).
    /// </summary>
    bool RoomLineFits(const MCRoomScreen& room, std::string_view words)
    {
        Rml::Element* line = MCTestGuest::ElementOf(room, "update");
        REQUIRE(line != nullptr);
        Rml::Element* space = line->GetPreviousSibling();
        REQUIRE(space != nullptr);
        const int wider = Rml::ElementUtilities::GetStringWidth(line, std::string(words)) -
                          Rml::ElementUtilities::GetStringWidth(line, room.Seen().UpdateLine);
        return static_cast<float>(wider) <= space->GetBox().GetSize(Rml::BoxArea::Content).x;
    }
}

TEST_CASE_ISOLATED("game: while the new HD art a program installed alone came for downloads, the remade main menu's "
                   "foot says how much of it is in, beside the version line, with a bare UPDATE (it names no release) "
                   "opening UPDATE's page")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCHostedRelease release("due-foot");
    NoteRelease2Due(release);
    const auto stall = std::make_shared<MCGate>();
    MCUpdaterScope scope(release, false, StallAt(release, stall));
    REQUIRE(MCTestGame::StartLogistics());
    const uint64_t inHand = StalledBytes(release);
    REQUIRE(GameFramesUntil([&] { return stall->Reached && MCUpdater::Status().Received == inHand; }));
    REQUIRE(MCTestGame::FinishChanges());
    ScreenFrames();
    REQUIRE(MCMainMenuScreens::MainOnTop());
    CHECK(MCUpdater::DueArtAlone());

    // What's in of the whole, in the whole's unit, UPDATE lit beside it; release 9's whole fits there too.
    CHECK_EQ(FootWords("version"), std::format("Redux HD {}", ReleaseOf(RunningShown)));
    CHECK_EQ(FootWords("art"), std::format(FootArtDownloading, MCUpdateWork::CountText(inHand, UpdateBytes(release))));
    CHECK_EQ(FootWords("restart"), "");
    CHECK_EQ(FootWords("update"), FootBareUpdate);
    CHECK(FootFits(std::format(FootArtDownloading, MCUpdateWork::CountText(ReleaseNineHdBytes, ReleaseNineHdBytes))));
    CheckFootLaidOut("art_downloading");

    // UPDATE opens its page: the download's meter and STOP.
    MCTestGuest::ClickOn(MCMainPanel::Main, "update");
    REQUIRE(MCTestGame::FinishChanges());
    const std::shared_ptr<MCUpdateScreen> page = MCRemadeTest::OnTop<MCUpdateScreen>();
    REQUIRE(page != nullptr);
    CHECK(MCRemadeTest::Visible(*page, "meter"));
    CHECK_EQ(MCRemadeTest::Words(*page, "second"), "Stop");
    stall->Open = true;
}

TEST_CASE_ISOLATED("game: once the download of the new HD art a program installed alone came for failed, the remade "
                   "main menu's foot shows the bare UPDATE alone, its page saying why with RETRY")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    // Every download cut off, as a lost connection does.
    MCHostedRelease release("due-foot-failed");
    NoteRelease2Due(release);
    MCUpdaterScope scope(release, false, [host = release.Host.Path()] { return std::make_unique<MCCutSource>(host); });
    REQUIRE(MCTestGame::StartLogistics());
    REQUIRE(GameFramesUntil([] { return Stage() == MCStage::Failed; }));
    REQUIRE(MCTestGame::FinishChanges());
    ScreenFrames();
    REQUIRE(MCMainMenuScreens::MainOnTop());
    CHECK(MCUpdater::DueArtAlone());

    CHECK_EQ(FootWords("version"), std::format("Redux HD {}", ReleaseOf(RunningShown)));
    CHECK_EQ(FootWords("art"), "");
    CHECK_EQ(FootWords("restart"), "");
    CHECK_EQ(FootWords("update"), FootBareUpdate);
    CheckFootLaidOut("art_failed");

    MCTestGuest::ClickOn(MCMainPanel::Main, "update");
    REQUIRE(MCTestGame::FinishChanges());
    const std::shared_ptr<MCUpdateScreen> page = MCRemadeTest::OnTop<MCUpdateScreen>();
    REQUIRE(page != nullptr);
    CHECK(MCRemadeTest::Words(*page, "status").starts_with("The update failed: "));
    CHECK_EQ(MCRemadeTest::Words(*page, "act"), "Retry");
}

TEST_CASE_ISOLATED("game: once the new HD art a program installed alone came for is in, the remade main menu's foot "
                   "says so with RESTART, which starts the game again with it, the next start skipping the intro")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCHostedRelease release("due-foot-in");
    NoteRelease2Due(release);
    MCUpdaterScope scope(release, false);
    REQUIRE(MCTestGame::StartLogistics());
    REQUIRE(GameFramesUntil([] { return Stage() == MCStage::Ready; }));
    REQUIRE(MCTestGame::FinishChanges());
    ScreenFrames();
    REQUIRE(MCMainMenuScreens::MainOnTop());
    CHECK(release.Armed());

    CHECK_EQ(FootWords("version"), std::format("Redux HD {}", ReleaseOf(RunningShown)));
    CHECK_EQ(FootWords("art"), FootArtIn);
    CHECK_EQ(FootWords("restart"), "Restart");
    CHECK_EQ(FootWords("update"), "");
    CheckFootLaidOut("art_in");

    // RESTART: the update goes in as the game quits and starts again, its next start skipping the intro.
    MCTestGuest::ClickOn(MCMainPanel::Main, "restart");
    ScreenFrames();
    CHECK(Stage() == MCStage::Installing);
    CHECK_EQ(*scope.Quits, 1);
    CHECK(MCUpdater::RestartWanted());
    CHECK(MCIntroNote::TakeAtStart(MCTestGame::UserFolder(), MCRejoinNote::Now()));
    CHECK_EQ(FootWords("art"), FootArtIn);
    CHECK_EQ(FootWords("restart"), "");
}

TEST_CASE_ISOLATED("game: with a release due besides the new HD art a program installed alone came for, the remade "
                   "main menu's foot keeps that release's UPDATE beside the art's line, downloading and in; RESTART is "
                   "then UPDATE's page's")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    // Release 3 out, past release 2 whose art is due: it brings the art, and is a release of its own.
    MCHostedRelease release("due-foot-later");
    NoteRelease2Due(release);
    release.Publish(2, 3, RunningBuild);
    const auto stall = std::make_shared<MCGate>();
    MCUpdaterScope scope(release, false, StallAt(release, stall));
    REQUIRE(MCTestGame::StartLogistics());
    const uint64_t inHand = StalledBytes(release);
    REQUIRE(GameFramesUntil([&] { return stall->Reached && MCUpdater::Status().Received == inHand; }));
    REQUIRE(MCTestGame::FinishChanges());
    ScreenFrames();
    REQUIRE(MCMainMenuScreens::MainOnTop());
    CHECK(MCUpdater::DueArt());
    CHECK(!MCUpdater::DueArtAlone());

    const std::string update = std::format("Update to {}", ReleaseVersion);
    CHECK_EQ(FootWords("art"), std::format(FootArtDownloading, MCUpdateWork::CountText(inHand, UpdateBytes(release))));
    CHECK_EQ(FootWords("restart"), "");
    CHECK_EQ(FootWords("update"), update);
    CHECK(FootFits(std::format(FootArtDownloading, MCUpdateWork::CountText(ReleaseNineHdBytes, ReleaseNineHdBytes))));
    CheckFootLaidOut("art_downloading_release");

    // In: the art's line, the release's UPDATE still beside it; the foot has no room for RESTART too (the version line,
    // the art's line, RESTART and UPDATE run past it at every window), so RESTART is UPDATE's page's, putting the
    // release and the art in together.
    stall->Open = true;
    REQUIRE(GameFramesUntil([] { return Stage() == MCStage::Ready; }));
    ScreenFrames();
    CHECK_EQ(FootWords("version"), std::format("Redux HD {}", ReleaseOf(RunningShown)));
    CHECK_EQ(FootWords("art"), FootArtIn);
    CHECK_EQ(FootWords("restart"), "");
    CHECK_EQ(FootWords("update"), update);
    CheckFootLaidOut("art_in_release");

    // UPDATE opens the release's page, with its RESTART.
    MCTestGuest::ClickOn(MCMainPanel::Main, "update");
    REQUIRE(MCTestGame::FinishChanges());
    const std::shared_ptr<MCUpdateScreen> page = MCRemadeTest::OnTop<MCUpdateScreen>();
    REQUIRE(page != nullptr);
    CHECK_EQ(MCRemadeTest::Words(*page, "act"), "Restart");
}

TEST_CASE_ISOLATED("game: a mission's briefing says once a run, the new HD art a program installed alone came for in "
                   "and waiting for its restart, that the game shows the old art until then")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCHostedRelease release("due-briefing");
    NoteRelease2Due(release);
    MCUpdaterScope scope(release, false);
    REQUIRE(MCTestGame::StartLogistics());
    REQUIRE(GameFramesUntil([] { return Stage() == MCStage::Ready; }));
    SettleScreen();
    MCMenuDialog& dialog = *GlobalLog()->Message;

    // Not on the main menu, whose line says it.
    CHECK(!dialog.IsShowing());

    // The campaign's first briefing, as its mission starts: the notice.
    NewCampaign();
    SettleScreen();
    REQUIRE(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
    REQUIRE(dialog.IsShowing());
    CHECK_EQ(dialog.Text, std::string(DueArtReadyNotice));
    MCScreenInput::SaveShot("art due notice 0 briefing", MCScreenInput::ScreenHash());
    // Its OK: the remade briefing shows it as a remade dialog (MCReusableDialog::SayOverRemade), which Enter answers.
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    SettleScreen();
    CHECK(!dialog.IsShowing());

    // Once a run: the briefing shown again from the main menu, it doesn't show again.
    GlobalLog()->SetUpMainScreen();
    SettleScreen();
    ReturnToGame();
    SettleScreen();
    REQUIRE(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
    CHECK(!dialog.IsShowing());
}

/// <summary>
/// The new HD art's download stopped at the main menu (UPDATE's STOP), a mission's briefing's notice says it's stopped,
/// as the main menu's foot does, not that it's still downloading (STOP keeps the download's stage).
/// </summary>
TEST_CASE_ISOLATED("game: after STOP, a mission's briefing says the new HD art's download is stopped, as the main "
                   "menu's foot does")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCHostedRelease release("due-stopped");
    NoteRelease2Due(release);
    const auto stall = std::make_shared<MCGate>();
    MCUpdaterScope scope(release, false, StallAt(release, stall));
    REQUIRE(MCTestGame::StartLogistics());
    const uint64_t inHand = StalledBytes(release);
    REQUIRE(GameFramesUntil([&] { return stall->Reached && MCUpdater::Status().Received == inHand; }));
    REQUIRE(MCUpdater::CanStopDownload());
    MCUpdater::StopDownload();
    stall->Open = true;
    SettleScreen();
    REQUIRE(MCUpdater::DownloadStopped());
    CHECK_EQ(FootWords("art"),
             std::format(FootArtStopped, MCUpdateWork::CountText(MCUpdater::Status().Received, UpdateBytes(release))));
    MCMenuDialog& dialog = *GlobalLog()->Message;
    CHECK(!dialog.IsShowing());

    NewCampaign();
    SettleScreen();
    REQUIRE(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
    REQUIRE(dialog.IsShowing());
    CHECK_EQ(dialog.Text, std::string(DueArtStoppedNotice));
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    SettleScreen();
    CHECK(!dialog.IsShowing());
}

TEST_CASE_ISOLATED("game: a match's room says once, as the player hosts it, that the game shows the old HD art while "
                   "the new art a program installed alone came for downloads; the notice closes as the match begins; "
                   "the room's line says the main menu's foot's words")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCHostedRelease release("due-room");
    NoteRelease2Due(release);
    const auto stall = std::make_shared<MCGate>();
    MCUpdaterScope scope(release, false, StallAt(release, stall));
    REQUIRE(MCTestGame::StartLobby(std::format("-host -port {} -player BOB", DueRoomPort)));
    const uint64_t inHand = StalledBytes(release);
    REQUIRE(GameFramesUntil([&] { return stall->Reached && MCUpdater::Status().Received == inHand; }));
    ScreenFrames();
    MCMenuDialog& dialog = *GlobalLog()->Message;
    REQUIRE(MCMenuScreens::Top() == MCMenuScreens::Room());
    REQUIRE(dialog.IsShowing());
    CHECK_EQ(dialog.Text, std::string(DueArtDownloadingNotice));

    // The room's own line says it too, in the main menu's foot's words, release 9's whole fitting the room's foot.
    const MCGuiHandle<MCRoomScreen> room = RoomScreen();
    REQUIRE(room);
    CHECK_EQ(room->Seen().UpdateLine,
             std::format(FootArtDownloading, MCUpdateWork::CountText(inHand, UpdateBytes(release))));
    CHECK(RoomLineFits(
        *room, std::format(FootArtDownloading, MCUpdateWork::CountText(ReleaseNineHdBytes, ReleaseNineHdBytes))));
    CheckLaidOutAtFrames("room", "art_downloading");
    MCScreenInput::SaveShot("art due notice 1 room", MCScreenInput::ScreenHash());

    // The match begins: the notice closes by itself, holding nothing up, and isn't shown again.
    MultiPlayer()->InLogistics = true;
    ScreenFrames();
    CHECK(!dialog.IsShowing());
    MultiPlayer()->InLogistics = false;
    ScreenFrames();
    CHECK(!dialog.IsShowing());

    // In: the room's line says so, as the foot does.
    stall->Open = true;
    REQUIRE(GameFramesUntil([] { return Stage() == MCStage::Ready; }));
    ScreenFrames();
    CHECK_EQ(room->Seen().UpdateLine, FootArtIn);
    CheckLaidOutAtFrames("room", "art_in");
}

TEST_CASE_ISOLATED("game: a copy with no release due says nothing of new HD art: the main menu's line names the "
                   "version found and downloading, and a mission's briefing shows no notice")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCHostedRelease release("due-none");
    const auto stall = std::make_shared<MCGate>();
    MCUpdaterScope scope(release, false, StallAt(release, stall));
    REQUIRE(MCTestGame::StartLogistics());
    REQUIRE(GameFramesUntil([] { return Stage() == MCStage::Found; }));
    ScreenFrames();
    CHECK_EQ(UpdateLineText(), std::format("VERSION {} ({}) IS OUT", ReleaseVersion, RunningBuild));

    // INSTALL: the player's download, named by its version.
    MCUpdater::Answer(MCAnswer::Install);
    REQUIRE(GameFramesUntil([&] { return stall->Reached.load(); }));
    ScreenFrames();
    CHECK(Stage() == MCStage::Downloading);
    CHECK_EQ(UpdateLineText(), std::format("DOWNLOADING VERSION {} ({})", ReleaseVersion, RunningBuild));

    NewCampaign();
    SettleScreen();
    REQUIRE(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
    CHECK(!GlobalLog()->Message->IsShowing());
}

TEST_CASE("updater: the art a program installed alone came for, without HD (the player took it out), is no new HD "
          "art: the line names the version downloading, then in")
{
    MCHostedRelease release("due-without-hd");
    NoteRelease2Due(release);
    REQUIRE(MCContentUpdater::Choose(*MakeDisk(), release.Game.Path(), WithoutHd, MCContentUpdater::MCPicked::Player)
                .has_value());
    std::vector<std::string> lines;
    MCUpdaterScope scope(release, false);
    MCUpdater::SetListener([&] { lines.push_back(UpdateLineText()); });
    MCUpdater::CheckAtStart();
    const bool ready = FramesUntil([] { return Stage() == MCStage::Ready; });
    MCUpdater::SetListener(nullptr);
    REQUIRE(ready);
    CHECK(std::ranges::find(lines, std::format("DOWNLOADING VERSION {} ({})", ReleaseVersion, RunningBuild)) !=
          lines.end());
    CHECK(std::ranges::none_of(lines, [](const std::string& line) { return line.starts_with("NEW HD ART"); }));
    CHECK_EQ(UpdateLineText(), std::format("VERSION {} ({}) IS IN", ReleaseVersion, RunningBuild));
}

namespace
{
    // Port-only (Redux HD's fan campaigns, SPEC-campaigns.md): a package's sets got (GET), stopped, removed and updated.

    constexpr std::string_view Dh42 = "dh42";
    constexpr std::string_view Prom = "prom";

    /// <summary>The sets with HD and dh42 got.</summary>
    const MCContentUpdater::MCSets WithDh42 = {"campaign:dh42", "campaign:dh42:hd", "game", "hd"};

    /// <summary>
    /// <paramref name="list"/> with the package <paramref name="id"/> at <paramref name="version"/> in place of any
    /// earlier one, as the release script lists it: its files and its HD each in a zip of their own, hosted at
    /// <paramref name="release"/>'s host; each file's bytes say its version.
    /// </summary>
    MCContentList::MCList WithPackage(const MCHostedRelease& release, MCContentList::MCList list, std::string_view id,
                                      std::string_view version)
    {
        const std::string folder = std::format("Campaigns/{}/", id);
        const std::string zips = std::format("campaign-{}-", id);
        std::erase_if(list.Files, [&](const MCContentList::MCFile& file) { return file.Path.starts_with(folder); });
        std::erase_if(list.Zips, [&](const MCContentList::MCZip& zip) { return zip.Name.starts_with(zips); });
        std::erase_if(list.Packages, [&](const MCContentList::MCPackage& package) { return package.Id == id; });

        const auto add = [&](const std::vector<std::pair<std::string, std::string>>& files, const std::string& set,
                             std::string_view kind)
        {
            const std::string name = std::format("{}{}{}.zip", zips, kind, version);
            const std::string zip = StoredZip(files);
            Write(release.Host.Path() / name, zip);
            list.Zips.push_back({name, zip.size(), MCSha256::Of(zip)});

            for (const auto& [path, bytes] : files)
            {
                list.Files.push_back(
                    {.Path = path, .Set = set, .Size = bytes.size(), .Sha256 = MCSha256::Of(bytes), .Zip = name});
            }
        };

        add({{folder + "campaign.json", std::format(R"({{"id": "{}", "version": "{}"}})", id, version)},
             {folder + "missions/m01.fit", std::format("{} mission one, {}", id, version)}},
            MCContentList::CampaignSet(id), "");
        add({{folder + "HD/briefing.hda", std::format("{} briefing art, {}", id, version)}},
            MCContentList::CampaignHdSet(id), "hd-");
        list.Packages.push_back(
            {.Id = std::string(id),
             .Version = std::string(version),
             .Name = std::format("Package {}", id),
             .Campaigns = {
                 {.Slot = "original", .Name = std::format("Campaign {}", id), .Authors = {"A fan"}, .Missions = 1}}});
        return list;
    }

    /// <summary>
    /// <paramref name="list"/> with the fan campaigns' shared HD at <paramref name="version"/> (its art in a zip of its
    /// own, hosted at <paramref name="release"/>'s host), and the packages <paramref name="needing"/> it marked so.
    /// </summary>
    MCContentList::MCList WithSharedHd(const MCHostedRelease& release, MCContentList::MCList list,
                                       std::string_view version, const std::vector<std::string_view>& needing)
    {
        constexpr std::string_view Path = "Campaigns/HD/maps/briefing.hda";
        const std::string name = std::format("campaigns-hd-{}.zip", version);
        const std::string art = std::format("shared map art, {}", version);
        std::erase_if(list.Files,
                      [](const MCContentList::MCFile& file) { return file.Set == MCContentList::CampaignsHdSet; });
        std::erase_if(list.Zips, [](const MCContentList::MCZip& zip) { return zip.Name.starts_with("campaigns-hd-"); });
        const std::string zip = StoredZip({{std::string(Path), art}});
        Write(release.Host.Path() / name, zip);
        list.Zips.push_back({name, zip.size(), MCSha256::Of(zip)});
        list.Files.push_back({.Path = std::string(Path),
                              .Set = std::string(MCContentList::CampaignsHdSet),
                              .Size = art.size(),
                              .Sha256 = MCSha256::Of(art),
                              .Zip = name});

        for (MCContentList::MCPackage& package : list.Packages)
        {
            package.SharedHd = std::ranges::find(needing, package.Id) != needing.end();
        }

        return list;
    }

    /// <summary>Release 2 hosted with the packages dh42 and prom, and the copy brought to it (neither got).</summary>
    void ToReleaseWithPackages(MCHostedRelease& release)
    {
        release.SetList(WithPackage(release, WithPackage(release, release.List, Dh42, "v1"), Prom, "v1"));
        UpdateToRelease2(release);
    }

    /// <summary>The package <paramref name="id"/>'s row as CAMPAIGNS shows it (REQUIREs it listed).</summary>
    MCUpdater::MCCampaignPackage Row(std::string_view id)
    {
        for (const MCUpdater::MCCampaignPackage& package : MCUpdater::CampaignPackages())
        {
            if (package.Id == id)
            {
                return package;
            }
        }

        FAIL("the package isn't listed");
        return {};
    }

    /// <summary>
    /// The game folder's files and folders but the update folder's and those in <c>Campaigns/</c>: the install's own,
    /// which a package's change never touches.
    /// </summary>
    std::map<std::string, std::string> InstallOwn(const std::filesystem::path& game)
    {
        std::map<std::string, std::string> contents = FolderContents(game);
        std::erase_if(contents, [](const auto& entry)
                      { return entry.first.starts_with("Redux update") || entry.first.starts_with("Campaigns"); });
        return contents;
    }

    /// <summary>The bytes <paramref name="release"/>'s list gives the package <paramref name="id"/>, its HD with it.</summary>
    uint64_t PackageBytes(const MCHostedRelease& release, std::string_view id)
    {
        const auto bytes = MCContentList::SetBytes(release.List);
        return bytes.at(MCContentList::CampaignSet(id)) + bytes.at(MCContentList::CampaignHdSet(id));
    }

    /// <summary>The fan campaign <paramref name="id"/> plays (MCFileSystem's campaign roots) for the scope's length.</summary>
    class MCCampaignPlays
    {
    public:
        MCCampaignPlays(const MCHostedRelease& release, std::string_view id)
        {
            MCFileSystem::SetCampaignRoots(release.Game.Path() / "Campaigns" / MCFileSystem::FromUtf8(id),
                                           release.User.Path() / "Campaigns" / MCFileSystem::FromUtf8(id));
        }

        ~MCCampaignPlays() { MCFileSystem::SetCampaignRoots({}, {}); }

        MCCampaignPlays(const MCCampaignPlays&) = delete;
        MCCampaignPlays& operator=(const MCCampaignPlays&) = delete;
    };
}

TEST_CASE("content updater: a package chosen comes by its own change, never with an update; an update keeps those the "
          "copy has, their HD with HD; a game before packages plans the sets kept as they are")
{
    MCHostedRelease release("campaign-wanted");
    const std::filesystem::path& game = release.Game.Path();
    ToReleaseWithPackages(release);
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    const auto record = [&]
    {
        const auto read = MCInstalled::Read(game);
        REQUIRE(read.has_value());
        return *read;
    };

    CHECK(record().Packages == release.List.Packages);
    REQUIRE(MCContentUpdater::Choose(*disk, game, {"game", "hd", "campaign:dh42"}).has_value());
    CHECK(MCContentUpdater::Wanted(release.Setup(), *disk, record()) == WithDh42);
    CHECK(MCContentUpdater::Wanted(release.Setup(), *disk, record(), MCContentUpdater::MCFor::Downloading) == WithHd);
    REQUIRE(MCContentUpdater::Choose(*disk, game, {"game", "campaign:dh42", "campaign:dh42:hd"}).has_value());
    const MCContentUpdater::MCSets withoutHd = {"campaign:dh42", "game"};
    CHECK(MCContentUpdater::Wanted(release.Setup(), *disk, record()) == withoutHd);

    ChangeSets(release, WithDh42);
    CHECK(InstalledSets(release) == WithDh42);
    CHECK(MCContentUpdater::Wanted(release.Setup(), *disk, record(), MCContentUpdater::MCFor::Downloading) == WithDh42);

    // As a game before packages plans an update: the sets kept, as they are, and a list it reads without "packages".
    // Every file of the package got is kept; none of a package not got is planned.
    const auto chosen = MCContentUpdater::Chosen(*disk, game);
    REQUIRE(chosen.has_value());
    CHECK(*chosen == WithDh42);
    MCContentList::MCList older = release.List;
    older.Packages.clear();
    MCContentFolder folder(game);
    const auto plan = MCContentPlan::Make(folder, record(), older, MCSha256::Of(release.ListText), *chosen);
    REQUIRE(plan.has_value());
    size_t packageFiles = 0;

    for (const MCContentPlan::MCStep& step : plan->Steps)
    {
        if (step.Path.starts_with("Campaigns/"))
        {
            packageFiles++;
            CHECK(step.Action == MCContentPlan::MCAction::Keep);
            CHECK(step.Path.starts_with("Campaigns/dh42/"));
        }
    }

    CHECK_EQ(packageFiles, size_t{3});
}

TEST_CASE("updater: GET on a fan campaign's package downloads it while the game plays and puts it in at once; REMOVE "
          "takes it out offline; the install's other files, another package, the player's saves and their own files in "
          "Campaigns/ stay as they were")
{
    MCHostedRelease release("campaign-get");
    const std::filesystem::path& game = release.Game.Path();
    ToReleaseWithPackages(release);
    const std::filesystem::path save = release.User.Path() / "Campaigns" / "dh42" / "saves" / "one.sav";
    Write(save, "the player's save");
    Write(game / "Campaigns" / "mine" / "own.fit", "the player's own file");
    const auto own = InstallOwn(game);
    const auto reachable = std::make_shared<std::atomic<bool>>(true);
    MCUpdaterScope scope(release, false,
                         [host = release.Host.Path(), reachable]() -> std::unique_ptr<MCContentStage::MCSource>
                         {
                             if (*reachable)
                             {
                                 return std::make_unique<MCFolderSource>(host);
                             }

                             return UnreachableSource();
                         });

    REQUIRE_EQ(MCUpdater::CampaignPackages().size(), size_t{2});
    const MCUpdater::MCCampaignPackage shown = Row(Dh42);
    CHECK_EQ(shown.Name, std::string("Package dh42"));
    CHECK_EQ(shown.Version, std::string("v1"));
    REQUIRE_EQ(shown.Campaigns.size(), size_t{1});
    CHECK_EQ(shown.Campaigns.front().Name, std::string("Campaign dh42"));
    CHECK_EQ(shown.Campaigns.front().Missions, uint64_t{1});
    CHECK(!shown.Installed);
    CHECK(!shown.Chosen);
    CHECK(shown.Stage == MCStage::None);
    CHECK_EQ(shown.Bytes, PackageBytes(release, Dh42));
    MCUpdater::CheckAtStart();
    REQUIRE(FramesUntilIdle());
    CHECK(Stage() == MCStage::None);

    const uint64_t revision = MCUpdater::Revision();
    MCUpdater::GetCampaign(Dh42);
    CHECK(MCUpdater::Revision() > revision);
    CHECK(Row(Dh42).Chosen);
    CHECK(Row(Dh42).Stage == MCStage::Downloading);
    CHECK(MCUpdater::HdPack().Stage == MCStage::None);
    REQUIRE(FramesUntil([] { return Row(Dh42).Installed; }));
    REQUIRE(FramesUntilIdle());
    CHECK(Row(Dh42).Stage == MCStage::None);
    CHECK(!Row(Prom).Installed);
    CHECK(!release.Armed());
    CHECK(StagingFree(game));
    CHECK_EQ(Read(game / "Campaigns" / "dh42" / "missions" / "m01.fit"), std::string("dh42 mission one, v1"));
    CHECK_EQ(Read(game / "Campaigns" / "dh42" / "HD" / "briefing.hda"), std::string("dh42 briefing art, v1"));
    CHECK(!std::filesystem::exists(game / "Campaigns" / "prom"));
    CHECK(InstalledSets(release) == WithDh42);
    CHECK(MCContentUpdater::Chosen(*MakeDisk(), game) == WithDh42);
    CHECK(InstallOwn(game) == own);

    // REMOVE with the host out of reach: planned from the record alone.
    *reachable = false;
    MCUpdater::RemoveCampaign(Dh42);
    CHECK(!Row(Dh42).Chosen);
    REQUIRE(FramesUntil([] { return !Row(Dh42).Installed; }));
    REQUIRE(FramesUntilIdle());
    CHECK(Row(Dh42).Stage == MCStage::None);
    CHECK(!std::filesystem::exists(game / "Campaigns" / "dh42" / "campaign.json"));
    CHECK(!std::filesystem::exists(game / "Campaigns" / "dh42" / "HD" / "briefing.hda"));
    CHECK(InstalledSets(release) == WithHd);
    CHECK(!release.Armed());
    CHECK_EQ(Read(save), std::string("the player's save"));
    CHECK_EQ(Read(game / "Campaigns" / "mine" / "own.fit"), std::string("the player's own file"));
    CHECK(InstallOwn(game) == own);
}

TEST_CASE("updater: a package's change waits for the next start (RESTART) while its campaign plays or another copy of "
          "the game runs, the game's lock held shared again; the start's swap puts it in")
{
    MCHostedRelease release("campaign-later");
    const std::filesystem::path& game = release.Game.Path();
    ToReleaseWithPackages(release);
    ChangeSets(release, WithDh42);

    {
        const MCCampaignPlays plays(release, Dh42);
        MCUpdaterScope scope(release, false);
        REQUIRE(Row(Dh42).Installed);
        MCUpdater::RemoveCampaign(Dh42);
        REQUIRE(FramesUntil([] { return Row(Dh42).Stage == MCStage::Ready; }));
        CHECK(Row(Dh42).Installed);
        CHECK(Row(Dh42).Hold == MCUpdater::MCHdHold::NextStart);
        CHECK(MCUpdater::CanRestartForCampaigns());
        CHECK(release.Armed());
        CHECK(std::filesystem::exists(game / "Campaigns" / "dh42" / "campaign.json"));

        // A GET now is kept for a later start.
        MCUpdater::GetCampaign(Prom);
        CHECK(Row(Prom).Chosen);
        CHECK(Row(Prom).Stage == MCStage::None);
        CHECK(Row(Prom).Hold == MCUpdater::MCHdHold::NextStart);
        CHECK(!MCUpdater::Working());
    }

    REQUIRE(MCContentSwap::Run(*MakeDisk(), game).Outcome == MCContentSwap::MCOutcome::Swapped);
    CHECK(!std::filesystem::exists(game / "Campaigns" / "dh42" / "campaign.json"));

    // Another copy runs: prom's GET (kept) waits for the next start too, and the game's lock is held shared again.
    const std::unique_ptr<MCUpdateLock> ours = MCUpdateLock::Open(game, MCUpdateLock::GameLock);
    const std::unique_ptr<MCUpdateLock> other = MCUpdateLock::Open(game, MCUpdateLock::GameLock);
    REQUIRE(ours->TryShared());
    REQUIRE(other->TryShared());

    {
        MCUpdaterScope scope(release, false);
        MCUpdater::SetGameLock(*ours);
        CHECK(Row(Prom).Chosen);
        CHECK(!Row(Prom).Installed);
        MCUpdater::CheckAtStart();
        REQUIRE(FramesUntil([] { return Row(Prom).Stage == MCStage::Ready; }));
        CHECK(!Row(Prom).Installed);
        CHECK(release.Armed());
        CHECK(!std::filesystem::exists(game / "Campaigns" / "prom"));
        other->Release();
        const std::unique_ptr<MCUpdateLock> third = MCUpdateLock::Open(game, MCUpdateLock::GameLock);
        CHECK(!third->TryExclusive());
        MCUpdater::SetGameLock(std::nullopt);
    }

    ours->Release();
    REQUIRE(MCContentSwap::Run(*MakeDisk(), game).Outcome == MCContentSwap::MCOutcome::Swapped);
    CHECK_EQ(Read(game / "Campaigns" / "prom" / "missions" / "m01.fit"), std::string("prom mission one, v1"));
    const MCContentUpdater::MCSets withProm = {"campaign:prom", "campaign:prom:hd", "game", "hd"};
    CHECK(InstalledSets(release) == withProm);
}

namespace
{
    /// <summary>The game's file roots set to <paramref name="game"/>'s and <paramref name="user"/>'s for the scope's length.</summary>
    class MCRootsScope
    {
    public:
        MCRootsScope(const std::filesystem::path& game, const std::filesystem::path& user)
            : _Game(MCFileSystem::GameRoot()), _User(MCFileSystem::UserRoot())
        {
            MCFileSystem::SetGameRoot(game);
            MCFileSystem::SetUserRoot(user);
        }

        ~MCRootsScope()
        {
            MCFileSystem::SetGameRoot(_Game);
            MCFileSystem::SetUserRoot(_User);
        }

        MCRootsScope(const MCRootsScope&) = delete;
        MCRootsScope& operator=(const MCRootsScope&) = delete;

    private:
        std::filesystem::path _Game;
        std::filesystem::path _User;
    };

    /// <summary>CAMPAIGNS' row of the package <paramref name="id"/>'s first campaign (REQUIREs it listed).</summary>
    MCMainMenuModel::MCCampaignEntry CampaignRow(std::string_view id)
    {
        for (const MCMainMenuModel::MCCampaignEntry& entry : MCMainMenuModel::Campaigns().Campaigns)
        {
            if (entry.Package == id)
            {
                return entry;
            }
        }

        FAIL("the package's campaign isn't listed");
        return {};
    }
}

/// <summary>
/// Port-only (SPEC-campaigns.md's CAMPAIGNS): a package's row as the updater takes it through GET, STOP, RESUME and
/// REMOVE, which CAMPAIGNS' actions call: not got by its size, downloading, stopped, got (its campaign.json naming its
/// campaign, as a real package's does) with REMOVE, then gone again.
/// </summary>
TEST_CASE("updater: CAMPAIGNS shows a package through GET, STOP, RESUME and REMOVE, its row at each stage")
{
    using MCPackageStage = MCMainMenuModel::MCPackageStage;
    MCHostedRelease release("campaign-rows");
    const std::filesystem::path& game = release.Game.Path();
    ToReleaseWithPackages(release);
    const auto gate = std::make_shared<MCGate>();
    MCUpdaterScope scope(release, false,
                         [host = release.Host.Path(), gate] { return std::make_unique<MCHeldSource>(host, gate); });
    MCTestContextScope context;
    context.Context().SetFiles(std::make_unique<MCDiskFileSource>());
    const MCRootsScope roots(game, release.User.Path());

    CHECK(CampaignRow(Dh42).Stage == MCPackageStage::NotGot);
    CHECK_EQ(CampaignRow(Dh42).Name, std::string("Campaign dh42"));
    CHECK_EQ(CampaignRow(Dh42).Status,
             std::format("{} to download", MCUpdateWork::SizeText(PackageBytes(release, Dh42))));

    MCUpdater::GetCampaign(Dh42);
    REQUIRE(FramesUntil([&] { return gate->Reached.load(); }));
    MCUpdater::Frame();
    CHECK(CampaignRow(Dh42).Stage == MCPackageStage::Downloading);
    MCUpdater::StopCampaign(Dh42);
    CHECK(CampaignRow(Dh42).Stage == MCPackageStage::Stopped);
    gate->Open = true;
    MCUpdater::ResumeCampaign(Dh42);
    REQUIRE(FramesUntil([] { return Row(Dh42).Installed; }));
    REQUIRE(FramesUntilIdle());

    // Got: a real package's campaign.json names its campaign (this one's names none, so the game would leave it out).
    Write(game / "Campaigns" / "dh42" / "campaign.json", R"({"id": "dh42", "version": "v1", "name": "Package dh42 v1",
        "campaigns": [{"slot": "original", "name": "Campaign dh42", "missions": 1}]})");
    CHECK(CampaignRow(Dh42).Stage == MCPackageStage::Got);
    CHECK(CampaignRow(Dh42).Removable);

    MCMainMenuModel::RemovePackage(std::string(Dh42));
    // Its change under way: its row removing, its campaign not started meanwhile (the change of sets checks the
    // campaign in play as it begins).
    CHECK(CampaignRow(Dh42).Stage == MCPackageStage::Removing);
    CHECK(!MCFanCampaign::Change(std::string(Dh42)));
    REQUIRE(FramesUntil([] { return !Row(Dh42).Installed; }));
    REQUIRE(FramesUntilIdle());
    CHECK(CampaignRow(Dh42).Stage == MCPackageStage::NotGot);
    CHECK(!std::filesystem::exists(game / "Campaigns" / "dh42" / "campaign.json"));
}

TEST_CASE(
    "updater: REMOVE of a package whose file the game still holds open (an archive, a track streaming) leaves "
    "the package whole and goes in at the next start on Windows, which can't move an open file; at once elsewhere")
{
    MCHostedRelease release("campaign-open");
    const std::filesystem::path& game = release.Game.Path();
    ToReleaseWithPackages(release);
    ChangeSets(release, WithDh42);
    const std::filesystem::path mission = game / "Campaigns" / "dh42" / "missions" / "m01.fit";
    const auto own = InstallOwn(game);

    {
        // Opened as the game opens its archives (no sharing for a delete or a move on Windows).
        std::optional<std::ifstream> held(std::in_place, mission, std::ios::binary);
        REQUIRE(held->is_open());
        MCUpdaterScope scope(release, false);
        REQUIRE(Row(Dh42).Installed);
        MCUpdater::RemoveCampaign(Dh42);
        REQUIRE(FramesUntilIdle());
#ifdef _WIN32
        // The swap put the package back whole and kept the change staged: RESTART puts it in.
        CHECK(Row(Dh42).Installed);
        CHECK(Row(Dh42).Stage == MCStage::Ready);
        CHECK(MCUpdater::CanRestartForCampaigns());
        CHECK(release.Armed());
        CHECK_EQ(Read(mission), std::string("dh42 mission one, v1"));
        CHECK_EQ(Read(game / "Campaigns" / "dh42" / "HD" / "briefing.hda"), std::string("dh42 briefing art, v1"));
        CHECK(InstalledSets(release) == WithDh42);
#else
        CHECK(!Row(Dh42).Installed);
        CHECK(Row(Dh42).Stage == MCStage::None);
        CHECK(!release.Armed());
#endif
        held.reset();
    }

    // The next start's swap, its files closed (none on the platforms that moved them at once).
    const MCContentSwap::MCResult swapped = MCContentSwap::Run(*MakeDisk(), game);
    CHECK(swapped.Error.empty());
    CHECK(!std::filesystem::exists(mission));
    CHECK(!std::filesystem::exists(game / "Campaigns" / "dh42" / "campaign.json"));
    CHECK(InstalledSets(release) == WithHd);
    CHECK(InstallOwn(game) == own);
}

TEST_CASE("updater: STOP holds a package's download where it is until RESUME; REMOVE while one downloads calls its GET "
          "off, what it downloaded gone")
{
    MCHostedRelease release("campaign-stop");
    const std::filesystem::path& game = release.Game.Path();
    ToReleaseWithPackages(release);
    const auto gate = std::make_shared<MCGate>();
    MCUpdaterScope scope(release, false,
                         [host = release.Host.Path(), gate] { return std::make_unique<MCHeldSource>(host, gate); });

    MCUpdater::GetCampaign(Dh42);
    REQUIRE(FramesUntil([&] { return gate->Reached.load(); }));
    MCUpdater::Frame();
    CHECK(Row(Dh42).Stage == MCStage::Downloading);
    CHECK(Row(Dh42).Expected > 0);
    MCUpdater::StopCampaign(Dh42);
    CHECK(Row(Dh42).Stopped);
    REQUIRE(FramesUntilIdle());
    SomeFrames();
    CHECK(!MCUpdater::Working());
    CHECK(Row(Dh42).Stage == MCStage::Downloading);
    CHECK(Row(Dh42).Stopped);
    CHECK(!Row(Dh42).Installed);

    gate->Open = true;
    MCUpdater::ResumeCampaign(Dh42);
    CHECK(!Row(Dh42).Stopped);
    CHECK(MCUpdater::Working());
    REQUIRE(FramesUntil([] { return Row(Dh42).Installed; }));
    REQUIRE(FramesUntilIdle());

    gate->Open = false;
    gate->Reached = false;
    MCUpdater::GetCampaign(Prom);
    REQUIRE(FramesUntil([&] { return gate->Reached.load(); }));
    const std::filesystem::path download = game / "Redux update" / "download";
    const std::filesystem::path staged = game / "Redux update" / "staged";
    Write(download / "campaign-prom-v1.zip", "half the zip");
    MCUpdater::RemoveCampaign(Prom);
    CHECK(!Row(Prom).Chosen);
    REQUIRE(FramesUntilIdle());
    CHECK(Row(Prom).Stage == MCStage::None);
    CHECK(!Row(Prom).Installed);
    CHECK(Row(Dh42).Installed);
    CHECK(!std::filesystem::exists(download));
    CHECK(!std::filesystem::exists(staged));
    CHECK(!release.Armed());
    CHECK(StagingFree(game));
    CHECK(InstalledSets(release) == WithDh42);
}

TEST_CASE("updater: GET with an update shown gets the package from the release installed and puts it in, then shows "
          "the update again, which brings the package's new version")
{
    MCHostedRelease release("campaign-update");
    const std::filesystem::path& game = release.Game.Path();
    ToReleaseWithPackages(release);
    // Release 3: dh42 at v2, and a new mission of the game's.
    MCContentList::MCList three = WithPackage(release, release.List, Dh42, "v2");
    three.Release = 3;
    const std::string mission = "release three";
    const std::string zip = StoredZip({{"data/missions/three.fit", mission}});
    Write(release.Host.Path() / "update-3.zip", zip);
    three.Zips.push_back({"update-3.zip", zip.size(), MCSha256::Of(zip)});
    three.Files.push_back({.Path = "data/missions/three.fit",
                           .Set = "game",
                           .Size = mission.size(),
                           .Sha256 = MCSha256::Of(mission),
                           .Zip = "update-3.zip"});
    release.SetList(std::move(three), 2, 3);

    {
        MCUpdaterScope scope(release, false);
        CheckUntilFound(scope, std::nullopt);
        MCUpdater::GetCampaign(Dh42);
        CHECK(Stage() == MCStage::None);
        CHECK(Row(Dh42).Stage == MCStage::Downloading);
        REQUIRE(FramesUntil([] { return Row(Dh42).Installed; }));
        CHECK_EQ(Read(game / "Campaigns" / "dh42" / "missions" / "m01.fit"), std::string("dh42 mission one, v1"));
        REQUIRE(FramesUntil([] { return Stage() == MCStage::Found; }));
        MCUpdater::Answer(MCAnswer::Install);
        REQUIRE(FramesUntil([] { return Stage() == MCStage::Ready; }));
    }

    REQUIRE(MCContentSwap::Run(*MakeDisk(), game).Outcome == MCContentSwap::MCOutcome::Swapped);
    CHECK_EQ(Read(game / "Campaigns" / "dh42" / "missions" / "m01.fit"), std::string("dh42 mission one, v2"));
    CHECK_EQ(Read(game / "Campaigns" / "dh42" / "HD" / "briefing.hda"), std::string("dh42 briefing art, v2"));
    CHECK_EQ(Read(game / "data" / "missions" / "three.fit"), mission);
    CHECK(!std::filesystem::exists(game / "Campaigns" / "prom"));
    const auto record = MCInstalled::Read(game);
    REQUIRE(record.has_value());
    CHECK_EQ(record->Release, uint64_t{3});
    CHECK(record->Sets == WithDh42);
    const auto package = std::ranges::find(record->Packages, Dh42, &MCContentList::MCPackage::Id);
    REQUIRE(package != record->Packages.end());
    CHECK_EQ(package->Version, std::string("v2"));
}

TEST_CASE("updater: a package chosen that the release installed doesn't list holds no update back: its choice is "
          "recorded, and the update found is shown, not put aside for it again and again")
{
    MCHostedRelease release("campaign-unlisted");
    const std::filesystem::path& game = release.Game.Path();
    ToReleaseWithPackages(release);
    // sets.json written by hand, or by a copy of another release: a package this one never had.
    const MCContentUpdater::MCSets withUnlisted = {"campaign:gone", "game", "hd"};
    REQUIRE(MCContentUpdater::Choose(*MakeDisk(), game, withUnlisted).has_value());
    MCContentList::MCList three = release.List;
    three.Release = 3;
    const std::string mission = "release three";
    const std::string zip = StoredZip({{"data/missions/three.fit", mission}});
    Write(release.Host.Path() / "update-3.zip", zip);
    three.Zips.push_back({"update-3.zip", zip.size(), MCSha256::Of(zip)});
    three.Files.push_back({.Path = "data/missions/three.fit",
                           .Set = "game",
                           .Size = mission.size(),
                           .Sha256 = MCSha256::Of(mission),
                           .Zip = "update-3.zip"});
    release.SetList(std::move(three), 2, 3);

    MCUpdaterScope scope(release, false);
    CheckUntilFound(scope, std::nullopt);
    CHECK(!FramesUntil([] { return Stage() != MCStage::Found || MCUpdater::Working(); }, std::chrono::seconds(1)));
    CHECK(Stage() == MCStage::Found);
    CHECK(!Row(Dh42).Chosen);
    const auto record = MCInstalled::Read(game);
    REQUIRE(record.has_value());
    CHECK(record->Sets.contains("campaign:gone"));
    CHECK(std::ranges::none_of(MCUpdater::CampaignPackages(),
                               [](const MCUpdater::MCCampaignPackage& row) { return row.Id == "gone"; }));
}

TEST_CASE("updater: the fan campaigns' shared HD comes in with the first package got that needs it, the copy having "
          "HD, and goes with the last one removed; a copy without HD, or packages that don't need it, never get it")
{
    MCHostedRelease release("campaign-shared");
    const std::filesystem::path& game = release.Game.Path();
    const std::filesystem::path shared = game / "Campaigns" / "HD" / "maps" / "briefing.hda";
    release.SetList(WithSharedHd(
        release, WithPackage(release, WithPackage(release, release.List, Dh42, "v1"), Prom, "v1"), "v1", {Dh42, Prom}));
    UpdateToRelease2(release);

    // The sets a copy keeps: the shared HD with HD and a package needing it, never otherwise.
    const auto record = MCInstalled::Read(game);
    REQUIRE(record.has_value());
    const MCContentUpdater::MCSets noHd = {"campaign:dh42", "game"};
    const MCContentUpdater::MCSets withDh42AndShared = {"campaign:dh42", "campaign:dh42:hd", "campaigns:hd", "game",
                                                        "hd"};
    const MCContentUpdater::MCSets sharedAlone = {"campaigns:hd", "game", "hd"};
    CHECK(MCContentUpdater::WithCampaignsHd(noHd, *record) == noHd);
    CHECK(MCContentUpdater::WithCampaignsHd(WithDh42, *record) == withDh42AndShared);
    CHECK(MCContentUpdater::WithCampaignsHd(sharedAlone, *record) == WithHd);

    MCUpdaterScope scope(release, false);
    MCUpdater::CheckAtStart();
    REQUIRE(FramesUntilIdle());
    MCUpdater::GetCampaign(Dh42);
    REQUIRE(FramesUntil([] { return Row(Dh42).Installed; }));
    REQUIRE(FramesUntilIdle());
    CHECK(!release.Armed());
    CHECK_EQ(Read(shared), std::string("shared map art, v1"));
    CHECK(InstalledSets(release) == withDh42AndShared);
    CHECK(MCContentUpdater::Chosen(*MakeDisk(), game) == withDh42AndShared);

    MCUpdater::GetCampaign(Prom);
    REQUIRE(FramesUntil([] { return Row(Prom).Installed; }));
    REQUIRE(FramesUntilIdle());
    MCUpdater::RemoveCampaign(Dh42);
    REQUIRE(FramesUntil([] { return !Row(Dh42).Installed; }));
    REQUIRE(FramesUntilIdle());
    // Prometheus still needs it.
    CHECK_EQ(Read(shared), std::string("shared map art, v1"));
    CHECK(InstalledSets(release).contains("campaigns:hd"));

    MCUpdater::RemoveCampaign(Prom);
    REQUIRE(FramesUntil([] { return !Row(Prom).Installed; }));
    REQUIRE(FramesUntilIdle());
    CHECK(!std::filesystem::exists(shared));
    CHECK(InstalledSets(release) == WithHd);
    CHECK(!release.Armed());
    CHECK(Row(Prom).Stage == MCStage::None);
}

TEST_CASE("updater: the shared HD's change waits for the next start while the copy has a package the change leaves, "
          "whose campaign could start under its swap")
{
    MCHostedRelease release("campaign-shared-restart");
    const std::filesystem::path& game = release.Game.Path();
    const std::filesystem::path shared = game / "Campaigns" / "HD" / "maps" / "briefing.hda";
    release.SetList(WithSharedHd(
        release, WithPackage(release, WithPackage(release, release.List, Dh42, "v1"), Prom, "v1"), "v1", {Dh42}));
    UpdateToRelease2(release);
    const MCContentUpdater::MCSets withProm = {"campaign:prom", "campaign:prom:hd", "game", "hd"};
    const MCContentUpdater::MCSets withBoth = {
        "campaign:dh42", "campaign:dh42:hd", "campaign:prom", "campaign:prom:hd", "campaigns:hd", "game", "hd"};

    {
        MCUpdaterScope scope(release, false);
        MCUpdater::CheckAtStart();
        REQUIRE(FramesUntilIdle());
        // Prometheus needs none of it: in at once.
        MCUpdater::GetCampaign(Prom);
        REQUIRE(FramesUntil([] { return Row(Prom).Installed; }));
        REQUIRE(FramesUntilIdle());
        CHECK(InstalledSets(release) == withProm);

        // dh42 brings it, Prometheus could start meanwhile.
        MCUpdater::GetCampaign(Dh42);
        REQUIRE(FramesUntil([] { return Row(Dh42).Stage == MCStage::Ready; }));
        CHECK(!Row(Dh42).Installed);
        CHECK(MCUpdater::CanRestartForCampaigns());
        CHECK(release.Armed());
        CHECK(!std::filesystem::exists(shared));
    }

    REQUIRE(MCContentSwap::Run(*MakeDisk(), game).Outcome == MCContentSwap::MCOutcome::Swapped);
    CHECK_EQ(Read(shared), std::string("shared map art, v1"));
    CHECK(InstalledSets(release) == withBoth);

    // dh42 removed takes it out, Prometheus kept: at the next start too.
    {
        MCUpdaterScope scope(release, false);
        MCUpdater::RemoveCampaign(Dh42);
        REQUIRE(FramesUntil([] { return Row(Dh42).Stage == MCStage::Ready; }));
        CHECK(Row(Dh42).Installed);
        CHECK(std::filesystem::exists(shared));
    }

    REQUIRE(MCContentSwap::Run(*MakeDisk(), game).Outcome == MCContentSwap::MCOutcome::Swapped);
    CHECK(!std::filesystem::exists(shared));
    CHECK(InstalledSets(release) == withProm);
}

TEST_CASE(
    "updater: a package needing the shared HD before any is made has nothing more to get; a release that makes the "
    "packages a copy has need it, or need it no more, brings it or takes it out itself")
{
    MCHostedRelease release("campaign-shared-later");
    const std::filesystem::path& game = release.Game.Path();
    const std::filesystem::path shared = game / "Campaigns" / "HD" / "maps" / "briefing.hda";
    MCContentList::MCList two = WithPackage(release, WithPackage(release, release.List, Dh42, "v1"), Prom, "v1");
    std::ranges::find(two.Packages, Dh42, &MCContentList::MCPackage::Id)->SharedHd = true;
    release.SetList(std::move(two));
    UpdateToRelease2(release);
    // A later release, its list numbered so.
    const auto publish = [&](MCContentList::MCList list, uint64_t number)
    {
        list.Release = number;
        release.SetList(std::move(list), number - 1, number);
    };

    {
        MCUpdaterScope scope(release, false);
        MCUpdater::CheckAtStart();
        REQUIRE(FramesUntilIdle());
        MCUpdater::GetCampaign(Dh42);
        REQUIRE(FramesUntil([] { return Row(Dh42).Installed; }));
        REQUIRE(FramesUntilIdle());
        CHECK(Row(Dh42).Stage == MCStage::None);
        CHECK(!std::filesystem::exists(game / "Campaigns" / "HD"));
        CHECK(InstalledSets(release).contains("campaigns:hd"));
        MCUpdater::GetCampaign(Prom);
        REQUIRE(FramesUntil([] { return Row(Prom).Installed; }));
        REQUIRE(FramesUntilIdle());
    }

    // Each release after is installed as UPDATE offers it.
    const auto installed = [&](uint64_t number, MCContentList::MCList list)
    {
        publish(std::move(list), number);

        {
            MCUpdaterScope scope(release, false);
            CheckUntilFound(scope, std::nullopt);
            MCUpdater::Answer(MCAnswer::Install);
            REQUIRE(FramesUntil([] { return Stage() == MCStage::Ready; }));
        }

        REQUIRE(MCContentSwap::Run(*MakeDisk(), game).Outcome == MCContentSwap::MCOutcome::Swapped);
    };

    // Release 3 makes the shared HD, and Prometheus need it too.
    installed(3, WithSharedHd(release, release.List, "v1", {Dh42, Prom}));
    CHECK_EQ(Read(shared), std::string("shared map art, v1"));

    // Release 4 makes it needed by neither, release 5 by Prometheus alone: each takes it out, or brings it again.
    installed(4, WithSharedHd(release, release.List, "v1", {}));
    CHECK(!std::filesystem::exists(shared));
    CHECK(!InstalledSets(release).contains("campaigns:hd"));
    installed(5, WithSharedHd(release, release.List, "v2", {Prom}));
    CHECK_EQ(Read(shared), std::string("shared map art, v2"));
    CHECK(InstalledSets(release).contains("campaigns:hd"));

    // Nothing more to change at the next start.
    MCUpdaterScope scope(release, false);
    MCUpdater::CheckAtStart();
    REQUIRE(FramesUntilIdle());
    CHECK(!release.Armed());
    CHECK(!MCUpdater::Working());
}

TEST_CASE("updater: a release's definitive packages come with the next update to a copy without them and with a new "
          "install, their HD and the shared HD with HD; an add-on comes with neither")
{
    MCHostedRelease release("campaign-definitive");
    const std::filesystem::path& game = release.Game.Path();
    const std::filesystem::path mission = game / "Campaigns" / "dh42" / "missions" / "m01.fit";
    MCContentList::MCList list = WithSharedHd(
        release, WithPackage(release, WithPackage(release, release.List, Dh42, "v1"), Prom, "v1"), "v1", {Dh42, Prom});
    std::ranges::find(list.Packages, Dh42, &MCContentList::MCPackage::Id)->Definitive = true;
    release.SetList(std::move(list));
    const MCContentUpdater::MCSets withDh42AndShared = {"campaign:dh42", "campaign:dh42:hd", "campaigns:hd", "game",
                                                        "hd"};

    // Release 1 had none: the update to release 2 brings dh42, and the copy keeps it.
    UpdateToRelease2(release);
    CHECK(InstalledSets(release) == withDh42AndShared);
    CHECK_EQ(Read(mission), std::string("dh42 mission one, v1"));
    CHECK(std::filesystem::exists(game / "Campaigns" / "HD" / "maps" / "briefing.hda"));
    CHECK(!std::filesystem::exists(game / "Campaigns" / "prom"));

    {
        MCFolderSource source(release.Host.Path());
        const auto change = MCContentUpdater::CheckSets(release.Setup(), *MakeDisk(), source);
        REQUIRE(change.has_value());
        CHECK(!change->has_value());
    }

    {
        MCUpdaterScope scope(release, false);
        CHECK(Row(Dh42).Definitive);
        CHECK(Row(Dh42).Chosen);
        CHECK(Row(Dh42).Installed);
        CHECK(!Row(Prom).Definitive);
        CHECK(!Row(Prom).Chosen);
        CHECK(!MCUpdater::Working());
    }

    // A new install, with the installer's answer HD or not.
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    MCFolderSource source(release.Host.Path());

    for (const auto& [chosen, installed] : {std::pair{WithHd, withDh42AndShared},
                                            std::pair{WithoutHd, MCContentUpdater::MCSets{"campaign:dh42", "game"}}})
    {
        std::filesystem::remove_all(game);
        std::filesystem::create_directories(game);
        REQUIRE(MCContentUpdater::Choose(*disk, game, chosen).has_value());
        REQUIRE(MCContentUpdater::Install(release.Setup(), *disk, source, GoOn).has_value());
        REQUIRE(MCContentSwap::Run(*disk, game).Outcome == MCContentSwap::MCOutcome::Swapped);
        CHECK(InstalledSets(release) == installed);
        CHECK_EQ(Read(mission), std::string("dh42 mission one, v1"));
        CHECK(!std::filesystem::exists(game / "Campaigns" / "prom"));
    }
}

TEST_CASE("updater: a definitive package the player took out stays out through later releases and HD OPTIONS' "
          "changes, until GET brings it back; updates then keep it")
{
    MCHostedRelease release("campaign-definitive-removed");
    const std::filesystem::path& game = release.Game.Path();
    const std::filesystem::path mission = game / "Campaigns" / "dh42" / "missions" / "m01.fit";
    // The hosted list with dh42 at version, definitive, as release number.
    const auto publish = [&](std::string_view version, uint64_t number)
    {
        MCContentList::MCList list = WithPackage(release, release.List, Dh42, version);
        std::ranges::find(list.Packages, Dh42, &MCContentList::MCPackage::Id)->Definitive = true;
        list.Release = number;
        release.SetList(std::move(list), number - 1, number);
    };

    // The copy's taken out packages, as kept.
    const auto removed = [&]
    {
        const auto choice = MCContentUpdater::Choice(*MakeDisk(), game);
        REQUIRE(choice.has_value());
        return choice->Removed;
    };

    // The release hosted, checked and put in place.
    const auto update = [&]
    {
        MCFolderSource source(release.Host.Path());
        const auto offer = MCContentUpdater::Check(release.Setup(), *MakeDisk(), source);
        REQUIRE(offer.has_value());
        REQUIRE(offer->has_value());
        PutInPlace(release, **offer);
    };

    publish("v1", 2);
    UpdateToRelease2(release);
    REQUIRE(std::filesystem::exists(mission));

    {
        MCUpdaterScope scope(release, false);
        MCUpdater::RemoveCampaign(Dh42);
        REQUIRE(FramesUntil([] { return !Row(Dh42).Installed; }));
        REQUIRE(FramesUntilIdle());
        CHECK(!Row(Dh42).Chosen);
        CHECK(Row(Dh42).Definitive);
    }

    CHECK(!std::filesystem::exists(mission));
    CHECK(removed() == MCContentUpdater::MCPackageIds{"dh42"});
    // HD OPTIONS' choice keeps it.
    REQUIRE(MCContentUpdater::Choose(*MakeDisk(), game, WithHd).has_value());
    CHECK(removed() == MCContentUpdater::MCPackageIds{"dh42"});

    // Release 3 changes dh42: it stays out.
    publish("v2", 3);
    update();
    CHECK(!std::filesystem::exists(mission));
    CHECK(!InstalledSets(release).contains("campaign:dh42"));

    // GET brings it back, as release 3 has it, and it's taken out no more.
    {
        MCUpdaterScope scope(release, false);
        MCUpdater::GetCampaign(Dh42);
        REQUIRE(FramesUntil([] { return Row(Dh42).Installed; }));
        REQUIRE(FramesUntilIdle());
        CHECK(Row(Dh42).Chosen);
    }

    CHECK_EQ(Read(mission), std::string("dh42 mission one, v2"));
    CHECK(removed().empty());

    publish("v3", 4);
    update();
    CHECK_EQ(Read(mission), std::string("dh42 mission one, v3"));
}

TEST_CASE("updater: a package's download that can't reach the host fails as Unreachable on its row alone; GET tries "
          "again (RETRY)")
{
    MCHostedRelease release("campaign-retry");
    const std::filesystem::path& game = release.Game.Path();
    ToReleaseWithPackages(release);
    const auto reachable = std::make_shared<std::atomic<bool>>(false);
    MCUpdaterScope scope(release, false,
                         [host = release.Host.Path(), reachable]() -> std::unique_ptr<MCContentStage::MCSource>
                         {
                             if (*reachable)
                             {
                                 return std::make_unique<MCFolderSource>(host);
                             }

                             return UnreachableSource();
                         });

    MCUpdater::GetCampaign(Dh42);
    REQUIRE(FramesUntil([] { return Row(Dh42).Stage == MCStage::Failed; }));
    CHECK_EQ(static_cast<int>(Row(Dh42).Failure), static_cast<int>(MCUpdateWork::MCFailureKind::Unreachable));
    CHECK(Row(Dh42).Chosen);
    CHECK(Row(Prom).Stage == MCStage::None);
    CHECK(MCUpdater::HdPack().Stage == MCStage::None);
    CHECK(Stage() == MCStage::None);
    CHECK(StagingFree(game));

    *reachable = true;
    MCUpdater::GetCampaign(Dh42);
    CHECK(Row(Dh42).Stage == MCStage::Downloading);
    REQUIRE(FramesUntil([] { return Row(Dh42).Installed; }));
    CHECK(Row(Dh42).Stage == MCStage::None);
}

namespace
{
    /// <summary>How long the trial's tool waits for a step's work: a real package over http, a real copy's hashes.</summary>
    constexpr std::chrono::seconds TrialWait{600};

    /// <summary>A package's row as the tool prints it.</summary>
    std::string Shown(const MCUpdater::MCCampaignPackage& row)
    {
        return std::format("{} {} ({} bytes): {}{}, stage {}, {} of {} bytes", row.Id, row.Version, row.Bytes,
                           row.Installed ? "installed" : "not installed", row.Chosen ? ", chosen" : "",
                           static_cast<int>(row.Stage), row.Received, row.Expected);
    }
}

/// <summary>
/// Tool, for a trial (tools/release/trial/campaign_trial.sh): <c>--campaign-step get:&lt;id&gt;|update|remove:&lt;id&gt;
/// --campaign-game &lt;game folder&gt; --campaign-user &lt;user folder&gt; --campaign-build &lt;build&gt; --content-host
/// &lt;http address&gt; --root-key &lt;base64&gt;</c> takes a fan campaign's package through one step as CAMPAIGNS and
/// UPDATE do, with the game's own updater (main/MCUpdater.h), against a release the release script made, hosted on this
/// machine (serve.py): the start's check, then GET (in at once), INSTALL on the update found and the next start's swap,
/// or REMOVE. It holds the game's lock as a running game does, and runs as the build given. Prints what it did.
/// </summary>
TEST_CASE_ISOLATED("tool: --campaign-step takes a fan campaign's package through GET, an update or REMOVE")
{
    const std::optional<std::string_view> step = MCTest::Option("campaign-step");

    if (!step.has_value())
    {
        return;
    }

    const std::optional<std::string_view> gameOption = MCTest::Option("campaign-game");
    const std::optional<std::string_view> userOption = MCTest::Option("campaign-user");
    const std::optional<std::string_view> buildOption = MCTest::Option("campaign-build");
    const std::optional<std::string_view> hostOption = MCTest::Option("content-host");
    const std::optional<std::string_view> rootOption = MCTest::Option("root-key");
    REQUIRE(gameOption.has_value());
    REQUIRE(userOption.has_value());
    REQUIRE(buildOption.has_value());
    REQUIRE(hostOption.has_value());
    REQUIRE(rootOption.has_value());
    const std::optional<MCSignedFile::MCPublicKey> root = MCSignedFile::KeyFromBase64(*rootOption);
    REQUIRE(root.has_value());
    uint64_t build = 0;
    REQUIRE(std::from_chars(buildOption->data(), buildOption->data() + buildOption->size(), build).ec == std::errc());
    const std::filesystem::path game = MCFileSystem::FromUtf8(*gameOption);
    const MCContentUpdater::MCSetup setup{.GameFolder = game,
                                          .UserFolder = MCFileSystem::FromUtf8(*userOption),
                                          .RootKeys = {*root},
                                          .Platform = "mac",
                                          .RunningBuild = build,
                                          .RunningVersion = std::format("trial ({})", build)};
    const std::unique_ptr<MCUpdateLock> lock = MCUpdateLock::Open(game, MCUpdateLock::GameLock);
    REQUIRE(lock != nullptr);
    REQUIRE(lock->TryShared());
    MCUpdater::SetContent(setup,
                          [host = std::string(*hostOption)]() -> std::unique_ptr<MCContentStage::MCSource>
                          {
                              auto made = MCHttpSource::Make(host, MCMakeHttpGet);

                              if (!made)
                              {
                                  std::cout << std::format("  {}\n", made.error());
                                  return nullptr;
                              }

                              return std::move(*made);
                          });
    MCUpdater::SetGameLock(*lock);
    const auto row = [](std::string_view id)
    {
        const auto& packages = MCUpdater::CampaignPackages();
        const auto found = std::ranges::find(packages, id, &MCUpdater::MCCampaignPackage::Id);
        REQUIRE(found != packages.end());
        return *found;
    };

    const auto start = std::chrono::steady_clock::now();
    const auto seconds = [&]
    { return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(); };
    MCUpdater::CheckAtStart();

    if (*step == "update")
    {
        REQUIRE(FramesUntil([] { return Stage() == MCStage::Found || !MCUpdater::Working(); }, TrialWait));
        REQUIRE(Stage() == MCStage::Found);
        std::cout << std::format("  update found: {}, {} bytes ({:.1f} s)\n", MCUpdater::Status().Version,
                                 MCUpdater::Status().Expected, seconds());
        MCUpdater::Answer(MCAnswer::Install);
        REQUIRE(FramesUntil([] { return Stage() == MCStage::Ready || Stage() == MCStage::Failed; }, TrialWait));
        std::cout << std::format("  {} ({:.1f} s)\n", Stage() == MCStage::Ready ? "ready" : MCUpdater::Status().Error,
                                 seconds());
        REQUIRE(Stage() == MCStage::Ready);
        MCUpdater::SetGameLock(std::nullopt);
        MCUpdater::ClearContent();
        lock->Release();
        // The next start's swap, as RESTART's.
        const MCContentSwap::MCResult swapped = MCContentSwap::Run(*MakeDisk(), game);
        REQUIRE(swapped.Outcome == MCContentSwap::MCOutcome::Swapped);
        std::cout << std::format("  swapped in at the next start ({:.1f} s)\n", seconds());
    }
    else
    {
        REQUIRE(FramesUntil([] { return !MCUpdater::Working(); }, TrialWait));
        const bool get = step->starts_with("get:");
        REQUIRE((get || step->starts_with("remove:")));
        const std::string_view id = step->substr(step->find(':') + 1);
        std::cout << std::format("  before: {}\n", Shown(row(id)));

        if (get)
        {
            MCUpdater::GetCampaign(id);
        }
        else
        {
            MCUpdater::RemoveCampaign(id);
        }

        REQUIRE(FramesUntil([] { return !MCUpdater::Working(); }, TrialWait));
        const MCUpdater::MCCampaignPackage after = row(id);
        std::cout << std::format("  after {}: {} ({:.1f} s)\n", get ? "GET" : "REMOVE", Shown(after), seconds());
        CHECK(after.Installed == get);
        CHECK(after.Stage == MCStage::None);
        MCUpdater::SetGameLock(std::nullopt);
        MCUpdater::ClearContent();
    }

    const auto record = MCInstalled::Read(game);
    REQUIRE(record.has_value());
    std::string sets;

    for (const std::string& set : record->Sets)
    {
        sets += (sets.empty() ? "" : ", ") + set;
    }

    std::cout << std::format("  installed: release {}, sets {}\n", record->Release, sets);
}
