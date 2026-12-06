#pragma once

// Port-only (SPEC-menus.md, "Main menu", SOLO MISSIONS; SPEC-campaigns.md, "Its solo missions"): the single missions
// SOLO MISSIONS lists, where each comes from: MechCommander Gold's three, each fan campaign's package's own (its
// data/savegame's .sol files, read without playing it: MCFanCampaign::MCReader), then the player's own (any other .sol in
// the release's data or the user folder). A copy two packages carry shows once, under the first in CAMPAIGNS' order:
// copies are told by their content (the .sol, its campaign file, its mission file, its briefing, its script and the files
// it includes). The packages are read off the game's thread (Look), each once a version: read again only once its
// campaign.json changes. The wins (WON and the day) are kept in the user folder, by a mission's content and by its file
// in its package, so a package's update or another package carrying it keeps them.

#include "logistics/MCSaves.h"

#include <atomic>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

class MCSoloMissions
{
public:
    /// <summary>Where a list of single missions comes from.</summary>
    enum class MCFrom : uint8_t
    {
        /// <summary>MechCommander Gold's three (ACEHUNT, PAREDUX, THEGUNS).</summary>
        Gold,
        /// <summary>A fan campaign's package's own.</summary>
        Package,
        /// <summary>The player's own: any other in the release's data or the user folder.</summary>
        Yours,
    };

    /// <summary>A single mission as read, and its content's key.</summary>
    struct MCMission
    {
        MCSaves::MCSolo Solo;
        /// <summary>Its content's XXH3: the same for two packages' copies of it.</summary>
        uint64_t Key = 0;
        /// <summary>The packages after its own that carry a copy of it, which isn't listed again (their wins are its).</summary>
        std::vector<std::string> AlsoIn;
    };

    /// <summary>A source's missions, in their files' order (a series stays together), copies listed before left out.</summary>
    struct MCSource
    {
        MCFrom From = MCFrom::Gold;
        /// <summary>Its package (MCFrom::Package's); none for the others.</summary>
        std::optional<std::string> Package;
        std::vector<MCMission> Missions;
    };

    MCSoloMissions();
    ~MCSoloMissions();
    MCSoloMissions(const MCSoloMissions&) = delete;
    MCSoloMissions& operator=(const MCSoloMissions&) = delete;

    /// <summary>The game's list.</summary>
    static MCSoloMissions& Game();

    /// <summary>
    /// The sources as the last look found them: Gold's, then each package installed in the order the look was given,
    /// then YOUR MISSIONS (only with any). Empty before a look is taken in.
    /// </summary>
    const std::vector<MCSource>& Sources() const { return _Sources; }

    /// <summary>
    /// The single missions looked at again off the game's thread (the game's thread's): the release's own, and the
    /// packages installed, <paramref name="order"/>'s ids first in its order (CAMPAIGNS'), then any other; a package read
    /// once a version. Asked while a look runs, looked again once that one is taken in.
    /// </summary>
    void Look(const std::vector<std::string>& order);

    /// <summary>
    /// A look ended taken in (the game's thread's, each frame its screen shows): <see cref="Revision"/> counts a change;
    /// then one asked for while it ran started.
    /// </summary>
    void Update();

    /// <summary>Whether a look runs, or has ended and waits for <see cref="Update"/>.</summary>
    bool Looking() const { return _Job != nullptr; }

    /// <summary>The look under way waited for and taken in (the data about to change in place: MCFanCampaign::Change).</summary>
    void Settle();

    /// <summary>Counts every change of the sources, so a view can tell when to show them again.</summary>
    uint64_t Revision() const { return _Revision; }

    /// <summary>
    /// When <paramref name="mission"/> of <paramref name="source"/> was last won (its content's win, or its file's in a
    /// package that carries it); none when it wasn't.
    /// </summary>
    std::optional<SDL_Time> WonAt(const MCMission& mission, const MCSource& source);

    /// <summary>
    /// The single mission <paramref name="name"/> of <paramref name="package"/>'s data (none: the release's own) won
    /// now: kept in the user folder.
    /// </summary>
    void Won(std::string_view name, const std::optional<std::string>& package);

    /// <summary>
    /// For the tests: the single missions read since the game started (a package's kept ones not again, nor the release's
    /// whose files are as they were).
    /// </summary>
    uint64_t Reads() const { return _Reads; }

    /// <summary>The file in the user folder the wins are kept in.</summary>
    static constexpr std::string_view WinsFile = "solo-wins.json";

    /// <summary>MechCommander Gold's three, by their files' names.</summary>
    static constexpr std::array<std::string_view, 3> GoldFiles = {"ACEHUNT", "PAREDUX", "THEGUNS"};

private:
    /// <summary>A package's campaign.json as the disk holds it: its size and time (a change reads its missions again).</summary>
    struct MCStamp
    {
        std::uintmax_t Size = 0;
        std::filesystem::file_time_type Written;

        bool operator==(const MCStamp&) const = default;
    };

    /// <summary>A package's own missions as read, at its campaign.json's stamp then.</summary>
    struct MCKept
    {
        std::string Package;
        MCStamp Stamp;
        std::vector<MCMission> Missions;
    };

    /// <summary>A file as the disk holds it: where its game path leads, whether it's there, its size and time.</summary>
    struct MCFileStamp
    {
        std::filesystem::path File;
        bool There = false;
        std::uintmax_t Size = 0;
        std::filesystem::file_time_type Written;

        bool operator==(const MCFileStamp&) const = default;
    };

    /// <summary>
    /// One of the release's own as read (Gold's or the player's), its files' stamps then: read again only once one
    /// changed (its size or time, or it came or went), as each look reads them.
    /// </summary>
    struct MCKeptMission
    {
        MCMission Mission;
        bool Gold = false;
        std::vector<MCFileStamp> Stamps;
    };

    /// <summary>A package a look reads: its id, folder and stamp, and the reader of its data.</summary>
    struct MCToRead
    {
        std::string Package;
        std::filesystem::path Folder;
        MCStamp Stamp;
        std::shared_ptr<MCFanCampaign::MCReader> Reader;
    };

    /// <summary>What a look found: the release's own (Gold's and the player's), and each package it read.</summary>
    struct MCLooked
    {
        std::vector<MCKeptMission> Release;
        std::vector<MCKept> Read;
        /// <summary>The installed packages in the list's order (the kept ones too).</summary>
        std::vector<std::string> Order;
        uint64_t Reads = 0;
    };

    struct MCJob
    {
        std::atomic<bool> Done = false;
        MCLooked Looked;
        std::jthread Thread;
    };

    /// <summary>A win kept: the mission's content's key, its package (empty: the release's own) and file, and when.</summary>
    struct MCWin
    {
        uint64_t Key = 0;
        std::string Package;
        std::string File;
        SDL_Time When = 0;
    };

    /// <summary>The look's work, off the game's thread.</summary>
    static void LookIn(MCLooked& looked, const std::shared_ptr<MCFanCampaign::MCReader>& release,
                       const std::vector<MCKeptMission>& kept, const std::vector<MCToRead>& packages);
    /// <summary>Game path <paramref name="gamePath"/>'s file's stamp now, as <paramref name="reader"/> finds it.</summary>
    static MCFileStamp StampOf(MCFanCampaign::MCReader& reader, const std::string& gamePath);
    /// <summary>A package's own missions (its folder's .sol files), read through its reader.</summary>
    static std::vector<MCMission> ReadPackage(const MCToRead& package, uint64_t& reads);
    /// <summary><paramref name="name"/> read through <paramref name="reader"/>, and its content's key.</summary>
    static MCMission ReadMission(std::string name, MCFanCampaign::MCReader& reader);
    /// <summary>The mission's content's key: every file its read opened, its script and the files that includes.</summary>
    static uint64_t KeyOf(const MCSaves::MCSolo& solo, MCFanCampaign::MCReader& reader);
    /// <summary>The look ended taken in: the sources made again, each copy once.</summary>
    void TakeIn(MCLooked looked);
    /// <summary>The wins read from the user folder (once), and written back.</summary>
    void ReadWins();
    void WriteWins() const;

    std::vector<MCSource> _Sources;
    std::vector<MCKept> _Kept;
    std::vector<MCKeptMission> _KeptRelease;
    std::unique_ptr<MCJob> _Job;
    uint64_t _Revision = 0;
    uint64_t _Reads = 0;
    std::vector<MCWin> _Wins;
    bool _WinsRead = false;
    /// <summary>The wins' file couldn't be read now (another program holding it): this run's wins aren't written.</summary>
    bool _WinsHeld = false;
    /// <summary>A look asked for while one ran, in its order: started once that one is taken in (Update).</summary>
    std::optional<std::vector<std::string>> _Again;
};
