#include "stdafx.h"
#include "logistics/MCPauseScreen.h"
#include "gui/MCGuiGlobals.h"
#include "iface/MCTacticalInterface.h"
#include "ui/MCRmlFlow.h"
#include "mission/MCMission.h"
#include "network/MCMultiPlayer.h"
#include "platform/MCInput.h"
#include "ui/MCRmlLayer.h"
#include "ui/MCRmlMenus.h"
#include "ui/MCRmlSystem.h"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/StringUtilities.h>

namespace
{
    using MCSettingsModel::MCQuick;
    using MCSettingsModel::MCSetting;
    using Rml::StringUtilities::EncodeRml;

    constexpr const char* PauseDocument = "pause.rml";

    /// <summary>The document's places (ui/pause.rml).</summary>
    constexpr const char* NameId = "name";
    constexpr const char* QuickId = "quick";
    constexpr const char* ResumeId = "resume";
    constexpr const char* AllId = "all";
    constexpr const char* LeaveId = "leave";

    /// <summary>The window's name and its way out: single player's, then multiplayer's (the battle goes on).</summary>
    constexpr std::string_view PausedName = "Paused";
    constexpr std::string_view MenuName = "Menu";
    constexpr std::string_view AbortWord = "Abort mission";
    constexpr std::string_view LeaveWord = "Leave match";

    /// <summary>LEAVE MATCH's question (1998's "EXIT MULTIPLAYER?" box) and its act.</summary>
    constexpr std::string_view ExitQuestion = "Exit multiplayer?";
    constexpr std::string_view ExitWord = "Exit";

    /// <summary>The result a player who leaves a match gets (1998's: gui/MCGuiInput.cpp's Enter while asked).</summary>
    constexpr uint32_t LeftMatchResult = 3;

    /// <summary>
    /// The mission's pause (the mission's layer owns it): read under its loading bar, or made as it first opened; kept,
    /// hidden between its opens, until the mission ends.
    /// </summary>
    MCGuiHandle<MCPauseScreen> ThePause;

    /// <summary>A pause made on <paramref name="menus"/>' mission layer, hidden, its Back RESUME.</summary>
    MCGuiHandle<MCPauseScreen> MakePause(MCRmlMenus& menus, bool multiplayer)
    {
        return menus.Mission().CreateChild<MCPauseScreen>([](MCPauseScreen& made)
                                                          { made.Back = [&made] { made.Resume(); }; }, multiplayer);
    }

    std::string_view QuickGroup(MCQuick quick)
    {
        switch (quick)
        {
            case MCQuick::View:
                return "View";
            case MCQuick::Sound:
                return "Sound";
            case MCQuick::None:
                break;
        }

        return {};
    }

    void SetWords(Rml::ElementDocument& document, const char* id, std::string_view words)
    {
        if (Rml::Element* element = document.GetElementById(id); element != nullptr)
        {
            element->SetInnerRML(EncodeRml(std::string(words)));
        }
    }
}

MCPauseScreen::MCPauseScreen(bool multiplayer) : MCSettingsScreen(true), _Multiplayer(multiplayer)
{
    SetDocument(PauseDocument);
    Keys = {{"Esc", "Resume"}};
}

void MCPauseScreen::ReadFilesAhead()
{
    if (const MCOptionalRef<MCRmlMenus> menus = MCRmlMenus::Running(); menus.has_value())
    {
        menus->get().Files().ReadAhead(PauseDocument);
        MCPrefsScreen::ReadFilesAhead();
    }
}

void MCPauseScreen::ReadAhead()
{
    const MCOptionalRef<MCRmlMenus> menus = MCRmlMenus::Running();

    if (!menus.has_value())
    {
        return;
    }

    // A pause left from a mission before (one that ended without MissionEnding: a test's) goes first.
    if (const std::shared_ptr<MCPauseScreen> left = ThePause.Lock(); left != nullptr)
    {
        left->Close();
    }

    ThePause = MakePause(menus->get(), MultiPlayer() != nullptr);
    const std::shared_ptr<MCPauseScreen> pause = ThePause.Lock();

    if (pause == nullptr)
    {
        SDL_Log("Menus: the pause %s couldn't be made ahead", PauseDocument);
        return;
    }

    // Under the loading bar: read, styled and laid out at once, its pictures made on the menus' readers meanwhile.
    for (const MCScreenChange::MCPiece& piece : pause->Prepare())
    {
        piece.Run();
    }

    // One that can't be read is made again as the pause opens, which stops the game (OpenOverMission).
    if (!pause->Error().empty())
    {
        SDL_Log("Menus: the pause can't be read ahead: %s", pause->Error().c_str());
        pause->Close();
        ThePause.reset();
        return;
    }

    pause->ReadPreferencesAhead();
}

void MCPauseScreen::ReadPreferencesAhead()
{
    _Prefs = MakePreferences();
    const std::shared_ptr<MCPrefsScreen> prefs = _Prefs.Lock();

    if (prefs == nullptr)
    {
        SDL_Log("Menus: Preferences over the battlefield couldn't be made ahead");
        return;
    }

    for (const MCScreenChange::MCPiece& piece : prefs->Prepare())
    {
        piece.Run();
    }

    // One that can't be read is made again at ALL PREFERENCES, which stops the game (AllPreferences).
    if (!prefs->Error().empty())
    {
        SDL_Log("Menus: Preferences over the battlefield can't be read ahead: %s", prefs->Error().c_str());
        prefs->Close();
        _Prefs.reset();
    }
}

MCGuiHandle<MCPrefsScreen> MCPauseScreen::MakePreferences()
{
    const std::weak_ptr<MCPauseScreen> self = std::static_pointer_cast<MCPauseScreen>(shared_from_this());
    return Layer().CreateChild<MCPrefsScreen>(
        [self](MCPrefsScreen& made)
        {
            // CANCEL and Escape put back what it opened with; ACCEPT keeps it (PREFS.CFG written): the pause again.
            made.Back = [self, &made]
            {
                made.Leave();

                if (const std::shared_ptr<MCPauseScreen> pause = self.lock(); pause != nullptr)
                {
                    pause->PreferencesClosed();
                }
            };

            made.Accepted = [self]
            {
                if (const std::shared_ptr<MCPauseScreen> pause = self.lock(); pause != nullptr)
                {
                    pause->PreferencesClosed();
                }
            };
        },
        MCPrefsScreen::MCPlace::Mission);
}

void MCPauseScreen::OpenOverMission()
{
    if (Shows())
    {
        return;
    }

    const bool multiplayer = MultiPlayer() != nullptr;
    std::shared_ptr<MCPauseScreen> pause = ThePause.Lock();

    // The mission's, read under its loading bar or kept from its last open; made now where there's none (a mission
    // no load started: the tests').
    if (pause == nullptr || pause->_Multiplayer != multiplayer)
    {
        if (pause != nullptr)
        {
            pause->Close();
        }

        ThePause = MakePause(MCRmlFlow::Menus(), multiplayer);
        pause = ThePause.Lock();
    }

    // Port-only (stage 9): no 1998 pause in its place.
    if (pause == nullptr)
    {
        MCRmlFlow::Broken(std::format("the pause {} can't be made", PauseDocument));
    }

    MCSettingsModel::Opened(true);

    if (const std::expected<void, std::string> opened = pause->Open(); !opened)
    {
        MCRmlFlow::Broken(std::format("the pause {} can't open: {}", PauseDocument, opened.error()));
    }

    pause->_Open = true;

    // The pause takes the keys and the mouse: what the battle had held down is let go, or it would act on after.
    MCInput::LetGoOfKeys();

    if (const std::shared_ptr<MCTacticalInterface> tactical = TacticalInterface(); tactical != nullptr)
    {
        tactical->ReleaseScrollKeys();
    }

    // Single player: the mission waits behind it (1998's pause); a match plays on.
    if (!multiplayer)
    {
        GamePaused = true;
        pause->_Paused = true;
    }
}

bool MCPauseScreen::Shows()
{
    const std::shared_ptr<MCPauseScreen> pause = ThePause.Lock();
    return pause != nullptr && pause->_Open;
}

void MCPauseScreen::MissionEnding()
{
    // Its changes kept, and what is open over it closed, as it goes (OnDestroy).
    if (const std::shared_ptr<MCPauseScreen> pause = ThePause.Lock(); pause != nullptr)
    {
        pause->Close();
    }

    ThePause.reset();
}

void MCPauseScreen::OnLoaded(Rml::ElementDocument& document)
{
    SetWords(document, NameId, _Multiplayer ? MenuName : PausedName);
    SetWords(document, LeaveId, _Multiplayer ? LeaveWord : AbortWord);

    std::string rows;
    MCQuick group = MCQuick::None;
    bool first = true;

    for (const MCQuick quick : {MCQuick::View, MCQuick::Sound})
    {
        for (const MCSetting& setting : MCSettingsModel::All())
        {
            if (setting.Quick != quick)
            {
                continue;
            }

            if (quick != group)
            {
                rows +=
                    std::format("<div class=\"group eyebrow{}\">{}</div>", first ? " first" : "", QuickGroup(quick));
                group = quick;
                first = false;
            }

            rows += RowRml(setting, true);
        }
    }

    if (Rml::Element* quick = document.GetElementById(QuickId); quick != nullptr)
    {
        quick->SetInnerRML(rows);
    }

    for (const MCQuick quick : {MCQuick::View, MCQuick::Sound})
    {
        for (const MCSetting& setting : MCSettingsModel::All())
        {
            if (setting.Quick == quick)
            {
                ListenToRow(setting);
            }
        }
    }

    OnClick(ResumeId, [this] { Resume(); });
    OnClick(AllId, [this] { AllPreferences(); });
    OnClick(LeaveId,
            [this]
            {
                if (!_Multiplayer)
                {
                    LeaveMission();
                    return;
                }

                const std::weak_ptr<MCPauseScreen> self = std::static_pointer_cast<MCPauseScreen>(shared_from_this());
                _Question = MCQuestionWindow::Ask(*this, std::string(ExitQuestion), std::string(ExitWord),
                                                  [self]
                                                  {
                                                      if (const std::shared_ptr<MCPauseScreen> pause = self.lock();
                                                          pause != nullptr)
                                                      {
                                                          pause->LeaveMission();
                                                      }
                                                  },
                                                  {});
            });
    Refresh();
}

void MCPauseScreen::OnShow()
{
    // Kept between opens: each show (and its return from Preferences) on the settings as they are now.
    Refresh();
}

void MCPauseScreen::Resume()
{
    // The mission's end in a match can come while Preferences is open over it: its changes aren't kept.
    CloseOver();
    Keep();
    Unpause();
    _Open = false;
    Hide();
}

void MCPauseScreen::Keep()
{
    if (std::exchange(_Changed, false))
    {
        MCSettingsModel::Keep();
    }
}

void MCPauseScreen::Unpause()
{
    if (std::exchange(_Paused, false))
    {
        GamePaused = false;
    }
}

void MCPauseScreen::CloseOver()
{
    // Kept, hidden, for the next ALL PREFERENCES (OnDestroy closes it).
    if (const std::shared_ptr<MCPrefsScreen> prefs = _Prefs.Lock(); prefs != nullptr)
    {
        prefs->Leave();
        prefs->Hide();
    }

    if (const std::shared_ptr<MCQuestionWindow> question = _Question.Lock(); question != nullptr)
    {
        question->Close();
    }
}

void MCPauseScreen::AllPreferences()
{
    std::shared_ptr<MCPrefsScreen> prefs = _Prefs.Lock();

    if (prefs != nullptr && prefs->Shown())
    {
        return;
    }

    // The mission's, read under its loading bar or kept from its last open; made now where there's none (a mission
    // no load started: the tests').
    if (prefs == nullptr)
    {
        _Prefs = MakePreferences();
        prefs = _Prefs.Lock();
    }

    // Port-only (stage 9): no 1998 preferences in its place.
    if (prefs == nullptr)
    {
        MCRmlFlow::Broken("Preferences over the battlefield can't be made");
    }

    prefs->Begin();

    if (const std::expected<void, std::string> opened = prefs->Open(); !opened)
    {
        MCRmlFlow::Broken(std::format("Preferences over the battlefield can't open: {}", opened.error()));
    }

    Hide();
}

void MCPauseScreen::PreferencesClosed()
{
    if (const std::shared_ptr<MCPrefsScreen> prefs = _Prefs.Lock(); prefs != nullptr)
    {
        prefs->Hide();
    }

    Show();
    Refresh();
}

void MCPauseScreen::LeaveMission()
{
    Keep();
    const std::shared_ptr<MCMission> mission = Mission();

    if (mission != nullptr)
    {
        // 1998's Enter while paused (or asked): the mission ends as a loss with no points, its results shown.
        mission->EndScenarioRequested = -1;

        if (_Multiplayer)
        {
            ScenarioResult = LeftMatchResult;
        }
    }

    GamePaused = false;
    Close();
}

void MCPauseScreen::OnDestroy()
{
    // The mission's end takes it down too: the battle isn't left paused; Preferences kept for it goes with it.
    CloseOver();

    if (const std::shared_ptr<MCPrefsScreen> prefs = _Prefs.Lock(); prefs != nullptr)
    {
        prefs->Close();
    }

    _Prefs.reset();
    Keep();
    Unpause();
    _Open = false;
    MCSettingsScreen::OnDestroy();
}
