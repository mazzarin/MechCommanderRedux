#include "stdafx.h"
#include "MCTest.h"
#include "MCFakeUpdaterBackend.h"
#include "MCMenusPictures.h"
#include "MCTestGuest.h"
#include "RemadeScreens.h"
#include "ScreenInput.h"
#include "TestGame.h"
#include "fakes/MCServiceScript.h"
#include "gui/MCGuiGlobals.h"
#include "gui/MCGuiSystem.h"
#include "gui/MCScreenChange.h"
#include "gui/MCScreenFlow.h"
#include "lib/MCFatal.h"
#include "lib/MCFile.h"
#include "logistics/MCCampaignMenu.h"
#include "logistics/MCCampaignsMenu.h"
#include "logistics/MCMainMenuModel.h"
#include "logistics/MCMainMenuScreen.h"
#include "logistics/MCMenuScreens.h"
#include "logistics/MCMissionNames.h"
#include "logistics/MCPrefsScreen.h"
#include "logistics/MCRegistrySettings.h"
#include "logistics/MCSaves.h"
#include "logistics/MCSoloMissions.h"
#include "logistics/MCSavesMenu.h"
#include "logistics/MCUpdateModel.h"
#include "logistics/MCUpdateScreen.h"
#include "main/MCGamePaths.h"
#include "main/MCGameStrings.h"
#include "main/MCLogistics.h"
#include "main/MCSystemConfig.h"
#include "main/MCUpdater.h"
#include "update/MCUpdateWork.h"
#include "mission/MCMission.h"
#include "platform/MCDisplay.h"
#include "platform/MCFileSystem.h"
#include "main/MCFanCampaign.h"
#include "platform/MCInput.h"
#include "platform/MCRegistry.h"
#include "ui/MCRmlChecks.h"
#include "ui/MCRmlDialog.h"
#include "ui/MCRmlFlow.h"
#include "ui/MCRmlMenus.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Element.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>

// Port-only (SPEC-menus.md's stage 7): the main menu remade, its submenu MULTIPLAYER in its panel, and CAMPAIGNS (you,
// 5 Dec) and SOLO MISSIONS (6 Dec), screens of their own, from the keys and the mouse, drawn the same on every machine
// and laid out at every players' window.

namespace
{
    using MCTestGuest::ClickOn;
    using MCTestGuest::OnMainMenu;
    using MCTestGuest::Panel;

    constexpr float FlowFrame = 1.0f / 60.0f;
    constexpr int32_t MostChangeFrames = 600;
    /// <summary>Frames the menus take to lay a new window out and draw it whole.</summary>
    constexpr int32_t SettleFrames = 4;
    /// <summary>The game's names for its own "before the mission" saves (Port Arthur's), as the game writes them.</summary>
    constexpr uint32_t PortArthurBefore = 0x37b;
    constexpr int SaveNameLength = 199;
    /// <summary>The game's string of its build's version (the registry's "Version", a dot after it).</summary>
    constexpr uint32_t BuildVersionString = 0x282;
    constexpr int BuildVersionLength = 99;
    /// <summary>Another build's version, as the registry holds it after an update.</summary>
    constexpr std::string_view OtherBuildVersion = "MCX v0.0 0000.";
    /// <summary>The games service the count is asked of, and how many it says are online.</summary>
    constexpr std::string_view Service = "wss://games.test";
    constexpr std::string_view ServiceVersion = "0.6.0 (812)";
    constexpr std::string_view OnlineAnswer = R"({"online":37})";
    constexpr std::string_view OnlineLine = "37 players online";
    /// <summary>The newer version the fake updater finds.</summary>
    constexpr std::string_view NewVersion = "0.2.2 (480)";

    /// <summary>Frames while a change of screen runs, and two after: the change's last fade drawn.</summary>
    void RunWhileChanging()
    {
        for (int32_t pass = 0; pass < 2; pass++)
        {
            for (int32_t frame = 0; frame < MostChangeFrames && MCScreenChange::Running(); frame++)
            {
                MCTestGame::RunFrame(FlowFrame);
            }

            MCTestGame::RunFrame(FlowFrame);
        }
    }

    void SettleWindow()
    {
        for (int32_t frame = 0; frame < SettleFrames; frame++)
        {
            MCTestGame::RunFrame(FlowFrame);
        }
    }

    /// <summary>
    /// The frames at the recorded windows (MCMenusPictures::CheckWindowFrames), the mouse in the window's corner over no
    /// choice (one under it is drawn in its hover's blue).
    /// </summary>
    void CheckFrames(MCDisplay& display, std::string_view name,
                     const std::array<uint32_t, MCMenusPictures::FrameWindows.size()>& hashes)
    {
        MCScreenInput::RealMove(0, 0);
        MCMenusPictures::CheckWindowFrames(display, name, hashes, SettleWindow);
    }

    /// <summary>A key pressed and let go as the player does it, and the change it starts run out.</summary>
    void Press(SDL_Scancode key)
    {
        MCScreenInput::RealKey(key);
        RunWhileChanging();
    }

    /// <summary>A click on <paramref name="id"/> of <paramref name="panel"/>, and the change it starts run out.</summary>
    void Click(MCMainPanel panel, const char* id)
    {
        ClickOn(panel, id);
        RunWhileChanging();
    }

    /// <summary>Whether the panel shows with nothing over it (on the menus' layer's top).</summary>
    bool OnTop(MCMainPanel panel)
    {
        const std::shared_ptr<MCMainMenuScreen> top = MCRemadeTest::OnTop<MCMainMenuScreen>();
        return top != nullptr && top.get() == &Panel(panel) && !MCScreenChange::Running();
    }

    /// <summary>The flow's stack now.</summary>
    std::vector<MCScreenFlow::MCScreenId> StackNow()
    {
        const std::span<const MCScreenFlow::MCScreenId> stack = MCScreenFlow::Stack();
        return {stack.begin(), stack.end()};
    }

    /// <summary>The element with the keys' focus in the menus' context; none without one.</summary>
    Rml::Element* Focused()
    {
        const MCOptionalRef<MCRmlMenus> menus = MCRmlMenus::Running();
        REQUIRE(menus.has_value());
        return menus->get().Menus().Context().GetFocusElement();
    }

    /// <summary>The id of the element with the keys' focus; empty without one.</summary>
    std::string FocusId()
    {
        const Rml::Element* focus = Focused();
        return focus != nullptr ? focus->GetId() : std::string();
    }

    /// <summary>The words a panel's element shows.</summary>
    std::string Words(MCMainPanel panel, const char* id)
    {
        return MCRemadeTest::Words(Panel(panel), id);
    }

    bool Visible(MCMainPanel panel, const char* id)
    {
        return MCRemadeTest::Visible(Panel(panel), id);
    }

    /// <summary>CAMPAIGNS, made (a screen of its own: logistics/MCCampaignsMenu).</summary>
    MCCampaignsScreen& CampaignsScreen()
    {
        const MCOptionalRef<MCCampaignsScreen> screen = MCCampaignsMenu::Screen();
        REQUIRE(screen.has_value());
        return screen->get();
    }

    /// <summary>Whether CAMPAIGNS shows with nothing over it, the change that showed it over.</summary>
    bool OnCampaigns()
    {
        const std::shared_ptr<MCCampaignsScreen> top = MCRemadeTest::OnTop<MCCampaignsScreen>();
        return top != nullptr && !MCScreenChange::Running();
    }

    /// <summary>A click on CAMPAIGNS' <paramref name="id"/>, and the change it starts run out.</summary>
    void ClickCampaigns(const char* id)
    {
        Rml::Element* element = MCTestGuest::ElementOf(CampaignsScreen(), id);
        REQUIRE(element != nullptr);
        MCTestGuest::RealClickOn(*element);
        RunWhileChanging();
    }

    /// <summary>Whether the remade briefing shows (stage 8's), whole, the change that showed it over.</summary>
    bool OnBriefing()
    {
        const std::shared_ptr<MCLogistics> logistics = GlobalLog();
        return logistics != nullptr && MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing) &&
               MCCampaignMenu::Shown() && MCCampaignMenu::Ready() && !MCScreenChange::Running();
    }

    /// <summary>Waits for the old briefing; when it doesn't come, what shows instead.</summary>
    void RequireBriefing()
    {
        if (MCTestGuest::SettleUntil(OnBriefing))
        {
            return;
        }

        const std::shared_ptr<MCLogistics> logistics = GlobalLog();
        FAIL(std::format("no briefing: logistics state {}, the briefing current {} and showing {}, a remade screen "
                         "showing {}, a change running {}, the mission's state {}, the flow's stack {}",
                         logistics->LogisticsState, MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing),
                         MCCampaignMenu::Shown(), MCRmlFlow::Showing(), MCScreenChange::Running(),
                         std::to_underlying(Mission()->State), MCScreenFlow::StackText()));
    }

    /// <summary>
    /// The briefing's way back to the main menu (1998's MAIN MENU there): between missions, the campaign behind it.
    /// </summary>
    void BackFromBriefing()
    {
        MCMenuScreens::LeaveCampaign();
        RunWhileChanging();
        REQUIRE(OnMainMenu());
    }

    /// <summary>
    /// The original campaign started and saved as its first mission begins, then the main menu as a start of the game
    /// finds it with that save: no campaign loaded (CONTINUE, not RETURN TO GAME).
    /// </summary>
    void SaveFirstMission()
    {
        NewCampaign();
        RunWhileChanging();
        const std::string before = MCFormatPrintf(LoadGameString(PortArthurBefore, SaveNameLength).c_str(), 1, 1);
        REQUIRE_EQ(MCLogistics::SaveCampaign(before), 0);
        BackFromBriefing();
        GlobalLog()->CurrentMission = -1;
        Panel(MCMainPanel::Main).Refresh();
        SettleWindow();
    }

    /// <summary>
    /// Down pressed until <paramref name="id"/> has the focus (the first press after a change or a click only shows the
    /// ring), at most a press a choice.
    /// </summary>
    void FocusOn(const char* id)
    {
        constexpr int32_t MostPresses = 12;

        for (int32_t press = 0; press < MostPresses && FocusId() != id; press++)
        {
            Press(SDL_SCANCODE_DOWN);
        }

        REQUIRE_EQ(FocusId(), id);
    }

    /// <summary>Whether the quit question shows over the main menu, its heading the question.</summary>
    std::shared_ptr<MCRmlScreen> QuitQuestion()
    {
        std::shared_ptr<MCRmlScreen> question = MCRemadeTest::OnTop<MCRmlScreen>();

        if (question == nullptr || MCRemadeTest::Words(*question, "heading") != MCMenuScreens::QuitQuestion)
        {
            return nullptr;
        }

        return question;
    }

    /// <summary>The top and the foot of <paramref name="element"/>'s border, in the window's pixels.</summary>
    float Top(Rml::Element& element)
    {
        return element.GetAbsoluteOffset(Rml::BoxArea::Border).y;
    }

    float Foot(Rml::Element& element)
    {
        return Top(element) + element.GetBox().GetSize(Rml::BoxArea::Border).y;
    }

    /// <summary>
    /// What <see cref="CheckLayout"/> looks at: a main menu panel (its foot above the legal lines' bar), or CAMPAIGNS (a
    /// screen of its own in LOAD GAME's place, checked as LOAD GAME is: its rhythm too).
    /// </summary>
    enum class MCLaidOut : uint8_t
    {
        Panel,
        Screen,
    };

    /// <summary>The panel's state at every players' window: the layout and legibility checks' findings, by window.</summary>
    void CheckLayout(std::string_view what, MCLaidOut laidOut = MCLaidOut::Panel)
    {
        const MCOptionalRef<MCRmlMenus> running = MCRmlMenus::Running();
        REQUIRE(running.has_value());
        MCRmlMenus& menus = running->get();
        int width = 0;
        int height = 0;
        REQUIRE(SDL_GetWindowSizeInPixels(&MCInput::Display()->Window(), &width, &height));

        for (const MCMenusPictures::MCWindowSize& window : MCMenusPictures::PlayersWindows)
        {
            menus.SetWindow(window.Width, window.Height);
            menus.Frame();
            const float unit = MCRmlMenus::MenusUnit(window.Width, window.Height);
            const std::string where = std::format("{} {}x{}: ", what, window.Width, window.Height);
            CHECK_EQ(where + MCRmlChecks::BoxProblems(menus.Menus().Context()), where);
            CHECK_EQ(where + MCRmlChecks::Illegible(menus.Menus().Context(), unit), where);

            if (laidOut == MCLaidOut::Screen)
            {
                CHECK_EQ(where + MCRmlChecks::RhythmProblems(menus.Menus().Context(), unit), where);
                continue;
            }

            // The panel's foot above the legal lines' bar, as the frames draw it.
            const MCTest::Scope scope{where};
            const std::shared_ptr<MCMainMenuScreen> shown = MCRemadeTest::OnTop<MCMainMenuScreen>();
            REQUIRE(shown != nullptr);
            Rml::Element* panel = MCTestGuest::ElementOf(*shown, "menu");
            Rml::Element* legal = MCTestGuest::ElementOf(*shown, "legal");
            REQUIRE(panel != nullptr);
            REQUIRE(legal != nullptr);
            const float panelFoot = Foot(*panel);
            const float legalTop = Top(*legal);
            CHECK_EQ(where + (panelFoot > legalTop
                                  ? std::format("the panel's foot at {} under the legal lines' top at {}", panelFoot,
                                                legalTop)
                                  : std::string()),
                     where);
        }

        // The window's own size again, laid out, for the clicks after.
        menus.SetWindow(width, height);
        SettleWindow();
    }

    /// <summary>
    /// The single missions a player's report listed besides the three shipped (28 Nov): copies of a shipped .sol under
    /// these names, which no campaign file is named for, so they can't be read.
    /// </summary>
    constexpr std::string_view ShippedSolo = "ACEHUNT";
    constexpr std::string_view SoloExtension = ".sol";
    constexpr std::array<std::string_view, 8> CopiedSolos = {"ASD",   "C1_01", "C1_02", "C1_03",
                                                             "C1_04", "C1_05", "C1_06", "C1_07"};
    /// <summary>
    /// One more copy, whose campaign file (put in memory, with the blocks the load reads) names a mission the install
    /// doesn't have.
    /// </summary>
    constexpr std::string_view LostSolo = "LOST";
    constexpr std::string_view LostCampaign = "FITini\n[Movies]\nul numMovies = 0\n[Scenarios]\nul numScenarios = 1\n"
                                              "ul LastScenario = 0\nst Scenario0 = \"nomission\"\nFITend\n";
    /// <summary>The master file of a single mission (MCLogistics' MissionName for a .sol: "campaign" and its name).</summary>
    constexpr std::string_view SoloMasterPrefix = "campaign";
    /// <summary>
    /// More copies, so YOUR MISSIONS' list (the copies, LOST and these) is longer than its room at every window; how many
    /// it lists then. The shipped THEGUNS (Destroy Garrison) is MechCommander Gold's last.
    /// </summary>
    constexpr size_t PaddingSolos = 11;
    constexpr std::string_view PaddingFormat = "PAD{:02}";
    constexpr size_t LongSoloList = 20;
    constexpr std::string_view LastSolo = "THEGUNS";
    constexpr size_t GoldSolos = 3;
    /// <summary>Xenocide &amp; Bengal Lancers' solo missions, as the release's content list counts them.</summary>
    constexpr uint64_t XenocideSolos = 159;
    /// <summary>X-Ray &amp; DSC Raid's.</summary>
    constexpr uint64_t XraySolos = 26;
    /// <summary>The windows SOLO MISSIONS' long list is walked from the keys at: 4:3, 16:9 and 21:9 (3440x1440's).</summary>
    constexpr std::array<MCMenusPictures::MCWindowSize, 3> KeyWindows = {{{640, 480}, {1280, 720}, {1280, 536}}};
    /// <summary>How far a row may lie past its list's room and still show whole (RmlUi's layout is floats).</summary>
    constexpr float ViewSlack = 0.5f;

    /// <summary>The files the test put (MCFileSystem::PutImage) taken away, however the test ends.</summary>
    class PutFiles
    {
    public:
        PutFiles() = default;
        PutFiles(const PutFiles&) = delete;
        PutFiles& operator=(const PutFiles&) = delete;

        ~PutFiles() { MCFileSystem::ClearPutImages(); }
    };

    /// <summary><paramref name="text"/> put in memory as the game file <paramref name="gamePath"/> (MCFileSystem::PutImage).</summary>
    void PutText(const std::string& gamePath, std::string text)
    {
        MCFileSystem::PutImage(gamePath, [text = std::move(text)]
                               { return std::optional(std::vector<uint8_t>(text.begin(), text.end())); });
    }

    /// <summary>The mission file <paramref name="name"/> (data\missions\, its <c>.fit</c> or as named).</summary>
    std::string MissionFile(std::string_view name, std::string_view extension = ".fit")
    {
        return GamePath(MissionPath, name, extension);
    }

    /// <summary>The campaign file of the single mission <paramref name="solo"/> (MCLogistics' MissionName for it).</summary>
    std::string SoloCampaignFile(std::string_view solo)
    {
        return MissionFile(std::format("{}{}", SoloMasterPrefix, solo));
    }

    /// <summary>A copy of the shipped <see cref="ShippedSolo"/> as the single mission <paramref name="name"/>.</summary>
    void CopySolo(std::string_view name)
    {
        REQUIRE(MCFileSystem::CopyFile(GamePath(SavePath, ShippedSolo, SoloExtension),
                                       GamePath(SavePath, name, SoloExtension)));
    }

    /// <summary>
    /// The pinned save folder's single missions (<see cref="MCTestGame::PinnedSaves"/>: the three shipped) made twelve,
    /// as a player's: <see cref="CopiedSolos"/>, and <see cref="LostSolo"/> with its campaign file.
    /// </summary>
    void AddSolos()
    {
        for (const std::string_view name : CopiedSolos)
        {
            CopySolo(name);
        }

        CopySolo(LostSolo);
        PutText(SoloCampaignFile(LostSolo), std::string(LostCampaign));

        for (size_t pad = 1; pad <= PaddingSolos; ++pad)
        {
            CopySolo(std::format(PaddingFormat, pad));
        }
    }

    /// <summary>The row of SOLO MISSIONS' source shown named <paramref name="mission"/>.</summary>
    int SoloRowOf(std::string_view mission)
    {
        const std::vector<MCSoloScreen::MCRow>& rows = MCTestGuest::SoloScreen().Rows();
        const auto found = std::ranges::find(rows, mission, &MCSoloScreen::MCRow::Mission);
        REQUIRE(found != rows.end());
        return static_cast<int>(found - rows.begin());
    }

    /// <summary>
    /// Copies of the shipped <see cref="ShippedSolo"/> whose reads stop each at a step (MCSaves::MCSoloFault), the files
    /// each is given in memory; and, as its row and PLAY say why it can't start, that sentence.
    /// </summary>
    constexpr std::string_view BrokenSolo = "BROKEN";
    constexpr std::string_view NoCampaignSolo = "NOCAMP";
    constexpr std::string_view PastSolo = "PAST";
    constexpr std::string_view NoBriefingFileSolo = "NOBRIEF";
    constexpr std::string_view NoBriefingSolo = "NOTEXT";
    /// <summary>One whose briefing has no title in 1998's layout, and its first heading: it plays, named by it.</summary>
    constexpr std::string_view NoTitleSolo = "NOTITLE";
    constexpr std::string_view NoTitleHeading = "AMBUSH AT DAWN";
    constexpr std::string_view NoTitleLine = "Buy 245 tons with 325,000 RP";
    constexpr std::array<std::pair<std::string_view, std::string_view>, 5> RefusedSolos = {{
        {BrokenSolo, "Its file BROKEN.sol can't be read."},
        {NoBriefingFileSolo, "Its mission file nobrief.fit names no briefing."},
        {NoCampaignSolo, "Its campaign file campaignNOCAMP.fit is missing."},
        {NoBriefingSolo, "Its briefing notext.txt is missing."},
        {PastSolo, "Its mission isn't in campaignPAST.fit."},
    }};
    /// <summary>The rows then: the three shipped, the five refused and the one with no title.</summary>
    constexpr size_t FaultySoloList = 9;
    /// <summary>The shipped mission's files the one with no title copies, and what it names in them.</summary>
    constexpr std::string_view ShippedScenario = "AceHunt";
    constexpr std::string_view ShippedBriefing = "xsbrf0401.TXT";
    constexpr std::string_view NoTitleScenario = "notitle";
    constexpr std::string_view NoTitleBriefing = "notitle.txt";
    /// <summary>A player's briefing: 1998's head, its title centred without stars.</summary>
    constexpr std::string_view NoTitleText = "%fm%fc1%c****CLASSIFIED****%n\r\n"
                                             "%fs%fc4%cFEDCOM:NIGHTFALL/01PRDN01%n\r\n"
                                             "%fc5%c----------%n\r\n"
                                             "%fc6%cAMBUSH AT DAWN%n\r\n"
                                             "%fc21-Destroy Ace Madcat%n%n\r\n"
                                             "%fc5%c----------%n\r\n"
                                             "%fc4The aces wait in the hills.%n%n\r\n"
                                             "%fc6<<<<END DISPATCH\r\n";

    /// <summary>
    /// A campaign file of one scenario, <paramref name="scenario"/>, or of none, with the blocks the load reads (its
    /// movies none: MCMission::ReadMissionLists).
    /// </summary>
    std::string CampaignOf(std::optional<std::string_view> scenario)
    {
        constexpr std::string_view Head = "FITini\n[Movies]\nul numMovies = 0\n[Scenarios]\n";
        return scenario.has_value()
                   ? std::format("{}ul numScenarios = 1\nul LastScenario = 0\nst Scenario0 = \"{}\"\nFITend\n", Head,
                                 *scenario)
                   : std::format("{}ul numScenarios = 0\nul LastScenario = 0\nFITend\n", Head);
    }

    /// <summary>The game file <paramref name="gamePath"/>'s text as the game reads it (loose, or its FastFile's).</summary>
    std::string GameText(const std::string& gamePath)
    {
        MCFile file;
        REQUIRE_EQ(file.Open(gamePath), 0);
        std::string text(file.FileSize(), '\0');
        REQUIRE_EQ(file.Read(std::span(reinterpret_cast<uint8_t*>(text.data()), text.size())),
                   static_cast<int32_t>(text.size()));
        return text;
    }

    /// <summary><paramref name="text"/> with its one <paramref name="from"/> made <paramref name="to"/>.</summary>
    std::string Swapped(std::string text, std::string_view from, std::string_view to)
    {
        const size_t at = text.find(from);
        REQUIRE(at != std::string::npos);
        return text.replace(at, from.size(), to);
    }

    /// <summary>The pinned save folder's single missions made nine: <see cref="RefusedSolos"/> and the one with no title.</summary>
    void AddFaultySolos()
    {
        std::ofstream(MCFileSystem::ResolveWrite(GamePath(SavePath, BrokenSolo, SoloExtension))) << "not a save";

        for (const std::string_view name : {NoCampaignSolo, PastSolo, NoBriefingFileSolo, NoBriefingSolo, NoTitleSolo})
        {
            CopySolo(name);
        }

        PutText(SoloCampaignFile(PastSolo), CampaignOf(std::nullopt));
        PutText(SoloCampaignFile(NoBriefingFileSolo), CampaignOf("nobrief"));
        PutText(MissionFile("nobrief"), "FITini\n[Campaign]\nl MaxTonnage = 245\nFITend\n");
        PutText(SoloCampaignFile(NoBriefingSolo), CampaignOf("notext"));
        PutText(MissionFile("notext"),
                "FITini\n[Campaign]\nst BriefingFile = \"notext.txt\"\nl MaxTonnage = 245\nFITend\n");
        // The one with no title the shipped mission under another name, as a player's copy is, its briefing a player's.
        PutText(SoloCampaignFile(NoTitleSolo),
                Swapped(GameText(SoloCampaignFile(ShippedScenario)), std::format("\"{}\"", ShippedScenario),
                        std::format("\"{}\"", NoTitleScenario)));
        PutText(MissionFile(NoTitleScenario),
                Swapped(GameText(MissionFile(ShippedScenario)), ShippedBriefing, NoTitleBriefing));
        PutText(MissionFile(NoTitleBriefing, ""), std::string(NoTitleText));
    }

    /// <summary>
    /// A copy of the shipped single mission whose briefing has neither a title in 1998's layout nor a centred heading:
    /// it plays, named by its file's name.
    /// </summary>
    constexpr std::string_view UnheadedSolo = "UNHEADED";
    constexpr std::string_view UnheadedScenario = "unheaded";
    constexpr std::string_view UnheadedBriefing = "unheaded.txt";
    constexpr std::string_view UnheadedText = "%fm%fc1%c****CLASSIFIED****%n\r\n"
                                              "%fs%fc4%cFEDCOM:NIGHTFALL/01PRDN01%n\r\n"
                                              "%fc5%c----------%n\r\n"
                                              "%fc21-Destroy Ace Madcat%n%n\r\n"
                                              "%fc5%c----------%n\r\n"
                                              "%fc4The aces wait in the hills.%n%n\r\n"
                                              "%fc6<<<<END DISPATCH\r\n";

    /// <summary>The pinned save folder's single missions and <see cref="UnheadedSolo"/>, its files in memory.</summary>
    void AddUnheadedSolo()
    {
        CopySolo(UnheadedSolo);
        PutText(SoloCampaignFile(UnheadedSolo),
                Swapped(GameText(SoloCampaignFile(ShippedScenario)), std::format("\"{}\"", ShippedScenario),
                        std::format("\"{}\"", UnheadedScenario)));
        PutText(MissionFile(UnheadedScenario),
                Swapped(GameText(MissionFile(ShippedScenario)), ShippedBriefing, UnheadedBriefing));
        PutText(MissionFile(UnheadedBriefing, ""), std::string(UnheadedText));
    }

    /// <summary>Whether <paramref name="row"/> shows whole in its list's room (the list scrolled to it).</summary>
    bool InView(Rml::Element& row)
    {
        Rml::Element* list = row.GetParentNode();
        REQUIRE(list != nullptr);
        const float roomTop = Top(*list) + list->GetClientTop();
        return Top(row) >= roomTop - ViewSlack && Foot(row) <= roomTop + list->GetClientHeight() + ViewSlack;
    }

    /// <summary>
    /// SOLO MISSIONS' long list at the window now: longer than its room, the rail beside it, BACK and PLAY whole in the
    /// panel under it; then Down from the first row to the last and Up back, each row picked, with the focus, in view.
    /// </summary>
    void CheckLongSoloList()
    {
        const MCSoloScreen& solo = MCTestGuest::SoloScreen();
        Rml::Element* list = MCTestGuest::ElementOf(solo, "list");
        Rml::Element* panel = MCTestGuest::ElementOf(solo, "solo");
        Rml::Element* back = MCTestGuest::ElementOf(solo, "back");
        Rml::Element* play = MCTestGuest::ElementOf(solo, "main");
        REQUIRE(list != nullptr);
        REQUIRE(panel != nullptr);
        REQUIRE(back != nullptr);
        REQUIRE(play != nullptr);
        CHECK(list->GetScrollHeight() > list->GetClientHeight() + ViewSlack);
        // The rail takes its room at the list's right.
        CHECK(list->GetClientWidth() < list->GetBox().GetSize(Rml::BoxArea::Padding).x);
        CHECK(Foot(*list) <= Top(*back) + ViewSlack);

        for (Rml::Element* button : {back, play})
        {
            const MCTest::Scope scope{button->GetId()};
            CHECK(Top(*button) >= Top(*panel));
            CHECK(Foot(*button) <= Foot(*panel));
        }

        const std::vector<Rml::Element*> rows = MCTestGuest::RowsOf(solo, "list");
        REQUIRE_EQ(rows.size(), LongSoloList);
        REQUIRE_EQ(solo.Picked(), 0);
        rows.front()->Focus(true);
        SettleWindow();
        CHECK(InView(*rows.front()));
        const auto reached = [&solo, &rows](size_t row)
        {
            const MCTest::Scope scope{std::format("row {}", row)};
            CHECK_EQ(solo.Picked(), static_cast<int>(row));
            CHECK(Focused() == rows[row]);
            CHECK(InView(*rows[row]));
        };

        for (size_t row = 1; row < rows.size(); ++row)
        {
            Press(SDL_SCANCODE_DOWN);
            reached(row);
        }

        for (size_t row = rows.size() - 1; row-- > 0;)
        {
            Press(SDL_SCANCODE_UP);
            reached(row);
        }
    }
}

/// <summary>
/// The main menu, its submenus and MULTIPLAYER's two states over the painting on the software renderer, the whole
/// window at 640x480, 1280x720 and 1280x1024, the hashes recorded (the Mac's and Windows' alike with the game's data):
/// the menu with no save, with one (CONTINUE named), between missions (RETURN TO GAME leading, SAVE GAME after LOAD
/// GAME), CAMPAIGNS on a started campaign and on one not started, SOLO MISSIONS, MULTIPLAYER (INTERNET with the count
/// online, LAN), MULTIPLAYER with no network, and QUIT's question. With <c>--shots</c> each is saved.
/// </summary>
TEST_CASE_ISOLATED("game: the main menu and its submenus draw the same on every machine")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCTestGame::KeepPrefs keptPrefs;
    MCTestUpdater::MCFakeUpdater updater;
    MCServiceScript::ListScript list;
    std::string asked;
    const MCServiceScript::SetupScope service(MCServiceScript::ListOpener(list),
                                              MCServiceScript::Answering(std::string(OnlineAnswer), asked), Service,
                                              ServiceVersion);
    GRenderer = static_cast<int>(MCRendererKind::Software);
    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    const std::shared_ptr<MCDisplay> display = MCInput::Display();
    REQUIRE(display != nullptr);
    REQUIRE(display->RendererKind() == MCRendererKind::Software);
    RunWhileChanging();
    MCUpdater::Found(std::string(NewVersion), "Night missions.");
    SettleWindow();
    REQUIRE(OnMainMenu());

    // No save: no CONTINUE; the version line and UPDATE at the foot.
    CHECK(!Visible(MCMainPanel::Main, "continue"));
    CHECK(!Visible(MCMainPanel::Main, "return"));
    CHECK(!Visible(MCMainPanel::Main, "save"));
    CHECK(Visible(MCMainPanel::Main, "solo"));
    CHECK_EQ(Words(MCMainPanel::Main, "version"),
             std::format("Redux HD {}", ReleaseOf(MCTestUpdater::FakeRunningVersion)));
    CHECK_EQ(Words(MCMainPanel::Main, "update"), std::format("Update to {}", ReleaseOf(NewVersion)));
    CheckFrames(*display, "main_menu", {0xa8be44f7, 0x72f137f8, 0x9ce404c6});

    // A save: CONTINUE, naming where it opens.
    SaveFirstMission();
    CHECK_EQ(Panel(MCMainPanel::Main).ContinueLine(), "Original campaign · Operation 1, Mission 1");
    CHECK(Visible(MCMainPanel::Main, "continue"));
    CheckFrames(*display, "main_menu_continue", {0x2bb9e009, 0x2d084ea4, 0x51f925f7});

    // Between missions (from the briefing): RETURN TO GAME leads, naming the mission; SAVE GAME after LOAD GAME.
    NewCampaign();
    RunWhileChanging();
    BackFromBriefing();
    CHECK_EQ(Words(MCMainPanel::Main, "return-line"), "Original campaign · Operation 1, Mission 1");
    CHECK(Visible(MCMainPanel::Main, "return"));
    CHECK(Visible(MCMainPanel::Main, "save"));
    CHECK(!Visible(MCMainPanel::Main, "continue"));
    CheckFrames(*display, "main_menu_between", {0x7d1c0330, 0xf876484f, 0x0daf09a4});
    GlobalLog()->CurrentMission = -1;
    Panel(MCMainPanel::Main).Refresh();
    SettleWindow();

    // CAMPAIGNS, a screen of its own: MechCommander Gold's two, the original (its save) picked, its page the briefing map
    // of the mission its CONTINUE plays, LOAD and NEW CAMPAIGN before it; the expansion, not started, NEW CAMPAIGN alone,
    // its first mission's map.
    Click(MCMainPanel::Main, "campaigns");
    REQUIRE(OnCampaigns());
    MCCampaignsScreen& screen = CampaignsScreen();
    const std::vector<MCCampaignsScreen::MCRow>& campaigns = screen.Rows();
    REQUIRE_EQ(campaigns.size(), size_t{2});
    CHECK_EQ(campaigns[0].Group, "MechCommander Gold");
    CHECK(campaigns[0].Heads);
    CHECK_EQ(campaigns[0].Name, "MechCommander");
    CHECK_EQ(campaigns[0].Credit, "FASA Interactive · ");
    CHECK_EQ(campaigns[0].Line, "30 missions · Operation 1, Mission 1");
    CHECK(!campaigns[1].Heads);
    CHECK_EQ(campaigns[1].Name, "Desperate Measures");
    CHECK_EQ(campaigns[1].Credit, "FASA Interactive · ");
    CHECK_EQ(campaigns[1].Line, "12 missions · Not started");
    CHECK_EQ(MCRemadeTest::Words(screen, "count"), "2 campaigns");
    CHECK_EQ(screen.Picked(), 0);
    CHECK_EQ(MCRemadeTest::Words(screen, "page-name"), "MechCommander");
    CHECK_EQ(MCRemadeTest::Words(screen, "main"), "Continue");
    CHECK(MCRemadeTest::Visible(screen, "load-saves"));
    CHECK(MCRemadeTest::Visible(screen, "new"));
    CHECK_EQ(screen.PictureSource(), "map:mis0101");
    CheckFrames(*display, "campaigns", {0x4be70b83, 0xe2dc188c, 0x2c11b5a0});
    screen.Pick(1);
    SettleWindow();
    CHECK_EQ(MCRemadeTest::Words(screen, "page-name"), "Desperate Measures");
    CHECK_EQ(MCRemadeTest::Words(screen, "main"), "New campaign");
    CHECK(!MCRemadeTest::Visible(screen, "load-saves"));
    CHECK(!MCRemadeTest::Visible(screen, "new"));
    CHECK_EQ(screen.PictureSource(), "map:MCX0101");
    CheckFrames(*display, "campaigns_new", {0x91227747, 0x397bdeb3, 0x3e49403c});

    // Port-only (SPEC-campaigns.md): a fan campaign's package as the updater has it, after the release's two: not got (its
    // size and GET), downloading (its sentence and meter, STOP plain, as UPDATE's), failed for want of space (RETRY).
    MCUpdater::MCCampaignPackage xenocide{.Id = "xenocide-bengal",
                                          .Version = "1.0",
                                          .Name = "Xenocide 1.0",
                                          .Campaigns = {{.Slot = "original",
                                                         .Name = "Xenocide",
                                                         .Missions = 19,
                                                         .Credit = "Shadowcat, remade by RizZen and magicX"},
                                                        {.Slot = "expansion",
                                                         .Name = "Bengal Lancers",
                                                         .Missions = 12,
                                                         .Credit = "Akula, remade by RizZen and magicX"}},
                                          .Solos = XenocideSolos,
                                          .Bytes = 127'900'000};
    const MCUpdater::MCCampaignPackage offered = xenocide;
    MCMainMenuModel::SetPackagesForTests(std::vector{xenocide});
    screen.SetUp(false);
    screen.Pick(2);
    SettleWindow();
    CHECK_EQ(MCRemadeTest::Words(screen, "count"), "4 campaigns");
    CHECK_EQ(MCRemadeTest::Words(screen, "page-name"), "Xenocide");
    CHECK_EQ(MCRemadeTest::Words(screen, "main"), "Get");
    CHECK(!MCRemadeTest::Visible(screen, "remove"));
    CheckFrames(*display, "campaigns_get", {0xb4a3f554, 0x335f8754, 0x930e5751});
    xenocide.Chosen = true;
    xenocide.Stage = MCUpdater::MCStage::Downloading;
    xenocide.Received = 52'000'000;
    xenocide.Expected = 127'900'000;
    MCMainMenuModel::SetPackagesForTests(std::vector{xenocide});
    screen.SetUp(false);
    SettleWindow();
    CHECK_EQ(MCRemadeTest::Words(screen, "main"), "Stop");
    CHECK_EQ(MCRemadeTest::Words(screen, "page-say"), "Downloading: 52.0 of 127.9 MB.");
    CheckFrames(*display, "campaigns_downloading", {0xcea13b61, 0x89d6594e, 0xf71d7a12});
    xenocide.Stage = MCUpdater::MCStage::Failed;
    xenocide.Failure = MCUpdateWork::MCFailureKind::DiskFull;
    xenocide.NeededBytes = 127'900'000;
    xenocide.FreeBytes = 40'000'000;
    MCMainMenuModel::SetPackagesForTests(std::vector{xenocide});
    screen.SetUp(false);
    SettleWindow();
    CHECK_EQ(MCRemadeTest::Words(screen, "main"), "Retry");
    CHECK_EQ(MCRemadeTest::Words(screen, "page-say"), "Not enough space: 127.9 MB needed, 40.0 MB free.");
    CheckFrames(*display, "campaigns_no_space", {0xe4b12cc2, 0x39cd0fb7, 0xd48a125b});
    // Chosen, its download not begun behind an update's: waiting, no action.
    xenocide.Stage = MCUpdater::MCStage::None;
    xenocide.Failure = MCUpdateWork::MCFailureKind::Other;
    xenocide.Hold = MCUpdater::MCHdHold::UpdateDownloading;
    MCMainMenuModel::SetPackagesForTests(std::vector{xenocide});
    screen.SetUp(false);
    SettleWindow();
    CHECK(!MCRemadeTest::Visible(screen, "main"));
    CHECK_EQ(MCRemadeTest::Words(screen, "page-say"), "Waiting for the update to download.");
    CheckFrames(*display, "campaigns_waiting", {0xf375a599, 0xf0c5352c, 0xa192adec});
    MCMainMenuModel::SetPackagesForTests(std::nullopt);
    screen.SetUp(false);
    SettleWindow();
    // BACK: the main menu again.
    ClickCampaigns("back");
    REQUIRE(OnMainMenu());

    // SOLO MISSIONS, a screen of its own (you, 6 Dec): MechCommander Gold's three alone (no stepper), by their
    // briefings' names, their tons and RP; the first picked, its page (its map) and PLAY.
    Click(MCMainPanel::Main, "solo");
    REQUIRE(MCTestGuest::OnSolo());
    MCSoloScreen& soloScreen = MCTestGuest::SoloScreen();
    CHECK_EQ(soloScreen.Choices().size(), size_t{1});
    const std::vector<MCSoloScreen::MCRow>& solos = soloScreen.Rows();
    REQUIRE_EQ(solos.size(), GoldSolos);
    CHECK_EQ(solos[0].Mission, "Destroy All Aces");
    CHECK_EQ(solos[0].Tons, "245");
    CHECK_EQ(solos[0].Points, "325,000");
    CHECK_EQ(solos[1].Mission, "Port Arthur Redux");
    CHECK_EQ(solos[1].Tons, "990");
    CHECK_EQ(solos[1].Points, "425,000");
    CHECK_EQ(solos[2].Mission, "Destroy Garrison");
    CHECK_EQ(solos[2].Tons, "200");
    CHECK_EQ(solos[2].Points, "185,000");
    CHECK_EQ(soloScreen.Picked(), 0);
    CHECK_EQ(soloScreen.MainWord(), "Play");
    CHECK(!soloScreen.MainOff());
    CheckFrames(*display, "solo_missions", {0xbb701706, 0x817ed7e3, 0x61ed6a07});

    // Port-only (SPEC-campaigns.md): the package as the updater offers it, after Gold's on the stepper: not got (its
    // MISSIONS, the release's count, SIZE and what comes with it; GET), downloading (its sentence and meter, STOP
    // plain), chosen and waiting behind an update's (no action).
    MCUpdater::MCCampaignPackage solosPackage = offered;
    MCMainMenuModel::SetPackagesForTests(std::vector{solosPackage});
    soloScreen.SetUp(false);
    REQUIRE_EQ(soloScreen.Choices().size(), size_t{2});
    soloScreen.Choose(1);
    SettleWindow();
    CHECK(soloScreen.Rows().empty());
    CHECK_EQ(MCRemadeTest::Words(soloScreen, "page-name"), soloScreen.Choices()[1].Name);
    CHECK_EQ(soloScreen.Choices()[1].Solos, std::optional<uint64_t>{XenocideSolos});
    CHECK_EQ(soloScreen.MainWord(), "Get");
    CheckFrames(*display, "solo_missions_get", {0x8d895d4b, 0xc16f7473, 0x424f363a});
    solosPackage.Chosen = true;
    solosPackage.Stage = MCUpdater::MCStage::Downloading;
    solosPackage.Received = 52'000'000;
    solosPackage.Expected = 127'900'000;
    MCMainMenuModel::SetPackagesForTests(std::vector{solosPackage});
    soloScreen.SetUp(false);
    SettleWindow();
    CHECK_EQ(soloScreen.Chosen(), 1);
    CHECK_EQ(soloScreen.MainWord(), "Stop");
    CHECK_EQ(soloScreen.PageSay(), "Downloading: 52.0 of 127.9 MB.");
    CheckFrames(*display, "solo_missions_downloading", {0xc299be78, 0x517c4dbc, 0x546bf625});
    solosPackage.Stage = MCUpdater::MCStage::None;
    solosPackage.Hold = MCUpdater::MCHdHold::UpdateDownloading;
    MCMainMenuModel::SetPackagesForTests(std::vector{solosPackage});
    soloScreen.SetUp(false);
    SettleWindow();
    CHECK(soloScreen.MainWord().empty());
    CHECK_EQ(soloScreen.PageSay(), "Waiting for the update to download.");
    CheckFrames(*display, "solo_missions_waiting", {0xa7375fef, 0x5ea2aa9a, 0x2df5caed});
    CHECK_EQ(soloScreen.StepLine(), "Waiting to download");
    CHECK_EQ(MCRemadeTest::Words(soloScreen, "empty"), "Waiting to download.");
    MCMainMenuModel::SetPackagesForTests(std::nullopt);
    soloScreen.SetUp(true);
    Press(SDL_SCANCODE_ESCAPE);
    REQUIRE(OnMainMenu());

    // MULTIPLAYER: INTERNET, the count online under it once the service answers, and LAN.
    Click(MCMainPanel::Main, "multiplayer");
    REQUIRE(MCTestGuest::SettleUntil(
        [] { return MCTestGuest::OnAccess() && Panel(MCMainPanel::Multiplayer).OnlineLine() == OnlineLine; }));
    CHECK(Visible(MCMainPanel::Multiplayer, "internet"));
    CHECK(Visible(MCMainPanel::Multiplayer, "lan"));
    CHECK(!Visible(MCMainPanel::Multiplayer, "retry"));
    CheckFrames(*display, "main_menu_multiplayer", {0x3cc068b7, 0x3718bfb2, 0x3a8826ef});

    // No network: it says so where INTERNET and LAN would be, RETRY under it.
    MCMainMenuModel::SetNetworkForTests(false);
    Click(MCMainPanel::Multiplayer, "back");
    Click(MCMainPanel::Main, "multiplayer");
    REQUIRE(OnTop(MCMainPanel::Multiplayer));
    CHECK(Panel(MCMainPanel::Multiplayer).Offline());
    CHECK(!Visible(MCMainPanel::Multiplayer, "internet"));
    CHECK(!Visible(MCMainPanel::Multiplayer, "lan"));
    CHECK(Visible(MCMainPanel::Multiplayer, "retry"));
    CheckFrames(*display, "main_menu_offline", {0x03e7901b, 0x9c330e6d, 0x779b1dde});
    MCMainMenuModel::SetNetworkForTests(std::nullopt);
    Click(MCMainPanel::Multiplayer, "back");
    REQUIRE(OnMainMenu());

    // QUIT's question over the main menu.
    Click(MCMainPanel::Main, "quit");
    REQUIRE(QuitQuestion() != nullptr);
    CheckFrames(*display, "main_menu_quit", {0xe8088a49, 0xa8976d9f, 0xbe77741c});
    Press(SDL_SCANCODE_ESCAPE);
    CHECK(QuitQuestion() == nullptr);
    CHECK(OnMainMenu());
}

/// <summary>
/// The main menu and its submenus at every window the players' reports name, with the longest lines they show (a
/// campaign's save, between missions with RETURN TO GAME and SAVE GAME, an update waiting): every element inside the
/// window, no two siblings overlapping, no text spilling or cut (MCRmlChecks::BoxProblems); every text at least 8
/// units high, at its contrast (MCRmlChecks::Illegible).
/// </summary>
/// <summary>
/// Tool (Redux HD's fan campaigns, SPEC-campaigns.md): <c>--campaigns-shots yes</c>, with <c>--shots &lt;folder&gt;</c> and
/// <c>--game</c> an install with packages: CAMPAIGNS with each campaign picked in turn, the packages in the game folder as
/// the updater has them got (REMOVE beside their size), then REMOVE's question over the first fan campaign, each saved
/// for the frames' comparison and its picture's hash printed. <c>--campaigns-shots &lt;width&gt;x&lt;height&gt;</c> takes
/// them at that window instead of the frames' (a window narrower than 3:2 puts the credit on the page).
/// </summary>
TEST_CASE_ISOLATED("tool: --campaigns-shots saves CAMPAIGNS with each campaign picked and REMOVE's question")
{
    const std::optional<std::string_view> shots = MCTest::Option("campaigns-shots");

    if (!shots.has_value() || !MCTestGame::Available())
    {
        return;
    }

    // The frames' window (the style frames are drawn at 1280x720), or the one the option names.
    constexpr int FrameWidth = 1280;
    constexpr int FrameHeight = 720;
    int shotWidth = FrameWidth;
    int shotHeight = FrameHeight;

    if (const size_t by = shots->find('x'); by != std::string_view::npos)
    {
        const std::string_view width = shots->substr(0, by);
        const std::string_view height = shots->substr(by + 1);
        const bool read = std::from_chars(width.data(), width.data() + width.size(), shotWidth).ec == std::errc{} &&
                          std::from_chars(height.data(), height.data() + height.size(), shotHeight).ec == std::errc{};

        if (!read)
        {
            std::cout << std::format("  --campaigns-shots {}: a window is <width>x<height>\n", *shots);
        }

        REQUIRE(read);
    }

    const MCTestGame::KeepPrefs keptPrefs;
    GRenderer = static_cast<int>(MCRendererKind::Software);
    REQUIRE(MCTestGame::StartLogistics());
    const std::shared_ptr<MCDisplay> display = MCInput::Display();
    REQUIRE(display != nullptr);
    REQUIRE(MCMenusPictures::SetWindowPixels(*display, shotWidth, shotHeight));
    RunWhileChanging();
    SettleWindow();
    REQUIRE(OnMainMenu());
    std::vector<MCUpdater::MCCampaignPackage> got;

    for (const MCFanCampaign::MCPackage& package : MCFanCampaign::Installed(MCFileSystem::GameRoot()))
    {
        got.push_back(MCUpdater::MCCampaignPackage{
            .Id = package.Id, .Name = package.Name, .Installed = true, .Chosen = true, .Bytes = package.Bytes});
    }

    MCMainMenuModel::SetPackagesForTests(got);
    Click(MCMainPanel::Main, "campaigns");
    REQUIRE(OnCampaigns());
    MCCampaignsScreen& screen = CampaignsScreen();
    std::optional<int> firstFan;
    // The first row picked, then each next one with Down, as a player steps: the list scrolls to the row picked.
    screen.Pick(0);

    for (size_t row = 0; row < screen.Campaigns().size(); row++)
    {
        const MCMainMenuModel::MCCampaignEntry& campaign = screen.Campaigns()[row];

        if (!firstFan.has_value() && campaign.Package.has_value())
        {
            firstFan = static_cast<int>(row);
        }

        if (row > 0)
        {
            Press(SDL_SCANCODE_DOWN);
        }

        REQUIRE_EQ(screen.Picked(), static_cast<int>(row));
        SettleWindow();
        std::cout << std::format("  {} ({}): {}\n", campaign.Name, campaign.Line(),
                                 MCMenusPictures::WindowNow(*display, std::format("campaigns_row{:02}", row)));
    }

    REQUIRE(firstFan.has_value());
    screen.Pick(*firstFan);
    SettleWindow();
    screen.PressRemove();
    SettleWindow();
    REQUIRE(screen.Dialog());
    std::cout << std::format("  REMOVE: {} {}: {}\n", screen.Dialog()->Saying().Question,
                             screen.Dialog()->Saying().First, MCMenusPictures::WindowNow(*display, "campaigns_remove"));
    MCMainMenuModel::SetPackagesForTests(std::nullopt);
}

TEST_CASE_ISOLATED("game: the main menu and its submenus lay out and read at every window the players' reports name")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCTestUpdater::MCFakeUpdater updater;
    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    RunWhileChanging();
    MCUpdater::Found(std::string(NewVersion), "Night missions.");
    SaveFirstMission();
    REQUIRE(OnTop(MCMainPanel::Main));
    CheckLayout("main menu");

    NewCampaign();
    RunWhileChanging();
    BackFromBriefing();
    CheckLayout("between missions");
    GlobalLog()->CurrentMission = -1;
    Panel(MCMainPanel::Main).Refresh();
    SettleWindow();

    Click(MCMainPanel::Main, "campaigns");
    REQUIRE(OnCampaigns());
    CheckLayout("campaigns", MCLaidOut::Screen);
    CampaignsScreen().Pick(1);
    CheckLayout("campaigns, not started", MCLaidOut::Screen);
    Press(SDL_SCANCODE_ESCAPE);
    REQUIRE(OnTop(MCMainPanel::Main));
    Click(MCMainPanel::Main, "solo");
    REQUIRE(MCTestGuest::OnSolo());
    CheckLayout("solo missions", MCLaidOut::Screen);

    // Port-only (SPEC-campaigns.md): packages not got, downloading, on the stepper and their pages: the five's longest
    // name (Xenocide & Bengal Lancers) and longest credit (X-Ray's).
    const std::vector<MCUpdater::MCCampaignPackage> longest = {
        {.Id = "xenocide-bengal",
         .Version = "Reloaded",
         .Name = "Xenocide & Bengal Lancers",
         .Campaigns = {{.Slot = "original", .Name = "Xenocide", .Credit = "Shadowcat, remade by RizZen and magicX"}},
         .Solos = XenocideSolos,
         .Chosen = true,
         .Bytes = 127'900'000,
         .Stage = MCUpdater::MCStage::Downloading,
         .Received = 52'000'000,
         .Expected = 127'900'000},
        {.Id = "xray-dsc",
         .Version = "Reloaded",
         .Name = "X-Ray & DSC Raid",
         .Campaigns = {{.Slot = "original",
                        .Name = "X-Ray",
                        .Credit = "magicX, Salgoth and WolfCross, remade by RizZen and magicX"}},
         .Solos = XraySolos,
         .Bytes = 19'400'000}};
    MCMainMenuModel::SetPackagesForTests(longest);
    MCSoloScreen& solo = MCTestGuest::SoloScreen();
    solo.SetUp(false);
    REQUIRE_EQ(solo.Choices().size(), longest.size() + 1);

    for (int choice = 1; choice < static_cast<int>(solo.Choices().size()); choice++)
    {
        solo.Choose(choice);
        CheckLayout(std::format("solo missions, {} not got", solo.Choices()[static_cast<size_t>(choice)].Name),
                    MCLaidOut::Screen);
    }

    MCMainMenuModel::SetPackagesForTests(std::nullopt);
    solo.SetUp(true);
    Press(SDL_SCANCODE_ESCAPE);
    REQUIRE(OnTop(MCMainPanel::Main));
    Click(MCMainPanel::Main, "multiplayer");
    REQUIRE(OnTop(MCMainPanel::Multiplayer));
    CheckLayout("multiplayer");
    MCMainMenuModel::SetNetworkForTests(false);
    Click(MCMainPanel::Multiplayer, "retry");
    REQUIRE(OnTop(MCMainPanel::Multiplayer));
    CheckLayout("multiplayer, no network");
    MCMainMenuModel::SetNetworkForTests(std::nullopt);
}

/// <summary>
/// The main menu from the keys alone: the focus on its first choice as it shows, Up and Down along the choices, Enter
/// pressing the one with the focus; CAMPAIGNS on its picked campaign, Escape back; SOLO MISSIONS' Enter playing the
/// mission with the focus (its briefing), Escape there back to the main menu; MULTIPLAYER's LAN and Escape back to it,
/// Escape again to the main menu; Escape on the main menu asking QUIT's question, Escape there keeping the game.
/// </summary>
TEST_CASE_ISOLATED("game: the main menu and its submenus work from the keys")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    RunWhileChanging();
    REQUIRE(OnMainMenu());
    CHECK_EQ(FocusId(), "campaigns");

    // CAMPAIGNS: the focus on the picked campaign; Down and Up through the list, the main action following the pick;
    // Escape back.
    Press(SDL_SCANCODE_RETURN);
    REQUIRE(OnCampaigns());
    CHECK_EQ(CampaignsScreen().Picked(), 0);
    CHECK(Focused() != nullptr && Focused()->IsClassSet("list-row"));
    Press(SDL_SCANCODE_DOWN);
    CHECK_EQ(CampaignsScreen().Picked(), 1);
    CHECK_EQ(MCRemadeTest::Words(CampaignsScreen(), "main"), "New campaign");
    Press(SDL_SCANCODE_UP);
    CHECK_EQ(CampaignsScreen().Picked(), 0);
    Press(SDL_SCANCODE_ESCAPE);
    REQUIRE(OnMainMenu());

    // Down to SOLO MISSIONS (past LOAD GAME), and Up and Down again: Enter opens it, Enter again plays the first
    // mission.
    CHECK_EQ(FocusId(), "campaigns");
    Press(SDL_SCANCODE_DOWN);
    CHECK_EQ(FocusId(), "load");
    Press(SDL_SCANCODE_DOWN);
    CHECK_EQ(FocusId(), "solo");
    Press(SDL_SCANCODE_UP);
    CHECK_EQ(FocusId(), "load");
    Press(SDL_SCANCODE_DOWN);
    CHECK_EQ(FocusId(), "solo");
    Press(SDL_SCANCODE_RETURN);
    REQUIRE(MCTestGuest::OnSolo());
    Press(SDL_SCANCODE_RETURN);
    RequireBriefing();
    CHECK(Solo);
    const std::vector<MCScreenFlow::MCScreenId> briefing = {MCMenuScreens::Main(), MCMenuScreens::Campaign()};
    CHECK(StackNow() == briefing);
    // The briefing's way back: the main menu between missions, RETURN TO GAME (the single mission's) with the focus.
    BackFromBriefing();
    CHECK_EQ(FocusId(), "return");
    CHECK_EQ(Words(MCMainPanel::Main, "return-line"), "Solo mission");
    CHECK(!Visible(MCMainPanel::Main, "save"));

    // MULTIPLAYER: LAN (the focus's after INTERNET, or first without it), Escape back to MULTIPLAYER, Escape again.
    FocusOn("multiplayer");
    Press(SDL_SCANCODE_RETURN);
    REQUIRE(MCTestGuest::SettleUntil(MCTestGuest::OnAccess));

    if (FocusId() == "internet")
    {
        Press(SDL_SCANCODE_DOWN);
    }

    CHECK_EQ(FocusId(), "lan");
    Press(SDL_SCANCODE_RETURN);
    REQUIRE(MCTestGuest::SettleUntil(MCTestGuest::OnLan));
    Press(SDL_SCANCODE_ESCAPE);
    REQUIRE(MCTestGuest::SettleUntil(MCTestGuest::OnAccess));
    Press(SDL_SCANCODE_ESCAPE);
    REQUIRE(OnMainMenu());

    // Escape: QUIT's question, the focus on CANCEL; Escape keeps the game.
    Press(SDL_SCANCODE_ESCAPE);
    REQUIRE(QuitQuestion() != nullptr);
    CHECK_EQ(FocusId(), "no");
    Press(SDL_SCANCODE_ESCAPE);
    CHECK(QuitQuestion() == nullptr);
    CHECK(OnMainMenu());
    CHECK(!Mission()->GameOver);
}

/// <summary>
/// SOLO MISSIONS with twenty of the player's own besides the three shipped, as a Windows player's eight copies under
/// other names (28 Nov: the list ran out of its panel over the version line and the legal lines, BACK and PLAY pushed
/// off the window), one whose campaign file names a missing mission, and eleven more copies: none can start, each listed
/// by its file's name, why on its page, PLAY off. YOUR MISSIONS' list scrolls in the panel with the kit's rail, BACK and
/// PLAY under it, at every window the players' reports name; at 4:3, 16:9 and 21:9 Down reaches every row and Up back,
/// each scrolled to; reopened after the list was left at its end, it shows MechCommander Gold's first row picked; Right
/// and Left on the list step the sources; PLAY on Gold's last opens that mission's briefing. The frames are recorded
/// (--shots saves them).
/// </summary>
TEST_CASE_ISOLATED("game: SOLO MISSIONS' long list scrolls in its panel, BACK and PLAY shown, every row and source "
                   "reached from the keys")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCTestGame::KeepPrefs keptPrefs;
    const PutFiles put;
    MCTestUpdater::MCFakeUpdater updater;
    GRenderer = static_cast<int>(MCRendererKind::Software);
    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics(
        [&pinned]
        {
            pinned.emplace();
            AddSolos();
        }));
    const std::shared_ptr<MCDisplay> display = MCInput::Display();
    REQUIRE(display != nullptr);
    RunWhileChanging();
    REQUIRE(OnMainMenu());

    // MechCommander Gold's three first, then YOUR MISSIONS: the copies (ASD first) without their campaign files, LOST's
    // naming a mission file it lacks, and the padding's; each can't start, why on its page, PLAY off.
    Click(MCMainPanel::Main, "solo");
    REQUIRE(MCTestGuest::OnSolo());
    MCSoloScreen& solo = MCTestGuest::SoloScreen();
    REQUIRE_EQ(solo.Choices().size(), size_t{2});
    CHECK_EQ(solo.Rows().size(), GoldSolos);
    CHECK_EQ(solo.Rows().back().Mission, "Destroy Garrison");
    MCTestGuest::ChooseSolo(MCSoloMenu::YoursName);
    SettleWindow();
    const std::vector<MCSoloScreen::MCRow>& solos = solo.Rows();
    REQUIRE_EQ(solos.size(), LongSoloList);
    CHECK_EQ(solos.front().Mission, std::string(CopiedSolos.front()));
    CHECK(solos.front().Off);
    CHECK_EQ(solo.PageSay(), "Its campaign file campaignASD.fit is missing.");
    CHECK(solo.MainOff());
    solo.Pick(SoloRowOf(LostSolo));
    CHECK_EQ(solo.PageSay(), "Its mission file nomission.fit is missing.");
    solo.Pick(0);
    SettleWindow();
    CheckFrames(*display, "solo_missions_long", {0x0781a59e, 0x5a5a0212, 0x2725bb4b});
    CheckLayout("twenty solo missions", MCLaidOut::Screen);

    int width = 0;
    int height = 0;
    REQUIRE(SDL_GetWindowSizeInPixels(&display->Window(), &width, &height));

    for (const MCMenusPictures::MCWindowSize& window : KeyWindows)
    {
        const MCTest::Scope scope{std::format("{}x{}", window.Width, window.Height)};
        REQUIRE(MCMenusPictures::SetWindowPixels(*display, window.Width, window.Height));
        SettleWindow();
        CheckLongSoloList();
    }

    REQUIRE(MCMenusPictures::SetWindowPixels(*display, width, height));
    SettleWindow();

    // Left at the list's end and opened again: on MechCommander Gold's first, the focus on it, in view.
    for (size_t row = 1; row < LongSoloList; ++row)
    {
        Press(SDL_SCANCODE_DOWN);
    }

    REQUIRE_EQ(solo.Picked(), static_cast<int>(LongSoloList - 1));
    Press(SDL_SCANCODE_ESCAPE);
    REQUIRE(OnMainMenu());
    Click(MCMainPanel::Main, "solo");
    REQUIRE(MCTestGuest::OnSolo());
    CHECK_EQ(solo.Chosen(), 0);
    const std::vector<Rml::Element*> rows = MCTestGuest::RowsOf(solo, "list");
    REQUIRE_EQ(rows.size(), GoldSolos);
    CHECK_EQ(solo.Picked(), 0);
    CHECK(Focused() == rows.front());
    CHECK(InView(*rows.front()));

    // Right on the list: YOUR MISSIONS, the focus on its first row; Left back.
    Press(SDL_SCANCODE_RIGHT);
    CHECK_EQ(solo.Choices()[static_cast<size_t>(solo.Chosen())].Name, MCSoloMenu::YoursName);
    CHECK_EQ(MCTestGuest::RowsOf(solo, "list").size(), LongSoloList);
    CHECK(Focused() == MCTestGuest::RowsOf(solo, "list").front());
    Press(SDL_SCANCODE_LEFT);
    CHECK_EQ(solo.Chosen(), 0);

    // Q and E step them too, as LOAD GAME's switch, to the ends (nothing moves past them), the focus on the list.
    Press(SDL_SCANCODE_E);
    CHECK_EQ(solo.Chosen(), 1);
    CHECK(Focused() == MCTestGuest::RowsOf(solo, "list").front());
    Press(SDL_SCANCODE_E);
    CHECK_EQ(solo.Chosen(), 1);
    Press(SDL_SCANCODE_Q);
    CHECK_EQ(solo.Chosen(), 0);
    CHECK(Focused() == MCTestGuest::RowsOf(solo, "list").front());
    Press(SDL_SCANCODE_Q);
    CHECK_EQ(solo.Chosen(), 0);

    // PLAY on MechCommander Gold's last: its mission's briefing.
    Press(SDL_SCANCODE_DOWN);
    Press(SDL_SCANCODE_DOWN);
    REQUIRE_EQ(solo.Picked(), static_cast<int>(GoldSolos - 1));
    MCTestGuest::ClickSolo("main");
    RunWhileChanging();
    RequireBriefing();
    CHECK(Solo);
    CHECK_EQ(MCMissionNames::Lowered(MissionName),
             MCMissionNames::Lowered(std::format("{}{}", SoloMasterPrefix, LastSolo)));
}

/// <summary>
/// SOLO MISSIONS with single missions whose reads stop each at a step, as a player's copies and own missions (28 Nov:
/// rows of files' names alone, nothing saying why): one whose .sol can't be read, one whose campaign file is missing,
/// one whose mission number its campaign file lacks, one whose mission file names no briefing, one whose briefing is
/// missing, each listed by its file's name and why, at every players' window inside its row, and PLAY refused with the
/// same sentence. One whose briefing has no title in 1998's layout plays: named by its briefing's first heading, the
/// tons and RP it starts with under it, PLAY opens its briefing. The frames are recorded (--shots saves them).
/// </summary>
TEST_CASE_ISOLATED("game: SOLO MISSIONS says why each that can't start can't, and plays one whose briefing has no "
                   "1998 title")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCTestGame::KeepPrefs keptPrefs;
    const PutFiles put;
    MCTestUpdater::MCFakeUpdater updater;
    GRenderer = static_cast<int>(MCRendererKind::Software);
    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics(
        [&pinned]
        {
            pinned.emplace();
            AddFaultySolos();
        }));
    const std::shared_ptr<MCDisplay> display = MCInput::Display();
    REQUIRE(display != nullptr);
    RunWhileChanging();
    REQUIRE(OnMainMenu());

    Click(MCMainPanel::Main, "solo");
    REQUIRE(MCTestGuest::OnSolo());
    MCSoloScreen& solo = MCTestGuest::SoloScreen();
    CHECK_EQ(solo.Rows().front().Mission, "Destroy All Aces");
    MCTestGuest::ChooseSolo(MCSoloMenu::YoursName);
    SettleWindow();
    const std::vector<MCSoloScreen::MCRow>& solos = solo.Rows();
    REQUIRE_EQ(solos.size(), FaultySoloList - GoldSolos);

    // Each that can't start: dim, its file's name, why on its page, PLAY off.
    for (const auto& [name, why] : RefusedSolos)
    {
        const MCTest::Scope scope{std::string(name)};
        const int row = SoloRowOf(name);
        CHECK(solos[static_cast<size_t>(row)].Off);
        solo.Pick(row);
        CHECK_EQ(solo.PageSay(), std::string(why));
        CHECK(solo.MainOff());
    }

    const int noTitle = SoloRowOf(NoTitleHeading);
    CHECK(!solos[static_cast<size_t>(noTitle)].Off);
    CHECK_EQ(solos[static_cast<size_t>(noTitle)].Tons, "245");
    CHECK_EQ(solos[static_cast<size_t>(noTitle)].Points, "325,000");
    solo.Pick(0);
    SettleWindow();
    CheckFrames(*display, "solo_missions_faults", {0xec73ee2f, 0x366c1e99, 0xffce5ca1});
    CheckLayout("solo missions that can't start", MCLaidOut::Screen);

    // PLAY on each that can't start: refused, its click going no further, the list as it was.
    for (const auto& [name, why] : RefusedSolos)
    {
        const MCTest::Scope scope{std::string(name)};
        solo.Pick(SoloRowOf(name));
        SettleWindow();
        MCTestGuest::ClickSolo("main");
        RunWhileChanging();
        CHECK(!MCRmlDialogs::Shown());
        CHECK_EQ(GlobalLog()->CurrentMission, -1);
        CHECK(MCTestGuest::OnSolo());
    }

    // PLAY on the one with no title: its briefing, its campaign file the game's own load opened.
    solo.Pick(noTitle);
    SettleWindow();
    MCTestGuest::ClickSolo("main");
    RunWhileChanging();
    RequireBriefing();
    CHECK(Solo);
    CHECK_EQ(MCMissionNames::Lowered(MissionName),
             MCMissionNames::Lowered(std::format("{}{}", SoloMasterPrefix, NoTitleSolo)));
    REQUIRE(MCCampaignMenu::Screen().has_value());
    CHECK_EQ(MCCampaignMenu::Screen()->get().Title(), std::string(NoTitleHeading));
}

/// <summary>
/// Port-only (Redux HD, the WIP 15 review's Other 5): SOLO MISSIONS' single missions are read ahead while the main menu
/// shows (off the game's thread since 6 Dec, logistics/MCSoloMissions), and kept: its press reads none, and a later open
/// reads again only one whose file changed. Each open read every .sol, its campaign file, mission and briefing in the
/// press (a few ms with the three shipped, more with each fan one).
/// </summary>
TEST_CASE_ISOLATED("game: SOLO MISSIONS' missions are read ahead and kept, one read again only once its file changes")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    RunWhileChanging();
    REQUIRE(OnMainMenu());
    MCSoloMissions& missions = MCSoloMissions::Game();

    // The main menu's reads ahead, a piece a frame: the single missions' look among them, off the game's thread.
    for (int32_t frame = 0; frame < MostChangeFrames && (missions.Reads() == 0 || missions.Looking()); frame++)
    {
        MCTestGame::RunFrame(FlowFrame);
        missions.Update();
    }

    const uint64_t ahead = missions.Reads();
    REQUIRE(ahead > 0);
    Click(MCMainPanel::Main, "solo");
    REQUIRE(MCTestGuest::OnSolo());
    const size_t rows = MCTestGuest::SoloScreen().Rows().size();
    CHECK_EQ(rows, static_cast<size_t>(ahead));
    CHECK_EQ(missions.Reads(), ahead);
    Press(SDL_SCANCODE_ESCAPE);
    REQUIRE(OnMainMenu());

    // One .sol written again (a later time; the pinned save folder's copy, in the tests' user folder): the next open
    // reads it alone.
    constexpr std::string_view SoloFile = ".sol";
    const std::filesystem::path sol = MCFileSystem::ResolveWrite(GamePath(SavePath, ShippedSolo, SoloFile));
    REQUIRE(std::filesystem::is_regular_file(sol));
    constexpr auto Later = std::chrono::seconds(10);
    std::filesystem::last_write_time(sol, std::filesystem::last_write_time(sol) + Later);
    Click(MCMainPanel::Main, "solo");
    REQUIRE(MCTestGuest::OnSolo());
    CHECK_EQ(MCTestGuest::SoloScreen().Rows().size(), rows);
    CHECK_EQ(missions.Reads(), ahead + 1);
}

/// <summary>
/// Port-only (SPEC-menus.md, SOLO MISSIONS; you, 6 Dec: wins kept): a single mission won is marked WON on its row (the
/// day) and its page, its source's line counting it, and kept in the user folder, so the next start's list reads it.
/// </summary>
TEST_CASE_ISOLATED("game: SOLO MISSIONS marks a mission won on its row and page, kept in the user folder")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    RunWhileChanging();
    REQUIRE(OnMainMenu());
    Click(MCMainPanel::Main, "solo");
    REQUIRE(MCTestGuest::OnSolo());
    MCSoloScreen& solo = MCTestGuest::SoloScreen();
    const std::string_view guns = MCSoloMissions::GoldFiles.back();
    const auto row = static_cast<size_t>(SoloRowOf("Destroy Garrison"));
    CHECK(solo.Rows().at(row).Won.empty());
    CHECK_EQ(solo.StepLine(), "3 missions");

    // THEGUNS won, as a won single mission's end tells it (MCMission): its row and page say today.
    MCSoloMissions::Game().Won(guns, std::nullopt);
    SettleWindow();
    CHECK_EQ(solo.Rows().at(row).Won, "Today");
    CHECK_EQ(solo.StepLine(), "3 missions · 1 won");
    solo.Pick(static_cast<int>(row));
    SettleWindow();
    CHECK_EQ(MCRemadeTest::Words(solo, "page-won"), "Today");

    // Kept in the user folder: a list of its own, as the next start makes it, reads it.
    const std::filesystem::path winsPath = MCFileSystem::UserRoot() / MCFileSystem::FromUtf8(MCSoloMissions::WinsFile);
    CHECK(std::filesystem::is_regular_file(winsPath));
    const auto wonAgain = [guns](MCSoloMissions& list)
    {
        list.Look({});
        list.Settle();
        REQUIRE(!list.Sources().empty());
        const MCSoloMissions::MCSource& gold = list.Sources().front();
        const auto won = std::ranges::find_if(
            gold.Missions, [guns](const MCSoloMissions::MCMission& mission)
            { return MCMissionNames::Lowered(mission.Solo.Name) == MCMissionNames::Lowered(guns); });
        REQUIRE(won != gold.Missions.end());
        CHECK(!list.WonAt(gold.Missions.front(), gold).has_value());
        return list.WonAt(*won, gold).has_value();
    };

    MCSoloMissions again;
    CHECK(wonAgain(again));

    // A file that isn't a list of wins: set aside before a win writes over it, the win kept in a new one.
    constexpr std::string_view NotWins = "not a list of wins";
    std::ofstream(winsPath, std::ios::binary | std::ios::trunc) << NotWins;
    MCSoloMissions broken;
    CHECK(!wonAgain(broken));
    std::filesystem::path aside = winsPath;
    aside += ".bad";
    REQUIRE(std::filesystem::is_regular_file(aside));
    std::ifstream asideFile(aside, std::ios::binary);
    CHECK_EQ(std::string(std::istreambuf_iterator<char>(asideFile), std::istreambuf_iterator<char>()), NotWins);
    asideFile.close();
    broken.Won(guns, std::nullopt);
    MCSoloMissions after;
    CHECK(wonAgain(after));
    std::error_code removed;
    std::filesystem::remove(aside, removed);
    CHECK(!removed);
}

/// <summary>
/// Port-only (the WIP 15 review): a single mission whose briefing has neither a title in 1998's layout nor a heading
/// is named by its file's name on SOLO MISSIONS and on its briefing alike, by one rule. Its briefing opened with an
/// empty heading.
/// </summary>
TEST_CASE_ISOLATED("game: a single mission its briefing doesn't name is named by its file on SOLO MISSIONS and its "
                   "briefing")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCTestGame::KeepPrefs keptPrefs;
    const PutFiles put;
    MCTestUpdater::MCFakeUpdater updater;
    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics(
        [&pinned]
        {
            pinned.emplace();
            AddUnheadedSolo();
        }));
    RunWhileChanging();
    REQUIRE(OnMainMenu());

    Click(MCMainPanel::Main, "solo");
    REQUIRE(MCTestGuest::OnSolo());
    MCTestGuest::ChooseSolo(MCSoloMenu::YoursName);
    MCTestGuest::SoloScreen().Pick(SoloRowOf(UnheadedSolo));
    SettleWindow();
    MCTestGuest::ClickSolo("main");
    RunWhileChanging();
    RequireBriefing();
    REQUIRE(MCCampaignMenu::Screen().has_value());
    CHECK_EQ(MCCampaignMenu::Screen()->get().Title(), std::string(UnheadedSolo));
}

/// <summary>
/// NEW CAMPAIGN's press stores the build's version (registry.cfg's, as each menu action does) without waiting for the
/// file: the press done and its change begun while the save is held, the version read back at once, the file written
/// after. Reading the file back as the press wrote it froze the press 1.2-1.3 s on the A10 (Defender scanning it).
/// </summary>
TEST_CASE_ISOLATED("game: NEW CAMPAIGN's press waits for no file, the build's version saved behind it")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    RunWhileChanging();
    REQUIRE(OnMainMenu());

    // Another build's version stored, as after an update.
    MCRegistry::Write(GameRegistryKey, "Version", OtherBuildVersion);
    MCRegistry::WaitForSaves();
    REQUIRE(!CheckRegistryVersionNumber());
    const std::filesystem::path file = MCFileSystem::ResolveWrite("registry.cfg");
    // Read as text, as the store writes it (Windows' line ends read back as \n).
    const auto text = [&file]
    {
        std::ifstream in(file);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };

    const std::string before = text();
    REQUIRE(before.contains(std::format("|version={}\n", OtherBuildVersion)));

    {
        const MCRegistry::MCSavesHeld held;
        NewCampaign();
        CHECK(MCScreenChange::Running());
        CHECK(CheckRegistryVersionNumber());
        CHECK_EQ(text(), before);
    }

    MCRegistry::WaitForSaves();
    CHECK(text().contains(std::format("|version={}.\n", LoadGameString(BuildVersionString, BuildVersionLength))));
    RunWhileChanging();
    RequireBriefing();
}

/// <summary>
/// The main menu from the mouse: CONTINUE plays the latest save (its briefing); between missions RETURN TO GAME goes
/// back to it and SAVE GAME opens SAVE GAME; CAMPAIGNS' LOAD opens LOAD GAME on that campaign, whose Escape goes back to
/// CAMPAIGNS, its CONTINUE the campaign's latest save; LOAD GAME opens on every save; SOLO MISSIONS' PLAY the picked
/// mission; MULTIPLAYER's RETRY looks for the network again, INTERNET and LAN their games, BACK the main menu;
/// PREFERENCES; ORIGINAL CINEMA the intro movie (none in the tests' install: straight back); UPDATE, waiting, its screen;
/// QUIT its question, CANCEL keeping the game.
/// </summary>
TEST_CASE_ISOLATED("game: the main menu and its submenus work from the mouse")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCTestGame::KeepPrefs keptPrefs;
    MCTestUpdater::MCFakeUpdater updater;
    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    RunWhileChanging();
    SaveFirstMission();

    // CONTINUE: the save's briefing.
    Click(MCMainPanel::Main, "continue");
    RequireBriefing();
    CHECK(GlobalLog()->CurrentMission != -1);

    // Between missions: RETURN TO GAME back to the briefing; SAVE GAME, Escape back.
    BackFromBriefing();
    Click(MCMainPanel::Main, "return");
    RequireBriefing();
    BackFromBriefing();
    Click(MCMainPanel::Main, "save");
    REQUIRE(MCSavesMenu::Screen().has_value());
    CHECK(MCSavesMenu::Screen()->get().Shown());
    CHECK(MCSavesMenu::Screen()->get().Mode() == MCSavesScreen::MCMode::Save);
    Press(SDL_SCANCODE_ESCAPE);
    REQUIRE(OnMainMenu());

    // CAMPAIGNS: LOAD on the original's saves, Escape back to CAMPAIGNS on the original still; its CONTINUE the
    // campaign's save.
    Click(MCMainPanel::Main, "campaigns");
    REQUIRE(OnCampaigns());
    ClickCampaigns("load-saves");
    REQUIRE(MCSavesMenu::Screen().has_value());
    CHECK(MCSavesMenu::Screen()->get().Shown());
    CHECK(MCSavesMenu::Screen()->get().Campaign() == MCSaves::MCCampaign::Original);
    Press(SDL_SCANCODE_ESCAPE);
    REQUIRE(OnCampaigns());
    CHECK_EQ(CampaignsScreen().Picked(), 0);
    ClickCampaigns("main");
    RequireBriefing();
    BackFromBriefing();

    // LOAD GAME: every save; Escape back.
    Click(MCMainPanel::Main, "load");
    REQUIRE(MCSavesMenu::Screen().has_value());
    CHECK(MCSavesMenu::Screen()->get().Shown());
    CHECK(!MCSavesMenu::Screen()->get().Campaign().has_value());
    Press(SDL_SCANCODE_ESCAPE);
    REQUIRE(OnMainMenu());

    // SOLO MISSIONS: opened by a click, BACK to the main menu; again, a click picks the second, PLAY plays it.
    Click(MCMainPanel::Main, "solo");
    REQUIRE(MCTestGuest::OnSolo());
    MCTestGuest::ClickSolo("back");
    RunWhileChanging();
    REQUIRE(OnMainMenu());
    Click(MCMainPanel::Main, "solo");
    REQUIRE(MCTestGuest::OnSolo());
    const std::vector<Rml::Element*> rows = MCTestGuest::RowsOf(MCTestGuest::SoloScreen(), "list");
    REQUIRE(rows.size() >= 2);
    MCTestGuest::RealClickOn(*rows[1]);
    CHECK_EQ(MCTestGuest::SoloScreen().Picked(), 1);
    MCTestGuest::ClickSolo("main");
    RunWhileChanging();
    RequireBriefing();
    CHECK(Solo);
    BackFromBriefing();

    // MULTIPLAYER with no network: RETRY finds it again; LAN; BACK.
    MCMainMenuModel::SetNetworkForTests(false);
    Click(MCMainPanel::Main, "multiplayer");
    REQUIRE(OnTop(MCMainPanel::Multiplayer));
    CHECK(Visible(MCMainPanel::Multiplayer, "retry"));
    MCMainMenuModel::SetNetworkForTests(true);
    Click(MCMainPanel::Multiplayer, "retry");
    CHECK(!Panel(MCMainPanel::Multiplayer).Offline());
    CHECK(Visible(MCMainPanel::Multiplayer, "lan"));
    MCMainMenuModel::SetNetworkForTests(std::nullopt);
    MCTestGuest::PressLan();
    REQUIRE(MCTestGuest::SettleUntil(MCTestGuest::OnLan));
    MCTestGuest::RealClickOn(*MCTestGuest::ElementOf(*MCTestGuest::Games(MCGamesWhere::Lan), "back"));
    REQUIRE(MCTestGuest::SettleUntil(MCTestGuest::OnAccess));
    Click(MCMainPanel::Multiplayer, "back");
    REQUIRE(OnMainMenu());
    CHECK(StackNow() == std::vector{MCMenuScreens::Main()});

    // PREFERENCES, and back.
    Click(MCMainPanel::Main, "preferences");
    CHECK(MCRemadeTest::OnTop<MCPrefsScreen>() != nullptr);
    Press(SDL_SCANCODE_ESCAPE);
    REQUIRE(OnMainMenu());

    // ORIGINAL CINEMA: the intro movie, none here: the main menu again. Port-only (hotfix 0.8.1): no cursor while its
    // movies play, as the start's intro; the main menu's back. Port-only (hotfix 0.8.2): with the main menu's palette,
    // not the movie's (a movie sets the palette, and the cursor is made from the palette on screen): a movie's palette
    // stands in for the missing movie's.
    const std::array<MCVfxRgb, 256> menuColors = GuiSystem().CurrentPalette;
    constexpr size_t PaletteBytes = 256 * 3;
    std::array<uint8_t, PaletteBytes> movieColors = {};

    for (size_t i = 2; i < PaletteBytes; i += 3)
    {
        movieColors[i] = 0xff;
    }

    ClickOn(MCMainPanel::Main, "cinema");
    bool moviesPlayed = false;
    bool cursorOverMovie = false;
    REQUIRE(MCTestGuest::SettleUntil(
        [&]
        {
            if (Mission()->State == MCMissionState::MoviePlaying)
            {
                if (!moviesPlayed)
                {
                    GuiSystem().ActivateSmackerPalette(movieColors);
                }

                moviesPlayed = true;
                cursorOverMovie = cursorOverMovie || !GuiSystem().CursorHidden;
            }

            return OnMainMenu();
        }));
    CHECK(moviesPlayed);
    CHECK(!cursorOverMovie);
    CHECK(Mission()->State == MCMissionState::Logistics);
    CHECK(!GuiSystem().CursorHidden);
    // The game's own entries (10..245: the rest are Windows' own unless a movie plays) are the main menu's again.
    constexpr size_t FirstGameColor = 10;
    constexpr size_t EndGameColor = 0xf6;
    size_t movieEntries = 0;

    for (size_t i = FirstGameColor; i < EndGameColor; i++)
    {
        const MCVfxRgb& now = GuiSystem().CurrentPalette[i];
        const MCVfxRgb& menu = menuColors[i];
        movieEntries += now.R != menu.R || now.G != menu.G || now.B != menu.B ? 1 : 0;
    }

    CHECK_EQ(movieEntries, 0);

    // UPDATE, once an update waits: its screen, and back.
    CHECK(!Visible(MCMainPanel::Main, "update"));
    MCUpdater::Found(std::string(NewVersion), "Night missions.");
    SettleWindow();
    REQUIRE(Visible(MCMainPanel::Main, "update"));
    Click(MCMainPanel::Main, "update");
    CHECK(MCUpdateScreen::Shows());
    Press(SDL_SCANCODE_ESCAPE);
    REQUIRE(OnMainMenu());

    // QUIT: its question; CANCEL keeps the game.
    Click(MCMainPanel::Main, "quit");
    const std::shared_ptr<MCRmlScreen> question = QuitQuestion();
    REQUIRE(question != nullptr);
    CHECK_EQ(MCRemadeTest::Words(*question, "yes"), "Quit");
    MCTestGuest::RealClickOn(*MCTestGuest::ElementOf(*question, "no"));
    RunWhileChanging();
    CHECK(QuitQuestion() == nullptr);
    CHECK(OnMainMenu());
    CHECK(!Mission()->GameOver);
}

namespace
{
    /// <summary>The fatal error test's option giving its game's part, and that part's name.</summary>
    constexpr std::string_view FatalRoleOption = "fatal-role";
    constexpr std::string_view FatalRole = "game";
    /// <summary>The fatal error its game raises, and what it prints once the process has destroyed its statics.</summary>
    constexpr std::string_view FatalText = "the fatal error test's own";
    constexpr const char* StaticsEnded = "mc_tests: the statics are destroyed\n";

    /// <summary>
    /// The fatal error test's game: a mark for the process's end, then the main menu, and a fatal error. The mark is
    /// registered before the menus and their art are made, so it prints after their statics are destroyed, and only if
    /// none of them crashed.
    /// </summary>
    void RaiseFatalOverMenus()
    {
        const int registered = std::atexit(
            []
            {
                std::fputs(StaticsEnded, stdout);
                std::fflush(stdout);
            });
        REQUIRE_EQ(registered, 0);
        REQUIRE(MCTestGame::StartLogistics());
        RunWhileChanging();
        REQUIRE(OnMainMenu());
        FatalMsg(FatalText);
    }
}

/// <summary>
/// Port-only (hotfix 0.8.1): a fatal error with the menus up ends the game with its error, exit code 1, and no crash
/// after. 0.8.0's exit destroyed the menus' holder after the art's own statics, made after it on first use, and the
/// menus' stop cleared the art's freed maps (a crash after the error's OK; found loading mp0304, 2 Dec).
/// </summary>
TEST_CASE_ISOLATED("game: a fatal error with the menus up ends the game with its error, not a crash after it")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    if (MCTest::Option(FatalRoleOption) == FatalRole)
    {
        RaiseFatalOverMenus();
        return;
    }

    const auto [passed, output] =
        MCTest::StartPeer(MCTest::CurrentTestName(), {{std::string(FatalRoleOption), std::string(FatalRole)}}).get();
    CHECK(!passed);
    CHECK(output.contains(FatalText));
    CHECK(output.contains(StaticsEnded));

    if (!output.contains(StaticsEnded))
    {
        std::cout << "  the game's process:\n" << output;
    }
}
