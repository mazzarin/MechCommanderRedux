#pragma once

#include "logistics/MCSaves.h"
#include "main/MCFanCampaign.h"
#include "main/MCUpdater.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/// <summary>
/// Port-only (SPEC-menus.md's stage 7, "Models and views"): what the main menu and its submenus show, read from the game
/// as each shows, and what their choices do, apart from their screens (logistics/MCMainMenuScreen, the views): the logic
/// 1998's main menu (mainScreen.fit's buttons and their enabling, logistics/MCMainMenu.cpp's callbacks) and MULTIPLAYER
/// ACCESS (mpscreen.fit) held, so stage 9 takes their screens out without it.
/// </summary>
namespace MCMainMenuModel
{
    /// <summary>The main menu's choices that come and go, and the lines under them.</summary>
    struct MCChoices
    {
        /// <summary>RETURN TO GAME: between missions (a campaign's or a single mission's briefing behind the menu).</summary>
        bool Returns = false;
        /// <summary>Where it returns: "Original campaign · Operation 1, Mission 1", "Solo mission".</summary>
        std::string ReturnLine;
        /// <summary>SAVE GAME: between a campaign's missions (1998's SAVE, not after a single mission's).</summary>
        bool Saves = false;
        /// <summary>The save CONTINUE plays, the latest (none: no CONTINUE; between missions RETURN TO GAME leads).</summary>
        std::string Latest;
        /// <summary>The fan package whose campaign that save is (MCFanCampaign); none: the release's own.</summary>
        std::optional<std::string> LatestPackage;
        /// <summary>Where CONTINUE opens: "Original campaign · Operation 2, Mission 3".</summary>
        std::string ContinueLine;
        /// <summary>SOLO MISSIONS: the game has single missions.</summary>
        bool Solo = false;
    };

    /// <summary>The choices as the saves known now tell them (MCSaves::Look reads them again).</summary>
    MCChoices Choices();

    /// <summary>
    /// Port-only (SPEC-campaigns.md): a campaign's names, by its slot and package (none: the release's own) among
    /// <paramref name="known"/> (MCFanCampaign::Known's): its whole one, for CONTINUE's line, LOAD GAME's stepper and a
    /// save's page ("Original campaign", "Darkest Hours: Original Campaign Merge"), and its short one, for LOAD GAME's
    /// column ("Original", "DH Original"). A package the game doesn't know is named by its id.
    /// </summary>
    struct MCCampaignNames
    {
        std::string Whole;
        std::string Short;
    };

    MCCampaignNames NamesOf(MCSaves::MCCampaign campaign, const std::optional<std::string>& package,
                            const std::vector<MCFanCampaign::MCPackage>& known);

    /// <summary>The packages the game knows now (MCFanCampaign::Known, in the game's and the user's folders).</summary>
    std::vector<MCFanCampaign::MCPackage> KnownPackages();

    /// <summary>Where a campaign stands, as its rows say it: "Operation 2, Mission 3".</summary>
    std::string Stands(int32_t operation, int32_t mission);

    /// <summary>A row of CAMPAIGNS or SOLO MISSIONS: its name and the line under it.</summary>
    struct MCRow
    {
        std::string Title;
        std::string Line;
    };

    /// <summary>
    /// Port-only (SPEC-campaigns.md): where a fan campaign's package is, as CAMPAIGNS shows it (main/MCUpdater.h's
    /// MCCampaignPackage): got (it plays), not got (GET), waiting to download (chosen, its download not begun: no
    /// action), downloading (STOP), stopped (RESUME), failed (RETRY), its change in at the next start (RESTART), or being
    /// taken out (a moment's work).
    /// </summary>
    enum class MCPackageStage : uint8_t
    {
        Got,
        NotGot,
        Waiting,
        Downloading,
        Stopped,
        Failed,
        NextStart,
        Removing,
    };

    /// <summary>
    /// Port-only (SPEC-campaigns.md): a package's stage and what's said of it: its row's words in place of where the
    /// player is when it isn't got ("128 MB to download", "Downloading: 52 of 128 MB"); its page's sentence (the
    /// download's, its error, or why it waits), an error's in red; its meter (the share in; none below 0); and whether
    /// REMOVE takes it out (got, and the updater's to take out: none of its change under way).
    /// </summary>
    struct MCPackageState
    {
        MCPackageStage Stage = MCPackageStage::Got;
        std::string Status;
        std::string Say;
        bool SayFailed = false;
        double Meter = -1;
        bool Removable = false;
    };

    /// <summary>
    /// The state of a package <paramref name="got"/> or not from the updater's <paramref name="package"/>: none for a
    /// package it doesn't list (a copy without updates, the tests'), which plays, REMOVE not offered.
    /// </summary>
    MCPackageState PackageState(MCOptionalRef<const MCUpdater::MCCampaignPackage> package, bool got);

    /// <summary>
    /// Port-only (SPEC-campaigns.md): the action a package at <paramref name="stage"/> offers in its screen's main
    /// action's place (CAMPAIGNS', SOLO MISSIONS'): "Get", "Stop" (drawn plain), "Resume", "Retry", "Restart" (where the
    /// game can start again); empty for none (got, waiting, being taken out).
    /// </summary>
    std::string_view PackageWord(MCPackageStage stage);

    /// <summary>That action on package <paramref name="id"/>: its download got, stopped, resumed or tried again, or the game started again.</summary>
    void PressPackage(const std::string& id, MCPackageStage stage);

    /// <summary>
    /// Port-only (SPEC-campaigns.md): the updater's fan campaigns' packages, the release's in its list's order (got or
    /// not), as CAMPAIGNS and SOLO MISSIONS list them (the tests' when set).
    /// </summary>
    const std::vector<MCUpdater::MCCampaignPackage>& OfferedPackages();

    /// <summary>A package's size as a page gives it ("127.9 MB"); empty when it isn't known.</summary>
    std::string SizeOf(uint64_t bytes);

    /// <summary>
    /// Port-only (SPEC-campaigns.md, "What the player sees"): a campaign CAMPAIGNS lists, with what its row and page
    /// show and what its actions play: the release's two now (MechCommander Gold's), a fan package's campaigns later,
    /// each from its campaign.json (its group, name, authors, missions and picture).
    /// </summary>
    struct MCCampaignEntry
    {
        /// <summary>The group it's listed under: "MechCommander Gold" (the release's own).</summary>
        std::string Group;
        /// <summary>Its name ("MechCommander", "Desperate Measures") and its authors ("FASA Interactive").</summary>
        std::string Name;
        std::string Authors;
        /// <summary>Port-only (SPEC-campaigns.md): its authors on its page, where they're longer than its row's.</summary>
        std::string PageAuthors;
        /// <summary>Its missions (its master mission file's scenarios); 0 when its data can't be read.</summary>
        size_t Missions = 0;
        /// <summary>Where the player is: the mission its latest save opens on ("Operation 2, Mission 3"), or "Not started".</summary>
        std::string Played;
        /// <summary>The save its CONTINUE plays, its latest; empty: not started (NEW CAMPAIGN its main action).</summary>
        std::string Latest;
        /// <summary>
        /// The mission whose briefing map its page shows (you, 5 Dec): the one CONTINUE plays, else its first ("mis0101");
        /// empty when its data can't be read.
        /// </summary>
        std::string Scenario;
        /// <summary>
        /// That briefing map's picture as the page names it (MCRmlArt::MapSource: from its own data, in play or not);
        /// empty for none.
        /// </summary>
        std::string Picture;
        /// <summary>The game's campaign it plays: LOAD's saves, NEW CAMPAIGN's start.</summary>
        MCSaves::MCCampaign Campaign = MCSaves::MCCampaign::Original;
        /// <summary>The fan package it's in (MCFanCampaign), whose data its actions play; none: the release's own.</summary>
        std::optional<std::string> Package;
        /// <summary>Its package's name as the menus give it ("Darkest Hours": REMOVE names it), and its files' bytes.</summary>
        std::string PackageTitle;
        uint64_t Bytes = 0;
        /// <summary>
        /// Port-only (SPEC-campaigns.md): its package's stage (the release's own: got); what its row says in place of
        /// where the player is when it isn't got ("128 MB to download", "Downloading: 52 of 128 MB"); its page's sentence
        /// (the download's, its error, or why it waits), an error's in red; and its meter (the share in; none below 0).
        /// </summary>
        MCPackageStage Stage = MCPackageStage::Got;
        std::string Status;
        std::string Say;
        bool SayFailed = false;
        double Meter = -1;
        /// <summary>What a merge holds, its page's line ("MechCommander's campaign with X-Ray, Xenocide and Exodus, in one.").</summary>
        std::string Summary;
        /// <summary>
        /// Its page's SIZE: its package's, naming the package's other campaigns, which come with it ("132 MB, with
        /// X-Ray"); empty for the release's own.
        /// </summary>
        std::string Size;
        /// <summary>Whether REMOVE takes its package out: got, and the updater's to take out (none of its change under way).</summary>
        bool Removable = false;

        /// <summary>Its row's line: "FASA Interactive · 30 missions · Operation 2, Mission 3".</summary>
        std::string Line() const;
        /// <summary>The line past its credit ("30 missions · Operation 2, Mission 3"), and its credit as the line starts.</summary>
        std::string Rest() const;
        std::string LineCredit() const;
    };

    /// <summary>CAMPAIGNS' list, in its groups' order, and the one picked as it opens (the latest save's, else the first).</summary>
    struct MCCampaignList
    {
        std::vector<MCCampaignEntry> Campaigns;
        int Opens = 0;
    };

    /// <summary>
    /// CAMPAIGNS as the saves known now tell it (MCSaves::Look reads them again), its fan campaigns as the updater has
    /// their packages (MCUpdater::CampaignPackages: the release's, got or not), then any other package in the game folder.
    /// </summary>
    MCCampaignList Campaigns();

    /// <summary>
    /// Port-only (SPEC-campaigns.md): REMOVE on package <paramref name="id"/>: when its data plays or its campaign is held,
    /// the game's own data changed back to first (over the painting, as MULTIPLAYER's), the campaign it holds let go;
    /// then taken out (MCUpdater::RemoveCampaign). Its saves stay.
    /// </summary>
    void RemovePackage(const std::string& id);

    /// <summary>
    /// Port-only (Redux HD): why a single mission whose read stopped at <paramref name="stop"/> can't start, naming the
    /// file: "Its campaign file campaignASD.fit is missing."; empty for one that plays.
    /// </summary>
    std::string SoloRefusal(const MCSaves::MCSoloStop& stop);

    /// <summary>
    /// The menus' foot: the version running ("Redux HD 0.6.3"; none without an updater); UPDATE's word while an update
    /// to a release waits (UpdateButtonText: "Update to 0.7.1", or "Update" for the release running's content alone);
    /// and, while the HD art a program installed alone came for downloads or waits for its restart (MCUpdater::DueArt),
    /// its line (logistics/MCUpdateModel.h's DueArtLineText: "HD art: 120 of 340 MB", "New HD art is in"). That art
    /// alone names no release: a bare "Update" beside its line while it downloads (its page has the meter and STOP),
    /// RESTART in UPDATE's place once it's in where the game can start again, and the bare "Update" alone once it failed
    /// (its page says why, RETRY). A release due besides it keeps its UPDATE beside the art's line, and RESTART is then
    /// UPDATE's page's alone (the foot can't hold the version line, the art's line, RESTART and UPDATE).
    /// </summary>
    struct MCFoot
    {
        std::string Version;
        std::string Update;
        std::string Art;
        bool Restart = false;

        bool operator==(const MCFoot&) const = default;
    };

    MCFoot Foot();

    /// <summary>The foot's RESTART: the art in, the game starts again with it, as UPDATE's RESTART does.</summary>
    void RestartForArt();

    /// <summary>
    /// MULTIPLAYER entered (1998's MULTIPLAYER ACCESS): no single mission's game, the multiplayer game made and started
    /// (the main menu lets it go: <see cref="ToMainMenu"/>), logistics' state 1998's screen's.
    /// </summary>
    void EnterMultiplayer();

    /// <summary>MULTIPLAYER's network: whether there is one, and whether this build offers internet games.</summary>
    struct MCNetwork
    {
        bool Network = true;
        bool Internet = false;
    };

    MCNetwork LookForNetwork();

    /// <summary>INTERNET's line once the count comes: "37 players online", "1 player online".</summary>
    std::string OnlineText(int32_t online);

    /// <summary>For the tests: whether MULTIPLAYER finds a network (none: it looks).</summary>
    void SetNetworkForTests(std::optional<bool> network);

    /// <summary>
    /// For the tests (port-only, SPEC-campaigns.md): the fan campaigns' packages as the updater would have them, in
    /// place of MCUpdater::CampaignPackages (none: the updater's).
    /// </summary>
    void SetPackagesForTests(std::optional<std::vector<MCUpdater::MCCampaignPackage>> packages);

    /// <summary>
    /// The load of save <paramref name="name"/> into its briefing (CONTINUE, a campaign's CONTINUE, PLAY) begun, for its
    /// change's job; <see cref="Played"/> ends it once the screen is dark.
    /// </summary>
    MCSavedGameLoad Play(const std::string& name, bool campaign);

    /// <summary>
    /// The load of save <paramref name="name"/> ended with <paramref name="result"/>, the screen dark: false refused. Port-only
    /// (SPEC-campaigns.md): the pictures of the data changed before it let go of (MCFanCampaign::Shown); loaded, its
    /// campaign's package the one held (MCFanCampaign::Hold); refused, the data changed back to the campaign held.
    /// </summary>
    bool Played(const std::string& name, int32_t result);

    /// <summary>
    /// A campaign started anew (1998's NEW CAMPAIGN and the expansion's): Betty's line, then its first briefing. Port-only
    /// (SPEC-campaigns.md): in package <paramref name="package"/>'s data (none: the release's own), changed in place first
    /// (MCFanCampaign::Change); without one, in the data in play.
    /// </summary>
    void NewCampaign(MCSaves::MCCampaign campaign, std::optional<std::string> package);
    void NewCampaign(MCSaves::MCCampaign campaign);

    /// <summary>RETURN TO GAME: the briefing the main menu was opened from.</summary>
    void ReturnToGame();

    /// <summary>ORIGINAL CINEMA: the intro movie, then the main menu again.</summary>
    void Cinema();

    /// <summary>
    /// 1998's CANCEL back to the main menu (a submenu's BACK and Escape): the multiplayer game let go, logistics' main
    /// screen set up again.
    /// </summary>
    void ToMainMenu();

    /// <summary>
    /// The words the model sets: INTERNET's line until the count comes (or when the service can't be reached), and a
    /// campaign with no save.
    /// </summary>
    inline constexpr std::string_view InternetLine = "Games on the internet";
    inline constexpr std::string_view NotStarted = "Not started";
    /// <summary>The release's own campaigns' group and their authors, as CAMPAIGNS names them.</summary>
    inline constexpr std::string_view ReleaseGroup = "MechCommander Gold";
    /// <summary>Port-only (SPEC-campaigns.md): the group the fan campaigns are listed under.</summary>
    inline constexpr std::string_view FanGroup = "Fan campaigns";
    inline constexpr std::string_view ReleaseAuthors = "FASA Interactive";
}

// The 1998 main menu's callbacks (logistics\logmain.cpp), the model's since stage 9's step 2: new campaigns, the
// cinematics, back to the game, the multiplayer menu and the way out. The 1998 main screen's buttons, the flow and the
// network call them.

/// <summary>Starts a new original campaign.</summary>
void NewCampaign();

/// <summary>Starts a new Mech Commander Gold (MCX) campaign.</summary>
void NewMcxCampaign();

/// <summary>
/// Port-only: the campaign <paramref name="campaign"/> started from its start file <paramref name="startFile"/> on the
/// briefing screen at once, its palette left for the next frame to fade to: what <see cref="NewCampaign"/> and
/// <see cref="NewMcxCampaign"/> do in the fade from their click (the original's, then at the click).
/// <paramref name="firstPlanet"/> starts it on the first planet (the expansion's keeps the planet it had).
/// </summary>
void BeginCampaign(std::string_view campaign, std::string_view startFile, bool firstPlanet);

/// <summary>Opens the multiplayer menu.</summary>
void ShowMultiPlayer();

/// <summary>Replays the campaign's cinematics.</summary>
void ReplayCinema();

/// <summary>Returns from the menu to the logistics screen left (purchase, repair or briefing).</summary>
void ReturnToGame();

/// <summary>Ends the campaign (the player lost): the game quits.</summary>
void GameOverMan();

/// <summary>Back to the main menu (stops a modem or serial wait).</summary>
void Cancel();

/// <summary>Leaves the session (multiplayer) and goes back to the main menu; from a lobby launch, the game quits.</summary>
void DoExit();

/// <summary>Port: <see cref="DoExit"/>'s leaving a match: the multiplayer logistics taken down and the session left.</summary>
void LeaveMatch();

/// <summary>The exit button: asks for confirmation, then <see cref="DoExit"/>.</summary>
void CheckExit();
