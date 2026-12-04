#pragma once

// Port-only (SPEC-menus.md's stage 4, "The room"): the remade room (ui/room.rml), the room model's view
// (logistics/MCRoomModel): its name along the top with how it's found; the teams with their tech bases and points, the
// players on no team as cards the host drags onto a team or sends with TEAM 1 and TEAM 2; the map with CHOOSE MAP, the
// match options as played with VIEW or CHANGE; the chat; along the foot LEAVE, whom the room waits for and the host's
// BEGIN PLANNING. Port-only (Redux HD; SPEC-mco-hosting.md): MCO's players waiting in an internet game's room as WAITING
// cards after the players on no team, said along the foot, the host's LET IN in BEGIN PLANNING's place while they wait;
// the host's REMOVE on any other player's card, waiting ones too (a right-click on it, or Enter with the keys on it).
// It shows in the 1998 session screen's place (MCSessionScreen::ShowGuiWindow), which stays logistics'
// screen, hidden, while its logic moves into the model: the flow's "room" kind is the same, what is sent is unchanged.

#include "logistics/MCChatView.h"
#include "logistics/MCChooseMapWindow.h"
#include "logistics/MCQuestionWindow.h"
#include "logistics/MCRoomModel.h"
#include "ui/MCRmlScreen.h"

#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ObserverPtr.h>

#include <array>

class MCRmlModel;

/// <summary>The remade room (<c>ui/room.rml</c>).</summary>
class MCRoomScreen final : public MCRmlScreen
{
public:
    MCRoomScreen();
    ~MCRoomScreen() override;

    /// <summary>For the tests and the recorder: what shows, as a player reads it.</summary>
    struct MCSeen
    {
        std::string Eyebrow;
        std::string Name;
        /// <summary>The facts at the top right, joined by " | ": "Public | Code K7QF | 4 of 6 players".</summary>
        std::string Facts;
        /// <summary>Each team's places: a player's name ("Bob (host)"), or "Open".</summary>
        std::vector<std::string> Team1;
        std::vector<std::string> Team2;
        /// <summary>The players on no team, by name.</summary>
        std::vector<std::string> Pool;
        /// <summary>
        /// Port-only (Redux HD): MCO's players waiting, after them, as their cards read: "Clanner | Waiting", "Kerensky |
        /// Waiting, not ready".
        /// </summary>
        std::vector<std::string> Waiting;
        std::string Tech1;
        std::string Tech2;
        std::string Points1;
        std::string Points2;
        /// <summary>The map's name; empty with none ("No map yet").</summary>
        std::string Map;
        /// <summary>The map's picture (its art's address) and its time limit's line; empty with none.</summary>
        std::string MapPicture;
        std::string MapTime;
        /// <summary>The map's description as it shows (its paragraphs as one between 1998's banners).</summary>
        std::vector<MCDescriptionLine> MapText;
        /// <summary>The match options as played: "Weather | Mission's".</summary>
        std::vector<std::string> Options;
        /// <summary>The chat's lines, as they read: "Bob: hello", "Ann joined.".</summary>
        std::vector<std::string> Chat;
        /// <summary>The foot's line: whom the room waits for, or the update waiting.</summary>
        std::string Status;
        /// <summary>The update waiting's line (a launcher's game's), which opens UPDATE; empty with none.</summary>
        std::string UpdateLine;
        bool Hosting = false;
        /// <summary>The host's button at the foot as it reads ("Begin planning", or "Let in" while anyone waits).</summary>
        std::string Start;
        bool CanBegin = false;
        bool CanLetIn = false;
    };

    MCSeen Seen() const;

    /// <summary>
    /// For the tests: how many times the room built its teams' places, its map's description and its match options,
    /// each only when what it's built from changes (<see cref="ShowRoom"/>).
    /// </summary>
    struct MCBuilt
    {
        int Teams = 0;
        int MapText = 0;
        int Options = 0;

        bool operator==(const MCBuilt&) const = default;
    };

    MCBuilt Built() const { return _Built; }

    /// <summary>What a player's presses do (and the tests'): each the model's action, as a click would.</summary>
    void PressBegin();
    /// <summary>The host's LET IN (the foot's button while anyone waits on MCO, in BEGIN PLANNING's place).</summary>
    void PressLetIn();
    void PressLeave();
    void PressJoin(uint32_t playerId, int8_t team);
    /// <summary>A card dropped on team <paramref name="team"/>'s place <paramref name="slot"/> (no team: the pool).</summary>
    void Drop(uint32_t playerId, int8_t team, int8_t slot);
    /// <summary>The host's typed points for team <paramref name="team"/> (commas allowed), as the box takes them.</summary>
    void TypePoints(int8_t team, std::string_view typed);
    /// <summary>The host's tech base switch for team <paramref name="team"/>.</summary>
    void PickTechBase(int8_t team, int8_t techBase);
    /// <summary>A chat line sent, to the player's team or to all, as ENTER in the chat's box sends it.</summary>
    void Say(std::string_view text, bool toTeam);
    void PressChooseMap();
    void PressOptions();
    void PressUpdate();
    /// <summary>
    /// Port-only (Redux HD; SPEC-mco-hosting.md's "REMOVE"): the host's REMOVE on another player's card (a right-click
    /// on it, or Enter with the keys on it), asked first: "Remove Ann from the game? They can't come back for 10
    /// minutes." (MCRemove::KeptOutFor), its REMOVE taking them out (MCRemove::Player). Nothing for a guest, or on the
    /// host's own card.
    /// </summary>
    void PressRemove(uint32_t playerId);
    /// <summary>
    /// The host's REMOVE on the card of MCO's waiting player <paramref name="name"/>, asked the same way. Port-only
    /// (Redux HD): the card of seat <paramref name="seat"/> (its MCO id) when given, as MCO names its new guests alike.
    /// </summary>
    void PressRemoveWaiting(const std::string& name, const std::string& seat = {});

    void OnFrame() override;
    /// <summary>Enter with the keys on a card the host removes asks REMOVE's question (the chat's box keeps its Enter).</summary>
    bool OnKey(int key, int modifiers) override;
    void OnDestroy() override;

protected:
    void MakeModels(Rml::Context& context) override;
    void OnLoaded(Rml::ElementDocument& document) override;
    void OnShow() override;
    void OnHide() override;
    MCOptionalRef<Rml::Element> FirstFocus(Rml::ElementDocument& document) override;

private:
    /// <summary>A team's place as the document binds it.</summary>
    struct MCSlot
    {
        bool Open = true;
        int Id = 0;
        std::string Name;
        std::string Colour;
        bool Host = false;
        bool Me = false;

        bool operator==(const MCSlot&) const = default;
    };

    /// <summary>A player on no team (a type of its own: the model binds one list to each row type).</summary>
    struct MCCard
    {
        int Id = 0;
        std::string Name;
        std::string Colour;
        bool Host = false;
        bool Me = false;

        bool operator==(const MCCard&) const = default;
    };

    /// <summary>One of MCO's players waiting, after the players on no team: its name and its mark ("Waiting").</summary>
    struct MCWaitingCard
    {
        std::string Name;
        std::string Mark;
        /// <summary>Port-only (Redux HD): its seat's MCO id (the host's; a guest's cards have none), which REMOVE takes out.</summary>
        std::string Seat;

        bool operator==(const MCWaitingCard&) const = default;
    };

    struct MCOption
    {
        std::string Name;
        std::string Value;
        bool Off = false;

        bool operator==(const MCOption&) const = default;
    };

    /// <summary>The model's room copied into what the document binds, each change said.</summary>
    void ShowRoom();
    void ShowTeams(const std::vector<MCRoomModel::MCPlayer>& players,
                   const std::vector<MCMcoSeats::MCWaiting>& waiting);
    void ShowMatch();
    void ShowChat();
    void ShowFoot(const std::vector<MCRoomModel::MCPlayer>& players, const std::vector<MCMcoSeats::MCWaiting>& waiting);
    /// <summary>
    /// Port-only (Redux HD): the foot's line while anyone waits on MCO (<paramref name="waiting"/>): who waits, or for
    /// the host whom LET IN waits for to get ready, or that it failed; empty while no one waits.
    /// </summary>
    std::string McoLine(const std::vector<MCMcoSeats::MCWaiting>& waiting) const;
    /// <summary>The host's switches and points boxes set from the model (not a box being typed in).</summary>
    void ShowControls();
    /// <summary>Port-only (Redux HD): REMOVE's question for <paramref name="name"/>, its REMOVE running <paramref name="remove"/>.</summary>
    void AskRemove(std::string_view name, std::function<void()> remove);
    /// <summary>REMOVE on the card <paramref name="card"/> (a removable one: another player's, the host's room).</summary>
    void RemoveCard(const Rml::Element& card);
    /// <summary>The name on another player's card in the room, <paramref name="playerId"/>'s; none without one.</summary>
    std::optional<std::string> OtherPlayerName(uint32_t playerId) const;
    /// <summary>The card the keys are on, when the host removes it (not its TEAM 1 or TEAM 2); none otherwise.</summary>
    MCOptionalRef<const Rml::Element> CardWithKeys() const;
    /// <summary>The hint line's keys: ENTER removes while the keys are on a card the host removes, else says a line.</summary>
    void ShowCardKeys();
    /// <summary>The model's value <paramref name="name"/> set to <paramref name="now"/>, said when it changed.</summary>
    template <typename T> void Keep(const char* name, T& value, T now);

    std::unique_ptr<MCRmlModel> _Model;
    /// <summary>The card being dragged (its player's id).</summary>
    std::optional<uint32_t> _Dragged;

    // What the document binds (the model's values at its top level).
    std::string _Eyebrow;
    std::string _Name;
    std::string _Access;
    std::string _Code;
    int _Count = 0;
    int _Most = 0;
    bool _Hosting = false;
    bool _CanTeams = false;
    bool _CanForces = false;
    std::string _Tech1Name;
    std::string _Tech2Name;
    std::string _Points1;
    std::string _Points2;
    bool _Full1 = false;
    bool _Full2 = false;
    std::vector<MCSlot> _Slots1;
    std::vector<MCSlot> _Slots2;
    std::vector<MCCard> _Pool;
    std::vector<MCWaitingCard> _Waiting;
    bool _HasMap = false;
    std::string _MapTitle;
    /// <summary>The decorator that draws the map's picture.</summary>
    std::string _MapPicture;
    std::string _MapTime;
    std::vector<MCDescriptionLine> _MapLines;
    std::string _OptionsWord;
    std::vector<MCOption> _Opts;
    /// <summary>The chat's lines as the document binds them (logistics/MCChatView, stage 8's too).</summary>
    MCChatView _Chat;
    bool _CanTeamChat = false;
    std::string _UpdateLine;
    std::string _Waits;
    std::string _WaitName;
    std::string _WaitColour;
    std::string _WaitWhat;
    /// <summary>Port-only (Redux HD): the foot's line while anyone waits on MCO (<see cref="McoLine"/>).</summary>
    std::string _McoLine;
    bool _CanBegin = false;
    /// <summary>The host's button at the foot: LET IN while anyone waits (and whether it's on), else BEGIN PLANNING.</summary>
    bool _LetsIn = false;
    bool _CanLetIn = false;
    std::string _StartWord;
    bool _StartOn = false;
    /// <summary>Port-only (Redux HD): REMOVE's question while it shows (closed with the room).</summary>
    MCGuiHandle<MCQuestionWindow> _Question;
    /// <summary>
    /// Port-only (Redux HD): what the teams' places, the map's description and the match options were last built from
    /// (the players and MCO's waiting ones; the description; what the match plays and who can play it, as numbers):
    /// each is built again only when it changes, not every frame. None before the first.
    /// </summary>
    std::optional<std::pair<std::vector<MCRoomModel::MCPlayer>, std::vector<MCMcoSeats::MCWaiting>>> _TeamsFrom;
    std::optional<std::vector<std::string>> _MapTextFrom;
    std::optional<std::vector<uint32_t>> _OptionsFrom;
    MCBuilt _Built;
    /// <summary>
    /// Port-only (the WIP 14 review): the controls each frame sets, kept as the document loads (each frame looked them
    /// up by id, a walk of the whole document each): the teams' tech bases and points, the chat's switch and box.
    /// </summary>
    static constexpr size_t TeamBoxes = MCRoomModel::Team2;
    std::array<Rml::ObserverPtr<Rml::Element>, TeamBoxes> _TechBoxes;
    std::array<Rml::ObserverPtr<Rml::Element>, TeamBoxes> _PointsBoxes;
    Rml::ObserverPtr<Rml::Element> _ToSwitch;
    Rml::ObserverPtr<Rml::Element> _SayBox;
    /// <summary>
    /// Port-only (Redux HD): the points box a press has just given the focus, whose number its click selects again (the
    /// press put the caret where it landed); none once the box loses it.
    /// </summary>
    std::optional<size_t> _PointsJustFocused;
};

/// <summary>
/// The remade room shown in the 1998 room's place (its session screen hidden). Port-only (stage 9): where it can't be
/// read, the game stops (MCRmlFlow::Needed).
/// </summary>
void ShowRoomScreen();

/// <summary>The remade room hidden (the 1998 room hidden, or another screen come up).</summary>
void HideRoomScreen();

/// <summary>Where the room is, as its eyebrow names it: "Internet", "LAN", or "Multiplayer" for a launcher's.</summary>
std::string RoomPlace();

/// <summary>The remade room (none before it first showed, or once the menus stopped).</summary>
MCGuiHandle<MCRoomScreen> RoomScreen();

/// <summary>Whether the remade room shows.</summary>
bool RoomScreenShown();

/// <summary>
/// Whether the remade room shows with nothing over it (no MATCH OPTIONS, CHOOSE MAP, dialog or notice): the notices'
/// turn, as the main menu's (MCMainMenuScreens::MainOnTop).
/// </summary>
bool RoomScreenOnTop();

/// <summary>
/// Port-only (SPEC-menus.md's stage 4, a launcher's way in): a launcher's game on the painting alone
/// (<c>ui/launcher.rml</c>) while it joins its room, the join's dialog over it: "Joining Steel Rain..." ("Joining the
/// game..." until the room's name is known, as with a bare <c>-join</c>), or its host's "Setting up your game...";
/// CANCEL (and Escape) ends the game. The room opening hides it. It stands in the 1998 ready room's place, which is gone.
/// </summary>
class MCLauncherScreen final : public MCRmlScreen
{
public:
    MCLauncherScreen();

    /// <summary>What the join's dialog says now (its heading).</summary>
    static std::string JoinLine();

    void OnFrame() override;

protected:
    void OnShow() override;

private:
    /// <summary>The join's dialog said (again, when its line changed).</summary>
    void Say();

    std::string _Said;
};

/// <summary>
/// The launcher's join shown in the 1998 ready room's place (logistics' ConnectScreen, hidden). Port-only (stage 9):
/// where it can't be read, the game stops (MCRmlFlow::Needed).
/// </summary>
void ShowLauncherScreen();

/// <summary>Whether the launcher's join shows.</summary>
bool LauncherScreenShown();
