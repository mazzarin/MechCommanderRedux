#pragma once

// Port-only (SPEC-menus.md, stage 5): LOAD GAME and SAVE GAME remade, one RmlUi screen (ui/saves.rml) viewing the saves
// list (logistics/MCSaves) in either mode, and its window (ui/saves_dialog.rml) for DELETE's question, an overwrite's
// and the messages. The flow's "load" and "save" kinds (logistics/MCMenuScreens): opened from the main menu's LOAD GAME
// and SAVE GAME, LOAD going to where the save stands through the old briefing (MCLoadSaveMenu's LoadSavedGame), SAVE
// back to the campaign screen it was left from, BACK to the main menu.

#include "gui/MCScreenFlow.h"
#include "logistics/MCSaves.h"
#include "ui/MCRmlPictureSlot.h"
#include "ui/MCRmlScreen.h"

class MCRmlModel;

/// <summary>The saves dialog: a question with CANCEL and its answer, or a message with OK.</summary>
class MCSavesDialog final : public MCRmlScreen
{
public:
    MCSavesDialog();
    ~MCSavesDialog() override;

    /// <summary>What the window says and does.</summary>
    struct MCSay
    {
        std::string Question;
        std::string First;
        std::string Second;
        /// <summary>The answer's button ("Delete", "OK"); with <see cref="Asks"/>, CANCEL before it.</summary>
        std::string Answer;
        bool Asks = false;
        /// <summary>Run as the answer is pressed, the window hidden first.</summary>
        std::function<void()> Answered;
        /// <summary>A message's seconds before it closes itself, as if answered; 0 for none.</summary>
        double ClosesAfter = 0;
    };

    /// <summary>Shows the window saying <paramref name="say"/> over its screen.</summary>
    void Ask(MCSay say);

    /// <summary>What it says now (for the tests).</summary>
    const MCSay& Saying() const { return _Say; }

    /// <summary>The answer pressed: hidden, then its action.</summary>
    void Answer();

    void OnDestroy() override;
    /// <summary>Each frame while it shows: a message that closes itself closed once its time is up.</summary>
    void OnFrame() override;

protected:
    void MakeModels(Rml::Context& context) override;
    void OnLoaded(Rml::ElementDocument& document) override;
    /// <summary>A question (DELETE's, an overwrite's) on CANCEL, so a second Enter keeps the save; a message on its answer.</summary>
    MCOptionalRef<Rml::Element> FirstFocus(Rml::ElementDocument& document) override;

private:
    /// <summary>The hint line's keys: Enter's answer while it has the focus, and a question's Escape.</summary>
    void SetKeys();

    std::unique_ptr<MCRmlModel> _Model;
    MCSay _Say;
    double _ShownAt = 0;
    /// <summary>Whether Enter presses the answer now (the focus on it), as the hint line says.</summary>
    bool _EnterAnswers = false;
};

/// <summary>LOAD GAME and SAVE GAME.</summary>
class MCSavesScreen final : public MCRmlScreen
{
public:
    enum class MCMode : uint8_t
    {
        Load,
        Save,
    };

    /// <summary>A row of the list, as it shows.</summary>
    struct MCRow
    {
        std::string Mission;
        std::string Campaign;
        std::string When;
        std::string Points;
        std::string Date;
        /// <summary>Port-only (SPEC-campaigns.md): a removed fan campaign's save, dim, REMOVED in place of its facts.</summary>
        bool Removed = false;
    };

    MCSavesScreen();
    ~MCSavesScreen() override;

    /// <summary>
    /// The screen set for <paramref name="mode"/>, the saves read again and the list on <paramref name="campaign"/>
    /// (every campaign's without one) of <paramref name="package"/>'s data (port-only, SPEC-campaigns.md: a fan
    /// campaign's; none, the release's own): LOAD GAME with its newest save picked, SAVE GAME with none and the first
    /// free name typed.
    /// </summary>
    void SetUp(MCMode mode, std::optional<MCSaves::MCCampaign> campaign,
               std::optional<std::string> package = std::nullopt);

    MCMode Mode() const { return _Mode; }

    /// <summary>The list's rows, the picked one's index (-1 for none) and the save's name it stands for.</summary>
    const std::vector<MCRow>& Rows() const { return _Rows; }
    int Picked() const { return _Picked; }
    /// <summary>The saves the rows show, by name, in the rows' order.</summary>
    const std::vector<std::string>& Saves() const { return _Names; }
    std::optional<std::string> PickedSave() const;
    /// <summary>Port-only: the package whose save the picked row is (none: the release's own, or none picked).</summary>
    std::optional<std::string> PickedPackage() const;

    /// <summary>The campaign shown (none: ALL), and its package's (none: the release's own).</summary>
    std::optional<MCSaves::MCCampaign> Campaign() const { return _Campaign; }
    const std::optional<std::string>& Package() const { return _Package; }

    /// <summary>The name SAVE GAME's box holds.</summary>
    const std::string& Name() const { return _Name; }

    /// <summary>The picked save's map (its picture's source; empty with none).</summary>
    const std::string& MapSource() const { return _Map.Wanted(); }

    /// <summary>The map drawn beside the list (its source): the picked save's once it's made, none while it's read.</summary>
    const std::string& MapShown() const { return _Map.Drawn(); }

    /// <summary>The screen's window (made on first use).</summary>
    MCGuiHandle<MCSavesDialog> Dialog() const { return _Dialog; }

    /// <summary>Picks row <paramref name="row"/> (-1 for none), as a click does.</summary>
    void Pick(int row);

    /// <summary>The buttons: LOAD or SAVE (the main one), DELETE.</summary>
    void PressMain();
    void PressDelete();

    bool OnKey(int key, int modifiers) override;
    void OnDestroy() override;
    void OnFrame() override;

    /// <summary>Port-only (Redux HD): whether SAVE's write runs (its result shows once it's done).</summary>
    bool Writing() const { return _Writing.has_value(); }

    /// <summary>While SAVE's write runs, every key: none does anything until its result shows.</summary>
    bool TakesKeys() const override { return Writing(); }
    bool OnRawKey(const SDL_KeyboardEvent& key) override;

protected:
    void MakeModels(Rml::Context& context) override;
    void OnLoaded(Rml::ElementDocument& document) override;
    MCOptionalRef<Rml::Element> FirstFocus(Rml::ElementDocument& document) override;
    void OnHide() override;

private:
    /// <summary>The list filled again from the saves list, the save named <paramref name="keep"/> picked if listed.</summary>
    void Fill(std::optional<std::string> keep, const std::optional<std::string>& keepPackage);
    /// <summary>The picked save's facts (or SAVE GAME's "This save") and its map shown beside the list.</summary>
    void ShowPick();
    /// <summary>The switch, its words and the buttons set as the list and mode say.</summary>
    void SetControls();
    void Changed();
    /// <summary>The window, made on first use, saying <paramref name="say"/>.</summary>
    void Say(MCSavesDialog::MCSay say);
    void Load(const std::string& name, const std::optional<std::string>& package);
    void Save(const std::string& name);
    /// <summary>
    /// Port-only (SPEC-campaigns.md): the campaigns the stepper steps through with fan campaigns got (none without: the
    /// switch's three), after ALL: the release's two, then each package's (MCFanCampaign::Installed), and their names.
    /// </summary>
    void ReadCampaignChoices();
    /// <summary>SAVE's write of <paramref name="name"/> ended: the music on again, and how it went said.</summary>
    void ShowWritten(const std::string& name, MCSaves::MCWritten written);
    /// <summary>SAVE GAME's way out once saved: the campaign screen it was left from.</summary>
    static void BackToCampaign();

    std::unique_ptr<MCRmlModel> _Model;
    MCMode _Mode = MCMode::Load;
    std::optional<MCSaves::MCCampaign> _Campaign;
    std::optional<std::string> _Package;
    /// <summary>The saves the rows show, by name and package, in the rows' order.</summary>
    std::vector<std::string> _Names;
    std::vector<std::optional<std::string>> _Packages;
    /// <summary>
    /// Port-only: the stepper's campaigns after ALL (<see cref="ReadCampaignChoices"/>), by slot and package, and its
    /// words; whether it shows (fan campaigns got), and the picked save's removal said ("Exodus was removed.").
    /// </summary>
    std::vector<std::pair<MCSaves::MCCampaign, std::optional<std::string>>> _Choices;
    std::string _ChoiceWords;
    bool _Fans = false;
    std::string _PickRemoved;
    std::vector<MCRow> _Rows;
    int _Picked = -1;
    uint64_t _Revision = 0;
    std::string _Name;
    /// <summary>
    /// Port-only (Redux HD): the picked save's map beside the list, read on the menus' readers and drawn once made;
    /// dropped when the screen hides.
    /// </summary>
    MCRmlPictureSlot _Map{"map", "contain left top"};
    MCGuiHandle<MCSavesDialog> _Dialog;
    /// <summary>
    /// Port-only (Redux HD): the save SAVE writes, while its disk's work runs off the game's thread
    /// (MCSaves::BeginWrite): the screen takes no press until its result shows.
    /// </summary>
    std::optional<std::string> _Writing;

    // The model's values.
    std::string _Eyebrow;
    std::string _Title;
    std::string _Count;
    std::string _Empty;
    std::string _Does;
    bool _All = true;
    bool _Saving = false;
    bool _CanDelete = false;
    bool _CanMain = false;
    bool _PickShown = false;
    std::string _PickEyebrow;
    std::string _PickHeading;
    std::string _PickCampaign;
    std::string _PickOperation;
    std::string _PickMission;
    std::string _PickSaved;
    std::string _PickPoints;
    std::string _PickDate;
};

namespace MCSavesMenu
{
    /// <summary>The flow's kind for LOAD GAME (<paramref name="mode"/> Load, named "load") or SAVE GAME ("save").</summary>
    MCScreenFlow::MCScreenKind Kind(MCSavesScreen::MCMode mode);

    /// <summary>The screen, while the game's menus have it (made by the first kind's Prepare).</summary>
    MCOptionalRef<MCSavesScreen> Screen();

    /// <summary>
    /// Port-only (Redux HD): a screen's preparation <paramref name="pieces"/> for a screen that shows the saves (LOAD
    /// GAME, CAMPAIGNS): the saves looked at again off the game's thread from the change's start, and
    /// <paramref name="fill"/> (its piece named <paramref name="part"/>, a name that lasts: the frame log keeps it) once
    /// the document is read and the look is in; none when the screen can't be made.
    /// </summary>
    std::vector<MCScreenChange::MCPiece> FillAfterLook(std::vector<MCScreenChange::MCPiece> pieces,
                                                       std::string_view part, std::function<void()> fill);

    /// <summary>
    /// The same with another look: <paramref name="look"/>'s piece first (it begins the look), <paramref name="looked"/>'s
    /// after the document's read (it waits for the look), then <paramref name="fill"/>'s (SOLO MISSIONS': the single
    /// missions' look).
    /// </summary>
    std::vector<MCScreenChange::MCPiece> FillAfter(std::vector<MCScreenChange::MCPiece> pieces, std::string_view part,
                                                   std::function<void()> fill, MCScreenChange::MCPiece look,
                                                   MCScreenChange::MCPiece looked);

    /// <summary>
    /// Port-only (stage 7): LOAD GAME opened through the flow on <paramref name="campaign"/>'s saves (a campaign's LOAD
    /// in CAMPAIGNS), of <paramref name="package"/>'s data (none: the release's own); every campaign's without one, as
    /// the main menu's LOAD GAME opens.
    /// </summary>
    void OpenLoad(std::optional<MCSaves::MCCampaign> campaign, std::optional<std::string> package = std::nullopt);

    /// <summary>
    /// The words: "This save couldn't be loaded.", the save's, the name's, the disk's and the delete's refusals, the saved
    /// message, the questions.
    /// </summary>
    inline constexpr std::string_view RefusedText = "This save couldn't be loaded.";
    inline constexpr std::string_view DiskFullText = "Couldn't save: the disk is full.";
    inline constexpr std::string_view SaveFailedText = "Couldn't save the game.";
    inline constexpr std::string_view NameRefusedText = "That name can't be used.";
    inline constexpr std::string_view DeleteFailedText = "Couldn't delete the save.";
    inline constexpr std::string_view SavedText = "Game saved.";
    inline constexpr std::string_view DeleteQuestion = "Delete this save?";
    inline constexpr std::string_view OverwriteQuestion = "Overwrite this saved game?";
    /// <summary>"Game saved." closes itself after this long, as 1998's did.</summary>
    inline constexpr double SavedSeconds = 3.0;
}
