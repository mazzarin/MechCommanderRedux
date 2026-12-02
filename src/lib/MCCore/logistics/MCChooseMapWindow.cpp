#include "stdafx.h"
#include "logistics/MCChooseMapWindow.h"
#include "ui/MCRmlArt.h"
#include "ui/MCRmlFlow.h"
#include "ui/MCRmlLayer.h"
#include "ui/MCRmlMenus.h"
#include "ui/MCRmlModel.h"
#include "lib/MCFile.h"
#include "main/MCGamePaths.h"
#include "platform/MCFileSystem.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Input.h>

#include <algorithm>
#include <array>
#include <span>

namespace
{
    constexpr const char* WindowDocument = "choose_map.rml";
    constexpr const char* ModelName = "choose";
    /// <summary>The list of maps and its rows (choose_map.rml's).</summary>
    constexpr const char* ListId = "list";
    constexpr const char* RowClass = "list-row";
    /// <summary>The keys' focus ring (the kit's pseudo-class).</summary>
    constexpr const char* FocusVisible = "focus-visible";
    constexpr std::string_view FactsFormat = "{} RP a team. {}";
    constexpr std::string_view TwoTeamsFormat = "{} and {} RP.";
    /// <summary>The list's points when the teams' differ.</summary>
    constexpr std::string_view BothTeamsFormat = "{} / {}";
    constexpr std::string_view TimeLimitFormat = "Time limit {}.";
    constexpr std::string_view NoTimeLimit = "No time limit.";
    constexpr std::string_view TimeFormat = "{}:{:02}";
    constexpr uint32_t SecondsAMinute = 60;
    /// <summary>The picked map's description's scroller (choose_map.rml's).</summary>
    constexpr const char* WordsId = "pick-words";
    /// <summary>A description's row's kinds as its markup names them (MCDescriptionKind's order).</summary>
    constexpr std::array<std::string_view, 4> DescriptionKinds = {"text", "label", "rule", "cut"};
    static_assert(DescriptionKinds.size() == static_cast<size_t>(MCDescriptionKind::Cut) + 1);

    MCGuiHandle<MCChooseMapWindow>& Made()
    {
        static MCGuiHandle<MCChooseMapWindow> made;
        return made;
    }

    /// <summary>A time limit as the list writes it ("15:00"); empty for none.</summary>
    std::string TimeOf(const MCMatchMap& map)
    {
        return map.Seconds.has_value() && *map.Seconds > 0
                   ? std::format(TimeFormat, *map.Seconds / SecondsAMinute, *map.Seconds % SecondsAMinute)
                   : std::string();
    }

    /// <summary>Whether <paramref name="map"/>'s file is <paramref name="file"/>, whatever its capitals.</summary>
    bool IsFile(const MCMatchMap& map, std::string_view file)
    {
        return std::ranges::equal(
            map.File, file, [](char a, char b)
            { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
    }

    /// <summary>
    /// A map's picture RmlUi lets go of, read again at its next draw (and read ahead again, the WIP 14 review's: a
    /// revisit read it on the game's thread).
    /// </summary>
    void ReleasePreview(const std::string& source)
    {
        Rml::ReleaseTexture(source);
        MCRmlArt::TextureReleased(source);
    }

    /// <summary>A map's picture, its briefing picture's source (MCRmlArt::TerrainScheme).</summary>
    std::string PreviewOf(const MCMatchMap& map)
    {
        return std::format("{}{}", MCRmlArt::TerrainScheme, map.MapFile);
    }

    /// <summary>The map file a map's picture's source names (<see cref="PreviewOf"/>); none for none.</summary>
    std::string_view MapFileOf(std::string_view preview)
    {
        return preview.starts_with(MCRmlArt::TerrainScheme) ? preview.substr(MCRmlArt::TerrainScheme.size())
                                                            : std::string_view();
    }

    /// <summary>The points each team starts with as the list writes them: one figure, or each team's.</summary>
    std::string PointsOf(const MCMatchMap& map)
    {
        return map.Team1Points == map.Team2Points
                   ? MCGroupedPoints(map.Team1Points)
                   : std::format(BothTeamsFormat, MCGroupedPoints(map.Team1Points), MCGroupedPoints(map.Team2Points));
    }
}

std::vector<MCDescriptionLine> MCDescriptionLines(const std::vector<MCDescriptionRow>& rows)
{
    std::vector<MCDescriptionLine> lines;

    for (const MCDescriptionRow& row : rows)
    {
        lines.push_back(MCDescriptionLine{.Text = row.Text,
                                          .Kind = std::string(DescriptionKinds.at(static_cast<size_t>(row.Kind)))});
    }

    return lines;
}

void MCBindDescription(MCRmlModel& model, const std::string& name, std::vector<MCDescriptionLine>& lines)
{
    model.List(name, lines, std::pair{"text", &MCDescriptionLine::Text}, std::pair{"kind", &MCDescriptionLine::Kind});
}

void MCDescriptionToTop(MCOptionalRef<Rml::ElementDocument> document, const char* id)
{
    if (Rml::Element* words = document.has_value() ? document->get().GetElementById(id) : nullptr; words != nullptr)
    {
        words->SetScrollTop(0.0f);
    }
}

MCChooseMapWindow::MCChooseMapWindow()
{
    SetDocument(WindowDocument);
    Modal = true;
    Keys = {{"ENTER", "Choose"}, {"ESC", "Cancel"}};
    Back = [this] { Hide(); };
}

MCChooseMapWindow::~MCChooseMapWindow() = default;

std::string MCChooseMapWindow::FactsOf(const MCMatchMap& map)
{
    const std::string time = TimeOf(map);
    const std::string limit = time.empty() ? std::string(NoTimeLimit) : std::format(TimeLimitFormat, time);

    if (map.Team1Points != map.Team2Points)
    {
        return std::format(
            "{} {}", std::format(TwoTeamsFormat, MCGroupedPoints(map.Team1Points), MCGroupedPoints(map.Team2Points)),
            limit);
    }

    return std::format(FactsFormat, MCGroupedPoints(map.Team1Points), limit);
}

void MCChooseMapWindow::MakeModels(Rml::Context& context)
{
    _Model = std::make_unique<MCRmlModel>(context, ModelName);
    MCRmlModel& model = *_Model;
    // 1998's maps' rows, then the fan maps' (Redux HD), each row's fields alike.
    const auto rows = [&model](const std::string& name, std::vector<MCRow>& list)
    {
        model.List(name, list, std::pair{"name", &MCRow::Name}, std::pair{"file", &MCRow::File},
                   std::pair{"points", &MCRow::Points}, std::pair{"time", &MCRow::Time});
    };

    rows("maps", _Rows);
    rows("fan_maps", _FanRows);
    model.Value("fan_from", _FanFrom);
    model.Value("picked", _Picked);
    model.Value("pick_name", _PickName);
    model.Value("pick_by", _PickBy);
    model.Value("pick_picture", _PickPicture);
    model.Value("pick_facts", _PickFacts);
    MCBindDescription(model, "pick_lines", _PickLines);
    const auto at = [](const Rml::VariantList& arguments) { return arguments.empty() ? -1 : arguments[0].Get<int>(); };
    model.Event("pick", [this, at](const Rml::VariantList& arguments) { Pick(at(arguments)); });
    model.Event("choose",
                [this, at](const Rml::VariantList& arguments)
                {
                    Pick(at(arguments));
                    PressChoose();
                });
}

void MCChooseMapWindow::OnLoaded(Rml::ElementDocument& /*document*/)
{
    OnClick("cancel", [this] { PressCancel(); });
    OnClick("pick-map", [this] { PressChoose(); });
}

bool MCChooseMapWindow::OnKey(int key, int /*modifiers*/)
{
    // Enter chooses the map picked, wherever the keys' focus is.
    if (key == Rml::Input::KI_RETURN || key == Rml::Input::KI_NUMPADENTER)
    {
        PressChoose();
        return true;
    }

    return false;
}

void MCChooseMapWindow::OnFrame()
{
    // Port-only (the WIP 14 review): a look at the maps' files that found one changed (a map added, taken away or
    // written again since the window opened) lists them again, the map picked kept.
    MCMatchMapCatalogue& catalogue = MCMatchMapCatalogue::Game();
    catalogue.Update();

    if (catalogue.Revision() != _MapsRevision)
    {
        TakeMaps();
    }

    if (_FocusPicked)
    {
        FocusPicked();
    }

    // Port-only (the WIP 15 review): the picked map's picture, once read, in the place of the one shown meanwhile.
    if (_Preview != _PreviewShown)
    {
        ShowPreviewIn();
    }
}

void MCChooseMapWindow::FocusPicked()
{
    const MCOptionalRef<Rml::ElementDocument> document = Document();
    Rml::Element* list = document.has_value() ? document->get().GetElementById(ListId) : nullptr;

    if (list == nullptr || _Picked < 0)
    {
        _FocusPicked = false;
        return;
    }

    Rml::ElementList rows;
    list->GetElementsByClassName(rows, RowClass);
    std::erase_if(rows, [](Rml::Element* row) { return !row->IsVisible(); });

    if (static_cast<size_t>(_Picked) >= rows.size())
    {
        return;
    }

    _FocusPicked = false;
    Rml::Context* context = document->get().GetContext();
    Rml::Element* focused = context != nullptr ? context->GetFocusElement() : nullptr;
    Rml::Element& row = *rows[static_cast<size_t>(_Picked)];
    // The ring as it was: a keys player sees it on the map, a mouse player sees none.
    row.Focus(focused != nullptr && focused->IsPseudoClassSet(FocusVisible));
    row.ScrollIntoView(Rml::ScrollAlignment::Nearest);
}

void MCChooseMapWindow::OnDestroy()
{
    _Model.reset();
    MCRmlScreen::OnDestroy();
}

void MCChooseMapWindow::OpenOver(std::string_view roomsMap)
{
    // Port-only (the WIP 14 review): the maps as last looked at, at once, and a look for any change since started (taken
    // in as the window shows, OnFrame); only an opening before any look has ended waits for one.
    MCMatchMapCatalogue& catalogue = MCMatchMapCatalogue::Game();
    catalogue.Update();
    catalogue.Look();

    if (!catalogue.Current())
    {
        catalogue.Wait();
    }

    _RoomsMap = std::string(roomsMap);
    _Picked = -1;
    TakeMaps();

    // Port-only (the WIP 13 review): the room's map's picture (an NA map's too), which the room shows; the one it showed
    // before the last CHOOSE let go of once it shows another (unless picked now).
    LetGo(std::exchange(_RoomsPreviewBefore, std::string()));

    if (!Document().has_value())
    {
        if (const auto opened = Open(); !opened)
        {
            SDL_Log("Menus: CHOOSE MAP's window can't open: %s", opened.error().c_str());
        }

        return;
    }

    Show();
}

void MCChooseMapWindow::TakeMaps()
{
    const MCMatchMapCatalogue& catalogue = MCMatchMapCatalogue::Game();
    const std::string picked = _Picked >= 0 && static_cast<size_t>(_Picked) < _Maps.size()
                                   ? _Maps[static_cast<size_t>(_Picked)].File
                                   : _RoomsMap;
    _Maps = catalogue.Maps();
    _MapsRevision = catalogue.Revision();
    const auto rooms = std::ranges::find_if(_Maps, [this](const MCMatchMap& map) { return IsFile(map, _RoomsMap); });
    _RoomsPreview = rooms != _Maps.end() ? PreviewOf(*rooms) : std::string();
    // Port-only (the menus' playtest, 24 Nov): 1998's NA maps left out, the match options' ARTILLERY OFF and PROBES OFF
    // in their place. Only the list: a room whose host picked one (another build's) loads and plays it as before.
    // Port-only (Redux HD, the fan maps): and the fan maps the fan maps' table leaves out (a copy of another, one that
    // can't load, an NA twin).
    const size_t read = _Maps.size();
    std::erase_if(_Maps, [](const MCMatchMap& map) { return map.NoArtillery || !map.Listed; });
    SDL_Log("CHOOSE MAP: %zu maps (%zu NA maps or fan maps left out)", _Maps.size(), read - _Maps.size());
    // The map picked kept (the room's, as the window opens); the first when it's gone.
    const auto found = std::ranges::find_if(_Maps, [&picked](const MCMatchMap& map) { return IsFile(map, picked); });
    _Picked = _Maps.empty() ? -1 : found != _Maps.end() ? static_cast<int>(found - _Maps.begin()) : 0;
    _FocusPicked = true;
    ShowMaps();
}

void MCChooseMapWindow::ShowMaps()
{
    _Rows.clear();
    _FanRows.clear();

    // Port-only (Redux HD, the fan maps): 1998's maps, then the fan maps (the catalogue lists them after) in a list of
    // their own under its heading; a row's place in the maps is its list's place, past 1998's for a fan map.
    for (const MCMatchMap& map : _Maps)
    {
        (map.Fan ? _FanRows : _Rows)
            .push_back(MCRow{.Name = map.Name, .File = map.File, .Points = PointsOf(map), .Time = TimeOf(map)});
    }

    _FanFrom = static_cast<int>(_Rows.size());

    if (_Model != nullptr)
    {
        for (const char* name : {"maps", "fan_maps", "fan_from"})
        {
            _Model->Changed(name);
        }
    }

    ShowPick();
}

void MCChooseMapWindow::ShowPick()
{
    const bool any = _Picked >= 0 && static_cast<size_t>(_Picked) < _Maps.size();
    _PickName.clear();
    _PickBy.clear();
    _PickFacts.clear();
    _PickLines.clear();

    if (any)
    {
        const MCMatchMap& map = _Maps[static_cast<size_t>(_Picked)];
        _PickName = map.Name;
        _PickBy = map.By;
        _PickFacts = FactsOf(map);

        _PickLines = MCDescriptionLines(MCDescriptionRows(map.Description, false));
    }

    // A new map's description from its top.
    MCDescriptionToTop(Document(), WordsId);

    if (_Model != nullptr)
    {
        for (const char* name : {"picked", "pick_name", "pick_by", "pick_facts", "pick_lines"})
        {
            _Model->Changed(name);
        }
    }

    ShowPreview(any ? PreviewOf(_Maps[static_cast<size_t>(_Picked)]) : std::string());
    ReadNeighbours();
}

bool MCChooseMapWindow::NeighboursIn()
{
    return _Neighbours == nullptr || _Neighbours->Advance();
}

void MCChooseMapWindow::ReadNeighbours()
{
    const MCOptionalRef<MCRmlMenus> menus = MCRmlMenus::Running();
    std::vector<std::string> sources;

    for (const int at : {_Picked - 1, _Picked + 1})
    {
        if (_Picked >= 0 && at >= 0 && static_cast<size_t>(at) < _Maps.size())
        {
            sources.push_back(PreviewOf(_Maps[static_cast<size_t>(at)]));
        }
    }

    // The pictures read ahead for the pick before kept until this pick's picture (one of them) is drawn, the frame
    // after; those of the one before that let go of (what wasn't drawn is dropped).
    _NeighboursBefore = std::move(_Neighbours);
    _Neighbours = menus.has_value() && !sources.empty()
                      ? MCRmlArt::ReadAhead(sources, menus->get().Hd(), menus->get().Files())
                      : nullptr;
}

void MCChooseMapWindow::ShowPreview(std::string source)
{
    if (source == _Preview)
    {
        return;
    }

    // Port-only (the WIP 15 review): the pick just left kept, as its picture is the new pick's neighbour (let go of,
    // it was read again at once) and a step back draws it as it is; the one left before it let go of. The last pick's
    // own read, if it was still being read, dropped with it.
    const std::string before = std::exchange(_PreviewLeft, std::exchange(_Preview, std::move(source)));
    _PickRead.reset();
    LetGo(before);
    ShowPreviewIn();
}

void MCChooseMapWindow::ShowPreviewIn()
{
    if (_Preview == _PreviewShown)
    {
        return;
    }

    // Port-only (the WIP 15 review): the picked map's picture shows once it's in, read and decoded on the menus' readers
    // (a far click, an arrow held faster than the neighbours are read), never in the frame; the one shown stays until
    // then. As the window opens, at once (the room's map's is the room's already).
    const MCOptionalRef<MCRmlMenus> menus = MCRmlMenus::Running();

    if (Shown() && menus.has_value() && !_Preview.empty())
    {
        const std::span<const std::string> wanted(&_Preview, 1);
        const bool hd = menus->get().Hd();

        if (!MCRmlArt::Drawable(wanted, hd))
        {
            if (_PickRead == nullptr)
            {
                _PickRead = MCRmlArt::ReadAhead(wanted, hd, menus->get().Files());
            }

            if (!MCRmlArt::Drawable(wanted, hd))
            {
                return;
            }
        }
    }

    const std::string was = std::exchange(_PreviewShown, _Preview);
    _PickPicture = MCRmlArt::TerrainPicture(MapFileOf(_PreviewShown));

    if (_Model != nullptr)
    {
        _Model->Changed("pick_picture");
    }

    LetGo(was);
}

void MCChooseMapWindow::LetGo(const std::string& source)
{
    // Drawn again, it's read again; the frames drawing it keep theirs meanwhile (MCRmlRecorder). Never one the window
    // still holds, nor the room's.
    if (!source.empty() && source != _Preview && source != _PreviewShown && source != _PreviewLeft &&
        source != _RoomsPreview && source != _RoomsPreviewBefore)
    {
        ReleasePreview(source);
    }
}

void MCChooseMapWindow::LetPreviewGo()
{
    std::array<std::string, 3> held = {std::exchange(_Preview, {}), std::exchange(_PreviewShown, {}),
                                       std::exchange(_PreviewLeft, {})};
    _PickRead.reset();

    // Each once.
    for (size_t at = 0; at < held.size(); at++)
    {
        if (!std::ranges::contains(std::span(held).first(at), held[at]))
        {
            LetGo(held[at]);
        }
    }
}

void MCChooseMapWindow::OnHide()
{
    LetPreviewGo();
    _Neighbours.reset();
    _NeighboursBefore.reset();
}

size_t MCChooseMapWindow::NeighboursRead() const
{
    return _Neighbours != nullptr ? _Neighbours->Count() : 0;
}

void MCChooseMapWindow::Pick(int at)
{
    if (at < 0 || static_cast<size_t>(at) >= _Maps.size() || at == _Picked)
    {
        return;
    }

    _Picked = at;
    ShowPick();
}

void MCChooseMapWindow::PressChoose()
{
    if (_Picked < 0 || static_cast<size_t>(_Picked) >= _Maps.size())
    {
        return;
    }

    const std::string file = _Maps[static_cast<size_t>(_Picked)].File;
    SDL_Log("CHOOSE MAP: %s chosen", file.c_str());

    // The map chosen is the room's from now on: its picture stays as the window hides.
    if (_Preview != _RoomsPreview)
    {
        _RoomsPreviewBefore = std::exchange(_RoomsPreview, _Preview);
    }

    Hide();

    if (Choosing)
    {
        Choosing(file);
    }
}

void MCChooseMapWindow::PressCancel()
{
    if (Back)
    {
        Back();
    }
}

void ShowChooseMapWindow(std::string_view roomsMap, std::function<void(const std::string& file)> choosing)
{
    if (!Made())
    {
        Made() = MCRmlFlow::Menus().Menus().CreateChild<MCChooseMapWindow>([](MCChooseMapWindow&) {});
    }

    Made()->Choosing = std::move(choosing);
    Made()->OpenOver(roomsMap);

    // Port-only (stage 9): no 1998 mission list in its place.
    if (!Made()->Error().empty())
    {
        MCRmlFlow::Broken(std::format("CHOOSE MAP's window can't show: {}", Made()->Error()));
    }
}

MCGuiHandle<MCChooseMapWindow> ChooseMapWindow()
{
    return Made();
}

bool ChooseMapWindowShown()
{
    return Made() && Made()->Shown();
}
