#include "stdafx.h"
#include "MCEditorOverlayWeights.h"
#include "MCScratchFolder.h"
#include "MCTest.h"
#include "TestGame.h"
#include "ai/MCGlobalMap.h"
#include "ai/MCMoveGeometry.h"
#include "ai/MCMoveMap.h"
#include "ai/MCMoveSystem.h"
#include "ai/MCScenarioMap.h"
#include "fixtures/MCTerrainGeometryScope.h"
#include "lib/MCFile.h"
#include "lib/MCFitIniFile.h"
#include "lib/MCPriorityQueue.h"
#include "main/MCGameContext.h"
#include "object/MCGameObject.h"
#include "object/MCObjectSystem.h"
#include "platform/MCFileSystem.h"

/// <summary>
/// A terrain's global map (.gmm) built from its movement map (.dat) as MCEditor builds one when it saves a map
/// (DreditorDocSave.cpp's saveAll: GlobalMap::init on the scenario map, then write): for a terrain whose own is missing,
/// too old to read, or built by the other editor (1998's unreleased maps, tools/unreleased-maps/build.py).
/// </summary>
namespace
{
    constexpr std::string_view TerrainFolder = "data\\terrain\\";
    /// <summary>
    /// The tile set (the terrain file's TerrainTileFile) the editor builds a map for the expansion's planet with
    /// (DreditorDocSave.cpp's GTILES_OFFSET: CurPlanet 1, where dirt roads cost nothing to cross).
    /// </summary>
    constexpr std::string_view ExpansionTileSet = "gtiles";
    /// <summary>The side the editor's link searches open gates for (move.cpp's EDITOR_GATE_ALIGNMENT): the Inner
    /// Sphere's.</summary>
    constexpr int32_t EditorGateAlignment = 1;
    /// <summary>--global-map-rule's words: 1998's editor's areas, MCX's (the default).</summary>
    constexpr std::string_view OriginalRuleWord = "original";
    constexpr std::string_view GoldRuleWord = "gold";
    /// <summary>The cases of each kind of difference <see cref="Differences"/> names before it only counts them.</summary>
    constexpr size_t NamedDifferences = 4;

    /// <summary>A terrain file's (<c>&lt;terrain&gt;.fit</c>) geometry and planet.</summary>
    struct TerrainSettings
    {
        int32_t VerticesBlockSide = 0;
        int32_t BlocksMapSide = 0;
        float MetersPerVertex = 0.0f;
        float MetersPerElevLevel = 0.0f;
        /// <summary>Whether the terrain is the expansion's planet's (its tile set <see cref="ExpansionTileSet"/>).</summary>
        bool Expansion = false;
    };

    std::string TerrainFile(std::string_view terrain, std::string_view extension)
    {
        return std::format("{}{}{}", TerrainFolder, terrain, extension);
    }

    std::expected<TerrainSettings, std::string> ReadTerrainSettings(std::string_view terrain)
    {
        const std::string path = TerrainFile(terrain, ".fit");
        MCFitIniFile file;

        if (file.Open(path) != 0)
        {
            return std::unexpected(std::format("can't open {}", path));
        }

        TerrainSettings settings;
        const auto missing = [&path](std::string_view what)
        { return std::unexpected(std::format("{} has no {}", path, what)); };

        if (file.SeekBlock("TerrainData") != 0)
        {
            return missing("[TerrainData]");
        }

        const MCFitResult<int32_t> vertices = file.Read<int32_t>("VerticesBlockSide");
        const MCFitResult<int32_t> blocks = file.Read<int32_t>("BlocksMapSide");
        const MCFitResult<float> metersPerVertex = file.Read<float>("MetersPerVertex");
        const MCFitResult<float> metersPerElevation = file.Read<float>("MetersPerElevLevel");

        if (!vertices || !blocks || !metersPerVertex || !metersPerElevation)
        {
            return missing("VerticesBlockSide, BlocksMapSide, MetersPerVertex or MetersPerElevLevel");
        }

        if (file.SeekBlock("TileData") != 0)
        {
            return missing("[TileData]");
        }

        const MCFitResult<std::string> tileSet = file.Read<std::string>("TerrainTileFile");

        if (!tileSet)
        {
            return missing("TerrainTileFile");
        }

        settings.VerticesBlockSide = *vertices;
        settings.BlocksMapSide = *blocks;
        settings.MetersPerVertex = *metersPerVertex;
        settings.MetersPerElevLevel = *metersPerElevation;
        settings.Expansion = std::ranges::equal(*tileSet, ExpansionTileSet, [](char a, char b)
                                                { return std::tolower(static_cast<unsigned char>(a)) == b; });
        return settings;
    }

    /// <summary>
    /// The editor's settings for a build, for its lifetime: the terrain's geometry and planet, the editor's overlay
    /// weights (the build's link costs change the table for the expansion's planet), and a move system holding the
    /// movement map with an object system of no objects; then everything as it was.
    /// </summary>
    class EditorBuildScope
    {
    public:
        EditorBuildScope(const TerrainSettings& settings, std::unique_ptr<MCScenarioMap> map)
            : _Geometry(settings.VerticesBlockSide, settings.BlocksMapSide, settings.MetersPerVertex,
                        settings.MetersPerElevLevel)
            , _Planet(CurPlanet)
            , _Weights(OverlayWeightTable)
        {
            CurPlanet = settings.Expansion ? 1 : 0;
            OverlayWeightTable = MCEditorOverlayWeights;
            auto system = std::make_unique<MCMoveSystem>();
            system->Map = std::move(map);
            system->ObjectMap = std::make_unique<MCObjectMap>(*system->Map);
            _OpenList = system->OpenList;
            _Moves = MCGameContext::Current().SetMoveSystem(std::move(system));
            _Objects = MCGameContext::Current().SetObjectSystem(std::make_unique<MCObjectSystem>(nullptr));
        }

        ~EditorBuildScope()
        {
            MCGameContext::Current().SetObjectSystem(std::move(_Objects));
            MCGameContext::Current().SetMoveSystem(std::move(_Moves));
            OverlayWeightTable = _Weights;
            CurPlanet = _Planet;
        }

        EditorBuildScope(const EditorBuildScope&) = delete;
        EditorBuildScope& operator=(const EditorBuildScope&) = delete;

        /// <summary>The move system's open list, which the global map's searches share.</summary>
        const std::shared_ptr<MCPriorityQueue>& OpenList() const { return _OpenList; }

    private:
        MCTerrainGeometryScope _Geometry;
        int32_t _Planet;
        std::array<int32_t, NumMoveLevels * OverlayWeightLevelSize> _Weights;
        std::shared_ptr<MCPriorityQueue> _OpenList;
        std::unique_ptr<MCMoveSystem> _Moves;
        std::shared_ptr<MCObjectSystem> _Objects;
    };

    /// <summary>
    /// Builds terrain <paramref name="terrain"/>'s global map from its movement map as MCEditor does on save
    /// (<see cref="EditorBuildScope"/>), its links planned by a 10x10-tile sector finder for a mover of no type that
    /// gates open for, with <paramref name="rule"/>'s areas.
    /// </summary>
    std::expected<std::unique_ptr<MCGlobalMap>, std::string> BuildGlobalMap(std::string_view terrain, MCAreaRule rule)
    {
        const std::expected<TerrainSettings, std::string> settings = ReadTerrainSettings(terrain);

        if (!settings)
        {
            return std::unexpected(settings.error());
        }

        const std::string path = TerrainFile(terrain, ".dat");
        MCFile movement;

        if (movement.Open(path) != 0)
        {
            return std::unexpected(std::format("can't open {}", path));
        }

        std::expected<std::unique_ptr<MCScenarioMap>, std::string> map = MCScenarioMap::Read(movement);
        movement.Close();

        if (!map)
        {
            return std::unexpected(std::format("{}: {}", path, map.error()));
        }

        EditorBuildScope scope(*settings, std::move(*map));
        MCMoveMap sectorFinder(MCGlobalMap::DefaultSectorDim, MCGlobalMap::DefaultSectorDim, scope.OpenList());
        MCPathSearch search;
        search.MovingObject = std::make_shared<MCGameObject>();
        search.MovingObject->Alignment = EditorGateAlignment;
        return std::make_unique<MCGlobalMap>(GameMap(), sectorFinder, search, scope.OpenList(), rule);
    }

    std::expected<std::unique_ptr<MCGlobalMap>, std::string> ReadGlobalMap(const std::string& path)
    {
        MCFile file;

        if (file.Open(path) != 0)
        {
            return std::unexpected(std::format("can't open {}", path));
        }

        std::expected<std::unique_ptr<MCGlobalMap>, std::string> map = MCGlobalMap::Read(
            file, std::make_shared<MCPriorityQueue>(MCMoveSystem::OpenListItems, MCMoveSystem::OpenListKeyMinimum));
        file.Close();

        if (!map)
        {
            return std::unexpected(std::format("{}: {}", path, map.error()));
        }

        return map;
    }

    /// <summary>Writes a global map file (its path cost table computed) and reads it back as the game reads one.</summary>
    std::expected<std::unique_ptr<MCGlobalMap>, std::string> WriteGlobalMap(MCGlobalMap& map,
                                                                            const std::filesystem::path& path)
    {
        const std::string name = MCFileSystem::ToUtf8(path);
        MCFile file;

        if (file.Create(name) != 0)
        {
            return std::unexpected(std::format("can't write {}", name));
        }

        map.Write(file);
        file.Close();
        return ReadGlobalMap(name);
    }

    /// <summary>One kind of value two global maps hold: how many of them differ and the first few that do.</summary>
    class DifferenceCount
    {
    public:
        explicit DifferenceCount(std::string_view kind) : _Kind(kind) {}

        void Compare(bool same, size_t index, const std::function<std::string()>& describe)
        {
            ++_Compared;

            if (same)
            {
                return;
            }

            if (++_Differing <= NamedDifferences)
            {
                _Named.push_back(describe ? describe() : std::to_string(index));
            }
        }

        void AddTo(std::vector<std::string>& lines) const
        {
            if (_Differing != 0)
            {
                lines.push_back(
                    std::format("{}: {} of {} differ (first: {})", _Kind, _Differing, _Compared, Join(_Named, "; ")));
            }
        }

    private:
        static std::string Join(const std::vector<std::string>& parts, std::string_view separator)
        {
            std::string joined;

            for (const std::string& part : parts)
            {
                joined += (joined.empty() ? "" : std::string(separator)) + part;
            }

            return joined;
        }

        std::string _Kind;
        size_t _Compared = 0;
        size_t _Differing = 0;
        std::vector<std::string> _Named;
    };

    /// <summary>Whether <see cref="Differences"/> compares the links' costs and the path cost table.</summary>
    enum class Costs
    {
        Compared,
        Skipped,
    };

    /// <summary>
    /// How global map <paramref name="a"/> differs from <paramref name="b"/> in what the game reads of them, a line a
    /// kind (empty when they don't): the sizes, each tile's area, the areas' door lists, the area and door records, the
    /// doors' links, and unless <paramref name="costs"/> skips them, the links' costs and the path cost table.
    /// </summary>
    /// <remarks>
    /// Left out, as the game never reads them as written: the door records' search fields (CalcPath sets them before
    /// each search), the two temporary doors and the spare room after each door side's links (set by each search), and
    /// the words MCGlobalMap::Read skips.
    /// </remarks>
    std::vector<std::string> Differences(const MCGlobalMap& a, const MCGlobalMap& b, Costs costs = Costs::Compared)
    {
        std::vector<std::string> lines;
        const auto sizes = [](const MCGlobalMap& map)
        {
            return std::array{map.Height,   map.Width,    map.SectorDim,    map.SectorHeight, map.SectorWidth,
                              map.NumAreas, map.NumDoors, map.NumDoorInfos, map.NumDoorLinks};
        };

        if (sizes(a) != sizes(b))
        {
            lines.push_back(std::format("sizes: {}x{} tiles, {} areas, {} doors, {} door entries, {} links against "
                                        "{}x{}, {}, {}, {}, {}",
                                        a.Height, a.Width, a.NumAreas, a.NumDoors, a.NumDoorInfos, a.NumDoorLinks,
                                        b.Height, b.Width, b.NumAreas, b.NumDoors, b.NumDoorInfos, b.NumDoorLinks));
        }

        DifferenceCount tiles("tiles' areas");

        for (int32_t row = 0; row < std::min(a.Height, b.Height); row++)
        {
            for (int32_t col = 0; col < std::min(a.Width, b.Width); col++)
            {
                const int32_t areaA = a.CalcArea(row, col);
                const int32_t areaB = b.CalcArea(row, col);
                tiles.Compare(areaA == areaB, 0,
                              [&] { return std::format("tile {},{}: {} against {}", row, col, areaA, areaB); });
            }
        }

        DifferenceCount entries("door entries");

        for (size_t i = 0; i < std::min(a.DoorInfos.size(), b.DoorInfos.size()); i++)
        {
            const MCDoorInfo& x = a.DoorInfos[i];
            const MCDoorInfo& y = b.DoorInfos[i];
            entries.Compare(x.DoorIndex == y.DoorIndex && x.DoorSide == y.DoorSide, i, nullptr);
        }

        DifferenceCount areas("areas");

        for (size_t i = 0; i < static_cast<size_t>(std::min(a.NumAreas, b.NumAreas)); i++)
        {
            const MCGlobalMapArea& x = a.Areas[i];
            const MCGlobalMapArea& y = b.Areas[i];
            areas.Compare(x.SectorR == y.SectorR && x.SectorC == y.SectorC && x.Type == y.Type &&
                              x.NumDoors == y.NumDoors && x.Open == y.Open && x.Closed == y.Closed,
                          i, nullptr);
        }

        DifferenceCount doors("doors");
        DifferenceCount links("links");
        DifferenceCount linkCosts("link costs");

        for (size_t i = 0; i < static_cast<size_t>(std::min(a.NumDoors, b.NumDoors)); i++)
        {
            const MCGlobalMapDoor& x = a.Doors[i];
            const MCGlobalMapDoor& y = b.Doors[i];
            const bool same = x.Row == y.Row && x.Col == y.Col && x.CellR == y.CellR && x.CellC == y.CellC &&
                              x.Length == y.Length && x.Open == y.Open && x.Area == y.Area &&
                              x.AreaCost == y.AreaCost && x.Direction == y.Direction && x.NumLinks == y.NumLinks;
            doors.Compare(same, i,
                          [&] { return std::format("door {} at {},{} against {},{}", i, x.Row, x.Col, y.Row, y.Col); });

            if (!same)
            {
                continue;
            }

            for (size_t side = 0; side < x.NumLinks.size(); side++)
            {
                for (int32_t l = 0; l < x.NumLinks[side]; l++)
                {
                    const MCDoorLink& p = a.DoorLinks[static_cast<size_t>(x.FirstLink[side] + l)];
                    const MCDoorLink& q = b.DoorLinks[static_cast<size_t>(y.FirstLink[side] + l)];
                    const bool sameDoor = p.DoorIndex == q.DoorIndex && p.DoorSide == q.DoorSide;
                    links.Compare(sameDoor, i,
                                  [&]
                                  {
                                      return std::format("door {} side {}: to {} against to {}", i, side, p.DoorIndex,
                                                         q.DoorIndex);
                                  });

                    if (sameDoor && costs == Costs::Compared)
                    {
                        linkCosts.Compare(p.Cost == q.Cost, i,
                                          [&]
                                          {
                                              return std::format("door {} side {} to {}: {} against {}", i, side,
                                                                 p.DoorIndex, p.Cost, q.Cost);
                                          });
                    }
                }
            }
        }

        DifferenceCount pathCosts("path costs");

        if (a.NumAreas == b.NumAreas && costs == Costs::Compared)
        {
            for (size_t i = 0; i < std::min(a.PathCostTable.size(), b.PathCostTable.size()); i++)
            {
                pathCosts.Compare(a.PathCostTable[i] == b.PathCostTable[i], i,
                                  [&]
                                  {
                                      return std::format("areas {} to {}: {} against {}", i / a.NumAreas,
                                                         i % a.NumAreas, a.PathCostTable[i], b.PathCostTable[i]);
                                  });
            }
        }

        for (const DifferenceCount* kind : {&tiles, &entries, &areas, &doors, &links, &linkCosts, &pathCosts})
        {
            kind->AddTo(lines);
        }

        return lines;
    }
}

/// <summary>
/// Tool (1998's unreleased maps, tools/unreleased-maps/build.py): <c>--global-map &lt;file&gt;</c> writes the global map
/// of the game folder's (<c>--game</c>) terrain <c>--global-map-terrain &lt;name&gt;</c>, built from its movement map as
/// MCEditor builds one, with MCX's areas or, given <c>--global-map-rule original</c>, 1998's editor's; then says how it
/// differs from the terrain's own global map, if the game has one it can read.
/// </summary>
TEST_CASE("tool: --global-map writes a terrain's global map built from its movement map")
{
    const std::optional<std::string_view> out = MCTest::Option("global-map");

    if (!out.has_value() || !MCTestGame::Available())
    {
        return;
    }

    const std::optional<std::string_view> terrain = MCTest::Option("global-map-terrain");
    const std::string_view ruleWord = MCTest::Option("global-map-rule").value_or(GoldRuleWord);
    REQUIRE(terrain.has_value());
    REQUIRE((ruleWord == GoldRuleWord || ruleWord == OriginalRuleWord));
    const MCAreaRule rule = ruleWord == OriginalRuleWord ? MCAreaRule::Original : MCAreaRule::Gold;
    MCTestGame::OpenFastFiles();
    const auto started = std::chrono::steady_clock::now();
    std::expected<std::unique_ptr<MCGlobalMap>, std::string> built = BuildGlobalMap(*terrain, rule);

    if (!built)
    {
        std::cout << std::format("  terrain {}: {}\n", *terrain, built.error());
    }

    REQUIRE(built.has_value());
    const std::filesystem::path path = std::filesystem::absolute(MCFileSystem::FromUtf8(*out));
    std::expected<std::unique_ptr<MCGlobalMap>, std::string> written = WriteGlobalMap(**built, path);

    if (!written)
    {
        std::cout << std::format("  terrain {}: {}\n", *terrain, written.error());
    }

    REQUIRE(written.has_value());
    const MCGlobalMap& map = **written;
    std::cout << std::format("  terrain {} ({} areas): {}x{} tiles, {} areas, {} doors, {} links, in {:.1f} s, to {}\n",
                             *terrain, ruleWord, map.Height, map.Width, map.NumAreas, map.NumDoors, map.NumDoorLinks,
                             std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(),
                             MCFileSystem::ToUtf8(path));
    const std::expected<std::unique_ptr<MCGlobalMap>, std::string> own = ReadGlobalMap(TerrainFile(*terrain, ".gmm"));

    if (!own)
    {
        std::cout << std::format("  the game's own: {}\n", own.error());
        return;
    }

    const std::vector<std::string> lines = Differences(map, **own);
    std::cout << (lines.empty() ? "  the game's own: the same in every value the game reads\n"
                                : "  against the game's own:\n");

    for (const std::string& line : lines)
    {
        std::cout << "    " << line << "\n";
    }
}

/// <summary>
/// A global map built from a retail terrain's movement map is the retail file in every value the game reads: 1998's
/// campaign maps M0101 and M0506M with 1998's editor's areas. Bakwoods (1999's, MCX's editor) has MCX's areas, doors and
/// links; that editor planned their costs with overlay weights other than the ones MCEditor has.
/// </summary>
TEST_CASE_ISOLATED("game: a global map built from a terrain's movement map is the editor's own")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCTestGame::OpenFastFiles();
    const MCScratchFolder scratch("global-map-build", "built");

    struct Case
    {
        std::string_view Terrain;
        MCAreaRule Rule;
        Costs Compared;
    };

    for (const auto& [terrain, rule, compared] :
         {Case{"m0101", MCAreaRule::Original, Costs::Compared}, Case{"m0506m", MCAreaRule::Original, Costs::Compared},
          Case{"bakwoods", MCAreaRule::Gold, Costs::Skipped}})
    {
        MCTest::Scope scope(terrain);
        std::expected<std::unique_ptr<MCGlobalMap>, std::string> built = BuildGlobalMap(terrain, rule);
        REQUIRE_EQ(built.has_value() ? std::string() : built.error(), std::string());
        const std::expected<std::unique_ptr<MCGlobalMap>, std::string> written =
            WriteGlobalMap(**built, scratch.Path() / std::format("{}.gmm", terrain));
        REQUIRE_EQ(written.has_value() ? std::string() : written.error(), std::string());
        const std::expected<std::unique_ptr<MCGlobalMap>, std::string> retail =
            ReadGlobalMap(TerrainFile(terrain, ".gmm"));
        REQUIRE_EQ(retail.has_value() ? std::string() : retail.error(), std::string());
        const std::vector<std::string> lines = Differences(**written, **retail, compared);
        std::string joined;

        for (const std::string& line : lines)
        {
            joined += line + "\n";
        }

        CHECK_EQ(joined, std::string());
        std::cout << std::format("  {}: {} areas, {} doors, {} links\n", terrain, (*written)->NumAreas,
                                 (*written)->NumDoors, (*written)->NumDoorLinks);
    }
}
