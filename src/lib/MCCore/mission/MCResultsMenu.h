#pragma once

// Port-only (SPEC-menus.md, "The results"; stage 9, step 1): the mission's results as designed, one RmlUi screen
// (ui/results.rml) over the whole battlefield as it ended, on the mission's layer at its INTERFACE SIZE. Single
// player, as 1998's screen: the mission's name and MISSION SUCCESSFUL or MISSION FAILED and the RP earned along the top;
// the battle's five numbers, the objectives and the salvage at the left; every pilot who dropped at the right (a card
// each with their 'Mech as the battle left it, two columns of six), counted up a step at a time as 1998's
// (MCResultsCount; Escape shows the rest at once), then NEXT MISSION or REPLAY MISSION. A match's, as 1998's: its
// numbers for the player's team, the commanders by kills and the best pilot at the left; at the right the same boxes, a
// side's pilots at a time (a switch over them, Z and C: FRIENDLY first, then ENEMY); REMATCH (the host's, when a guest
// can have it) and DONE. What it shows is worked out once (mission/MCMissionEnd, as the 1998 screen's), what it reads of
// the battle's interface through mission/MCResultsReads; its presses go the 1998 screen's ways
// (MCMission::LeaveResults, MCRoomEnd::Rematch). The 1998 screen (mission/MCMissionResultsScreen) is no longer made.

#include "mission/MCMissionEnd.h"
#include "ui/MCRmlScreen.h"

class MCRmlModel;

/// <summary>The results screen.</summary>
class MCResultsScreen final : public MCRmlScreen
{
public:
    /// <summary>
    /// One of the battle's five numbers: hidden until the count reaches it, its place held meanwhile (the strip never
    /// grows as they show).
    /// </summary>
    struct MCFigure
    {
        std::string Number;
        std::string What;
        bool Shown = false;
    };

    /// <summary>An objective's row (or the tonnage bonus's): its mark, name and RP, hidden until counted.</summary>
    struct MCObjectiveRow
    {
        std::string Name;
        std::string Points;
        /// <summary>The mark: done (a tick), failed (a cross), or neither (still open as the mission ended).</summary>
        std::string State;
        /// <summary>The heading over it, if it starts a group ("Secondary", "Bonus").</summary>
        std::string Head;
        bool Shown = false;
    };

    /// <summary>What the mission salvaged for the campaign: a 'Mech, or a part from what was salvaged.</summary>
    struct MCSalvageRow
    {
        /// <summary>Its picture as a decorator (none: no picture).</summary>
        std::string Picture;
        std::string Name;
        std::string Note;
    };

    /// <summary>A pilot's skill: its number, its gain, the meter filled to the old value and the gain beside it.</summary>
    struct MCSkill
    {
        std::string Name;
        std::string Value;
        std::string Gain;
        float Fill = 0.0f;
        float Gained = 0.0f;
    };

    /// <summary>
    /// A pilot's card: the pilot and the 'Mech as the battle left them (a mission's the player's pilots; a match's a
    /// side's, their skills as they stand: a match changes none).
    /// </summary>
    struct MCPilotCard
    {
        /// <summary>The 'Mech's outline in its damage's colours, and the face, as decorators.</summary>
        std::string Outline;
        std::string Face;
        /// <summary>The 'Mech's condition as the battle's bar had it: a percentage, and its shade.</summary>
        int Condition = 0;
        std::string Shade;
        /// <summary>The pilot's health, in pips.</summary>
        int Health = 0;
        /// <summary>The 'Mech disabled or destroyed.</summary>
        bool Lost = false;
        std::string Name;
        /// <summary>"Active", "Wounded" or "Killed", and its colour class.</summary>
        std::string Status;
        std::string StatusColour;
        std::string Kills;
        std::string Rank;
        bool Promoted = false;
        bool Gone = false;
        bool Shown = false;
        std::vector<MCSkill> Skills;
    };

    /// <summary>A match's commander by kills.</summary>
    struct MCPlaceRow
    {
        std::string At;
        std::string Name;
        std::string Colour;
        std::string Side;
        std::string Kills;
    };

    /// <summary>
    /// The pilots' twelve boxes' cards, a page at a time: single player's one page, every pilot who dropped. A match's
    /// (the user's, 4 Dec: "I thought we had the mech cards on the mission end screen like they did in 1998"; "shouldn't
    /// it be us/them"), as 1998's switch between FRIENDLY UNIT STATISTICS and ENEMY UNIT STATISTICS: a side's pilots by
    /// kills, named by its side, the player's first; port fix: a side of more than twelve (two players' drops) a page
    /// for each twelve, named by its pilots' places ("Friendly 13-24"), where 1998's drew them past its boxes.
    /// </summary>
    struct MCPilotPage
    {
        std::string Name;
        std::vector<MCPilotCard> Cards;
    };

    MCResultsScreen();
    ~MCResultsScreen() override;

    /// <summary>
    /// The results worked out and shown as the scenario ends (MCMissionEnd: the battle's callbacks stopped, the numbers
    /// gathered once, Betty's line, a match's session handed on or left), the count started.
    /// </summary>
    void SetUp();

    /// <summary>Escape: the rest of the count shown at once, silently.</summary>
    void Skip();

    /// <summary>The way on (NEXT MISSION, REPLAY MISSION, DONE): out of the mission, unless a rematch is under way.</summary>
    void MoveOn();
    /// <summary>REMATCH: it goes, and the rematch begins (network/MCRoomEnd.h).</summary>
    void Rematch();
    /// <summary>RETRY (a loss's, beside REPLAY MISSION): the same mission again with the same drop (MCMission::Retry).</summary>
    void Retry();

    /// <summary>Whether every step of the count is shown (a match's: at once).</summary>
    bool Finished() const;

    /// <summary>What shows (the tests read it).</summary>
    const std::string& Eyebrow() const { return _Eyebrow; }
    const std::string& Title() const { return _Title; }
    const std::string& Earned() const { return _Earned; }
    const std::string& MoveOnWord() const { return _MoveOn; }
    bool RematchShown() const { return _RematchShown; }
    bool RetryShown() const { return _RetryShown; }
    const std::vector<MCFigure>& Figures() const { return _Figures; }
    const std::vector<MCObjectiveRow>& Objectives() const { return _Objectives; }
    const std::vector<MCSalvageRow>& Salvage() const { return _Salvage; }
    /// <summary>The shown page's cards (<see cref="Pages"/>).</summary>
    const std::vector<MCPilotCard>& Pilots() const;
    const std::vector<MCPlaceRow>& Places() const { return _Places; }
    const std::vector<MCPilotPage>& Pages() const { return _Pages; }
    size_t PageShown() const { return static_cast<size_t>(_PageShown); }
    /// <summary>The boxes show page <paramref name="at"/> (<see cref="Pages"/>'s), as a match's switch does.</summary>
    void ShowPage(size_t at);
    const std::string& MatchTime() const { return _MatchTime; }
    const MCMissionResults& Results() const { return _Results; }

    void OnFrame() override;
    void OnDestroy() override;

protected:
    void MakeModels(Rml::Context& context) override;
    void OnLoaded(Rml::ElementDocument& document) override;

private:
    /// <summary>Single player's rows, and a match's.</summary>
    void FillSinglePlayer();
    void FillMatch();
    /// <summary>A match's side's pages: <paramref name="cards"/>, shown whole, twelve a page (<see cref="MCPilotPage"/>).</summary>
    void AddPages(const std::string& side, std::vector<MCPilotCard> cards);
    /// <summary>What the count has reached shown; whether anything changed.</summary>
    bool ShowCounted();

    std::unique_ptr<MCRmlModel> _Model;
    /// <summary>The end begun (<see cref="SetUp"/>): ended as the screen goes.</summary>
    bool _Begun = false;
    MCMissionResults _Results;
    MCResultsCount _Count;
    bool _Match = false;
    std::string _Eyebrow;
    std::string _Title;
    std::string _Earned;
    std::string _MoveOn;
    bool _RematchShown = false;
    bool _RetryShown = false;
    std::vector<MCFigure> _Figures;
    std::vector<MCObjectiveRow> _Objectives;
    /// <summary>Each objective row's place in the count (its step and index), as the 1998 screen lists them.</summary>
    std::vector<std::pair<MCResultsStep, int32_t>> _ObjectiveSteps;
    std::vector<MCSalvageRow> _Salvage;
    /// <summary>The salvage shown (with the debriefing, the count's last step), and the words for none.</summary>
    bool _SalvageShown = false;
    bool _NoSalvage = false;
    std::string _NoSalvageText;
    std::vector<MCPilotPage> _Pages;
    /// <summary>The page the boxes show (<see cref="Pages"/>'s; bound as a match's switch's choice).</summary>
    int _PageShown = 0;
    /// <summary>Bound to declare the cards' row type before the pages' (it stays empty).</summary>
    std::vector<MCPilotCard> _NoPilots;
    /// <summary>Bound to declare the skills' row type before the pilots' (it stays empty).</summary>
    std::vector<MCSkill> _NoSkills;
    std::vector<MCPlaceRow> _Places;
    std::string _MatchTime;
    /// <summary>A match's best pilot: the card's lines and pictures, the kills, and the side and commander.</summary>
    bool _Best = false;
    std::string _BestWho;
    std::string _BestWhat;
    std::string _BestTons;
    std::string _BestMech;
    std::string _BestFace;
    int _BestHealth = 0;
    std::string _BestKills;
    std::string _BestSide;
    std::string _BestCommander;
    std::string _BestColour;
    /// <summary>A launcher's match closes its results by itself (MCMissionEnd::TimesOut), from when they came up.</summary>
    std::optional<double> _ClosesAt;
};

namespace MCResultsMenu
{
    /// <summary>
    /// The mission's names the results show, read as its load starts while logistics is there (its briefing, a match's
    /// room): the eyebrow over the title. None for a mission started without logistics (a game segment).
    /// </summary>
    void BeforeMission();

    /// <summary>
    /// Port-only (SPEC-menus.md: no late read): the pictures the results can show read and made as the mission's
    /// interface starts (MCMission::StartInterface, under the loading bar), kept until they close: they come up the
    /// frame the mission's end is decided, with no lead for a read. The pilots' faces and their 'Mechs' outlines'
    /// colours (the player's pilots in a campaign or solo mission, every pilot in a match: its list and its best
    /// pilot), and the objectives' marks.
    /// </summary>
    void ReadPicturesAhead();
    /// <summary>
    /// Port-only (SPEC-menus.md: no late read): the map of the briefing the results go on to (mission
    /// <paramref name="scenario"/>'s) read and made from their click (MCMission::WayBackAhead), kept until the next
    /// mission's interface starts: the campaign's BRIEFING shows it the frame logistics starts, with no lead for a
    /// read.
    /// </summary>
    void ReadMapAhead(std::string_view scenario);

    /// <summary>
    /// The results shown at the scenario's end (<see cref="MCResultsScreen::SetUp"/>). Port-only (stage 9): where they
    /// can't be read, the game stops (MCRmlFlow::Broken): there is no other screen to end the mission on.
    /// </summary>
    void Show();

    /// <summary>Whether the remade results are up, and whether their count is done.</summary>
    bool Up();
    bool Finished();

    /// <summary>The results closed (the way out of the mission, the game's end).</summary>
    void Close();

    /// <summary>The screen while the menus have it.</summary>
    MCOptionalRef<MCResultsScreen> Screen();

    /// <summary>The words.</summary>
    inline constexpr std::string_view WonTitle = "Mission successful";
    inline constexpr std::string_view LostTitle = "Mission failed";
    inline constexpr std::string_view NextMissionWord = "Next mission";
    inline constexpr std::string_view ReplayMissionWord = "Replay mission";
    inline constexpr std::string_view RetryWord = "Retry";
    inline constexpr std::string_view DoneWord = "Done";
    /// <summary>A campaign mission's eyebrow (the won frame's: it names the mission), a solo mission's, a match's.</summary>
    inline constexpr std::string_view EyebrowFormat = "Operation {} · Mission {} · {}";
    inline constexpr std::string_view NamedFormat = "{} · {}";
    inline constexpr std::string_view PointsFormat = "{} RP";
    inline constexpr std::string_view TonsFormat = "{} tons";
    /// <summary>A part salvaged: how many.</summary>
    inline constexpr std::string_view SalvagedFormat = "{} salvaged";
    inline constexpr std::string_view SecondaryHead = "Secondary";
    inline constexpr std::string_view BonusHead = "Bonus";
    inline constexpr std::string_view ActiveWord = "Active";
    inline constexpr std::string_view WoundedWord = "Wounded";
    inline constexpr std::string_view KilledWord = "Killed";
    inline constexpr std::string_view TeamFormat = "Team {}";
    /// <summary>Port-only (Redux HD): the map's third side's line's units lost, where a team's line says its team.</summary>
    inline constexpr std::string_view LostFormat = "{} lost";
    inline constexpr std::string_view KillsFormat = "{} kills";
    inline constexpr std::string_view OneKill = "1 kill";
    /// <summary>The skills' names, in ResultsSkillOrder's order.</summary>
    inline constexpr std::array<std::string_view, 4> SkillNames = {"Gunnery", "Piloting", "Jumping", "Sensors"};
    /// <summary>The five numbers' names, in the count's order.</summary>
    inline constexpr std::array<std::string_view, 5> FigureNames = {"Enemy units destroyed", "Enemy 'Mechs destroyed",
                                                                    "Enemy pilots killed", "Your units lost",
                                                                    "Your 'Mechs lost"};
}
