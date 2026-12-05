#include "stdafx.h"
#include "logistics/MCCampaignsMenu.h"
#include "logistics/MCMainMenuScreen.h"
#include "logistics/MCMenuScreens.h"
#include "logistics/MCSaves.h"
#include "logistics/MCSavesMenu.h"
#include "update/MCUpdateWork.h"
#include "ui/MCRmlArt.h"
#include "ui/MCRmlDialog.h"
#include "ui/MCRmlFlow.h"
#include "ui/MCRmlLayer.h"
#include "ui/MCRmlModel.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>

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
    /// <summary>The page's picture: the map covers its strip, centred.</summary>
    constexpr const char* PictureFit = "cover center center";
    /// <summary>The count over the list: "2 campaigns", "1 campaign".</summary>
    constexpr std::string_view CountFormat = "{} campaigns";
    constexpr std::string_view OneCampaign = "1 campaign";
    /// <summary>The hint line's keys and what they do.</summary>
    constexpr std::string_view EnterKey = "Enter";
    constexpr std::string_view EscapeKey = "Esc";
    constexpr std::string_view BackWord = "Back";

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
    _PageShown = picked.has_value();
    _PageName = picked.has_value() ? picked->get().Name : std::string();
    _PageAuthors = picked.has_value() ? picked->get().PageAuthors : std::string();
    _PagePlayed = picked.has_value() ? picked->get().Played : std::string();
    _PageMissions =
        picked.has_value() && picked->get().Missions > 0 ? std::to_string(picked->get().Missions) : std::string();
    _PageSize = picked.has_value() && picked->get().Package.has_value() && picked->get().Bytes > 0
                    ? MCUpdateWork::SizeText(picked->get().Bytes)
                    : std::string();
    // A campaign with a save continues it (its LOAD and NEW CAMPAIGN before it); one not started starts.
    _Started = picked.has_value() && !picked->get().Latest.empty();
    _MainWord = std::string(_Started ? MCCampaignsMenu::ContinueWord : MCCampaignsMenu::NewCampaignWord);
    Keys = {{std::string(EnterKey), _MainWord}, {std::string(EscapeKey), std::string(BackWord)}};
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

    if (picked->get().Latest.empty())
    {
        PressNew();
        return;
    }

    MCMainMenuScreens::Play(*this, picked->get().Latest, true, "continue campaign", picked->get().Package);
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
    if (const MCOptionalRef<const MCMainMenuModel::MCCampaignEntry> picked = PickedCampaign(); picked.has_value())
    {
        MCMainMenuModel::NewCampaign(picked->get().Campaign, picked->get().Package);
    }
}

void MCCampaignsScreen::OnFrame()
{
    _Picture.Frame(*this);

    // A look at the saves finished: shown again where it found a change.
    MCSaves& saves = MCSaves::Game();
    saves.Update();

    if (saves.Revision() != _Revision)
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
