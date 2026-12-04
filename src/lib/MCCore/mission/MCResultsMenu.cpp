#include "stdafx.h"
#include "mission/MCResultsMenu.h"
#include "iface/MCMechIcon.h"
#include "logistics/MCCampaignMenu.h"
#include "logistics/MCChatView.h"
#include "logistics/MCMatchMaps.h"
#include "logistics/MCRoomScreen.h"
#include "main/MCGameStrings.h"
#include "main/MCLogistics.h"
#include "mission/MCMission.h"
#include "mission/MCResultsReads.h"
#include "mission/MCScenario.h"
#include "network/MCMultiPlayer.h"
#include "network/MCRoomEnd.h"
#include "object/MCBattleMech.h"
#include "object/MCForces.h"
#include "object/MCMasterComponent.h"
#include "object/MCMechWarrior.h"
#include "object/MCMover.h"
#include "ui/MCRmlArt.h"
#include "ui/MCRmlDialog.h"
#include "ui/MCRmlFlow.h"
#include "ui/MCRmlMenus.h"
#include "ui/MCRmlModel.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/SystemInterface.h>

namespace
{
    constexpr const char* ScreenDocument = "results.rml";
    constexpr const char* ScreenModel = "results";
    /// <summary>The document's buttons (ui/results.rml).</summary>
    constexpr const char* MoveOnId = "move-on";
    constexpr const char* RematchId = "rematch";
    constexpr const char* RetryId = "retry";
    /// <summary>A match's switch over the pilots' boxes: whose side; its keys (MCRmlLayer: a screen's list switch).</summary>
    constexpr const char* PagesId = "pages";
    constexpr std::string_view PagesKeys = "Z C";
    constexpr std::string_view PagesKeysDo = "Change side";
    /// <summary>The pilots' boxes, two columns of six (1998's): a page's cards.</summary>
    constexpr size_t PilotBoxes = 12;
    /// <summary>A side's page past its first twelve pilots: the side and the pilots' places ("Friendly 13-24").</summary>
    constexpr std::string_view PageFormat = "{} {}-{}";

    /// <summary>The game's words: buffer, the warriors' ranks, an empty salvage, the best pilot's side.</summary>
    constexpr int StringBuffer = 0xfe;
    constexpr uint32_t RankStrings = 0x70;
    constexpr int32_t HighestRank = 3;
    constexpr uint32_t NoSalvageString = 0x361;
    constexpr uint32_t FriendlyString = 0xb6;
    constexpr uint32_t EnemyString = 0xb7;

    /// <summary>Warrior status of a dead pilot; the wounds past which 1998's results call a pilot injured.</summary>
    constexpr int32_t PilotDead = 4;
    constexpr float WoundedPast = 4.0f;
    /// <summary>A pilot's health in pips (six wounds is death).</summary>
    constexpr float HealthPips = 6.0f;
    constexpr float WholePercent = 100.0f;
    constexpr double MsASecond = 1000.0;

    /// <summary>The objectives' marks.</summary>
    constexpr std::string_view DoneState = "done";
    constexpr std::string_view FailedState = "failed";
    constexpr std::string_view OpenState = "open";

    MCGuiHandle<MCResultsScreen>& TheScreen()
    {
        static MCGuiHandle<MCResultsScreen> screen;
        return screen;
    }

    /// <summary>The pictures read ahead for the results (MCResultsMenu::ReadPicturesAhead), until they close.</summary>
    std::shared_ptr<MCRmlArt::MCPicturesAhead>& EndPictures()
    {
        static std::shared_ptr<MCRmlArt::MCPicturesAhead> pictures;
        return pictures;
    }

    /// <summary>
    /// The next briefing's map read ahead from the results (MCResultsMenu::ReadMapAhead), until the next mission's
    /// interface starts: the briefing shows it the frame logistics starts.
    /// </summary>
    std::shared_ptr<MCRmlArt::MCPicturesAhead>& NextMap()
    {
        static std::shared_ptr<MCRmlArt::MCPicturesAhead> map;
        return map;
    }

    /// <summary>
    /// The results' own pictures (results.rml's, as RmlUi names them): the objectives' marks, done and failed; the cross
    /// over a lost 'Mech and a killed pilot's skull; the surfaces of their cards, wells and buttons.
    /// </summary>
    constexpr std::array<std::string_view, 7> OwnPictures = {
        "art/tick.png",           "art/cross.png",        "art/lost.png",           "art/killed.png",
        "art/loadout/raised.png", "art/loadout/sunk.png", "art/loadout/button.png",
    };

    /// <summary>The mission's eyebrow, read as its load starts (MCResultsMenu::BeforeMission).</summary>
    std::string& MissionEyebrow()
    {
        static std::string eyebrow;
        return eyebrow;
    }

    double RmlNow()
    {
        Rml::SystemInterface* system = Rml::GetSystemInterface();
        return system != nullptr ? system->GetElapsedTime() : 0.0;
    }

    std::string GameWord(uint32_t id)
    {
        return LoadGameString(id, StringBuffer);
    }

    std::string Points(int32_t points)
    {
        return std::format(MCResultsMenu::PointsFormat, MCGroupedPoints(points));
    }

    std::string Tons(float tons)
    {
        return std::format(MCResultsMenu::TonsFormat, std::lround(tons));
    }

    /// <summary>A skill's place on its meter, a percentage of the skills' range (1998's bar: 55 pixels across it).</summary>
    float SkillPercent(int32_t skill)
    {
        const float range = MaxPilotSkill - MinPilotSkill;
        return range > 0.0f
                   ? std::clamp((static_cast<float>(skill) - MinPilotSkill) / range * WholePercent, 0.0f, WholePercent)
                   : 0.0f;
    }

    /// <summary>The mover <paramref name="warrior"/> drove, if it's still there.</summary>
    std::shared_ptr<MCMover> MoverOf(const MCMechWarrior& warrior)
    {
        const std::shared_ptr<MCGameObject> vehicle = LockObject(warrior.Vehicle);
        return vehicle != nullptr && IsMoverClass(vehicle->ObjectClass) ? std::static_pointer_cast<MCMover>(vehicle)
                                                                        : nullptr;
    }

    /// <summary>A 'Mech's outline, whole, as the store draws it (none for another mover).</summary>
    std::string WholeOutline(const MCMover& mover)
    {
        if (mover.ObjectClass != MCObjectClass::BattleMech)
        {
            return std::string(MCCampaignScreen::NoPicture);
        }

        const auto& mech = static_cast<const MCBattleMech&>(mover);
        return MCCampaignMenu::Pictured(MCRmlArt::WholeUnitSource(true, mech.NameIndex));
    }

    /// <summary>
    /// A 'Mech's outline as the battle left it, each location in its damage's colour as the battle's own diagram had it
    /// (none for another mover).
    /// </summary>
    std::string BattleOutline(const MCMover& mover)
    {
        if (mover.ObjectClass != MCObjectClass::BattleMech)
        {
            return std::string(MCCampaignScreen::NoPicture);
        }

        std::array<std::optional<int32_t>, MCMechIcon::MaxParts> states;

        for (size_t location = 0; location < states.size(); ++location)
        {
            states[location] = MCMechIcon::LocationState(mover, static_cast<int32_t>(location));
        }

        return MCCampaignMenu::Pictured(
            MCRmlArt::UnitSource(true, static_cast<const MCBattleMech&>(mover).NameIndex, states));
    }

    /// <summary>A pilot's health in pips.</summary>
    int Health(const MCMechWarrior& warrior)
    {
        return static_cast<int>(std::clamp(std::round(HealthPips - warrior.Wounds), 0.0f, HealthPips));
    }

    /// <summary>
    /// <paramref name="mover"/>'s condition, 0 to 1, as the battle's bar showed it (its armour, weapons and pilot): none
    /// left for one lost or without its pilot.
    /// </summary>
    float Condition(MCMover& mover)
    {
        const float condition =
            mover.IsDisabled() != 0 || mover.GetPilot() == nullptr ? 0.0f : mover.GetTotalEffectiveness();
        // Not a number for a 'Mech made without weapons.
        return condition > 0.0f ? std::min(condition, 1.0f) : 0.0f;
    }

    std::string Face(const MCMechWarrior& warrior)
    {
        return MCCampaignMenu::Pictured(MCCampaignMenu::PilotSource(warrior.Picture));
    }

    /// <summary>
    /// <paramref name="warrior"/>'s card: with <paramref name="before"/>, as the mission found them (a campaign's or solo
    /// mission's: each skill's gain and a promotion), else as they stand (a match's, which changes no pilot).
    /// </summary>
    MCResultsScreen::MCPilotCard PilotCard(const MCMechWarrior& warrior,
                                           MCOptionalRef<const MCMissionPilotResult> before = std::nullopt)
    {
        const std::shared_ptr<MCMover> mover = MoverOf(warrior);
        const int32_t rank = static_cast<int8_t>(warrior.Rank);
        const bool dead = warrior.Status == PilotDead;
        const bool wounded = warrior.Wounds > WoundedPast;
        const float condition = mover != nullptr ? Condition(*mover) : 0.0f;
        MCResultsScreen::MCPilotCard card{
            .Outline = mover != nullptr ? BattleOutline(*mover) : std::string(MCCampaignScreen::NoPicture),
            .Face = Face(warrior),
            .Condition = static_cast<int>(std::lround(condition * WholePercent)),
            .Shade = MCCampaignMenu::ConditionShade(condition),
            .Health = dead ? 0 : Health(warrior),
            .Lost = mover != nullptr && mover->IsDisabled() != 0,
            .Name = warrior.Callsign,
            .Status = std::string(dead      ? MCResultsMenu::KilledWord
                                  : wounded ? MCResultsMenu::WoundedWord
                                            : MCResultsMenu::ActiveWord),
            .StatusColour = dead      ? "red"
                            : wounded ? "orange"
                                      : "white",
            .Kills = std::to_string(MCMissionEnd::Kills(warrior)),
            .Rank =
                rank >= 0 && rank <= HighestRank ? GameWord(RankStrings + static_cast<uint32_t>(rank)) : std::string(),
            .Promoted = before.has_value() && before->get().OldRank < rank,
            .Gone = dead};

        for (size_t at = 0; at < ResultsSkillOrder.size(); ++at)
        {
            const int32_t skill = ResultsSkillOrder[at];
            const auto now = static_cast<int32_t>(warrior.SkillRank[skill]);
            const int32_t was = before.has_value() ? before->get().Skills[static_cast<size_t>(skill)] : now;
            card.Skills.push_back(
                MCResultsScreen::MCSkill{.Name = std::string(MCResultsMenu::SkillNames[at]),
                                         .Value = std::to_string(now),
                                         .Gain = now > was ? std::format("+{}", now - was) : std::string(),
                                         .Fill = SkillPercent(was),
                                         .Gained = std::max(SkillPercent(now) - SkillPercent(was), 0.0f)});
        }

        return card;
    }
}

MCResultsScreen::MCResultsScreen()
{
    SetDocument(ScreenDocument);
    // Escape skips the count, as 1998's did; the results' only ways on are their buttons.
    Back = [this] { Skip(); };
    // A match's best pilot's pictures, bound in single player too (an empty decorator is no picture's syntax error).
    _BestMech = MCCampaignScreen::NoPicture;
    _BestFace = MCCampaignScreen::NoPicture;
}

MCResultsScreen::~MCResultsScreen() = default;

void MCResultsScreen::MakeModels(Rml::Context& context)
{
    _Model = std::make_unique<MCRmlModel>(context, ScreenModel);
    MCRmlModel& model = *_Model;
    model.Value("match", _Match);
    model.Value("eyebrow", _Eyebrow);
    model.Value("title", _Title);
    model.Value("earned", _Earned);
    model.Value("moveOn", _MoveOn);
    model.Value("rematch", _RematchShown);
    model.Value("retry", _RetryShown);
    model.Value("time", _MatchTime);
    model.Value("salvageShown", _SalvageShown);
    model.Value("noSalvage", _NoSalvage);
    model.Value("noSalvageText", _NoSalvageText);
    model.List("figures", _Figures, std::pair{"n", &MCFigure::Number}, std::pair{"what", &MCFigure::What},
               std::pair{"shown", &MCFigure::Shown});
    model.List("objectives", _Objectives, std::pair{"name", &MCObjectiveRow::Name},
               std::pair{"points", &MCObjectiveRow::Points}, std::pair{"state", &MCObjectiveRow::State},
               std::pair{"head", &MCObjectiveRow::Head}, std::pair{"shown", &MCObjectiveRow::Shown});
    model.List("salvage", _Salvage, std::pair{"picture", &MCSalvageRow::Picture},
               std::pair{"name", &MCSalvageRow::Name}, std::pair{"note", &MCSalvageRow::Note});
    // The skills' list first: the pilots' rows hold their skills (RmlUi's register then knows a list of skills).
    model.List("skillTypes", _NoSkills, std::pair{"name", &MCSkill::Name}, std::pair{"value", &MCSkill::Value},
               std::pair{"gain", &MCSkill::Gain}, std::pair{"fill", &MCSkill::Fill},
               std::pair{"gained", &MCSkill::Gained});
    // The cards' type, then the pages that hold them (it stays empty, as the skills' list).
    model.List("pilotTypes", _NoPilots, std::pair{"outline", &MCPilotCard::Outline},
               std::pair{"condition", &MCPilotCard::Condition}, std::pair{"shade", &MCPilotCard::Shade},
               std::pair{"health", &MCPilotCard::Health}, std::pair{"lost", &MCPilotCard::Lost},
               std::pair{"face", &MCPilotCard::Face}, std::pair{"name", &MCPilotCard::Name},
               std::pair{"status", &MCPilotCard::Status}, std::pair{"statusColour", &MCPilotCard::StatusColour},
               std::pair{"kills", &MCPilotCard::Kills}, std::pair{"rank", &MCPilotCard::Rank},
               std::pair{"promoted", &MCPilotCard::Promoted}, std::pair{"gone", &MCPilotCard::Gone},
               std::pair{"shown", &MCPilotCard::Shown}, std::pair{"skills", &MCPilotCard::Skills});
    model.List("places", _Places, std::pair{"at", &MCPlaceRow::At}, std::pair{"name", &MCPlaceRow::Name},
               std::pair{"colour", &MCPlaceRow::Colour}, std::pair{"side", &MCPlaceRow::Side},
               std::pair{"kills", &MCPlaceRow::Kills});
    model.List("pages", _Pages, std::pair{"name", &MCPilotPage::Name}, std::pair{"cards", &MCPilotPage::Cards});
    model.Value("pageShown", _PageShown);
    model.Value("best", _Best);
    model.Value("bestWho", _BestWho);
    model.Value("bestWhat", _BestWhat);
    model.Value("bestTons", _BestTons);
    model.Value("bestMech", _BestMech);
    model.Value("bestFace", _BestFace);
    model.Value("bestHealth", _BestHealth);
    model.Value("bestKills", _BestKills);
    model.Value("bestSide", _BestSide);
    model.Value("bestCommander", _BestCommander);
    model.Value("bestColour", _BestColour);
}

void MCResultsScreen::OnLoaded(Rml::ElementDocument& /*document*/)
{
    OnClick(MoveOnId, [this] { MoveOn(); });
    OnClick(RematchId, [this] { Rematch(); });
    OnClick(RetryId, [this] { Retry(); });
    OnChange(PagesId, [this](int at) { ShowPage(static_cast<size_t>(std::max(at, 0))); });
}

void MCResultsScreen::OnDestroy()
{
    if (_Begun)
    {
        MCMissionEnd::End();
    }

    _Model.reset();
    MCRmlScreen::OnDestroy();
}

void MCResultsScreen::SetUp()
{
    _Match = MultiPlayer() != nullptr;
    _Begun = true;
    MCMissionEnd::Begin();
    _Count.Start();
    _Results = MCMissionEnd::Gather();
    const bool lost = MCMissionEnd::Lost();
    _Title = lost ? MCResultsMenu::LostTitle : MCResultsMenu::WonTitle;
    _Eyebrow = MissionEyebrow();
    _MoveOn = _Match ? MCResultsMenu::DoneWord
              : lost ? MCResultsMenu::ReplayMissionWord
                     : MCResultsMenu::NextMissionWord;
    Keys = {{"Enter", _MoveOn}};
    _Figures.clear();

    const std::array<int32_t, MCResultsMenu::FigureNames.size()> values = _Results.Statistics.Values();

    for (size_t at = 0; at < MCResultsMenu::FigureNames.size(); ++at)
    {
        _Figures.push_back(
            MCFigure{.Number = std::to_string(values[at]), .What = std::string(MCResultsMenu::FigureNames[at])});
    }

    // A match's rows read the session's names, before its session is left.
    if (_Match)
    {
        FillMatch();
    }
    else
    {
        FillSinglePlayer();
    }

    // A match's switch over the boxes, from the keys too.
    if (_Pages.size() > 1)
    {
        Keys.push_back(MCRmlKeyHint{.Key = std::string(PagesKeys), .Does = std::string(PagesKeysDo)});
    }

    MCMissionEnd::SayResult();
    MCMissionEnd::LeaveBattle();
    _RematchShown = _Match && MCRoomEnd::OffersRematch();
    // Port-only (SPEC-menus.md's RETRY): beside REPLAY MISSION, a loss's quick way back into the same mission.
    _RetryShown = !_Match && Mission()->CanRetry();
    _ClosesAt = MCMissionEnd::TimesOut()
                    ? std::optional<double>(RmlNow() + static_cast<double>(MCMissionEnd::MatchTimeout) / MsASecond)
                    : std::nullopt;
    ShowCounted();

    if (_Model != nullptr)
    {
        _Model->Changed();
    }
}

void MCResultsScreen::FillSinglePlayer()
{
    _Earned = MCMissionEnd::CountsResourcePoints() ? MCGroupedPoints(0) : std::string();
    const MCObjectiveList& objectives = Scenario()->Objectives;
    _Objectives.clear();
    _ObjectiveSteps.clear();
    bool secondaryHead = false;

    // As the 1998 screen lists them: each step's objectives of its type, 0 .. count, the tonnage bonus after the
    // secondary ones; an objective neither done, failed nor open isn't listed.
    for (const MCResultsStep step : {MCResultsStep::PrimaryObjectives, MCResultsStep::SecondaryObjectives})
    {
        const uint32_t wantedType =
            step != MCResultsStep::PrimaryObjectives ? MCScenarioObjective::Secondary : MCScenarioObjective::Primary;

        for (int32_t index = 0; index <= objectives.Count(); index++)
        {
            const MCScenarioObjective& objective = objectives[index];
            const std::string_view state = objective.Status == MCScenarioObjective::Succeeded ? DoneState
                                           : objective.Status == MCScenarioObjective::Failed  ? FailedState
                                           : objective.Status == MCScenarioObjective::Pending ? OpenState
                                                                                              : std::string_view();

            if (objective.Type == wantedType && !state.empty())
            {
                MCObjectiveRow row{.Name = objective.Name,
                                   .Points = objective.Points != 0 ? Points(objective.Points) : std::string(),
                                   .State = std::string(state)};

                if (wantedType == MCScenarioObjective::Secondary && !secondaryHead)
                {
                    row.Head = MCResultsMenu::SecondaryHead;
                    secondaryHead = true;
                }

                _Objectives.push_back(std::move(row));
                _ObjectiveSteps.emplace_back(step, index);
            }

            if (index == objectives.Count() && step == MCResultsStep::SecondaryObjectives &&
                MCMissionEnd::ShowsTonnageBonus())
            {
                const MCScenarioObjective& bonus = objectives[objectives.Count()];
                _Objectives.push_back(MCObjectiveRow{.Name = bonus.Name,
                                                     .Points = Points(bonus.Points),
                                                     .State = std::string(DoneState),
                                                     .Head = std::string(MCResultsMenu::BonusHead)});
                _ObjectiveSteps.emplace_back(step, index);
            }
        }
    }

    // What the campaign gets (the bridge: the 'Mechs salvaged, and the parts from what was salvaged, each part summed).
    _Salvage.clear();
    std::vector<std::pair<uint8_t, int32_t>> parts;

    for (const std::shared_ptr<MCGameObject>& object : MCResultsReads::Salvage())
    {
        if (object->ObjectClass == MCObjectClass::BattleMech)
        {
            auto& mech = static_cast<MCMover&>(*object);
            _Salvage.push_back(MCSalvageRow{.Picture = WholeOutline(mech),
                                            .Name = std::string(mech.GetIfaceName()),
                                            .Note = Tons(mech.TonnageClass)});
        }

        for (const MCSalvageItem& item : object->GetSalvage())
        {
            const auto part = std::ranges::find(parts, item.ItemId, &std::pair<uint8_t, int32_t>::first);

            if (part != parts.end())
            {
                part->second += item.NumItems;
            }
            else
            {
                parts.emplace_back(item.ItemId, item.NumItems);
            }
        }
    }

    for (const auto& [id, count] : parts)
    {
        _Salvage.push_back(MCSalvageRow{.Picture = std::string(MCCampaignScreen::NoPicture),
                                        .Name = MasterComponentList[id].Name,
                                        .Note = std::format(MCResultsMenu::SalvagedFormat, count)});
    }

    _NoSalvageText = MCRmlDialogs::SentenceCase(GameWord(NoSalvageString)) + ".";
    std::vector<MCPilotCard> cards;

    for (const MCMissionPilotResult& result : _Results.Pilots)
    {
        const std::shared_ptr<MCMechWarrior> warrior = result.Warrior.lock();

        if (warrior == nullptr)
        {
            cards.emplace_back();
            continue;
        }

        cards.push_back(PilotCard(*warrior, result));
    }

    // Every pilot who dropped on the one page, twelve at most (MCDeploy's slots).
    _Pages = {MCPilotPage{.Cards = std::move(cards)}};
    _PageShown = 0;
}

void MCResultsScreen::FillMatch()
{
    _Earned.clear();
    _Objectives.clear();
    _ObjectiveSteps.clear();
    _Salvage.clear();
    _MatchTime = MCMissionEnd::MatchTime();
    const std::shared_ptr<MCTeam> home = HomeTeam();
    const std::vector<MCMissionEnd::MCCommanderLine> commanders = MCMissionEnd::CommanderLines(_Results);
    const auto commander = [&commanders](int32_t number) -> MCOptionalRef<const MCMissionEnd::MCCommanderLine>
    {
        const auto found = std::ranges::find(commanders, number, &MCMissionEnd::MCCommanderLine::Number);
        return found != commanders.end() ? MCOptionalRef<const MCMissionEnd::MCCommanderLine>(*found) : std::nullopt;
    };

    _Places.clear();

    for (const MCMissionEnd::MCCommanderLine& line : commanders)
    {
        // Port-only (Redux HD): the Renegades' line says what they lost where a team's says its team.
        const std::string side = line.Losses.has_value() ? std::format(MCResultsMenu::LostFormat, *line.Losses)
                                 : line.Team > 0         ? std::format(MCResultsMenu::TeamFormat, line.Team)
                                                         : std::string();
        _Places.push_back(MCPlaceRow{.At = std::format("{}.", line.Place),
                                     .Name = line.Name,
                                     .Colour = MCChatView::ColourOf(line.Number),
                                     .Side = side,
                                     .Kills = std::to_string(line.Score)});
    }

    // The best pilot: the pilots' first, by kills (1998's). Port fix as the 1998 screen's: none when there's none.
    const std::shared_ptr<MCMechWarrior> warrior =
        _Results.Pilots.empty() ? nullptr : _Results.Pilots.front().Warrior.lock();
    const std::shared_ptr<MCMover> mover = warrior != nullptr ? MoverOf(*warrior) : nullptr;
    _Best = mover != nullptr;

    if (_Best)
    {
        const MCOptionalRef<const MCMissionEnd::MCCommanderLine> who = commander(mover->GetCommanderId());
        const int32_t kills = _Results.Pilots.front().OldRank;
        _BestWho = warrior->Callsign;
        _BestWhat = mover->GetIfaceName();
        _BestTons = Tons(mover->TonnageClass);
        _BestMech = BattleOutline(*mover);
        _BestFace = Face(*warrior);
        _BestHealth = Health(*warrior);
        _BestKills = kills == 1 ? std::string(MCResultsMenu::OneKill) : std::format(MCResultsMenu::KillsFormat, kills);
        _BestSide = GameWord(home != nullptr && warrior->Alignment == home->Alignment ? FriendlyString : EnemyString);
        _BestCommander = who.has_value() ? who->get().Name : std::string();
        _BestColour = who.has_value() ? MCChatView::ColourOf(who->get().Number) : std::string();
    }

    // The pilots by side (1998's FRIENDLY UNIT STATISTICS and ENEMY UNIT STATISTICS), each by kills, the results'
    // order; the Renegades' have none (a map's computer units have no pilots' rows, MCMissionResults).
    std::vector<MCPilotCard> friendly;
    std::vector<MCPilotCard> enemy;

    for (const MCMissionPilotResult& result : _Results.Pilots)
    {
        if (const std::shared_ptr<MCMechWarrior> pilot = result.Warrior.lock(); pilot != nullptr)
        {
            const bool ours = home != nullptr && pilot->Alignment == home->Alignment;
            (ours ? friendly : enemy).push_back(PilotCard(*pilot));
        }
    }

    // The player's side first shown (1998's), every card at once (its match screen drew them whole).
    _Pages.clear();
    _PageShown = 0;
    AddPages(GameWord(FriendlyString), std::move(friendly));
    AddPages(GameWord(EnemyString), std::move(enemy));

    // The battle's numbers at once (1998's match screen drew them whole).
    for (MCFigure& figure : _Figures)
    {
        figure.Shown = true;
    }
}

void MCResultsScreen::AddPages(const std::string& side, std::vector<MCPilotCard> cards)
{
    for (MCPilotCard& card : cards)
    {
        card.Shown = true;
    }

    // A side's twelve boxes at a time: past twelve, each page named by its pilots' places; a side without pilots still
    // has its page (1998's switch always had both).
    const size_t pages = std::max<size_t>((cards.size() + PilotBoxes - 1) / PilotBoxes, 1);

    for (size_t page = 0; page < pages; ++page)
    {
        const size_t first = page * PilotBoxes;
        const size_t last = std::min(first + PilotBoxes, cards.size());
        _Pages.push_back(MCPilotPage{
            .Name = pages == 1 ? side : std::format(PageFormat, side, first + 1, last),
            .Cards = std::vector<MCPilotCard>(cards.begin() + static_cast<std::ptrdiff_t>(std::min(first, last)),
                                              cards.begin() + static_cast<std::ptrdiff_t>(last))});
    }
}

auto MCResultsScreen::Pilots() const -> const std::vector<MCPilotCard>&
{
    static const std::vector<MCPilotCard> none;
    return PageShown() < _Pages.size() ? _Pages[PageShown()].Cards : none;
}

void MCResultsScreen::ShowPage(size_t at)
{
    if (at >= _Pages.size() || at == PageShown())
    {
        return;
    }

    _PageShown = static_cast<int>(at);

    if (_Model != nullptr)
    {
        _Model->Changed();
    }
}

bool MCResultsScreen::ShowCounted()
{
    if (_Match)
    {
        return false;
    }

    bool changed = false;
    const auto set = [&changed](auto& value, auto now)
    {
        if (value != now)
        {
            value = std::move(now);
            changed = true;
        }
    };

    if (MCMissionEnd::CountsResourcePoints())
    {
        set(_Earned, MCGroupedPoints(std::max(_Count.ShownResourcePoints(), 0)));
    }

    const int32_t statistics = _Count.StatisticsShown();

    for (size_t at = 0; at < _Figures.size(); ++at)
    {
        set(_Figures[at].Shown, static_cast<int32_t>(at) < statistics);
    }

    for (size_t at = 0; at < _Objectives.size(); ++at)
    {
        set(_Objectives[at].Shown, _Count.ObjectiveShown(_ObjectiveSteps[at].first, _ObjectiveSteps[at].second));
    }

    // The pilots' boxes in their order (a single player's one page; a match's every page shown whole).
    size_t cards = 0;

    for (const MCPilotPage& page : _Pages)
    {
        cards += page.Cards.size();
    }

    const int32_t pilots = _Count.PilotsShown(cards);
    int32_t at = 0;

    for (MCPilotPage& page : _Pages)
    {
        for (MCPilotCard& card : page.Cards)
        {
            set(card.Shown, _Match || at < pilots);
            ++at;
        }
    }

    // The salvage with the debriefing, as 1998's text box came up.
    set(_NoSalvage, _Count.Finished() && _Salvage.empty());
    set(_SalvageShown, _Count.Finished());
    return changed;
}

void MCResultsScreen::OnFrame()
{
    if (!_Begun)
    {
        return;
    }

    if (!_Match)
    {
        _Count.Run(_Results);
    }

    if (ShowCounted() && _Model != nullptr)
    {
        _Model->Changed();
    }

    // A launcher's match: its results close by themselves (1998's 90 seconds), as a press of DONE.
    if (_ClosesAt.has_value() && RmlNow() >= *_ClosesAt)
    {
        _ClosesAt.reset();
        SDL_Log("Results: a launcher's match's results close after %u s", MCMissionEnd::MatchTimeout / 1000);
        Mission()->LeaveResults();
    }
}

void MCResultsScreen::Skip()
{
    _Count.Skip();
}

void MCResultsScreen::MoveOn()
{
    // Port-only (Redux HD): a rematch under way closes them itself (network/MCRoomEnd.h).
    if (!MCRoomEnd::Rematching())
    {
        Mission()->LeaveResults();
    }
}

void MCResultsScreen::Rematch()
{
    if (!_RematchShown)
    {
        return;
    }

    _RematchShown = false;

    if (_Model != nullptr)
    {
        _Model->Changed("rematch");
    }

    MCRoomEnd::Rematch();
}

void MCResultsScreen::Retry()
{
    if (_RetryShown)
    {
        Mission()->Retry();
    }
}

bool MCResultsScreen::Finished() const
{
    return _Match || _Count.Finished();
}

// MCResultsMenu

void MCResultsMenu::BeforeMission()
{
    std::string& eyebrow = MissionEyebrow();
    eyebrow.clear();
    const std::shared_ptr<MCLogistics> logistics = GlobalLog();

    if (logistics == nullptr)
    {
        return;
    }

    const MCCampaignMenu::MCMissionRead mission = MCCampaignMenu::ReadMission();

    // A match: its room (LAN, Internet, a launcher's) and the room's name, then the mission's; a campaign's mission:
    // its operation and number, then its name; a solo mission its operation's name, then its own.
    if (MultiPlayer() != nullptr)
    {
        eyebrow =
            std::format(NamedFormat, std::format(NamedFormat, RoomPlace(), logistics->Room.Name()), mission.Title);
    }
    else if (mission.Mission > 0)
    {
        eyebrow = std::format(EyebrowFormat, mission.Operation, mission.Mission, mission.Title);
    }
    else
    {
        eyebrow = mission.OperationName.empty() ? mission.Title
                                                : std::format(NamedFormat, mission.OperationName, mission.Title);
    }
}

void MCResultsMenu::ReadPicturesAhead()
{
    EndPictures().reset();
    NextMap().reset();
    const std::shared_ptr<MCScenario> scenario = Scenario();
    const MCOptionalRef<MCRmlMenus> menus = MCRmlMenus::Running();

    // No menus running (a test's mission, started without them): the results read theirs as they show.
    if (scenario == nullptr || !menus.has_value())
    {
        return;
    }

    // As the results list them: a campaign's or solo mission's the player's pilots, a match's every pilot.
    const bool match = MultiPlayer() != nullptr;
    std::vector<std::string> sources(OwnPictures.begin(), OwnPictures.end());

    for (uint32_t number = 1; number <= scenario->NumWarriors(); number++)
    {
        const std::shared_ptr<MCMechWarrior> warrior = scenario->Warrior(number);

        if (warrior == nullptr || (!match && warrior->OnHomeTeam() == 0))
        {
            continue;
        }

        sources.push_back(MCCampaignMenu::PilotSource(warrior->Picture));

        if (const std::shared_ptr<MCMover> mover = MoverOf(*warrior);
            mover != nullptr && mover->ObjectClass == MCObjectClass::BattleMech)
        {
            sources.push_back(MCRmlArt::WholeUnitSource(true, static_cast<const MCBattleMech&>(*mover).NameIndex));
        }
    }

    EndPictures() = MCRmlArt::ReadAhead(sources, menus->get().Hd(), menus->get().Files());
    // Under the loading bar: made now, the menus' readers and the game's thread in turn.
    EndPictures()->Finish();
}

void MCResultsMenu::ReadMapAhead(std::string_view scenario)
{
    const MCOptionalRef<MCRmlMenus> menus = MCRmlMenus::Running();

    if (!menus.has_value())
    {
        NextMap().reset();
        return;
    }

    const std::array sources{std::format("{}{}", MCRmlArt::MapScheme, scenario)};
    NextMap() = MCRmlArt::ReadAhead(sources, menus->get().Hd(), menus->get().Files());
}

void MCResultsMenu::Show()
{
    MCResultsScreen& screen = MCRmlFlow::Needed(TheScreen(), "the results", MCRmlFlow::MCOn::Mission);
    screen.SetUp();
    screen.Layer().Context().Update();
    screen.Show();
}

bool MCResultsMenu::Up()
{
    const MCOptionalRef<MCResultsScreen> screen = Screen();
    return screen.has_value() && screen->get().Shown();
}

bool MCResultsMenu::Finished()
{
    const MCOptionalRef<MCResultsScreen> screen = Screen();
    return screen.has_value() && screen->get().Finished();
}

void MCResultsMenu::Close()
{
    if (const std::shared_ptr<MCResultsScreen> screen = TheScreen().Lock(); screen != nullptr)
    {
        screen->Close();
    }

    TheScreen().reset();
    EndPictures().reset();
}

MCOptionalRef<MCResultsScreen> MCResultsMenu::Screen()
{
    return MCRmlFlow::Alive(TheScreen());
}
