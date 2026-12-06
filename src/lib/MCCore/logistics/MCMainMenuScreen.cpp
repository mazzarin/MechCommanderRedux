#include "stdafx.h"
#include "logistics/MCMainMenuScreen.h"
#include "logistics/MCCampaignMenu.h"
#include "logistics/MCCampaignsMenu.h"
#include "logistics/MCMainMenuModel.h"
#include "logistics/MCMenuScreens.h"
#include "logistics/MCQuestionWindow.h"
#include "logistics/MCSavesMenu.h"
#include "logistics/MCSoloMenu.h"
#include "logistics/MCUpdateScreen.h"
#include "main/MCFanCampaign.h"
#include "main/MCLogistics.h"
#include "network/MCInternetLobby.h"
#include "ui/MCRmlDialog.h"
#include "ui/MCRmlFlow.h"
#include "ui/MCRmlLayer.h"
#include "ui/MCRmlMenus.h"
#include "ui/MCRmlModel.h"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>

namespace
{
    /// <summary>A panel's flow kind, its document and its model's name.</summary>
    struct MCPanelInfo
    {
        MCMainPanel Panel;
        std::string_view Kind;
        const char* Document;
        const char* Model;
    };

    constexpr std::array<MCPanelInfo, 2> Panels = {{
        {MCMainPanel::Main, "main", "main_menu.rml", "main-menu"},
        {MCMainPanel::Multiplayer, "multiplayer", "main_menu_multiplayer.rml", "multiplayer"},
    }};

    /// <summary>The submenus, prepared ahead while the main menu shows.</summary>
    constexpr std::array<MCMainPanel, 1> Submenus = {MCMainPanel::Multiplayer};

    const MCPanelInfo& InfoOf(MCMainPanel panel)
    {
        return Panels[static_cast<size_t>(panel)];
    }

    /// <summary>The documents' places (ui/main_menu*.rml and their template, ui/main_menu_frame.rml).</summary>
    constexpr const char* ReturnId = "return";
    constexpr const char* ContinueId = "continue";
    constexpr const char* CampaignsId = "campaigns";
    constexpr const char* LoadId = "load";
    constexpr const char* SaveId = "save";
    constexpr const char* SoloId = "solo";
    constexpr const char* MultiplayerId = "multiplayer";
    constexpr const char* PreferencesId = "preferences";
    constexpr const char* CinemaId = "cinema";
    constexpr const char* QuitId = "quit";
    constexpr const char* UpdateId = "update";
    constexpr const char* RestartId = "restart";
    constexpr const char* BackId = "back";
    constexpr const char* InternetId = "internet";
    constexpr const char* LanId = "lan";
    constexpr const char* RetryId = "retry";
    constexpr const char* ChoiceClass = "choice";
    constexpr std::string_view QuitWord = "Quit";
    constexpr std::string_view MainMenuPlace = "Main menu";

    /// <summary>The panel's screen while made, as it was made.</summary>
    std::shared_ptr<MCMainMenuScreen> MadeScreen(MCMainPanel panel)
    {
        const std::shared_ptr<MCRmlScreen> made = MCRmlFlow::Made(InfoOf(panel).Kind).Lock();
        return made != nullptr && !made->WasDestroyed() ? std::static_pointer_cast<MCMainMenuScreen>(made) : nullptr;
    }

    /// <summary>The panel's flow id (the kinds registered first).</summary>
    MCScreenFlow::MCScreenId IdOf(MCMainPanel panel)
    {
        switch (panel)
        {
            case MCMainPanel::Main:
                return MCMenuScreens::Main();
            case MCMainPanel::Multiplayer:
                return MCMenuScreens::Multiplayer();
        }

        return MCScreenFlow::NoScreen;
    }

    /// <summary>The kind's preparation's pieces (the panel made first, if it isn't); none when it can't be made.</summary>
    std::vector<MCScreenChange::MCPiece> PiecesOf(MCMainPanel panel)
    {
        const MCOptionalRef<const MCScreenFlow::MCScreenKind> kind = MCScreenFlow::Kind(IdOf(panel));

        if (!kind.has_value() || kind->get().Prepare == nullptr)
        {
            return {};
        }

        // Copied: making the menus may register the kinds again.
        const std::function<std::vector<MCScreenChange::MCPiece>()> prepare = kind->get().Prepare;
        return prepare();
    }

    /// <summary>
    /// The panel made and read now if it isn't. Port-only (stage 9): where it can't be made or read, the game stops
    /// (MCRmlFlow::Broken): there is no other main menu to show.
    /// </summary>
    std::shared_ptr<MCMainMenuScreen> ReadyScreen(MCMainPanel panel)
    {
        if (std::shared_ptr<MCMainMenuScreen> made = MadeScreen(panel); made != nullptr && made->Ready())
        {
            return made;
        }

        MCScreenChange::RunPieces(PiecesOf(panel));
        std::shared_ptr<MCMainMenuScreen> made = MadeScreen(panel);

        if (made == nullptr || !made->Error().empty())
        {
            MCRmlFlow::Broken(std::format("the main menu's {} can't show: {}", InfoOf(panel).Kind,
                                          made != nullptr ? made->Error() : std::string("it couldn't be made")));
        }

        return made;
    }

    /// <summary>
    /// Logistics' screen the main menu (MCLogistics::NoteTop), as MCLogistics::ShowLogScreen keeps it, so its CANCEL's
    /// way back and logistics' sets go from it.
    /// </summary>
    void MainScreenUnder()
    {
        const std::shared_ptr<MCLogistics> logistics = GlobalLog();
        const MCScreenFlow::MCScreenId top = MCMenuScreens::Top();

        if (logistics == nullptr || top == MCScreenFlow::NoScreen || top == MCMenuScreens::Main())
        {
            return;
        }

        logistics->NoteTop(MCMenuScreens::Main());
    }

}

// ---- MCMainMenuScreen ----

MCMainMenuScreen::MCMainMenuScreen(MCMainPanel panel) : _Panel(panel)
{
    SetDocument(InfoOf(panel).Document);
}

MCMainMenuScreen::~MCMainMenuScreen() = default;

void MCMainMenuScreen::MakeModels(Rml::Context& context)
{
    _Model = std::make_unique<MCRmlModel>(context, InfoOf(_Panel).Model);
    MCRmlModel& model = *_Model;
    model.Value("version", _Version);
    model.Value("update", _Update);
    model.Value("canUpdate", _CanUpdate);
    model.Value("art", _Art);
    model.Value("hasArt", _HasArt);
    model.Value("canRestart", _CanRestart);

    switch (_Panel)
    {
        case MCMainPanel::Main:
        {
            model.Value("returns", _Returns);
            model.Value("returnLine", _ReturnLine);
            model.Value("continues", _Continues);
            model.Value("continueLine", _ContinueLine);
            model.Value("saves", _Saves);
            model.Value("solo", _Solo);
            break;
        }
        case MCMainPanel::Multiplayer:
        {
            model.Value("network", _Network);
            model.Value("internet", _Internet);
            model.Value("online", _Online);
            break;
        }
    }
}

void MCMainMenuScreen::OnLoaded(Rml::ElementDocument& /*document*/)
{
    const auto back = [this]
    {
        if (Back)
        {
            Back();
        }
    };

    OnClick(UpdateId, [] { MCUpdateScreen::Open(); });
    OnClick(RestartId, [] { MCMainMenuModel::RestartForArt(); });

    if (_Panel != MCMainPanel::Main)
    {
        OnClick(BackId, back);
    }

    switch (_Panel)
    {
        case MCMainPanel::Main:
        {
            OnClick(ReturnId, [this] { ReturnToGame(); });
            OnClick(ContinueId, [this] { Continue(); });
            OnClick(CampaignsId, [] { MCCampaignsMenu::Open(); });
            OnClick(LoadId, [] { MCSavesMenu::OpenLoad(std::nullopt); });
            OnClick(SaveId,
                    []
                    {
                        if (GlobalLog() != nullptr && GlobalLog()->CurrentMission != -1)
                        {
                            MCScreenFlow::Open(MCMenuScreens::Save());
                        }
                    });
            // Port-only (you, 6 Dec): SOLO MISSIONS, a screen of its own (logistics/MCSoloMenu), as CAMPAIGNS.
            OnClick(SoloId, [] { MCSoloMenu::Open(); });
            OnClick(MultiplayerId, [] { MCMainMenuScreens::SwapTo(MCMainPanel::Multiplayer); });
            OnClick(PreferencesId, [] { MCScreenFlow::Open(MCMenuScreens::Preferences()); });
            OnClick(CinemaId, [this] { Cinema(); });
            OnClick(QuitId, [] { MCMainMenuScreens::AskQuit(); });
            break;
        }
        case MCMainPanel::Multiplayer:
        {
            OnClick(InternetId, [] { MCScreenFlow::Open(MCMenuScreens::Internet()); });
            OnClick(LanId, [] { MCScreenFlow::Open(MCMenuScreens::Lan()); });
            OnClick(RetryId, [this] { LookForNetwork(); });
            break;
        }
    }
}

void MCMainMenuScreen::OnShow()
{
    // Port-only (SPEC-campaigns.md): MULTIPLAYER plays the release's own data, changed in place as it shows (no fade:
    // the painting holds no game picture); the main menu the campaign held's, changed back.
    if (MCFanCampaign::Change(_Panel == MCMainPanel::Main ? MCFanCampaign::Held() : std::nullopt))
    {
        MCFanCampaign::Shown();
    }

    if (_Panel == MCMainPanel::Multiplayer)
    {
        MCMainMenuModel::EnterMultiplayer();
    }

    Refresh();
    MCRmlDialogs::SetPlace(std::string(MainMenuPlace));
    // The views made from the model now, so the focus goes to a choice that shows (MCRmlScreen::Show).
    Layer().Context().Update();
}

void MCMainMenuScreen::OnHide()
{
    // Asked again as it shows.
    _Count.reset();
}

MCOptionalRef<Rml::Element> MCMainMenuScreen::FirstFocus(Rml::ElementDocument& document)
{
    // The first choice that shows (the main menu's, MULTIPLAYER's), else MULTIPLAYER's RETRY.
    Rml::ElementList choices;
    document.GetElementsByClassName(choices, ChoiceClass);

    for (Rml::Element* choice : choices)
    {
        if (choice->IsVisible())
        {
            return *choice;
        }
    }

    if (Rml::Element* retry = document.GetElementById(RetryId); retry != nullptr && retry->IsVisible())
    {
        return *retry;
    }

    return std::nullopt;
}

void MCMainMenuScreen::Refresh()
{
    switch (_Panel)
    {
        case MCMainPanel::Main:
        {
            MCSaves& saves = MCSaves::Game();

            // The game's first show takes in the look begun as the main menu was made (MCMainMenuScreens::Kind), so
            // CONTINUE shows from the first frame, the focus on it, without looking at the disk again; every other looks
            // again off the game's thread.
            if (saves.Revision() == 0)
            {
                saves.TakeLook();
            }
            else
            {
                saves.Update();
                saves.Look();
            }

            RefreshSaves();
            break;
        }
        case MCMainPanel::Multiplayer:
            RefreshMultiplayer();
            break;
    }

    RefreshFoot();

    if (_Model != nullptr)
    {
        _Model->Changed();
    }
}

void MCMainMenuScreen::RefreshSaves()
{
    _SavesRevision = MCSaves::Game().Revision();

    if (_Panel == MCMainPanel::Main)
    {
        RefreshMain();
    }
}

void MCMainMenuScreen::RefreshMain()
{
    MCMainMenuModel::MCChoices choices = MCMainMenuModel::Choices();
    _Returns = choices.Returns;
    _ReturnLine = std::move(choices.ReturnLine);
    _Saves = choices.Saves;
    _Continues = !choices.Latest.empty();
    _Latest = std::move(choices.Latest);
    _LatestPackage = std::move(choices.LatestPackage);
    _ContinueLine = std::move(choices.ContinueLine);
    _Solo = choices.Solo;
}

void MCMainMenuScreen::RefreshMultiplayer()
{
    LookForNetwork();
}

void MCMainMenuScreen::LookForNetwork()
{
    const MCMainMenuModel::MCNetwork network = MCMainMenuModel::LookForNetwork();
    _Network = network.Network;
    _Internet = network.Internet;
    _Online = std::string(MCMainMenuModel::InternetLine);
    _Count.reset();

    // The count asked once as it opens, shown when it comes; the line stays when the service can't be reached.
    if (_Network && _Internet)
    {
        _Count = MCInternetCount::Ask();
    }

    if (_Model != nullptr)
    {
        _Model->Changed();
    }
}

void MCMainMenuScreen::RefreshFoot()
{
    MCMainMenuModel::MCFoot foot = MCMainMenuModel::Foot();

    if (foot.Version != _Version || foot.Update != _Update || foot.Art != _Art || foot.Restart != _CanRestart)
    {
        _Version = std::move(foot.Version);
        _Update = std::move(foot.Update);
        _CanUpdate = !_Update.empty();
        _Art = std::move(foot.Art);
        _HasArt = !_Art.empty();
        _CanRestart = foot.Restart;

        if (_Model != nullptr)
        {
            _Model->Changed();
        }
    }
}

void MCMainMenuScreen::OnFrame()
{
    RefreshFoot();

    // A look at the saves finished (Refresh's): shown again where it found a change.
    if (_Panel == MCMainPanel::Main)
    {
        MCSaves& saves = MCSaves::Game();
        saves.Update();

        if (saves.Revision() != _SavesRevision)
        {
            RefreshSaves();

            if (_Model != nullptr)
            {
                _Model->Changed();
            }
        }
    }

    if (_Count != nullptr && _Count->Done())
    {
        if (const std::optional<int32_t> online = _Count->Online(); online.has_value())
        {
            _Online = MCMainMenuModel::OnlineText(*online);

            if (_Model != nullptr)
            {
                _Model->Changed("online");
            }
        }

        _Count.reset();
    }

    if (_Panel != MCMainPanel::Main)
    {
        return;
    }

    // The submenus read ahead, a piece a frame from the main menu's second frame, so each swaps in whole at its press.
    if (!_AheadQueued)
    {
        _AheadQueued = true;

        for (const MCMainPanel panel : Submenus)
        {
            for (MCScreenChange::MCPiece& piece : PiecesOf(panel))
            {
                _Ahead.push_back(std::move(piece));
            }
        }

        // Port-only (SPEC-campaigns.md): the single missions looked at off the game's thread, so SOLO MISSIONS' press
        // finds every package's read (each read once a version).
        _Ahead.push_back(MCScreenChange::MCPiece{.Part = "solo.look", .Run = [] { MCSoloMenu::LookAhead(); }});

        return;
    }

    if (!_Ahead.empty())
    {
        const MCScreenChange::MCPiece piece = std::move(_Ahead.front());
        _Ahead.pop_front();
        MCScreenChange::RunPieces(std::span(&piece, 1));
    }
}

void MCMainMenuScreen::OnDestroy()
{
    _Count.reset();
    _Ahead.clear();
    _Model.reset();
    MCRmlScreen::OnDestroy();
}

void MCMainMenuScreen::ReleaseCount()
{
    _Count.reset();
}

void MCMainMenuScreen::Continue()
{
    if (!_Latest.empty())
    {
        MCMainMenuScreens::Play(*this, _Latest, true, "continue", _LatestPackage);
    }
}

void MCMainMenuScreen::ReturnToGame()
{
    MCScreenFlow::Change(
        "return to game",
        []
        {
            MCMainMenuScreens::HideAll();
            MCMainMenuModel::ReturnToGame();
        },
        MCCampaignMenu::Ahead());
}

void MCMainMenuScreen::Cinema()
{
    MCScreenFlow::Change("cinema",
                         []
                         {
                             MCMainMenuScreens::HideAll();
                             MCMainMenuModel::Cinema();
                         });
}

// ---- MCMainMenuScreens ----

MCScreenFlow::MCScreenKind MCMainMenuScreens::Kind(MCMainPanel panel)
{
    MCScreenFlow::MCScreenKind kind = MCRmlFlow::Kind(
        std::string(InfoOf(panel).Kind),
        [panel](MCRmlLayer& layer)
        {
            return MCGuiHandle<MCRmlScreen>(layer.CreateChild<MCMainMenuScreen>(
                [panel](MCMainMenuScreen& made)
                {
                    // The main menu's Escape is the stack's end (QUIT's question); a submenu's the main menu again.
                    made.Back = panel == MCMainPanel::Main ? std::function<void()>([] { MCScreenFlow::Back(); })
                                                           : std::function<void()>([panel] { SwapBack(panel); });
                },
                panel));
        },
        MCRmlFlow::MCKeep::Kept);

    if (panel != MCMainPanel::Main)
    {
        kind.Leave = [panel] { SwapBack(panel); };
    }

    if (panel == MCMainPanel::Main)
    {
        // Port-only (Redux HD): the saves looked at off the game's thread while the main menu is made, for its first show.
        kind.Prepare = [made = std::move(kind.Prepare)]
        {
            std::vector<MCScreenChange::MCPiece> pieces = made();

            if (!pieces.empty())
            {
                pieces.insert(pieces.begin(), {.Part = "saves.look", .Run = [] { MCSaves::Game().Look(); }});
            }

            return pieces;
        };
    }

    return kind;
}

MCOptionalRef<MCMainMenuScreen> MCMainMenuScreens::Screen(MCMainPanel panel)
{
    const std::shared_ptr<MCMainMenuScreen> made = MadeScreen(panel);
    return made != nullptr ? MCOptionalRef<MCMainMenuScreen>(*made) : std::nullopt;
}

void MCMainMenuScreens::Play(MCRmlScreen& from, std::string name, bool campaign, std::string change,
                             std::optional<std::string> package)
{
    const std::weak_ptr<MCRmlScreen> self = from.weak_from_this();
    // The save loaded live from the press, a step a frame (after the briefing's document); the briefing set up once dark.
    // Port-only (SPEC-campaigns.md): first the game's data changed to its campaign's.
    MCSavedGameLoad load = MCMainMenuModel::Play(name, campaign);
    // Refused, the load's result stays "not loaded": the screen again, saying so.
    std::vector<MCScreenChange::MCPiece> then = MCCampaignMenu::Ahead();
    std::ranges::move(load.Job, std::back_inserter(then));
    std::vector<MCScreenChange::MCPiece> job{MCFanCampaign::ChangePiece(std::move(package), std::move(then), [] {})};
    MCScreenFlow::Change(
        std::move(change),
        [self, name = std::move(name), result = std::move(load.Result)]
        {
            const std::shared_ptr<MCRmlScreen> screen = self.lock();

            if (screen == nullptr)
            {
                return;
            }

            screen->Hide();

            if (MCMainMenuModel::Played(name, *result))
            {
                return;
            }

            // Refused: the screen again, saying so.
            screen->Show();
            MCRmlDialogs::Show(MCRmlDialog::MCSay{.Text = std::string(MCSavesMenu::RefusedText)});
        },
        std::move(job));
}

std::vector<MCScreenChange::MCPiece> MCMainMenuScreens::Prepare(MCMainPanel panel)
{
    return PiecesOf(panel);
}

bool MCMainMenuScreens::Ready(MCMainPanel panel)
{
    const std::shared_ptr<MCMainMenuScreen> made = MadeScreen(panel);
    return made == nullptr || made->Ready() || !made->Error().empty();
}

void MCMainMenuScreens::ShowNow(MCMainPanel panel)
{
    const std::shared_ptr<MCMainMenuScreen> screen = ReadyScreen(panel);

    // Shown already on top: as it is.
    if (const MCOptionalRef<MCRmlScreen> top = screen->Layer().Top();
        screen->Shown() && top.has_value() && &top->get() == screen.get())
    {
        return;
    }

    // As logistics' screen changing does (MCRmlFlow::HideScreens), the remade screens over the main menu go.
    MainScreenUnder();
    screen->Layer().HideAll();
    screen->Show();
    MCScreenFlow::Noted();
}

void MCMainMenuScreens::ShowMain()
{
    ShowNow(MCMainPanel::Main);
}

void MCMainMenuScreens::SwapTo(MCMainPanel panel)
{
    // A change of screen running: the press goes no further.
    if (MCScreenChange::Running())
    {
        return;
    }

    const std::shared_ptr<MCMainMenuScreen> screen = ReadyScreen(panel);
    screen->Show();

    if (const std::shared_ptr<MCMainMenuScreen> main = MadeScreen(MCMainPanel::Main); main != nullptr)
    {
        main->Hide();
    }

    MCScreenFlow::NoteShown(IdOf(panel));
}

void MCMainMenuScreens::SwapBack(MCMainPanel /*panel*/)
{
    if (MCScreenChange::Running())
    {
        return;
    }

    // The main menu set up again, as 1998's CANCEL did (the multiplayer game let go): its panel in this one's place.
    MCMainMenuModel::ToMainMenu();
}

void MCMainMenuScreens::HideAll()
{
    for (const MCPanelInfo& info : Panels)
    {
        if (const std::shared_ptr<MCMainMenuScreen> screen = MadeScreen(info.Panel);
            screen != nullptr && screen->Shown())
        {
            screen->Hide();
        }
    }
}

bool MCMainMenuScreens::Shown(MCMainPanel panel)
{
    const std::shared_ptr<MCMainMenuScreen> screen = MadeScreen(panel);
    return screen != nullptr && screen->Shown();
}

bool MCMainMenuScreens::MainOnTop()
{
    const std::shared_ptr<MCMainMenuScreen> screen = MadeScreen(MCMainPanel::Main);

    if (screen == nullptr || !screen->Shown())
    {
        return false;
    }

    const MCOptionalRef<MCRmlScreen> top = screen->Layer().Top();
    return top.has_value() && &top->get() == screen.get();
}

bool MCMainMenuScreens::AskQuit()
{
    const std::shared_ptr<MCMainMenuScreen> screen = MadeScreen(MCMainPanel::Main);

    if (screen == nullptr || !screen->Shown())
    {
        return false;
    }

    return static_cast<bool>(MCQuestionWindow::Ask(*screen, std::string(MCMenuScreens::QuitQuestion),
                                                   std::string(QuitWord), GameOverMan, {}));
}

void MCMainMenuScreens::Release()
{
    if (const std::shared_ptr<MCMainMenuScreen> screen = MadeScreen(MCMainPanel::Multiplayer); screen != nullptr)
    {
        screen->ReleaseCount();
    }
}
