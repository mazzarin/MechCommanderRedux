#pragma once

#include "ui/MCRmlRecorder.h"

class MCLogPart;
class MCRmlFiles;

namespace Rml
{
    class Element;
}

/// <summary>
/// Port-only (SPEC-menus.md, "The 1998 art"): the pictures a menu's documents name, by their name in the game's art:
/// <c>art:&lt;name&gt;</c> is the TGA <c>&lt;name&gt;.tga</c> under the game's <c>ArtPath</c> (<c>/</c> between folders,
/// as <c>art:logart/LSBBK01</c>), read as the logistics screens read theirs (MCLogPort) and coloured by its own colour
/// map; its key colour (magenta, where the screens' keyed copies draw nothing) transparent. With HD art, the pack's HD
/// copy (found by the 1998 picture's pixels, as the menus' HD art is) is drawn in its place, its key pixels left out as
/// the 1998 picture's are, while RmlUi is told the 1998 size: a style sheet names a picture's parts in 1998 pixels, and
/// the HD picture draws the same parts.
/// <para>Any other source is the new art in the app's own <c>ui</c> folder (SPEC-menus.md, "The art": the stone, the
/// paintings' sides): a PNG at the 1998 size (<c>art/stone.png</c>), and with HD art on its HD copy in the folder's
/// <c>hd</c> folder (<c>art/hd/stone.png</c>) when there is one, reported at the 1998 file's size.</para>
/// </summary>
namespace MCRmlArt
{
    /// <summary>The scheme a picture's source starts with.</summary>
    inline constexpr std::string_view Scheme = "art:";
    /// <summary>
    /// Port-only (stage 5): a campaign mission's briefing map, <c>map:&lt;scenario&gt;</c> (<c>map:mis0203</c>): the
    /// <c>.log.tga</c> its mission file's MapFile names (MCLogistics::BriefingMapFile), read and coloured as
    /// <c>art:</c>'s pictures are, with the pack's HD copy (found by its pixels, as the briefing finds it) on HD.
    /// </summary>
    inline constexpr std::string_view MapScheme = "map:";

    /// <summary>
    /// Port-only (SPEC-campaigns.md, CAMPAIGNS' pages): the <c>map:</c> source of mission <paramref name="scenario"/>'s
    /// briefing map in package <paramref name="package"/>'s data (none: the release's own): <c>map:mis0101</c> for the
    /// data in play, else <c>map:mis0101@dh42</c> (<c>map:mis0101@</c> the release's), read without playing it
    /// (MCFanCampaign::MCReader).
    /// </summary>
    std::string MapSource(std::string_view scenario, const std::optional<std::string>& package);
    /// <summary>
    /// Port-only (stage 8): a unit's outline as 1998's READY AREA tile draws it, each location coloured for its damage:
    /// <c>unit:mech/&lt;name index&gt;/&lt;states&gt;</c> or <c>unit:vehicle/...</c>, a state a location (0 to 3 its damage's
    /// fade, <c>-</c> unhurt, <c>x</c> none), from the logistics' icon shapes in the logistics' colours
    /// (<see cref="UnitSource"/> makes it).
    /// </summary>
    inline constexpr std::string_view UnitScheme = "unit:";

    /// <summary>The <c>unit:</c> source of <paramref name="part"/>'s outline as it stands.</summary>
    std::string UnitSource(const MCLogPart& part);
    /// <summary>The <c>unit:</c> source of a whole unit's outline (the store's): a mech's or a vehicle's, by name index.</summary>
    std::string WholeUnitSource(bool mech, int32_t nameIndex);
    /// <summary>
    /// The <c>unit:</c> source of a unit's outline by name index with each location's damage state as given (-1 unhurt,
    /// 0 to 3 its fade, none for a location the unit hasn't): the results' outline of a unit as its battle ended.
    /// </summary>
    std::string UnitSource(bool mech, int32_t nameIndex, std::span<const std::optional<int32_t>> states);
    /// <summary>
    /// Port-only (SPEC-menus.md's stage 4): a map's briefing picture by its map file, <c>terrain:&lt;map&gt;</c> (the
    /// room's and CHOOSE MAP's), its <c>&lt;map&gt;.log.tga</c> under the game's TerrainPath, read and drawn as
    /// <c>map:</c>'s.
    /// </summary>
    inline constexpr std::string_view TerrainScheme = "terrain:";

    /// <summary>
    /// The decorator that draws map file <paramref name="map"/>'s briefing picture (<c>terrain:</c>'s) at its own shape in
    /// its box, at the box's top left, as the briefing and LOAD GAME draw theirs (CHOOSE MAP's box is wider than the
    /// square pictures); <c>none</c> for no map.
    /// </summary>
    std::string TerrainPicture(std::string_view map);

    /// <summary>
    /// The picture <paramref name="source"/> names, with its HD copy when <paramref name="hd"/> and the pack has one;
    /// why not, for a source that isn't a picture's or one the game can't read.
    /// </summary>
    std::expected<MCRmlRecorder::MCLoaded, std::string> Load(std::string_view source, bool hd, const MCRmlFiles& files);

    /// <summary>The HD copy's path for the app's picture <paramref name="path"/> (<c>art/stone.png</c>: <c>art/hd/stone.png</c>).</summary>
    std::string HdPath(std::string_view path);

    /// <summary>The colours of the art picture <paramref name="name"/>'s colour map (as <c>art:</c> names it).</summary>
    std::expected<std::array<SDL_Color, 256>, std::string> Colors(std::string_view name);

    /// <summary>
    /// Port-only (SPEC-menus.md: a screen fades in once its first frame is whole, every picture in, no late read):
    /// pictures read and made ahead of their first draw (<see cref="ReadAhead"/>), their files read and decoded on the
    /// menus' readers (threads of their own), the HD copies of the game's pictures asked of HD art's readers; their
    /// first draw (<see cref="Load"/>, RmlUi's) takes them made. Let go of, what isn't taken yet is dropped.
    /// </summary>
    class MCPicturesAhead
    {
    public:
        /// <summary>A picture's read (MCRmlArt.cpp's).</summary>
        struct MCPart;

        explicit MCPicturesAhead(std::vector<std::shared_ptr<MCPart>> parts);
        ~MCPicturesAhead();
        MCPicturesAhead(const MCPicturesAhead&) = delete;
        MCPicturesAhead& operator=(const MCPicturesAhead&) = delete;

        /// <summary>
        /// Moves the reads along (the game's thread's steps: an HD copy asked for, found once read), once a frame;
        /// whether every picture is made.
        /// </summary>
        bool Advance();
        /// <summary>
        /// Makes every picture now, on the calling thread (the game's) where the readers haven't yet.
        /// </summary>
        void Finish();
        /// <summary>The pictures it reads.</summary>
        size_t Count() const { return _Parts.size(); }

    private:
        std::vector<std::shared_ptr<MCPart>> _Parts;
        bool _Made = false;
    };

    /// <summary>
    /// Reads <paramref name="sources"/> ahead (with their HD copies when <paramref name="hd"/>), as <see cref="Load"/>
    /// would make them: those not drawn yet (since RmlUi last let go of its pictures) nor being read; an outline
    /// (<c>unit:</c>, drawn at its first draw) has its colours read. The game's thread's.
    /// </summary>
    std::shared_ptr<MCPicturesAhead> ReadAhead(std::span<const std::string> sources, bool hd, const MCRmlFiles& files);

    /// <summary>
    /// Port-only (the WIP 14 review): whether <paramref name="sources"/> draw without a read on the game's thread: each
    /// drawn already (RmlUi has it), or read ahead and made (its read moved on a step first); an outline once its
    /// colours are in. One neither drawn nor being read isn't (<see cref="ReadAhead"/> starts it). The game's thread's.
    /// </summary>
    bool Drawable(std::span<const std::string> sources, bool hd);

    /// <summary>
    /// The pictures <paramref name="root"/> and the elements in it draw, as RmlUi names them to <see cref="Load"/>: an
    /// <c>img</c>'s and each decorator's image, joined to the path of the document or style sheet naming them; none of
    /// an element not displayed, nor of what's in it.
    /// </summary>
    std::vector<std::string> SourcesOf(Rml::Element& root);
    /// <summary>
    /// Port-only (SPEC-menus.md: no late read): the pictures the elements in <paramref name="root"/> not displayed now
    /// draw once shown (another tab's, a panel's yet to open), as <see cref="SourcesOf"/> names a shown one's; a list's
    /// template (<c>data-for</c>'s, which draws nothing) left out.
    /// </summary>
    std::vector<std::string> HiddenSourcesOf(Rml::Element& root);

    /// <summary>
    /// Port-only: the pictures being read ahead taken on a step on the game's thread (an HD copy asked of HD art's
    /// readers, found once read, handed to a reader to make), whoever waits on them or none: a hidden tab's, the next
    /// briefing's map. Once a frame (MCRmlMenus::Frame).
    /// </summary>
    void AdvanceAhead();

    /// <summary>
    /// Port-only (the tests: a run's frames the same each time, as MCRmlSystem::SetClock makes them): whether pictures
    /// read ahead are made at once, on the calling thread, as <see cref="ReadAhead"/> asks for them (a screen's fade
    /// then waits on nothing); off by default, as the app makes them.
    /// </summary>
    void SetReadsAtOnce(bool atOnce);
    bool ReadsAtOnce();

    /// <summary>RmlUi let go of every picture (MCRmlMenus::SetHd): each is read again at its next draw.</summary>
    void TexturesReleased();
    /// <summary>
    /// Port-only (the WIP 14 review): RmlUi let go of the picture <paramref name="source"/> alone (Rml::ReleaseTexture:
    /// CHOOSE MAP's previews): read again at its next draw, so read ahead again when asked (<see cref="ReadAhead"/>).
    /// </summary>
    void TextureReleased(std::string_view source);

    /// <summary>The menus' readers: how many threads read and decode the pictures read ahead.</summary>
    constexpr size_t MenusReaders = 3;

    /// <summary>
    /// Port-only (SPEC-menus.md: no stutter): <paramref name="work"/> run on one of the menus' readers, in turn with
    /// the pictures they read (the menus' documents read ahead, MCRmlFiles::ReadAhead).
    /// </summary>
    void OnReader(std::function<void()> work);

    /// <summary>
    /// Port-only (SPEC-campaigns.md): waits until the menus' readers have nothing to do, so nothing reads the game's files
    /// (the game's data about to change in place: MCFanCampaign::Change). The game's thread's.
    /// </summary>
    void SettleReaders();

    /// <summary>
    /// Port-only (SPEC-campaigns.md): the game's data changed in place (a fan campaign's, or back): its pictures
    /// (<c>art:</c>, <c>map:</c>, <c>terrain:</c>, the outlines) read again from the new data as they're next read ahead
    /// or drawn, the briefing maps' file names and the outlines' colours forgotten; RmlUi keeps those it has drawn for the
    /// screen fading out until <see cref="ReleaseChangedArt"/>. The readers settled first (<see cref="SettleReaders"/>).
    /// </summary>
    void GameDataChanged();

    /// <summary>
    /// The screen dark after a change of the game's data: RmlUi lets go of the game's pictures it drew before it, so
    /// their next draw takes the new data's (read ahead meanwhile).
    /// </summary>
    void ReleaseChangedArt();

    /// <summary>The menus stopped: what was drawn, read ahead or kept (the outlines' colours) forgotten.</summary>
    void Forget();
}
