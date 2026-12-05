#pragma once

// Port-only (SPEC-menus.md's stage 4, CHOOSE MAP): the maps a room can play, the game's room packets
// (data/savegame/*.mpk, and the user folder's): each one's name, its file, the points each team starts with, its time
// limit and its description, read as the room reads the one it loads (MCRoomModel::LoadMission).

#include "network/MCMatchFeatures.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

/// <summary>A room packet, as CHOOSE MAP lists it.</summary>
struct MCMatchMap
{
    /// <summary>Its file's name without the extension, as the room loads it ("CPTRBASE").</summary>
    std::string File;
    /// <summary>
    /// Its name as the menus show it: the app's for a 1998 map named by its file's abbreviation ("Capture Island" for
    /// CAPTISLD), else its own (<see cref="Written"/>). MCMissionNames::Map.
    /// </summary>
    std::string Name;
    /// <summary>Its own name (LongMissionName: "Capture Base", "CaptIsld"), which a room sends and the service lists.</summary>
    std::string Written;
    /// <summary>Its map's file (MapFileName), whose briefing picture is its picture.</summary>
    std::string MapFile;
    int32_t Team1Points = 0;
    int32_t Team2Points = 0;
    /// <summary>
    /// Its time limit in seconds: its mission's own, which the battle plays (TimeLeft), else its room packet's
    /// (MissionTime) where its mission can't be read; none for none.
    /// </summary>
    std::optional<uint32_t> Seconds;
    /// <summary>Its description's lines (packet 1), an empty line between paragraphs.</summary>
    std::vector<std::string> Description;
    /// <summary>
    /// Whether it is one of 1998's NA maps, its plain map with the artillery crates' scripting taken out, as its
    /// description says (<see cref="NoArtilleryLine"/>): the match options' ARTILLERY OFF and PROBES OFF stand in.
    /// </summary>
    bool NoArtillery = false;
    /// <summary>
    /// Port-only (Redux HD, the fan maps): whether it isn't one of 1998's room packets (a fan map, or a player's own),
    /// listed after them.
    /// </summary>
    bool Fan = false;
    /// <summary>Port-only (Redux HD): a fan map's authors (MCFanMaps); empty for 1998's or none named.</summary>
    std::string By;
    /// <summary>
    /// Port-only (Redux HD): whether CHOOSE MAP lists it; a fan map the game's table leaves out (a copy of another, one
    /// that can't load, an NA twin) isn't, nor a map that needs what this build doesn't know (<see cref="Needs"/>). A
    /// room whose host picked it (another build's) still loads it.
    /// </summary>
    bool Listed = true;
    /// <summary>
    /// Port-only (Redux HD): what it needs of every game in its room beyond 1998's messages (its <c>Needs</c>,
    /// MCMatchNeedsOf).
    /// </summary>
    MCMatchNeeds Needs;
};

/// <summary>The line an NA map's description has (CPTBASNA's, FORTNA's and the six others').</summary>
inline constexpr std::string_view NoArtilleryLine = "**NO FUNCTIONING ARTILLERY CRATES**";
/// <summary>A room packet's extension.</summary>
inline constexpr std::string_view MCMatchMapExtension = ".mpk";

/// <summary>Room packet <paramref name="file"/> (its name without the extension) read; none when it can't be.</summary>
std::optional<MCMatchMap> MCReadMatchMap(std::string_view file);

/// <summary>Every room packet the game finds that can be read (the NA maps too), by name, then file.</summary>
std::vector<MCMatchMap> MCMatchMaps();

/// <summary>
/// Port-only (the WIP 14 review): the room packets the game finds (<see cref="MCMatchMaps"/>' list) as one catalogue
/// CHOOSE MAP and the games' screens share. Their files are looked at off the game's thread (<see cref="Look"/>), a
/// packet read again only once its file changes (its size or time); the maps are named and sorted on the game's thread
/// as a look is taken in (<see cref="Update"/>). CHOOSE MAP checked every file on the game's thread at each opening,
/// and picking a game in battle read every packet in that frame.
/// </summary>
class MCMatchMapCatalogue
{
public:
    MCMatchMapCatalogue() = default;
    ~MCMatchMapCatalogue() = default;
    MCMatchMapCatalogue(const MCMatchMapCatalogue&) = delete;
    MCMatchMapCatalogue& operator=(const MCMatchMapCatalogue&) = delete;

    /// <summary>The game's, which CHOOSE MAP and the games' screens share.</summary>
    static MCMatchMapCatalogue& Game();

    /// <summary>
    /// The maps' files looked at again off the game's thread; the maps stay as they are until <see cref="Update"/>
    /// takes the look in. Asked while a look runs, nothing more.
    /// </summary>
    void Look();
    /// <summary>
    /// A look ended (<see cref="Look"/>) taken in: the maps made again when a file changed, <see cref="Revision"/>
    /// counting it. From the game's thread, each frame of a screen that shows maps.
    /// </summary>
    void Update();
    /// <summary>
    /// The look running waited for and taken in; then, with the maps not <see cref="Current"/>, a look made now on this
    /// thread: what a screen needs at once when no look has ended yet (CHOOSE MAP's first opening).
    /// </summary>
    void Wait();
    /// <summary>
    /// Port-only (the WIP 15 review): the look running waited for and taken in, nothing more: the game session's
    /// teardown, before it closes the release data and the fast files a look reads (a quit during CHOOSE MAP's look
    /// could crash on the way out).
    /// </summary>
    void Finish() { FinishLook(); }
    /// <summary>For the tests: whether a look runs, or has ended and isn't taken in yet.</summary>
    bool Looking() const { return _Look != nullptr; }
    /// <summary>Whether the maps are those of the game's save folder and data as they are now (a look taken in).</summary>
    bool Current() const;
    /// <summary>The maps (the NA maps too), by name, then file; none before the first look is taken in.</summary>
    const std::vector<MCMatchMap>& Maps() const { return _Maps; }
    /// <summary>The times the maps changed (the first look's counts).</summary>
    uint64_t Revision() const { return _Revision; }
    /// <summary>For the tests: the packets read in all (each file's first look, and again once it changed).</summary>
    uint64_t PacketsRead() const { return _PacketsRead; }

private:
    /// <summary>The folders a look reads, as the game's thread names them: the save folder, the game's, the launcher's.</summary>
    struct MCPlace
    {
        std::string Folder;
        std::array<std::filesystem::path, 2> Roots;

        bool operator==(const MCPlace&) const = default;
    };

    /// <summary>A room packet's file as a look found it, and the packet as read from it (none: it can't be read).</summary>
    struct MCMapFile
    {
        std::string Name;
        bool InUserFolder = false;
        bool InLauncherFolder = false;
        bool InGameFolder = false;
        uintmax_t Bytes = 0;
        std::filesystem::file_time_type Written{};
        std::optional<MCMatchMap> Read;

        /// <summary>Whether it is the same file, unchanged (its packet not compared).</summary>
        bool Same(const MCMapFile& other) const;
    };

    /// <summary>What a look found.</summary>
    struct MCLooked
    {
        MCPlace Place;
        std::vector<MCMapFile> Files;
        uint64_t Reads = 0;
    };

    /// <summary>A look off the game's thread: its thread, and what it found once it's done.</summary>
    struct MCLookJob
    {
        std::atomic<bool> Done = false;
        MCLooked Looked;
        std::jthread Thread;
    };

    /// <summary>The place a look would read now (the game's thread's).</summary>
    static MCPlace PlaceNow();
    /// <summary>
    /// The room packets in <paramref name="place"/>, each read unless <paramref name="known"/> has its file unchanged.
    /// Any thread: it reads those folders' files only, as the saves' look does.
    /// </summary>
    static MCLooked LookIn(const MCPlace& place, const std::vector<MCMapFile>& known);
    /// <summary>The files the last look found, when it looked in <paramref name="place"/>; none otherwise.</summary>
    std::vector<MCMapFile> KnownIn(const MCPlace& place) const;
    /// <summary>A look taken in: the maps named, sorted and counted again when a file changed.</summary>
    void TakeIn(MCLooked looked);
    /// <summary>The look running or done, waited for and taken in; nothing without one.</summary>
    void FinishLook();

    std::unique_ptr<MCLookJob> _Look;
    std::optional<MCPlace> _Place;
    std::vector<MCMapFile> _Files;
    std::vector<MCMatchMap> _Maps;
    uint64_t _Revision = 0;
    uint64_t _PacketsRead = 0;
};

/// <summary>
/// The name a room's map shows by when all that came of it is its own name, <paramref name="written"/> (a game on the
/// service's list: its host sends its map's LongMissionName): the name of <paramref name="maps"/>' maps that have that
/// name, when they show by one; else as written (a map this game hasn't, or packets that show apart, Power Surge's).
/// </summary>
std::string MCShownMapName(std::string_view written, std::span<const MCMatchMap> maps);

/// <summary>Points as the menus write them, grouped by thousands: "300,000".</summary>
std::string MCGroupedPoints(int32_t points);

/// <summary>
/// How a row of a description shows in the room and CHOOSE MAP (SPEC-menus.md, the room): its words wrapped, or one of
/// 1998's asterisk banners as the menus' own. A banner's row starts or ends with an asterisk.
/// </summary>
enum class MCDescriptionKind
{
    /// <summary>Words wrapped to the box (a paragraph).</summary>
    Text,
    /// <summary>A row of words between asterisks ("*** LOCKED MISSION ***"): its words, a label between two thin rules.</summary>
    Label,
    /// <summary>A row of asterisks alone: a thin rule.</summary>
    Rule,
    /// <summary>Any other banner's row ("**NOTE** read this"): one line, cut at the box's edge.</summary>
    Cut,
};

/// <summary>A row of a description as it shows: its kind and its words (a label's without its asterisks; a rule none).</summary>
struct MCDescriptionRow
{
    MCDescriptionKind Kind = MCDescriptionKind::Text;
    std::string Text;

    bool operator==(const MCDescriptionRow&) const = default;
};

/// <summary>
/// Port-only (Redux HD): <paramref name="lines"/>, a map's description, without its first line when that only repeats
/// the map's name, as the menus show it (<paramref name="shown"/>) or as written (<paramref name="written"/>), letters
/// and digits alone compared, case aside: the menus show the name above it. 1998's Swamp Rat, Random and five others
/// open with it, as ten fan maps' headers did.
/// </summary>
void MCDropNameLine(std::vector<std::string>& lines, std::string_view shown, std::string_view written);

/// <summary>The row <paramref name="line"/> of a description makes alone: a banner's, or its words.</summary>
MCDescriptionRow MCDescriptionRowOf(std::string_view line);

/// <summary>
/// A description's lines (<see cref="MCMatchMap::Description"/>) as they show: its paragraphs (an empty line between
/// two, a paragraph's lines joined by a space), each banner a row of its own between them; with
/// <paramref name="joined"/>, the paragraphs between two banners one (the room's).
/// </summary>
std::vector<MCDescriptionRow> MCDescriptionRows(const std::vector<std::string>& lines, bool joined);
