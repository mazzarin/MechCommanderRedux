#include "stdafx.h"
#include "logistics/MCSavesMenu.h"
#include "logistics/MCMainMenuModel.h"
#include "ai/MCMoveGeometry.h"
#include "logistics/MCCampaignMenu.h"
#include "logistics/MCMenuScreens.h"
#include "logistics/MCRegistrySettings.h"
#include "logistics/MCUnitLimits.h"
#include "main/MCFanCampaign.h"
#include "main/MCLogistics.h"
#include "platform/MCFileSystem.h"
#include "sound/MCSoundSystem.h"
#include "ui/MCRmlArt.h"
#include "ui/MCRmlFlow.h"
#include "ui/MCRmlKit.h"
#include "ui/MCRmlLayer.h"
#include "ui/MCRmlModel.h"

#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Input.h>
#include <RmlUi/Core/SystemInterface.h>

namespace
{
    constexpr const char* ScreenDocument = "saves.rml";
    constexpr const char* DialogDocument = "saves_dialog.rml";
    constexpr const char* ScreenModel = "saves";
    constexpr const char* DialogModel = "saves_dialog";
    /// <summary>The campaign screens' music, as the old screens play it again after a load or a save.</summary>
    constexpr int32_t LogisticsMusic = 0x16;
    /// <summary>The switch's choices: ALL, then the campaigns in MCSaves::MCCampaign's order.</summary>
    constexpr int AllChoice = 0;
    constexpr std::array<MCSaves::MCCampaign, 2> Campaigns = {MCSaves::MCCampaign::Original,
                                                              MCSaves::MCCampaign::Expansion};
    constexpr const char* ListId = "list";
    constexpr const char* RowClass = "list-row";
    constexpr const char* NameId = "name";
    constexpr const char* WhichId = "which";
    /// <summary>
    /// Port-only (SPEC-campaigns.md): the stepper in the switch's place with fan campaigns got, its words (ALL's, then
    /// each campaign's whole name, in data-choices as MCRmlKit's steppers take them).
    /// </summary>
    constexpr const char* WhichFanId = "which-fan";
    constexpr const char* ChoicesAttribute = "data-choices";
    constexpr std::string_view ChoicesSeparator = "|";
    constexpr std::string_view AllWord = "All";
    /// <summary>A removed fan campaign's save's facts: "Exodus was removed.".</summary>
    constexpr std::string_view RemovedFormat = "{} was removed.";
    /// <summary>The window's buttons: a question's CANCEL, and its answer (a message's OK).</summary>
    constexpr const char* CancelId = "cancel";
    constexpr const char* AnswerId = "answer";
    /// <summary>The campaign LOAD GAME opens on next (<see cref="MCSavesMenu::OpenLoad"/>); every campaign's without one.</summary>
    std::optional<MCSaves::MCCampaign> NextLoadCampaign;
    /// <summary>Port-only: its package (none: the release's own).</summary>
    std::optional<std::string> NextLoadPackage;

    /// <summary>The dot between an operation's number and name.</summary>
    constexpr std::string_view OperationDot = " · ";

    MCGuiHandle<MCSavesScreen>& TheScreen()
    {
        static MCGuiHandle<MCSavesScreen> screen;
        return screen;
    }

    /// <summary>
    /// The one screen both kinds show, LOAD GAME's and SAVE GAME's (MCRmlFlow's make): made on the menus' layer the first
    /// time either is wanted, and kept.
    /// </summary>
    MCGuiHandle<MCRmlScreen> SharedScreen(MCRmlLayer& layer)
    {
        if (const std::shared_ptr<MCSavesScreen> screen = TheScreen().Lock();
            screen == nullptr || screen->WasDestroyed())
        {
            TheScreen() = layer.CreateChild<MCSavesScreen>([](MCSavesScreen&) {});
        }

        return TheScreen();
    }

    /// <summary>The screen's preparation's read, which the list's filling follows.</summary>
    constexpr std::string_view ReadPart = "menus.read";

    std::string_view WhenText(MCSaves::MCWhen when)
    {
        switch (when)
        {
            case MCSaves::MCWhen::Before:
                return "Before";
            case MCSaves::MCWhen::After:
                return "After";
            case MCSaves::MCWhen::Named:
                break;
        }

        return "Named";
    }

    /// <summary>The picked save's SAVED: "Before the mission", "After the mission", "Named".</summary>
    std::string_view SavedText(MCSaves::MCWhen when)
    {
        switch (when)
        {
            case MCSaves::MCWhen::Before:
                return "Before the mission";
            case MCSaves::MCWhen::After:
                return "After the mission";
            case MCSaves::MCWhen::Named:
                break;
        }

        return "Named";
    }

    /// <summary>What a save is, in DELETE's question: "Operation 2, Mission 3: Destroy enemy convoy."</summary>
    std::string WhatText(const MCSaves::MCSave& save)
    {
        if (!save.Read)
        {
            return save.Name + ".";
        }

        return std::format("Operation {}, Mission {}: {}.", save.Operation, save.Mission, save.MissionName);
    }

    /// <summary>When it was saved, in a sentence: "Saved before the mission, today at 21:52."</summary>
    std::string WhenSentence(const MCSaves::MCSave& save)
    {
        const std::string date = MCSaves::Game().DateSentence(save.Saved);
        std::string text = "Saved";

        if (save.Read && save.When == MCSaves::MCWhen::Before)
        {
            text += " before the mission";
        }
        else if (save.Read && save.When == MCSaves::MCWhen::After)
        {
            text += " after the mission";
        }
        else if (save.Read)
        {
            text += std::format(" as {}", save.Name);
        }

        return text + (date.empty() ? "." : std::format("{}{}.", save.Read ? ", " : " ", date));
    }

    std::string Trimmed(std::string_view text)
    {
        const size_t first = text.find_first_not_of(' ');
        return first == std::string_view::npos
                   ? std::string()
                   : std::string(text.substr(first, text.find_last_not_of(' ') - first + 1));
    }

    /// <summary>The campaign the logistics plays (CurPlanet: Port Arthur's, or Cermak's in the expansion).</summary>
    MCSaves::MCCampaign PlayedCampaign()
    {
        return CurPlanet == 0 ? MCSaves::MCCampaign::Original : MCSaves::MCCampaign::Expansion;
    }

    /// <summary>Why a save wasn't written, in its window.</summary>
    std::string_view FailedText(MCSaves::MCWritten written)
    {
        switch (written)
        {
            case MCSaves::MCWritten::BadName:
                return MCSavesMenu::NameRefusedText;
            case MCSaves::MCWritten::DiskFull:
                return MCSavesMenu::DiskFullText;
            case MCSaves::MCWritten::Saved:
            case MCSaves::MCWritten::Failed:
                break;
        }

        return MCSavesMenu::SaveFailedText;
    }

    double RmlNow()
    {
        Rml::SystemInterface* system = Rml::GetSystemInterface();
        return system != nullptr ? system->GetElapsedTime() : 0.0;
    }
}

// MCSavesDialog

MCSavesDialog::MCSavesDialog()
{
    SetDocument(DialogDocument);
    Modal = true;
}

MCSavesDialog::~MCSavesDialog() = default;

void MCSavesDialog::MakeModels(Rml::Context& context)
{
    _Model = std::make_unique<MCRmlModel>(context, DialogModel);
    _Model->Value("question", _Say.Question);
    _Model->Value("first", _Say.First);
    _Model->Value("second", _Say.Second);
    _Model->Value("answer", _Say.Answer);
    _Model->Value("asks", _Say.Asks);
}

void MCSavesDialog::OnLoaded(Rml::ElementDocument& /*document*/)
{
    OnClick(CancelId,
            [this]
            {
                if (Back)
                {
                    Back();
                }
            });
    OnClick(AnswerId, [this] { Answer(); });
}

void MCSavesDialog::Ask(MCSay say)
{
    _Say = std::move(say);
    // A question opens on CANCEL (FirstFocus), a message on its answer.
    _EnterAnswers = !_Say.Asks;
    SetKeys();

    // Escape is a question's CANCEL, and a message's OK.
    Back = _Say.Asks ? std::function<void()>([this] { Hide(); }) : std::function<void()>([this] { Answer(); });

    if (_Model != nullptr)
    {
        _Model->Changed();
    }

    if (!Document().has_value())
    {
        // Port-only (stage 9): no 1998 question in its place.
        if (const auto opened = Open(); !opened)
        {
            MCRmlFlow::Broken(std::format("the saves' window can't open ({}): {}", _Say.Question, opened.error()));
        }
    }
    else
    {
        // Its words in before it shows, so its first frame says them.
        Layer().Context().Update();
        Show();
    }

    _ShownAt = RmlNow();
}

void MCSavesDialog::OnFrame()
{
    if (!Shown())
    {
        return;
    }

    if (_Say.ClosesAfter > 0 && RmlNow() - _ShownAt >= _Say.ClosesAfter)
    {
        Answer();
        return;
    }

    // A question's hint line follows the focus as the keys move it between CANCEL and the answer.
    Rml::Element* answer = Document().has_value() ? Document()->get().GetElementById(AnswerId) : nullptr;

    if (const bool onAnswer = answer != nullptr && Layer().Context().GetFocusElement() == answer;
        _Say.Asks && onAnswer != _EnterAnswers)
    {
        _EnterAnswers = onAnswer;
        SetKeys();
        ShowKeys();
    }
}

void MCSavesDialog::SetKeys()
{
    // Enter presses what has the focus: the hint names it while that's the answer (CANCEL is Escape's already).
    Keys.clear();

    if (_EnterAnswers)
    {
        Keys.push_back({"Enter", _Say.Answer});
    }

    if (_Say.Asks)
    {
        Keys.push_back({"Esc", "Cancel"});
    }
}

MCOptionalRef<Rml::Element> MCSavesDialog::FirstFocus(Rml::ElementDocument& document)
{
    if (_Say.Asks)
    {
        if (Rml::Element* cancel = document.GetElementById(CancelId); cancel != nullptr)
        {
            return *cancel;
        }
    }

    return MCRmlScreen::FirstFocus(document);
}

void MCSavesDialog::Answer()
{
    // Hidden first, inside its own click (the kit pins the window while its press runs), then its action.
    const std::function<void()> answered = std::move(_Say.Answered);
    _Say.Answered = nullptr;
    _Say.ClosesAfter = 0;
    Hide();

    if (answered)
    {
        answered();
    }
}

void MCSavesDialog::OnDestroy()
{
    _Model.reset();
    MCRmlScreen::OnDestroy();
}

// MCSavesScreen

MCSavesScreen::MCSavesScreen()
{
    SetDocument(ScreenDocument);
}

MCSavesScreen::~MCSavesScreen() = default;

void MCSavesScreen::MakeModels(Rml::Context& context)
{
    _Model = std::make_unique<MCRmlModel>(context, ScreenModel);
    MCRmlModel& model = *_Model;
    model.Value("eyebrow", _Eyebrow);
    model.Value("title", _Title);
    model.Value("count", _Count);
    model.Value("empty", _Empty);
    model.Value("does", _Does);
    model.Value("all", _All);
    model.Value("saving", _Saving);
    model.Value("canDelete", _CanDelete);
    model.Value("canMain", _CanMain);
    model.Value("shown", _PickShown);
    model.Value("picked", _Picked);
    model.Value("name", _Name);
    model.Value("pickEyebrow", _PickEyebrow);
    model.Value("pickHeading", _PickHeading);
    model.Value("pickCampaign", _PickCampaign);
    model.Value("pickOperation", _PickOperation);
    model.Value("pickMission", _PickMission);
    model.Value("pickSaved", _PickSaved);
    model.Value("pickPoints", _PickPoints);
    model.Value("pickDate", _PickDate);
    model.Value("fans", _Fans);
    model.Value("pickRemoved", _PickRemoved);
    model.List("rows", _Rows, std::pair{"mission", &MCRow::Mission}, std::pair{"campaign", &MCRow::Campaign},
               std::pair{"when", &MCRow::When}, std::pair{"points", &MCRow::Points}, std::pair{"date", &MCRow::Date},
               std::pair{"removed", &MCRow::Removed});
    model.Event("pick",
                [this](const Rml::VariantList& arguments)
                {
                    if (!arguments.empty())
                    {
                        Pick(arguments.front().Get<int>());
                    }
                });
}

void MCSavesScreen::OnLoaded(Rml::ElementDocument& /*document*/)
{
    OnClick("back",
            [this]
            {
                if (Back && !Writing())
                {
                    Back();
                }
            });
    OnClick("delete", [this] { PressDelete(); });
    OnClick("main", [this] { PressMain(); });
    OnChange(WhichId,
             [this](int choice)
             {
                 const std::optional<MCSaves::MCCampaign> campaign =
                     choice > AllChoice && static_cast<size_t>(choice) <= Campaigns.size()
                         ? std::optional(Campaigns[static_cast<size_t>(choice - 1)])
                         : std::nullopt;

                 if (campaign != _Campaign || _Package.has_value())
                 {
                     _Campaign = campaign;
                     _Package.reset();
                     Fill(PickedSave(), PickedPackage());
                 }

                 FocusListAfter(WhichId);
             });
    // Port-only (SPEC-campaigns.md): with fan campaigns got, the stepper: ALL, then each campaign.
    OnChange(WhichFanId,
             [this](int choice)
             {
                 const bool all = choice <= AllChoice || static_cast<size_t>(choice) > _Choices.size();
                 const std::optional<MCSaves::MCCampaign> campaign =
                     all ? std::nullopt : std::optional(_Choices[static_cast<size_t>(choice - 1)].first);
                 std::optional<std::string> package =
                     all ? std::nullopt : _Choices[static_cast<size_t>(choice - 1)].second;

                 if (campaign != _Campaign || package != _Package)
                 {
                     _Campaign = campaign;
                     _Package = std::move(package);
                     Fill(PickedSave(), PickedPackage());
                 }

                 // Q and E step it as SOLO MISSIONS' sources (data-tabs, 6 Dec).
                 FocusListAfter(WhichFanId);
             });
}

MCOptionalRef<Rml::Element> MCSavesScreen::FirstFocus(Rml::ElementDocument& document)
{
    // SAVE GAME: the name, to type; LOAD GAME: the picked save, to load.
    if (_Saving)
    {
        if (Rml::Element* name = document.GetElementById(NameId); name != nullptr)
        {
            return *name;
        }
    }

    Rml::ElementList rows;

    if (Rml::Element* list = document.GetElementById(ListId); list != nullptr)
    {
        list->GetElementsByClassName(rows, RowClass);
    }

    // The list's rows as RmlUi made them from the model (its template, hidden, left out).
    std::erase_if(rows, [](Rml::Element* row) { return !row->IsVisible(); });

    if (_Picked >= 0 && static_cast<size_t>(_Picked) < rows.size())
    {
        return *rows[static_cast<size_t>(_Picked)];
    }

    return MCRmlScreen::FirstFocus(document);
}

void MCSavesScreen::SetUp(MCMode mode, std::optional<MCSaves::MCCampaign> campaign, std::optional<std::string> package)
{
    EnsureRegistryVersion();
    _Mode = mode;
    _Saving = mode == MCMode::Save;
    _Campaign = campaign;
    _Package = campaign.has_value() ? std::move(package) : std::nullopt;
    ReadCampaignChoices();
    _Eyebrow = _Saving ? "Between missions" : "Main menu";
    _Title = _Saving ? "Save game" : "Load game";
    _Does = _Saving ? "Save" : "Load";
    _Name = _Saving ? MCSaves::FreeName().value_or(std::string()) : std::string();
    _Picked = -1;
    // The saves as the opening's look found them (Kind's saves.look).
    MCSaves::Game().Update();
    Fill(std::nullopt, std::nullopt);
}

void MCSavesScreen::ReadCampaignChoices()
{
    _Choices.clear();
    std::vector<std::string> words{std::string(AllWord)};

    for (const MCSaves::MCCampaign campaign : Campaigns)
    {
        _Choices.emplace_back(campaign, std::nullopt);
        words.emplace_back(MCSaves::CampaignName(campaign));
    }

    for (const MCFanCampaign::MCPackage& package : MCFanCampaign::Installed(MCFileSystem::GameRoot()))
    {
        for (const MCFanCampaign::MCCampaign& campaign : package.Campaigns)
        {
            _Choices.emplace_back(campaign.Expansion ? MCSaves::MCCampaign::Expansion : MCSaves::MCCampaign::Original,
                                  package.Id);
            words.push_back(campaign.Name);
        }
    }

    _Fans = _Choices.size() > Campaigns.size();
    _ChoiceWords.clear();

    for (const std::string& word : words)
    {
        _ChoiceWords += _ChoiceWords.empty() ? word : std::format("{}{}", ChoicesSeparator, word);
    }
}

std::optional<std::string> MCSavesScreen::PickedSave() const
{
    if (_Picked < 0 || static_cast<size_t>(_Picked) >= _Names.size())
    {
        return std::nullopt;
    }

    return _Names[static_cast<size_t>(_Picked)];
}

std::optional<std::string> MCSavesScreen::PickedPackage() const
{
    if (_Picked < 0 || static_cast<size_t>(_Picked) >= _Packages.size())
    {
        return std::nullopt;
    }

    return _Packages[static_cast<size_t>(_Picked)];
}

void MCSavesScreen::Fill(std::optional<std::string> keep, const std::optional<std::string>& keepPackage)
{
    // Port-only (SPEC-campaigns.md): ALL lists every campaign's, a campaign its own (its package's).
    const MCSaves& all = MCSaves::Game();
    std::vector<std::reference_wrapper<const MCSaves::MCSave>> saves =
        _Campaign.has_value()
            ? all.Of(_Campaign, _Package)
            : std::vector<std::reference_wrapper<const MCSaves::MCSave>>(all.All().begin(), all.All().end());
    const std::vector<MCFanCampaign::MCPackage> known = MCMainMenuModel::KnownPackages();

    // SAVE GAME: the player's own first (what a name writes over), then the game's, each newest first.
    if (_Saving)
    {
        std::ranges::stable_partition(saves, [](const MCSaves::MCSave& save)
                                      { return !save.Read || save.When == MCSaves::MCWhen::Named; });
    }

    _Names.clear();
    _Packages.clear();
    _Rows.clear();

    for (const MCSaves::MCSave& save : saves)
    {
        _Names.push_back(save.Name);
        _Packages.push_back(save.Package);

        // A removed campaign's save: its numbers, else its name; REMOVED in place of its facts.
        if (save.Removed)
        {
            _Rows.push_back(MCRow{
                .Mission = save.Read && save.When != MCSaves::MCWhen::Named && save.Operation > 0
                               ? MCMainMenuModel::Stands(save.Operation, save.Mission)
                               : save.Name,
                .Campaign = MCMainMenuModel::NamesOf(save.Campaign, save.Package, known).Short,
                .Removed = true,
            });
            continue;
        }

        _Rows.push_back(MCRow{
            .Mission = save.Read && save.When != MCSaves::MCWhen::Named ? save.MissionName : save.Name,
            .Campaign = save.Read ? MCMainMenuModel::NamesOf(save.Campaign, save.Package, known).Short : std::string(),
            .When = save.Read ? std::string(WhenText(save.When)) : std::string(),
            .Points = save.Read ? MCSaves::PointsText(save.ResourcePoints) : std::string(),
            .Date = MCSaves::Game().DateText(save.Saved),
        });
    }

    std::optional<size_t> kept;

    for (size_t index = 0; keep.has_value() && index < _Names.size() && !kept.has_value(); index++)
    {
        if (_Names[index] == *keep && _Packages[index] == keepPackage)
        {
            kept = index;
        }
    }

    if (kept.has_value())
    {
        _Picked = static_cast<int>(*kept);
    }
    else
    {
        // LOAD GAME picks the newest; SAVE GAME none (SAVE makes a new save).
        _Picked = !_Saving && !_Names.empty() ? 0 : -1;
    }

    _Revision = MCSaves::Game().Revision();
    ShowPick();
    SetControls();
    Changed();
}

void MCSavesScreen::ShowPick()
{
    std::optional<MCSaves::MCSave> shown;
    const std::optional<std::string> picked = PickedSave();
    _PickEyebrow.clear();
    _PickRemoved.clear();

    if (picked.has_value())
    {
        if (const MCOptionalRef<const MCSaves::MCSave> save = MCSaves::Game().Find(*picked, PickedPackage());
            save.has_value())
        {
            shown = save->get();
        }
    }
    else if (_Saving && GlobalLog() != nullptr)
    {
        // Nothing picked on SAVE GAME: the save SAVE makes.
        shown = MCSaves::Unsaved(PlayedCampaign(), GlobalLog()->CurrentMission,
                                 static_cast<uint32_t>(std::max(ResourcePoints, 0)));
        _PickEyebrow = "This save";
    }

    _PickShown = shown.has_value();
    const std::vector<MCFanCampaign::MCPackage> known = MCMainMenuModel::KnownPackages();

    // Port-only (SPEC-campaigns.md): a removed campaign's save says so, in place of its facts, LOAD off.
    if (shown.has_value() && shown->Removed)
    {
        const auto package = std::ranges::find(known, shown->Package, &MCFanCampaign::MCPackage::Id);
        _PickHeading = !_Rows.empty() && _Picked >= 0 ? _Rows[static_cast<size_t>(_Picked)].Mission : shown->Name;
        _PickCampaign = MCMainMenuModel::NamesOf(shown->Campaign, shown->Package, known).Whole;
        _PickRemoved =
            std::vformat(RemovedFormat, std::make_format_args(package != known.end() ? package->Title : _PickCampaign));
        _PickOperation.clear();
        _PickMission.clear();
        _PickSaved.clear();
        _PickPoints.clear();
        _PickDate.clear();
        _Map.Want(*this, std::string());
        return;
    }

    const bool read = shown.has_value() && shown->Read;
    _PickHeading = !shown.has_value() ? std::string() : read ? shown->MissionName : shown->Name;
    _PickCampaign = read ? MCMainMenuModel::NamesOf(shown->Campaign, shown->Package, known).Whole : std::string();
    _PickOperation = read ? std::format("{}{}{}", shown->Operation, OperationDot, shown->OperationName) : std::string();
    _PickMission = read ? std::to_string(shown->Mission) : std::string();
    _PickSaved = read ? std::string(SavedText(shown->When)) : std::string();
    _PickPoints = read ? MCSaves::PointsText(shown->ResourcePoints) : std::string();
    _PickDate = !shown.has_value()     ? std::string()
                : _PickEyebrow.empty() ? MCSaves::Game().DateText(shown->Saved)
                                       : std::string("Now");
    // Port-only (SPEC-menus.md: no late read): its mission's map, read ahead (MCRmlPictureSlot); the game's thread read
    // and decoded it as it was picked, then again to draw it.
    _Map.Want(*this,
              read && !shown->Scenario.empty() ? MCRmlArt::MapSource(shown->Scenario, shown->Package) : std::string());
}

void MCSavesScreen::SetControls()
{
    const size_t count = _Rows.size();
    _All = !_Campaign.has_value();
    _Count = count == 0 ? std::string("No saves") : count == 1 ? std::string("1 save") : std::format("{} saves", count);
    _Empty = _Campaign.has_value() ? "No saves in this campaign yet." : "No saves yet.";
    _CanDelete = _Picked >= 0;
    _CanMain = _Saving || (_Picked >= 0 && _PickRemoved.empty());

    if (_Saving)
    {
        Keys = {{"Enter", "Save"}, {"Esc", "Back"}};
    }
    else if (count > 0)
    {
        Keys = {{"Enter", "Load"}, {"Del", "Delete"}, {"Esc", "Back"}};
    }
    else
    {
        Keys = {{"Esc", "Back"}};
    }

    ShowKeys();

    if (const MCOptionalRef<Rml::ElementDocument> document = Document(); document.has_value())
    {
        if (Rml::Element* which = document->get().GetElementById(WhichId); which != nullptr)
        {
            int choice = AllChoice;

            if (_Campaign.has_value())
            {
                choice = static_cast<int>(std::ranges::find(Campaigns, *_Campaign) - Campaigns.begin()) + 1;
            }

            if (MCRmlKit::Choice(*which) != choice)
            {
                MCRmlKit::SetChoice(*which, choice);
            }
        }

        // Port-only (SPEC-campaigns.md): the stepper's words, and its choice.
        if (Rml::Element* which = document->get().GetElementById(WhichFanId); which != nullptr)
        {
            const auto chosen = std::ranges::find_if(_Choices, [this](const auto& entry)
                                                     { return entry.first == _Campaign && entry.second == _Package; });
            const int choice = _Campaign.has_value() && chosen != _Choices.end()
                                   ? static_cast<int>(chosen - _Choices.begin()) + 1
                                   : AllChoice;
            which->SetAttribute(ChoicesAttribute, _ChoiceWords);

            if (MCRmlKit::Choice(*which) != choice)
            {
                MCRmlKit::SetChoice(*which, choice);
            }
        }
    }
}

void MCSavesScreen::Changed()
{
    if (_Model != nullptr)
    {
        _Model->Changed();
    }
}

void MCSavesScreen::Pick(int row)
{
    const int picked = row >= 0 && static_cast<size_t>(row) < _Rows.size() ? row : -1;

    if (picked == _Picked)
    {
        return;
    }

    _Picked = picked;

    // SAVE GAME: the picked save's name in the box, to write over it.
    if (_Saving && picked >= 0)
    {
        _Name = _Names[static_cast<size_t>(picked)];
    }

    ShowPick();
    SetControls();
    Changed();
}

void MCSavesScreen::PressMain()
{
    if (Writing())
    {
        return;
    }

    if (!_Saving)
    {
        if (const std::optional<std::string> name = PickedSave(); name.has_value() && _CanMain)
        {
            Load(*name, PickedPackage());
        }

        return;
    }

    std::string name = Trimmed(_Name);

    if (name.empty())
    {
        name = MCSaves::FreeName().value_or(std::string());
    }

    // Port-only (Redux HD): the disk asked at the press, not just the list: a save listed by a name differing past
    // ASCII's case, or one another copy of the game saved since, is asked about too (it was written over unasked).
    if (const MCSaves::MCWrittenOver over = MCSaves::Game().WrittenOver(name); over.Exists)
    {
        Say(MCSavesDialog::MCSay{
            .Question = std::string(MCSavesMenu::OverwriteQuestion),
            .First = over.Listed.has_value() ? WhatText(over.Listed->get()) : name + ".",
            .Second = over.Listed.has_value() ? WhenSentence(over.Listed->get()) : std::string(),
            .Answer = "Overwrite",
            .Asks = true,
            .Answered = [this, name] { Save(name); },
        });
        return;
    }

    Save(name);
}

void MCSavesScreen::PressDelete()
{
    if (Writing())
    {
        return;
    }

    const std::optional<std::string> name = PickedSave();
    const std::optional<std::string> package = PickedPackage();
    const MCOptionalRef<const MCSaves::MCSave> save =
        name.has_value() ? MCSaves::Game().Find(*name, package) : MCOptionalRef<const MCSaves::MCSave>();

    if (!save.has_value())
    {
        return;
    }

    Say(MCSavesDialog::MCSay{
        .Question = std::string(MCSavesMenu::DeleteQuestion),
        .First = WhatText(save->get()),
        .Second = WhenSentence(save->get()),
        .Answer = "Delete",
        .Asks = true,
        .Answered =
            [this, name = *name, package]
        {
            // The row after it picked in its place (the one before, for the last).
            std::optional<size_t> index;

            for (size_t row = 0; row < _Names.size() && !index.has_value(); row++)
            {
                if (_Names[row] == name && _Packages[row] == package)
                {
                    index = row;
                }
            }

            std::optional<size_t> next;

            if (index.has_value() && *index + 1 < _Names.size())
            {
                next = *index + 1;
            }
            else if (index.has_value() && *index > 0)
            {
                next = *index - 1;
            }

            if (!MCSaves::Game().Delete(name, package))
            {
                // Still there: its row kept picked, and the window says so.
                Fill(name, package);
                Say(MCSavesDialog::MCSay{.Question = std::string(MCSavesMenu::DeleteFailedText), .Answer = "OK"});
                return;
            }

            Fill(next.has_value() ? std::optional(_Names[*next]) : std::nullopt,
                 next.has_value() ? _Packages[*next] : std::nullopt);

            // SAVE GAME: NAME follows the new pick, as a picked row's does (the first free name with none left).
            if (_Saving)
            {
                _Name = PickedSave().value_or(MCSaves::FreeName().value_or(std::string()));
                Changed();
            }
        },
    });
}

bool MCSavesScreen::OnKey(int key, int /*modifiers*/)
{
    if (key == Rml::Input::KI_DELETE)
    {
        PressDelete();
        return true;
    }

    return false;
}

void MCSavesScreen::Say(MCSavesDialog::MCSay say)
{
    if (!_Dialog)
    {
        _Dialog = Layer().CreateChild<MCSavesDialog>([](MCSavesDialog&) {});
    }

    _Dialog->Ask(std::move(say));
}

void MCSavesScreen::Load(const std::string& name, const std::optional<std::string>& package)
{
    const std::weak_ptr<MCRmlScreen> self = weak_from_this();
    // The save loaded live from the press, a step a frame (after the briefing's document); the briefing set up once dark.
    // Port-only (SPEC-campaigns.md): first the game's data changed to its campaign's.
    MCSavedGameLoad load = MCSaves::LoadSavedGameAhead(name, true);
    // Refused, the load's result stays "not loaded": LOAD GAME again, saying so.
    std::vector<MCScreenChange::MCPiece> then = MCCampaignMenu::Ahead();
    std::ranges::move(load.Job, std::back_inserter(then));
    std::vector<MCScreenChange::MCPiece> job{MCFanCampaign::ChangePiece(package, std::move(then), [] {})};
    MCScreenFlow::Change(
        "load game",
        [self, name, result = std::move(load.Result)]
        {
            const std::shared_ptr<MCRmlScreen> screen = self.lock();

            if (screen == nullptr)
            {
                return;
            }

            auto& saves = static_cast<MCSavesScreen&>(*screen);
            saves.Hide();

            if (MCMainMenuModel::Played(name, *result))
            {
                return;
            }

            // Refused: LOAD GAME again, saying so.
            saves.Show();
            saves.Say(MCSavesDialog::MCSay{.Question = std::string(MCSavesMenu::RefusedText), .Answer = "OK"});
        },
        std::move(job));
}

void MCSavesScreen::Save(const std::string& name)
{
    SoundSystem()->StopDigitalMusic();

    // Port-only (Redux HD): the campaign packed now, the disk's work (the flushes, the rename, the folder looked at
    // again: 10-40 ms on the Mac, more on Windows when another program holds the old file) off the game's thread, its
    // result said once it's done (OnFrame).
    if (const std::optional<MCSaves::MCWritten> refused = MCSaves::Game().BeginWrite(name); refused.has_value())
    {
        ShowWritten(name, *refused);
        return;
    }

    _Writing = name;
}

void MCSavesScreen::OnFrame()
{
    // The picked save's map, once made (ShowPick dropped any read for a pick since), let go once its draw has it.
    _Map.Frame(*this);

    if (!_Writing.has_value())
    {
        return;
    }

    if (const std::optional<MCSaves::MCWritten> written = MCSaves::Game().WriteEnded(); written.has_value())
    {
        const std::string name = *std::exchange(_Writing, std::nullopt);
        ShowWritten(name, *written);
    }
}

bool MCSavesScreen::OnRawKey(const SDL_KeyboardEvent& /*key*/)
{
    return Writing();
}

void MCSavesScreen::ShowWritten(const std::string& name, MCSaves::MCWritten written)
{
    SoundSystem()->PlayDigitalMusic(LogisticsMusic, true);

    if (written == MCSaves::MCWritten::Saved)
    {
        Fill(name, MCFanCampaign::InPlayId());
        Say(MCSavesDialog::MCSay{.Question = std::string(MCSavesMenu::SavedText),
                                 .Answer = "OK",
                                 .Answered = BackToCampaign,
                                 .ClosesAfter = MCSavesMenu::SavedSeconds});
        return;
    }

    Fill(PickedSave(), PickedPackage());
    Say(MCSavesDialog::MCSay{.Question = std::string(FailedText(written)), .Answer = "OK"});
}

void MCSavesScreen::BackToCampaign()
{
    MCScreenFlow::Change(
        "saved",
        []
        {
            if (const MCOptionalRef<MCSavesScreen> screen = MCSavesMenu::Screen(); screen.has_value())
            {
                screen->get().Hide();
            }

            // The campaign's screens on the tab left (the old save screen's way back, whose 1998 PURCHASING and 'MECH
            // BAY are the remade campaign's tabs).
            MCCampaignMenu::ComeBack();
            GlobalLog()->SetUpBriefingScreen();
            SoundSystem()->PlayDigitalMusic(LogisticsMusic, true);
        },
        MCCampaignMenu::Ahead());
}

void MCSavesScreen::OnHide()
{
    _Map.Drop();
}

void MCSavesScreen::OnDestroy()
{
    _Map.Drop();

    if (const std::shared_ptr<MCSavesDialog> dialog = _Dialog.Lock(); dialog != nullptr)
    {
        dialog->Close();
    }

    _Model.reset();
    MCRmlScreen::OnDestroy();
}

// MCSavesMenu

MCScreenFlow::MCScreenKind MCSavesMenu::Kind(MCSavesScreen::MCMode mode)
{
    using MCMode = MCSavesScreen::MCMode;
    // Kept (its document read once): each opening fills it again from the saves as they are (saves.fill).
    MCScreenFlow::MCScreenKind kind =
        MCRmlFlow::Kind(mode == MCMode::Load ? "load" : "save", SharedScreen, MCRmlFlow::MCKeep::Kept);
    kind.Prepare = [made = std::move(kind.Prepare), mode]
    {
        // Read (first time), then filled for this opening and its data shown, then laid out and recorded; nothing when
        // it can't be read.
        std::vector<MCScreenChange::MCPiece> pieces = made();
        const auto fill = [mode]
        {
            if (const MCOptionalRef<MCSavesScreen> screen = Screen();
                screen.has_value() && screen->get().Error().empty())
            {
                MCSavesScreen& saves = screen->get();
                saves.Back = [] { MCScreenFlow::Back(); };
                saves.SetUp(mode,
                            mode == MCMode::Save ? std::optional(PlayedCampaign())
                                                 : std::exchange(NextLoadCampaign, std::nullopt),
                            mode == MCMode::Save ? MCFanCampaign::InPlayId()
                                                 : std::exchange(NextLoadPackage, std::nullopt));
                saves.Layer().Context().Update();
            }
        };

        return MCSavesMenu::FillAfterLook(std::move(pieces), "saves.fill", fill);
    };

    // The one screen shows both: the kind shows while it does in its mode.
    kind.Shows = [mode]
    {
        const MCOptionalRef<MCSavesScreen> screen = Screen();
        return screen.has_value() && screen->get().Shown() && screen->get().Mode() == mode;
    };

    kind.GivesWay = true;
    return kind;
}

std::vector<MCScreenChange::MCPiece> MCSavesMenu::FillAfterLook(std::vector<MCScreenChange::MCPiece> pieces,
                                                                std::string_view part, std::function<void()> fill)
{
    if (pieces.empty())
    {
        return pieces;
    }

    // Port-only (Redux HD): the saves looked at again off the game's thread from the change's start, the fill waiting
    // for the look.
    const auto looked = []
    {
        MCSaves::Game().Update();
        return !MCSaves::Game().Looking();
    };

    return FillAfter(std::move(pieces), part, std::move(fill),
                     MCScreenChange::MCPiece{.Part = "saves.look", .Run = [] { MCSaves::Game().Look(); }},
                     MCScreenChange::MCPiece{.Part = "saves.looked", .Until = looked});
}

std::vector<MCScreenChange::MCPiece> MCSavesMenu::FillAfter(std::vector<MCScreenChange::MCPiece> pieces,
                                                            std::string_view part, std::function<void()> fill,
                                                            MCScreenChange::MCPiece look,
                                                            MCScreenChange::MCPiece looked)
{
    if (pieces.empty())
    {
        return pieces;
    }

    const auto read = std::ranges::find(pieces, ReadPart, &MCScreenChange::MCPiece::Part);
    const auto at = pieces.insert(read != pieces.end() ? read + 1 : pieces.begin(),
                                  MCScreenChange::MCPiece{.Part = part, .Run = std::move(fill)});
    pieces.insert(at, std::move(looked));
    pieces.insert(pieces.begin(), std::move(look));
    return pieces;
}

void MCSavesMenu::OpenLoad(std::optional<MCSaves::MCCampaign> campaign, std::optional<std::string> package)
{
    NextLoadCampaign = campaign;
    NextLoadPackage = std::move(package);

    // Refused while another change runs: the press goes no further, and the next LOAD GAME opens on ALL.
    if (!MCScreenFlow::Open(MCMenuScreens::Load()))
    {
        NextLoadCampaign.reset();
        NextLoadPackage.reset();
    }
}

MCOptionalRef<MCSavesScreen> MCSavesMenu::Screen()
{
    const std::shared_ptr<MCSavesScreen> screen = TheScreen().Lock();
    return screen != nullptr && !screen->WasDestroyed() ? MCOptionalRef<MCSavesScreen>(*screen) : std::nullopt;
}
