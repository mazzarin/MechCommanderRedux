#include "stdafx.h"
#include "main/MCUpdater.h"
#include "network/MCIntroNote.h"
#include "network/MCRejoinNote.h"
#include "platform/MCInput.h"
#include "platform/MCFileSystem.h"
#include "update/MCContentList.h"
#include "update/MCContentSwap.h"
#include "update/MCContentUpdater.h"
#include "update/MCInstalled.h"
#include "update/MCReleaseFile.h"
#include "update/MCUpdateDisk.h"
#include "update/MCUpdateLock.h"
#include "update/MCUpdateWork.h"

#include <atomic>
#include <thread>

namespace
{
    using MCContentUpdater::MCOffer;
    using MCUpdater::MCAnswer;
    using MCUpdater::MCStage;

    /// <summary>
    /// The most a version, its notes and an error may hold: they come from outside the game (the feed,
    /// release.json), so a broken one stays small.
    /// </summary>
    constexpr size_t MaxVersionLength = 40;
    constexpr size_t MaxNotesLength = 8192;
    constexpr size_t MaxErrorLength = 300;
    /// <summary>How often the program's install, held for a match's mission, looks whether the mission has ended.</summary>
    constexpr std::chrono::milliseconds MissionLook{250};

    /// <summary>
    /// <paramref name="text"/> with only what the game's fonts write (printable ASCII, and newlines when
    /// <paramref name="newlines"/>; a tab is a space), cut at <paramref name="maxLength"/>.
    /// </summary>
    std::string Printable(std::string_view text, size_t maxLength, bool newlines)
    {
        std::string kept;

        for (const char c : text)
        {
            if (kept.size() >= maxLength)
            {
                break;
            }

            if (c == '\t')
            {
                kept += ' ';
            }
            else if ((c == '\n' && newlines) || (c >= ' ' && c <= '~'))
            {
                kept += c;
            }
        }

        return kept;
    }

    /// <summary>The content's updater's steps, finer than the stages the page shows.</summary>
    enum class MCStep : uint8_t
    {
        /// <summary>Nothing under way.</summary>
        Idle,
        /// <summary>The check runs: release.json read, the content planned.</summary>
        CheckingContent,
        /// <summary>The program's backend looks for the build release.json gives this copy.</summary>
        CheckingProgram,
        /// <summary>The update is shown: the player answers.</summary>
        Offered,
        /// <summary>The content stages.</summary>
        StagingContent,
        /// <summary>The content is staged; the program downloads.</summary>
        DownloadingProgram,
        /// <summary>
        /// The program is in (or there's none): the content is armed on the work's thread, the program's ready answer
        /// held until it is.
        /// </summary>
        ArmingContent,
        /// <summary>An update with nothing to fetch goes in unasked.</summary>
        ArmingQuietly,
        /// <summary>Both halves armed: RESTART or quitting installs them.</summary>
        Armed,
        /// <summary>Installing, or failed: nothing more this run.</summary>
        Finished,
        /// <summary>The sets the player chose (HD OPTIONS) are planned, staged and armed, with no update.</summary>
        ChangingSets,
        /// <summary>The change of sets goes in at the next start: nothing more this run.</summary>
        SetsArmed,
    };

    /// <summary>INSTALL after a failure: the fresh check looks for the update, then it installs once found.</summary>
    enum class MCAgain : uint8_t
    {
        /// <summary>No INSTALL waits.</summary>
        No,
        /// <summary>The fresh check runs (the page shows the download).</summary>
        Looking,
        /// <summary>Found: it installs at the next frame.</summary>
        Found,
    };

    /// <summary>
    /// The content's work off the main thread (a check, staging, arming, the HD pack's change): its progress and end,
    /// read each frame. It ends with the update found, when it looked for one, or what failed.
    /// </summary>
    using MCWorkResult = std::expected<std::optional<MCOffer>, std::string>;
    using MCContentWork = MCUpdateWork::MCWork<std::optional<MCOffer>>;
    using MCJob = std::function<MCWorkResult(MCUpdateWork::MCContext& context)>;

    std::unique_ptr<MCUpdater::MCBackend> Backend;
    MCUpdater::MCStatus Current;
    std::function<void()> Listener;
    /// <summary>Port-only (Redux HD): the changes told so far (<see cref="MCUpdater::Revision"/>).</summary>
    uint64_t Changes = 0;
    /// <summary>The start's check was made: once a run.</summary>
    bool CheckedAtStart = false;

    /// <summary>The content's updater: the copy, its host, where it is and the update offered.</summary>
    std::optional<MCContentUpdater::MCSetup> Content;
    MCUpdater::MCSourceMaker MakeSource;
    MCStep Step = MCStep::Idle;
    std::optional<MCOffer> Offer;
    /// <summary>The work under way.</summary>
    std::unique_ptr<MCContentWork> Work;
    /// <summary>Held from INSTALL until both halves are armed or it fails: one copy stages at a time.</summary>
    std::unique_ptr<MCUpdateLock> StagingLock;
    /// <summary>The HD pack as HD OPTIONS shows it.</summary>
    MCUpdater::MCHdPack Hd;
    /// <summary>
    /// The copy's record, read once as the content's updater is set: nothing changes it until the next start's swap,
    /// so HD OPTIONS never reads it again on the main thread.
    /// </summary>
    MCInstalled::MCRecord Record;
    /// <summary>The player chose again while the change of sets ran: it stops, then the new choice is planned.</summary>
    bool SetsChosenAgain = false;
    /// <summary>
    /// The program's backend was told to let its update go (LookAgain) and hasn't closed its session yet: a new look
    /// for the program waits for that (MCUpdater::Closed), so the old session's end isn't taken for the new one's.
    /// </summary>
    bool ProgramClosing = false;
    /// <summary>A match's mission plays: the content's downloads wait (<see cref="MCUpdater::PauseWork"/>).</summary>
    bool Paused = false;
    /// <summary>The player chose INSTALL after a failure (<see cref="MCAgain"/>).</summary>
    MCAgain InstallAgain = MCAgain::No;
    /// <summary>The download the pause stopped (staging or the change of sets), to go on with after it; none, Idle.</summary>
    MCStep PausedStep = MCStep::Idle;
    /// <summary>Port-only: the player's STOP on UPDATE holds the update's download as a match's mission does, until RESUME.</summary>
    bool PlayerStopped = false;
    /// <summary>The update's staging's failure (its kind and sizes), written on the work's thread before the work ends.</summary>
    std::shared_ptr<MCUpdateWork::MCFailure> StagingFailure;

    /// <summary>The input's quit: the game ends as if the player had closed it.</summary>
    void InputQuit()
    {
        MCInput::PostQuitMessage();
    }

    std::function<void()> QuitGame = InputQuit;
    bool RestartAfterQuit = false;
    /// <summary>Whether what the game starts outlives it (<see cref="MCUpdater::SetCanStartAgain"/>).</summary>
    bool StartsAgain = true;
    /// <summary>
    /// Whether a match's mission plays (<see cref="MCUpdater::PauseWork"/>), shared with the arming's thread: the
    /// program's install waits for the mission's end.
    /// </summary>
    const std::shared_ptr<std::atomic<bool>> MatchPlays = std::make_shared<std::atomic<bool>>(false);

    // TRIAL BUILD ONLY (release-trial; never merged): the player's part, unattended. An update found is installed
    // (INSTALL), one ready restarts the game (RESTART), and once the start's check leaves nothing to do the game quits,
    // so every run ends by itself.
    constexpr uint64_t TrialQuietMs = 20000;
    bool TrialInstalled = false;
    bool TrialRestarted = false;
    bool TrialQuit = false;
    uint64_t TrialQuietSince = 0;

    bool TrialBusy();
    void TrialPilot();

    /// <summary>Tells the listener <see cref="Current"/> changed.</summary>
    void Changed()
    {
        Changes++;

        if (Listener)
        {
            Listener();
        }
    }

    /// <summary>The program's backend looks for the build release.json gives this copy, told its entry there first.</summary>
    void CheckProgram()
    {
        if (const auto program = Offer->Release.Programs.find(Content->Platform);
            program != Offer->Release.Programs.end())
        {
            Backend->Offered(program->second);
        }

        Backend->Check(Offer->ProgramBuild);
    }

    /// <summary>Stops the work under way (its transfer cancelled at once) and waits for it.</summary>
    void StopWork()
    {
        if (Work == nullptr)
        {
            return;
        }

        Work->Stop();

        if (const MCWorkResult ended = Work->Join(); !ended)
        {
            SDL_Log("Updater: the work under way stopped: %s", ended.error().c_str());
        }

        Work.reset();
    }

    /// <summary>Forgets the content's update: back to nothing under way, the staging lock let go.</summary>
    void ResetContent()
    {
        StopWork();
        StagingLock.reset();
        Offer.reset();
        Step = MCStep::Idle;
        RestartAfterQuit = false;
        Hd = {};
        SetsChosenAgain = false;
        ProgramClosing = false;
        PausedStep = MCStep::Idle;
        PlayerStopped = false;
        InstallAgain = MCAgain::No;
    }

    /// <summary>Who chose the HD art's size, as the copy keeps it on <paramref name="disk"/> (the machine's without a choice kept).</summary>
    MCContentUpdater::MCPicked PickedOn(MCUpdateDisk& disk)
    {
        const std::optional<MCContentUpdater::MCChoice> choice = MCContentUpdater::Choice(disk, Content->GameFolder);
        return choice ? choice->Picked : MCContentUpdater::MCPicked::Machine;
    }

    /// <summary>
    /// What the copy has of the HD pack, from its record (<paramref name="known"/>, the one the start read; none: read
    /// here), kept, and the sets chosen.
    /// </summary>
    void ReadHd(MCOptionalRef<const MCInstalled::MCRecord> known)
    {
        const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();

        if (known)
        {
            Record = known->get();
        }
        else
        {
            const auto installed = MCInstalled::Read(*disk, Content->GameFolder);

            if (!installed)
            {
                SDL_Log("Updater: %s", installed.error().c_str());
            }

            Record = installed.value_or(MCInstalled::MCRecord{});
        }

        const MCContentUpdater::MCSets wanted = MCContentUpdater::Wanted(*Content, *disk, Record);
        Hd = {.Managed = true,
              .Installed = MCInstalled::Has(Record, Content->GameFolder, MCContentList::HdSet),
              .Chosen = wanted.contains(MCContentList::HdSet),
              .TwoX = Record.Sets.contains(MCContentList::Hd2xSet),
              .TwoXChosen = wanted.contains(MCContentList::Hd2xSet),
              .PlayerPicked = PickedOn(*disk) == MCContentUpdater::MCPicked::Player};

        if (const auto bytes = Record.SetBytes.find(MCContentList::HdSet); bytes != Record.SetBytes.end())
        {
            Hd.FullBytes = bytes->second;
        }

        if (const auto bytes = Record.SetBytes.find(MCContentList::Hd2xSet); bytes != Record.SetBytes.end())
        {
            Hd.TwoXBytes = bytes->second;
        }

        Hd.Bytes = Hd.TwoX && Hd.TwoXBytes != 0 ? Hd.TwoXBytes : Hd.FullBytes;
    }

    /// <summary>Whether the HD pack the player chose differs from the copy's: in or out, or its art's size.</summary>
    bool HdChangeWanted()
    {
        return Hd.Chosen != Hd.Installed || (Hd.Chosen && Hd.TwoXChosen != Hd.TwoX);
    }

    /// <summary>
    /// Runs <paramref name="job"/> (<paramref name="name"/> in the logs) on a thread of its own;
    /// <see cref="MCUpdater::Frame"/> picks up its end.
    /// </summary>
    void RunWork(std::string name, MCJob job)
    {
        StopWork();
        Work = std::make_unique<MCContentWork>(std::move(name), std::move(job));
    }

    /// <summary>
    /// A step failed: the page says why, and nothing more happens until the player chooses INSTALL again, when
    /// <paramref name="retry"/> (a fresh check first). Work still under way (the program's backend failing while the
    /// content stages) stops before the staging lock goes, so no copy stages beside it.
    /// </summary>
    void Fail(std::string_view error, bool retry = true, const MCUpdateWork::MCFailure& failure = {})
    {
        SDL_Log("Updater: %s failed: %s", Current.Version.c_str(), std::string(error).c_str());
        StopWork();
        StagingLock.reset();
        PausedStep = MCStep::Idle;
        PlayerStopped = false;
        Step = MCStep::Finished;
        Current.Stage = MCStage::Failed;
        Current.Error = Printable(error, MaxErrorLength, false);
        Current.Retry = retry;
        Current.Failure = failure.Kind;
        Current.NeededBytes = failure.BytesNeeded;
        Current.FreeBytes = failure.BytesNeeded - std::min(failure.BytesShort, failure.BytesNeeded);
        InstallAgain = MCAgain::No;
        Changed();
    }

    /// <summary>What the whole update downloads: the content and the program.</summary>
    uint64_t DownloadBytes()
    {
        return Offer->ContentBytes() + (Offer->ProgramBuild ? Offer->ProgramBytes : 0);
    }

    /// <summary>
    /// The update is shown, with what it brings and its size; after INSTALL again, it shows downloading and installs at
    /// the next frame.
    /// </summary>
    void ShowOffer()
    {
        const bool again = InstallAgain == MCAgain::Looking;
        InstallAgain = again ? MCAgain::Found : MCAgain::No;
        Step = MCStep::Offered;
        Current = {.Stage = again ? MCStage::Downloading : MCStage::Found,
                   .Version = Printable(Offer->ShownVersion(Content->RunningBuild), MaxVersionLength, false),
                   .Notes = Printable(Offer->Release.Notes, MaxNotesLength, true),
                   .Expected = DownloadBytes()};
        SDL_Log("Updater: %s is out (%llu bytes to download)", Current.Version.c_str(),
                static_cast<unsigned long long>(Current.Expected));
        Changed();
    }

    /// <summary>
    /// The update found is shown. One that comes by itself (a program below the lowest release a copy may stay on, the
    /// art a program installed alone came for) shows its download at once, with no question and no SKIP, and starts at
    /// the next frame (never from inside the backend's own report), as after INSTALL again.
    /// </summary>
    void ShowFound()
    {
        if (Offer->Forced)
        {
            SDL_Log("Updater: build %llu downloads by itself: this one is below the lowest release a copy may stay on",
                    static_cast<unsigned long long>(Offer->ProgramBuild.value_or(0)));
            InstallAgain = MCAgain::Looking;
        }
        else if (Offer->Due)
        {
            SDL_Log("Updater: release %llu downloads by itself: it brings the art this program was installed for",
                    static_cast<unsigned long long>(Offer->Release.Number));
            InstallAgain = MCAgain::Looking;
        }

        ShowOffer();
    }

    /// <summary>The downloads' progress: <paramref name="received"/> bytes in of the whole update.</summary>
    void ShowProgress(uint64_t received, uint64_t expected)
    {
        if (Current.Received == received && Current.Expected == expected)
        {
            return;
        }

        Current.Received = received;
        Current.Expected = expected;
        Changed();
    }

    /// <summary>Takes the staging lock: false while another copy stages.</summary>
    bool TakeStagingLock()
    {
        StagingLock = MCUpdateLock::Open(Content->GameFolder, MCUpdateLock::StagingLock);

        if (StagingLock == nullptr || !StagingLock->TryExclusive())
        {
            StagingLock.reset();
            return false;
        }

        return true;
    }

    /// <summary>Stages the update's content on the work's thread; <paramref name="arm"/>, arms it there too.</summary>
    void StartStaging(bool arm)
    {
        StagingFailure = std::make_shared<MCUpdateWork::MCFailure>();
        RunWork("the update's staging",
                [setup = *Content, makeSource = MakeSource, offer = *Offer, arm,
                 failure = StagingFailure](MCUpdateWork::MCContext& context)
                {
                    return MCUpdateWork::WithSource<std::optional<MCOffer>>(
                        makeSource, context.Stop,
                        [&](MCContentStage::MCSource& source) -> MCWorkResult
                        {
                            const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();

                            if (const auto staged =
                                    MCContentUpdater::Stage(setup, *disk, source, offer,
                                                            MCUpdateWork::Reporter(context.Progress, context.Stop));
                                !staged)
                            {
                                *failure = staged.error();
                                return std::unexpected(staged.error().Reason);
                            }

                            // Stopped since staging ended: not armed.
                            if (context.Stop.stop_requested())
                            {
                                return std::unexpected(std::string(MCSha256::StoppedError));
                            }

                            if (const auto armed = arm ? MCContentUpdater::Arm(setup, *disk, offer)
                                                       : std::expected<void, std::string>();
                                !armed)
                            {
                                return std::unexpected(armed.error());
                            }

                            return {};
                        });
                });
    }

    /// <summary>
    /// The program is in (or there's none): the staged content is armed on the work's thread (its journal written
    /// durably takes a while), READY once it is. The program's ready answer waits for it.
    /// </summary>
    void StartArming()
    {
        Step = MCStep::ArmingContent;
        // A program put in place by the game itself (Windows' swap) goes in first, never while a match's mission plays:
        // failing, the content isn't armed. Content failing to arm after it is the new program's to get: at its start
        // where it needs that release (a release older than it plays), else its updater offers it.
        std::function<std::string()> install =
            Offer->ProgramBuild && Backend != nullptr ? Backend->InstallNow(Current.Version) : nullptr;
        RunWork("the update's arming",
                [setup = *Content, offer = *Offer, install = std::move(install),
                 playing = MatchPlays](MCUpdateWork::MCContext& context) -> MCWorkResult
                {
                    if (install)
                    {
                        while (playing->load() && !context.Stop.stop_requested())
                        {
                            std::this_thread::sleep_for(MissionLook);
                        }

                        if (context.Stop.stop_requested())
                        {
                            return std::unexpected("stopped");
                        }

                        if (std::string failed = install(); !failed.empty())
                        {
                            return std::unexpected(std::move(failed));
                        }
                    }

                    if (const auto armed = MCContentUpdater::Arm(setup, *MakeDisk(), offer); !armed)
                    {
                        return std::unexpected(armed.error());
                    }

                    return {};
                });
    }

    /// <summary>The content can't be armed: the program's installer, armed already, is told to skip, so neither half goes in.</summary>
    void CancelProgram()
    {
        if (Offer && Offer->ProgramBuild && Backend != nullptr)
        {
            Backend->Answer(MCAnswer::Skip);
        }
    }

    /// <summary>The arming's end: READY, or neither half goes in.</summary>
    void ArmingDone(const std::string& error)
    {
        if (!error.empty())
        {
            CancelProgram();
            Fail(error);
            return;
        }

        StagingLock.reset();
        Step = MCStep::Armed;
        Current.Stage = MCStage::Ready;
        Current.Received = Current.Expected;
        Current.GoesIn = Offer->ProgramBuild && Backend != nullptr ? Backend->GoesIn() : MCUpdater::MCGoesIn::NextStart;
        SDL_Log("Updater: %s is ready to install%s", Current.Version.c_str(),
                Current.GoesIn == MCUpdater::MCGoesIn::NextStart      ? ": the next start plays it"
                : Current.GoesIn == MCUpdater::MCGoesIn::PlayersStart ? ": its setup waits for a start the player makes"
                                                                      : "");
        Changed();
    }

    /// <summary>
    /// The game is quitting or the program installing: the content is armed now, an arming under way waited for (a
    /// moment's write, not stopped).
    /// </summary>
    /// <returns>Empty once armed, or what failed.</returns>
    std::string ArmNow()
    {
        if (Step == MCStep::ArmingContent && Work != nullptr)
        {
            const MCWorkResult armed = Work->Join();
            Work.reset();
            return armed ? std::string() : armed.error();
        }

        const auto armed = MCContentUpdater::Arm(*Content, *MakeDisk(), *Offer);
        return armed ? std::string() : armed.error();
    }

    /// <summary>
    /// The HD pack's choice is back to what's installed, and nothing is armed: what an earlier change (or an update)
    /// staged or downloaded would never be used, so it goes. On the work's thread, under the staging lock.
    /// </summary>
    void ClearUnused(const std::filesystem::path& gameFolder, MCUpdateDisk& disk)
    {
        if (const auto underWay = MCContentSwap::UnderWay(disk, gameFolder); !underWay || *underWay)
        {
            if (!underWay)
            {
                SDL_Log("Updater: what's staged stays: %s", underWay.error().c_str());
            }

            return;
        }

        for (const std::string_view folder : {MCContentSwap::StagedFolder, MCContentStage::DownloadFolder})
        {
            const std::filesystem::path path = gameFolder / MCFileSystem::FromUtf8(folder);

            if (!disk.Stat(path).Exists)
            {
                continue;
            }

            if (disk.Remove(path))
            {
                SDL_Log("Updater: %.*s is cleared: the HD pack's choice is back to what's installed",
                        static_cast<int>(folder.size()), folder.data());
            }
            else
            {
                SDL_Log("Updater: %.*s can't be cleared; what it holds stays unused", static_cast<int>(folder.size()),
                        folder.data());
            }
        }
    }

    /// <summary>
    /// Plans, stages and arms the sets the player chose on the work's thread (no update: the release installed). The
    /// staging lock is held until it ends.
    /// </summary>
    void StartSetsChange()
    {
        Hd.Stopping = false;
        Hd.Error.clear();
        Hd.Received = 0;
        Hd.Expected = 0;

        if (!TakeStagingLock())
        {
            SDL_Log("Updater: the HD pack waits: another copy of the game is staging an update");
            Hd.Stage = MCStage::Failed;
            Hd.Error = "another copy of the game is installing an update";
            return;
        }

        SDL_Log("Updater: the HD pack is %s", Hd.Chosen ? "coming" : "going");
        Step = MCStep::ChangingSets;
        Hd.Stage = MCStage::Downloading;
        RunWork("the HD pack's change",
                [setup = *Content, makeSource = MakeSource](MCUpdateWork::MCContext& context)
                {
                    return MCUpdateWork::WithSource<std::optional<MCOffer>>(
                        makeSource, context.Stop,
                        [&](MCContentStage::MCSource& source) -> MCWorkResult
                        {
                            const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
                            auto change =
                                MCContentUpdater::CheckSets(setup, *disk, source, MCUpdateWork::GoOn(context.Stop));

                            if (change && !*change)
                            {
                                ClearUnused(setup.GameFolder, *disk);
                            }

                            if (!change || !*change)
                            {
                                return change;
                            }

                            context.Progress.Set(0, (*change)->ContentBytes());

                            if (const auto staged =
                                    MCContentUpdater::Stage(setup, *disk, source, **change,
                                                            MCUpdateWork::Reporter(context.Progress, context.Stop));
                                !staged)
                            {
                                return std::unexpected(staged.error().Reason);
                            }

                            if (context.Stop.stop_requested())
                            {
                                return std::unexpected(std::string(MCSha256::StoppedError));
                            }

                            if (const auto armed = MCContentUpdater::Arm(setup, *disk, **change); !armed)
                            {
                                return std::unexpected(armed.error());
                            }

                            return change;
                        });
                });
    }

    /// <summary>INSTALL again found nothing to install (the release gone, or armed by another copy): nothing is shown.</summary>
    void LookedInVain()
    {
        if (std::exchange(InstallAgain, MCAgain::No) != MCAgain::No && Current.Stage == MCStage::Downloading)
        {
            SDL_Log("Updater: the fresh check found nothing to install");
            Current = {};
            Changed();
        }
    }

    /// <summary>
    /// Nothing more for an update this run: a change of sets the player chose and the copy lacks starts, as the start's
    /// check found no update to carry it (one chosen in an earlier run, stopped as the game quit).
    /// </summary>
    void Settle()
    {
        Step = MCStep::Idle;
        LookedInVain();

        if (Hd.Managed && HdChangeWanted() && Hd.Stage != MCStage::Failed)
        {
            StartSetsChange();
        }
    }

    /// <summary>The change of sets' end: armed for the next start, nothing to change, stopped for a new choice, or failed.</summary>
    void SetsDone(const std::string& error, bool armed)
    {
        StagingLock.reset();
        Step = MCStep::Idle;
        const bool again = std::exchange(SetsChosenAgain, false);
        Hd.Stopping = false;

        if (armed)
        {
            // A new choice that came too late goes in after it, at a later start.
            SDL_Log("Updater: the HD pack's change goes in at the next start");
            Step = MCStep::SetsArmed;
            Hd.Stage = MCStage::Ready;
            Hd.Received = Hd.Expected;
            return;
        }

        if (again)
        {
            StartSetsChange();

            // Back to what's installed, it only clears what the stopped download left: the page still says it stops.
            Hd.Stopping = Hd.Stage == MCStage::Downloading && !HdChangeWanted();
            return;
        }

        if (!error.empty())
        {
            // The detail (a file's path, a host's answer) is the log's; HD OPTIONS says it in the player's words.
            SDL_Log("Updater: the HD pack's change failed: %s", error.c_str());
            Hd.Stage = MCStage::Failed;
            Hd.Error.clear();
            return;
        }

        Hd.Stage = MCStage::None;
    }

    /// <summary>The content's check, on the work's thread: release.json read and the content planned.</summary>
    void LookForUpdate()
    {
        Step = MCStep::CheckingContent;
        RunWork(
            "the update's check",
            [setup = *Content, makeSource = MakeSource](MCUpdateWork::MCContext& context)
            {
                return MCUpdateWork::WithSource<std::optional<MCOffer>>(
                    makeSource, context.Stop, [&](MCContentStage::MCSource& source)
                    { return MCContentUpdater::Check(setup, *MakeDisk(), source, MCUpdateWork::GoOn(context.Stop)); });
            });
    }

    /// <summary>
    /// The update shown is looked for again (the sets chosen changed, so its content is planned again): the page shows
    /// nothing until it's back. The program's backend lets its update go first; it's found again with the check.
    /// </summary>
    void LookAgain()
    {
        const bool program = Offer->ProgramBuild.has_value() && Backend != nullptr;
        Offer.reset();
        Current = {};
        Changed();
        LookForUpdate();

        if (program)
        {
            ProgramClosing = true;
            Backend->Answer(MCAnswer::Later);
        }
    }

    /// <summary>The download a match's mission (or STOP) stopped goes on from where it was (its staged files kept).</summary>
    void Resume()
    {
        const MCStep resume = std::exchange(PausedStep, MCStep::Idle);
        SDL_Log("Updater: the download goes on");

        if (resume == MCStep::StagingContent)
        {
            StartStaging(false);
        }
        else
        {
            // Its staging lock is still this copy's: taken again for the sets' change.
            StagingLock.reset();
            StartSetsChange();
        }
    }

    /// <summary>
    /// Each frame, and at STOP and RESUME: while <paramref name="held"/> (a match's mission plays, or the player
    /// stopped the update's download), the content's download stops where it is; once not, it goes on from there.
    /// </summary>
    void HoldWork(bool held)
    {
        if (held)
        {
            // Each frame: a download that began during the mission (the start's check ending in the HD pack's change)
            // stops too. Only downloads stop: a check or the quiet update's record is done in a moment.
            Paused = true;

            if (Work != nullptr && PausedStep == MCStep::Idle &&
                (Step == MCStep::StagingContent || Step == MCStep::ChangingSets))
            {
                SDL_Log("Updater: the download stops %s", PlayerStopped ? "(STOP)" : "while the mission plays");
                PausedStep = Step;
                Work->Stop();
            }

            return;
        }

        if (!std::exchange(Paused, false))
        {
            return;
        }

        // Still stopping, its end goes on with it (Frame).
        if (PausedStep != MCStep::Idle && Work == nullptr)
        {
            Resume();
        }
    }

    /// <summary>The check's end: nothing, an update to show, or one to look for the program of first.</summary>
    void CheckDone(const std::string& error, std::optional<MCOffer> offer)
    {
        Step = MCStep::Idle;

        if (!error.empty())
        {
            // INSTALL again: the player is told.
            if (InstallAgain != MCAgain::No)
            {
                Fail(error);
                return;
            }

            // No news for the player (offline, say): the next start looks again. A change of sets the player chose
            // still tries, and says so if it fails too.
            SDL_Log("Updater: the check failed: %s", error.c_str());
            Settle();
            return;
        }

        if (!offer)
        {
            SDL_Log("Updater: nothing newer than %s", Content->RunningVersion.c_str());
            Settle();
            return;
        }

        Offer = std::move(offer);

        if (Offer->Quiet())
        {
            // Nothing to fetch or show: the record catches up with the release at the next start.
            if (!TakeStagingLock())
            {
                SDL_Log("Updater: another copy of the game is staging an update");
                Offer.reset();
                LookedInVain();
                return;
            }

            Step = MCStep::ArmingQuietly;
            StartStaging(true);
            return;
        }

        if (Offer->ProgramBuild)
        {
            if (Backend == nullptr)
            {
                SDL_Log("Updater: release %llu needs build %llu, which this build can't install",
                        static_cast<unsigned long long>(Offer->Release.Number),
                        static_cast<unsigned long long>(*Offer->ProgramBuild));
                Offer.reset();
                Settle();
                return;
            }

            Step = MCStep::CheckingProgram;

            if (!ProgramClosing)
            {
                CheckProgram();
            }

            return;
        }

        ShowFound();
    }

    /// <summary>Staging's end: on to the program's download, or armed when there's none.</summary>
    void StagingDone(const std::string& error)
    {
        if (!error.empty())
        {
            if (Offer->ProgramBuild && Backend != nullptr)
            {
                Backend->Answer(MCAnswer::Later);
            }

            Fail(error, true, StagingFailure != nullptr ? *StagingFailure : MCUpdateWork::MCFailure{});
            return;
        }

        if (Offer->ProgramBuild)
        {
            Step = MCStep::DownloadingProgram;
            Backend->Answer(MCAnswer::Install);
            return;
        }

        StartArming();
    }

    /// <summary>The quiet update's end.</summary>
    void QuietDone(const std::string& error)
    {
        if (error.empty())
        {
            SDL_Log("Updater: release %llu goes in at the next start (no file changes)",
                    static_cast<unsigned long long>(Offer->Release.Number));
        }
        else
        {
            SDL_Log("Updater: release %llu's record can't catch up: %s",
                    static_cast<unsigned long long>(Offer->Release.Number), error.c_str());
        }

        StagingLock.reset();
        Offer.reset();
        Settle();
    }

    /// <summary>INSTALL at the update shown: the content stages, then the program downloads.</summary>
    void InstallOffer()
    {
        SDL_Log("Updater: install at %s", Current.Version.c_str());
        Current.Stage = MCStage::Downloading;
        Current.Received = 0;
        Current.Expected = DownloadBytes();

        // The program alone too: the lock keeps another copy from downloading the same setup at once.
        if (!TakeStagingLock())
        {
            if (Offer->ProgramBuild)
            {
                Backend->Answer(MCAnswer::Later);
            }

            Fail("another copy of the game is installing it");
            return;
        }

        if (Offer->Content == nullptr)
        {
            Step = MCStep::DownloadingProgram;
            Changed();
            Backend->Answer(MCAnswer::Install);
            return;
        }

        Step = MCStep::StagingContent;
        Changed();
        StartStaging(false);
    }

    /// <summary>
    /// INSTALL after a failure: a fresh check (the release may have changed), then the update it finds installs with
    /// no second INSTALL (<see cref="MCUpdater::Frame"/>). The page shows the download meanwhile.
    /// </summary>
    void InstallAfterFailure()
    {
        SDL_Log("Updater: install %s again: a fresh check first", Current.Version.c_str());
        InstallAgain = MCAgain::Looking;
        Offer.reset();
        Current = {.Stage = MCStage::Downloading, .Version = Current.Version};
        Changed();
        LookForUpdate();
    }

    /// <summary>The player's answer, with the content's updater set.</summary>
    void AnswerContent(MCAnswer answer)
    {
        if (Current.Stage == MCStage::Found && Step == MCStep::Offered && answer == MCAnswer::Install)
        {
            InstallOffer();
        }
        else if (Current.Stage == MCStage::Failed && Current.Retry && answer == MCAnswer::Install &&
                 (Step == MCStep::Finished || Step == MCStep::Idle))
        {
            InstallAfterFailure();
        }
        else if (Current.Stage == MCStage::Found && Step == MCStep::Offered && answer == MCAnswer::Skip)
        {
            SDL_Log("Updater: skip at %s", Current.Version.c_str());
            const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();

            if (const auto skipped = MCContentUpdater::Skip(*Content, *disk, *Offer); !skipped)
            {
                SDL_Log("Updater: the skip isn't kept: %s", skipped.error().c_str());
            }

            if (Offer->ProgramBuild)
            {
                Backend->Answer(MCAnswer::Later);
            }

            Offer.reset();
            Current = {};
            Changed();
            Settle();
        }
        else if (Current.Stage == MCStage::Ready && Step == MCStep::Armed && answer == MCAnswer::Install &&
                 StartsAgain && Current.GoesIn != MCUpdater::MCGoesIn::PlayersStart)
        {
            SDL_Log("Updater: restart into %s", Current.Version.c_str());
            Step = MCStep::Finished;
            Current.Stage = MCStage::Installing;
            Changed();

            // The program's installer quits the game and starts the new version, whose start swaps the content in;
            // with no program, or the program in already, the game quits and starts again itself.
            if (Current.GoesIn == MCUpdater::MCGoesIn::AsItQuits)
            {
                Backend->Answer(MCAnswer::Install);
            }
            else
            {
                RestartAfterQuit = true;
                QuitGame();
            }
        }
    }
}

auto MCUpdater::SetBackend(std::unique_ptr<MCBackend> backend) -> void
{
    ResetContent();
    Backend = std::move(backend);
    Current = {};
    CheckedAtStart = false;
    Changed();
}

auto MCUpdater::SetContent(const MCContentUpdater::MCSetup& setup, MCSourceMaker source,
                           MCOptionalRef<const MCInstalled::MCRecord> installed) -> void
{
    ResetContent();
    Content = setup;
    MakeSource = std::move(source);
    Current = {};
    CheckedAtStart = false;
    ReadHd(installed);
    Changed();
}

auto MCUpdater::ClearContent() -> void
{
    ResetContent();
    Content.reset();
    MakeSource = nullptr;
    Current = {};
    CheckedAtStart = false;
    Changed();
}

auto MCUpdater::SetQuit(std::function<void()> quit) -> void
{
    QuitGame = quit ? std::move(quit) : InputQuit;
}

auto MCUpdater::Working() -> bool
{
    return Work != nullptr;
}

namespace
{
    bool TrialBusy()
    {
        switch (Step)
        {
            case MCStep::CheckingContent:
            case MCStep::CheckingProgram:
            case MCStep::Offered:
            case MCStep::StagingContent:
            case MCStep::DownloadingProgram:
            case MCStep::ArmingQuietly:
            case MCStep::Armed:
            case MCStep::ChangingSets:
                return true;
            default:
                return Work != nullptr;
        }
    }

    void TrialPilot()
    {
        if (!CheckedAtStart || TrialQuit)
        {
            return;
        }

        if (Current.Stage == MCUpdater::MCStage::Found && !TrialInstalled)
        {
            TrialInstalled = true;
            SDL_Log("Trial: INSTALL %s (%llu bytes)", Current.Version.c_str(),
                    static_cast<unsigned long long>(Current.Expected));
            MCUpdater::Answer(MCUpdater::MCAnswer::Install);
            return;
        }

        if (Current.Stage == MCUpdater::MCStage::Ready && !TrialRestarted)
        {
            TrialRestarted = true;
            SDL_Log("Trial: RESTART into %s", Current.Version.c_str());
            MCUpdater::Answer(MCUpdater::MCAnswer::Install);
            return;
        }

        const bool quiet =
            !TrialBusy() && (Current.Stage == MCUpdater::MCStage::None || Current.Stage == MCUpdater::MCStage::Failed);

        if (!quiet)
        {
            TrialQuietSince = 0;
            return;
        }

        const uint64_t now = SDL_GetTicks();

        if (TrialQuietSince == 0)
        {
            TrialQuietSince = now;
        }
        else if (now - TrialQuietSince >= TrialQuietMs)
        {
            TrialQuit = true;
            SDL_Log("Trial: nothing left to do (%s); quitting",
                    Current.Stage == MCUpdater::MCStage::Failed ? Current.Error.c_str() : "up to date");
            InputQuit();
        }
    }
}

auto MCUpdater::Frame() -> void
{
    TrialPilot();

    if (Backend != nullptr)
    {
        Backend->Frame();
    }

    // INSTALL again: the update the fresh check found installs now, a frame after it was found (never from inside the
    // backend's own report).
    if (InstallAgain == MCAgain::Found)
    {
        InstallAgain = MCAgain::No;

        if (Content && Step == MCStep::Offered)
        {
            InstallOffer();
        }
        else if (!Content && Backend != nullptr && Current.Stage == MCStage::Downloading)
        {
            Backend->Answer(MCAnswer::Install);
        }
    }

    if (Work == nullptr)
    {
        return;
    }

    const bool finished = Work->Finished();
    const auto [received, expected] = Work->Progress().Get();

    // The HD pack's bytes are read once more as its change ends: one done between two frames still says what it fetched.
    if (Step == MCStep::ChangingSets)
    {
        Hd.Received = received;
        Hd.Expected = expected;
    }

    if (!finished)
    {
        // Staging's whole is the plan's until its first bytes say more (a patch that fell back on its zip).
        if (Step == MCStep::StagingContent && Offer)
        {
            ShowProgress(received,
                         std::max(expected, Offer->ContentBytes()) + (Offer->ProgramBuild ? Offer->ProgramBytes : 0));
        }

        return;
    }

    MCWorkResult ended = Work->Join();
    Work.reset();
    const std::string error = ended ? std::string() : std::move(ended.error());
    std::optional<MCOffer> offer = ended ? std::move(*ended) : std::nullopt;

    // Stopped for a match's mission: it goes on once the mission is over (at once, if it already is). Done just as the
    // mission began, it ends as it would have.
    if (PausedStep != MCStep::Idle && !error.empty())
    {
        if (!Paused)
        {
            Resume();
            return;
        }

        SDL_Log("Updater: the download waits (%s)", error.c_str());
        return;
    }

    // Done as STOP came (or not stopped at all): nothing is held now.
    PausedStep = MCStep::Idle;
    PlayerStopped = false;

    switch (Step)
    {
        case MCStep::CheckingContent:
            CheckDone(error, std::move(offer));
            break;
        case MCStep::StagingContent:
            StagingDone(error);
            break;
        case MCStep::ArmingQuietly:
            QuietDone(error);
            break;
        case MCStep::ArmingContent:
            ArmingDone(error);
            break;
        case MCStep::ChangingSets:
            SetsDone(error, offer.has_value());
            break;
        default:
            break;
    }
}

auto MCUpdater::PauseWork(bool paused) -> void
{
    MatchPlays->store(paused);
    HoldWork(paused || PlayerStopped);
}

auto MCUpdater::CanStopDownload() -> bool
{
    return Current.Stage == MCStage::Downloading && !PlayerStopped && Step == MCStep::StagingContent;
}

auto MCUpdater::StopDownload() -> void
{
    if (!CanStopDownload())
    {
        return;
    }

    SDL_Log("Updater: STOP: %s's download stops where it is", Current.Version.c_str());
    PlayerStopped = true;
    HoldWork(true);
    Changed();
}

auto MCUpdater::ResumeDownload() -> void
{
    if (!std::exchange(PlayerStopped, false))
    {
        return;
    }

    SDL_Log("Updater: RESUME: %s's download goes on", Current.Version.c_str());
    HoldWork(MatchPlays->load());
    Changed();
}

auto MCUpdater::DownloadStopped() -> bool
{
    return PlayerStopped && Current.Stage == MCStage::Downloading;
}

auto MCUpdater::Quit() -> void
{
    // No more frames: the program's install held for a match's mission goes ahead.
    MatchPlays->store(false);

    // An arming under way finishes (quitting installs the program armed: neither half goes in without the other).
    if (Step == MCStep::ArmingContent)
    {
        if (const std::string error = ArmNow(); !error.empty())
        {
            SDL_Log("Updater: %s can't be armed as the game quits: %s", Current.Version.c_str(), error.c_str());
            CancelProgram();
        }
    }

    // Its transfer cancelled, work under way ends at once (staged files stay for the next try).
    StopWork();
    StagingLock.reset();

    if (Backend != nullptr)
    {
        Backend->Quit();
    }
}

auto MCUpdater::RestartWanted() -> bool
{
    return RestartAfterQuit;
}

auto MCUpdater::SetCanStartAgain(bool can) -> void
{
    StartsAgain = can;
}

auto MCUpdater::CanStartAgain() -> bool
{
    return StartsAgain;
}

auto MCUpdater::Available() -> bool
{
    return Backend != nullptr || Content.has_value();
}

auto MCUpdater::RunningVersion() -> std::string
{
    if (Content)
    {
        return Content->RunningVersion;
    }

    return Backend != nullptr ? Backend->RunningVersion() : std::string();
}

auto MCUpdater::ExpectedBuild() -> std::optional<uint64_t>
{
    if (Content)
    {
        return Offer && Offer->ProgramBuild ? *Offer->ProgramBuild : Content->RunningBuild;
    }

    // The backend's version as shown, "0.2.2 (480)": the build in its brackets.
    const std::string& shown = Current.Version;
    const size_t open = shown.rfind('(');

    if (open == std::string::npos || !shown.ends_with(')'))
    {
        return std::nullopt;
    }

    const char* const last = shown.data() + shown.size() - 1;
    uint64_t build = 0;
    const auto [end, error] = std::from_chars(shown.data() + open + 1, last, build);
    return error == std::errc() && end == last ? std::optional<uint64_t>(build) : std::nullopt;
}

auto MCUpdater::CheckAtStart() -> void
{
    if (!Available() || CheckedAtStart)
    {
        return;
    }

    CheckedAtStart = true;
    SDL_Log("Updater: looking for a newer version than %s", RunningVersion().c_str());

    if (!Content)
    {
        Backend->Check(std::nullopt);
        return;
    }

    LookForUpdate();
}

auto MCUpdater::HdPack() -> const MCHdPack&
{
    switch (Step)
    {
        case MCStep::CheckingContent:
        case MCStep::CheckingProgram:
        case MCStep::ArmingQuietly:
            Hd.Hold = MCHdHold::Looking;
            break;
        case MCStep::StagingContent:
        case MCStep::DownloadingProgram:
        case MCStep::ArmingContent:
            Hd.Hold = MCHdHold::UpdateDownloading;
            break;
        case MCStep::Armed:
            Hd.Hold = MCHdHold::UpdateReady;
            break;
        case MCStep::Finished:
            Hd.Hold = Current.Stage == MCStage::Failed ? MCHdHold::None : MCHdHold::UpdateReady;
            break;
        case MCStep::SetsArmed:
            Hd.Hold = MCHdHold::NextStart;
            break;
        default:
            Hd.Hold = MCHdHold::None;
            break;
    }

    Hd.WithUpdate = Step == MCStep::Offered && HdChangeWanted() && Offer && Offer->Content != nullptr;
    return Hd;
}

namespace
{
    /// <summary>
    /// The HD pack's choice is kept (<paramref name="sets"/>, the size picked by <paramref name="picked"/>), and the
    /// change planned as the updater's step allows: now, with the update shown, after the change under way, or at a
    /// later start.
    /// </summary>
    void ChangeHd(const MCContentUpdater::MCSets& sets, MCContentUpdater::MCPicked picked)
    {
        const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();

        if (const auto kept = MCContentUpdater::Choose(*disk, Content->GameFolder, sets, picked); !kept)
        {
            SDL_Log("Updater: the HD pack's choice isn't kept: %s", kept.error().c_str());
            Hd.Stage = MCStage::Failed;
            Hd.Error.clear();
            return;
        }

        Hd.Chosen = sets.contains(MCContentList::HdSet);
        Hd.TwoXChosen = MCContentUpdater::Wanted(*Content, *disk, Record).contains(MCContentList::Hd2xSet);
        Hd.PlayerPicked = picked == MCContentUpdater::MCPicked::Player;

        switch (Step)
        {
            case MCStep::Idle:
                StartSetsChange();
                break;
            case MCStep::Finished:
            {
                // After a failed update this run, which then waits for the next start (INSTALL is no longer offered);
                // one installing goes in as the game quits, the choice at a later start.
                if (Current.Stage == MCStage::Failed)
                {
                    Current.Retry = false;
                    Changed();
                    StartSetsChange();
                }

                break;
            }
            case MCStep::Offered:
                LookAgain();
                break;
            case MCStep::ChangingSets:
            {
                // Stopped where it is (staged files stay); its end plans the new choice, and clears them when that's
                // back to what's installed.
                SetsChosenAgain = true;
                Hd.Stopping = true;

                if (Work != nullptr)
                {
                    Work->Stop();
                }

                break;
            }
            default:
                // An update's work comes first: the choice is planned at a later start.
                break;
        }
    }
}

auto MCUpdater::ChooseHd(bool chosen) -> void
{
    if (!Content || !Hd.Managed || (chosen == Hd.Chosen && Hd.Stage != MCStage::Failed))
    {
        return;
    }

    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    MCContentUpdater::MCSets sets = MCContentUpdater::Wanted(*Content, *disk, Record);
    MCContentUpdater::MCPicked picked = PickedOn(*disk);

    if (chosen)
    {
        sets.emplace(MCContentList::HdSet);
    }
    else
    {
        // Out with its art's size: a GET later takes the machine's again.
        sets.erase(std::string(MCContentList::HdSet));
        sets.erase(std::string(MCContentList::Hd2xSet));
        picked = MCContentUpdater::MCPicked::Machine;
    }

    ChangeHd(sets, picked);
}

auto MCUpdater::ChooseHdArt(bool twoX) -> void
{
    // The art's size is HD's: with no HD chosen there's nothing to size.
    if (!Content || !Hd.Managed || !Hd.Chosen || (twoX == Hd.TwoXChosen && Hd.Stage != MCStage::Failed))
    {
        return;
    }

    MCContentUpdater::MCSets sets = MCContentUpdater::Wanted(*Content, *MakeDisk(), Record);

    if (twoX)
    {
        sets.emplace(MCContentList::Hd2xSet);
    }
    else
    {
        sets.erase(std::string(MCContentList::Hd2xSet));
    }

    SDL_Log("Updater: the player picks the %s HD art", twoX ? "2x" : "full");
    ChangeHd(sets, MCContentUpdater::MCPicked::Player);
}

auto MCUpdater::StopHd() -> void
{
    // Back to what the copy has: an installed pack at its art's size (as a pick of that size on HD ART SIZE is), not a
    // removal REMOVE would have asked about first.
    if (Hd.Installed && Hd.Chosen)
    {
        ChooseHdArt(Hd.TwoX);
        return;
    }

    ChooseHd(false);
}

auto MCUpdater::SetGpuSamplesBc7(bool samples) -> void
{
    if (!Content || Content->Machine.SamplesBc7 == samples)
    {
        return;
    }

    Content->Machine.SamplesBc7 = samples;
    SDL_Log("Updater: the GPU %s BC7: the machine's HD art is the %s set", samples ? "samples" : "can't sample",
            MCContentUpdater::Takes2x(Content->Machine) ? "2x" : "full");

    // Read again only while nothing runs (before the start's check, as the app tells it): the record is the start's.
    if (Step == MCStep::Idle && Work == nullptr && Hd.Managed)
    {
        ReadHd(Record);
    }
}

auto MCUpdater::CanRestartForHd() -> bool
{
    // Port-only (Redux HD): as UPDATE's RESTART, only where what the game starts outlives it (a launcher's job may end
    // the new copy with this one): elsewhere the change goes in at the next start.
    return Step == MCStep::SetsArmed && StartsAgain;
}

auto MCUpdater::RestartForHd() -> void
{
    if (!CanRestartForHd())
    {
        return;
    }

    // Port-only (SPEC-menus.md's "The intro movies"): the game starts itself again, so its next start skips the intro.
    if (const auto written = MCIntroNote::Write(MCFileSystem::UserRoot(), MCRejoinNote::Now()); !written)
    {
        SDL_Log("Updater: the HD pack's RESTART can't leave its intro note: %s", written.error().c_str());
    }

    // The new copy waits for this one's lock as it ends, then its start swaps the change in.
    SDL_Log("Updater: restart for the HD pack's change");
    RestartAfterQuit = true;
    QuitGame();
}

auto MCUpdater::Status() -> const MCStatus&
{
    return Current;
}

auto MCUpdater::Waiting() -> bool
{
    return Current.Stage != MCStage::None;
}

auto MCUpdater::DueArt() -> bool
{
    return Content && Offer && Offer->Due && Offer->Content != nullptr &&
           Offer->Content->Plan.Record.Sets.contains(MCContentList::HdSet);
}

auto MCUpdater::DueArtAlone() -> bool
{
    return DueArt() && !Offer->ProgramBuild && !Offer->Later;
}

auto MCUpdater::Answer(MCAnswer answer) -> void
{
    if (!Available())
    {
        return;
    }

    if (Content)
    {
        AnswerContent(answer);
        return;
    }

    const MCStage stage = Current.Stage;
    SDL_Log("Updater: %s at %s", answer == MCAnswer::Install ? "install" : "skip", Current.Version.c_str());

    // The answer shows at once; the backend's reports follow (the download's progress, or nothing for a skip).
    if (answer == MCAnswer::Skip && stage == MCStage::Found)
    {
        Current = {};
        Changed();
    }
    else if (answer == MCAnswer::Install && stage == MCStage::Found)
    {
        Current.Stage = MCStage::Downloading;
        Current.Received = 0;
        Current.Expected = 0;
        Changed();
    }
    else if (answer == MCAnswer::Install && stage == MCStage::Ready)
    {
        Current.Stage = MCStage::Installing;
        Changed();
    }
    else if (answer == MCAnswer::Install && stage == MCStage::Failed && Current.Retry)
    {
        // A fresh check, then the update it finds installs with no second INSTALL (Frame).
        InstallAgain = MCAgain::Looking;
        Current = {.Stage = MCStage::Downloading, .Version = Current.Version};
        Changed();
        Backend->Check(std::nullopt);
        return;
    }
    else
    {
        return;
    }

    Backend->Answer(answer);
}

auto MCUpdater::Revision() -> uint64_t
{
    return Changes;
}

auto MCUpdater::SetListener(std::function<void()> listener) -> void
{
    Listener = std::move(listener);
}

auto MCUpdater::Found(std::string version, std::string notes) -> void
{
    // With the content's updater, the version and notes are release.json's, and the program found is the build it
    // gave: the update shows once the program is known to be out.
    if (Content)
    {
        if (Step == MCStep::CheckingProgram)
        {
            ShowFound();
        }

        return;
    }

    // After INSTALL again, it shows downloading and installs at the next frame.
    const bool again = InstallAgain == MCAgain::Looking;
    InstallAgain = again ? MCAgain::Found : MCAgain::No;
    Current = {.Stage = again ? MCStage::Downloading : MCStage::Found,
               .Version = Printable(version, MaxVersionLength, false),
               .Notes = Printable(notes, MaxNotesLength, true)};
    SDL_Log("Updater: %s is out", Current.Version.c_str());
    Changed();
}

auto MCUpdater::ReleaseNotes(std::string notes) -> void
{
    // Notes coming after a skip have no update to go with; release.json's notes are the content's updater's.
    if (Current.Stage == MCStage::None || Content)
    {
        return;
    }

    Current.Notes = Printable(notes, MaxNotesLength, true);
    Changed();
}

auto MCUpdater::Downloading(uint64_t received, uint64_t expected) -> void
{
    if (Content)
    {
        // The content is in by now: the program's bytes count after it, out of release.json's whole.
        if (Step == MCStep::DownloadingProgram && Offer)
        {
            ShowProgress(Offer->ContentBytes() + received, DownloadBytes());
        }

        return;
    }

    Current.Stage = MCStage::Downloading;
    Current.Received = received;
    Current.Expected = expected;
    Changed();
}

auto MCUpdater::Ready() -> void
{
    if (Content)
    {
        if (Step == MCStep::DownloadingProgram)
        {
            StartArming();
        }

        return;
    }

    SDL_Log("Updater: %s is downloaded", Current.Version.c_str());
    Current.Stage = MCStage::Ready;
    Current.GoesIn = Backend != nullptr ? Backend->GoesIn() : MCUpdater::MCGoesIn::AsItQuits;
    Changed();
}

auto MCUpdater::Installing() -> void
{
    if (Content)
    {
        // Sparkle can install without its ready step (an update it downloaded in an earlier run): the content goes in
        // with it, armed now as the game quits. Content that can't be armed leaves the update failed: with no step
        // waiting for an answer, Sparkle installs the program alone, and the new build's start looks for the content
        // again.
        if (Step == MCStep::DownloadingProgram || Step == MCStep::ArmingContent)
        {
            if (const std::string error = ArmNow(); !error.empty())
            {
                Fail(error, false);
                SDL_Log("Updater: %s's program installs without its content", Current.Version.c_str());
                return;
            }

            StagingLock.reset();
        }

        Step = MCStep::Finished;
    }

    Current.Stage = MCStage::Installing;
    Changed();
}

auto MCUpdater::Failed(std::string error) -> void
{
    // The check itself failing (offline, say) is no news for the player: the next start looks again.
    if (Current.Stage == MCStage::None)
    {
        SDL_Log("Updater: the check failed: %s", error.c_str());

        if (Content && Step == MCStep::CheckingProgram)
        {
            Offer.reset();
            Settle();
        }

        return;
    }

    if (Content)
    {
        // A late report while the HD pack's change is the work this run (after a failed update) fails nothing.
        if (Step == MCStep::ChangingSets || Step == MCStep::SetsArmed)
        {
            SDL_Log("Updater: the program's update failed after it was given up: %s", error.c_str());
            return;
        }

        Fail(error);
        return;
    }

    SDL_Log("Updater: %s failed: %s", Current.Version.c_str(), error.c_str());
    Current.Stage = MCStage::Failed;
    Current.Error = Printable(error, MaxErrorLength, false);
    Current.Retry = true;
    InstallAgain = MCAgain::No;
    Changed();
}

auto MCUpdater::Closed() -> void
{
    if (Content)
    {
        // The session LookAgain let go has ended: the look for the program that waited for it goes ahead.
        if (ProgramClosing)
        {
            ProgramClosing = false;

            if (Step == MCStep::CheckingProgram)
            {
                CheckProgram();
            }

            return;
        }

        // Looking for release.json's build and closing without it: the program isn't out yet. Closing while the update
        // is shown or its program downloads, it can't install: the page says so rather than wait for it.
        if (Step == MCStep::CheckingProgram)
        {
            SDL_Log("Updater: build %llu isn't out yet",
                    static_cast<unsigned long long>(Offer ? Offer->ProgramBuild.value_or(0) : 0));
            Offer.reset();
            Settle();
        }
        else if (Step == MCStep::Offered || Step == MCStep::DownloadingProgram)
        {
            Fail("the program's update stopped");
        }

        return;
    }

    // Only an update not yet downloaded goes: one ready or installing installs when the game quits (Sparkle ends its
    // session once the install is armed), and a failure stays shown until the next start.
    if (Current.Stage != MCStage::Found && Current.Stage != MCStage::Downloading)
    {
        return;
    }

    InstallAgain = MCAgain::No;
    Current = {};
    Changed();
}
