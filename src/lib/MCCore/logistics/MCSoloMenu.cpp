#include "stdafx.h"
#include "logistics/MCSoloMenu.h"
#include "gui/MCScreenChange.h"
#include "logistics/MCMainMenuScreen.h"
#include "logistics/MCMenuScreens.h"
#include "logistics/MCSaves.h"
#include "logistics/MCSavesMenu.h"
#include "main/MCFanCampaign.h"
#include "main/MCLogistics.h"
#include "main/MCUpdater.h"
#include "platform/MCFileSystem.h"
#include "ui/MCRmlArt.h"
#include "ui/MCRmlDialog.h"
#include "ui/MCRmlFlow.h"
#include "ui/MCRmlKit.h"
#include "ui/MCRmlLayer.h"
#include "ui/MCRmlModel.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Input.h>

#include <cmath>

namespace
{
    constexpr const char* ScreenDocument = "solo.rml";
    constexpr const char* ScreenModel = "solo-missions";
    /// <summary>The flow's name for the screen, as the main menu's submenu it was had it.</summary>
    constexpr const char* KindName = "solo missions";
    /// <summary>The document's places (ui/solo.rml).</summary>
    constexpr const char* ListId = "list";
    constexpr const char* RowClass = "list-row";
    constexpr const char* StepperId = "source";
    constexpr const char* MapId = "map";
    constexpr const char* MainId = "main";
    constexpr const char* BackId = "back";
    constexpr const char* ChoicesAttribute = "data-choices";
    constexpr std::string_view ChoicesSeparator = "|";
    /// <summary>The page's map: whole, at its top left, as LOAD GAME's.</summary>
    constexpr const char* MapFit = "contain left top";
    /// <summary>The counts: over the panel, beside the stepper ("185 missions · 9 won").</summary>
    constexpr std::string_view MissionsFormat = "{} missions";
    constexpr std::string_view OneMission = "1 mission";
    constexpr std::string_view WonFormat = "{} · {} won";
    /// <summary>Where a package's mission is from, on its page: "Darkest Hours · RizZen".</summary>
    constexpr std::string_view ByFormat = "{} · {}";
    /// <summary>A package not got: what comes with it, and its list's place while it isn't.</summary>
    constexpr std::string_view WithCampaign = "With its campaign.";
    constexpr std::string_view WithCampaigns = "With its two campaigns.";
    constexpr std::string_view NotInstalledFormat = "{} isn't installed.";
    constexpr std::string_view WaitingEmpty = "Waiting to download.";
    constexpr std::string_view DownloadingEmpty = "Downloading.";
    constexpr std::string_view StoppedEmpty = "Its download is stopped.";
    constexpr std::string_view FailedEmpty = "Its download failed.";
    constexpr std::string_view NextStartEmpty = "It's in at the next start.";
    constexpr std::string_view RemovingEmpty = "Being removed.";
    /// <summary>The hint line's keys and what they do.</summary>
    constexpr std::string_view EnterKey = "Enter";
    constexpr std::string_view EscapeKey = "Esc";
    constexpr std::string_view BackWord = "Back";
    /// <summary>The download's meter's fill: its share in, as a width ("40%").</summary>
    constexpr std::string_view MeterFormat = "{}%";
    constexpr double WholePercent = 100.0;
    /// <summary>A package's campaigns that make "two".</summary>
    constexpr size_t TwoCampaigns = 2;

    using MCPackageStage = MCMainMenuModel::MCPackageStage;
    using MCFrom = MCSoloMissions::MCFrom;

    /// <summary>Whether the next opening shows the first source (the main menu's SOLO MISSIONS), not the one kept.</summary>
    bool OpensFresh = true;

    MCGuiHandle<MCSoloScreen>& TheScreen()
    {
        static MCGuiHandle<MCSoloScreen> screen;
        return screen;
    }

    /// <summary>The screen (MCRmlFlow's make): made on the menus' layer the first time it's wanted, and kept.</summary>
    MCGuiHandle<MCRmlScreen> KeptScreen(MCRmlLayer& layer)
    {
        if (const std::shared_ptr<MCSoloScreen> screen = TheScreen().Lock();
            screen == nullptr || screen->WasDestroyed())
        {
            TheScreen() = layer.CreateChild<MCSoloScreen>([](MCSoloScreen&) {});
        }

        return TheScreen();
    }

    /// <summary>The packages' order, as CAMPAIGNS lists them (the updater's, the release's list's order).</summary>
    std::vector<std::string> PackageOrder()
    {
        std::vector<std::string> order;
        std::ranges::transform(MCMainMenuModel::OfferedPackages(), std::back_inserter(order),
                               &MCUpdater::MCCampaignPackage::Id);
        return order;
    }

    std::string CountOf(size_t missions)
    {
        return missions == 1 ? std::string(OneMission) : std::format(MissionsFormat, missions);
    }

    /// <summary>A package not got's list's place: why it has no missions to show.</summary>
    std::string EmptyOf(const MCSoloScreen::MCChoice& choice)
    {
        switch (choice.State.Stage)
        {
            case MCPackageStage::NotGot:
                return std::format(NotInstalledFormat, choice.Name);
            case MCPackageStage::Waiting:
                return std::string(WaitingEmpty);
            case MCPackageStage::Downloading:
                return std::string(DownloadingEmpty);
            case MCPackageStage::Stopped:
                return std::string(StoppedEmpty);
            case MCPackageStage::Failed:
                return std::string(FailedEmpty);
            case MCPackageStage::NextStart:
                return std::string(NextStartEmpty);
            case MCPackageStage::Removing:
                return std::string(RemovingEmpty);
            case MCPackageStage::Got:
                break;
        }

        return {};
    }

    /// <summary>A package's credit on its page: its first campaign's.</summary>
    std::string CreditOf(const MCFanCampaign::MCPackage& package)
    {
        return package.Campaigns.empty() ? std::string() : package.Campaigns.front().Credit;
    }

    std::string CreditOf(const MCUpdater::MCCampaignPackage& package)
    {
        if (package.Campaigns.empty())
        {
            return {};
        }

        const MCContentList::MCCampaignFacts& facts = package.Campaigns.front();
        return facts.Credit.empty() ? MCFanCampaign::CreditOf(facts.Authors) : facts.Credit;
    }
}

// MCSoloScreen

MCSoloScreen::MCSoloScreen() : _Picture(MapId, MapFit)
{
    SetDocument(ScreenDocument);
}

MCSoloScreen::~MCSoloScreen() = default;

void MCSoloScreen::MakeModels(Rml::Context& context)
{
    _Model = std::make_unique<MCRmlModel>(context, ScreenModel);
    MCRmlModel& model = *_Model;
    model.Value("count", _Count);
    model.Value("stepper", _Stepper);
    model.Value("stepLine", _StepLine);
    model.Value("picked", _Picked);
    model.Value("empty", _Empty);
    model.Value("missionPage", _MissionPage);
    model.Value("packagePage", _PackagePage);
    model.Value("pageName", _PageName);
    model.Value("pageBy", _PageBy);
    model.Value("pageTons", _PageTons);
    model.Value("pagePoints", _PagePoints);
    model.Value("pageWon", _PageWon);
    model.Value("pageMissions", _PageMissions);
    model.Value("pageSize", _PageSize);
    model.Value("pageWith", _PageWith);
    model.Value("pageSay", _PageSay);
    model.Value("sayFailed", _SayFailed);
    model.Value("meter", _Meter);
    model.Value("mainWord", _MainWord);
    model.Value("mainIsMain", _MainIsMain);
    model.Value("mainOff", _MainOff);
    model.List("rows", _Rows, std::pair{"mission", &MCRow::Mission}, std::pair{"tons", &MCRow::Tons},
               std::pair{"points", &MCRow::Points}, std::pair{"won", &MCRow::Won}, std::pair{"off", &MCRow::Off});
    model.Event("pick",
                [this](const Rml::VariantList& arguments)
                {
                    if (!arguments.empty())
                    {
                        Pick(arguments.front().Get<int>());
                    }
                });
}

void MCSoloScreen::OnLoaded(Rml::ElementDocument& /*document*/)
{
    OnClick(BackId,
            [this]
            {
                if (Back)
                {
                    Back();
                }
            });
    OnClick(MainId, [this] { PressMain(); });
    OnChange(StepperId, [this](int choice) { ShowSource(choice); });
}

void MCSoloScreen::ShowSource(int choice)
{
    Choose(choice);
    const MCOptionalRef<Rml::ElementDocument> document = Document();

    if (!document.has_value())
    {
        return;
    }

    // The keys' focus kept on the stepper when it's there (its arrows, Left and Right on it); else (Q and E, Left and
    // Right on the list, whose rows are made again) on the new list's picked row.
    Layer().Context().Update();
    const Rml::Element* stepper = document->get().GetElementById(StepperId);
    Rml::Element* focused = document->get().GetFocusLeafNode();

    if (stepper != nullptr && focused != nullptr && (focused == stepper || stepper->Contains(focused)))
    {
        return;
    }

    if (const MCOptionalRef<Rml::Element> row = FirstFocus(document->get()); row.has_value())
    {
        row->get().Focus(true);
    }
}

void MCSoloScreen::OnShow()
{
    MCRmlDialogs::SetPlace(std::string(MCSoloMenu::Place));
}

MCOptionalRef<Rml::Element> MCSoloScreen::FirstFocus(Rml::ElementDocument& document)
{
    Rml::ElementList rows;

    if (Rml::Element* list = document.GetElementById(ListId); list != nullptr)
    {
        list->GetElementsByClassName(rows, RowClass);
    }

    // The list's rows as RmlUi made them from the model (its template, hidden, left out).
    std::erase_if(rows, [](Rml::Element* row) { return !row->IsVisible(); });

    if (_Picked >= 0 && static_cast<size_t>(_Picked) < rows.size())
    {
        Rml::Element& row = *rows[static_cast<size_t>(_Picked)];
        row.ScrollIntoView(Rml::ScrollAlignment::Nearest);
        return row;
    }

    return MCRmlScreen::FirstFocus(document);
}

void MCSoloScreen::MakeChoices()
{
    MCSoloMissions& missions = MCSoloMissions::Game();
    const std::vector<MCSoloMissions::MCSource>& sources = missions.Sources();
    const std::vector<MCUpdater::MCCampaignPackage>& offered = MCMainMenuModel::OfferedPackages();
    const std::vector<MCFanCampaign::MCPackage> installed = MCFanCampaign::Installed(MCFileSystem::GameRoot());
    _Choices.clear();

    // A source's missions and their wins, as the look found them; false when it has none.
    const auto fill = [&](MCChoice& choice)
    {
        const auto source =
            std::ranges::find_if(sources, [&choice](const MCSoloMissions::MCSource& listed)
                                 { return listed.From == choice.From && listed.Package == choice.Package; });

        if (source == sources.end())
        {
            return false;
        }

        choice.Missions = source->Missions;
        std::ranges::transform(choice.Missions, std::back_inserter(choice.Won),
                               [&](const MCSoloMissions::MCMission& mission)
                               { return missions.WonAt(mission, *source); });
        return !choice.Missions.empty();
    };

    // A package got: listed with its missions (none: it has no solo missions, or the look hasn't read it yet).
    const auto addGot =
        [&](const MCFanCampaign::MCPackage& package, MCOptionalRef<const MCUpdater::MCCampaignPackage> shown)
    {
        MCChoice choice{.From = MCFrom::Package,
                        .Package = package.Id,
                        .Name = package.Title,
                        .Credit = CreditOf(package),
                        .State = MCMainMenuModel::PackageState(shown, true)};

        if (fill(choice))
        {
            _Choices.push_back(std::move(choice));
        }
    };

    MCChoice gold{.From = MCFrom::Gold, .Name = std::string(MCSoloMenu::GoldName)};
    fill(gold);
    _Choices.push_back(std::move(gold));

    // The packages in CAMPAIGNS' order: the release's, got or not (one the release's list says has none left out), then
    // any other in the game folder.
    for (const MCUpdater::MCCampaignPackage& shown : offered)
    {
        if (const auto got = std::ranges::find(installed, shown.Id, &MCFanCampaign::MCPackage::Id);
            got != installed.end())
        {
            addGot(*got, shown);
        }
        else if (shown.Solos.value_or(1) > 0)
        {
            _Choices.push_back(MCChoice{.From = MCFrom::Package,
                                        .Package = shown.Id,
                                        .Name = MCFanCampaign::TitleOf(shown.Name, shown.Version),
                                        .Credit = CreditOf(shown),
                                        .State = MCMainMenuModel::PackageState(shown, false),
                                        .Size = MCMainMenuModel::SizeOf(shown.Bytes),
                                        .Solos = shown.Solos,
                                        .Campaigns = shown.Campaigns.size()});
        }
    }

    for (const MCFanCampaign::MCPackage& package : installed)
    {
        if (std::ranges::find(offered, package.Id, &MCUpdater::MCCampaignPackage::Id) == offered.end())
        {
            addGot(package, std::nullopt);
        }
    }

    if (MCChoice yours{.From = MCFrom::Yours, .Name = std::string(MCSoloMenu::YoursName)}; fill(yours))
    {
        _Choices.push_back(std::move(yours));
    }
}

void MCSoloScreen::SetUp(bool fresh)
{
    // The source and mission picked, kept by where it's from and its file: the list may have changed under it (a win,
    // a package got or removed).
    const MCOptionalRef<const MCChoice> chosen = ChosenChoice();
    const MCOptionalRef<const MCSoloMissions::MCMission> picked = PickedMission();
    const std::optional<std::pair<MCFrom, std::optional<std::string>>> keptChoice =
        !fresh && chosen.has_value() ? std::optional(std::pair{chosen->get().From, chosen->get().Package})
                                     : std::nullopt;
    const std::string keptMission = !fresh && picked.has_value() ? picked->get().Solo.Name : std::string();
    MCSoloMissions& missions = MCSoloMissions::Game();
    missions.Update();
    _Revision = missions.Revision();
    _UpdaterRevision = MCUpdater::Revision();
    MakeChoices();

    const auto found =
        keptChoice.has_value()
            ? std::ranges::find_if(_Choices, [&keptChoice](const MCChoice& choice)
                                   { return choice.From == keptChoice->first && choice.Package == keptChoice->second; })
            : _Choices.end();
    _Chosen = found != _Choices.end() ? static_cast<int>(found - _Choices.begin()) : 0;
    const std::vector<MCSoloMissions::MCMission>& listed = _Choices[static_cast<size_t>(_Chosen)].Missions;
    const auto mission =
        std::ranges::find(listed, keptMission, [](const MCSoloMissions::MCMission& each) { return each.Solo.Name; });
    _Picked = mission != listed.end() ? static_cast<int>(mission - listed.begin()) : (listed.empty() ? -1 : 0);

    // The stepper's words: each source's name.
    _Stepper = _Choices.size() > 1;
    _ChoiceWords.clear();
    size_t total = 0;

    for (const MCChoice& choice : _Choices)
    {
        _ChoiceWords += _ChoiceWords.empty() ? choice.Name : std::format("{}{}", ChoicesSeparator, choice.Name);
        total += choice.Missions.size();
    }

    _Count = CountOf(total);
    ShowChoice();
    Changed();
}

MCOptionalRef<const MCSoloScreen::MCChoice> MCSoloScreen::ChosenChoice() const
{
    if (_Chosen < 0 || static_cast<size_t>(_Chosen) >= _Choices.size())
    {
        return std::nullopt;
    }

    return _Choices[static_cast<size_t>(_Chosen)];
}

MCOptionalRef<const MCSoloMissions::MCMission> MCSoloScreen::PickedMission() const
{
    const MCOptionalRef<const MCChoice> chosen = ChosenChoice();

    if (!chosen.has_value() || _Picked < 0 || static_cast<size_t>(_Picked) >= chosen->get().Missions.size())
    {
        return std::nullopt;
    }

    return chosen->get().Missions[static_cast<size_t>(_Picked)];
}

void MCSoloScreen::ShowChoice()
{
    const MCOptionalRef<const MCChoice> chosen = ChosenChoice();
    _Rows.clear();
    _StepLine.clear();
    _Empty.clear();

    if (!chosen.has_value())
    {
        ShowPick();
        return;
    }

    const MCChoice& choice = chosen->get();
    const MCSaves& saves = MCSaves::Game();
    size_t won = 0;

    for (size_t index = 0; index < choice.Missions.size(); index++)
    {
        const MCSaves::MCSolo& solo = choice.Missions[index].Solo;
        const bool plays = solo.Plays();
        won += choice.Won[index].has_value() ? 1 : 0;
        _Rows.push_back(MCRow{.Mission = solo.MissionName,
                              .Tons = plays ? std::to_string(solo.Tons) : std::string(),
                              .Points = plays ? MCSaves::PointsText(solo.ResourcePoints) : std::string(),
                              .Won = choice.Won[index].has_value() ? saves.DayText(*choice.Won[index]) : std::string(),
                              .Off = !plays});
    }

    // Beside the stepper: a source's count and wins, or a package's download's line in its place.
    if (!choice.Missions.empty())
    {
        const std::string count = CountOf(choice.Missions.size());
        _StepLine = won > 0 ? std::format(WonFormat, count, won) : count;
    }
    else
    {
        _StepLine = choice.State.Status;
        _Empty = EmptyOf(choice);
    }

    // Port-only (SPEC-menus.md: no late read): the stepper set as the source shown.
    if (const MCOptionalRef<Rml::ElementDocument> document = Document(); document.has_value())
    {
        if (Rml::Element* stepper = document->get().GetElementById(StepperId); stepper != nullptr)
        {
            stepper->SetAttribute(ChoicesAttribute, _ChoiceWords);

            if (MCRmlKit::Choice(*stepper) != _Chosen)
            {
                MCRmlKit::SetChoice(*stepper, _Chosen);
            }
        }
    }

    ShowPick();
}

void MCSoloScreen::ShowPick()
{
    const MCOptionalRef<const MCChoice> chosen = ChosenChoice();
    const MCOptionalRef<const MCSoloMissions::MCMission> picked = PickedMission();
    const MCPackageStage stage = chosen.has_value() ? chosen->get().State.Stage : MCPackageStage::Got;
    _MissionPage = picked.has_value();
    _PackagePage =
        !_MissionPage && chosen.has_value() && chosen->get().Missions.empty() && chosen->get().Package.has_value();
    _PageName.clear();
    _PageBy.clear();
    _PageTons.clear();
    _PagePoints.clear();
    _PageWon.clear();
    _PageMissions.clear();
    _PageSize.clear();
    _PageWith.clear();
    _PageSay.clear();
    _SayFailed = false;
    _Meter.clear();
    std::string picture;

    if (_MissionPage)
    {
        const MCChoice& choice = chosen->get();
        const MCSaves::MCSolo& solo = picked->get().Solo;
        const std::optional<SDL_Time> won = choice.Won[static_cast<size_t>(_Picked)];
        _PageName = solo.MissionName;
        _PageBy = choice.From == MCFrom::Package && !choice.Credit.empty()
                      ? std::format(ByFormat, choice.Name, choice.Credit)
                      : choice.Name;

        // One that can't start says why, in its facts' place (its map with them).
        if (solo.Plays())
        {
            _PageTons = std::to_string(solo.Tons);
            _PagePoints = MCSaves::PointsText(solo.ResourcePoints);
            _PageWon = won.has_value() ? MCSaves::Game().DayText(*won) : std::string();
            picture = solo.Scenario.empty() ? std::string() : MCRmlArt::MapSource(solo.Scenario, choice.Package);
        }
        else
        {
            _PageSay = MCMainMenuModel::SoloRefusal(solo.Stop);
        }

        // A package got whose change is under way (its update in at the next start, its REMOVE): its sentence.
        if (stage != MCPackageStage::Got && _PageSay.empty())
        {
            _PageSay = chosen->get().State.Say;
            _SayFailed = chosen->get().State.SayFailed;
        }
    }
    else if (_PackagePage)
    {
        const MCChoice& choice = chosen->get();
        _PageName = choice.Name;
        _PageBy = choice.Credit;
        _PageMissions = choice.Solos.has_value() ? std::to_string(*choice.Solos) : std::string();
        _PageSize = choice.Size;
        _PageWith = choice.Campaigns >= TwoCampaigns ? std::string(WithCampaigns)
                    : choice.Campaigns == 1          ? std::string(WithCampaign)
                                                     : std::string();
        _PageSay = choice.State.Say;
        _SayFailed = choice.State.SayFailed;
        _Meter = choice.State.Meter >= 0 ? std::format(MeterFormat, std::lround(choice.State.Meter * WholePercent))
                                         : std::string();
    }

    // PLAY on a mission of a source got (off for one that can't start); a package's own action otherwise.
    if (stage == MCPackageStage::Got)
    {
        _MainWord = _MissionPage ? std::string(MCSoloMenu::PlayWord) : std::string();
        _MainOff = _MissionPage && !picked->get().Solo.Plays();
    }
    else
    {
        _MainWord = std::string(MCMainMenuModel::PackageWord(stage));
        _MainOff = false;
    }

    _MainIsMain = stage != MCPackageStage::Downloading;
    Keys.clear();

    if (!_MainWord.empty() && !_MainOff)
    {
        Keys.push_back(MCRmlKeyHint{std::string(EnterKey), _MainWord});
    }

    Keys.push_back(MCRmlKeyHint{std::string(EscapeKey), std::string(BackWord)});
    ShowKeys();
    // Port-only (SPEC-menus.md: no late read): its map read ahead (MCRmlPictureSlot).
    _Picture.Want(*this, picture);
}

void MCSoloScreen::Changed()
{
    if (_Model != nullptr)
    {
        _Model->Changed();
    }
}

void MCSoloScreen::Choose(int choice)
{
    if (choice < 0 || static_cast<size_t>(choice) >= _Choices.size() || choice == _Chosen)
    {
        return;
    }

    _Chosen = choice;
    _Picked = _Choices[static_cast<size_t>(choice)].Missions.empty() ? -1 : 0;
    ShowChoice();
    Changed();
}

void MCSoloScreen::Pick(int row)
{
    const int picked = row >= 0 && static_cast<size_t>(row) < _Rows.size() ? row : -1;

    if (picked == _Picked)
    {
        return;
    }

    _Picked = picked;
    ShowPick();
    Changed();
}

void MCSoloScreen::PressMain()
{
    const MCOptionalRef<const MCChoice> chosen = ChosenChoice();

    if (!chosen.has_value())
    {
        return;
    }

    const MCChoice& choice = chosen->get();

    // Port-only (SPEC-campaigns.md): a package not got: its download's action, the screen shown again as it moves on.
    if (choice.State.Stage != MCPackageStage::Got)
    {
        if (choice.Package.has_value())
        {
            MCMainMenuModel::PressPackage(*choice.Package, choice.State.Stage);
            SetUp(false);
        }

        return;
    }

    const MCOptionalRef<const MCSoloMissions::MCMission> picked = PickedMission();

    if (!picked.has_value() || !picked->get().Solo.Plays())
    {
        return;
    }

    // Its package's data first (the release's own for MechCommander Gold's and the player's), as CAMPAIGNS' CONTINUE.
    MCMainMenuScreens::Play(*this, picked->get().Solo.Name, false, "solo mission", choice.Package);
}

bool MCSoloScreen::OnKey(int key, int /*modifiers*/)
{
    // Left and Right on the list step the sources, as on the stepper; the keys' focus on the new list's picked row.
    if (key == Rml::Input::KI_LEFT || key == Rml::Input::KI_RIGHT)
    {
        ShowSource(_Chosen + (key == Rml::Input::KI_LEFT ? -1 : 1));
        return true;
    }

    return false;
}

void MCSoloScreen::OnFrame()
{
    _Picture.Frame(*this);
    MCSoloMissions& missions = MCSoloMissions::Game();
    missions.Update();

    // A package's download moved on, or a package came or went: its missions looked at again, shown once in.
    if (MCUpdater::Revision() != _UpdaterRevision)
    {
        missions.Look(PackageOrder());
        SetUp(false);
    }
    else if (missions.Revision() != _Revision)
    {
        SetUp(false);
    }
}

void MCSoloScreen::OnHide()
{
    _Picture.Drop();
}

void MCSoloScreen::OnDestroy()
{
    _Picture.Drop();
    _Model.reset();
    MCRmlScreen::OnDestroy();
}

// MCSoloMenu

MCScreenFlow::MCScreenKind MCSoloMenu::Kind()
{
    // Kept (its document read once): each showing fills it again once the single missions are looked at (solo.fill).
    MCScreenFlow::MCScreenKind kind = MCRmlFlow::Kind(KindName, KeptScreen, MCRmlFlow::MCKeep::Kept);
    kind.Prepare = [made = std::move(kind.Prepare)]
    {
        const auto fill = []
        {
            if (const MCOptionalRef<MCSoloScreen> screen = Screen();
                screen.has_value() && screen->get().Error().empty())
            {
                MCSoloScreen& solo = screen->get();
                solo.Back = [] { MCScreenFlow::Back(); };
                solo.SetUp(std::exchange(OpensFresh, false));
                solo.Layer().Context().Update();
            }
        };

        const auto looked = []
        {
            MCSoloMissions::Game().Update();
            return !MCSoloMissions::Game().Looking();
        };

        return MCSavesMenu::FillAfter(
            made(), "solo.fill", fill,
            MCScreenChange::MCPiece{.Part = "solo.look", .Run = [] { MCSoloMissions::Game().Look(PackageOrder()); }},
            MCScreenChange::MCPiece{.Part = "solo.looked", .Until = looked});
    };

    // It gives way to the briefing its PLAY opens (Escape there goes to the main menu, as 1998's LOAD MISSION's).
    kind.GivesWay = true;
    return kind;
}

MCOptionalRef<MCSoloScreen> MCSoloMenu::Screen()
{
    const std::shared_ptr<MCSoloScreen> screen = TheScreen().Lock();
    return screen != nullptr && !screen->WasDestroyed() ? MCOptionalRef<MCSoloScreen>(*screen) : std::nullopt;
}

void MCSoloMenu::Open()
{
    OpensFresh = true;

    // Refused while another change runs: the press goes no further.
    if (!MCScreenFlow::Open(MCMenuScreens::Solo()))
    {
        OpensFresh = false;
    }
}

void MCSoloMenu::LookAhead()
{
    MCSoloMissions::Game().Look(PackageOrder());
}

void MCSoloMenu::ShowBack()
{
    const MCOptionalRef<const MCScreenFlow::MCScreenKind> kind = MCScreenFlow::Kind(MCMenuScreens::Solo());

    if (!kind.has_value())
    {
        return;
    }

    // Dark already: its preparation run at once (the look waited for), kept on the mission won.
    OpensFresh = false;
    MCScreenChange::RunPieces(kind->get().Prepare());

    // The main menu, logistics' screen, under it, as the main menu's submenus had it.
    if (const std::shared_ptr<MCLogistics> logistics = GlobalLog(); logistics != nullptr &&
                                                                    MCMenuScreens::Top() != MCScreenFlow::NoScreen &&
                                                                    MCMenuScreens::Top() != MCMenuScreens::Main())
    {
        logistics->NoteTop(MCMenuScreens::Main());
    }

    // Copied: showing it may register the kinds again (the menus made again).
    const std::function<void()> show = kind->get().Show;

    if (show != nullptr)
    {
        show();
    }
}
