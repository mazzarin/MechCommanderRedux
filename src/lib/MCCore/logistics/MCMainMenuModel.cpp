#include "stdafx.h"
#include "logistics/MCMainMenuModel.h"
#include "ai/MCMoveGeometry.h"
#include "gui/MCScreenFlow.h"
#include "gui/MCUpdateDisplay.h"
#include "lib/MCFile.h"
#include "linkup/MCSessionManager.h"
#include "logistics/MCCampaignMenu.h"
#include "logistics/MCInternetMenu.h"
#include "logistics/MCMainMenuScreen.h"
#include "logistics/MCMenuDialog.h"
#include "logistics/MCMenuScreens.h"
#include "logistics/MCRegistrySettings.h"
#include "logistics/MCUpdateModel.h"
#include "main/MCGameContext.h"
#include "main/MCGamePaths.h"
#include "main/MCGameSession.h"
#include "main/MCGameStrings.h"
#include "main/MCFanCampaign.h"
#include "main/MCLogistics.h"
#include "main/MCSystemConfig.h"
#include "main/MCUpdater.h"
#include "mission/MCMission.h"
#include "network/MCMultiPlayer.h"
#include "platform/MCFileSystem.h"
#include "platform/MCInput.h"
#include "platform/MCSocket.h"
#include "sound/MCSoundSystem.h"
#include "ui/MCRmlArt.h"

namespace
{
    using MCCampaign = MCSaves::MCCampaign;

    constexpr std::string_view StandsFormat = "Operation {}, Mission {}";
    constexpr std::string_view LineFormat = "{} · {}";
    /// <summary>UPDATE for the HD art a program installed alone came for, which names no release to update to.</summary>
    constexpr std::string_view BareUpdate = "Update";
    constexpr std::string_view SoloFormat = "Buy {} tons with {} RP";
    constexpr std::string_view OnlineFormat = "{} players online";
    constexpr std::string_view OneOnline = "1 player online";
    constexpr std::string_view SoloReturn = "Solo mission";
    constexpr std::string_view SoloExtension = ".sol";
    /// <summary>
    /// Why a single mission can't start (MCMainMenuModel::SoloRefusal), its row's line at 640x480: what's missing or
    /// unreadable, by the file the game looks for.
    /// </summary>
    constexpr std::string_view MissingFormat = "Its {} {} is missing.";
    constexpr std::string_view UnreadableFormat = "Its {} {} can't be read.";
    constexpr std::string_view MissionPastFormat = "Its mission isn't in {}.";
    constexpr std::string_view NoBriefingFileFormat = "Its mission file {} names no briefing.";
    /// <summary>The files' kinds in those sentences: the .sol, its campaign file, its mission's and its briefing.</summary>
    constexpr std::string_view SoloFileKind = "file";
    constexpr std::string_view CampaignFileKind = "campaign file";
    constexpr std::string_view MissionFileKind = "mission file";
    constexpr std::string_view BriefingKind = "briefing";
    /// <summary>The campaigns, and their own names in CAMPAIGNS.</summary>
    constexpr std::array<MCCampaign, 2> CampaignOrder = {MCCampaign::Original, MCCampaign::Expansion};
    constexpr std::array<std::string_view, 2> CampaignTitles = {"MechCommander", "Desperate Measures"};
    /// <summary>A campaign's missions in its CAMPAIGNS row: "30 missions", "1 mission".</summary>
    constexpr std::string_view MissionsFormat = "{} missions";
    constexpr std::string_view OneMission = "1 mission";
    /// <summary>The logistics state 1998's MULTIPLAYER ACCESS had.</summary>
    constexpr int32_t MultiplayerState = 10;
    /// <summary>Each campaign's master mission file and start file, as NEW CAMPAIGN starts it (MCCampaign's order).</summary>
    constexpr std::array<std::string_view, 2> MasterFiles = {"mechcmdr1", "xmechcmdr1"};
    constexpr std::array<std::string_view, 2> StartFiles = {"start0", "xstart0"};
    /// <summary>The foot's version line with a fan campaign in play: "Redux HD 0.8.2 · Darkest Hours".</summary>
    constexpr std::string_view VersionInCampaignFormat = "{} · {}";

    /// <summary>The tests' network (<see cref="MCMainMenuModel::SetNetworkForTests"/>).</summary>
    std::optional<bool> NetworkForTests;

    /// <summary>The campaign the logistics plays (CurPlanet: Port Arthur's, or Cermak's in the expansion).</summary>
    MCCampaign PlayedCampaign()
    {
        return CurPlanet == 0 ? MCCampaign::Original : MCCampaign::Expansion;
    }

    std::string Stands(int32_t operation, int32_t mission)
    {
        return std::format(StandsFormat, operation, mission);
    }

    /// <summary>
    /// Where a save opens, as CONTINUE names it: "Original campaign · Operation 2, Mission 3", a fan campaign's by its
    /// name among <paramref name="known"/>.
    /// </summary>
    std::string OpensAt(const MCSaves::MCSave& save, const std::vector<MCFanCampaign::MCPackage>& known)
    {
        return std::format(LineFormat, MCMainMenuModel::NamesOf(save.Campaign, save.Package, known).Whole,
                           Stands(save.OpensOperation, save.OpensMission));
    }

    /// <summary>
    /// <paramref name="entry"/>'s CONTINUE and page from its campaign's saves: its latest's mission and picture, else its
    /// first mission's picture; when its latest was saved, none without one.
    /// </summary>
    std::optional<SDL_Time> FillFromSaves(MCMainMenuModel::MCCampaignEntry& entry, MCSaves& saves)
    {
        std::optional<SDL_Time> saved;

        if (const MCOptionalRef<const MCSaves::MCSave> latest = saves.Latest(entry.Campaign, entry.Package);
            latest.has_value())
        {
            const MCSaves::MCSave& save = latest->get();
            entry.Played = Stands(save.OpensOperation, save.OpensMission);
            entry.Latest = save.Name;
            entry.Scenario = save.OpensScenario;
            saved = save.Saved;
        }
        else
        {
            entry.Scenario = saves.FirstScenarioOf(entry.Campaign, entry.Package);
        }

        entry.Picture = entry.Scenario.empty() ? std::string() : MCRmlArt::MapSource(entry.Scenario, entry.Package);
        return saved;
    }
}

auto MCMainMenuModel::Choices() -> MCChoices
{
    // Port-only (Redux HD): the saves as known (MCSaves::Look reads them again off the game's thread).
    const MCSaves& saves = MCSaves::Game();
    const std::shared_ptr<MCLogistics> logistics = GlobalLog();
    MCChoices choices;

    // Between missions (a campaign or a single mission loaded): RETURN TO GAME leads, and SAVE GAME follows LOAD GAME
    // (not after a single mission's, as 1998's SAVE MISSION).
    choices.Returns = logistics != nullptr && logistics->CurrentMission != -1;
    choices.Saves = choices.Returns && !Solo;

    if (choices.Returns)
    {
        const MCSaves::MCSave playing = MCSaves::Unsaved(PlayedCampaign(), logistics->CurrentMission, 0);
        choices.ReturnLine = Solo           ? std::string(SoloReturn)
                             : playing.Read ? std::format(LineFormat, MCSaves::CampaignName(playing.Campaign),
                                                          Stands(playing.Operation, playing.Mission))
                                            : std::string(MCSaves::CampaignName(playing.Campaign));
    }
    else if (const MCOptionalRef<const MCSaves::MCSave> latest = saves.LatestOfAll(); latest.has_value())
    {
        // Port-only (SPEC-campaigns.md): the latest save of any campaign, its data changed to first.
        choices.Latest = latest->get().Name;
        choices.LatestPackage = latest->get().Package;
        choices.ContinueLine = OpensAt(latest->get(), KnownPackages());
    }

    choices.Solo = saves.HasSolos();
    return choices;
}

std::string MCMainMenuModel::MCCampaignEntry::Line() const
{
    return LineCredit() + Rest();
}

std::string MCMainMenuModel::MCCampaignEntry::Rest() const
{
    return Missions > 0
               ? std::format(LineFormat,
                             Missions == 1 ? std::string(OneMission) : std::format(MissionsFormat, Missions), Played)
               : Played;
}

std::string MCMainMenuModel::MCCampaignEntry::LineCredit() const
{
    return Authors.empty() ? std::string() : std::format(LineFormat, Authors, std::string_view());
}

auto MCMainMenuModel::Campaigns() -> MCCampaignList
{
    // Port-only (Redux HD): the saves as known (MCSaves::Look reads them again off the game's thread).
    MCSaves& saves = MCSaves::Game();
    MCCampaignList list;
    std::optional<size_t> newest;
    SDL_Time newestSaved = 0;

    // The one picked as it opens: the latest save's campaign.
    const auto add = [&](MCCampaignEntry entry)
    {
        if (const std::optional<SDL_Time> saved = FillFromSaves(entry, saves);
            saved.has_value() && (!newest.has_value() || *saved > newestSaved))
        {
            newest = list.Campaigns.size();
            newestSaved = *saved;
        }

        if (entry.PageAuthors.empty())
        {
            entry.PageAuthors = entry.Authors;
        }

        list.Campaigns.push_back(std::move(entry));
    };

    for (size_t index = 0; index < CampaignOrder.size(); index++)
    {
        const MCCampaign campaign = CampaignOrder[index];
        add(MCCampaignEntry{.Group = std::string(ReleaseGroup),
                            .Name = std::string(CampaignTitles[index]),
                            .Authors = std::string(ReleaseAuthors),
                            .Missions = saves.MissionsOf(campaign, std::nullopt),
                            .Played = std::string(NotStarted),
                            .Campaign = campaign});
    }

    // Port-only (SPEC-campaigns.md): the fan campaigns got, a package's in its slots' order.
    for (const MCFanCampaign::MCPackage& package : MCFanCampaign::Installed(MCFileSystem::GameRoot()))
    {
        for (const MCFanCampaign::MCCampaign& campaign : package.Campaigns)
        {
            add(MCCampaignEntry{.Group = std::string(FanGroup),
                                .Name = campaign.Name,
                                .Authors = campaign.Credit,
                                .PageAuthors = campaign.PageCredit,
                                .Missions = campaign.Missions,
                                .Played = std::string(NotStarted),
                                .Campaign = campaign.Expansion ? MCCampaign::Expansion : MCCampaign::Original,
                                .Package = package.Id,
                                .PackageTitle = package.Title,
                                .Bytes = package.Bytes});
        }
    }

    list.Opens = static_cast<int>(newest.value_or(0));
    return list;
}

auto MCMainMenuModel::NamesOf(MCCampaign campaign, const std::optional<std::string>& package,
                              const std::vector<MCFanCampaign::MCPackage>& known) -> MCCampaignNames
{
    if (!package.has_value())
    {
        return {.Whole = std::string(MCSaves::CampaignName(campaign)),
                .Short = std::string(MCSaves::CampaignShortName(campaign))};
    }

    const auto found =
        std::ranges::find_if(known, [&](const MCFanCampaign::MCPackage& entry) { return entry.Id == *package; });

    if (found == known.end())
    {
        return {.Whole = *package, .Short = *package};
    }

    // A slot its package doesn't fill (a save made in another version of it): the package's name.
    const MCFanCampaign::MCCampaign* named = found->CampaignIn(campaign == MCCampaign::Expansion);
    return named != nullptr ? MCCampaignNames{.Whole = named->Name, .Short = named->Short}
                            : MCCampaignNames{.Whole = found->Title, .Short = found->Title};
}

auto MCMainMenuModel::KnownPackages() -> std::vector<MCFanCampaign::MCPackage>
{
    return MCFanCampaign::Known(MCFileSystem::GameRoot(), MCFileSystem::UserRoot());
}

std::string MCMainMenuModel::Stands(int32_t operation, int32_t mission)
{
    return ::Stands(operation, mission);
}

auto MCMainMenuModel::SoloMissions() -> MCSoloList
{
    MCSoloList list;

    for (const MCSaves::MCSolo& solo : MCSaves::Game().KeptSolos())
    {
        std::string refusal = SoloRefusal(solo.Stop);
        list.Rows.push_back({.Title = solo.MissionName,
                             .Line = solo.Plays()
                                         ? std::format(SoloFormat, solo.Tons, MCSaves::PointsText(solo.ResourcePoints))
                                         : refusal});
        list.Files.push_back(solo.Name);
        list.Refusals.push_back(std::move(refusal));
    }

    return list;
}

auto MCMainMenuModel::SoloRefusal(const MCSaves::MCSoloStop& stop) -> std::string
{
    using MCSoloFault = MCSaves::MCSoloFault;
    const auto absent = [&stop](std::string_view kind)
    {
        return stop.Missing ? std::format(MissingFormat, kind, stop.File)
                            : std::format(UnreadableFormat, kind, stop.File);
    };

    switch (stop.Fault)
    {
        case MCSoloFault::None:
        case MCSoloFault::NoTitle:
            return {};
        case MCSoloFault::Unreadable:
            return absent(SoloFileKind);
        case MCSoloFault::NoCampaign:
            return absent(CampaignFileKind);
        case MCSoloFault::MissionPast:
            return std::format(MissionPastFormat, stop.File);
        case MCSoloFault::NoMission:
            return absent(MissionFileKind);
        case MCSoloFault::NoBriefingFile:
            return std::format(NoBriefingFileFormat, stop.File);
        case MCSoloFault::NoBriefing:
            return absent(BriefingKind);
    }

    return {};
}

auto MCMainMenuModel::Foot() -> MCFoot
{
    const std::string running = MCUpdater::RunningVersion();
    MCFoot foot{.Version = VersionLineText(running)};

    // Port-only (SPEC-campaigns.md): the fan campaign whose data the game plays named after the version.
    if (const std::optional<MCFanCampaign::MCPlayed>& played = MCFanCampaign::InPlay();
        played.has_value() && !foot.Version.empty())
    {
        foot.Version = std::format(VersionInCampaignFormat, foot.Version, played->Title);
    }

    if (!MCUpdater::Available() || !MCUpdater::Waiting())
    {
        return foot;
    }

    const MCUpdater::MCStatus& status = MCUpdater::Status();
    foot.Art = DueArtLineText();

    // The art alone: a bare UPDATE while it downloads (its page has the meter and STOP) and once it failed (its page says
    // why and tries again); once it's in, RESTART in UPDATE's place, the page's action being the same RESTART.
    if (MCUpdater::DueArtAlone())
    {
        if (!foot.Art.empty() && status.Stage != MCUpdater::MCStage::Downloading)
        {
            foot.Restart = UpdateRestartOffered();
        }
        else
        {
            foot.Update = std::string(BareUpdate);
        }

        return foot;
    }

    // A release due besides the art keeps its UPDATE beside the art's line; the foot has no room for RESTART too, so
    // UPDATE's page has it, putting the release and the art in together. UPDATE names the release it brings, or none for
    // the release running's content alone.
    foot.Update = UpdateButtonText(running, status.Version);
    return foot;
}

auto MCMainMenuModel::RestartForArt() -> void
{
    if (UpdateRestartOffered())
    {
        RestartForUpdate();
    }
}

auto MCMainMenuModel::EnterMultiplayer() -> void
{
    EnsureRegistryVersion();
    Solo = false;

    if (MultiPlayer() == nullptr)
    {
        MCGameContext::Current().SetMultiPlayer(std::make_shared<MCMultiPlayer>());
        MultiPlayer()->Start();
    }

    if (const std::shared_ptr<MCLogistics> logistics = GlobalLog(); logistics != nullptr)
    {
        logistics->LogisticsState = MultiplayerState;
    }
}

auto MCMainMenuModel::LookForNetwork() -> MCNetwork
{
    const std::shared_ptr<MCMultiPlayer> game = MultiPlayer();
    const bool sockets = game != nullptr && game->SessionManager != nullptr && game->SessionManager->IsTcpAvailable();
    const MCNetwork network{.Network = NetworkForTests.value_or(sockets && MCSocketTransport::HasNetwork()),
                            .Internet = HasInternetGames()};

    if (!network.Network)
    {
        SDL_Log("Menus: MULTIPLAYER finds no network (%s)", sockets ? "no interface is up" : "sockets can't start");
    }

    return network;
}

auto MCMainMenuModel::OnlineText(int32_t online) -> std::string
{
    return online == 1 ? std::string(OneOnline) : std::format(OnlineFormat, online);
}

auto MCMainMenuModel::SetNetworkForTests(std::optional<bool> network) -> void
{
    NetworkForTests = network;
}

auto MCMainMenuModel::Play(const std::string& name, bool campaign) -> MCSavedGameLoad
{
    return MCSaves::LoadSavedGameAhead(name, campaign);
}

auto MCMainMenuModel::Played(const std::string& name, int32_t result) -> bool
{
    MCFanCampaign::Shown();

    if (MCSaves::ShowSavedGame(result))
    {
        MCFanCampaign::Hold();
        return true;
    }

    SDL_Log("Menus: the save %s couldn't be loaded", name.c_str());

    // Port-only (SPEC-campaigns.md): the campaign held kept, in its own data.
    if (MCFanCampaign::Change(MCFanCampaign::Held()))
    {
        MCFanCampaign::Shown();
    }

    return false;
}

auto MCMainMenuModel::NewCampaign(MCSaves::MCCampaign campaign) -> void
{
    NewCampaign(campaign, MCFanCampaign::InPlayId());
}

auto MCMainMenuModel::ReturnToGame() -> void
{
    ::ReturnToGame();
}

auto MCMainMenuModel::Cinema() -> void
{
    ReplayCinema();
}

auto MCMainMenuModel::ToMainMenu() -> void
{
    GlobalLog()->SetUpMainScreen();
    // Swapped in place, outside a change of screen: the palette 1998's main menu sets goes in at once. No 1998 screen
    // shows, and the next frame's palette fade would darken the remade menu to black (2.2 s on this Mac at 60 Hz).
    ActivatePaletteNow();
}

// ---- The 1998 main menu's callbacks (logistics\logmain.cpp) ----

namespace
{
    /// <summary>
    /// Port-only (the WIP 16 review): the campaign started has a master file that doesn't read: its start lands on the
    /// main menu, not a briefing over no campaign.
    /// </summary>
    bool StartRefused = false;

    /// <summary>
    /// Campaign <paramref name="campaign"/>'s start (BeginCampaign's) as pieces, for a change's job: the campaign read
    /// again, then its load from start file <paramref name="startFile"/>, a step a piece; <paramref name="firstPlanet"/>
    /// starts it on the first planet (the expansion's keeps the planet it had).
    /// </summary>
    std::vector<MCScreenChange::MCPiece> CampaignStartPieces(std::string campaign, std::string_view startFile,
                                                             bool firstPlanet)
    {
        std::vector<MCScreenChange::MCPiece> pieces = {{.Part = "campaign.reload",
                                                        .Run = [campaign = std::move(campaign), firstPlanet]
                                                        {
                                                            MissionName = campaign;
                                                            // The WIP 16 review: read once, checked (a damaged
                                                            // master lands on the main menu), and handed to the
                                                            // start file's reload of it.
                                                            std::expected<MCMissionLists, int32_t> lists =
                                                                MCMission::ReadCampaignLists(MissionName);
                                                            StartRefused = !lists.has_value();

                                                            if (StartRefused)
                                                            {
                                                                SDL_Log("Main menu: the campaign file %s doesn't "
                                                                        "read (%d)",
                                                                        MissionName.c_str(), lists.error());
                                                                return;
                                                            }

                                                            Mission()->HandLists(MissionName, *lists);
                                                            Mission()->ReloadCampaign(MissionName);
                                                            Mission()->HandLists(MissionName, std::move(*lists));

                                                            if (firstPlanet)
                                                            {
                                                                CurPlanet = 0;
                                                            }

                                                            Solo = false;
                                                            LastLogisticsMissionState = 0;
                                                        }}};
        // A start file it refuses leaves the briefing shown over no campaign, as the original's.
        std::ranges::move(GlobalLog()->LoadCampaignPieces(startFile, ".pkk", false, false, std::make_shared<int32_t>()),
                          std::back_inserter(pieces));
        return pieces;
    }

    /// <summary>
    /// The briefing of the campaign started, in place of the main menu (BeginCampaign's end). Port-only
    /// (SPEC-campaigns.md): its package the one held (MCFanCampaign::Hold); refused, the data changed back to the
    /// campaign held.
    /// </summary>
    void ShowCampaignStarted()
    {
        if (std::exchange(StartRefused, false))
        {
            if (MCFanCampaign::Change(MCFanCampaign::Held()))
            {
                MCFanCampaign::Shown();
            }

            GlobalLog()->SetUpMainScreen();
            return;
        }

        MCFanCampaign::Hold();
        GlobalLog()->SetUpBriefingScreen();
    }

    /// <summary>
    /// Starts campaign <paramref name="campaign"/> from its start file <paramref name="startFile"/> on the briefing
    /// screen; <paramref name="firstPlanet"/> starts it on the first planet (the expansion's keeps the planet it had).
    /// Port-only (SPEC-campaigns.md): in package <paramref name="package"/>'s data (none: the release's own), changed in
    /// place as the change's first piece.
    /// </summary>
    void StartCampaign(std::string_view campaign, std::string_view startFile, bool firstPlanet,
                       std::optional<std::string> package)
    {
        EnsureRegistryVersion();
        SoundSystem()->StopDigitalMusic();
        SoundSystem()->PlayBettySample(0x19);

        // Port-only: the campaign started and its briefing set up in the fade, where the main menu sat frozen for it
        // before its fade began (64-65 ms on the A10, 18-38 on the M4 Pro); port-only (SPEC-menus.md's stage 2): in a
        // change of screen through the flow, the main menu fading out live, the briefing fading in. Betty's line and the
        // music's stop at the click; from it, live, the remade briefing's document read and the campaign loaded, a step
        // a frame; the briefing set up once the screen is dark.
        std::vector<MCScreenChange::MCPiece> job{MCFanCampaign::ChangePiece(std::move(package))};
        std::ranges::move(MCCampaignMenu::Ahead(), std::back_inserter(job));
        std::ranges::move(CampaignStartPieces(std::string(campaign), startFile, firstPlanet), std::back_inserter(job));
        MCScreenFlow::Change(
            "new campaign",
            []
            {
                MCFanCampaign::Shown();
                ShowCampaignStarted();
            },
            std::move(job));
    }
}

auto MCMainMenuModel::NewCampaign(MCSaves::MCCampaign campaign, std::optional<std::string> package) -> void
{
    const auto slot = static_cast<size_t>(campaign);
    // The expansion's keeps the planet it had, as 1998's NEW CAMPAIGN for it did.
    StartCampaign(MasterFiles[slot], StartFiles[slot], campaign == MCCampaign::Original, std::move(package));
}

void BeginCampaign(std::string_view campaign, std::string_view startFile, bool firstPlanet)
{
    MCScreenChange::RunPieces(CampaignStartPieces(std::string(campaign), startFile, firstPlanet));
    ShowCampaignStarted();
}

// Each menu action first made sure a campaign CD was in a drive (scanning C: to Z: for data\tiles\gtiles90.pak,
// pointing every drive-letter path at it, and asking for the disc when none had it; the dialog's OK retried the
// action). The port reads everything from the install folder, so the disc is always there (as checkForCDInDrive
// says); only the version check is kept.

void NewCampaign()
{
    MCMainMenuModel::NewCampaign(MCSaves::MCCampaign::Original);
}

void NewMcxCampaign()
{
    MCMainMenuModel::NewCampaign(MCSaves::MCCampaign::Expansion);
}

void ShowMultiPlayer()
{
    // Port-only (SPEC-menus.md's stage 7): 1998's MULTIPLAYER screen (mpscreen.fit) isn't made; its button opens the
    // remade one, in the main menu's panel, which makes the multiplayer game as it shows (INTERNET and LAN, or "No
    // network connection."). Shown at once: the old code's way to it runs in a change's dark work.
    MCMainMenuScreens::ShowNow(MCMainPanel::Multiplayer);
}

void ReplayCinema()
{
    EnsureRegistryVersion();
    Mission()->NextState = MCMissionState::PlayMovie;
    Mission()->State = MCMissionState::PlayMovie;
    Mission()->CurrentMovie = 0;
    SoundSystem()->StopDigitalMusic();
}

void ReturnToGame()
{
    if (GlobalLog()->CurrentMission == -1)
    {
        return;
    }

    // Port-only (SPEC-menus.md's stage 8): the remade briefing on the tab it was left on (1998's PURCHASING and 'MECH
    // BAY, its own screens, came back as they were left: the remade campaign's pages are its tabs).
    MCCampaignMenu::ComeBack();
    GlobalLog()->SetUpBriefingScreen();
}

void GameOverMan()
{
    MCInput::PostMessage(WM_DESTROY, 0, 0);
    SoundSystem()->StopDigitalMusic();
}

void Cancel()
{
    if (MCMenuScreens::Top() == MCMenuScreens::Main())
    {
        return;
    }

    GlobalLog()->SetUpMainScreen();
}

void DoExit()
{
    if (MultiPlayer() != nullptr)
    {
        if (LaunchedFromLobby != 0)
        {
            KillTheGame();
            return;
        }

        LeaveMatch();
    }

    GlobalLog()->SetUpMainScreen();
}

void LeaveMatch()
{
    GlobalLog()->DestroyMultiplayer();
    MultiPlayer()->LeaveSession();
}

void CheckExit()
{
    MCMenuDialog& dialog = *GlobalLog()->Message;
    dialog.SetText(LoadGameString(0xaf, 0xfe));
    dialog.SetTwoButton(true);
    // The dialog's callback and the cancel button's action are left as they were.
    dialog.Ok.SetPictures("bh_okay.tga", "bg_okay.tga");
    dialog.Ok.Disabled = false;
    dialog.Ok.Exec = DoExit;
    dialog.Cancel.SetPictures("bh_cancl.tga", "bh_cancl.tga");
    dialog.Cancel.Disabled = false;
    dialog.Activate();
}
