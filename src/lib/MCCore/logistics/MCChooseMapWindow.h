#pragma once

// Port-only (SPEC-menus.md's stage 4, CHOOSE MAP): the host's window over the remade room (ui/choose_map.rml), the
// room's CHOOSE MAP or CHANGE: the maps the room can play (logistics/MCMatchMaps; not 1998's NA maps, which the match
// options' ARTILLERY OFF and PROBES OFF stand in for), each with its file, the points each team starts with and its
// time limit; beside them the picked one's picture, points, time limit and description. CHOOSE (Enter, or a double
// click on a map) loads it into the room, as 1998's LOAD MAP did; CANCEL (Escape) goes back.

#include "logistics/MCMatchMaps.h"
#include "ui/MCRmlScreen.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class MCRmlModel;

/// <summary>
/// A map's description as CHOOSE MAP and the room bind it (<c>ui/choose_map.rml</c>, <c>ui/room.rml</c>): a row's words
/// and its kind ("text", "label", "rule" or "cut": MCDescriptionKind), which its markup shows it by.
/// </summary>
struct MCDescriptionLine
{
    std::string Text;
    std::string Kind;

    bool operator==(const MCDescriptionLine&) const = default;
};

/// <summary>A description's rows (MCDescriptionRows) as CHOOSE MAP and the room bind them.</summary>
std::vector<MCDescriptionLine> MCDescriptionLines(const std::vector<MCDescriptionRow>& rows);

/// <summary>A description's lines bound in <paramref name="model"/> as <paramref name="name"/>.</summary>
void MCBindDescription(MCRmlModel& model, const std::string& name, std::vector<MCDescriptionLine>& lines);

/// <summary>A description's scroller (its id <paramref name="id"/>) back at its top: a new map's.</summary>
void MCDescriptionToTop(MCOptionalRef<Rml::ElementDocument> document, const char* id);

/// <summary>CHOOSE MAP's window (<c>ui/choose_map.rml</c>).</summary>
class MCChooseMapWindow final : public MCRmlScreen
{
public:
    MCChooseMapWindow();
    ~MCChooseMapWindow() override;

    /// <summary>Opens over the room, the maps read afresh, the room's map picked (none: the first).</summary>
    void OpenOver(std::string_view roomsMap);

    /// <summary>What CHOOSE does with the map picked (its file, as the room loads it).</summary>
    std::function<void(const std::string& file)> Choosing;

    /// <summary>The maps listed, and which is picked (-1: none).</summary>
    const std::vector<MCMatchMap>& Maps() const { return _Maps; }
    int Picked() const { return _Picked; }
    /// <summary>The picked map's description as it shows (its paragraphs and banners).</summary>
    const std::vector<MCDescriptionLine>& PickLines() const { return _PickLines; }
    /// <summary>For the tests: the times the maps' files were read (<see cref="ReadMaps"/>).</summary>
    uint64_t MapsRead() const { return _MapsRead; }

    /// <summary>What a player's presses do (and the tests'): a map picked, CHOOSE, CANCEL.</summary>
    void Pick(int at);
    void PressChoose();
    void PressCancel();

    /// <summary>The picked map's facts as the window says them: "300,000 RP a team. No time limit.".</summary>
    static std::string FactsOf(const MCMatchMap& map);

    void OnFrame() override;
    void OnDestroy() override;

protected:
    void MakeModels(Rml::Context& context) override;
    void OnLoaded(Rml::ElementDocument& document) override;
    void OnHide() override;
    bool OnKey(int key, int modifiers) override;

private:
    /// <summary>A map as the list binds it.</summary>
    struct MCRow
    {
        std::string Name;
        std::string File;
        std::string Points;
        std::string Time;

        bool operator==(const MCRow&) const = default;
    };

    /// <summary>The list and the picked map's side put in the model.</summary>
    void ShowMaps();
    void ShowPick();

    /// <summary>
    /// The keys' focus put on the picked map once its row is laid out (the list's rows come with the model's next
    /// update), the list scrolled to it: the arrows then move the pick.
    /// </summary>
    void FocusPicked();

    /// <summary>A map's file as the window lists it: its name, where it is, its size and when it was written.</summary>
    struct MCMapFile
    {
        std::string Name;
        bool InUserFolder = false;
        bool InLauncherFolder = false;
        bool InGameFolder = false;
        uintmax_t Bytes = 0;
        std::filesystem::file_time_type Written{};

        bool operator==(const MCMapFile&) const = default;
    };

    /// <summary>
    /// Port-only (the WIP 13 review): every room packet the game finds (MCMatchMaps), read once and again only when
    /// their files change (a map added, taken away or written again): CHOOSE MAP's opening read all 37 every time.
    /// </summary>
    const std::vector<MCMatchMap>& ReadMaps();

    /// <summary>
    /// Port-only (the WIP 13 review): the picture <paramref name="source"/> shows as the picked map's from now on
    /// (none: no map), the one before let go of (<see cref="LetPreviewGo"/>).
    /// </summary>
    void ShowPreview(std::string source);
    /// <summary>
    /// The picked map's picture let go of (Rml::ReleaseTexture), unless the room shows it: RmlUi kept every map's
    /// looked at, 7.5 MiB each with the HD pack on the CPU and the GPU, until an HD toggle or the game quit.
    /// </summary>
    void LetPreviewGo();

    std::unique_ptr<MCRmlModel> _Model;
    /// <summary>The picked map's row still waits for the keys' focus (the window just opened).</summary>
    bool _FocusPicked = false;
    std::vector<MCMatchMap> _Maps;
    std::vector<MCRow> _Rows;
    int _Picked = -1;
    std::string _PickName;
    /// <summary>The picked map's picture, a decorator (MCRmlArt::TerrainPicture).</summary>
    std::string _PickPicture;
    std::string _PickFacts;
    std::vector<MCDescriptionLine> _PickLines;
    /// <summary>The maps read, and the files they were read from (<see cref="ReadMaps"/>).</summary>
    std::vector<MCMatchMap> _Read;
    std::optional<std::vector<MCMapFile>> _ReadFrom;
    uint64_t _MapsRead = 0;
    /// <summary>
    /// The picked map's picture (its source), the room's map's (the room shows it), and the room's map's before its
    /// last CHOOSE, which the room stops showing once it shows the one chosen.
    /// </summary>
    std::string _Preview;
    std::string _RoomsPreview;
    std::string _RoomsPreviewBefore;
};

/// <summary>
/// CHOOSE MAP's window opened over the remade room, the room's map (<paramref name="roomsMap"/>, its file; none: empty)
/// picked, CHOOSE doing <paramref name="choosing"/>. Port-only (stage 9): where it can't be read, the game stops
/// (MCRmlFlow::Broken).
/// </summary>
void ShowChooseMapWindow(std::string_view roomsMap, std::function<void(const std::string& file)> choosing);

/// <summary>CHOOSE MAP's window (none before it first opened).</summary>
MCGuiHandle<MCChooseMapWindow> ChooseMapWindow();

/// <summary>Whether CHOOSE MAP's window shows.</summary>
bool ChooseMapWindowShown();
