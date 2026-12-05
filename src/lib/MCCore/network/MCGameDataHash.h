#pragma once

// Port: the gameplay data a match plays by, hashed, so the host can tell a player whose mission or game data differ
// from its own. The original's file report sent the mission file's first four bytes (GetCheckSum), which told little
// more than that the file was there, so players with different data played on and drifted apart.
//
// The files are those play reads, found as the game finds them (MCFile::Open: a loose file, the user folder's before
// the install's, else the first archive holding it), chosen by rule so that a file added later is in:
// - Every match's: every file in the objects folder
//   (data\objects\: the objects' definitions, the components), the pilots' (data\missions\warriors\: pilots and their
//   brains) and the units' profiles (data\missions\profiles\); the game system (data\missions\gamesys.fit) and the ABL
//   libraries (data\missions\*.abx); the mechs' shape data their types read (data\sprites\*.hsp, *.inf, *.out, *.jmp:
//   where their weapons fire from, how high they jump), not their pictures.
// - The mission's: its file (data\savegame\<name>.mpk), the purchase list it names (the pilots' prices), the shop's
//   lists (data\missions\ispur.fit, clanpur.fit: a team's by its tech base), its scenario
//   (data\missions\<scenario>.fit), the scenario's script, its brain parameter file (its computer units' orders, in
//   data\missions\warriors\), and every file named after its map in data\terrain\ but the map's pictures (.tga, .gif).
// - With every script among them (.abl, .abx, .abi), the files it includes (#include, #include_), as ABL opens them.
// In a match with the release's own copy of the data (lib/MCReleaseData.h), every match's files are those the copy
// holds, read from it; a file the game folder adds beside them (a mod's new pilot) counts only as a mission's own.
// Editors' backups (.bak) are left out. The art, sounds, movies, fonts, palettes, the HD pack and the player's own
// settings never count: they change what a player sees and hears, not what the game does.
//
// Port-only (Redux HD): each part's hash is kept (MCGameContext::KeptDataHashes), for a match and outside one, while
// its files are the same: each loose file's size and time (the game's archives and the release's copy are read as
// they were opened). A part with a file held in memory (one the game put, a test's) is hashed again each time.

/// <summary>The game paths of every match's gameplay files, as the game finds them now, by name (case ignored).</summary>
std::vector<std::string> MCSharedDataFiles();

/// <summary>
/// The game paths of mission file <paramref name="missionFile"/>'s own gameplay files (itself first among them), by
/// name (case ignored); those its files name that the game hasn't are in too, as they count missing.
/// </summary>
std::vector<std::string> MCMissionDataFiles(std::string_view missionFile);

/// <summary>The hash of every match's gameplay data (XXH3-64), kept while its files are the same.</summary>
uint64_t MCSharedDataHash();

/// <summary>
/// What a file report says of mission file <paramref name="missionFile"/> (a game path to a .mpk): 0 when the game
/// hasn't it, as the original's report; else the hash of its own and every match's gameplay data, folded to 32 bits,
/// never 0.
/// </summary>
uint32_t MCMissionDataHash(std::string_view missionFile);

/// <summary>
/// Port-only (Redux HD): <see cref="MCMissionDataHash"/> worked out a slice at a time on the game's thread, so a
/// guest's file report (HandleAppFileInquiry) never holds a frame: the files are read through MCFile, whose archives
/// share one handle with the game's other reads.
/// </summary>
class MCDataHashJob
{
public:
    /// <summary>The report on mission file <paramref name="missionFile"/>, as the game finds its files now.</summary>
    explicit MCDataHashJob(std::string_view missionFile);
    ~MCDataHashJob();

    MCDataHashJob(MCDataHashJob&&) noexcept;
    MCDataHashJob& operator=(MCDataHashJob&&) noexcept;
    MCDataHashJob(const MCDataHashJob&) = delete;
    MCDataHashJob& operator=(const MCDataHashJob&) = delete;

    /// <summary>The mission file reported on.</summary>
    [[nodiscard]] const std::string& MissionFile() const;

    /// <summary>
    /// Works on the report for about <paramref name="budget"/> (a file at least); the report once it's worked out, as
    /// MCMissionDataHash says it.
    /// </summary>
    std::optional<uint32_t> Step(std::chrono::steady_clock::duration budget);

    /// <summary>Works the report out to the end.</summary>
    uint32_t Finish();

    /// <summary>How many files were read for it so far (none when every part kept was still its files').</summary>
    [[nodiscard]] size_t FilesRead() const;

private:
    /// <summary>Works on the report until <paramref name="until"/> (none: to the end); the report once worked out.</summary>
    std::optional<uint32_t> Run(std::optional<std::chrono::steady_clock::time_point> until);

    struct MCWork;
    std::unique_ptr<MCWork> _Work;
};

/// <summary>
/// Port-only (Redux HD): how long a frame works on a sliced hash (<see cref="MCDataHashJob::Step"/>) after a frame of
/// <paramref name="frame"/> (none known: zero): a share of the frame, so the hash takes about as long at any frame rate,
/// where a fixed slice took a frame a millisecond of work; a millisecond at least, and no more than a 30 Hz frame's
/// share, however long a frame was (a load).
/// </summary>
std::chrono::steady_clock::duration MCDataHashSlice(std::chrono::steady_clock::duration frame);
