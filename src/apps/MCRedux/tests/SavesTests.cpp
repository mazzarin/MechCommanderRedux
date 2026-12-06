#include "stdafx.h"
#include "MCTest.h"
#include "MCFileSizeLimit.h"
#include "MCMenusPictures.h"
#include "MCScratchFolder.h"
#include "MCTestGuest.h"
#include "RemadeScreens.h"
#include "ScreenInput.h"
#include "TestGame.h"
#include "gui/MCGuiGlobals.h"
#include "gui/MCScreenChange.h"
#include "gui/MCScreenFlow.h"
#include "lib/MCFile.h"
#include "logistics/MCMainMenuModel.h"
#include "logistics/MCMainMenuScreen.h"
#include "logistics/MCMenuScreens.h"
#include "logistics/MCMissionLogisticsBridge.h"
#include "logistics/MCSavesMenu.h"
#include "logistics/MCMissionNames.h"
#include "logistics/MCSaves.h"
#include "logistics/MCSoloMissions.h"
#include "logistics/MCUnitLimits.h"
#include "main/MCGamePaths.h"
#include "main/MCFanCampaign.h"
#include "main/MCGameStrings.h"
#include "main/MCLogistics.h"
#include "mission/MCMission.h"
#include "platform/MCDisplay.h"
#include "platform/MCFileSystem.h"
#include "platform/MCInput.h"
#include "platform/MCUiDraws.h"
#include "ui/MCRmlChecks.h"
#include "ui/MCRmlFlow.h"
#include "ui/MCRmlMenus.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>

#include <condition_variable>
#include <fstream>
#include <mutex>
#include <thread>

// Port-only (SPEC-menus.md's stage 5, "Models and views"): the saves list LOAD GAME and SAVE GAME view (and CONTINUE
// will), the missions' names it shows them by, and the dates it tells them by.

namespace
{
    constexpr int64_t NanosecondsPerSecond = 1'000'000'000;
    constexpr int64_t SecondsPerHour = 60 * 60;
    constexpr int64_t SecondsPerDay = 24 * SecondsPerHour;
    /// <summary>The game's names for its own "before the mission" saves (Port Arthur's), as the game writes them.</summary>
    constexpr uint32_t PortArthurBefore = 0x37b;
    constexpr uint32_t PortArthurAfter = 0x37a;
    constexpr int SaveNameLength = 199;

    /// <summary>Today's noon, local time, as SDL tells time (the dates' tests count from it, clear of midnight).</summary>
    SDL_Time TodaysNoon()
    {
        constexpr int Noon = 12;
        SDL_Time now = 0;
        REQUIRE(SDL_GetCurrentTime(&now));
        SDL_DateTime date{};
        REQUIRE(SDL_TimeToDateTime(now, &date, true));
        const int64_t intoTheDay =
            (static_cast<int64_t>(date.hour) * SecondsPerHour + date.minute * 60LL + date.second) *
                NanosecondsPerSecond +
            date.nanosecond;
        return now - intoTheDay + Noon * SecondsPerHour * NanosecondsPerSecond;
    }

    /// <summary>Runs the logistics screens for two seconds: a screen change or a dialog settles.</summary>
    void Settle()
    {
        constexpr int32_t Frames = 30;

        for (int32_t frame = 0; frame < Frames; frame++)
        {
            MCTestGame::RunFrame(1.0f / 15.0f);
        }
    }

    /// <summary>The bytes of the file at game path <paramref name="gamePath"/> on the disk; none when there's none.</summary>
    std::vector<uint8_t> FileBytes(std::string_view gamePath)
    {
        std::ifstream in(MCFileSystem::Resolve(gamePath), std::ios::binary);
        return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    }

    /// <summary>
    /// The files a write of game path <paramref name="gamePath"/> left beside it (MCUpdateDisk's BesideName: its name,
    /// then a number of its own and .tmp), but for the shared name (its name and .tmp) the tests plant as another copy's.
    /// </summary>
    std::vector<std::string> LeftBeside(std::string_view gamePath)
    {
        const std::filesystem::path file = MCFileSystem::ResolveWrite(gamePath);
        const std::string start = MCFileSystem::ToUtf8(file.filename()) + ".";
        std::vector<std::string> left;

        for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(file.parent_path()))
        {
            const std::string name = MCFileSystem::ToUtf8(entry.path().filename());

            if (name.starts_with(start) && name.ends_with(".tmp") && name != start + "tmp")
            {
                left.push_back(name);
            }
        }

        return left;
    }

    /// <summary>Writes <paramref name="bytes"/> as the file at game path <paramref name="gamePath"/>.</summary>
    void PutFile(std::string_view gamePath, std::string_view bytes)
    {
        std::ofstream out(MCFileSystem::ResolveWrite(gamePath), std::ios::binary);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        REQUIRE(out.good());
    }

    /// <summary>The bytes <paramref name="text"/> holds.</summary>
    std::vector<uint8_t> BytesOf(std::string_view text)
    {
        return {text.begin(), text.end()};
    }

    /// <summary>Sets when the save <paramref name="name"/> was written to <paramref name="secondsAgo"/> seconds ago.</summary>
    void SetSavedAgo(std::string_view name, int64_t secondsAgo)
    {
        const std::filesystem::path file = MCFileSystem::Resolve(GamePath(SavePath, name, ".sav"));
        std::filesystem::last_write_time(file, std::filesystem::file_time_type::clock::now() -
                                                   std::chrono::seconds(secondsAgo));
    }

    /// <summary>The saves list's look off the game's thread (MCSaves::Look) waited for and taken in; false if it ran on.</summary>
    bool LookTakenIn()
    {
        constexpr auto MostWait = std::chrono::seconds(10);
        const auto until = std::chrono::steady_clock::now() + MostWait;
        MCSaves& saves = MCSaves::Game();
        saves.Update();

        while (saves.Looking() && std::chrono::steady_clock::now() < until)
        {
            SDL_Delay(1);
            saves.Update();
        }

        return !saves.Looking();
    }
}

TEST_CASE(
    "saves: a briefing names its operation on its FEDCOM or STARCOM line and its mission on the starred lines after it")
{
    // Its formatting codes dropped, a title on two lines joined, the rule between them skipped.
    // As brf0104.txt writes them, a line of each (its %n), with its centring and colours.
    const std::string briefing = "%fm%fc1%c****CLASSIFIED****%n\r\n"
                                 "%fs%fc4%cFEDCOM:SKYHOOK/02PRDN03%n\r\n"
                                 "%fc5%c----------%n\r\n"
                                 "%fc6%c***DESTROY CLAN***%n\r\n"
                                 "%c***HEADQUARTERS BUILDING***%n\r\n"
                                 "%fc21-Destroy Clan Base Headquarters%n\r\n"
                                 "***NOT A TITLE***%n\r\n";
    const MCMissionNames::MCWritten written = MCMissionNames::FromBriefing(briefing);
    CHECK_EQ(written.Operation, std::string("SKYHOOK"));
    CHECK_EQ(written.Mission, std::string("DESTROY CLAN HEADQUARTERS BUILDING"));

    // A single mission against a Clan's aces has a STARCOM line in its place (xsbrf0401.txt's).
    const MCMissionNames::MCWritten clan = MCMissionNames::FromBriefing("%fm%fc1%c****CLASSIFIED****%n\r\n"
                                                                        "%fs%fc4%cSTARCOM:SOLO/04PRDN01%n\r\n"
                                                                        "%fc5%c----------%n\r\n"
                                                                        "%fc6%c***DESTROY ALL ACES***%n\r\n");
    CHECK_EQ(clan.Operation, std::string("SOLO"));
    CHECK_EQ(clan.Mission, std::string("DESTROY ALL ACES"));

    // A match's side briefing (ccaldera.txt): no FEDCOM line, its title the starred line under the dispatch's head.
    const MCMissionNames::MCWritten side = MCMissionNames::FromBriefing(
        "%fm%fc1%c****CLASSIFIED****%n\r\n%fs%fc5%c----------%n\r\n%fc6%c***Caldera***%n%n\r\n%fc5%c----------%n\r\n"
        "%fc4Kill them.  Kill them all.%n%n\r\n");
    CHECK(side.Operation.empty());
    CHECK_EQ(side.Mission, std::string("Caldera"));

    // Most name their sender before the rule (isbrf0703.txt, isbrf0705rs.txt), the title perhaps on three lines.
    const MCMissionNames::MCWritten arena = MCMissionNames::FromBriefing(
        "%fm%fc1%c****CLASSIFIED****%n\r\n%fs%fc4%cCOMMAND DESIGNATION:GAMBIT/7PRDN3%n\r\n%fc5%c----------%n\r\n"
        "%fc6%c*** ARENA COMBAT ***%n\r\n%fc21-Fight to the Death%n%n\r\n");
    CHECK(arena.Operation.empty());
    CHECK_EQ(arena.Mission, std::string("ARENA COMBAT"));
    const MCMissionNames::MCWritten sheriff = MCMissionNames::FromBriefing(
        "%fm%fc1%c****CLASSIFIED****%n\r\n%fs%fc4%cCOMMAND DESIGNATION:GAMBIT/7PRDN5%n\r\n%fc5%c----------%n\r\n"
        "%fc6%c*** BIG BASE TANGO ***%n\r\n%c**  ROBIN HOOD AND  **%n\r\n%c**   THE SHERIFF    **%n\r\n"
        "%fc5%c----------%n\r\n");
    CHECK_EQ(sheriff.Mission, std::string("BIG BASE TANGO ROBIN HOOD AND THE SHERIFF"));

    // One without them names nothing.
    const MCMissionNames::MCWritten nothing = MCMissionNames::FromBriefing("Commander,\r\n***A TITLE***\r\n");
    CHECK(nothing.Operation.empty());
    CHECK(nothing.Mission.empty());
}

TEST_CASE(
    "saves: a briefing with no title in 1998's layout is headed by its first centred line past the dispatch's head")
{
    // A player's: 1998's head and rule, its title centred without stars (so it names no mission).
    const std::string_view player = "%fm%fc1%c****CLASSIFIED****%n\r\n"
                                    "%fs%fc4%cFEDCOM:NIGHTFALL/01PRDN01%n\r\n"
                                    "%fc5%c----------%n\r\n"
                                    "%fc6%cAMBUSH AT DAWN%n\r\n"
                                    "%fc21-Destroy the convoy%n\r\n";
    CHECK(MCMissionNames::FromBriefing(player).Mission.empty());
    CHECK_EQ(MCMissionNames::Heading(player), std::string("AMBUSH AT DAWN"));

    // A sender's line and a rule of stars passed too; a starred heading's stars taken off.
    CHECK_EQ(MCMissionNames::Heading("%fm%fc1%c****CLASSIFIED****%n\r\n%fs%fc4%cCOMMAND DESIGNATION:GAMBIT/7PRDN3%n\r\n"
                                     "%fc5%c**********%n\r\n%fc4Raid the depot.%n\r\n%fc6%c** Night Raid **%n\r\n"),
             std::string("Night Raid"));

    // None centred (its row is named by its file's name), or none at all.
    CHECK(MCMissionNames::Heading("Commander,\r\nTake the base.%n\r\n%fc5%c----------%n\r\n").empty());
    CHECK(MCMissionNames::Heading("").empty());
}

/// <summary>
/// Port-only (Redux HD's fan campaigns, 4 Dec): a fan campaign's briefing is named by the starred title under its own
/// dispatch head ("OP7COM:X-RAY/02PRDN16", "OP1 MIS18", stars or dashes around it), never by the head or a heading
/// before it; a Clan mission's head with no title under it names it by its operation and number (you: "Operation and
/// number"). The menus showed "Section 7 OPERATIONS", "OP1 MIS18" and the CLANCOM line as about 180 missions' titles.
/// </summary>
TEST_CASE("saves: a fan campaign's briefing is named by the title under its own head, or its operation and number")
{
    const MCMissionNames::MCWritten section = MCMissionNames::FromBriefing(
        "%fm%fc1%c**Section 7 OPERATIONS**%n\r\n%fs%fc4%c--OP7COM: X-RAY/02PRDN16--%n\r\n%fc5%c---------------%n\r\n"
        "%fc6%c***HOLD THE PASS***%n\r\n%fc21. Destroy the bridge%n\r\n");
    CHECK(section.Operation.empty());
    CHECK_EQ(section.Mission, std::string("HOLD THE PASS"));

    const MCMissionNames::MCWritten numbered = MCMissionNames::FromBriefing(
        "%fm%fc1%c***OP1 MIS18***%n\r\n%fc5%c******%n\r\n%fc6%c***RAID THE DEPOT***%n\r\n");
    CHECK_EQ(numbered.Mission, std::string("RAID THE DEPOT"));

    const std::string_view clan = "%fm%fc1%c****CLASSIFIED****%n\r\n%fs%fc5%c----------%n\r\n"
                                  "%fc1%c***CLANCOM:ELISSA IX/01PRDN07***%n%n\r\n\r\n%fc6MISSION OBJECTIVES:%n\r\n"
                                  "%fc21- Capture HPG Building%n\r\n";
    CHECK(MCMissionNames::FromBriefing(clan).Operation.empty());
    CHECK_EQ(MCMissionNames::FromBriefing(clan).Mission, std::string("Elissa IX, mission 7"));
    CHECK_EQ(MCMissionNames::FromBriefing("%fc1%c***BONDSMAN:X-RAY/01OPMIS02***%n\r\n").Mission,
             std::string("X-Ray, mission 2"));

    // A head alone is no heading either: a player's briefing with no title is headed by its first centred line.
    CHECK_EQ(MCMissionNames::Heading("%fm%fc1%c***OP1 MIS18***%n\r\n%fc6%cAMBUSH AT DAWN%n\r\n"),
             std::string("AMBUSH AT DAWN"));
}

/// <summary>
/// Port-only (the WIP 15 review): a briefing's title and headings are read from its lines as it shows them (each to its
/// %n, MCBriefingText's): a centred title and the line after it in one of the file's lines are two, the title alone
/// naming it (read at the file's line ends, the next line ran into it). And the one title rule SOLO MISSIONS and the
/// briefing share: the menus' name, else 1998's title, else the first heading, else the file's name.
/// </summary>
TEST_CASE("saves: a briefing's title reads its lines as it shows them, its file's name last")
{
    const std::string_view titled = "%fm%fc1%c****CLASSIFIED****%n\r\n"
                                    "%fs%fc4%cFEDCOM:NIGHTFALL/01PRDN01%n\r\n"
                                    "%fc5%c----------%n\r\n"
                                    "%fc6%c***AMBUSH***%n%fc4The aces wait in the hills.%n\r\n";
    CHECK_EQ(MCMissionNames::FromBriefing(titled).Mission, std::string("AMBUSH"));
    const std::string_view headed = "%fm%fc1%c****CLASSIFIED****%n\r\n"
                                    "%fc6%cAMBUSH AT DAWN%n%fc4%cThe aces wait.%n\r\n";
    CHECK_EQ(MCMissionNames::Heading(headed), std::string("AMBUSH AT DAWN"));

    constexpr std::string_view Briefing = "ambush.txt";
    constexpr std::string_view File = "Ambush";
    CHECK_EQ(MCMissionNames::Title(Briefing, titled, File), std::string("AMBUSH"));
    CHECK_EQ(MCMissionNames::Title(Briefing, headed, File), std::string("AMBUSH AT DAWN"));
    CHECK_EQ(MCMissionNames::Title(Briefing, "Commander,\r\nTake the base.%n\r\n", File), std::string(File));
    CHECK(MCMissionNames::Title(Briefing, "", "").empty());
}

TEST_CASE("saves: the menus' names come from the data file, case ignored, and one it lacks shows as written")
{
    const MCScratchFolder folder("mc_saves_tests", "names");
    const std::filesystem::path file = folder.Path() / "missions.json";
    {
        std::ofstream out(file);
        out << R"({"operations": {"SKYHOOK": "Skyhook"}, "missions": {"brf0203.txt": "Destroy enemy convoy", "x": 3},)"
            << R"("maps": {"captisld.mpk": "Capture Island"},)"
            << R"("objectives": {"brf0402.txt": {"2": {"written": "Destroy 12 of 12", "shown": "Destroy all 12"},)"
            << R"("3": {"written": "No words shown"}, "x": {"written": "a", "shown": "b"}}}})";
    }

    // "x" has no name: left out.
    REQUIRE(MCMissionNames::Load(file).has_value());
    CHECK_EQ(MCMissionNames::Operation("SKYHOOK"), std::string("Skyhook"));
    CHECK_EQ(MCMissionNames::Operation("HYDRA"), std::string("HYDRA"));
    CHECK_EQ(MCMissionNames::Mission("BRF0203.TXT", "DESTROY ENEMY CONVOY"), std::string("Destroy enemy convoy"));
    CHECK_EQ(MCMissionNames::Mission("brf0204.txt", "DESTROY ENEMY ASSETS"), std::string("DESTROY ENEMY ASSETS"));
    // A match map by its room packet's file, with or without its extension; one not there (a player's) by its own name.
    CHECK_EQ(MCMissionNames::Map("CAPTISLD", "CaptIsld"), std::string("Capture Island"));
    CHECK_EQ(MCMissionNames::Map("CaptIsld.MPK", "CaptIsld"), std::string("Capture Island"));
    CHECK_EQ(MCMissionNames::Map("MYISLAND", "CaptIsld"), std::string("CaptIsld"));
    // An objective by its briefing's file and number: the 1998 words it starts with put as the menus say them, the rest
    // kept; one that doesn't start with them (a mod's briefing of the same name), another number or an entry without
    // words shown ("3", "x" left out) as written.
    CHECK_EQ(MCMissionNames::Objective("BRF0402.TXT", 2, "Destroy 12 of 12 Trucks for points"),
             std::string("Destroy all 12 Trucks for points"));
    CHECK_EQ(MCMissionNames::Objective("brf0402.txt", 2, "Destroy 6 of 12 Trucks"),
             std::string("Destroy 6 of 12 Trucks"));
    CHECK_EQ(MCMissionNames::Objective("brf0402.txt", 1, "Destroy 12 of 12"), std::string("Destroy 12 of 12"));
    CHECK_EQ(MCMissionNames::Objective("brf0402.txt", 3, "No words shown"), std::string("No words shown"));

    // A file that isn't JSON leaves no names: every one as written.
    {
        std::ofstream out(file);
        out << "not json";
    }

    CHECK(!MCMissionNames::Load(file).has_value());
    CHECK_EQ(MCMissionNames::Operation("SKYHOOK"), std::string("SKYHOOK"));
    CHECK_EQ(MCMissionNames::Map("CAPTISLD", "CaptIsld"), std::string("CaptIsld"));

    // The app's own, read again for the tests after this one.
    REQUIRE(MCMissionNames::Load(MCMissionNames::AppFile()).has_value());
}

/// <summary>
/// The app's names give 1998's match maps whose room packets name them by their files' abbreviations their names in
/// words (yours, 28 Nov; HvrDmmt's its own briefings' title, "***Hoover Dammit***"), and two objectives "all".
/// </summary>
TEST_CASE("saves: the app's names give 1998's match maps named by their files' abbreviations their names in words")
{
    REQUIRE(MCMissionNames::Load(MCMissionNames::AppFile()).has_value());
    CHECK_EQ(MCMissionNames::Map("CALDERA", "caldera"), std::string("Caldera"));
    CHECK_EQ(MCMissionNames::Map("CAPTISLD", "CaptIsld"), std::string("Capture Island"));
    CHECK_EQ(MCMissionNames::Map("DVALLEY", "DValley"), std::string("Death Valley"));
    CHECK_EQ(MCMissionNames::Map("HVRDMMT", "HvrDmmt"), std::string("Hoover Dammit"));
    CHECK_EQ(MCMissionNames::Map("KINGISLE", "KingIsle"), std::string("King of the Isle"));
    CHECK_EQ(MCMissionNames::Map("MOUSETRP", "MouseTrp"), std::string("Mousetrap"));
    // Yours of 28 Nov from the rest: names in words, a locked map's (Locked), an NA map's its plain map's.
    CHECK_EQ(MCMissionNames::Map("BAKWOODS", "Bakwoods"), std::string("Backwoods"));
    CHECK_EQ(MCMissionNames::Map("WETNWILD", "WetNWild"), std::string("Wet and Wild"));
    CHECK_EQ(MCMissionNames::Map("THREE", "3 is a Magic Number"), std::string("Three Is a Magic Number"));
    CHECK_EQ(MCMissionNames::Map("THREENA", "3 is a Magic Number"), std::string("Three Is a Magic Number"));
    CHECK_EQ(MCMissionNames::Map("CPTRLOCK", "Capture Base LOCKED"), std::string("Capture Base (Locked)"));
    CHECK_EQ(MCMissionNames::Map("KINGLOCK", "King of the Hill LOCKED"), std::string("King of the Hill (Locked)"));
    CHECK_EQ(MCMissionNames::Map("MANYLOCK", "Many Bases LOCKED"), std::string("Many Bases (Locked)"));
    CHECK_EQ(MCMissionNames::Map("POWRLOCK", "Power Surge"), std::string("Power Surge (Locked)"));
    // The second Power Surge, the same map but for its time limit (30 min against 25): by its time.
    CHECK_EQ(MCMissionNames::Map("POWRSRG2", "Power Surge"), std::string("Power Surge (30 min)"));
    CHECK_EQ(MCMissionNames::Map("POWRSURG", "Power Surge"), std::string("Power Surge"));
    CHECK_EQ(MCMissionNames::Map("BRCLINNA", "Breach the Line NA"), std::string("Breach the Line"));
    CHECK_EQ(MCMissionNames::Map("FORTNA", "Fortress Assault NA"), std::string("Fortress Assault"));
    // A 1998 map with a name in words keeps it; BLOODGRW's one word too (spaced, "Blood Makes the Grass Grow" spills from
    // CHOOSE MAP's list at 1280x960).
    CHECK_EQ(MCMissionNames::Map("CPTRBASE", "Capture Base"), std::string("Capture Base"));
    CHECK_EQ(MCMissionNames::Map("BLOODGRW", "BloodMakesTheGrassGrow"), std::string("BloodMakesTheGrassGrow"));
    // Linchpin 2's and Gorgon 2's every-one objectives (the game test reads them from 1998's files).
    CHECK_EQ(MCMissionNames::Objective("brf0402.txt", 2, "Destroy 12 of 12 Ordnance Trucks"),
             std::string("Destroy all 12 Ordnance Trucks"));
    CHECK_EQ(MCMissionNames::Objective("xbrf0202.txt", 3, "Capture 7 of 7 Salvage Rigs (secondary)"),
             std::string("Capture all 7 Salvage Rigs (secondary)"));
}

TEST_CASE("saves: a name no file can have on Windows or the Mac is refused")
{
    constexpr std::array<std::string_view, 9> Taken = {
        "Kaio, second try", "savegame000", "con game", "Console", "COM10", "lpt", "a.b", "nul-and-void", "Compass1"};
    constexpr std::array<std::string_view, 22> Refused = {
        "",        "   ", "a/b",  "a\\b",      "c:",       "CON",       "con.sav",     "Nul",
        "AUX.txt", "prn", "COM1", "lpt9",      "com0",     "LPT1 .txt", "COM\xc2\xb9", "Kaio.",
        "Kaio ",   ".",   "..",   "tab\there", "bell\x07", "del\x7f"};
    std::string wrong;

    for (const std::string_view name : Taken)
    {
        if (!MCSaves::CanName(name))
        {
            wrong += std::format("'{}' refused; ", name);
        }
    }

    for (const std::string_view name : Refused)
    {
        if (MCSaves::CanName(name))
        {
            wrong += std::format("'{}' taken; ", name);
        }
    }

    CHECK_EQ(wrong, std::string());
}

TEST_CASE("saves: a save's date is today's or yesterday's time, else its day and month, and its year if not this one")
{
    MCSaves saves;
    const SDL_Time noon = TodaysNoon();
    saves.SetClock([noon] { return noon; });
    const auto ago = [noon](int64_t seconds) { return noon - seconds * NanosecondsPerSecond; };
    CHECK_EQ(saves.DateText(ago(SecondsPerHour)), std::string("Today 11:00"));
    CHECK_EQ(saves.DateSentence(ago(SecondsPerHour)), std::string("today at 11:00"));
    CHECK_EQ(saves.DateText(ago(SecondsPerDay)), std::string("Yesterday 12:00"));
    CHECK_EQ(saves.DateSentence(ago(SecondsPerDay)), std::string("yesterday at 12:00"));

    // Two days and two years back: a day and month (and the year, without the time).
    SDL_DateTime twoDays{};
    REQUIRE(SDL_TimeToDateTime(ago(2 * SecondsPerDay), &twoDays, true));
    const std::string dayText = saves.DateText(ago(2 * SecondsPerDay));
    CHECK(dayText.starts_with(std::format("{} ", twoDays.day)));
    CHECK(!dayText.starts_with("Today") && !dayText.starts_with("Yesterday"));
    constexpr int64_t TwoYears = 2 * 365 * SecondsPerDay;
    SDL_DateTime earlier{};
    REQUIRE(SDL_TimeToDateTime(ago(TwoYears), &earlier, true));
    CHECK(saves.DateText(ago(TwoYears)).ends_with(std::format(" {}", earlier.year)));
    CHECK(saves.DateSentence(ago(TwoYears)).starts_with("on "));
    CHECK(saves.DateText(0).empty());
}

/// <summary>
/// The saves list reads the game's own saves and the player's: each by its mission's briefing name, its operation, its
/// campaign, when it was written and RP, newest first; one that can't be read by its name; deleted and written again.
/// </summary>
TEST_CASE_ISOLATED("game: the saves list names each save by its mission, newest first, and deletes and writes them")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    static constexpr std::array<std::string_view, 1> Unreadable = {"Broken"};
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(Unreadable); }));
    Settle();
    NewCampaign();
    Settle();
    std::shared_ptr<MCLogistics> logistics = GlobalLog();
    REQUIRE_EQ(logistics->CurrentMission, 0);

    // The campaign's first mission saved as the game names its own (before and after it) and as the player names one.
    const std::string before = MCFormatPrintf(LoadGameString(PortArthurBefore, SaveNameLength).c_str(), 1, 1);
    const std::string after = MCFormatPrintf(LoadGameString(PortArthurAfter, SaveNameLength).c_str(), 1, 1);
    REQUIRE_EQ(MCLogistics::SaveCampaign(before), 0);
    ResourcePoints += 500;
    REQUIRE_EQ(MCLogistics::SaveCampaign("Kaio, second try"), 0);
    REQUIRE_EQ(MCLogistics::SaveCampaign(after), 0);
    SetSavedAgo(before, 3 * SecondsPerHour);
    SetSavedAgo("Kaio, second try", 2 * SecondsPerHour);
    SetSavedAgo(after, SecondsPerHour);
    SetSavedAgo("Broken", SecondsPerDay);

    MCSaves& saves = MCSaves::Game();
    const uint64_t revision = saves.Revision();
    saves.Refresh();
    CHECK(saves.Revision() > revision);
    const std::vector<MCSaves::MCSave>& all = saves.All();
    REQUIRE_EQ(all.size(), size_t{4});
    CHECK_EQ(all[0].Name, after);
    CHECK_EQ(all[1].Name, std::string("Kaio, second try"));
    CHECK_EQ(all[2].Name, before);
    CHECK_EQ(all[3].Name, std::string("Broken"));
    CHECK(!all[3].Read);

    for (size_t index = 0; index < 3; index++)
    {
        MCTest::Scope entry(all[index].Name);
        const MCSaves::MCSave& save = all[index];
        REQUIRE(save.Read);
        CHECK(save.Campaign == MCSaves::MCCampaign::Original);
        CHECK_EQ(save.Operation, 1);
        CHECK_EQ(save.Mission, 1);
        CHECK_EQ(save.OperationName, std::string("Beachhead"));
        CHECK_EQ(save.MissionName, std::string("Liberate work camps"));
        CHECK_EQ(save.Scenario, std::string("mis0101"));
        CHECK(save.InUserFolder);
    }

    CHECK(all[0].When == MCSaves::MCWhen::After);
    CHECK(all[1].When == MCSaves::MCWhen::Named);
    CHECK(all[2].When == MCSaves::MCWhen::Before);
    CHECK_EQ(all[1].ResourcePoints, all[2].ResourcePoints + 500);

    // The newest that can be read, of any campaign or one; none of a campaign with none.
    REQUIRE(saves.Latest().has_value());
    CHECK_EQ(saves.Latest()->get().Name, after);
    CHECK(!saves.Latest(MCSaves::MCCampaign::Expansion).has_value());
    CHECK_EQ(saves.Of(MCSaves::MCCampaign::Original).size(), size_t{4});
    // The unreadable one is listed in every campaign, so it can be deleted.
    CHECK_EQ(saves.Of(MCSaves::MCCampaign::Expansion).size(), size_t{1});
    CHECK(saves.Find("kaio, SECOND try").has_value());

    // Deleted: gone from the disk and the list.
    CHECK(saves.Delete("Broken"));
    CHECK(!saves.Find("Broken").has_value());
    CHECK(!FileExists(GamePath(SavePath, "Broken", ".sav")));

    // Written: the default name is the game's first free one; a write over a name replaces it.
    const std::optional<std::string> free = MCSaves::FreeName();
    REQUIRE(free.has_value());
    CHECK_EQ(*free, MCFormatPrintf(LoadGameString(0x37c, 0x95).c_str(), 0));
    CHECK(saves.Write(*free) == MCSaves::MCWritten::Saved);
    REQUIRE(saves.Find(*free).has_value());
    CHECK(saves.Find(*free)->get().When == MCSaves::MCWhen::Named);
    CHECK_EQ(saves.Latest()->get().Name, *free);
    CHECK(MCSaves::FreeName() != free);
}

/// <summary>
/// OB-200 (fixed): a save written over another (SAVE GAME's OVERWRITE, the game's own before and after each mission) is
/// packed in memory, written beside it and renamed over it once it's all on the disk, so the old save stays whole while
/// it's written, and one that fails partway leaves it as it was. Port-only (Redux HD, the WIP 15 review's Other 3):
/// beside it under a name of its own, its shop in memory, so another copy of the game saving under that name at the
/// same time keeps its own (release 9 shared NAME.sav.tmp and NAME.pur, and either could pack the other's shop).
/// </summary>
TEST_CASE_ISOLATED("game: a save written over another keeps the old one whole until it's on the disk, and one that "
                   "fails keeps it")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    Settle();
    NewCampaign();
    Settle();
    const std::string before = MCFormatPrintf(LoadGameString(PortArthurBefore, SaveNameLength).c_str(), 1, 1);
    const std::string file = GamePath(SavePath, before, ".sav");
    REQUIRE_EQ(MCLogistics::SaveCampaign(before), 0);
    const std::vector<uint8_t> first = FileBytes(file);
    // Another copy's files under the names release 9 shared, as they would be while it saves under the same name.
    const std::string othersBeside = file + ".tmp";
    const std::string othersShop = GamePath(SavePath, before, ".pur");
    constexpr std::string_view OthersBytes = "another copy's";
    PutFile(othersBeside, OthersBytes);
    PutFile(othersShop, OthersBytes);
    REQUIRE(!first.empty());
    REQUIRE(MCSaves::ReadSettings(file).has_value());
    const uint32_t points = MCSaves::ReadSettings(file)->ResourcePoints;
    constexpr int32_t MorePoints = 500;

    // Written again with more points: as each packet is packed, the old save is all there; nothing is left beside it
    // after, and the other copy's files are as they were.
    ResourcePoints += MorePoints;
    int32_t packets = 0;
    bool whole = true;
    MCMissionLogisticsBridge::SetPacketCheck(
        [&](int32_t)
        {
            packets++;
            whole = whole && FileBytes(file) == first;
            return true;
        });
    CHECK_EQ(MCLogistics::SaveCampaign(before), 0);
    MCMissionLogisticsBridge::SetPacketCheck({});
    CHECK(packets > 2);
    CHECK(whole);
    CHECK(LeftBeside(file).empty());
    CHECK(FileBytes(othersBeside) == BytesOf(OthersBytes));
    CHECK(FileBytes(othersShop) == BytesOf(OthersBytes));
    REQUIRE(MCSaves::ReadSettings(file).has_value());
    CHECK_EQ(MCSaves::ReadSettings(file)->ResourcePoints, points + MorePoints);

    // A write that comes up short partway (a failing drive), in the game's own save and in SAVE GAME's: refused, the
    // save as it was, nothing left beside it, and the list naming only the save.
    const std::vector<uint8_t> second = FileBytes(file);
    ResourcePoints += MorePoints;
    constexpr int32_t FailingPacket = 2;
    MCMissionLogisticsBridge::SetPacketCheck([](int32_t packet) { return packet < FailingPacket; });
    CHECK(MCLogistics::SaveCampaign(before) != 0);
    CHECK(MCSaves::Game().Write(before) == MCSaves::MCWritten::Failed);
    MCMissionLogisticsBridge::SetPacketCheck({});
    CHECK(FileBytes(file) == second);
    CHECK(LeftBeside(file).empty());
    REQUIRE(MCSaves::ReadSettings(file).has_value());
    CHECK_EQ(MCSaves::ReadSettings(file)->ResourcePoints, points + MorePoints);
    CHECK(FileBytes(othersBeside) == BytesOf(OthersBytes));
    REQUIRE(std::filesystem::remove(MCFileSystem::ResolveWrite(othersBeside)));
    REQUIRE(std::filesystem::remove(MCFileSystem::ResolveWrite(othersShop)));
    MCSaves::Game().Refresh();
    REQUIRE_EQ(MCSaves::Game().All().size(), size_t{1});
    CHECK_EQ(MCSaves::Game().All()[0].Name, before);
}

#if !defined(_WIN32)
/// <summary>
/// OB-200 (fixed): a save whose file comes up short as it's written (here a full disk: no file past a few bytes) is
/// refused, the old save as it was and nothing left beside it. Release 9 packed what it got, said "Game saved." and
/// the save then listed by its name alone. Mac only (MCFileSizeLimit).
/// </summary>
TEST_CASE_ISOLATED("game: a save whose file comes up short as it's written is refused, the old one kept")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    Settle();
    NewCampaign();
    Settle();
    const std::string before = MCFormatPrintf(LoadGameString(PortArthurBefore, SaveNameLength).c_str(), 1, 1);
    const std::string file = GamePath(SavePath, before, ".sav");
    REQUIRE_EQ(MCLogistics::SaveCampaign(before), 0);
    const std::vector<uint8_t> first = FileBytes(file);
    REQUIRE(!first.empty());
    constexpr int32_t MorePoints = 500;
    ResourcePoints += MorePoints;

    constexpr rlim_t FullAt = 64;
    int32_t result = 0;

    {
        const MCFileSizeLimit full(FullAt);
        REQUIRE(full.Set());
        result = MCLogistics::SaveCampaign(before);
    }

    CHECK(result != 0);
    CHECK(FileBytes(file) == first);
    CHECK(LeftBeside(file).empty());
    REQUIRE(MCSaves::ReadSettings(file).has_value());
}
#endif

/// <summary>
/// OB-270 (fixed): a save with a MechWarrior's profile's name (tpak0, tpak1 ...) loads: its campaign file is made under
/// a name of its own. The original made it under the save's name, so that profile took its place, and the save, called
/// made, didn't load.
/// </summary>
TEST_CASE_ISOLATED("game: a save named as a MechWarrior's profile (tpak0) loads")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    Settle();
    NewCampaign();
    Settle();
    constexpr int32_t MorePoints = 500;
    ResourcePoints += MorePoints;
    const uint32_t points = static_cast<uint32_t>(ResourcePoints);

    for (const std::string_view name : {"tpak0", "tpak1"})
    {
        MCTest::Scope entry(name);
        CHECK(MCSaves::Game().Write(name) == MCSaves::MCWritten::Saved);
        const std::optional<MCSaves::MCSettings> read = MCSaves::ReadSettings(GamePath(SavePath, name, ".sav"));
        REQUIRE(read.has_value());
        CHECK_EQ(read->ResourcePoints, points);
        CHECK_EQ(GlobalLog()->LoadCampaign(name, ".sav", false, true), 0);
    }
}

/// <summary>
/// Port-only (Redux HD): the saves list reads a save again only once its file changes (its size or time), and a look
/// off the game's thread (MCSaves::Look) leaves the list as it was until it's taken in (MCSaves::Update).
/// </summary>
TEST_CASE_ISOLATED("game: the saves list reads again only the saves that changed, and a look off the game's thread "
                   "shows once taken in")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    Settle();
    NewCampaign();
    Settle();
    constexpr std::array<std::string_view, 3> Names = {"Kaio", "Kaio, second try", "Kaio, third try"};
    constexpr uint32_t MorePoints = 500;

    for (size_t index = 0; index < Names.size(); index++)
    {
        REQUIRE_EQ(MCLogistics::SaveCampaign(Names[index]), 0);
        SetSavedAgo(Names[index], static_cast<int64_t>(Names.size() - index) * SecondsPerHour);
    }

    MCSaves& saves = MCSaves::Game();
    saves.Refresh();
    REQUIRE_EQ(saves.All().size(), Names.size());
    const uint64_t reads = saves.ReadCount();
    const uint64_t revision = saves.Revision();

    // Looked at again, nothing changed: none read, the list as it was.
    saves.Refresh();
    CHECK_EQ(saves.ReadCount(), reads);
    CHECK_EQ(saves.Revision(), revision);

    // One save written again, with more points and an older time: it alone read, the list newest first again.
    ResourcePoints += MorePoints;
    REQUIRE_EQ(MCLogistics::SaveCampaign(Names[2]), 0);
    SetSavedAgo(Names[2], static_cast<int64_t>(Names.size() + 1) * SecondsPerHour);
    saves.Refresh();
    CHECK_EQ(saves.ReadCount(), reads + 1);
    CHECK(saves.Revision() > revision);
    REQUIRE_EQ(saves.All().size(), Names.size());
    CHECK_EQ(saves.All().front().Name, std::string(Names[1]));
    CHECK_EQ(saves.All().back().Name, std::string(Names[2]));
    CHECK_EQ(saves.All().back().ResourcePoints, saves.All().front().ResourcePoints + MorePoints);

    // A save written behind the list's back (as the game's own is, as a mission begins), looked at off the game's
    // thread: the list as it was until the look is taken in, then the save in it, newest, read once.
    constexpr std::string_view Behind = "Kaio, fourth try";
    const uint64_t looked = saves.Revision();
    const uint64_t readsBefore = saves.ReadCount();
    REQUIRE_EQ(MCLogistics::SaveCampaign(Behind), 0);
    saves.Look();
    CHECK(saves.Looking());
    CHECK(!saves.Find(Behind).has_value());
    CHECK_EQ(saves.Revision(), looked);
    REQUIRE(LookTakenIn());
    REQUIRE(saves.Find(Behind).has_value());
    CHECK_EQ(saves.All().front().Name, std::string(Behind));
    CHECK_EQ(saves.ReadCount(), readsBefore + 1);
    CHECK(saves.Revision() > looked);

    // Deleted behind its back: gone once a look finds it, nothing read.
    REQUIRE(MCFileSystem::RemoveFile(GamePath(SavePath, Names[0], ".sav")));
    saves.Look();
    REQUIRE(LookTakenIn());
    CHECK(!saves.Find(Names[0]).has_value());
    CHECK_EQ(saves.All().size(), Names.size());
    CHECK_EQ(saves.ReadCount(), readsBefore + 1);
}

#if !defined(_WIN32)
/// <summary>
/// Port-only (Redux HD): on the Mac a save's file can be renamed with a backslash in its name ("\Kaio.sav"), which
/// the game's paths read as a folder's mark, naming Kaio.sav: it's left off the list, and DELETE refuses its name, so
/// Kaio's save stays. (Windows takes no backslash in a file's name.)
/// </summary>
TEST_CASE_ISOLATED("game: a save renamed on the Mac with a backslash in its name is left off, and DELETE leaves the "
                   "save its name reads as")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    Settle();
    NewCampaign();
    Settle();
    constexpr std::string_view Kaio = "Kaio";
    constexpr std::string_view Renamed = "\\Kaio";
    REQUIRE_EQ(MCLogistics::SaveCampaign(Kaio), 0);
    const std::filesystem::path kaio = MCFileSystem::Resolve(GamePath(SavePath, Kaio, ".sav"));
    const std::filesystem::path renamed = kaio.parent_path() / (std::string(Renamed) + ".sav");
    std::error_code error;
    std::filesystem::copy_file(kaio, renamed, error);
    REQUIRE(!error);

    MCSaves& saves = MCSaves::Game();
    saves.Refresh();
    REQUIRE_EQ(saves.All().size(), size_t{1});
    CHECK_EQ(saves.All()[0].Name, std::string(Kaio));
    CHECK(!saves.Find(Renamed).has_value());
    CHECK(!saves.Delete(Renamed));
    CHECK(std::filesystem::exists(kaio));
    CHECK(std::filesystem::exists(renamed));
    CHECK(saves.Find(Kaio).has_value());
}
#endif

/// <summary>
/// OB-201 (fixed): a save's file is read only up to 16 MB, far over any the game writes: a longer one (damaged, or
/// made up) is refused before its checksum is read, which copied the whole file first. The test's is a real save made
/// longer with zeros and its checksum made right again, which reads whole without the limit.
/// </summary>
TEST_CASE_ISOLATED("game: a save's file longer than any the game writes is refused before it's read")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    Settle();
    NewCampaign();
    Settle();
    constexpr std::string_view Long = "Kaio, made long";
    constexpr std::uintmax_t MostSaveFile = 16 << 20;
    constexpr size_t SumAt = 0;
    constexpr size_t WordBytes = sizeof(int32_t);
    REQUIRE_EQ(MCLogistics::SaveCampaign(Long), 0);
    const std::string file = GamePath(SavePath, Long, ".sav");
    const std::filesystem::path path = MCFileSystem::Resolve(file);
    const std::vector<uint8_t> bytes = FileBytes(file);
    REQUIRE(bytes.size() > 3 * WordBytes);
    REQUIRE(MCSaves::ReadSettings(file).has_value());

    // Zeros to past the limit (a sparse file), and the checksum as MCPacketFile sums it: every byte after it but the
    // file's last word, so the old last word now counts.
    std::error_code error;
    std::filesystem::resize_file(path, MostSaveFile + 1, error);
    REQUIRE(!error);
    uint32_t sum = 0;

    for (size_t index = WordBytes; index < bytes.size(); index++)
    {
        sum += bytes[index];
    }

    {
        std::fstream out(path, std::ios::binary | std::ios::in | std::ios::out);
        out.seekp(SumAt);
        out.write(reinterpret_cast<const char*>(&sum), WordBytes);
        REQUIRE(out.good());
    }

    // Listed by its name, unread; the campaign load refuses it (asserting, as on any save it can't open).
    CHECK(!MCSaves::ReadSettings(file).has_value());
    MCSaves::Game().Refresh();
    REQUIRE(MCSaves::Game().Find(Long).has_value());
    CHECK(!MCSaves::Game().Find(Long)->get().Read);
    {
        MCTest::ExpectAssert expected("campaign file NOT Valid", 1);
        CHECK(GlobalLog()->LoadCampaign(Long, ".sav", false, true) != 0);
    }
}

namespace
{
    constexpr float FlowFrame = 1.0f / 60.0f;
    constexpr int32_t MostChangeFrames = 600;

    /// <summary>Frames until the change of screen running (and one queued behind it) is done.</summary>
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

    /// <summary>The id of what has the keys' focus on <paramref name="screen"/>'s layer; empty for none.</summary>
    std::string FocusedId(const MCRmlScreen& screen)
    {
        const Rml::Element* focus = screen.Layer().Context().GetFocusElement();
        return focus != nullptr ? focus->GetId() : std::string();
    }

    /// <summary>The row of <paramref name="screen"/>'s list with the keys' focus; -1 for none.</summary>
    int FocusedRow(const MCRmlScreen& screen)
    {
        const std::vector<Rml::Element*> rows = MCTestGuest::RowsOf(screen);
        const auto found = std::ranges::find(rows, screen.Layer().Context().GetFocusElement());
        return found != rows.end() ? static_cast<int>(found - rows.begin()) : -1;
    }

    /// <summary>The hint line's keys on <paramref name="screen"/>, as "Esc Cancel" each, joined by commas.</summary>
    std::string KeysText(const MCRmlScreen& screen)
    {
        std::string text;

        for (const MCRmlKeyHint& hint : screen.Keys)
        {
            text += std::format("{}{} {}", text.empty() ? "" : ", ", hint.Key, hint.Does);
        }

        return text;
    }

    /// <summary>The campaign's first mission saved as the game names its own before it, and by a player's name.</summary>
    std::pair<std::string, std::string> SaveFirstMission()
    {
        const std::string before = MCFormatPrintf(LoadGameString(PortArthurBefore, SaveNameLength).c_str(), 1, 1);
        const std::string named = "Kaio, second try";
        REQUIRE_EQ(MCLogistics::SaveCampaign(before), 0);
        ResourcePoints += 500;
        REQUIRE_EQ(MCLogistics::SaveCampaign(named), 0);
        SetSavedAgo(before, 2 * SecondsPerHour);
        SetSavedAgo(named, SecondsPerHour);
        return {before, named};
    }
}

/// <summary>
/// The main menu's LOAD GAME opens the remade screen over it: every campaign's saves newest first, the newest picked
/// with its facts and its mission's map; Q and E change the campaign shown; Escape goes back; LOAD plays the picked save,
/// its briefing up and LOAD GAME given way to it.
/// </summary>
TEST_CASE_ISOLATED("game: LOAD GAME lists the saves, picks the newest and loads it into its briefing")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    RunWhileChanging();
    NewCampaign();
    RunWhileChanging();
    const auto [before, named] = SaveFirstMission();
    MCMenuScreens::LeaveCampaign();
    RunWhileChanging();
    REQUIRE_EQ(MCScreenFlow::StackText(), std::string("main"));

    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Load()));
    RunWhileChanging();
    REQUIRE(MCSavesMenu::Screen().has_value());
    MCSavesScreen& screen = MCSavesMenu::Screen()->get();
    CHECK(screen.Shown());
    CHECK(screen.Mode() == MCSavesScreen::MCMode::Load);
    CHECK_EQ(MCScreenFlow::StackText(), std::string("main > load"));
    REQUIRE_EQ(screen.Rows().size(), size_t{2});
    CHECK_EQ(screen.Rows()[0].Mission, named);
    CHECK_EQ(screen.Rows()[0].When, std::string("Named"));
    CHECK_EQ(screen.Rows()[1].Mission, std::string("Liberate work camps"));
    CHECK_EQ(screen.Rows()[1].When, std::string("Before"));
    CHECK_EQ(screen.Rows()[1].Campaign, std::string("Original"));
    CHECK_EQ(screen.Picked(), 0);
    CHECK_EQ(screen.MapSource(), std::string("map:mis0101"));
    CHECK(!screen.Campaign().has_value());

    // E: the original campaign's (both), again: the expansion's (none), Q twice back to ALL.
    MCScreenInput::RealKey(SDL_SCANCODE_E);
    MCTestGame::RunFrame(FlowFrame);
    CHECK(screen.Campaign() == MCSaves::MCCampaign::Original);
    CHECK_EQ(screen.Rows().size(), size_t{2});
    MCScreenInput::RealKey(SDL_SCANCODE_E);
    MCTestGame::RunFrame(FlowFrame);
    CHECK(screen.Campaign() == MCSaves::MCCampaign::Expansion);
    CHECK(screen.Rows().empty());
    CHECK_EQ(screen.Picked(), -1);
    MCScreenInput::RealKey(SDL_SCANCODE_Q);
    MCScreenInput::RealKey(SDL_SCANCODE_Q);
    MCTestGame::RunFrame(FlowFrame);
    CHECK(!screen.Campaign().has_value());
    CHECK_EQ(screen.Picked(), 0);
    CHECK_EQ(FocusedRow(screen), screen.Picked());

    // Escape: the main menu again.
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    RunWhileChanging();
    CHECK(!screen.Shown());
    CHECK(MCMenuScreens::Top() == MCMenuScreens::Main());
    CHECK_EQ(MCScreenFlow::StackText(), std::string("main"));

    // LOAD the game's own save (Down to the second row, then Enter): its briefing, the stack the main menu and the
    // campaign.
    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Load()));
    RunWhileChanging();
    CHECK_EQ(screen.Picked(), 0);
    MCScreenInput::RealKey(SDL_SCANCODE_DOWN);
    MCTestGame::RunFrame(FlowFrame);
    CHECK_EQ(screen.PickedSave(), std::optional<std::string>(before));
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    RunWhileChanging();
    CHECK(!screen.Shown());
    CHECK(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
    CHECK_EQ(GlobalLog()->CurrentMission, 0);
    CHECK_EQ(MCScreenFlow::StackText(), std::string("main > campaign"));
}

namespace
{
    /// <summary>The scratch folders' group of LOAD GAME's tests.</summary>
    constexpr std::string_view LoadGroup = "mc_load_game_tests";

    /// <summary>A fan package's id and its campaign.json.</summary>
    struct MCFanManifest
    {
        std::string_view Id;
        std::string_view Text;
    };

    /// <summary>Two packages: one with an original and an expansion campaign, one with an original's alone.</summary>
    constexpr std::array<MCFanManifest, 2> FanManifests{{
        {"fan-pack", R"j({"id": "fan-pack", "name": "Fan Pack 2", "version": "2", "campaigns": [
            {"slot": "original", "name": "The Fan's Own", "credit": "A fan", "missions": 3},
            {"slot": "expansion", "name": "Raid", "credit": "Another fan", "missions": 2}]})j"},
        {"other-pack", R"j({"id": "other-pack", "name": "Other Pack 1.0", "version": "1.0", "campaigns": [
            {"slot": "original", "name": "Elsewhere", "credit": "Someone", "missions": 19}]})j"},
    }};

    /// <summary>
    /// For the scope's length, the game folder with fan campaigns got: a scratch folder linking each of the install's
    /// own entries but its Campaigns\, with a Campaigns\ of its own holding <paramref name="manifests"/>, made the game
    /// root; the install's again after. <see cref="Linked"/> false where links can't be made (Windows makes them only
    /// for administrators or in developer mode), the root left as it was.
    /// </summary>
    class MCFansGot
    {
    public:
        explicit MCFansGot(std::span<const MCFanManifest> manifests)
            : _Install(MCFileSystem::GameRoot()), _Folder(LoadGroup, "fans-got")
        {
            const std::string campaigns = MCMissionNames::Lowered(MCFanCampaign::Folder);

            for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(_Install))
            {
                if (MCMissionNames::Lowered(MCFileSystem::ToUtf8(entry.path().filename())) == campaigns)
                {
                    continue;
                }

                // A folder's link made as a folder's (Windows tells the two apart; a file's link to a folder opens nothing).
                std::error_code error;
                const std::filesystem::path link = _Folder.Path() / entry.path().filename();

                if (entry.is_directory(error))
                {
                    std::filesystem::create_directory_symlink(entry.path(), link, error);
                }
                else if (!error)
                {
                    std::filesystem::create_symlink(entry.path(), link, error);
                }

                if (error)
                {
                    std::cout << std::format("  LOAD GAME's fan campaigns: can't link {} ({}), not checked here\n",
                                             MCFileSystem::ToUtf8(entry.path()), error.message());
                    return;
                }
            }

            for (const MCFanManifest& manifest : manifests)
            {
                const std::filesystem::path package = _Folder.Path() / MCFileSystem::FromUtf8(MCFanCampaign::Folder) /
                                                      MCFileSystem::FromUtf8(manifest.Id);
                std::filesystem::create_directories(package);
                std::ofstream out(package / MCFileSystem::FromUtf8(MCFanCampaign::Manifest), std::ios::binary);
                out.write(manifest.Text.data(), static_cast<std::streamsize>(manifest.Text.size()));
                REQUIRE(out.good());
            }

            MCFileSystem::SetGameRoot(_Folder.Path());
            _Linked = true;
        }

        ~MCFansGot()
        {
            if (_Linked)
            {
                // SOLO MISSIONS' look, which reads the packages off the game's thread, done before they go.
                MCSoloMissions::Game().Settle();
                MCFileSystem::SetGameRoot(_Install);
            }
        }

        MCFansGot(const MCFansGot&) = delete;
        MCFansGot& operator=(const MCFansGot&) = delete;

        bool Linked() const { return _Linked; }

    private:
        std::filesystem::path _Install;
        MCScratchFolder _Folder;
        bool _Linked = false;
    };
}

/// <summary>
/// Port-only (SPEC-campaigns.md): with fan campaigns got, LOAD GAME's stepper in the switch's place (ALL, MechCommander
/// Gold's two, then each package's campaigns): Q and E step it as SOLO MISSIONS' sources, to its ends, where nothing
/// moves; back on a list with saves, the focus on its picked row.
/// </summary>
TEST_CASE_ISOLATED("game: LOAD GAME's Q and E step its campaigns with fan campaigns got, to the ends")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    RunWhileChanging();
    NewCampaign();
    RunWhileChanging();
    SaveFirstMission();
    MCMenuScreens::LeaveCampaign();
    RunWhileChanging();
    REQUIRE_EQ(MCScreenFlow::StackText(), std::string("main"));

    const MCFansGot fans(FanManifests);

    if (!fans.Linked())
    {
        return;
    }

    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Load()));
    RunWhileChanging();
    REQUIRE(MCSavesMenu::Screen().has_value());
    MCSavesScreen& screen = MCSavesMenu::Screen()->get();
    REQUIRE(screen.Shown());
    REQUIRE(MCTestGuest::ElementOf(screen, "which-fan") != nullptr);
    CHECK(MCTestGuest::ElementOf(screen, "which-fan")->IsVisible(true));
    CHECK(!MCTestGuest::ElementOf(screen, "which")->IsVisible(true));
    CHECK(!screen.Campaign().has_value());
    REQUIRE_EQ(screen.Rows().size(), size_t{2});
    CHECK_EQ(FocusedRow(screen), 0);

    // Q at ALL, its first: nothing moves.
    const auto press = [](SDL_Scancode key)
    {
        MCScreenInput::RealKey(key);
        MCTestGame::RunFrame(FlowFrame);
    };

    press(SDL_SCANCODE_Q);
    CHECK(!screen.Campaign().has_value());

    // E through them: the original campaign's (both saves), the expansion's, then the packages' (none of theirs).
    struct MCStep
    {
        MCSaves::MCCampaign Campaign;
        std::optional<std::string> Package;
        size_t Saves;
    };

    const std::array<MCStep, 5> steps{{
        {MCSaves::MCCampaign::Original, std::nullopt, 2},
        {MCSaves::MCCampaign::Expansion, std::nullopt, 0},
        {MCSaves::MCCampaign::Original, std::string(FanManifests[0].Id), 0},
        {MCSaves::MCCampaign::Expansion, std::string(FanManifests[0].Id), 0},
        {MCSaves::MCCampaign::Original, std::string(FanManifests[1].Id), 0},
    }};

    for (const MCStep& step : steps)
    {
        press(SDL_SCANCODE_E);
        CHECK(screen.Campaign() == step.Campaign);
        CHECK(screen.Package() == step.Package);
        CHECK_EQ(screen.Rows().size(), step.Saves);
    }

    // E at the last: nothing moves. Q back to the original campaign's: the focus on its newest, picked.
    press(SDL_SCANCODE_E);
    CHECK(screen.Package() == std::optional<std::string>(FanManifests[1].Id));

    for (size_t step = 0; step + 1 < steps.size(); step++)
    {
        press(SDL_SCANCODE_Q);
    }

    CHECK(screen.Campaign() == MCSaves::MCCampaign::Original);
    CHECK(!screen.Package().has_value());
    REQUIRE_EQ(screen.Rows().size(), size_t{2});
    CHECK_EQ(screen.Picked(), 0);
    CHECK_EQ(FocusedRow(screen), 0);
    press(SDL_SCANCODE_Q);
    CHECK(!screen.Campaign().has_value());
    CHECK_EQ(FocusedRow(screen), screen.Picked());

    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    RunWhileChanging();
    CHECK(!screen.Shown());
}

/// <summary>
/// Port-only (Redux HD): the main menu and CAMPAIGNS show the saves as known as they show, and look at them again off
/// the game's thread: a save put in the save folder meanwhile (copied in, or the game's own as a mission begins) shows
/// once the look finds it, a frame or so later.
/// </summary>
TEST_CASE_ISOLATED("game: the main menu shows the saves as known, then one put in meanwhile once a look finds it")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    RunWhileChanging();
    NewCampaign();
    RunWhileChanging();
    SaveFirstMission();

    // A save at the second mission, kept out of the save folder (another name) until the main menu shows.
    constexpr std::string_view Later = "Kaio, the second mission";
    GlobalLog()->CurrentMission = 1;
    REQUIRE_EQ(MCLogistics::SaveCampaign(Later), 0);
    GlobalLog()->CurrentMission = 0;
    const std::filesystem::path later = MCFileSystem::Resolve(GamePath(SavePath, Later, ".sav"));
    const std::filesystem::path aside = MCFileSystem::FromUtf8(MCFileSystem::ToUtf8(later) + ".aside");
    std::error_code error;
    std::filesystem::rename(later, aside, error);
    REQUIRE(!error);
    MCMenuScreens::LeaveCampaign();
    RunWhileChanging();
    REQUIRE_EQ(MCScreenFlow::StackText(), std::string("main"));

    // The main menu as a start of the game finds it (no campaign loaded): CONTINUE the newest save.
    GlobalLog()->CurrentMission = -1;
    MCMainMenuScreen& main = MCTestGuest::Panel(MCMainPanel::Main);
    main.Refresh();
    REQUIRE(LookTakenIn());
    MCTestGame::RunFrame(FlowFrame);
    const std::string first = "Original campaign · Operation 1, Mission 1";
    CHECK_EQ(main.ContinueLine(), first);

    // Put in, the main menu shown again: CONTINUE as known, the saves looked at off the game's thread.
    REQUIRE(LookTakenIn());
    std::filesystem::rename(aside, later, error);
    REQUIRE(!error);
    main.Refresh();
    CHECK(MCSaves::Game().Looking());
    CHECK_EQ(main.ContinueLine(), first);
    CHECK(!MCSaves::Game().Find(Later).has_value());

    // Frames until the look is taken in: CONTINUE the new save, CAMPAIGNS' too.
    for (int32_t frame = 0; frame < MostChangeFrames && MCSaves::Game().Looking(); frame++)
    {
        SDL_Delay(1);
        MCTestGame::RunFrame(FlowFrame);
    }

    MCTestGame::RunFrame(FlowFrame);
    CHECK(!MCSaves::Game().Looking());
    CHECK_EQ(main.ContinueLine(), "Original campaign · Operation 1, Mission 2");
    const MCMainMenuModel::MCCampaignList campaigns = MCMainMenuModel::Campaigns();
    REQUIRE(!campaigns.Campaigns.empty());
    CHECK_EQ(campaigns.Campaigns[0].Latest, std::string(Later));
}

/// <summary>
/// Port-only (Redux HD): the game's first main menu takes in the look at the save folder begun off the game's thread as
/// it was made (MCMainMenuScreens' "saves.look"), and doesn't look at the folder again on the game's thread for it.
/// </summary>
TEST_CASE_ISOLATED("game: the first main menu takes in the saves' look begun as it was made, the folder looked at once")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    REQUIRE(MCMainMenuScreens::MainOnTop());
    CHECK(MCSaves::Game().Revision() > 0);
    CHECK_EQ(MCSaves::Game().LookCount(), uint64_t{1});
}

/// <summary>
/// Port-only (Redux HD): LOAD GAME checks a save before it lets go of the campaign playing (the load empties its lists
/// as it begins, and a refused one leaves no campaign): a damaged one is refused, saying so, with the campaign as it
/// was, RETURN TO GAME back to it with what was done since its last save.
/// </summary>
TEST_CASE_ISOLATED("game: a damaged save's LOAD is refused with the campaign playing kept, RETURN TO GAME back to it")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    static constexpr std::array<std::string_view, 1> Damaged = {"Broken"};
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(Damaged); }));
    RunWhileChanging();
    NewCampaign();
    RunWhileChanging();
    const std::shared_ptr<MCLogistics> logistics = GlobalLog();
    const int32_t mission = logistics->CurrentMission;
    REQUIRE(mission >= 0);

    // Points come by since the campaign's last save: a load of its autosave would lose them.
    constexpr int32_t MorePoints = 500;
    ResourcePoints += MorePoints;
    const int32_t points = ResourcePoints;
    const size_t mechs = logistics->ForceMechList->Mechs.size();
    const size_t pilots = logistics->AssignedWarriorList->Warriors.size();
    REQUIRE(mechs > 0);

    // The main menu between missions, and LOAD GAME's LOAD of the damaged save: refused, saying so.
    logistics->SetUpMainScreen();
    RunWhileChanging();
    REQUIRE(MCMenuScreens::Top() == MCMenuScreens::Main());
    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Load()));
    RunWhileChanging();
    REQUIRE(MCSavesMenu::Screen().has_value());
    MCSavesScreen& load = MCSavesMenu::Screen()->get();
    const auto damaged = std::ranges::find(load.Saves(), std::string(Damaged[0]));
    REQUIRE(damaged != load.Saves().end());
    load.Pick(static_cast<int>(damaged - load.Saves().begin()));
    load.PressMain();
    RunWhileChanging();
    CHECK(load.Shown());
    REQUIRE(load.Dialog());
    CHECK(load.Dialog()->Shown());
    CHECK_EQ(load.Dialog()->Saying().Question, std::string(MCSavesMenu::RefusedText));

    // The campaign as it was.
    CHECK_EQ(logistics->CurrentMission, mission);
    CHECK_EQ(ResourcePoints, points);
    CHECK_EQ(logistics->ForceMechList->Mechs.size(), mechs);
    CHECK_EQ(logistics->AssignedWarriorList->Warriors.size(), pilots);

    // OK, then Escape: the main menu's RETURN TO GAME, back to the briefing as it was.
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    RunWhileChanging();
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    RunWhileChanging();
    REQUIRE(MCMenuScreens::Top() == MCMenuScreens::Main());
    CHECK(MCRemadeTest::Visible(MCTestGuest::Panel(MCMainPanel::Main), "return"));
    MCScreenFlow::Via("return to game", ReturnToGame)();
    RunWhileChanging();
    CHECK(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
    CHECK_EQ(logistics->CurrentMission, mission);
    CHECK_EQ(ResourcePoints, points);
    CHECK_EQ(logistics->ForceMechList->Mechs.size(), mechs);
}

namespace
{
    /// <summary>Sets when the save <paramref name="name"/> was written to <paramref name="at"/> (as SDL tells time).</summary>
    void SetSavedAt(std::string_view name, SDL_Time at)
    {
        SDL_Time now = 0;
        REQUIRE(SDL_GetCurrentTime(&now));
        const std::filesystem::path file = MCFileSystem::Resolve(GamePath(SavePath, name, ".sav"));
        std::filesystem::last_write_time(file,
                                         std::filesystem::file_time_type::clock::now() +
                                             std::chrono::duration_cast<std::filesystem::file_time_type::duration>(
                                                 std::chrono::nanoseconds(at - now)));
    }

    /// <summary>
    /// The window's picture now, its hash named by <paramref name="what"/> and its size ("load 640x480: 0x..."), saved
    /// with <c>--shots</c>.
    /// </summary>
    std::string DrawnWindow(MCDisplay& display, std::string_view what)
    {
        constexpr int32_t SettleFrames = 4;

        for (int32_t frame = 0; frame < SettleFrames; frame++)
        {
            MCTestGame::RunFrame(FlowFrame);
        }

        const auto window = display.ReadWindow();
        REQUIRE(window.has_value());

        if (const std::optional<std::filesystem::path> path =
                MCMenusPictures::ShotPath(std::format("saves_{}_{}x{}", what, window->Width, window->Height));
            path.has_value())
        {
            REQUIRE(display.SaveWindowScreenshot(*path).has_value());
        }

        return std::format("{} {}x{}: {:#010x}", what, window->Width, window->Height,
                           MCMenusPictures::PictureHash(*window));
    }
}

/// <summary>
/// LOAD GAME, DELETE's question over it and SAVE GAME over the game on the software renderer, the whole window at
/// 640x480, 1280x720 and 1280x1024 (the 1998 briefing map among it), the hashes recorded: the Mac's and Windows' alike
/// with the game's data. Its saves' times are fixed against today's noon, so their dates read the same every day.
/// The main menu's painting is under them at 640x480; at the larger two the software path draws the stone in its place
/// (the GPU's has the painting), its own question, so their pictures are recorded as it draws them now.
/// With <c>--shots</c> each is saved.
/// </summary>
TEST_CASE_ISOLATED("game: LOAD GAME, its DELETE question and SAVE GAME draw the same on every machine")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    GRenderer = static_cast<int>(MCRendererKind::Software);
    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    const std::shared_ptr<MCDisplay> display = MCInput::Display();
    REQUIRE(display != nullptr);
    REQUIRE(display->RendererKind() == MCRendererKind::Software);
    RunWhileChanging();
    NewCampaign();
    RunWhileChanging();

    // Three saves: the game's before and after the first mission, and one the player named, today and yesterday.
    const SDL_Time noon = TodaysNoon();
    MCSaves::Game().SetClock([noon] { return noon; });
    const std::string before = MCFormatPrintf(LoadGameString(PortArthurBefore, SaveNameLength).c_str(), 1, 1);
    const std::string after = MCFormatPrintf(LoadGameString(PortArthurAfter, SaveNameLength).c_str(), 1, 1);
    REQUIRE_EQ(MCLogistics::SaveCampaign(before), 0);
    REQUIRE_EQ(MCLogistics::SaveCampaign("Kaio, second try"), 0);
    ResourcePoints += 2250;
    REQUIRE_EQ(MCLogistics::SaveCampaign(after), 0);
    SetSavedAt(after, noon - SecondsPerHour * NanosecondsPerSecond);
    SetSavedAt(before, noon - 2 * SecondsPerHour * NanosecondsPerSecond);
    SetSavedAt("Kaio, second try", noon - (SecondsPerDay - SecondsPerHour) * NanosecondsPerSecond);
    MCMenuScreens::LeaveCampaign();
    RunWhileChanging();

    // On LOAD GAME from the main menu, and its DELETE's question; then SAVE GAME, opened between missions.
    struct MCDrawn
    {
        std::string_view What;
        std::array<uint32_t, MCMenusPictures::FrameWindows.size()> Hashes;
    };

    constexpr std::array<MCDrawn, 3> Drawn = {{
        {"load", {0x0ecd4154, 0x9a1ea64d, 0x127ea482}},
        {"delete", {0x071b5f91, 0x61aa6558, 0xa29fdaa9}},
        {"save", {0x87193fe8, 0x9d88c4cf, 0x94b9fa16}},
    }};

    const auto drawEach = [&display](const MCDrawn& drawn)
    {
        for (size_t i = 0; i < MCMenusPictures::FrameWindows.size(); i++)
        {
            const MCMenusPictures::MCWindowSize& size = MCMenusPictures::FrameWindows[i];
            REQUIRE(MCMenusPictures::SetWindowPixels(*display, size.Width, size.Height));
            CHECK_EQ(DrawnWindow(*display, drawn.What),
                     std::format("{} {}x{}: {:#010x}", drawn.What, size.Width, size.Height, drawn.Hashes[i]));
        }
    };

    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Load()));
    RunWhileChanging();
    REQUIRE(MCSavesMenu::Screen().has_value());
    MCSavesScreen& screen = MCSavesMenu::Screen()->get();
    drawEach(Drawn[0]);
    screen.PressDelete();
    REQUIRE(screen.Dialog());
    CHECK(screen.Dialog()->Shown());
    CHECK_EQ(screen.Dialog()->Saying().Question, std::string(MCSavesMenu::DeleteQuestion));
    CHECK_EQ(screen.Dialog()->Saying().First, std::string("Operation 1, Mission 1: Liberate work camps."));
    CHECK_EQ(screen.Dialog()->Saying().Second, std::string("Saved after the mission, today at 11:00."));
    drawEach(Drawn[1]);
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    MCTestGame::RunFrame(FlowFrame);
    CHECK(!screen.Dialog()->Shown());
    CHECK(screen.Shown());
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    RunWhileChanging();

    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Save()));
    RunWhileChanging();
    CHECK(screen.Shown());
    CHECK(screen.Mode() == MCSavesScreen::MCMode::Save);
    drawEach(Drawn[2]);
}

/// <summary>
/// LOAD GAME, its DELETE question and SAVE GAME at every window the players' reports name, with the longest names
/// they show (the campaigns' longest mission's, a player's longest name): every element inside the
/// window, no two siblings overlapping, no text spilling or cut (MCRmlChecks::BoxProblems); every text at least 8
/// units high, at its contrast (MCRmlChecks::Illegible).
/// </summary>
TEST_CASE_ISOLATED("game: LOAD GAME and SAVE GAME lay out and read at every window the players' reports name")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    RunWhileChanging();
    NewCampaign();
    RunWhileChanging();

    // The saves named as the game names its own for the original's longest mission's (operation 4, mission 6) and a
    // player's save under the longest name the box takes.
    constexpr int32_t LongestOperation = 4;
    constexpr int32_t LongestMission = 6;
    const std::string longest =
        MCFormatPrintf(LoadGameString(PortArthurBefore, SaveNameLength).c_str(), LongestOperation, LongestMission);
    const std::string longestName(31, 'W');
    REQUIRE_EQ(MCLogistics::SaveCampaign(longest), 0);
    REQUIRE_EQ(MCLogistics::SaveCampaign(longestName), 0);
    MCMenuScreens::LeaveCampaign();
    RunWhileChanging();

    const auto check = [](std::string_view what)
    {
        REQUIRE(MCRmlMenus::Running().has_value());
        MCRmlMenus& menus = MCRmlMenus::Running()->get();

        for (const MCMenusPictures::MCWindowSize& window : MCMenusPictures::PlayersWindows)
        {
            menus.SetWindow(window.Width, window.Height);
            menus.Frame();
            const float unit = MCRmlMenus::MenusUnit(window.Width, window.Height);
            const std::string where = std::format("{} {}x{}: ", what, window.Width, window.Height);
            CHECK_EQ(where + MCRmlChecks::BoxProblems(menus.Menus().Context()), where);
            CHECK_EQ(where + MCRmlChecks::Illegible(menus.Menus().Context(), unit), where);
            CHECK_EQ(where + MCRmlChecks::RhythmProblems(menus.Menus().Context(), unit), where);
        }
    };

    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Load()));
    RunWhileChanging();
    REQUIRE(MCSavesMenu::Screen().has_value());
    MCSavesScreen& screen = MCSavesMenu::Screen()->get();
    REQUIRE_EQ(screen.Rows().size(), size_t{2});
    const auto row = std::ranges::find_if(screen.Rows(), [](const MCSavesScreen::MCRow& shown)
                                          { return shown.Mission == "Destroy Smoke Jaguar orbital guns"; });
    REQUIRE(row != screen.Rows().end());
    screen.Pick(static_cast<int>(row - screen.Rows().begin()));
    check("load");
    screen.PressDelete();
    check("delete");
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    RunWhileChanging();

    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Save()));
    RunWhileChanging();
    screen.Pick(0);
    check("save");
}

namespace
{
    /// <summary>Types <paramref name="text"/> as the keyboard does, into what has the focus.</summary>
    void TypeText(const char* text)
    {
        SDL_Event typed{};
        typed.type = SDL_EVENT_TEXT_INPUT;
        typed.text.windowID = SDL_GetWindowID(&MCInput::Display()->Window());
        typed.text.text = text;
        MCInput::HandleEvent(typed);
        MCTestGame::RunFrame(FlowFrame);
    }

    /// <summary>The longest SAVE's write is waited for (its own thread's, in real time).</summary>
    constexpr std::chrono::seconds MostWriteWait{10};

    /// <summary>
    /// Frames run until SAVE's write (begun by the press just made, its disk's work off the game's thread) has ended and
    /// <paramref name="screen"/> says how it went.
    /// </summary>
    void WhileWriting(const MCSavesScreen& screen)
    {
        const auto start = std::chrono::steady_clock::now();

        while (screen.Writing() && std::chrono::steady_clock::now() - start < MostWriteWait)
        {
            MCTestGame::RunFrame(FlowFrame);
        }

        REQUIRE(!screen.Writing());
    }
}

/// <summary>
/// SAVE GAME, opened between missions: the first free default name typed, Enter in it saves, "Game saved." closes
/// itself after 3 seconds back to the campaign; a save picked puts its name in the box and SAVE asks before writing
/// over it; a name no file can have, and a full disk, each say so. LOAD GAME's DELETE asks, then deletes the save and
/// picks the next; Escape keeps it.
/// </summary>
TEST_CASE_ISOLATED("game: SAVE GAME saves under the name typed, asks before writing over one, and says why one fails")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    RunWhileChanging();
    NewCampaign();
    RunWhileChanging();
    MCMenuScreens::LeaveCampaign();
    RunWhileChanging();
    double clock = 0.0;
    MCRmlFlow::Menus().SetClock([&clock] { return clock; });

    // The default name, saved by Enter in it: "Game saved.", gone by itself 3 seconds on, the campaign again.
    const std::string first = MCFormatPrintf(LoadGameString(0x37c, 0x95).c_str(), 0);
    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Save()));
    RunWhileChanging();
    REQUIRE(MCSavesMenu::Screen().has_value());
    MCSavesScreen& screen = MCSavesMenu::Screen()->get();
    CHECK(screen.Mode() == MCSavesScreen::MCMode::Save);
    CHECK_EQ(screen.Name(), first);
    CHECK_EQ(screen.Picked(), -1);
    CHECK_EQ(MCScreenFlow::StackText(), std::string("main > save"));
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    WhileWriting(screen);
    REQUIRE(screen.Dialog());
    CHECK(screen.Dialog()->Shown());
    CHECK_EQ(screen.Dialog()->Saying().Question, std::string(MCSavesMenu::SavedText));
    CHECK(FileExists(GamePath(SavePath, first, ".sav")));
    REQUIRE_EQ(screen.Saves().size(), size_t{1});
    clock += MCSavesMenu::SavedSeconds + 0.1;
    MCTestGame::RunFrame(FlowFrame);
    RunWhileChanging();
    CHECK(!screen.Dialog()->Shown());
    CHECK(!screen.Shown());
    CHECK(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
    CHECK_EQ(MCScreenFlow::StackText(), std::string("main > campaign"));

    // Again: the next free name; the save picked fills the box, and SAVE asks before writing over it.
    MCMenuScreens::LeaveCampaign();
    RunWhileChanging();
    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Save()));
    RunWhileChanging();
    CHECK_EQ(screen.Name(), MCFormatPrintf(LoadGameString(0x37c, 0x95).c_str(), 1));
    screen.Pick(0);
    CHECK_EQ(screen.Name(), first);
    screen.PressMain();
    CHECK(screen.Dialog()->Shown());
    CHECK_EQ(screen.Dialog()->Saying().Question, std::string(MCSavesMenu::OverwriteQuestion));
    CHECK(screen.Dialog()->Saying().Asks);
    // Escape keeps it; so does Enter in NAME then Enter again, the question opening on CANCEL; asked again, OVERWRITE
    // writes it.
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    CHECK(!screen.Dialog()->Shown());
    CHECK(screen.Shown());
    SetSavedAgo(first, SecondsPerHour);
    MCSaves::Game().Refresh();
    const SDL_Time written = MCSaves::Game().Find(first)->get().Saved;
    CHECK_EQ(FocusedId(screen), std::string("name"));
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    REQUIRE(screen.Dialog()->Shown());
    CHECK_EQ(screen.Dialog()->Saying().Question, std::string(MCSavesMenu::OverwriteQuestion));
    CHECK_EQ(FocusedId(*screen.Dialog()), std::string("cancel"));
    CHECK_EQ(KeysText(*screen.Dialog()), std::string("Esc Cancel"));
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    CHECK(!screen.Dialog()->Shown());
    CHECK(screen.Shown());
    MCSaves::Game().Refresh();
    // Not written again: its time as it was, to the second (MCSaves reads a file's time through the file clock's and
    // the system clock's now, a microsecond or so apart from one read to the next; written again it'd be an hour on).
    constexpr SDL_Time ReadBackSlack = SDL_NS_PER_SECOND;
    CHECK(std::llabs(MCSaves::Game().Find(first)->get().Saved - written) < ReadBackSlack);
    screen.PressMain();
    screen.Dialog()->Answer();
    WhileWriting(screen);
    CHECK_EQ(screen.Dialog()->Saying().Question, std::string(MCSavesMenu::SavedText));
    CHECK_EQ(screen.Saves().size(), size_t{1});

    // OK at once (not waiting): the campaign.
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    RunWhileChanging();
    CHECK(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));

    // A name no file can have, then a full disk: each says why, and SAVE GAME stays.
    MCMenuScreens::LeaveCampaign();
    RunWhileChanging();
    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Save()));
    RunWhileChanging();
    TypeText("/");
    CHECK(screen.Name().find('/') != std::string::npos);
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    CHECK_EQ(screen.Dialog()->Saying().Question, std::string(MCSavesMenu::NameRefusedText));
    CHECK_EQ(FocusedId(*screen.Dialog()), std::string("answer"));
    CHECK_EQ(KeysText(*screen.Dialog()), std::string("Enter OK"));
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    CHECK(!screen.Dialog()->Shown());
    CHECK(screen.Shown());
    MCSaves::Game().SetRoom([] { return std::uintmax_t{0}; });
    screen.Pick(0);
    screen.PressMain();
    screen.Dialog()->Answer();
    CHECK_EQ(screen.Dialog()->Saying().Question, std::string(MCSavesMenu::DiskFullText));
    MCSaves::Game().SetRoom({});
    screen.Dialog()->Answer();
    CHECK(screen.Shown());
    // The disk refused before anything was written: the old save is kept.
    CHECK_EQ(screen.Saves().size(), size_t{1});
    CHECK(FileExists(GamePath(SavePath, first, ".sav")));
    // OB-200 (fixed): a write that comes up short as it's packed (a failing drive) says so, not "Game saved.", and
    // the old save is as it was.
    const std::vector<uint8_t> kept = FileBytes(GamePath(SavePath, first, ".sav"));
    MCMissionLogisticsBridge::SetPacketCheck([](int32_t packet) { return packet == 0; });
    screen.PressMain();
    screen.Dialog()->Answer();
    WhileWriting(screen);
    MCMissionLogisticsBridge::SetPacketCheck({});
    CHECK_EQ(screen.Dialog()->Saying().Question, std::string(MCSavesMenu::SaveFailedText));
    screen.Dialog()->Answer();
    CHECK(screen.Shown());
    CHECK(FileBytes(GamePath(SavePath, first, ".sav")) == kept);
    CHECK_EQ(screen.Saves().size(), size_t{1});
    // Escape with the focus in NAME: the main menu again.
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    RunWhileChanging();
    CHECK_EQ(MCScreenFlow::StackText(), std::string("main"));
}

/// <summary>LOAD GAME's DELETE (the key and the button): the question names the save; Escape keeps it, DELETE takes it.</summary>
TEST_CASE_ISOLATED("game: LOAD GAME's DELETE asks first, then deletes the save and picks the next")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    RunWhileChanging();
    NewCampaign();
    RunWhileChanging();
    const auto [before, named] = SaveFirstMission();
    MCMenuScreens::LeaveCampaign();
    RunWhileChanging();
    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Load()));
    RunWhileChanging();
    MCSavesScreen& screen = MCSavesMenu::Screen()->get();
    REQUIRE_EQ(screen.Saves().size(), size_t{2});
    CHECK_EQ(screen.PickedSave(), std::optional<std::string>(named));

    MCScreenInput::RealKey(SDL_SCANCODE_DELETE);
    REQUIRE(screen.Dialog());
    CHECK(screen.Dialog()->Shown());
    CHECK_EQ(screen.Dialog()->Saying().Question, std::string(MCSavesMenu::DeleteQuestion));
    CHECK_EQ(screen.Dialog()->Saying().First, std::string("Operation 1, Mission 1: Liberate work camps."));
    CHECK(screen.Dialog()->Saying().Second.starts_with("Saved as Kaio, second try, "));
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    CHECK(!screen.Dialog()->Shown());
    CHECK_EQ(screen.Saves().size(), size_t{2});

    // The button, then Enter: the question opens on CANCEL, so the save is kept.
    screen.PressDelete();
    REQUIRE(screen.Dialog()->Shown());
    CHECK_EQ(FocusedId(*screen.Dialog()), std::string("cancel"));
    CHECK_EQ(KeysText(*screen.Dialog()), std::string("Esc Cancel"));
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    CHECK(!screen.Dialog()->Shown());
    CHECK_EQ(screen.Saves().size(), size_t{2});
    CHECK(FileExists(GamePath(SavePath, named, ".sav")));

    // Right to DELETE, its Enter named on the hint line; a delete that fails says so, and the row stays picked.
    MCSaves::Game().SetRemove([](std::string_view) { return false; });
    screen.PressDelete();
    MCScreenInput::RealKey(SDL_SCANCODE_RIGHT);
    CHECK_EQ(FocusedId(*screen.Dialog()), std::string("answer"));
    CHECK_EQ(KeysText(*screen.Dialog()), std::string("Enter Delete, Esc Cancel"));
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    REQUIRE(screen.Dialog()->Shown());
    CHECK_EQ(screen.Dialog()->Saying().Question, std::string(MCSavesMenu::DeleteFailedText));
    MCSaves::Game().SetRemove({});
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    CHECK(!screen.Dialog()->Shown());
    CHECK_EQ(screen.Saves().size(), size_t{2});
    CHECK_EQ(screen.PickedSave(), std::optional<std::string>(named));

    // Right to DELETE, then Enter: deleted, the next picked.
    screen.PressDelete();
    MCScreenInput::RealKey(SDL_SCANCODE_RIGHT);
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    CHECK(!screen.Dialog()->Shown());
    REQUIRE_EQ(screen.Saves().size(), size_t{1});
    CHECK(!FileExists(GamePath(SavePath, named, ".sav")));
    CHECK_EQ(screen.PickedSave(), std::optional<std::string>(before));
    CHECK(screen.Shown());

    // SAVE GAME: a deleted save's NAME follows the pick to the save after it.
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    RunWhileChanging();
    SaveFirstMission();
    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Save()));
    RunWhileChanging();
    REQUIRE_EQ(screen.Saves().size(), size_t{2});
    screen.Pick(0);
    CHECK_EQ(screen.Name(), named);
    screen.PressDelete();
    MCScreenInput::RealKey(SDL_SCANCODE_RIGHT);
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    REQUIRE_EQ(screen.Saves().size(), size_t{1});
    CHECK_EQ(screen.PickedSave(), std::optional<std::string>(before));
    CHECK_EQ(screen.Name(), before);

    // LOAD GAME: the Delete key, then Enter twice, keeps the save.
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    RunWhileChanging();
    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Load()));
    RunWhileChanging();
    MCScreenInput::RealKey(SDL_SCANCODE_DELETE);
    REQUIRE(screen.Dialog()->Shown());
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    CHECK(!screen.Dialog()->Shown());
    CHECK(FileExists(GamePath(SavePath, before, ".sav")));
    // The second on the picked row, the focus back on it: LOAD, into its briefing.
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    RunWhileChanging();
    CHECK(FileExists(GamePath(SavePath, before, ".sav")));
    CHECK_EQ(MCSaves::Game().All().size(), size_t{1});
    CHECK(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
}

namespace
{
    /// <summary>A left click in the middle of <paramref name="element"/>, as the mouse sends it: SDL's events in the window's points.</summary>
    void ClickOn(Rml::Element& element)
    {
        SDL_Window& window = MCInput::Display()->Window();
        const float pixelDensity = SDL_GetWindowPixelDensity(&window);
        const float density = pixelDensity > 0.0f ? pixelDensity : 1.0f;
        const Rml::Vector2f middle =
            element.GetAbsoluteOffset(Rml::BoxArea::Border) + element.GetBox().GetSize(Rml::BoxArea::Border) / 2.0f;
        SDL_Event motion{};
        motion.type = SDL_EVENT_MOUSE_MOTION;
        motion.motion.windowID = SDL_GetWindowID(&window);
        motion.motion.x = middle.x / density;
        motion.motion.y = middle.y / density;
        MCInput::HandleEvent(motion);
        MCTestGame::RunFrame(FlowFrame);

        for (const bool down : {true, false})
        {
            SDL_Event button{};
            button.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
            button.button.windowID = motion.motion.windowID;
            button.button.button = SDL_BUTTON_LEFT;
            button.button.down = down;
            button.button.clicks = 1;
            button.button.x = motion.motion.x;
            button.button.y = motion.motion.y;
            MCInput::HandleEvent(button);
            MCTestGame::RunFrame(FlowFrame);
        }
    }

    /// <summary><paramref name="screen"/>'s element <paramref name="id"/>, which must be there.</summary>
    Rml::Element& ElementOf(const MCRmlScreen& screen, const char* id)
    {
        REQUIRE(screen.Document().has_value());
        Rml::Element* element = screen.Document()->get().GetElementById(id);
        REQUIRE(element != nullptr);
        return *element;
    }

    /// <summary>The list's row <paramref name="row"/> on <paramref name="screen"/>.</summary>
    Rml::Element& RowOf(const MCRmlScreen& screen, int row)
    {
        Rml::Element& list = ElementOf(screen, "list");
        REQUIRE(row < list.GetNumChildren());
        return *list.GetChild(row);
    }
}

/// <summary>
/// The mouse alone: a row clicked picks it, the switch's tabs filter the list, DELETE and its CANCEL, BACK; SAVE GAME's
/// row fills NAME, SAVE and OVERWRITE write it, OK goes back to the campaign; LOAD loads.
/// </summary>
TEST_CASE_ISOLATED("game: LOAD GAME and SAVE GAME work from the mouse")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    RunWhileChanging();
    NewCampaign();
    RunWhileChanging();
    const auto [before, named] = SaveFirstMission();
    MCMenuScreens::LeaveCampaign();
    RunWhileChanging();

    // LOAD GAME: a row, the switch, DELETE's CANCEL, BACK.
    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Load()));
    RunWhileChanging();
    MCSavesScreen& screen = MCSavesMenu::Screen()->get();
    REQUIRE_EQ(screen.Saves().size(), size_t{2});
    ClickOn(RowOf(screen, 1));
    CHECK_EQ(screen.Picked(), 1);
    CHECK_EQ(screen.PickedSave(), std::optional<std::string>(before));
    Rml::Element& tabs = ElementOf(screen, "which");
    REQUIRE_EQ(tabs.GetNumChildren(), 3);
    ClickOn(*tabs.GetChild(2));
    CHECK(screen.Campaign() == std::optional<MCSaves::MCCampaign>(MCSaves::MCCampaign::Expansion));
    CHECK(screen.Saves().empty());
    ClickOn(*tabs.GetChild(0));
    CHECK(!screen.Campaign().has_value());
    REQUIRE_EQ(screen.Saves().size(), size_t{2});
    ClickOn(ElementOf(screen, "delete"));
    REQUIRE(screen.Dialog());
    CHECK(screen.Dialog()->Shown());
    ClickOn(ElementOf(*screen.Dialog(), "cancel"));
    CHECK(!screen.Dialog()->Shown());
    CHECK_EQ(screen.Saves().size(), size_t{2});
    ClickOn(ElementOf(screen, "back"));
    RunWhileChanging();
    CHECK(!screen.Shown());
    CHECK_EQ(MCScreenFlow::StackText(), std::string("main"));

    // SAVE GAME: a row fills NAME; SAVE, OVERWRITE, OK: the campaign.
    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Save()));
    RunWhileChanging();
    REQUIRE_EQ(screen.Saves().size(), size_t{2});
    ClickOn(RowOf(screen, 0));
    CHECK_EQ(screen.Name(), screen.Saves()[0]);
    ClickOn(ElementOf(screen, "main"));
    CHECK_EQ(screen.Dialog()->Saying().Question, std::string(MCSavesMenu::OverwriteQuestion));
    ClickOn(ElementOf(*screen.Dialog(), "answer"));
    WhileWriting(screen);
    CHECK_EQ(screen.Dialog()->Saying().Question, std::string(MCSavesMenu::SavedText));
    ClickOn(ElementOf(*screen.Dialog(), "answer"));
    RunWhileChanging();
    CHECK(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
    CHECK_EQ(MCScreenFlow::StackText(), std::string("main > campaign"));

    // LOAD GAME's LOAD: the briefing the save stands at.
    MCMenuScreens::LeaveCampaign();
    RunWhileChanging();
    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Load()));
    RunWhileChanging();
    ClickOn(ElementOf(screen, "main"));
    RunWhileChanging();
    CHECK(!screen.Shown());
    CHECK(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
    CHECK_EQ(MCScreenFlow::StackText(), std::string("main > campaign"));
}

/// <summary>
/// OB-161 on the remade SAVE GAME: a save picked puts its name in NAME, so a shorter one's goes in after a longer one's;
/// a key typed after it then follows the shorter name alone. 1998's text box ended a text set into it but not a
/// character typed into it, so a key typed after the shorter name brought back what the longer one had left past its
/// end ("Annz, second try" for "Annz": OB-161, gone with the 1998 box).
/// </summary>
TEST_CASE_ISOLATED("game: SAVE GAME's NAME, a shorter save's name put in after a longer one's, takes a key typed after "
                   "it alone (OB-161)")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    constexpr std::string_view Longer = "Kaio, second try";
    constexpr std::string_view Shorter = "Ann";
    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    RunWhileChanging();
    NewCampaign();
    RunWhileChanging();
    REQUIRE_EQ(MCLogistics::SaveCampaign(Longer), 0);
    REQUIRE_EQ(MCLogistics::SaveCampaign(Shorter), 0);
    MCMenuScreens::LeaveCampaign();
    RunWhileChanging();
    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Save()));
    RunWhileChanging();
    REQUIRE(MCSavesMenu::Screen().has_value());
    MCSavesScreen& screen = MCSavesMenu::Screen()->get();
    const auto rowOf = [&screen](std::string_view name)
    {
        const auto found = std::ranges::find(screen.Saves(), name);
        REQUIRE(found != screen.Saves().end());
        return static_cast<int>(found - screen.Saves().begin());
    };

    Rml::Element& name = ElementOf(screen, "name");
    const auto shown = [&name] { return name.GetAttribute<Rml::String>("value", ""); };

    // The longer save's name, typed into at its end; then the shorter one's.
    ClickOn(RowOf(screen, rowOf(Longer)));
    CHECK_EQ(screen.Name(), std::string(Longer));
    ClickOn(name);
    MCScreenInput::RealKey(SDL_SCANCODE_END);
    ClickOn(RowOf(screen, rowOf(Shorter)));
    CHECK_EQ(screen.Name(), std::string(Shorter));
    CHECK_EQ(shown(), std::string(Shorter));

    // A key typed after it: the shorter name and the key, nothing of the longer.
    ClickOn(name);
    MCScreenInput::RealKey(SDL_SCANCODE_END);
    TypeText("z");
    CHECK_EQ(screen.Name(), std::string(Shorter) + "z");
    CHECK_EQ(shown(), std::string(Shorter) + "z");
}

namespace
{
    /// <summary>The remade menus' frame recorded now, as the presenter draws it (MCDisplay::ReadOverlay), its bytes.</summary>
    std::vector<uint8_t> MenusDrawn()
    {
        const std::shared_ptr<const MCUiDraws> frame = MCRmlFlow::Menus().Frame();
        REQUIRE(frame != nullptr);
        const std::expected<std::vector<SDL_Color>, std::string> drawn = MCInput::Display()->ReadOverlay(*frame);
        REQUIRE(drawn.has_value());
        std::vector<uint8_t> bytes(drawn->size() * sizeof(SDL_Color));
        std::memcpy(bytes.data(), drawn->data(), bytes.size());
        return bytes;
    }
}

/// <summary>
/// Backspace in the remade SAVE GAME's NAME takes the character before the caret off the screen at once: the box holds
/// and draws what it did before that character was typed. 1998's text box cleared the character after the caret, so the
/// one deleted stayed on show until the next one typed (MCGuiTextObject's OB-067, gone from the menus with the 1998
/// screens).
/// </summary>
TEST_CASE_ISOLATED("game: Backspace in SAVE GAME's NAME takes the character off the screen at once")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    RunWhileChanging();
    NewCampaign();
    RunWhileChanging();
    MCMenuScreens::LeaveCampaign();
    RunWhileChanging();
    // The menus' clock held, so the caret shows alike in every frame drawn.
    double clock = 0.0;
    MCRmlFlow::Menus().SetClock([&clock] { return clock; });
    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Save()));
    RunWhileChanging();
    REQUIRE(MCSavesMenu::Screen().has_value());
    MCSavesScreen& screen = MCSavesMenu::Screen()->get();
    Rml::Element& name = ElementOf(screen, "name");
    const auto shown = [&name] { return name.GetAttribute<Rml::String>("value", ""); };

    // A character typed at the name's end, and the box as drawn then; another typed after it.
    ClickOn(name);
    MCScreenInput::RealKey(SDL_SCANCODE_END);
    TypeText("a");
    const std::string typed = screen.Name();
    const std::vector<uint8_t> drawn = MenusDrawn();
    TypeText("b");
    CHECK_EQ(screen.Name(), typed + "b");
    CHECK(MenusDrawn() != drawn);

    // Backspace: the second gone from the name and from the screen.
    MCScreenInput::RealKey(SDL_SCANCODE_BACKSPACE);
    CHECK_EQ(screen.Name(), typed);
    CHECK_EQ(shown(), typed);
    CHECK(MenusDrawn() == drawn);
}

namespace
{
    /// <summary>Puts <paramref name="text"/> in SAVE GAME's NAME in place of what's there, typed as the keyboard does.</summary>
    void TypeName(MCSavesScreen& screen, const char* text)
    {
        ClickOn(ElementOf(screen, "name"));
        MCScreenInput::RealKey(SDL_SCANCODE_END);

        while (!screen.Name().empty())
        {
            const size_t before = screen.Name().size();
            MCScreenInput::RealKey(SDL_SCANCODE_BACKSPACE);
            REQUIRE(screen.Name().size() < before);
        }

        TypeText(text);
        REQUIRE_EQ(screen.Name(), std::string(text));
    }

    /// <summary>The whole of the save file <paramref name="name"/>.</summary>
    std::vector<uint8_t> SaveBytes(std::string_view name)
    {
        MCFile file;
        REQUIRE_EQ(file.Open(GamePath(SavePath, name, ".sav")), 0);
        std::vector<uint8_t> bytes(file.FileSize());
        REQUIRE_EQ(file.Read(bytes), static_cast<int32_t>(bytes.size()));
        return bytes;
    }
}

/// <summary>
/// Port-only (Redux HD): SAVE asks the disk at its press before writing over a save the list doesn't name as typed: one
/// another copy of the game sharing the save folder saved since SAVE GAME opened (named by its name alone), and one
/// listed by a name differing past ASCII's case, "Écho" for "écho" (named as its row is), which Windows' and the Mac's
/// usual disks take for one file. Each is asked about, CANCEL keeping it; they were written over unasked.
/// </summary>
TEST_CASE_ISOLATED(
    "game: SAVE asks before writing over a save the disk has by the name, another copy's or another case's")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    constexpr const char* Listed = "Écho";
    constexpr const char* Typed = "écho";
    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    RunWhileChanging();
    NewCampaign();
    RunWhileChanging();
    REQUIRE_EQ(MCLogistics::SaveCampaign(Listed), 0);
    MCMenuScreens::LeaveCampaign();
    RunWhileChanging();
    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Save()));
    RunWhileChanging();
    REQUIRE(MCSavesMenu::Screen().has_value());
    MCSavesScreen& screen = MCSavesMenu::Screen()->get();
    const size_t listed = screen.Saves().size();

    // Another copy of the game saves under the free name in the box once SAVE GAME is open (bytes of its own).
    const std::string free = screen.Name();
    REQUIRE(!free.empty());
    REQUIRE(!FileExists(GamePath(SavePath, free, ".sav")));
    const std::vector<uint8_t> otherCopy = {'o', 't', 'h', 'e', 'r'};
    {
        MCFile file;
        REQUIRE_EQ(file.Create(GamePath(SavePath, free, ".sav")), 0);
        REQUIRE_EQ(file.Write(otherCopy), static_cast<int32_t>(otherCopy.size()));
    }

    screen.PressMain();
    REQUIRE(screen.Dialog());
    CHECK(screen.Dialog()->Shown());
    CHECK_EQ(screen.Dialog()->Saying().Question, std::string(MCSavesMenu::OverwriteQuestion));
    CHECK_EQ(screen.Dialog()->Saying().First, free + ".");
    CHECK(screen.Dialog()->Saying().Second.empty());
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    CHECK(!screen.Dialog()->Shown());
    CHECK(SaveBytes(free) == otherCopy);

    // The accented save, typed in lower case: asked about as its row is, if the disk takes the two names for one file.
    if (!FileExists(GamePath(SavePath, Typed, ".sav")))
    {
        SDL_Log("Tests: this disk tells %s from %s; nothing is written over", Listed, Typed);
        return;
    }

    const auto row = std::ranges::find(screen.Saves(), std::string(Listed));
    REQUIRE(row != screen.Saves().end());
    screen.Pick(static_cast<int>(row - screen.Saves().begin()));
    screen.PressMain();
    REQUIRE(screen.Dialog()->Shown());
    const MCSavesDialog::MCSay asked = screen.Dialog()->Saying();
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    TypeName(screen, Typed);
    screen.PressMain();
    REQUIRE(screen.Dialog()->Shown());
    CHECK_EQ(screen.Dialog()->Saying().Question, std::string(MCSavesMenu::OverwriteQuestion));
    CHECK_EQ(screen.Dialog()->Saying().First, asked.First);
    CHECK_EQ(screen.Dialog()->Saying().Second, asked.Second);

    // OVERWRITE writes over it: still one save of the name.
    screen.Dialog()->Answer();
    WhileWriting(screen);
    CHECK_EQ(screen.Dialog()->Saying().Question, std::string(MCSavesMenu::SavedText));
    CHECK_EQ(screen.Saves().size(), listed + 1);
}

namespace
{
    /// <summary>
    /// A write's pack and commit held on its own thread (MCSaves::SetCommit) until let go, then done as the game does it; let go
    /// as it goes, so a test that ends early leaves no thread waiting.
    /// </summary>
    class MCHeldCommit
    {
    public:
        MCHeldCommit()
        {
            MCSaves::Game().SetCommit(
                [this](const MCMissionLogisticsBridge::MCSaveParts& parts)
                {
                    {
                        std::unique_lock held(_Lock);
                        _Thread = std::this_thread::get_id();
                        _Started = true;
                        _Changed.notify_all();
                        _Changed.wait(held, [this] { return _Go; });
                    }

                    return MCMissionLogisticsBridge::CommitSave(parts);
                });
        }

        MCHeldCommit(const MCHeldCommit&) = delete;
        MCHeldCommit& operator=(const MCHeldCommit&) = delete;

        ~MCHeldCommit()
        {
            LetGo();
            MCSaves::Game().SetCommit({});
        }

        /// <summary>Waits (at most MostWriteWait) for the commit to start; the thread it runs on.</summary>
        std::optional<std::thread::id> Started()
        {
            std::unique_lock held(_Lock);

            if (!_Changed.wait_for(held, MostWriteWait, [this] { return _Started; }))
            {
                return std::nullopt;
            }

            return _Thread;
        }

        void LetGo()
        {
            {
                const std::scoped_lock held(_Lock);
                _Go = true;
            }

            _Changed.notify_all();
        }

    private:
        std::mutex _Lock;
        std::condition_variable _Changed;
        std::thread::id _Thread;
        bool _Started = false;
        bool _Go = false;
    };
}

/// <summary>
/// Port-only (Redux HD): SAVE's disk work runs off the game's thread: the press makes the campaign's parts in memory and
/// returns with their packing (the WIP 15 review's Other 4: each packet's LZ and the checksum) and commit (the write
/// beside the save, the flushes, the rename, the folder looked at again) under way on a thread of its own, the screen
/// taking no key or button meanwhile; "Game saved." shows once it's done, the save on the disk and listed. The press did
/// it all in its frame (10-40 ms on the Mac; up to 900 ms on Windows with another program holding the old file), and
/// until WIP 15 still packed it there.
/// </summary>
TEST_CASE_ISOLATED("game: SAVE GAME's write is put on the disk off the game's thread, the screen still until it's done")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    RunWhileChanging();
    NewCampaign();
    RunWhileChanging();
    MCMenuScreens::LeaveCampaign();
    RunWhileChanging();
    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Save()));
    RunWhileChanging();
    REQUIRE(MCSavesMenu::Screen().has_value());
    MCSavesScreen& screen = MCSavesMenu::Screen()->get();
    const std::string name = screen.Name();
    const std::string file = GamePath(SavePath, name, ".sav");
    REQUIRE(!FileExists(file));

    // SAVE: the press returns with the campaign's parts made, nothing packed yet (no packet written), their packing and
    // commit held on their own thread.
    std::mutex packetsLock;
    std::vector<std::thread::id> packers;
    MCMissionLogisticsBridge::SetPacketCheck(
        [&](int32_t)
        {
            const std::scoped_lock held(packetsLock);
            packers.push_back(std::this_thread::get_id());
            return true;
        });

    struct MCPacketCheckReset
    {
        ~MCPacketCheckReset() { MCMissionLogisticsBridge::SetPacketCheck({}); }
    };

    std::optional<MCHeldCommit> held(std::in_place);
    // Declared after the held commit, so it goes first: a test that ends early drops the check before the thread is let
    // go, so it never calls into this test's locals.
    std::optional<MCPacketCheckReset> packetCheckReset(std::in_place);
    screen.PressMain();
    CHECK(screen.Writing());
    const std::optional<std::thread::id> committer = held->Started();
    REQUIRE(committer.has_value());
    CHECK(*committer != std::this_thread::get_id());
    {
        const std::scoped_lock packetsHeld(packetsLock);
        CHECK(packers.empty());
    }

    CHECK(LeftBeside(file).empty());
    CHECK(!FileExists(file));

    // Meanwhile Enter, Delete, Escape and the buttons do nothing: no message, no other screen.
    for (const SDL_Scancode key : {SDL_SCANCODE_RETURN, SDL_SCANCODE_DELETE, SDL_SCANCODE_ESCAPE})
    {
        MCScreenInput::RealKey(key);
    }

    ClickOn(ElementOf(screen, "back"));
    screen.PressMain();
    screen.PressDelete();
    CHECK(screen.Writing());
    CHECK(screen.Shown());
    CHECK((!screen.Dialog() || !screen.Dialog()->Shown()));
    CHECK_EQ(MCScreenFlow::StackText(), std::string("main > save"));

    // Let go: packed on the write's thread, every packet; "Game saved." once it's on the disk, the save listed.
    held->LetGo();
    WhileWriting(screen);
    packetCheckReset.reset();
    {
        const std::scoped_lock packetsHeld(packetsLock);
        CHECK(packers.size() > 2);
        CHECK(std::ranges::all_of(packers, [&](std::thread::id packer) { return packer == *committer; }));
    }

    REQUIRE(screen.Dialog());
    CHECK(screen.Dialog()->Shown());
    CHECK_EQ(screen.Dialog()->Saying().Question, std::string(MCSavesMenu::SavedText));
    CHECK(FileExists(file));
    CHECK(LeftBeside(file).empty());
    CHECK(MCSaves::Game().Find(name).has_value());
    held.reset();
}
