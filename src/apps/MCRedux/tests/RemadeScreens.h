#pragma once

#include "MCTest.h"
#include "ScreenInput.h"
#include "TestGame.h"
#include "gui/MCScreenFlow.h"
#include "logistics/MCCampaignMenu.h"
#include "logistics/MCDeploy.h"
#include "logistics/MCLogisticsTabs.h"
#include "logistics/MCMechBay.h"
#include "logistics/MCMenuScreens.h"
#include "logistics/MCPrefsScreen.h"
#include "main/MCLogWarrior.h"
#include "main/MCLogistics.h"
#include "ui/MCRmlDialog.h"
#include "ui/MCRmlKit.h"
#include "ui/MCRmlLayer.h"
#include "ui/MCRmlMenus.h"
#include "ui/MCRmlScreen.h"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/StringUtilities.h>

#include <format>
#include <iostream>

/// <summary>
/// Port-only (SPEC-menus.md): what the game tests share of the remade screens: the screen on top of a layer of the
/// game's menus' RmlUi, its elements and their words, a press of one, a key on one, the dialog's words and its answer,
/// Preferences opened as the main menu opens it, the campaign's screen on a tab, and a force carried into its drop.
/// </summary>
namespace MCRemadeTest
{
    /// <summary>A test frame's length: the game's pace.</summary>
    inline constexpr float FrameSeconds = 1.0f / 15.0f;

    /// <summary>The menus' layer, or the mission's (over the battlefield).</summary>
    enum class MCLayer : uint8_t
    {
        Menus,
        Mission,
    };

    /// <summary>The screen on top of <paramref name="layer"/> as a <typeparamref name="T"/>; null when another shows, or none.</summary>
    template <typename T> std::shared_ptr<T> OnTop(MCLayer layer = MCLayer::Menus)
    {
        const MCOptionalRef<MCRmlMenus> menus = MCRmlMenus::Running();

        if (!menus.has_value())
        {
            return nullptr;
        }

        const MCRmlLayer& shown = layer == MCLayer::Menus ? menus->get().Menus() : menus->get().Mission();
        const MCOptionalRef<MCRmlScreen> top = shown.Top();
        return top.has_value() ? std::dynamic_pointer_cast<T>(top->get().shared_from_this()) : nullptr;
    }

    /// <summary>The element <paramref name="id"/> of <paramref name="screen"/>'s document; null without one.</summary>
    inline Rml::Element* Find(const MCRmlScreen& screen, const std::string& id)
    {
        const MCOptionalRef<Rml::ElementDocument> document = screen.Document();
        return document.has_value() ? document->get().GetElementById(id) : nullptr;
    }

    /// <summary>The words element <paramref name="id"/> shows (its markup decoded); empty without one.</summary>
    inline std::string Words(const MCRmlScreen& screen, const std::string& id)
    {
        const Rml::Element* element = Find(screen, id);
        return element != nullptr ? Rml::StringUtilities::DecodeRml(element->GetInnerRML()) : std::string();
    }

    /// <summary>Whether element <paramref name="id"/> shows (it and every element round it).</summary>
    inline bool Visible(const MCRmlScreen& screen, const std::string& id)
    {
        Rml::Element* element = Find(screen, id);
        return element != nullptr && element->IsVisible(true);
    }

    /// <summary>Element <paramref name="id"/> pressed as a click on it does; false when it isn't shown.</summary>
    inline bool Press(const MCRmlScreen& screen, const std::string& id)
    {
        Rml::Element* element = Find(screen, id);

        if (element == nullptr || !element->IsVisible(true))
        {
            return false;
        }

        element->Click();
        return true;
    }

    /// <summary>The words of switch <paramref name="id"/>'s chosen choice (the look's switch); empty without one.</summary>
    inline std::string ChosenWords(const MCRmlScreen& screen, const std::string& id)
    {
        Rml::Element* control = Find(screen, id);

        if (control == nullptr)
        {
            return {};
        }

        const int choice = MCRmlKit::Choice(*control);
        const Rml::Element* chosen =
            choice >= 0 && choice < control->GetNumChildren() ? control->GetChild(choice) : nullptr;
        return chosen != nullptr ? Rml::StringUtilities::DecodeRml(chosen->GetInnerRML()) : std::string();
    }

    /// <summary>
    /// Choice <paramref name="choice"/> of switch <paramref name="id"/> clicked as a player picks it, then a frame; false
    /// when the switch or that choice isn't there.
    /// </summary>
    inline bool ClickChoice(const MCRmlScreen& screen, const std::string& id, int choice)
    {
        Rml::Element* control = Find(screen, id);

        if (control == nullptr || !control->IsVisible(true) || choice < 0 || choice >= control->GetNumChildren())
        {
            return false;
        }

        control->GetChild(choice)->Click();
        MCTestGame::RunFrame(FrameSeconds);
        return true;
    }

    /// <summary>The words stepper <paramref name="id"/> shows between its arrows (the look's stepper); empty without one.</summary>
    inline std::string StepWords(const MCRmlScreen& screen, const std::string& id)
    {
        Rml::Element* stepper = Find(screen, id);

        if (stepper == nullptr)
        {
            return {};
        }

        Rml::ElementList parts;
        stepper->GetElementsByClassName(parts, "step-value");
        return parts.size() == 1 ? Rml::StringUtilities::DecodeRml(parts.front()->GetInnerRML()) : std::string();
    }

    /// <summary>
    /// Key <paramref name="key"/> pressed <paramref name="times"/> times with the focus on element <paramref name="id"/>
    /// (a switch or stepper takes Left and Right), a frame after each; false when it isn't shown.
    /// </summary>
    inline bool KeyOn(const MCRmlScreen& screen, const std::string& id, SDL_Scancode key, int32_t times = 1)
    {
        Rml::Element* element = Find(screen, id);

        if (element == nullptr || !element->IsVisible(true))
        {
            return false;
        }

        for (int32_t press = 0; press < times; press++)
        {
            element->Focus(true);
            MCScreenInput::RealKey(key);
            MCTestGame::RunFrame(FrameSeconds);
        }

        return true;
    }

    /// <summary>
    /// The remade dialog, which must show, answered with its main button (OK) or, <paramref name="main"/> false, its other
    /// (Cancel), and its fade out run.
    /// </summary>
    inline void AnswerDialog(bool main = true)
    {
        REQUIRE(MCRmlDialogs::Shown());
        main ? MCRmlDialogs::Dialog()->PressMain() : MCRmlDialogs::Dialog()->PressOther();
        // Two seconds at most: its fade out.
        constexpr int32_t MostFrames = 30;

        for (int32_t frame = 0; frame < MostFrames && MCRmlDialogs::Shown(); frame++)
        {
            MCTestGame::RunFrame(FrameSeconds);
        }

        CHECK(!MCRmlDialogs::Shown());
    }

    /// <summary>
    /// The remade dialog, which must show saying <paramref name="text"/> (an old message, in sentence case), closed with its
    /// main button (OK).
    /// </summary>
    inline void CloseDialog(std::string_view text)
    {
        REQUIRE(MCRmlDialogs::Shown());
        CHECK_EQ(MCRmlDialogs::Dialog()->Said().Text, MCRmlDialogs::AsSentence(text));
        AnswerDialog();
    }

    /// <summary>
    /// Preferences opened from the main menu as its PREFERENCES button opens it (through the screens' flow), on
    /// <paramref name="section"/>; null when it doesn't show.
    /// </summary>
    inline std::shared_ptr<MCPrefsScreen> OpenPreferences(MCSettingsModel::MCSection section)
    {
        if (!MCScreenFlow::Open(MCMenuScreens::Preferences()) || !MCTestGame::FinishChanges())
        {
            return nullptr;
        }

        std::shared_ptr<MCPrefsScreen> prefs = OnTop<MCPrefsScreen>();

        if (prefs != nullptr)
        {
            prefs->ShowSection(section);
            MCTestGame::RunFrame(FrameSeconds);
        }

        return prefs;
    }

    /// <summary>
    /// Preferences' <paramref name="button"/> (ACCEPT, CANCEL) pressed and the change back to the screen under it run;
    /// false when the button isn't shown or the change never ends.
    /// </summary>
    inline bool LeavePreferences(const MCPrefsScreen& prefs, const std::string& button)
    {
        return Press(prefs, button) && MCTestGame::FinishChanges();
    }

    /// <summary>
    /// The campaign's remade screen, which must show on the flow's top once the change of screen running ends, on
    /// <paramref name="tab"/>.
    /// </summary>
    inline MCCampaignScreen& CampaignScreen(MCCampaignScreen::MCTab tab)
    {
        REQUIRE(MCTestGame::FinishChanges());
        REQUIRE(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
        REQUIRE(MCCampaignMenu::Screen().has_value());
        REQUIRE(MCCampaignMenu::Shown());
        MCCampaignScreen& screen = MCCampaignMenu::Screen()->get();
        screen.ChooseTab(tab);
        MCTestGame::RunFrame(FrameSeconds);
        return screen;
    }

    /// <summary>
    /// A match's force of <paramref name="mechs"/> 'Mechs, as a player makes it (a match starts with none): each the
    /// store's first, and the store's first MechWarrior, bought at PURCHASING, then at the 'MECH BAY the 'Mech sent
    /// into the force from the INVENTORY (its right button) and given the MechWarrior. They wait in BRIEFING's READY AREA.
    /// </summary>
    inline void FieldMechs(MCCampaignScreen& screen, size_t mechs)
    {
        // A player's frame: the cards and windows fade by it.
        constexpr float FlowFrame = 1.0f / 60.0f;
        MCLogisticsTabs& tabs = screen.Logistics();

        for (size_t bought = 0; bought < mechs; ++bought)
        {
            screen.ChooseTab(MCCampaignScreen::MCTab::Purchasing);

            for (const MCLogisticsTabs::MCKind kind :
                 {MCLogisticsTabs::MCKind::Mechs, MCLogisticsTabs::MCKind::MechWarriors})
            {
                tabs.ChooseKind(kind);
                MCTestGame::RunFrame(FlowFrame);
                REQUIRE(!tabs.StoreGoods().empty());
                tabs.Pick(MCLogisticsTabs::MCPlace::Store, 0);
                tabs.PressDeal();
                REQUIRE(tabs.DealOpen());
                tabs.DealConfirm();
                MCTestGame::RunFrame(FlowFrame);
            }

            screen.ChooseTab(MCCampaignScreen::MCTab::MechBay);
            tabs.ChooseStock(MCLogisticsTabs::MCStock::Mechs);
            MCTestGame::RunFrame(FlowFrame);
            REQUIRE(!tabs.StoredCards().empty());
            tabs.Send(MCLogisticsTabs::MCPlace::Stored, 0);
            MCTestGame::RunFrame(FlowFrame);
            tabs.ChooseStock(MCLogisticsTabs::MCStock::MechWarriors);
            MCTestGame::RunFrame(FlowFrame);
            REQUIRE(!tabs.StockGoods().empty());
            tabs.Send(MCLogisticsTabs::MCPlace::Stock, 0);
            MCTestGame::RunFrame(FlowFrame);
        }

        REQUIRE_EQ(MCDeploy::ReadyUnits().size(), mechs);
    }

    /// <summary>READY AREA's card of <paramref name="part"/>; none when it's in the drop.</summary>
    inline std::optional<size_t> ReadyCardOf(const MCLogPart& part)
    {
        const std::vector<std::shared_ptr<MCLogPart>> ready = MCDeploy::ReadyUnits();
        const auto found = std::ranges::find_if(ready, [&part](const auto& unit) { return unit.get() == &part; });
        return found != ready.end() ? std::optional(static_cast<size_t>(found - ready.begin())) : std::nullopt;
    }

    /// <summary>BRIEFING's left drag of <paramref name="part"/>'s card from READY AREA onto drop slot <paramref name="slot"/>.</summary>
    inline void CarryInto(MCCampaignScreen& screen, const MCLogPart& part, size_t slot)
    {
        const std::optional<size_t> card = ReadyCardOf(part);
        REQUIRE(card.has_value());
        screen.PickUpReady(*card, false);
        REQUIRE(screen.Carried().get() == &part);
        screen.HoldOver(slot);
        screen.PutDown();
        MCTestGame::RunFrame(FrameSeconds);
    }

    /// <summary>
    /// On BRIEFING, READY AREA's units carried into the open drop slots in turn while they fit, the drop's limit raised
    /// for the first that may drop when none fits (a fan campaign's force may outweigh a mission's limit).
    /// </summary>
    /// <returns>How many went in.</returns>
    inline size_t DeployReady(MCCampaignScreen& screen)
    {
        size_t placed = 0;

        for (size_t slot = 0; slot < MCDeploy::Slots; ++slot)
        {
            if (!MCDeploy::Open(slot) || MCDeploy::SlotUnit(slot) != nullptr)
            {
                continue;
            }

            const std::vector<std::shared_ptr<MCLogPart>> ready = MCDeploy::ReadyUnits();
            const auto fits = std::ranges::find_if(
                ready, [](const std::shared_ptr<MCLogPart>& unit)
                { return MCDeploy::CantDrop(*unit) == MCDeploy::MCRefusal::None && MCDeploy::Fits(*unit); });

            if (fits == ready.end())
            {
                const auto droppable =
                    std::ranges::find_if(ready, [](const std::shared_ptr<MCLogPart>& unit)
                                         { return MCDeploy::CantDrop(*unit) == MCDeploy::MCRefusal::None; });

                if (placed > 0 || droppable == ready.end())
                {
                    break;
                }

                MaxDeployTonnage = CurDeployTonnage + static_cast<int32_t>((*droppable)->CurTonnage);
                CarryInto(screen, **droppable, slot);
            }
            else
            {
                CarryInto(screen, **fits, slot);
            }

            placed += MCDeploy::SlotUnit(slot) != nullptr ? 1 : 0;
        }

        return placed;
    }

    /// <summary>
    /// The 'MECH BAY as a player crews a force with nothing in READY AREA (a fan campaign may start its 'Mechs and
    /// MechWarriors as spares, none aboard: Turncoat's three Shadow Cats): the spare 'Mechs into the force while it
    /// takes them, then a spare MechWarrior fit to fight aboard each force 'Mech without one.
    /// </summary>
    /// <returns>How many MechWarriors went aboard.</returns>
    inline size_t CrewForce(MCCampaignScreen& screen)
    {
        const std::shared_ptr<MCLogistics> logistics = GlobalLog();
        screen.ChooseTab(MCCampaignScreen::MCTab::MechBay);
        MCTestGame::RunFrame(FrameSeconds);

        // Copies of the lists: a 'Mech joining leaves the spares, a MechWarrior boarding leaves them too.
        for (const std::shared_ptr<MCLogMech>& mech : std::vector(logistics->MechList->Mechs))
        {
            if (!MCMechBay::JoinForce(*mech))
            {
                break;
            }
        }

        logistics->NumberMechs();

        size_t boarded = 0;

        for (const std::shared_ptr<MCLogMech>& mech : std::vector(logistics->ForceMechList->Mechs))
        {
            if (mech->PilotIndex >= 0 || !MCMechBay::CanBoard(*mech))
            {
                continue;
            }

            const std::vector<std::shared_ptr<MCLogWarrior>>& spares = logistics->WarriorList->Warriors;
            const auto fit = std::ranges::find_if(
                spares, [](const std::shared_ptr<MCLogWarrior>& warrior)
                { return warrior->WarriorStatus != MCLogWarrior::StatusKilled && warrior->Health > 0; });

            if (fit == spares.end())
            {
                break;
            }

            // The 'MECH BAY's boarding (MCLogisticsTabs::BoardPilot): assigned, then aboard.
            const std::shared_ptr<MCLogWarrior> warrior = *fit;
            MCMechBay::Assign(*warrior);
            MCMechBay::Board(*warrior, *mech, mech->SlotIndex);
            logistics->NumberPilots();
            boarded += mech->PilotIndex >= 0 ? 1 : 0;
        }

        MCTestGame::RunFrame(FrameSeconds);
        return boarded;
    }

    /// <summary>
    /// READY AREA's units into the drop (<see cref="DeployReady"/>); with none ready, the force crewed in the 'MECH BAY
    /// first (<see cref="CrewForce"/>), and a line labelled <paramref name="label"/> says so (the campaign walk's,
    /// a fan campaign's HD audit's).
    /// </summary>
    /// <returns>How many went in.</returns>
    inline size_t CrewAndDeploy(const std::string& label)
    {
        if (const size_t deployed = DeployReady(CampaignScreen(MCCampaignScreen::MCTab::Briefing)); deployed > 0)
        {
            return deployed;
        }

        const size_t boarded = CrewForce(CampaignScreen(MCCampaignScreen::MCTab::Briefing));

        if (boarded == 0)
        {
            return 0;
        }

        std::cout << std::format(
            "  {}: nothing in READY AREA, {} MechWarriors put aboard spare 'Mechs in the 'MECH BAY\n", label, boarded);
        return DeployReady(CampaignScreen(MCCampaignScreen::MCTab::Briefing));
    }
}
