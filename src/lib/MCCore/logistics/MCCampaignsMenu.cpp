#include "stdafx.h"
#include "logistics/MCCampaignsMenu.h"
#include "logistics/MCMainMenuScreen.h"
#include "logistics/MCMenuScreens.h"
#include "logistics/MCSaves.h"
#include "logistics/MCSavesMenu.h"
#include "main/MCUpdater.h"
#include "ui/MCRmlArt.h"
#include "ui/MCRmlDialog.h"
#include "ui/MCRmlFlow.h"
#include "ui/MCRmlLayer.h"
#include "ui/MCRmlModel.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Input.h>

#include <cmath>

namespace
{
    constexpr const char* ScreenDocument = "campaigns.rml";
    constexpr const char* ScreenModel = "campaigns";
    /// <summary>The flow's name for the screen, as the main menu's submenu it was had it.</summary>
    constexpr const char* KindName = "campaigns";
    /// <summary>The document's places (ui/campaigns.rml).</summary>
    constexpr const char* ListId = "rows";
    constexpr const char* RowClass = "list-row";
    constexpr const char* PictureId = "picture";
    constexpr const char* MainId = "main";
    /// <summary>LOAD's, not "load": the sheet it shares with LOAD GAME (saves.rcss) places that screen's panel by it.</summary>
    constexpr const char* LoadId = "load-saves";
    constexpr const char* NewId = "new";
    constexpr const char* BackId = "back";
    constexpr const char* RemoveId = "remove";
    /// <summary>The page's picture: the map covers its strip, centred.</summary>
    constexpr const char* PictureFit = "cover center center";
    /// <summary>The count over the list: "2 campaigns", "1 campaign".</summary>
    constexpr std::string_view CountFormat = "{} campaigns";
    constexpr std::string_view OneCampaign = "1 campaign";
    /// <summary>The hint line's keys and what they do.</summary>
    constexpr std::string_view EnterKey = "Enter";
    constexpr std::string_view EscapeKey = "Esc";
    constexpr std::string_view DeleteKey = "Del";
    constexpr std::string_view BackWord = "Back";
    /// <summary>The download's meter's fill: its share in, as a width ("40%").</summary>
    constexpr std::string_view MeterFormat = "{}%";
    constexpr double WholePercent = 100.0;

    using MCPackageStage = MCMainMenuModel::MCPackageStage;

    /// <summary>
    /// Port-only (SPEC-campaigns.md): the main action's word for a campaign at <paramref name="stage"/>: CONTINUE or NEW
    /// CAMPAIGN (<paramref name="started"/>) for one got, else its package's; empty for none.
    /// </summary>
    std::string_view MainWordOf(MCPackageStage stage, bool started)
    {
        switch (stage)
        {
            case MCPackageStage::Got:
                return started ? MCCampaignsMenu::ContinueWord : MCCampaignsMenu::NewCampaignWord;
            case MCPackageStage::NotGot:
                return MCCampaignsMenu::GetWord;
            case MCPackageStage::Downloading:
                return MCCampaignsMenu::StopWord;
            case MCPackageStage::Stopped:
                return MCCampaignsMenu::ResumeWord;
            case MCPackageStage::Failed:
                return MCCampaignsMenu::RetryWord;
            case MCPackageStage::NextStart:
                return MCUpdater::CanRestartForCampaigns() ? MCCampaignsMenu::RestartWord : std::string_view();
            case MCPackageStage::Waiting:
            case MCPackageStage::Removing:
                break;
        }

        return {};
    }

    /// <summary>Whether the next opening picks the campaign it opens on (the main menu's CAMPAIGNS), not the one kept.</summary>
    bool OpensFresh = true;

    MCGuiHandle<MCCampaignsScreen>& TheScreen()
    {
        static MCGuiHandle<MCCampaignsScreen> screen;
        return screen;
    }

    /// <summary>The screen (MCRmlFlow's make): made on the menus' layer the first time it's wanted, and kept.</summary>
    MCGuiHandle<MCRmlScreen> KeptScreen(MCRmlLayer& layer)
    {
        if (const std::shared_ptr<MCCampaignsScreen> screen = TheScreen().Lock();
            screen == nullptr || screen->WasDestroyed())
        {
            TheScreen() = layer.CreateChild<MCCampaignsScreen>([](MCCampaignsScreen&) {});
        }

        return TheScreen();
    }
}

// MCCampaignsScreen

MCCampaignsScreen::MCCampaignsScreen() : _Picture(PictureId, PictureFit)
{
    SetDocument(ScreenDocument);
}

MCCampaignsScreen::~MCCampaignsScreen() = default;

void MCCampaignsScreen::MakeModels(Rml::Context& context)
{
    _Model = std::make_unique<MCRmlModel>(context, ScreenModel);
    MCRmlModel& model = *_Model;
    model.Value("count", _Count);
    model.Value("picked", _Picked);
    model.Value("shown", _PageShown);
    model.Value("pageName", _PageName);
    model.Value("pageAuthors", _PageAuthors);
    model.Value("pagePlayed", _PagePlayed);
    model.Value("pageMissions", _PageMissions);
    model.Value("pageSize", _PageSize);
    model.Value("started", _Started);
    model.Value("mainWord", _MainWord);
    model.Value("mainIsMain", _MainIsMain);
    model.Value("removable", _Removable);
    model.Value("pageSay", _PageSay);
    model.Value("sayFailed", _SayFailed);
    model.Value("meter", _Meter);
    model.Value("pageSummary", _PageSummary);
    model.List("rows", _Rows, std::pair{"group", &MCRow::Group}, std::pair{"heads", &MCRow::Heads},
               std::pair{"name", &MCRow::Name}, std::pair{"credit", &MCRow::Credit}, std::pair{"line", &MCRow::Line});
    model.Event("pick",
                [this](const Rml::VariantList& arguments)
                {
                    if (!arguments.empty())
                    {
                        Pick(arguments.front().Get<int>());
                    }
                });
}

void MCCampaignsScreen::OnLoaded(Rml::ElementDocument& /*document*/)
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
    OnClick(LoadId, [this] { PressLoad(); });
    OnClick(NewId, [this] { PressNew(); });
    OnClick(RemoveId, [this] { PressRemove(); });
}

void MCCampaignsScreen::OnShow()
{
    MCRmlDialogs::SetPlace(std::string(MCCampaignsMenu::Place));
}

MCOptionalRef<Rml::Element> MCCampaignsScreen::FirstFocus(Rml::ElementDocument& document)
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
        // Scrolled to in the list's room, which the kept screen keeps scrolled as it was left.
        Rml::Element& row = *rows[static_cast<size_t>(_Picked)];
        row.ScrollIntoView(Rml::ScrollAlignment::Nearest);
        return row;
    }

    return MCRmlScreen::FirstFocus(document);
}

void MCCampaignsScreen::SetUp(bool fresh)
{
    // The campaign picked, kept by its campaign and package: the list may have changed under it (a save deleted in its
    // LOAD GAME, a package got or removed).
    const std::optional<std::pair<MCSaves::MCCampaign, std::optional<std::string>>> kept =
        !fresh && PickedCampaign().has_value()
            ? std::optional(std::pair{PickedCampaign()->get().Campaign, PickedCampaign()->get().Package})
            : std::nullopt;
    MCSaves& saves = MCSaves::Game();
    saves.Update();
    MCMainMenuModel::MCCampaignList list = MCMainMenuModel::Campaigns();
    _Campaigns = std::move(list.Campaigns);
    _Revision = saves.Revision();
    _UpdaterRevision = MCUpdater::Revision();
    _Rows.clear();

    for (size_t index = 0; index < _Campaigns.size(); index++)
    {
        const MCMainMenuModel::MCCampaignEntry& campaign = _Campaigns[index];
        _Rows.push_back(MCRow{.Group = campaign.Group,
                              .Heads = index == 0 || _Campaigns[index - 1].Group != campaign.Group,
                              .Name = campaign.Name,
                              .Credit = campaign.LineCredit(),
                              .Line = campaign.Rest()});
    }

    _Count = _Campaigns.size() == 1 ? std::string(OneCampaign) : std::format(CountFormat, _Campaigns.size());
    const auto found =
        kept.has_value()
            ? std::ranges::find_if(_Campaigns, [&](const MCMainMenuModel::MCCampaignEntry& campaign)
                                   { return campaign.Campaign == kept->first && campaign.Package == kept->second; })
            : _Campaigns.end();

    if (found != _Campaigns.end())
    {
        _Picked = static_cast<int>(found - _Campaigns.begin());
    }
    else if (_Campaigns.empty())
    {
        _Picked = -1;
    }
    else
    {
        _Picked = list.Opens >= 0 && static_cast<size_t>(list.Opens) < _Campaigns.size() ? list.Opens : 0;
    }

    ShowPick();
    Changed();
}

MCOptionalRef<const MCMainMenuModel::MCCampaignEntry> MCCampaignsScreen::PickedCampaign() const
{
    if (_Picked < 0 || static_cast<size_t>(_Picked) >= _Campaigns.size())
    {
        return std::nullopt;
    }

    return _Campaigns[static_cast<size_t>(_Picked)];
}

void MCCampaignsScreen::ShowPick()
{
    const MCOptionalRef<const MCMainMenuModel::MCCampaignEntry> picked = PickedCampaign();
    const MCPackageStage stage = picked.has_value() ? picked->get().Stage : MCPackageStage::Got;
    const bool got = stage == MCPackageStage::Got;
    _PageShown = picked.has_value();
    _PageName = picked.has_value() ? picked->get().Name : std::string();
    _PageAuthors = picked.has_value() ? picked->get().PageAuthors : std::string();
    // Port-only (SPEC-campaigns.md): a package not got has no PLAYED; its size on its page with REMOVE once got, a
    // download's sentence and meter, a merge's summary.
    _PagePlayed = picked.has_value() && got ? picked->get().Played : std::string();
    _PageMissions =
        picked.has_value() && picked->get().Missions > 0 ? std::to_string(picked->get().Missions) : std::string();
    _PageSize = picked.has_value() && (got || stage == MCPackageStage::NotGot || stage == MCPackageStage::Waiting)
                    ? picked->get().Size
                    : std::string();
    _Removable = picked.has_value() && picked->get().Removable;
    _PageSay = picked.has_value() ? picked->get().Say : std::string();
    _SayFailed = picked.has_value() && picked->get().SayFailed;
    _Meter = picked.has_value() && picked->get().Meter >= 0
                 ? std::format(MeterFormat, std::lround(picked->get().Meter * WholePercent))
                 : std::string();
    _PageSummary = picked.has_value() ? picked->get().Summary : std::string();
    // A campaign with a save continues it (its LOAD and NEW CAMPAIGN before it); one not started starts; a package not
    // got its own action, STOP plain.
    _Started = picked.has_value() && got && !picked->get().Latest.empty();
    _MainWord = picked.has_value() ? std::string(MainWordOf(stage, _Started)) : std::string();
    _MainIsMain = stage != MCPackageStage::Downloading;
    Keys.clear();

    if (!_MainWord.empty())
    {
        Keys.push_back(MCRmlKeyHint{std::string(EnterKey), _MainWord});
    }

    if (_Removable)
    {
        Keys.push_back(MCRmlKeyHint{std::string(DeleteKey), std::string(MCCampaignsMenu::RemoveWord)});
    }

    Keys.push_back(MCRmlKeyHint{std::string(EscapeKey), std::string(BackWord)});
    ShowKeys();
    // Port-only (SPEC-menus.md: no late read): its picture read ahead (MCRmlPictureSlot).
    _Picture.Want(*this, picked.has_value() ? picked->get().Picture : std::string());
}

void MCCampaignsScreen::Changed()
{
    if (_Model != nullptr)
    {
        _Model->Changed();
    }
}

void MCCampaignsScreen::Pick(int row)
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

void MCCampaignsScreen::PressMain()
{
    const MCOptionalRef<const MCMainMenuModel::MCCampaignEntry> picked = PickedCampaign();

    if (!picked.has_value())
    {
        return;
    }

    const MCMainMenuModel::MCCampaignEntry& campaign = picked->get();

    // Port-only (SPEC-campaigns.md): a package not got: its download's action, the list shown again as it moves on.
    if (campaign.Stage != MCPackageStage::Got && campaign.Package.has_value())
    {
        const std::string& id = *campaign.Package;

        switch (campaign.Stage)
        {
            case MCPackageStage::NotGot:
            case MCPackageStage::Failed:
                MCUpdater::GetCampaign(id);
                break;
            case MCPackageStage::Downloading:
                MCUpdater::StopCampaign(id);
                break;
            case MCPackageStage::Stopped:
                MCUpdater::ResumeCampaign(id);
                break;
            case MCPackageStage::NextStart:
            {
                if (MCUpdater::CanRestartForCampaigns())
                {
                    MCUpdater::RestartForCampaigns();
                }

                break;
            }
            case MCPackageStage::Got:
            case MCPackageStage::Waiting:
            case MCPackageStage::Removing:
                break;
        }

        SetUp(false);
        return;
    }

    if (campaign.Latest.empty())
    {
        PressNew();
        return;
    }

    MCMainMenuScreens::Play(*this, campaign.Latest, true, "continue campaign", campaign.Package);
}

void MCCampaignsScreen::PressLoad()
{
    if (const MCOptionalRef<const MCMainMenuModel::MCCampaignEntry> picked = PickedCampaign();
        picked.has_value() && !picked->get().Latest.empty())
    {
        MCSavesMenu::OpenLoad(picked->get().Campaign, picked->get().Package);
    }
}

void MCCampaignsScreen::PressNew()
{
    if (const MCOptionalRef<const MCMainMenuModel::MCCampaignEntry> picked = PickedCampaign();
        picked.has_value() && picked->get().Stage == MCPackageStage::Got)
    {
        MCMainMenuModel::NewCampaign(picked->get().Campaign, picked->get().Package);
    }
}

void MCCampaignsScreen::PressRemove()
{
    const MCOptionalRef<const MCMainMenuModel::MCCampaignEntry> picked = PickedCampaign();

    if (!picked.has_value() || !picked->get().Removable || !picked->get().Package.has_value())
    {
        return;
    }

    if (!_Dialog)
    {
        _Dialog = Layer().CreateChild<MCSavesDialog>([](MCSavesDialog&) {});
    }

    _Dialog->Ask(
        MCSavesDialog::MCSay{.Question = std::format(MCCampaignsMenu::RemoveQuestionFormat, picked->get().PackageTitle),
                             .First = std::string(MCCampaignsMenu::SavesStayText),
                             .Answer = std::string(MCCampaignsMenu::RemoveWord),
                             .Asks = true,
                             .Answered = [this, id = *picked->get().Package]
                             {
                                 MCMainMenuModel::RemovePackage(id);
                                 SetUp(false);
                             }});
}

bool MCCampaignsScreen::OnKey(int key, int /*modifiers*/)
{
    if (key == Rml::Input::KI_DELETE)
    {
        PressRemove();
        return true;
    }

    return false;
}

void MCCampaignsScreen::OnFrame()
{
    _Picture.Frame(*this);

    // A look at the saves finished: shown again where it found a change.
    MCSaves& saves = MCSaves::Game();
    saves.Update();

    // Port-only (SPEC-campaigns.md): a package's download moved on, or a package came or went.
    if (saves.Revision() != _Revision || MCUpdater::Revision() != _UpdaterRevision)
    {
        SetUp(false);
    }
}

void MCCampaignsScreen::OnHide()
{
    _Picture.Drop();
}

void MCCampaignsScreen::OnDestroy()
{
    if (const std::shared_ptr<MCSavesDialog> dialog = _Dialog.Lock(); dialog != nullptr)
    {
        dialog->Close();
    }

    _Picture.Drop();
    _Model.reset();
    MCRmlScreen::OnDestroy();
}

// MCCampaignsMenu

MCScreenFlow::MCScreenKind MCCampaignsMenu::Kind()
{
    // Kept (its document read once): each showing fills it again from the saves as they are (campaigns.fill).
    MCScreenFlow::MCScreenKind kind = MCRmlFlow::Kind(KindName, KeptScreen, MCRmlFlow::MCKeep::Kept);
    kind.Prepare = [made = std::move(kind.Prepare)]
    {
        const auto fill = []
        {
            if (const MCOptionalRef<MCCampaignsScreen> screen = Screen();
                screen.has_value() && screen->get().Error().empty())
            {
                MCCampaignsScreen& campaigns = screen->get();
                campaigns.Back = [] { MCScreenFlow::Back(); };
                campaigns.SetUp(std::exchange(OpensFresh, false));
                campaigns.Layer().Context().Update();
            }
        };

        return MCSavesMenu::FillAfterLook(made(), "campaigns.fill", fill);
    };

    return kind;
}

MCOptionalRef<MCCampaignsScreen> MCCampaignsMenu::Screen()
{
    const std::shared_ptr<MCCampaignsScreen> screen = TheScreen().Lock();
    return screen != nullptr && !screen->WasDestroyed() ? MCOptionalRef<MCCampaignsScreen>(*screen) : std::nullopt;
}

void MCCampaignsMenu::Open()
{
    OpensFresh = true;

    // Refused while another change runs: the press goes no further.
    if (!MCScreenFlow::Open(MCMenuScreens::Campaigns()))
    {
        OpensFresh = false;
    }
}
