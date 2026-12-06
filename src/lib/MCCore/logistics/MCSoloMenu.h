#pragma once

// Port-only (SPEC-menus.md, "Main menu", SOLO MISSIONS; SPEC-campaigns.md, "Its solo missions"; you, 6 Dec: direction A):
// SOLO MISSIONS, a screen of its own (ui/solo.rml) in LOAD GAME's place over the painting, as CAMPAIGNS is: where the
// missions come from on a stepper over the list (MechCommander Gold's three, each fan campaign's package in CAMPAIGNS'
// order, YOUR MISSIONS last with any: logistics/MCSoloMissions), its count and wins beside it; the missions one a line
// (MISSION, TONS, RP, WON) in their files' order; the picked one's page beside them (its name, where it's from, TONS, RP,
// WON and its briefing map; why it can't start, PLAY off). A package not got: its page (MISSIONS, SIZE, its download's
// sentence and meter) and its download's action (GET, STOP, RESUME, RETRY, RESTART) in PLAY's place. BACK at the foot's
// left, the main action at its right. PLAY changes the game's data to the mission's package as CAMPAIGNS' CONTINUE does
// (MCMainMenuScreens::Play); a win comes back here, the mission picked and marked WON. The flow's "solo missions" kind
// (logistics/MCMenuScreens): opened from the main menu's SOLO MISSIONS; BACK and Escape to the main menu; it gives way to
// the briefing PLAY opens (Escape there to the main menu, as 1998's LOAD MISSION's).

#include "gui/MCScreenFlow.h"
#include "logistics/MCMainMenuModel.h"
#include "logistics/MCSoloMissions.h"
#include "ui/MCRmlPictureSlot.h"
#include "ui/MCRmlScreen.h"

class MCRmlModel;

/// <summary>SOLO MISSIONS.</summary>
class MCSoloScreen final : public MCRmlScreen
{
public:
    /// <summary>A source on the stepper, as it shows: where its missions come from, and its package's stage.</summary>
    struct MCChoice
    {
        MCSoloMissions::MCFrom From = MCSoloMissions::MCFrom::Gold;
        /// <summary>Its package (none: the release's own data); its name on the stepper, its credit on its page.</summary>
        std::optional<std::string> Package;
        std::string Name;
        std::string Credit;
        /// <summary>Its package's stage and words (the release's own: got).</summary>
        MCMainMenuModel::MCPackageState State;
        /// <summary>A package not got: its size, its solo missions (none: not known) and its campaigns, on its page.</summary>
        std::string Size;
        std::optional<uint64_t> Solos;
        size_t Campaigns = 0;
        /// <summary>Its missions as listed (MCSoloMissions::Sources'), each with its win; none for a package not got.</summary>
        std::vector<MCSoloMissions::MCMission> Missions;
        std::vector<std::optional<SDL_Time>> Won;
    };

    /// <summary>A row of the list, as it shows.</summary>
    struct MCRow
    {
        std::string Mission;
        std::string Tons;
        std::string Points;
        std::string Won;
        /// <summary>It can't start: dim, its page saying why.</summary>
        bool Off = false;
    };

    MCSoloScreen();
    ~MCSoloScreen() override;

    /// <summary>
    /// The stepper and list filled again from the single missions as last looked at: on <paramref name="fresh"/>, on the
    /// first source's first mission, else the source and mission picked kept picked (back from a win).
    /// </summary>
    void SetUp(bool fresh);

    /// <summary>The sources, the one shown, its rows and the picked row (-1 for none).</summary>
    const std::vector<MCChoice>& Choices() const { return _Choices; }
    int Chosen() const { return _Chosen; }
    const std::vector<MCRow>& Rows() const { return _Rows; }
    int Picked() const { return _Picked; }

    /// <summary>The main action's word ("Play"; a package not got's "Get", "Stop", ...; empty for none) and whether it's off.</summary>
    const std::string& MainWord() const { return _MainWord; }
    bool MainOff() const { return _MainOff; }
    /// <summary>The page's sentence (why the mission can't start; the download's, its error, or why it waits).</summary>
    const std::string& PageSay() const { return _PageSay; }
    /// <summary>The line beside the stepper ("185 missions · 9 won", "17.2 MB to download").</summary>
    const std::string& StepLine() const { return _StepLine; }

    /// <summary>The map its page wants (its source; empty with none), and the one drawn: none while it's read.</summary>
    const std::string& PictureSource() const { return _Picture.Wanted(); }
    const std::string& PictureShown() const { return _Picture.Drawn(); }

    /// <summary>Shows source <paramref name="choice"/>, on its first mission, as the stepper does.</summary>
    void Choose(int choice);
    /// <summary>Picks row <paramref name="row"/> (-1 for none), as a click does.</summary>
    void Pick(int row);
    /// <summary>The main action: PLAY the picked mission; a package not got's download's action.</summary>
    void PressMain();

    /// <summary>Left and Right on the list: the source before or after.</summary>
    bool OnKey(int key, int modifiers) override;
    void OnFrame() override;
    void OnDestroy() override;

protected:
    void MakeModels(Rml::Context& context) override;
    void OnLoaded(Rml::ElementDocument& document) override;
    void OnShow() override;
    void OnHide() override;
    /// <summary>The picked mission's row, scrolled into the list's room.</summary>
    MCOptionalRef<Rml::Element> FirstFocus(Rml::ElementDocument& document) override;

private:
    /// <summary>The sources made again from the single missions as looked at and the packages as the updater has them.</summary>
    void MakeChoices();
    /// <summary>
    /// Source <paramref name="choice"/> shown from the keys or the stepper (<see cref="Choose"/>), the keys' focus on its
    /// list's picked row unless the stepper has it.
    /// </summary>
    void ShowSource(int choice);
    /// <summary>The list made from the source shown, the picked mission's page, the buttons, the hint line's keys.</summary>
    void ShowChoice();
    void ShowPick();
    void Changed();
    /// <summary>The source shown and the mission picked; none without one.</summary>
    MCOptionalRef<const MCChoice> ChosenChoice() const;
    MCOptionalRef<const MCSoloMissions::MCMission> PickedMission() const;

    std::unique_ptr<MCRmlModel> _Model;
    std::vector<MCChoice> _Choices;
    /// <summary>The single missions' and the updater's revisions the screen shows.</summary>
    uint64_t _Revision = 0;
    uint64_t _UpdaterRevision = 0;
    /// <summary>The picked mission's briefing map, read on the menus' readers, drawn once made.</summary>
    MCRmlPictureSlot _Picture;

    // The model's values.
    int _Chosen = 0;
    bool _Stepper = false;
    std::string _ChoiceWords;
    std::string _Count;
    std::string _StepLine;
    std::vector<MCRow> _Rows;
    int _Picked = -1;
    std::string _Empty;
    bool _MissionPage = false;
    bool _PackagePage = false;
    std::string _PageName;
    std::string _PageBy;
    std::string _PageTons;
    std::string _PagePoints;
    std::string _PageWon;
    std::string _PageMissions;
    std::string _PageSize;
    std::string _PageWith;
    std::string _PageSay;
    bool _SayFailed = false;
    std::string _Meter;
    std::string _MainWord;
    bool _MainIsMain = true;
    bool _MainOff = false;
};

namespace MCSoloMenu
{
    /// <summary>The flow's kind for SOLO MISSIONS ("solo missions"), kept: each showing fills it again after a look.</summary>
    MCScreenFlow::MCScreenKind Kind();

    /// <summary>The screen, while the game's menus have it (made by the kind's Prepare).</summary>
    MCOptionalRef<MCSoloScreen> Screen();

    /// <summary>The main menu's SOLO MISSIONS: the screen opened through the flow, on the first source's first mission.</summary>
    void Open();

    /// <summary>
    /// The single missions looked at off the game's thread while the main menu shows (its read-ahead), so the press finds
    /// every package's read.
    /// </summary>
    void LookAhead();

    /// <summary>
    /// The way back from a won single mission (MCMission's): the screen shown at once (dark already), the mission won
    /// picked, the main menu under it.
    /// </summary>
    void ShowBack();

    /// <summary>The words: its place (the dialogs' over it), the stepper's own sources, the main action's.</summary>
    inline constexpr std::string_view Place = "Solo missions";
    inline constexpr std::string_view GoldName = "MechCommander Gold";
    inline constexpr std::string_view YoursName = "Your missions";
    inline constexpr std::string_view PlayWord = "Play";
}
