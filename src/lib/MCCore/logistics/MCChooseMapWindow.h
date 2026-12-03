#pragma once

// Port-only (SPEC-menus.md's stage 4, CHOOSE MAP): the host's window over the remade room (ui/choose_map.rml), the
// room's CHOOSE MAP or CHANGE: the maps the room can play (logistics/MCMatchMaps; not 1998's NA maps, which the match
// options' ARTILLERY OFF and PROBES OFF stand in for), each with its file, the points each team starts with and its
// time limit; beside them the picked one's picture, points, time limit and description. CHOOSE (Enter, or a double
// click on a map) loads it into the room, as 1998's LOAD MAP did; CANCEL (Escape) goes back.

#include "logistics/MCMatchMaps.h"
#include "ui/MCRmlScreen.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

class MCRmlModel;

namespace MCRmlArt
{
    class MCPicturesAhead;
}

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

    /// <summary>
    /// Opens over the room, the maps as last looked at (MCMatchMapCatalogue, a look for changes started), the room's map
    /// picked (none: the first).
    /// </summary>
    void OpenOver(std::string_view roomsMap);

    /// <summary>What CHOOSE does with the map picked (its file, as the room loads it).</summary>
    std::function<void(const std::string& file)> Choosing;

    /// <summary>The maps listed, and which is picked (-1: none).</summary>
    const std::vector<MCMatchMap>& Maps() const { return _Maps; }
    int Picked() const { return _Picked; }
    /// <summary>Port-only (Redux HD): the picked fan map's credit line, shown under its name; empty for none.</summary>
    const std::string& PickBy() const { return _PickBy; }
    /// <summary>The picked map's description as it shows (its paragraphs and banners).</summary>
    const std::vector<MCDescriptionLine>& PickLines() const { return _PickLines; }
    /// <summary>For the tests: whether the pictures of the maps beside the picked one are read and made (none: true).</summary>
    bool NeighboursIn();
    /// <summary>
    /// For the tests: how many of the pictures of the maps beside the picked one are being read (those drawn and kept
    /// aren't: the pick just left's).
    /// </summary>
    size_t NeighboursRead() const;
    /// <summary>For the tests: whether the picked map's picture shows (not still being read, the one before shown).</summary>
    bool PictureIn() const { return _Preview == _PreviewShown; }

    /// <summary>What a player's presses do (and the tests'): a map picked, CHOOSE, CANCEL.</summary>
    void Pick(int at);
    void PressChoose();
    void PressCancel();

    /// <summary>The picked map's facts as the window says them: "300,000 RP a team. No time limit.".</summary>
    static std::string FactsOf(const MCMatchMap& map);

    /// <summary>
    /// Port-only (Redux HD, the fan maps): how many of the maps listed are 1998's, listed first (the fan maps after
    /// them, under their heading).
    /// </summary>
    int OriginalCount() const { return _FanFrom; }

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

    /// <summary>
    /// The catalogue's maps listed (MCMatchMapCatalogue: not the NA maps), the map picked kept (the room's as the window
    /// opens), the first when it's gone.
    /// </summary>
    void TakeMaps();
    /// <summary>
    /// Port-only (the WIP 14 review): the pictures of the maps beside the picked one read ahead on the menus' readers
    /// (MCRmlArt::ReadAhead), the ones before let go of: the next pick from the keys draws its picture without reading
    /// it in that frame.
    /// </summary>
    void ReadNeighbours();

    /// <summary>
    /// Port-only (the WIP 13 review): the picture <paramref name="source"/> is the picked map's from now on (none: no
    /// map), shown once it's in (<see cref="ShowPreviewIn"/>); the one picked before kept, the one before that let go of
    /// (<see cref="LetGo"/>).
    /// </summary>
    void ShowPreview(std::string source);
    /// <summary>
    /// Port-only (the WIP 15 review): the picked map's picture shown in the place of the one shown before, once it draws
    /// without a read on the game's thread (MCRmlArt::Drawable), its read started on the menus' readers until then; at
    /// once while the window isn't shown (its opening). Each frame until it's in.
    /// </summary>
    void ShowPreviewIn();
    /// <summary>
    /// A map's picture <paramref name="source"/> let go of (Rml::ReleaseTexture) once the window no longer holds it
    /// (picked, shown, just left) and the room doesn't show it: RmlUi kept every map's looked at, 7.5 MiB each with the HD
    /// pack on the CPU and the GPU, until an HD toggle or the game quit.
    /// </summary>
    void LetGo(const std::string& source);
    /// <summary>The window's map pictures let go of (<see cref="LetGo"/>): CANCEL, CHOOSE, the room gone.</summary>
    void LetPreviewGo();

    std::unique_ptr<MCRmlModel> _Model;
    /// <summary>The picked map's row still waits for the keys' focus (the window just opened).</summary>
    bool _FocusPicked = false;
    std::vector<MCMatchMap> _Maps;
    /// <summary>1998's maps' rows, then the fan maps' (Redux HD), and the first fan map's place in the maps.</summary>
    std::vector<MCRow> _Rows;
    std::vector<MCRow> _FanRows;
    int _FanFrom = 0;
    int _Picked = -1;
    std::string _PickName;
    /// <summary>Port-only (Redux HD): the picked fan map's authors; empty for 1998's or none named.</summary>
    std::string _PickBy;
    /// <summary>The picked map's picture, a decorator (MCRmlArt::TerrainPicture).</summary>
    std::string _PickPicture;
    std::string _PickFacts;
    std::vector<MCDescriptionLine> _PickLines;
    /// <summary>The catalogue's revision the list was made from, and the room's map as the window opened (its file).</summary>
    uint64_t _MapsRevision = 0;
    std::string _RoomsMap;
    /// <summary>
    /// The pictures of the maps beside the picked one, read ahead (<see cref="ReadNeighbours"/>), and those read for the
    /// pick before, kept until the picture they made ready for this pick is drawn.
    /// </summary>
    std::shared_ptr<MCRmlArt::MCPicturesAhead> _Neighbours;
    std::shared_ptr<MCRmlArt::MCPicturesAhead> _NeighboursBefore;
    /// <summary>
    /// The picked map's picture (its source), the room's map's (the room shows it), and the room's map's before its
    /// last CHOOSE, which the room stops showing once it shows the one chosen.
    /// </summary>
    std::string _Preview;
    std::string _RoomsPreview;
    std::string _RoomsPreviewBefore;
    /// <summary>
    /// Port-only (the WIP 15 review): the picture shown (the pick's once it's in, <see cref="ShowPreviewIn"/>), the
    /// pick's just before, kept, and the pick's own read while it isn't in (none: it was drawn or a neighbour read it).
    /// </summary>
    std::string _PreviewShown;
    std::string _PreviewLeft;
    std::shared_ptr<MCRmlArt::MCPicturesAhead> _PickRead;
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
