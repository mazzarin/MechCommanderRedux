#pragma once

#include "lib/MCOptionalRef.h"
#include "update/MCContentList.h"
#include "update/MCUpdateWork.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Port-only (the personal build): the updater. An update has two halves (SPEC-install-and-updates.md):
//
// - The program, through a backend the app sets before the game starts (the Mac app's Sparkle,
//   apps/MCRedux/MCSparkleUpdater.mm), which reports each step here.
// - The content, through the game's own updater (update/MCContentUpdater.h), worked on a thread of its own and picked
//   up each frame (Frame). Set (SetContent), it leads: the check reads release.json, holds the program's backend to
//   the build it gives this copy, and plans the content; INSTALL stages the content, then downloads the program, and
//   the content is armed the moment the program is, so READY means both are in and neither goes in without the other.
//   Without it, the program's backend alone finds, downloads and installs its newest version.
//
// The main menu's UPDATE button and page (logistics/MCUpdatePage.h) show where it is and pass on the player's answers:
// nothing downloads until the player chooses INSTALL, but what comes by itself: a program below release.json's lowest
// release a copy may stay on, and the art a program installed alone came for. With neither half (the tests, a build
// without one) there is nothing to update and the main menu keeps ORIGINAL CINEMA. Everything here happens on the main
// thread: Sparkle calls its driver there, as the frame pumps the window's events. Standard headers only, and ours that
// are (update/MCContentList.h, update/MCUpdateWork.h): the Mac's Sparkle backend includes it without the precompiled
// header.

namespace MCContentUpdater
{
    struct MCSetup;
}

namespace MCReleaseFile
{
    struct MCProgram;
}

namespace MCInstalled
{
    struct MCRecord;
}

class MCUpdateLock;

namespace MCUpdater
{
    /// <summary>Where the update is.</summary>
    enum class MCStage : uint8_t
    {
        /// <summary>Nothing new (not looked, none found, or skipped).</summary>
        None,
        /// <summary>A newer version is out: the player installs it, skips it, or leaves it for now.</summary>
        Found,
        /// <summary>The player chose to install it: it downloads.</summary>
        Downloading,
        /// <summary>Downloaded: a restart installs it, and so does quitting.</summary>
        Ready,
        /// <summary>The game is quitting so it can be installed; the new version starts by itself.</summary>
        Installing,
        /// <summary>
        /// A step failed (<see cref="MCStatus::Error"/> says how): INSTALL tries again when it can
        /// (<see cref="MCStatus::Retry"/>), else the next start looks again.
        /// </summary>
        Failed,
    };

    /// <summary>How an update ready goes in.</summary>
    enum class MCGoesIn : uint8_t
    {
        /// <summary>As the game quits, RESTART or not: the program's installer then (Sparkle, Windows' setup).</summary>
        AsItQuits,
        /// <summary>
        /// At the next start, whoever starts the game: the program is in already (Windows' program swap,
        /// update/MCProgramSwap.h), or there's none, and the content goes in as that start swaps it.
        /// </summary>
        NextStart,
        /// <summary>
        /// At a start the player makes: the program's installer can't run from this game (a lobby's job ends whatever
        /// the game starts as the game exits), so it waits, armed, for a start that can run it.
        /// </summary>
        PlayersStart,
    };

    /// <summary>The player's answer to the update shown, or the updater's own to the program's backend.</summary>
    enum class MCAnswer : uint8_t
    {
        /// <summary>
        /// Found: download and install it. Ready: restart to install it now. Failed: look again, then download and
        /// install what's found.
        /// </summary>
        Install,
        /// <summary>Found: never offer this version again. Ready: install nothing after all (the content couldn't be armed).</summary>
        Skip,
        /// <summary>Found: not now (the content's own updater keeps the player's skip).</summary>
        Later,
    };

    /// <summary>
    /// Why HD OPTIONS can't change the HD pack now, or CAMPAIGNS a fan campaign's package: an update's work comes first.
    /// </summary>
    enum class MCHdHold : uint8_t
    {
        /// <summary>It can change.</summary>
        None,
        /// <summary>The start's check looks for an update.</summary>
        Looking,
        /// <summary>An update downloads.</summary>
        UpdateDownloading,
        /// <summary>An update waits for a restart (it goes in as the game quits).</summary>
        UpdateReady,
        /// <summary>A change of the pack (or a package) goes in at the next start.</summary>
        NextStart,
    };

    /// <summary>The HD pack as HD OPTIONS shows it: whether the copy has it, and the change under way.</summary>
    struct MCHdPack
    {
        /// <summary>Whether the game manages its content (the content's updater is set); without, nothing to show.</summary>
        bool Managed = false;
        /// <summary>Whether the copy has it installed, and whether the player chose it.</summary>
        bool Installed = false;
        bool Chosen = false;
        /// <summary>Its size at the release installed, as the copy has it, full or 2x (0: not known).</summary>
        uint64_t Bytes = 0;
        /// <summary>
        /// Whether the copy has the 2x art (the 2x set) and whether it's the art chosen (the player's pick, else the
        /// machine's); each set's size at the release installed (0: not known, or the release has no 2x set).
        /// </summary>
        bool TwoX = false;
        bool TwoXChosen = false;
        /// <summary>Whether the player picked the art's size; else it's the machine's, <see cref="TwoXChosen"/> its pick.</summary>
        bool PlayerPicked = false;
        uint64_t FullBytes = 0;
        uint64_t TwoXBytes = 0;
        /// <summary>
        /// The change: none, downloading (<see cref="Received"/> of <see cref="Expected"/>), ready (in or out at the
        /// next start) or failed (<see cref="Error"/>: why, in the player's words, when it's a reason they can act on;
        /// else empty, the detail in the log).
        /// </summary>
        MCStage Stage = MCStage::None;
        uint64_t Received = 0;
        uint64_t Expected = 0;
        std::string Error;
        /// <summary>
        /// The player changed their mind while it downloaded: it stops, then the new choice is planned. Back to what's
        /// installed, it stops until what the download left is cleared.
        /// </summary>
        bool Stopping = false;
        /// <summary>The update shown brings the change (it was planned with the choice).</summary>
        bool WithUpdate = false;
        /// <summary>
        /// The change was ready, but this start couldn't put it in: another copy of the game was running from the folder
        /// (MCUpdater::NoteCopyRunningAtStart). It waits, ready, for a start with that copy closed.
        /// </summary>
        bool CopyRunning = false;
        MCHdHold Hold = MCHdHold::None;
    };

    /// <summary>
    /// Port-only (Redux HD): a fan campaign's package as CAMPAIGNS shows it: what it is, whether the copy has it, and its
    /// change under way. A package's sets (update/MCContentList.h's CampaignSet) come and go whole, its HD with HD. A
    /// change of packages alone, none of them the one in play, goes in at once, the game playing on; any other change
    /// goes in at the next start (RESTART, as the HD pack's).
    /// </summary>
    struct MCCampaignPackage
    {
        /// <summary>Its id ("dh42"): its folder in the game folder's <c>Campaigns/</c>.</summary>
        std::string Id;
        /// <summary>
        /// Its version and name at the release installed ("4.2", "Darkest Hours 4.2"), and its campaigns, each a slot it
        /// fills: only what the game's fonts write, each fact cut short.
        /// </summary>
        std::string Version;
        std::string Name;
        std::vector<MCContentList::MCCampaignFacts> Campaigns;
        /// <summary>Port-only (SOLO MISSIONS): the solo missions it brings; none when the release's list doesn't say.</summary>
        std::optional<uint64_t> Solos;
        /// <summary>Whether the copy has it (its files in place: it plays), and whether the player chose it (GET).</summary>
        bool Installed = false;
        bool Chosen = false;
        /// <summary>
        /// Whether every copy gets it (a definitive download: chosen unless the player took it out, REMOVE then kept
        /// across updates until GET); otherwise an add-on, chosen by GET alone.
        /// </summary>
        bool Definitive = false;
        /// <summary>Its size at the release installed, its HD with it when the HD pack is chosen (0: not known).</summary>
        uint64_t Bytes = 0;
        /// <summary>
        /// Its change: none; downloading (<see cref="Received"/> of <see cref="Expected"/>; taken out, a moment's work);
        /// ready (in at the next start: <see cref="CanRestartForCampaigns"/>); or failed (<see cref="Failure"/>).
        /// </summary>
        MCStage Stage = MCStage::None;
        uint64_t Received = 0;
        uint64_t Expected = 0;
        /// <summary>The player stopped its download (STOP): it waits, its files kept, until RESUME.</summary>
        bool Stopped = false;
        /// <summary>
        /// Failed: its kind, as UPDATE words it (Unreachable, DiskFull, Damaged, ...), and for DiskFull the bytes free
        /// the change needs and those the disk had. GET tries again (RETRY).
        /// </summary>
        MCUpdateWork::MCFailureKind Failure = MCUpdateWork::MCFailureKind::Other;
        uint64_t NeededBytes = 0;
        uint64_t FreeBytes = 0;
        /// <summary>An update's work, or a change waiting for the next start, comes first: a choice now waits for it.</summary>
        MCHdHold Hold = MCHdHold::None;
    };

    /// <summary>The update as the backend last reported it.</summary>
    struct MCStatus
    {
        MCStage Stage = MCStage::None;
        /// <summary>The newer version, as shown ("0.2.1 (470)").</summary>
        std::string Version;
        /// <summary>What it brings, as plain text (lines apart by newlines).</summary>
        std::string Notes;
        /// <summary>
        /// Downloading: the bytes in so far, and of the whole (0 until known). Found: the download's size, when known
        /// (the content's updater knows it).
        /// </summary>
        uint64_t Received = 0;
        uint64_t Expected = 0;
        /// <summary>Failed: what went wrong.</summary>
        std::string Error;
        /// <summary>Failed: whether INSTALL tries again (a fresh check first), the download having failed.</summary>
        bool Retry = false;
        /// <summary>
        /// Port-only (SPEC-menus.md, UPDATE's "When something goes wrong"): Failed, what kind of failure, as the UPDATE
        /// screen words it (the content's staging tells it; anything else is Other).
        /// </summary>
        MCUpdateWork::MCFailureKind Failure = MCUpdateWork::MCFailureKind::Other;
        /// <summary>Failed for the disk's room (DiskFull): the bytes free the update needs, and the bytes the disk had.</summary>
        uint64_t NeededBytes = 0;
        uint64_t FreeBytes = 0;
        /// <summary>Ready: how it goes in.</summary>
        MCGoesIn GoesIn = MCGoesIn::AsItQuits;
    };

    /// <summary>What the app gives the updater: the version running, the check and the answers.</summary>
    class MCBackend
    {
    public:
        virtual ~MCBackend() = default;

        /// <summary>The version running, as shown ("0.2.1 (468)").</summary>
        virtual std::string RunningVersion() = 0;

        /// <summary>
        /// Looks for a newer version: build <paramref name="build"/> (release.json's for this copy), or with none its
        /// own newest. What it finds comes later, through the reports below; the build not found, it closes.
        /// </summary>
        virtual void Check(std::optional<uint64_t> build) = 0;

        /// <summary>Passes on the player's answer to the update shown (its stage: <see cref="Status"/>).</summary>
        virtual void Answer(MCAnswer answer) = 0;

        /// <summary>
        /// The program release.json gives this copy, told just before <see cref="Check"/> looks for its build: a
        /// backend that installs the program itself (Windows', update/MCSetupBackend.h) fetches it from here; Sparkle
        /// reads its own feed.
        /// </summary>
        virtual void Offered([[maybe_unused]] const MCReleaseFile::MCProgram& program) {}

        /// <summary>Each frame, on the main thread: a backend working on a thread of its own reports its steps here.</summary>
        virtual void Frame() {}

        /// <summary>The game is quitting: an update ready to install goes in as it ends (Sparkle sees to its own).</summary>
        virtual void Quit() {}

        /// <summary>
        /// The program downloaded (its ready report made): what puts it in place now, as version <paramref
        /// name="version"/> (as shown), run on the arming's thread before the content is armed, returning empty once
        /// it's in or why it isn't; none when it goes in as the game quits.
        /// </summary>
        virtual std::function<std::string()> InstallNow([[maybe_unused]] std::string_view version) { return {}; }

        /// <summary>How the program downloaded goes in.</summary>
        virtual MCGoesIn GoesIn() { return MCGoesIn::AsItQuits; }
    };

    /// <summary>The app's backend (before the game starts); none takes it away.</summary>
    void SetBackend(std::unique_ptr<MCBackend> backend);

    /// <summary>A transfer to the release's host, made for each piece of the content's work, on that work's thread.</summary>
    using MCSourceMaker = MCUpdateWork::MCSourceMaker;

    /// <summary>
    /// The game's own updater for the content, for the copy <paramref name="setup"/> describes, reading the release's
    /// host through what <paramref name="source"/> makes (before the game starts). <paramref name="installed"/> is the
    /// copy's record as the start read it (none: it's read here).
    /// </summary>
    void SetContent(const MCContentUpdater::MCSetup& setup, MCSourceMaker source,
                    MCOptionalRef<const MCInstalled::MCRecord> installed = std::nullopt);

    /// <summary>No content updater: any work under way stops.</summary>
    void ClearContent();

    /// <summary>How RESTART quits the game for an update with no program (none: the input's quit; the tests count it).</summary>
    void SetQuit(std::function<void()> quit);

    /// <summary>Whether the content's work runs: a check, or staging (the tests wait on it).</summary>
    bool Working();

    /// <summary>Picks up the content's work (each frame): its progress, and its end.</summary>
    void Frame();

    /// <summary>
    /// Whether a match's mission plays (each frame, before <see cref="Frame"/>): the content's downloads (an update's
    /// staging, or the HD pack's) stop where they are while it does, and go on from there once it's over, so they take
    /// nothing from the match. The program's download, Sparkle's own, isn't paused.
    /// </summary>
    void PauseWork(bool paused);

    /// <summary>
    /// Port-only (SPEC-menus.md, UPDATE's STOP): whether the update's download can be stopped now: its content
    /// downloading (the program's own download, Sparkle's or the setup's, can't be).
    /// </summary>
    bool CanStopDownload();

    /// <summary>
    /// STOP: the update's content download stops where it is and waits, its staged files kept, until
    /// <see cref="ResumeDownload"/> (or, after a quit, the next start's INSTALL).
    /// </summary>
    void StopDownload();

    /// <summary>RESUME: the download stopped goes on from where it was (once a match's mission is over, if one plays).</summary>
    void ResumeDownload();

    /// <summary>Whether the player stopped the update's download (STOP), until RESUME.</summary>
    bool DownloadStopped();

    /// <summary>
    /// The game is quitting: work under way stops, its transfer cancelled, and is waited for (staged files stay for the
    /// next try).
    /// </summary>
    void Quit();

    /// <summary>Whether RESTART asked for the game to start again once it has quit (an update with no program).</summary>
    bool RestartWanted();

    /// <summary>Whether this build updates itself (it has a backend, or the content's updater).</summary>
    bool Available();

    /// <summary>
    /// Whether what the game starts outlives it (the app says so before the game starts; by default it does): where it
    /// doesn't (a lobby's job that ends every process in it as the game exits), there's no RESTART, and no installer
    /// is started.
    /// </summary>
    void SetCanStartAgain(bool can);
    bool CanStartAgain();

    /// <summary>
    /// The start left a change it was to put in for a later start, as another copy of the game was running from the
    /// folder: said before the content's updater is set (SetContent), HD OPTIONS shows the change waiting and why.
    /// </summary>
    void NoteCopyRunningAtStart();

    /// <summary>The HD pack (HD OPTIONS' HD PACK row).</summary>
    const MCHdPack& HdPack();

    /// <summary>
    /// The player chose to have the HD pack or not (HD OPTIONS' GET and REMOVE): kept as the copy's choice, then
    /// planned against the release installed, downloaded while the game plays, and in or out at the next start (RESTART,
    /// or quitting). The same choice again after a failure tries again. With an update shown,
    /// the update is planned again with it; changed while it downloads, the download stops for the new choice. A
    /// change made while an update's work comes first goes in at a later start.
    /// </summary>
    void ChooseHd(bool chosen);

    /// <summary>
    /// The player chose the HD art's size: the 2x art (<paramref name="twoX"/>) or the full art. Kept as the player's
    /// pick, then, with HD, planned and put in as <see cref="ChooseHd"/>'s change is (with an update shown, the update
    /// is planned again with it).
    /// </summary>
    void ChooseHdArt(bool twoX);

    /// <summary>
    /// STOP on HD OPTIONS, while the HD pack's change downloads: the copy keeps what it has. A pack installed stays, at
    /// the size it has (a change of the art's size stopped); without one, no HD (HD's first download stopped). What the
    /// download staged goes.
    /// </summary>
    void StopHd();

    /// <summary>
    /// Whether <see cref="RestartForHd"/> restarts now: the HD pack's change is ready to put in, and what the game starts
    /// outlives it (<see cref="CanStartAgain"/>).
    /// </summary>
    bool CanRestartForHd();

    /// <summary>
    /// RESTART on HD OPTIONS: with the HD pack's change ready, the game quits and starts again, putting it in, and
    /// leaves the intro note (network/MCIntroNote.h) so the new start skips the intro movies. Otherwise nothing.
    /// </summary>
    void RestartForHd();

    /// <summary>
    /// Whether the GPU the game draws on samples BC7 (the presenter tells it as its device starts, before the start's
    /// check): one that can't takes the 2x HD art by default (MCContentUpdater::Takes2x).
    /// </summary>
    void SetGpuSamplesBc7(bool samples);

    /// <summary>
    /// Port-only (Redux HD): the fan campaigns' packages the installed release holds, got or not, in its list's order,
    /// as CAMPAIGNS shows them (none without the content's updater). <see cref="Revision"/> moves on at each change.
    /// </summary>
    const std::vector<MCCampaignPackage>& CampaignPackages();

    /// <summary>
    /// GET on the package <paramref name="id"/>: kept as the copy's choice, then planned against the release installed and
    /// downloaded while the game plays (with an update shown, the update is put aside and offered again once the package
    /// is in). It goes in at once when it changes packages alone and none is in play, else at the next start. GET again
    /// after a failure tries again (RETRY). A choice made while an update's work comes first waits for it.
    /// </summary>
    void GetCampaign(std::string_view id);

    /// <summary>STOP on a package downloading: its download waits where it is, its files kept, until RESUME.</summary>
    void StopCampaign(std::string_view id);

    /// <summary>RESUME: the package's download stopped goes on (once a match's mission is over, if one plays).</summary>
    void ResumeCampaign(std::string_view id);

    /// <summary>
    /// REMOVE on the package <paramref name="id"/>: taken out of the copy from its record alone, offline, deleted whatever
    /// its files hold (the player's saves for it, in the user folder, stay). At once when it isn't in play (change the
    /// game's data back to its own first), else at the next start. On a package downloading or stopped, its GET is called
    /// off and what it downloaded goes. Kept: no update brings a definitive package back (GET does).
    /// </summary>
    void RemoveCampaign(std::string_view id);

    /// <summary>Whether <see cref="RestartForCampaigns"/> restarts now: a package's change is ready for the next start.</summary>
    bool CanRestartForCampaigns();

    /// <summary>RESTART on CAMPAIGNS: as HD OPTIONS' (<see cref="RestartForHd"/>), putting the packages' change in.</summary>
    void RestartForCampaigns();

    /// <summary>
    /// Port-only (Redux HD): the game's lock (update/MCUpdateLock.h), held shared for the run, as the start took it: a
    /// change of packages that goes in at once takes it exclusive for the swap, so no other copy of the game runs, then
    /// holds it shared again. None (the tests, a build without updates): the swap runs as it is. <see cref="Quit"/> lets
    /// go of it.
    /// </summary>
    void SetGameLock(MCOptionalRef<MCUpdateLock> lock);

    /// <summary>The version running, as shown, or empty without a backend.</summary>
    std::string RunningVersion();

    /// <summary>
    /// The build the game starts as once the update ready goes in (RESTART): the program's new build, or the one running
    /// for content alone; none when it can't be told (the program's backend alone, its version shown without one).
    /// </summary>
    std::optional<uint64_t> ExpectedBuild();

    /// <summary>The game started: looks for a newer version (once a run).</summary>
    void CheckAtStart();

    /// <summary>The update as last reported.</summary>
    const MCStatus& Status();

    /// <summary>Whether an update waits for the player: found, downloading, ready or failed (the UPDATE button lit).</summary>
    bool Waiting();

    /// <summary>
    /// Port-only (Redux HD): whether the update shown brings the HD art a program installed alone came for
    /// (MCContentUpdater::MCOffer::Due, planned with the HD set): until a start puts it in, the game shows the old art
    /// (SPEC-install-and-updates.md's Forced art), as the main menu's line and a notice say
    /// (logistics/MCUpdatePage.h, logistics/MCDueArtNotice.h).
    /// </summary>
    bool DueArt();

    /// <summary>
    /// Port-only (SPEC-menus.md's main menu foot): whether the update shown is that art alone: its own release's content,
    /// with no program and no later release (MCContentUpdater::MCOffer::Later). One that brings more is a release due
    /// besides the art, so the main menu's foot shows its UPDATE beside the art's line.
    /// </summary>
    bool DueArtAlone();

    /// <summary>The player's answer (from the UPDATE page), passed to the backend.</summary>
    void Answer(MCAnswer answer);

    /// <summary>Called after each change of <see cref="Status"/> (the UPDATE button and page); none to stop.</summary>
    void SetListener(std::function<void()> listener);

    /// <summary>
    /// Port-only (Redux HD): how many changes of <see cref="Status"/> have been told (the listener's): a screen showing
    /// it is redone only once this moves (UPDATE's page).
    /// </summary>
    uint64_t Revision();

    /// <summary>The backend's reports: a newer version is out, as shown, with what it brings.</summary>
    void Found(std::string version, std::string notes);

    /// <summary>What the update found brings, when the feed links it instead of holding it.</summary>
    void ReleaseNotes(std::string notes);

    /// <summary>The download's progress: <paramref name="received"/> bytes of <paramref name="expected"/> (0: not known).</summary>
    void Downloading(uint64_t received, uint64_t expected);

    /// <summary>Downloaded and unpacked: ready to install.</summary>
    void Ready();

    /// <summary>The game is to quit so the update installs.</summary>
    void Installing();

    /// <summary>A step failed: <paramref name="error"/> says how (the check itself failing is only logged).</summary>
    void Failed(std::string error);

    /// <summary>
    /// The backend's session ended: an update found and not downloaded goes (none found, or skipped); one ready or
    /// installing stays, as it installs when the game quits, and so does a failure.
    /// </summary>
    void Closed();
}
