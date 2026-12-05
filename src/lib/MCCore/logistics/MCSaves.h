#pragma once

// Port-only (SPEC-menus.md, "Models and views", stage 5): the campaign saves list, which LOAD GAME and SAVE GAME view
// (and the main menu's and the campaigns' CONTINUE will). The saves are the game's own, as today: SavePath's *.sav
// files, the user folder's first, two a mission written by the game (PortArthurBefore_Op%i_Mis%i as it begins,
// PortArthurAfter_Op%i_Mis%i as the next briefing opens; Cermak's in the expansion) and those the player names on SAVE
// GAME. Each is read as the list is refreshed: its campaign, mission and RP (its first packet), the mission's
// briefing's name for it (MCMissionNames) and when it was written (the file's time). Port-only (Redux HD): a save is
// read again only once its file changes (its size or time), and the screens that show the saves have them looked at off
// the game's thread (Look), showing what's known meanwhile.

#include "gui/MCScreenChange.h"

namespace MCMissionLogisticsBridge
{
    struct MCSaveParts;
}

namespace MCFanCampaign
{
    class MCReader;
}
#include "lib/MCOptionalRef.h"

#include <SDL3/SDL_time.h>

class MCFitIniFile;

/// <summary>
/// Port-only (SPEC-menus.md's changes of screen): a save's load as a change's job, run live from its press a step a
/// frame; <see cref="MCSaves::ShowSavedGame"/> ends it once the screen is dark.
/// </summary>
struct MCSavedGameLoad
{
    std::vector<MCScreenChange::MCPiece> Job;
    /// <summary>The load's result once its job has run: 0 loaded, else refused.</summary>
    std::shared_ptr<int32_t> Result;
};

class MCSaves
{
public:
    /// <summary>
    /// Port-only (stage 9, step 2): the load of save <paramref name="name"/> (a campaign's .sav, or a single mission's
    /// .sol) begun (LOAD GAME's, the main menu's CONTINUE and PLAY, 1998's LOAD). Its first piece checks the save; one
    /// that can't be read, or that the load would refuse once begun (MCLogistics::RefusalAhead), is refused there, the
    /// campaign playing kept.
    /// </summary>
    static MCSavedGameLoad LoadSavedGameAhead(std::string_view name, bool campaign);

    /// <summary>
    /// A save's load ended, its job run: the music stopped; on success (<paramref name="result"/> 0) the briefing set up
    /// and the logistics music on. Whether the game took the save (a refused one leaves no campaign).
    /// </summary>
    static bool ShowSavedGame(int32_t result);

    /// <summary>The campaign a save plays (its [Planet] Setting: Port Arthur's, or Cermak's in the expansion).</summary>
    enum class MCCampaign : uint8_t
    {
        Original,
        Expansion,
    };

    /// <summary>When a save was written: as its mission began, as the next briefing opened, or by the player.</summary>
    enum class MCWhen : uint8_t
    {
        Before,
        After,
        Named,
    };

    struct MCSave
    {
        /// <summary>Its file's name, without .sav ("PortArthurBefore_Op2_Mis3", "Kaio, second try").</summary>
        std::string Name;
        /// <summary>Whether its settings could be read: one that can't is listed by its file's name alone.</summary>
        bool Read = false;
        MCCampaign Campaign = MCCampaign::Original;
        MCWhen When = MCWhen::Named;
        /// <summary>
        /// The mission it names (an after save names the one played, the one before the briefing it opens on): its
        /// operation and mission numbers, the operation's and mission's names and its scenario ("mis0203").
        /// </summary>
        int32_t Operation = 0;
        int32_t Mission = 0;
        /// <summary>
        /// Port-only (stage 7): the mission it opens on, its briefing's (the main menu's CONTINUE names it): an after
        /// save's next mission, else the one it names.
        /// </summary>
        int32_t OpensOperation = 0;
        int32_t OpensMission = 0;
        /// <summary>
        /// Port-only (CAMPAIGNS' page): the scenario of the mission it opens on ("mis0204"), whose briefing map the page
        /// shows: an after save's next mission's, else <see cref="Scenario"/>.
        /// </summary>
        std::string OpensScenario;
        std::string OperationName;
        std::string MissionName;
        std::string Scenario;
        uint32_t ResourcePoints = 0;
        /// <summary>When its file was last written; 0 if that can't be told.</summary>
        SDL_Time Saved = 0;
        bool InUserFolder = false;
        bool InGameFolder = false;
        /// <summary>
        /// Port-only (SPEC-campaigns.md): the fan campaign's package it's a save of (in the user folder's
        /// <c>Campaigns\&lt;id&gt;</c>, MCFanCampaign's writes); none: the release's own campaigns'.
        /// </summary>
        std::optional<std::string> Package;
        /// <summary>
        /// Port-only: whether its package was removed: listed by its numbers (its missions' names can't be read), never
        /// loaded or continued.
        /// </summary>
        bool Removed = false;
    };

    /// <summary>How a save went (<see cref="Write"/>).</summary>
    enum class MCWritten : uint8_t
    {
        Saved,
        /// <summary>A name no file can have (<see cref="CanName"/>), refused before anything was written.</summary>
        BadName,
        DiskFull,
        Failed,
    };

    /// <summary>
    /// Port-only (SOLO MISSIONS): the step a single mission's read stopped at, in the order they're read. The game's load
    /// opens the same files, so one stopped before <see cref="NoTitle"/> can't start; one stopped there plays.
    /// </summary>
    enum class MCSoloFault : uint8_t
    {
        /// <summary>Every step read: it plays, named by its briefing.</summary>
        None,
        /// <summary>Its .sol can't be read, or names no mission (General's MissionNumber) or no points.</summary>
        Unreadable,
        /// <summary>Its campaign file ("campaign" and its name, as the game's load opens it) is missing or unreadable.</summary>
        NoCampaign,
        /// <summary>Its mission number names none of its campaign file's scenarios.</summary>
        MissionPast,
        /// <summary>Its scenario's mission file is missing or can't be read.</summary>
        NoMission,
        /// <summary>Its mission file names no briefing (its Campaign block's BriefingFile).</summary>
        NoBriefingFile,
        /// <summary>Its briefing is missing or can't be read.</summary>
        NoBriefing,
        /// <summary>
        /// Its briefing has no title in 1998's layout (starred lines under the dispatch's head) and ui/missions.json
        /// doesn't name it: it plays, named by the briefing's first heading, else by its file's name.
        /// </summary>
        NoTitle,
    };

    /// <summary>Where a single mission's read stopped: the step, and the file it looked for there.</summary>
    struct MCSoloStop
    {
        MCSoloFault Fault = MCSoloFault::None;
        /// <summary>The file by its name in the game ("campaignASD.fit", "xsbrf0401.TXT"); empty for none.</summary>
        std::string File;
        /// <summary>Whether that file wasn't found (else it was, but couldn't be read or lacked what was looked for).</summary>
        bool Missing = false;
    };

    /// <summary>
    /// Port-only (SPEC-menus.md's stage 7, SOLO MISSIONS): a single mission shipped, a .sol in SavePath (a save of a
    /// campaign of one mission, its master file "campaign" and its name): its briefing's name for its mission, and what
    /// it starts with.
    /// </summary>
    struct MCSolo
    {
        /// <summary>Its file's name, without .sol ("ACEHUNT"), as the game loads it.</summary>
        std::string Name;
        /// <summary>Where its read stopped: one that can't start is listed by its file's name and why.</summary>
        MCSoloStop Stop{.Fault = MCSoloFault::Unreadable};
        /// <summary>
        /// The mission by its briefing's name ("Destroy All Aces"); with no title in 1998's layout, by its briefing's
        /// first heading; else, and for one that can't start, by its file's name.
        /// </summary>
        std::string MissionName;
        /// <summary>Its mission's briefing file (the mission FIT's BriefingFile), as res/ui/missions.json names it.</summary>
        std::string Briefing;
        uint32_t ResourcePoints = 0;
        /// <summary>The tons that drop (its mission's MaxTonnage).</summary>
        int32_t Tons = 0;
        /// <summary>The units it starts with (its force's 'Mechs and vehicles); none for the shipped three.</summary>
        int32_t Units = 0;
        /// <summary>
        /// Port-only (Redux HD): the game paths its read opened, in order (its .sol, then its campaign file, mission file
        /// and briefing as far as it got), so <see cref="MCSaves::KeptSolos"/> tells when it changed.
        /// </summary>
        std::vector<std::string> Files;

        /// <summary>Whether PLAY can start it: every step read, but perhaps its briefing's title.</summary>
        bool Plays() const { return Stop.Fault == MCSoloFault::None || Stop.Fault == MCSoloFault::NoTitle; }
    };

    /// <summary>What a campaign save's settings (its first packet) say of it.</summary>
    struct MCSettings
    {
        /// <summary>Its [Planet] Setting (Port Arthur's without one).</summary>
        MCCampaign Campaign = MCCampaign::Original;
        /// <summary>Its MissionNumber: the scenario of its campaign's master mission file it opens on.</summary>
        int32_t MissionNumber = 0;
        uint32_t ResourcePoints = 0;

        bool operator==(const MCSettings&) const = default;
    };

    /// <summary>
    /// The settings of the save <paramref name="gamePath"/>, as the saves list and 1998's load and save screens read
    /// them; none, and the log told naming it, when the file can't be read (empty, cut short, not a save), or they name
    /// a campaign the game doesn't have, or no mission or points. Such a save is damaged: listed by its name alone.
    /// </summary>
    static std::optional<MCSettings> ReadSettings(const std::string& gamePath);

    /// <summary>
    /// The single missions on disk, by their files' names. Port-only (Redux HD, the WIP 15 review's Other 5): kept, each
    /// read once and read again only when a file its read opened (<see cref="MCSolo::Files"/>) has changed (its size or
    /// time, or it came or went): new ones read, gone ones dropped. SOLO MISSIONS' preparation reads them ahead while
    /// the main menu shows, so its press reads none; each open read them all in the press.
    /// </summary>
    const std::vector<MCSolo>& KeptSolos();

    /// <summary>For the tests: the single missions read (their files opened) since the game started.</summary>
    uint64_t SoloReads() const { return _SoloReads; }

    /// <summary>
    /// Port-only (the WIP 15 review): the single mission whose campaign file is <paramref name="master"/> (MCLogistics'
    /// MissionName for a .sol: "campaign" and its name), by its name as SOLO MISSIONS lists it; empty for another.
    /// </summary>
    static std::string SoloOf(std::string_view master);

    /// <summary>The game's list (read when a screen refreshes it).</summary>
    static MCSaves& Game();

    /// <summary>
    /// The saves on disk looked at again now, newest first (a look under way taken in first): only a save whose file
    /// changed since it was read (its size or time) is read again.
    /// </summary>
    void Refresh();

    /// <summary>
    /// Port-only (Redux HD): the saves on disk looked at again off the game's thread, as <see cref="Refresh"/> looks;
    /// the list stays as it is until <see cref="Update"/> takes the look in. Asked while a look runs, nothing more.
    /// </summary>
    void Look();

    /// <summary>
    /// Port-only (Redux HD): a look ended (<see cref="Look"/>) taken in: the list as it found it, and
    /// <see cref="Revision"/> counting it when a save changed. From the game's thread, each frame a screen shows saves.
    /// </summary>
    void Update();

    /// <summary>Whether a look runs (<see cref="Look"/>), or has ended and waits for <see cref="Update"/>.</summary>
    bool Looking() const { return _Look != nullptr; }

    /// <summary>
    /// Port-only (SPEC-campaigns.md): a look or a write under way waited for and taken in, so nothing reads the game's
    /// files off the game's thread (its data about to change in place: MCFanCampaign::Change).
    /// </summary>
    void Settle() { FinishLook(); }

    /// <summary>
    /// Port-only (Redux HD): the look under way (<see cref="Look"/>) waited for and taken in, the disk not looked at
    /// again (the main menu's first show, whose look began as it was made); with none, a look now (<see cref="Refresh"/>).
    /// </summary>
    void TakeLook();

    /// <summary>Whether the save folder holds a single mission (a .sol), as the last look found.</summary>
    bool HasSolos() const { return _Solos; }

    /// <summary>
    /// Every save, newest first: port-only (SPEC-campaigns.md), every campaign's, the release's and each fan campaign's
    /// (MCFanCampaign::Known's packages, a removed one's too).
    /// </summary>
    const std::vector<MCSave>& All() const;

    /// <summary>
    /// The saves of <paramref name="campaign"/> (every campaign's without one), newest first, of the data in play
    /// (MCFanCampaign::InPlayId's), or of <paramref name="package"/>'s (none: the release's own).
    /// </summary>
    std::vector<std::reference_wrapper<const MCSave>> Of(std::optional<MCCampaign> campaign) const;
    std::vector<std::reference_wrapper<const MCSave>> Of(std::optional<MCCampaign> campaign,
                                                         const std::optional<std::string>& package) const;

    /// <summary>
    /// The newest save that can be read, of <paramref name="campaign"/> or any, of the data in play or of
    /// <paramref name="package"/>'s; none without one.
    /// </summary>
    MCOptionalRef<const MCSave> Latest(std::optional<MCCampaign> campaign = std::nullopt) const;
    MCOptionalRef<const MCSave> Latest(std::optional<MCCampaign> campaign,
                                       const std::optional<std::string>& package) const;

    /// <summary>
    /// Port-only (SPEC-campaigns.md: the main menu's CONTINUE): the newest save that can be loaded, of every campaign:
    /// read, its package not removed; none without one.
    /// </summary>
    MCOptionalRef<const MCSave> LatestOfAll() const;

    /// <summary>
    /// The save named <paramref name="name"/> (case ignored, as the file systems do) of the data in play, or of
    /// <paramref name="package"/>'s; none if there's none.
    /// </summary>
    MCOptionalRef<const MCSave> Find(std::string_view name) const;
    MCOptionalRef<const MCSave> Find(std::string_view name, const std::optional<std::string>& package) const;

    /// <summary>What saving as a name would write over: whether a save's file is there, and which listed save it is.</summary>
    struct MCWrittenOver
    {
        bool Exists = false;
        /// <summary>The listed save the file is; none for one not listed (another copy of the game's, saved since).</summary>
        MCOptionalRef<const MCSave> Listed;
    };

    /// <summary>
    /// Port-only (Redux HD): what saving as <paramref name="name"/> would write over, the disk asked now: the listed save
    /// of that name, or the file the disk takes the name for (one listed by a name differing past ASCII's case, "Écho"
    /// for "écho", as Windows' and the Mac's usual disks fold it; or one another copy of the game sharing the folder
    /// saved since the list was read).
    /// </summary>
    MCWrittenOver WrittenOver(std::string_view name) const;

    /// <summary>
    /// The save named <paramref name="name"/> deleted (both folders' copies) and taken off the list (the folder not
    /// looked at again); a name with a folder's mark in it (\ or /) is refused, as it names another file.
    /// </summary>
    /// <returns>Whether it's gone.</returns>
    bool Delete(std::string_view name);
    /// <summary>The same for a save of <paramref name="package"/>'s (none: the release's own).</summary>
    bool Delete(std::string_view name, const std::optional<std::string>& package);

    /// <summary>
    /// The campaign saved now as <paramref name="name"/>, over a save of that name as the game writes its own, and the
    /// list read again. A name no file can have, and a disk without room for a save, are refused before anything is
    /// written. OB-200 (fixed): past them the save is written beside the old one and renamed over it once it's
    /// whole on the disk (MCMissionLogisticsBridge::LogisticsSaveGame), so one that fails, or a crash or power cut while
    /// it's written, keeps the old save; 1998's wrote the file afresh where it was, and its OVERWRITE deleted the save
    /// first (to clear a CD install's read-only flag), so either lost the old one.
    /// </summary>
    MCWritten Write(std::string_view name);

    /// <summary>
    /// Port-only (Redux HD): SAVE GAME's <see cref="Write"/>, its disk's work off the game's thread: refused at once as
    /// Write refuses (or when a part can't be made); else the campaign's parts made in memory now (the WIP 15 review's
    /// Other 4: nothing packed or written in the press), then packed, written beside the old save, put in its place
    /// (flushed, renamed, its folder flushed) and the saves looked at again on a thread of its own. None then:
    /// <see cref="WriteEnded"/> tells how it went.
    /// </summary>
    std::optional<MCWritten> BeginWrite(std::string_view name);

    /// <summary>
    /// Port-only (Redux HD): the write begun (<see cref="BeginWrite"/>) once it has ended, taken in (the list as its look
    /// found it), from the game's thread each frame: how it went; none while it runs, or with none begun.
    /// </summary>
    std::optional<MCWritten> WriteEnded();

    /// <summary>Whether a write begun runs, or has ended and waits for <see cref="WriteEnded"/>.</summary>
    bool Writes() const { return (_Look != nullptr && _Look->Writing.has_value()) || _Written.has_value(); }

    /// <summary>The first default name with no save (the game's "savegame%03i", from 0, as today); none past 999.</summary>
    static std::optional<std::string> FreeName();

    /// <summary>
    /// The save the campaign would make now (SAVE GAME's "This save"): <paramref name="campaign"/>'s scenario
    /// <paramref name="mission"/> (the logistics' CurrentMission) with <paramref name="points"/> RP, named, unwritten.
    /// </summary>
    static MCSave Unsaved(MCCampaign campaign, int32_t mission, uint32_t points);

    /// <summary>
    /// Whether <paramref name="name"/> can name a save's file on every system the game runs on: not empty or blank, no
    /// folder, drive or control character in it, not ending in a dot or a space, and not a name Windows keeps for a
    /// device (CON, PRN, AUX, NUL, COM0-9, LPT0-9, with or without an extension).
    /// </summary>
    static bool CanName(std::string_view name);

    /// <summary>Counts every change of the list, so a view can tell when to read it again.</summary>
    uint64_t Revision() const;

    /// <summary>
    /// Port-only (CAMPAIGNS): campaign <paramref name="campaign"/>'s missions (its master mission file's scenarios up to its
    /// LastScenario, read once), and the scenario its first one plays ("mis0101"); none, and empty, when its data can't be read.
    /// </summary>
    size_t MissionsOf(MCCampaign campaign);
    std::string FirstScenarioOf(MCCampaign campaign);
    /// <summary>
    /// Port-only (SPEC-campaigns.md): the same of package <paramref name="package"/>'s campaign (none: the release's own),
    /// its data read without playing it (MCFanCampaign::MCReader) unless it's in play; none for a package the game
    /// folder hasn't.
    /// </summary>
    size_t MissionsOf(MCCampaign campaign, const std::optional<std::string>& package);
    std::string FirstScenarioOf(MCCampaign campaign, const std::optional<std::string>& package);

    /// <summary>The campaign's name ("Original campaign") and its short one, for a list's column ("Original").</summary>
    static std::string_view CampaignName(MCCampaign campaign);
    static std::string_view CampaignShortName(MCCampaign campaign);

    /// <summary>Resource points as the menus write them, their thousands marked: "325,000".</summary>
    static std::string PointsText(uint32_t points);

    /// <summary>When a save was written, for a list: "Today 21:52", "Yesterday 23:05", "18 Nov 23:30", "18 Nov 2025".</summary>
    std::string DateText(SDL_Time saved) const;

    /// <summary>The same in a sentence: "today at 21:52", "yesterday at 23:05", "on 18 Nov at 23:30".</summary>
    std::string DateSentence(SDL_Time saved) const;

    /// <summary>For the tests: the clock the dates are told by (the system's, local time, without one).</summary>
    void SetClock(std::function<SDL_Time()> clock);

    /// <summary>For the tests: the bytes free on the saves' disk (the disk's own without one).</summary>
    void SetRoom(std::function<std::uintmax_t()> room) { _Room = std::move(room); }

    /// <summary>For the tests: how a save's file is deleted, whether it's gone (MCFileSystem::RemoveSave without one).</summary>
    void SetRemove(std::function<bool(std::string_view gamePath)> remove) { _Remove = std::move(remove); }

    /// <summary>
    /// For the tests: how a write begun (<see cref="BeginWrite"/>) packs and commits its save's parts, on the write's own
    /// thread (MCMissionLogisticsBridge::CommitSave without one).
    /// </summary>
    void SetCommit(std::function<int32_t(const MCMissionLogisticsBridge::MCSaveParts&)> commit)
    {
        _Commit = std::move(commit);
    }

    /// <summary>For the tests: the saves read (their files opened) since the game started, by refreshes and looks.</summary>
    uint64_t ReadCount() const { return _Reads; }

    /// <summary>Port-only: how many looks at the save folder were taken in (the tests').</summary>
    uint64_t LookCount() const { return _Looks; }

private:
    /// <summary>The campaigns (<see cref="MCCampaign"/>'s).</summary>
    static constexpr size_t Campaigns = 2;
    /// <summary>The data folders the scenarios and names are read from: the game's and the launcher's.</summary>
    static constexpr size_t DataRoots = 2;

    /// <summary>A campaign's master mission file's scenarios: each one's file and its operation and mission numbers.</summary>
    struct MCScenario
    {
        std::string File;
        int32_t Operation = 0;
        int32_t Mission = 0;
        /// <summary>
        /// Whether the campaign plays it: up to its <c>LastScenario</c>, where the campaign ends (the original's master
        /// file lists 71 scenarios and plays 30).
        /// </summary>
        bool InCampaign = true;
        /// <summary>
        /// Port-only (SPEC-campaigns.md): a leading scenario whose mission file its data hasn't, which no start plays
        /// (Exodus's and Xenocide's first, placeholders: their start files begin at the next).
        /// </summary>
        bool Absent = false;
    };

    /// <summary>The scenario a campaign's first mission plays: its first one its data has; none when it has none.</summary>
    static std::string FirstOf(const std::vector<MCScenario>& scenarios);

    /// <summary>What a scenario's briefing names, read once (the game's data doesn't change while it runs).</summary>
    struct MCNamed
    {
        std::string Operation;
        std::string Mission;
    };

    /// <summary>
    /// Port-only (SPEC-campaigns.md): a campaign's data a look reads saves of: the release's own or a fan campaign's
    /// package (none: the release's), its name as its <c>campaign.json</c> gives it (its version in it: what's kept of its
    /// data is read again once it changes), whether it was removed, and the reader of its data (none: the data in play,
    /// read as the game reads its files).
    /// </summary>
    struct MCLookedCampaign
    {
        std::optional<std::string> Package;
        std::string Name;
        bool Removed = false;
        std::shared_ptr<MCFanCampaign::MCReader> Reader;
    };

    /// <summary>A campaign's data's scenarios and names, as read once (<see cref="KeptFacts"/>).</summary>
    struct MCFacts
    {
        /// <summary>The package's name they were read for (MCLookedCampaign's).</summary>
        std::string Name;
        /// <summary>Its campaigns' scenarios, by campaign, and their names by scenario (lower case).</summary>
        std::array<std::optional<std::vector<MCScenario>>, Campaigns> Scenarios;
        std::unordered_map<std::string, MCNamed> Named;
    };

    /// <summary>A save's file as a look found it: its name, where it is, its size and time, and its settings as read.</summary>
    struct MCSeen
    {
        std::string Name;
        bool InUserFolder = false;
        bool InGameFolder = false;
        std::filesystem::path File;
        std::uintmax_t Size = 0;
        std::filesystem::file_time_type Written;
        /// <summary>When it was written, as SDL tells time (0 if that can't be told).</summary>
        SDL_Time Saved = 0;
        /// <summary>Its settings; none for a damaged save.</summary>
        std::optional<MCSettings> Settings;
        /// <summary>Port-only: its campaign's package (none: the release's), and whether it was removed.</summary>
        std::optional<std::string> Package;
        bool Removed = false;

        /// <summary>Whether it's the same file as <paramref name="other"/>, unchanged.</summary>
        bool Same(const MCSeen& other) const;
    };

    /// <summary>
    /// What a look found: the save folder it looked in, its saves (and how many it read), whether it has a .sol; the
    /// campaigns it looked at (their readers, their archives opened, name their saves' missions as it's taken in).
    /// </summary>
    struct MCLooked
    {
        std::string Folder;
        std::vector<MCSeen> Saves;
        uint64_t Reads = 0;
        bool Solos = false;
        std::vector<MCLookedCampaign> Campaigns;
    };

    /// <summary>
    /// A look off the game's thread (<see cref="Look"/>): its thread, and what it found once it's done. A write's
    /// (<see cref="BeginWrite"/>) commits the save first: its name, and the commit's result once done.
    /// </summary>
    struct MCLookJob
    {
        std::atomic<bool> Done = false;
        MCLooked Looked;
        std::optional<std::string> Writing;
        int32_t Committed = 0;
        std::jthread Thread;
    };

    /// <summary>
    /// The saves in save folder <paramref name="folder"/> of each of <paramref name="campaigns"/>, each read unless
    /// <paramref name="known"/> has its file unchanged. From any thread: it reads the save folder's files only, as the
    /// read-ahead's threads do, and opens the archives of a campaign not in play whose saves it read.
    /// </summary>
    static MCLooked LookIn(const std::string& folder, const std::vector<MCSeen>& known,
                           std::vector<MCLookedCampaign> campaigns);

    /// <summary>
    /// The campaigns a look reads saves of (the game's thread's): the data in play's, then the release's own when a fan
    /// campaign is in play, then every other package the game knows (MCFanCampaign::Known), each with a reader.
    /// </summary>
    static std::vector<MCLookedCampaign> CampaignsToLook();

    /// <summary>The data in play's campaign, read as the game reads its files (no reader).</summary>
    static MCLookedCampaign InPlayCampaign();

    /// <summary>Whether <paramref name="package"/> is the one in play (none: the release's own).</summary>
    static bool InPlay(const std::optional<std::string>& package);

    /// <summary><paramref name="campaign"/>'s data's scenarios and names as kept, forgotten when its package's name changed.</summary>
    MCFacts& KeptFacts(const MCLookedCampaign& campaign);

    /// <summary>A look taken in: the list made again from it when a save changed; none of it when the folder has since.</summary>
    void TakeIn(MCLooked looked);

    /// <summary>The look running or done, waited for and taken in; nothing without one.</summary>
    void FinishLook();

    /// <summary>
    /// Campaign <paramref name="campaign"/>'s scenarios (its master mission file's), read once, of the data in play or of
    /// <paramref name="data"/>'s.
    /// </summary>
    const std::vector<MCScenario>& ScenariosOf(MCCampaign campaign);
    const std::vector<MCScenario>& ScenariosOf(MCCampaign campaign, const MCLookedCampaign& data);
    /// <summary>The same of package <paramref name="package"/>'s (none: the release's own); none for one not installed.</summary>
    const std::vector<MCScenario>& ScenariosOf(MCCampaign campaign, const std::optional<std::string>& package);
    /// <summary>
    /// Whether the game's data folders changed since the scenarios and names were read (the tests' own installs, a fan
    /// campaign's data changed in place): they're forgotten then, to be read again.
    /// </summary>
    bool DataChanged();

    /// <summary>The single mission <paramref name="name"/>'s .sol read (<see cref="KeptSolos"/>).</summary>
    static MCSolo ReadSolo(std::string name);

    /// <summary>A file as the disk holds it now: where its game path leads, whether it's there, its size and time.</summary>
    struct MCFileStamp
    {
        std::filesystem::path File;
        bool There = false;
        std::uintmax_t Size = 0;
        std::filesystem::file_time_type Written;

        bool operator==(const MCFileStamp&) const = default;
    };

    /// <summary>Game path <paramref name="gamePath"/>'s file's stamp now.</summary>
    static MCFileStamp StampOf(const std::string& gamePath);

    /// <summary>A single mission as read (<see cref="KeptSolos"/>), its .sol's game path, and its files' stamps then.</summary>
    struct MCKeptSolo
    {
        std::string Path;
        MCSolo Solo;
        std::vector<MCFileStamp> Stamps;
    };

    /// <summary>
    /// The scenarios a campaign's master mission file lists, read as the load reads it (MCMission::ReadMissionLists);
    /// the error when it can't be read (MCFile's, FILE_NOT_FOUND for none; a block or entry the load needs missing;
    /// MCMission::EmptyList for no scenario), the log told naming it. From the data in play, or through
    /// <paramref name="reader"/>.
    /// </summary>
    static std::expected<std::vector<MCScenario>, int32_t> OpenScenarios(
        std::string_view master, MCOptionalRef<MCFanCampaign::MCReader> reader = std::nullopt);
    /// <summary>The same, none when it can't be read.</summary>
    static std::vector<MCScenario> ReadScenarios(std::string_view master,
                                                 MCOptionalRef<MCFanCampaign::MCReader> reader = std::nullopt);
    /// <summary>
    /// <paramref name="save"/>'s mission <paramref name="scenario"/>, named by its briefing (read once), of the data in
    /// play or of <paramref name="data"/>'s.
    /// </summary>
    void NameMission(MCSave& save, const MCScenario& scenario);
    void NameMission(MCSave& save, const MCScenario& scenario, const MCLookedCampaign& data);
    /// <summary>
    /// <paramref name="save"/> told from its <paramref name="settings"/>: its campaign, mission and points, from
    /// <paramref name="data"/>'s campaign; a removed package's by its name's numbers alone.
    /// </summary>
    void ReadSave(MCSave& save, const MCSettings& settings, const MCLookedCampaign& data);
    SDL_Time Now() const;
    /// <summary>Whether the saves' disk has room for a save.</summary>
    bool HasRoom() const;
    /// <summary>How the write of <paramref name="name"/> went, by its result (0, or the bridge's error).</summary>
    MCWritten WrittenOf(std::string_view name, int32_t result) const;

    std::vector<MCSave> _Saves;
    uint64_t _Revision = 0;
    /// <summary>The save files as the last look found them, in the save folder it looked in.</summary>
    std::vector<MCSeen> _Seen;
    std::string _SeenFolder;
    bool _Solos = false;
    uint64_t _Reads = 0;
    uint64_t _Looks = 0;
    std::unique_ptr<MCLookJob> _Look;
    /// <summary>How the write begun went, once its look is taken in, until <see cref="WriteEnded"/> tells it.</summary>
    std::optional<MCWritten> _Written;
    /// <summary>
    /// The campaigns' scenarios and names, read once from the game's data folders (the game's, the launcher's): by
    /// package (port-only, SPEC-campaigns.md: the release's own by an empty one).
    /// </summary>
    std::map<std::string, MCFacts> _Facts;
    std::array<std::filesystem::path, DataRoots> _DataRoots;
    std::function<SDL_Time()> _Clock;
    std::function<std::uintmax_t()> _Room;
    std::function<bool(std::string_view gamePath)> _Remove;
    std::function<int32_t(const MCMissionLogisticsBridge::MCSaveParts&)> _Commit;
    /// <summary>The single missions as last read (<see cref="KeptSolos"/>), by their files' names, and their rows.</summary>
    std::vector<MCKeptSolo> _KeptSolos;
    std::vector<MCSolo> _Solo;
    uint64_t _SoloReads = 0;
};
