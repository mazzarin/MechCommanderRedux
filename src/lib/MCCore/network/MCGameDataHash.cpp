#include "stdafx.h"
#include "network/MCGameDataHash.h"
#include "lib/MCReleaseData.h"
#include "lib/MCFastFileSet.h"
#include "lib/MCFitIniFile.h"
#include "lib/MCPacketFile.h"
#include "main/MCGameContext.h"
#include "main/MCGamePaths.h"
#include "main/MCLogisticsShared.h"
#include "platform/MCFileSystem.h"
#include <chrono>
#include <deque>
#include <filesystem>
#include <limits>
// xxHash, header-only: its functions inline in this file alone.
#define XXH_INLINE_ALL
#include "xxhash.h"

/// <summary>
/// Port-only (Redux HD): a context's kept parts (network/MCGameDataHash.h), for a match (the release's copy read, when
/// the game has one) and outside one.
/// </summary>
struct MCKeptDataHashes
{
    /// <summary>
    /// Where a file is read from, for telling a kept part is still its files': a loose file's size and time; an
    /// archive's entry or no file, nothing more (the game's archives and the release's copy are read as they were
    /// opened, OpenGameFastFiles, until the game's session ends).
    /// </summary>
    struct MCFileStamp
    {
        bool Loose = false;
        std::uintmax_t Size = 0;
        std::filesystem::file_time_type Time{};

        bool operator==(const MCFileStamp&) const = default;
    };

    /// <summary>A part's files as they were hashed.</summary>
    struct MCPart
    {
        /// <summary>The files the part's rule named, in order.</summary>
        std::vector<std::string> Named;
        /// <summary>Every file hashed (those named and what they include): its game path and stamp, by key.</summary>
        std::vector<std::pair<std::string, MCFileStamp>> Stamps;
        /// <summary>The files laid out to be hashed (MCDataFiles::AppendTo).</summary>
        std::vector<uint8_t> Appended;
    };

    /// <summary>Every match's part, by whether the release's copy is read.</summary>
    std::array<std::shared_ptr<const MCPart>, 2> Shared;
    /// <summary>Each mission's own part, by whether the release's copy is read, then the mission file's key.</summary>
    std::array<std::map<std::string, std::shared_ptr<const MCPart>>, 2> Missions;
};

namespace
{
    using MCFileStamp = MCKeptDataHashes::MCFileStamp;
    using MCKeptPart = MCKeptDataHashes::MCPart;

    /// <summary>
    /// Port-only (Redux HD): a sliced hash's share of a frame (MCDataHashSlice), a quarter, and its least and most: a
    /// 240 Hz frame's share (a fixed slice's millisecond) and a 30 Hz frame's.
    /// </summary>
    constexpr int32_t SliceShare = 4;
    constexpr std::chrono::microseconds LeastSlice{1000};
    constexpr std::chrono::microseconds MostSlice{8000};

    /// <summary>The kind of the editors' backups, which the game never reads.</summary>
    constexpr std::array<std::string_view, 1> BackupKinds = {".BAK"};
    /// <summary>
    /// The kinds of a map's pictures (the tactical map's and the briefing's, and their Redux HD copies the map editor
    /// draws: terrain/MCMapPictures.h's <c>NAME.tga.hd</c> and <c>NAME.log.hd</c>), which only show it: copies of a map
    /// with and without its Redux HD pictures share a room.
    /// </summary>
    constexpr std::array<std::string_view, 3> PictureKinds = {".TGA", ".GIF", ".HD"};
    /// <summary>
    /// The mechs' shape data their types read (MCBattleMechType): the hot spots their weapons fire from and how many
    /// a gesture has, their jumps' and falls' heights, their jump jets.
    /// </summary>
    constexpr std::array<std::string_view, 4> ShapeDataKinds = {".HSP", ".INF", ".OUT", ".JMP"};
    /// <summary>The ABL libraries' kind (the scenarios' ABLibraries).</summary>
    constexpr std::array<std::string_view, 1> LibraryKinds = {".ABX"};
    /// <summary>The kinds of ABL's sources: a script, a library, an include; what each includes counts with it.</summary>
    constexpr std::array<std::string_view, 3> ScriptKinds = {".ABL", ".ABX", ".ABI"};
    /// <summary>The game system (MCScenario::LoadGameSystem), under MissionPath.</summary>
    constexpr std::string_view GameSystemFile = "gamesys";
    /// <summary>The multiplayer shop's lists: the Inner Sphere's and the Clans'.</summary>
    constexpr std::array<std::string_view, 2> ShopFiles = {"ispur", "clanpur"};
    /// <summary>The extension of the scenarios and purchase lists, under MissionPath.</summary>
    constexpr std::string_view FitExtension = ".fit";
    /// <summary>The extension of a scenario's script, under MissionPath.</summary>
    constexpr std::string_view ScriptExtension = ".abl";
    /// <summary>The length hashed for a file the game hasn't (no file is that long).</summary>
    constexpr uint64_t MissingLength = std::numeric_limits<uint64_t>::max();
    /// <summary>What a report says of a file the game hasn't (the original's report too).</summary>
    constexpr uint32_t NoFile = 0;
    /// <summary>What a report says in place of a hash that folds to <see cref="NoFile"/>.</summary>
    constexpr uint32_t ZeroFolded = 1;
    /// <summary>How far a 64-bit hash's top half is shifted onto its bottom half to fold it to 32 bits.</summary>
    constexpr uint32_t FoldShift = std::numeric_limits<uint32_t>::digits;

    /// <summary>Appends <paramref name="word"/> to <paramref name="bytes"/>, little-endian (the same on every machine).</summary>
    void PutWord(std::vector<uint8_t>& bytes, uint64_t word)
    {
        for (size_t i = 0; i < sizeof(word); i++)
        {
            bytes.push_back(static_cast<uint8_t>(word >> (CHAR_BIT * i)));
        }
    }

    /// <summary>
    /// A game path as names compare: <c>\</c> separators, a-z upper-cased (the game ignores their case; as the archives'
    /// index, not the locale's toupper, so every machine makes the same key).
    /// </summary>
    std::string Key(std::string_view gamePath)
    {
        std::string key(gamePath);

        for (char& c : key)
        {
            c = c == '/' ? '\\' : c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
        }

        return key;
    }

    /// <summary>Whether <paramref name="key"/> (upper case) ends in one of <paramref name="kinds"/>.</summary>
    bool OfKind(std::string_view key, std::span<const std::string_view> kinds)
    {
        return std::ranges::any_of(kinds, [key](std::string_view kind) { return key.ends_with(kind); });
    }

    /// <summary>
    /// Whose files a folder's listing finds: every match's (the release's own copy's alone in a match, as the match
    /// reads them there), or a mission's own (its map's, which the copy doesn't hold: as the game finds them).
    /// </summary>
    enum class MCListed : uint8_t
    {
        Shared,
        Mission,
    };

    /// <summary>The paths of <paramref name="files"/>, in their keys' order.</summary>
    std::vector<std::string> PathsOf(std::map<std::string, std::string>&& files)
    {
        std::vector<std::string> paths;
        paths.reserve(files.size());

        for (auto& [key, path] : files)
        {
            paths.push_back(std::move(path));
        }

        return paths;
    }

    /// <summary>
    /// The files in game folder <paramref name="folder"/> (ending in <c>\</c>) whose names (upper case, no folder)
    /// <paramref name="wanted"/> takes, as the game finds them: the loose ones (the user folder's and the install's)
    /// and every open archive's. By key, each once.
    /// </summary>
    std::vector<std::string> FolderFiles(std::string_view folder, const std::function<bool(std::string_view)>& wanted,
                                         MCListed listed = MCListed::Shared)
    {
        const std::string folderKey = Key(folder);
        std::map<std::string, std::string> files;

        const auto add = [&](std::string_view name)
        {
            if (const std::string nameKey = Key(name); wanted(nameKey))
            {
                files.try_emplace(folderKey + nameKey, GamePath(folder, name, ""));
            }
        };

        // Port-only (Redux HD): a match plays the release's own copy (lib/MCReleaseData.h), whatever the game folder
        // holds beside it.
        if (listed == MCListed::Shared && MCReleaseData::Playing())
        {
            for (const std::string& name : MCReleaseData::NamesIn(folder))
            {
                add(name);
            }

            return PathsOf(std::move(files));
        }

        for (const std::string& name : MCFileSystem::FindFiles(GamePath(folder, "*", "")))
        {
            add(name);
        }

        for (const std::unique_ptr<MCFastFile>& fastFile : MCGameContext::Current().FastFiles().Files())
        {
            for (const MCFileEntry& entry : fastFile->GetEntries())
            {
                if (const std::string key = Key(entry.GetName()); key.size() > folderKey.size() &&
                                                                  key.starts_with(folderKey) &&
                                                                  key.find('\\', folderKey.size()) == std::string::npos)
                {
                    add(entry.GetName().substr(folderKey.size()));
                }
            }
        }

        return PathsOf(std::move(files));
    }

    /// <summary>The files in game folder <paramref name="folder"/> of <paramref name="kinds"/>.</summary>
    std::vector<std::string> FolderFiles(std::string_view folder, std::span<const std::string_view> kinds)
    {
        return FolderFiles(folder, [kinds](std::string_view name) { return OfKind(name, kinds); });
    }

    /// <summary>The folder of <paramref name="gamePath"/> with its <c>\</c> (none: empty), as ABL takes a module's.</summary>
    std::string_view Folder(std::string_view gamePath)
    {
        const size_t slash = gamePath.rfind('\\');
        return slash == std::string_view::npos ? std::string_view() : gamePath.substr(0, slash + 1);
    }

    /// <summary>
    /// The files ABL source <paramref name="source"/> includes, as MCAblScanner opens them: <c>#include "file"</c> as
    /// written, <c>#include_ "file"</c> in <paramref name="moduleFolder"/> (the folder of the module's own file, the one
    /// compiled, whatever file includes it). Comments are skipped.
    /// </summary>
    std::vector<std::string> Includes(std::span<const uint8_t> source, std::string_view moduleFolder)
    {
        constexpr std::string_view LineComment = "//";
        constexpr std::string_view BlockCommentStart = "/*";
        constexpr std::string_view BlockCommentEnd = "*/";
        constexpr std::string_view Spaces = " \t";
        constexpr std::string_view WordEnds = " \t\r\n";
        const std::string_view text(reinterpret_cast<const char*>(source.data()), source.size());
        std::vector<std::string> files;
        size_t at = 0;

        while (at < text.size())
        {
            const std::string_view rest = text.substr(at);

            if (rest.starts_with(LineComment))
            {
                at = text.find('\n', at);
                continue;
            }

            if (rest.starts_with(BlockCommentStart))
            {
                const size_t end = text.find(BlockCommentEnd, at + BlockCommentStart.size());
                at = end == std::string_view::npos ? end : end + BlockCommentEnd.size();
                continue;
            }

            if (rest.front() != '#')
            {
                at++;
                continue;
            }

            const size_t wordEnd = std::min(text.find_first_of(WordEnds, at + 1), text.size());
            const std::string_view directive = text.substr(at + 1, wordEnd - at - 1);
            at = wordEnd;

            if (directive != "include" && directive != "include_")
            {
                continue;
            }

            const size_t open = text.find_first_not_of(Spaces, at);

            if (open == std::string_view::npos || text[open] != '"')
            {
                continue;
            }

            const size_t close = text.find('"', open + 1);

            if (close == std::string_view::npos)
            {
                break;
            }

            const std::string_view name = text.substr(open + 1, close - open - 1);
            files.push_back(directive == "include_" ? GamePath(moduleFolder, name, "") : std::string(name));
            at = close + 1;
        }

        return files;
    }

    /// <summary>A file's length and XXH3-64 of its contents.</summary>
    struct MCFileDigest
    {
        uint64_t Length = 0;
        uint64_t Hash = 0;
    };

    /// <summary>
    /// <paramref name="gamePath"/>'s stamp as MCFile::Open would find it now; none when it's held in memory (a file the
    /// game put, a test's), which has no time.
    /// </summary>
    std::optional<MCFileStamp> StampOf(std::string_view gamePath)
    {
        if (MCFileSystem::PutsImage(gamePath))
        {
            return std::nullopt;
        }

        const MCReleaseData::MCHeld held = MCReleaseData::Find(gamePath);

        if (held.InArchive)
        {
            return MCFileStamp{};
        }

        std::error_code error;
        const std::filesystem::directory_entry entry(
            held.Loose.has_value() ? *held.Loose : MCFileSystem::Resolve(gamePath), error);

        if (!error && entry.is_regular_file(error))
        {
            const std::uintmax_t size = entry.file_size(error);
            const std::filesystem::file_time_type time = entry.last_write_time(error);

            if (!error)
            {
                return MCFileStamp{.Loose = true, .Size = size, .Time = time};
            }
        }

        // The copy's loose file gone reads as none (MCFile::Open); otherwise a test's in memory, or an archive's.
        if (!held && MCFileSystem::FindImage(gamePath).has_value())
        {
            return std::nullopt;
        }

        return MCFileStamp{};
    }

    /// <summary>Whether <paramref name="until"/> (none: never) has come.</summary>
    bool Late(std::optional<std::chrono::steady_clock::time_point> until)
    {
        return until.has_value() && std::chrono::steady_clock::now() >= *until;
    }

    /// <summary>
    /// A part's files, each counted once, by key: its game path and its digest (none: the game hasn't it). Added by
    /// name, then read (<see cref="Read"/>), a slice at a time if need be.
    /// </summary>
    class MCDataFiles
    {
    public:
        /// <summary>
        /// Adds <paramref name="gamePath"/> (not a backup), to be read as the game finds it then, and for a script what
        /// it includes, its own folder the module's.
        /// </summary>
        void Add(std::string_view gamePath)
        {
            _Named.emplace_back(gamePath);
            _ToRead.push_back({.Path = std::string(gamePath), .ModuleFolder = std::string(Folder(gamePath))});
        }

        /// <summary>The files added by name, in order (what their scripts include follows from them).</summary>
        [[nodiscard]] const std::vector<std::string>& Named() const { return _Named; }

        /// <summary>
        /// Reads the files added, and what their scripts include, a file at least, until <paramref name="until"/> (none:
        /// to the end); whether every one is read.
        /// </summary>
        bool Read(std::optional<std::chrono::steady_clock::time_point> until)
        {
            while (!_ToRead.empty())
            {
                const MCToRead next = std::move(_ToRead.front());
                _ToRead.pop_front();
                ReadFile(next.Path, next.ModuleFolder);

                if (!_ToRead.empty() && Late(until))
                {
                    return false;
                }
            }

            return true;
        }

        /// <summary>How many files were read.</summary>
        [[nodiscard]] size_t FilesRead() const { return _FilesRead; }

        /// <summary>The number of files.</summary>
        [[nodiscard]] size_t Count() const { return _Files.size(); }

        /// <summary>The files' game paths, by key.</summary>
        [[nodiscard]] std::vector<std::string> Paths() const
        {
            std::vector<std::string> paths;
            paths.reserve(_Files.size());

            for (const auto& [key, file] : _Files)
            {
                paths.push_back(file.Path);
            }

            return paths;
        }

        /// <summary>
        /// Port-only (Redux HD): every file's game path and stamp as it was read, by key; none when one is held in
        /// memory.
        /// </summary>
        [[nodiscard]] std::optional<std::vector<std::pair<std::string, MCFileStamp>>> Stamps() const
        {
            std::vector<std::pair<std::string, MCFileStamp>> stamps;
            stamps.reserve(_Files.size());

            for (const auto& [key, file] : _Files)
            {
                if (!file.Stamp.has_value())
                {
                    return std::nullopt;
                }

                stamps.emplace_back(file.Path, *file.Stamp);
            }

            return stamps;
        }

        /// <summary>The files' lengths together (for the log).</summary>
        [[nodiscard]] uint64_t Bytes() const
        {
            uint64_t bytes = 0;

            for (const auto& [key, file] : _Files)
            {
                bytes += file.Digest.has_value() ? file.Digest->Length : 0;
            }

            return bytes;
        }

        /// <summary>
        /// Appends the files to <paramref name="hashed"/>, in key order: each key, a 0, then the length and hash of
        /// what the game finds (little-endian; <see cref="MissingLength"/> and 0 for a file it hasn't).
        /// </summary>
        void AppendTo(std::vector<uint8_t>& hashed) const
        {
            for (const auto& [key, file] : _Files)
            {
                hashed.insert(hashed.end(), key.begin(), key.end());
                hashed.push_back(0);
                PutWord(hashed, file.Digest.has_value() ? file.Digest->Length : MissingLength);
                PutWord(hashed, file.Digest.has_value() ? file.Digest->Hash : 0);
            }
        }

    private:
        /// <summary>A file of the part.</summary>
        struct MCDataFile
        {
            std::string Path;
            std::optional<MCFileDigest> Digest;
            /// <summary>Port-only (Redux HD): where it was read from (none: held in memory).</summary>
            std::optional<MCFileStamp> Stamp;
        };

        /// <summary>A file still to read: its game path and the folder of the module it's a source of.</summary>
        struct MCToRead
        {
            std::string Path;
            std::string ModuleFolder;
        };

        /// <summary>Reads <paramref name="gamePath"/>, a source of the module whose file is in <paramref name="moduleFolder"/>.</summary>
        void ReadFile(std::string_view gamePath, std::string_view moduleFolder)
        {
            const std::string key = Key(gamePath);

            if (OfKind(key, BackupKinds))
            {
                return;
            }

            // A source is read for its includes once for each module folder it is a part of (#include_ follows it).
            if (OfKind(key, ScriptKinds) && !_Scanned.insert(std::format("{}|{}", key, Key(moduleFolder))).second)
            {
                return;
            }

            auto [file, added] = _Files.try_emplace(key, MCDataFile{.Path = std::string(gamePath)});

            if (!added && !OfKind(key, ScriptKinds))
            {
                return;
            }

            // Stamped before it's read, so a file changed meanwhile reads as changed the next time.
            file->second.Stamp = StampOf(gamePath);
            _FilesRead++;
            MCFile reader;

            if (reader.Open(gamePath) != 0)
            {
                return;
            }

            std::vector<uint8_t> contents(reader.GetLength());
            contents.resize(static_cast<size_t>(std::max(reader.Read(contents), 0)));
            file->second.Digest =
                MCFileDigest{.Length = contents.size(), .Hash = XXH3_64bits(contents.data(), contents.size())};

            // Read next, in order, each with what it includes before the one after it (the order a file is first
            // found in names it in Paths).
            if (OfKind(key, ScriptKinds))
            {
                std::vector<MCToRead> includes;

                for (std::string& included : Includes(contents, moduleFolder))
                {
                    includes.push_back({.Path = std::move(included), .ModuleFolder = std::string(moduleFolder)});
                }

                _ToRead.insert(_ToRead.begin(), std::make_move_iterator(includes.begin()),
                               std::make_move_iterator(includes.end()));
            }
        }

        /// <summary>The files by key (sorted, so every game hashes them in the same order).</summary>
        std::map<std::string, MCDataFile> _Files;
        /// <summary>The sources read for their includes: key and module folder.</summary>
        std::set<std::string> _Scanned;
        /// <summary>The files added by name.</summary>
        std::vector<std::string> _Named;
        /// <summary>The files still to read, first to last.</summary>
        std::deque<MCToRead> _ToRead;
        /// <summary>How many were read.</summary>
        size_t _FilesRead = 0;
    };

    /// <summary>Every match's gameplay files (the rule is in network/MCGameDataHash.h), added to be read.</summary>
    MCDataFiles SharedFiles()
    {
        MCDataFiles files;
        const auto all = [](std::string_view) { return true; };

        for (const std::string& folder : {std::cref(ObjectPath), std::cref(WarriorPath), std::cref(ProfilePath)})
        {
            for (const std::string& path : FolderFiles(folder, all))
            {
                files.Add(path);
            }
        }

        files.Add(GamePath(MissionPath, GameSystemFile, FitExtension));

        for (const std::string& path : FolderFiles(MissionPath, LibraryKinds))
        {
            files.Add(path);
        }

        for (const std::string& path : FolderFiles(ShapesPath, ShapeDataKinds))
        {
            files.Add(path);
        }

        return files;
    }

    /// <summary>
    /// The gameplay files of the map <paramref name="map"/> (a scenario's TerrainFileName): every file in TerrainPath
    /// named after it (the map's own name before the first dot), but its pictures.
    /// </summary>
    std::vector<std::string> MapFiles(std::string_view map)
    {
        const std::string prefix = Key(map) + '.';
        return FolderFiles(
            TerrainPath, [&prefix](std::string_view name)
            { return name.starts_with(prefix) && !OfKind(name, PictureKinds); }, MCListed::Mission);
    }

    /// <summary>
    /// Mission file <paramref name="missionFile"/>'s gameplay files, by what it names as the game reads it
    /// (MCLogistics::LoadCampaign, MCScenario::Load): itself, its purchase list, its scenario, the scenario's script,
    /// brain parameter file and map, added to be read. A file that can't be read names nothing more.
    /// </summary>
    MCDataFiles MissionFiles(std::string_view missionFile)
    {
        MCDataFiles files;
        files.Add(missionFile);
        MCPacketFile packets;
        MCFitIniFile mission;

        if (packets.Open(missionFile) != 0 || packets.SeekPacket(0) != 0 ||
            mission.Open(packets, static_cast<uint32_t>(packets.GetPacketSize())) != 0)
        {
            return files;
        }

        if (mission.SeekBlock("General") == 0)
        {
            files.Add(GamePath(MissionPath, MPPurchaseFileName(mission), FitExtension));

            // The shop's lists, by the team's tech base (MCLogistics' multiplayer setup): the file above gives only the
            // pilots' prices.
            for (const std::string_view shop : ShopFiles)
            {
                files.Add(GamePath(MissionPath, shop, FitExtension));
            }
        }

        if (mission.SeekBlock("Multiplayer") != 0)
        {
            return files;
        }

        const MCFitResult<std::string> scenarioName = mission.Read<std::string>("MissionName");

        if (!scenarioName.has_value())
        {
            return files;
        }

        const std::string scenarioPath = GamePath(MissionPath, *scenarioName, FitExtension);
        files.Add(scenarioPath);
        MCFitIniFile scenario;

        if (scenario.Open(scenarioPath) != 0)
        {
            return files;
        }

        if (scenario.SeekBlock("Script") == 0)
        {
            if (const MCFitResult<std::string> script = scenario.Read<std::string>("ScenarioScript"))
            {
                files.Add(GamePath(MissionPath, *script, ScriptExtension));
            }
        }

        // Port-only (Redux HD): its pilots' orders (the map editor's <mission>Params), which a match map's computer
        // units play (MCReadComputerUnits): a map's own file, which the release's copy doesn't hold.
        if (scenario.SeekBlock("Warriors") == 0)
        {
            if (const MCFitResult<std::string> orders = scenario.Read<std::string>("BrainParameterFile"))
            {
                files.Add(GamePath(WarriorPath, *orders, FitExtension));
            }
        }

        if (scenario.SeekBlock("TerrainSystem") == 0)
        {
            if (const MCFitResult<std::string> map = scenario.Read<std::string>("TerrainFileName"))
            {
                for (const std::string& path : MapFiles(*map))
                {
                    files.Add(path);
                }
            }
        }

        return files;
    }

    /// <summary>
    /// Port-only (Redux HD): one part's hash worked out a slice at a time, or found kept: its files named, then each
    /// kept file's stamp checked (named as before), else every file read.
    /// </summary>
    class MCPartHash
    {
    public:
        /// <param name="kept">Where the part is kept (the store outlives the part's hash).</param>
        /// <param name="name">Names the part's files.</param>
        /// <param name="what">The part, for the log.</param>
        MCPartHash(std::shared_ptr<const MCKeptPart>& kept, std::function<MCDataFiles()> name, std::string what)
            : _Kept(kept), _Name(std::move(name)), _What(std::move(what))
        {
        }

        /// <summary>
        /// Works on the part, a step at least, until <paramref name="until"/> (none: to the end); the part as hashed once
        /// it's worked out.
        /// </summary>
        std::shared_ptr<const MCKeptPart> Step(std::optional<std::chrono::steady_clock::time_point> until)
        {
            if (_Done != nullptr)
            {
                return _Done;
            }

            const auto start = std::chrono::steady_clock::now();
            _Steps++;
            std::shared_ptr<const MCKeptPart> done = Work(until);
            _Spent += std::chrono::steady_clock::now() - start;

            if (done == nullptr)
            {
                return nullptr;
            }

            if (_Files->FilesRead() != 0)
            {
                const std::chrono::duration<double, std::milli> spent = _Spent;
                SDL_Log("Game data: %s: %zu files (%llu bytes) hashed in %.1f ms over %d frames", _What.c_str(),
                        _Files->Count(), static_cast<unsigned long long>(_Files->Bytes()), spent.count(), _Steps);
            }

            _Done = std::move(done);
            return _Done;
        }

        /// <summary>How many files were read for it so far.</summary>
        [[nodiscard]] size_t FilesRead() const { return _Files.has_value() ? _Files->FilesRead() : 0; }

    private:
        /// <summary><see cref="Step"/>'s work.</summary>
        std::shared_ptr<const MCKeptPart> Work(std::optional<std::chrono::steady_clock::time_point> until)
        {
            if (!_Files.has_value())
            {
                _Files = _Name();

                // Taken now, so a part kept by another's hash meanwhile is checked whole.
                if (_Kept != nullptr && _Kept->Named == _Files->Named())
                {
                    _Checking = _Kept;
                }

                if (Late(until))
                {
                    return nullptr;
                }
            }

            while (_Checking != nullptr && _Checked < _Checking->Stamps.size())
            {
                const auto& [path, stamp] = _Checking->Stamps[_Checked++];

                if (StampOf(path) != stamp)
                {
                    SDL_Log("Game data: %s: %s changed, hashed again", _What.c_str(), path.c_str());
                    _Checking.reset();
                    break;
                }

                if (_Checked < _Checking->Stamps.size() && Late(until))
                {
                    return nullptr;
                }
            }

            if (_Checking != nullptr)
            {
                return _Checking;
            }

            if (!_Files->Read(until))
            {
                return nullptr;
            }

            auto part = std::make_shared<MCKeptPart>();
            part->Named = _Files->Named();
            _Files->AppendTo(part->Appended);

            // A file held in memory has no time to tell it's the same by: such a part is hashed again each time.
            if (std::optional stamps = _Files->Stamps(); stamps.has_value())
            {
                part->Stamps = std::move(*stamps);
                _Kept = part;
            }
            else
            {
                _Kept.reset();
            }

            return part;
        }

        std::shared_ptr<const MCKeptPart>& _Kept;
        std::function<MCDataFiles()> _Name;
        std::string _What;
        /// <summary>The files named, read if need be.</summary>
        std::optional<MCDataFiles> _Files;
        /// <summary>The kept part being checked, and how many of its files are.</summary>
        std::shared_ptr<const MCKeptPart> _Checking;
        size_t _Checked = 0;
        std::shared_ptr<const MCKeptPart> _Done;
        /// <summary>For the log: the time worked and the steps (frames) it took.</summary>
        std::chrono::steady_clock::duration _Spent{};
        int32_t _Steps = 0;
    };

    /// <summary>The current context's kept parts, made the first time.</summary>
    std::shared_ptr<MCKeptDataHashes> KeptHashes()
    {
        std::shared_ptr<MCKeptDataHashes>& kept = MCGameContext::Current().KeptDataHashes();

        if (kept == nullptr)
        {
            kept = std::make_shared<MCKeptDataHashes>();
        }

        return kept;
    }

    /// <summary>Every match's part's hash, kept in <paramref name="kept"/> as the release's copy is read or not.</summary>
    MCPartHash SharedPart(MCKeptDataHashes& kept, bool playing)
    {
        return MCPartHash(kept.Shared[playing ? 1 : 0], SharedFiles, "shared gameplay files");
    }

    /// <summary>XXH3-64 of a part's files as laid out.</summary>
    uint64_t HashOf(const MCKeptPart& part)
    {
        return XXH3_64bits(part.Appended.data(), part.Appended.size());
    }
}

/// <summary>Port-only (Redux HD): a report's work: the mission file looked for, then the two parts.</summary>
struct MCDataHashJob::MCWork
{
    MCWork(std::string_view missionFile, std::shared_ptr<MCKeptDataHashes> kept, bool playing)
        : MissionFile(missionFile)
        , Kept(std::move(kept))
        , Shared(SharedPart(*Kept, playing))
        , Mission(
              Kept->Missions[playing ? 1 : 0][Key(missionFile)], [file = MissionFile] { return MissionFiles(file); },
              MissionFile)
    {
    }

    std::string MissionFile;
    /// <summary>The context's kept parts, held while the job works on them.</summary>
    std::shared_ptr<MCKeptDataHashes> Kept;
    /// <summary>Whether the mission file is there (none: not looked for yet).</summary>
    std::optional<bool> Found;
    MCPartHash Shared;
    MCPartHash Mission;
    std::optional<uint32_t> Report;
};

MCDataHashJob::MCDataHashJob(std::string_view missionFile)
    : _Work(std::make_unique<MCWork>(missionFile, KeptHashes(), MCReleaseData::Playing()))
{
}

MCDataHashJob::~MCDataHashJob() = default;
MCDataHashJob::MCDataHashJob(MCDataHashJob&&) noexcept = default;
MCDataHashJob& MCDataHashJob::operator=(MCDataHashJob&&) noexcept = default;

const std::string& MCDataHashJob::MissionFile() const
{
    return _Work->MissionFile;
}

std::optional<uint32_t> MCDataHashJob::Step(std::chrono::steady_clock::duration budget)
{
    return Run(std::chrono::steady_clock::now() + budget);
}

uint32_t MCDataHashJob::Finish()
{
    // Worked to the end, every part is done, so the report is there.
    return Run(std::nullopt).value_or(NoFile);
}

std::optional<uint32_t> MCDataHashJob::Run(std::optional<std::chrono::steady_clock::time_point> until)
{
    MCWork& work = *_Work;

    if (work.Report.has_value())
    {
        return work.Report;
    }

    if (!work.Found.has_value())
    {
        MCFile file;
        work.Found = file.Open(work.MissionFile) == 0;

        if (!*work.Found)
        {
            work.Report = NoFile;
            return work.Report;
        }
    }

    // The mission's part goes on in the same step (a file at least), so a step always gets somewhere.
    const std::shared_ptr<const MCKeptPart> shared = work.Shared.Step(until);

    if (shared == nullptr)
    {
        return std::nullopt;
    }

    const std::shared_ptr<const MCKeptPart> mission = work.Mission.Step(until);

    if (mission == nullptr)
    {
        return std::nullopt;
    }

    // The shared part's hash, then the mission's files.
    std::vector<uint8_t> hashed;
    PutWord(hashed, HashOf(*shared));
    hashed.insert(hashed.end(), mission->Appended.begin(), mission->Appended.end());
    const uint64_t hash = XXH3_64bits(hashed.data(), hashed.size());
    const auto folded = static_cast<uint32_t>(hash ^ (hash >> FoldShift));
    work.Report = folded != NoFile ? folded : ZeroFolded;
    return work.Report;
}

size_t MCDataHashJob::FilesRead() const
{
    return _Work->Shared.FilesRead() + _Work->Mission.FilesRead();
}

std::vector<std::string> MCSharedDataFiles()
{
    MCDataFiles files = SharedFiles();
    files.Read(std::nullopt);
    return files.Paths();
}

std::vector<std::string> MCMissionDataFiles(std::string_view missionFile)
{
    MCDataFiles files = MissionFiles(missionFile);
    files.Read(std::nullopt);
    return files.Paths();
}

uint64_t MCSharedDataHash()
{
    const std::shared_ptr<MCKeptDataHashes> kept = KeptHashes();
    return HashOf(*SharedPart(*kept, MCReleaseData::Playing()).Step(std::nullopt));
}

uint32_t MCMissionDataHash(std::string_view missionFile)
{
    return MCDataHashJob(missionFile).Finish();
}

std::chrono::steady_clock::duration MCDataHashSlice(std::chrono::steady_clock::duration frame)
{
    const std::chrono::steady_clock::duration share = frame / SliceShare;
    return std::clamp<std::chrono::steady_clock::duration>(share, LeastSlice, MostSlice);
}
