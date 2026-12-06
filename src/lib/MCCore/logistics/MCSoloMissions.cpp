#include "stdafx.h"
#include "logistics/MCSoloMissions.h"
#include "lib/MCFile.h"
#include "logistics/MCMissionNames.h"
#include "main/MCFanCampaign.h"
#include "main/MCGamePaths.h"
#include "platform/MCFileSystem.h"

#include <nlohmann/json.hpp>

// xxHash, header-only: its functions inline in this file alone.
#define XXH_INLINE_ALL
#include "xxhash.h"

#include <charconv>
#include <fstream>
#include <set>
#include <unordered_map>

namespace
{
    using MCMissionNames::Lowered;

    constexpr std::string_view SoloExtension = ".sol";
    constexpr std::string_view ScriptExtension = ".abl";
    /// <summary>The wins' file: its format, and its members.</summary>
    constexpr int WinsFormat = 1;
    constexpr const char* FormatMember = "format";
    constexpr const char* WinsMember = "wins";
    constexpr const char* KeyMember = "key";
    constexpr const char* PackageMember = "package";
    constexpr const char* FileMember = "file";
    constexpr const char* WhenMember = "won";
    /// <summary>The most wins kept (one a mission: every package's is under 700), and the file's most bytes read.</summary>
    constexpr size_t MostWins = 4096;
    constexpr std::uintmax_t MostWinsBytes = 1024 * 1024;
    /// <summary>The written file's name while it's written, before it takes the file's place.</summary>
    constexpr std::string_view WritingSuffix = ".new";
    /// <summary>Beside it, the wins' file found not to be a list of wins, set aside before a win writes over it.</summary>
    constexpr std::string_view SetAsideSuffix = ".bad";
    /// <summary>The file's indent: one space a level, readable and small.</summary>
    constexpr int WinsIndent = 1;
    /// <summary>The most files a mission's script includes followed (its own, then those it names, and theirs).</summary>
    constexpr size_t MostScriptFiles = 64;
    /// <summary>A file a key's read found missing, hashed in its place.</summary>
    constexpr uint64_t MissingFile = 0x6d697373696e6721ULL;
    /// <summary>The extensions of the files a script names that it includes (as tools/fan-maps' scan follows them).</summary>
    constexpr std::array<std::string_view, 3> IncludedExtensions = {".abi", ".abl", ".fit"};

    /// <summary>
    /// The files a script's text <paramref name="text"/> includes: each quoted name ending in an included file's
    /// extension, as the mission's files name it ("include.abi").
    /// </summary>
    std::vector<std::string> IncludedBy(std::string_view text)
    {
        std::vector<std::string> named;
        size_t at = 0;

        while ((at = text.find('"', at)) != std::string_view::npos)
        {
            const size_t end = text.find_first_of("\"\n", at + 1);

            if (end == std::string_view::npos)
            {
                break;
            }

            if (text[end] == '\n')
            {
                at = end + 1;
                continue;
            }

            const std::string word = Lowered(text.substr(at + 1, end - at - 1));
            at = end + 1;

            if (std::ranges::any_of(IncludedExtensions, [&word](std::string_view extension)
                                    { return word.size() > extension.size() && word.ends_with(extension); }))
            {
                named.push_back(word);
            }
        }

        return named;
    }

    /// <summary>A package's campaign.json's stamp now; none when it can't be told (read again each look).</summary>
    template <typename TStamp> std::optional<TStamp> ManifestStampOf(const std::filesystem::path& folder)
    {
        const std::filesystem::path manifest = folder / MCFileSystem::FromUtf8(MCFanCampaign::Manifest);
        std::error_code error;
        TStamp stamp{.Size = std::filesystem::file_size(manifest, error)};

        if (!error)
        {
            stamp.Written = std::filesystem::last_write_time(manifest, error);
        }

        if (error)
        {
            SDL_Log("Solo missions: %s's stamp can't be told (%s): its missions are read again",
                    MCFileSystem::ToUtf8(manifest).c_str(), error.message().c_str());
            return std::nullopt;
        }

        return stamp;
    }

    /// <summary>Whether <paramref name="file"/> lies in <paramref name="folder"/> (a package's own, not the release's).</summary>
    bool Within(const std::filesystem::path& file, const std::filesystem::path& folder)
    {
        const std::filesystem::path relative = file.lexically_normal().lexically_relative(folder.lexically_normal());
        return !relative.empty() && *relative.begin() != "..";
    }

    bool IsGold(std::string_view name)
    {
        return std::ranges::any_of(MCSoloMissions::GoldFiles, [lowered = Lowered(name)](std::string_view gold)
                                   { return Lowered(gold) == lowered; });
    }

    /// <summary>By their files' names, so a series stays together (The ComStar Contract Parts 1 to 4).</summary>
    void SortByFile(std::vector<MCSoloMissions::MCMission>& missions)
    {
        std::ranges::sort(missions, [](const MCSoloMissions::MCMission& a, const MCSoloMissions::MCMission& b)
                          { return Lowered(a.Solo.Name) < Lowered(b.Solo.Name); });
    }

    /// <summary>Whether two lists of sources show the same (a look that changed nothing isn't shown again).</summary>
    bool SameSources(const std::vector<MCSoloMissions::MCSource>& a, const std::vector<MCSoloMissions::MCSource>& b)
    {
        const auto sameMission = [](const MCSoloMissions::MCMission& x, const MCSoloMissions::MCMission& y)
        {
            return x.Key == y.Key && x.Solo.Name == y.Solo.Name && x.Solo.MissionName == y.Solo.MissionName &&
                   x.Solo.Stop.Fault == y.Solo.Stop.Fault && x.AlsoIn == y.AlsoIn;
        };

        const auto sameSource = [&](const MCSoloMissions::MCSource& x, const MCSoloMissions::MCSource& y)
        {
            return x.From == y.From && x.Package == y.Package &&
                   std::ranges::equal(x.Missions, y.Missions, sameMission);
        };

        return std::ranges::equal(a, b, sameSource);
    }

    std::filesystem::path WinsPath()
    {
        const std::filesystem::path& user = MCFileSystem::UserRoot();
        return user.empty() ? std::filesystem::path() : user / MCFileSystem::FromUtf8(MCSoloMissions::WinsFile);
    }
}

MCSoloMissions::MCSoloMissions() = default;

MCSoloMissions::~MCSoloMissions()
{
    Settle();
}

MCSoloMissions& MCSoloMissions::Game()
{
    static MCSoloMissions missions;
    return missions;
}

void MCSoloMissions::Look(const std::vector<std::string>& order)
{
    // Asked while a look runs (a package's install ending meanwhile, which that look may have missed): looked again
    // once that one is taken in.
    if (_Job != nullptr)
    {
        _Again = order;
        return;
    }

    // The installed packages, the list's order first: each read again only once its campaign.json changed.
    std::vector<MCFanCampaign::MCPackage> installed = MCFanCampaign::Installed(MCFileSystem::GameRoot());
    std::ranges::stable_sort(installed,
                             [&order](const MCFanCampaign::MCPackage& a, const MCFanCampaign::MCPackage& b)
                             {
                                 const auto place = [&order](const std::string& id)
                                 { return std::ranges::find(order, id) - order.begin(); };
                                 return place(a.Id) < place(b.Id);
                             });
    std::vector<MCToRead> toRead;
    auto job = std::make_unique<MCJob>();

    for (const MCFanCampaign::MCPackage& package : installed)
    {
        job->Looked.Order.push_back(package.Id);
        const std::optional<MCStamp> stamp = ManifestStampOf<MCStamp>(package.Folder);

        if (const auto kept = std::ranges::find(_Kept, package.Id, &MCKept::Package);
            kept != _Kept.end() && stamp.has_value() && kept->Stamp == *stamp)
        {
            continue;
        }

        // Readers made on the game's thread, read on the look's.
        toRead.push_back(MCToRead{.Package = package.Id,
                                  .Folder = package.Folder,
                                  .Stamp = stamp.value_or(MCStamp{.Written = std::filesystem::file_time_type::max()}),
                                  .Reader = std::make_shared<MCFanCampaign::MCReader>(package.Id)});
    }

    // The missions' names (MCMissionNames, read at their first use) read on the game's thread, so the look only reads them.
    MCMissionNames::Operation(std::string_view());
    auto release = std::make_shared<MCFanCampaign::MCReader>(std::nullopt);
    MCJob& running = *job;
    job->Thread = std::jthread(
        [&running, release = std::move(release), kept = _KeptRelease, toRead = std::move(toRead)]
        {
            LookIn(running.Looked, release, kept, toRead);
            running.Done.store(true, std::memory_order_release);
        });
    _Job = std::move(job);
}

void MCSoloMissions::LookIn(MCLooked& looked, const std::shared_ptr<MCFanCampaign::MCReader>& release,
                            const std::vector<MCKeptMission>& kept, const std::vector<MCToRead>& packages)
{
    // The release's own: Gold's three by their names (a copy in the user folder too), any other the player's; each read
    // again only once a file its read opened changed.
    for (const MCFoundFile& found : release->FindFileSources(GamePath(SavePath, "*", SoloExtension)))
    {
        std::string name = MCFileSystem::ToUtf8(MCFileSystem::FromUtf8(found.Name).stem());
        const bool gold = IsGold(name);
        const auto was = std::ranges::find_if(kept, [&name](const MCKeptMission& mission)
                                              { return Lowered(mission.Mission.Solo.Name) == Lowered(name); });

        if (was != kept.end() && was->Gold == gold &&
            std::ranges::equal(was->Mission.Solo.Files, was->Stamps, {},
                               [&release](const std::string& file) { return StampOf(*release, file); }))
        {
            looked.Release.push_back(*was);
            continue;
        }

        MCKeptMission read{.Mission = ReadMission(std::move(name), *release), .Gold = gold};
        std::ranges::transform(read.Mission.Solo.Files, std::back_inserter(read.Stamps),
                               [&release](const std::string& file) { return StampOf(*release, file); });
        looked.Release.push_back(std::move(read));
        looked.Reads++;
    }

    for (const MCToRead& package : packages)
    {
        looked.Read.push_back(
            MCKept{.Package = package.Package, .Stamp = package.Stamp, .Missions = ReadPackage(package, looked.Reads)});
    }
}

auto MCSoloMissions::StampOf(MCFanCampaign::MCReader& reader, const std::string& gamePath) -> MCFileStamp
{
    MCFileStamp stamp{.File = reader.Resolve(gamePath)};
    std::error_code error;
    stamp.There = std::filesystem::is_regular_file(stamp.File, error);

    // One in the game's archives (no file of its own) is there as long as they are: it stamps as missing, unchanged.
    if (stamp.There)
    {
        stamp.Size = std::filesystem::file_size(stamp.File, error);
        stamp.Written = error ? std::filesystem::file_time_type{} : std::filesystem::last_write_time(stamp.File, error);
    }

    if (error)
    {
        SDL_Log("Solo missions: %s's size and time can't be told (%s): read again each time", gamePath.c_str(),
                error.message().c_str());
        // Never equal to a stamp taken before: the single mission reads again.
        stamp.There = false;
        stamp.Written = std::filesystem::file_time_type::max();
    }

    return stamp;
}

auto MCSoloMissions::ReadPackage(const MCToRead& package, uint64_t& reads) -> std::vector<MCMission>
{
    std::vector<MCMission> missions;
    MCFanCampaign::MCReader& reader = *package.Reader;

    // Its own: the .sol files in its folder (the release's and the player's are listed apart).
    for (const MCFoundFile& found : reader.FindFileSources(GamePath(SavePath, "*", SoloExtension)))
    {
        std::string name = MCFileSystem::ToUtf8(MCFileSystem::FromUtf8(found.Name).stem());

        if (!Within(reader.Resolve(GamePath(SavePath, name, SoloExtension)), package.Folder))
        {
            continue;
        }

        missions.push_back(ReadMission(std::move(name), reader));
        reads++;
    }

    SortByFile(missions);
    return missions;
}

auto MCSoloMissions::ReadMission(std::string name, MCFanCampaign::MCReader& reader) -> MCMission
{
    MCMission mission{.Solo = MCSaves::ReadSolo(std::move(name), reader)};
    mission.Key = KeyOf(mission.Solo, reader);
    return mission;
}

uint64_t MCSoloMissions::KeyOf(const MCSaves::MCSolo& solo, MCFanCampaign::MCReader& reader)
{
    // Each file's hash, then its script's and the files that includes', in the order met: hashed together.
    std::vector<uint64_t> parts;
    const auto add = [&](const std::string& gamePath) -> std::optional<std::vector<uint8_t>>
    {
        std::optional<std::vector<uint8_t>> bytes = reader.Read(gamePath);
        const std::string lowered = Lowered(gamePath);
        parts.push_back(XXH3_64bits(lowered.data(), lowered.size()));
        parts.push_back(bytes.has_value() ? XXH3_64bits(bytes->data(), bytes->size()) : MissingFile);
        return bytes;
    };

    for (const std::string& file : solo.Files)
    {
        add(file);
    }

    std::vector<std::string> queue;
    std::set<std::string> seen;

    if (!solo.Scenario.empty())
    {
        queue.push_back(
            Lowered(std::format("{}{}", solo.Script.empty() ? solo.Scenario : solo.Script, ScriptExtension)));
    }

    while (!queue.empty() && seen.size() < MostScriptFiles)
    {
        const std::string file = std::move(queue.front());
        queue.erase(queue.begin());

        if (!seen.insert(file).second)
        {
            continue;
        }

        if (const std::optional<std::vector<uint8_t>> bytes = add(GamePath(MissionPath, file)); bytes.has_value())
        {
            std::ranges::move(IncludedBy(std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size())),
                              std::back_inserter(queue));
        }
    }

    return XXH3_64bits(parts.data(), parts.size() * sizeof(uint64_t));
}

void MCSoloMissions::Update()
{
    if (_Job == nullptr || !_Job->Done.load(std::memory_order_acquire))
    {
        return;
    }

    Settle();

    if (std::optional<std::vector<std::string>> again = std::exchange(_Again, std::nullopt); again.has_value())
    {
        Look(*again);
    }
}

void MCSoloMissions::Settle()
{
    if (_Job == nullptr)
    {
        return;
    }

    _Job->Thread.join();
    MCLooked looked = std::move(_Job->Looked);
    _Job.reset();
    TakeIn(std::move(looked));
}

void MCSoloMissions::TakeIn(MCLooked looked)
{
    _Reads += looked.Reads;
    _KeptRelease = looked.Release;
    std::vector<MCMission> gold;
    std::vector<MCMission> yours;

    for (const MCKeptMission& kept : _KeptRelease)
    {
        (kept.Gold ? gold : yours).push_back(kept.Mission);
    }

    SortByFile(gold);
    SortByFile(yours);

    // The packages read kept in place of what was; those gone (removed) let go of.
    for (MCKept& read : looked.Read)
    {
        std::erase_if(_Kept, [&read](const MCKept& kept) { return kept.Package == read.Package; });
        _Kept.push_back(std::move(read));
    }

    std::erase_if(_Kept, [&looked](const MCKept& kept)
                  { return std::ranges::find(looked.Order, kept.Package) == looked.Order.end(); });

    // Each copy once: under the first source that has it, the later packages carrying it named on it.
    std::vector<MCSource> sources;
    std::unordered_map<uint64_t, std::pair<size_t, size_t>> first;
    const auto add = [&](MCFrom from, std::optional<std::string> package, const std::vector<MCMission>& missions)
    {
        MCSource source{.From = from, .Package = std::move(package)};

        for (const MCMission& mission : missions)
        {
            if (const auto found = first.find(mission.Key); found != first.end())
            {
                // The first may be in the source being made (only a collision of keys: each holds its file's path).
                MCSource& holder = found->second.first < sources.size() ? sources[found->second.first] : source;
                MCMission& shown = holder.Missions[found->second.second];

                if (source.Package.has_value() &&
                    std::ranges::find(shown.AlsoIn, *source.Package) == shown.AlsoIn.end())
                {
                    shown.AlsoIn.push_back(*source.Package);
                }

                continue;
            }

            first.emplace(mission.Key, std::pair{sources.size(), source.Missions.size()});
            source.Missions.push_back(MCMission{.Solo = mission.Solo, .Key = mission.Key});
        }

        sources.push_back(std::move(source));
    };

    add(MCFrom::Gold, std::nullopt, gold);

    for (const std::string& id : looked.Order)
    {
        if (const auto kept = std::ranges::find(_Kept, id, &MCKept::Package); kept != _Kept.end())
        {
            add(MCFrom::Package, id, kept->Missions);
        }
    }

    add(MCFrom::Yours, std::nullopt, yours);

    if (sources.back().Missions.empty())
    {
        sources.pop_back();
    }

    if (!SameSources(sources, _Sources))
    {
        _Sources = std::move(sources);
        _Revision++;
    }
}

std::optional<SDL_Time> MCSoloMissions::WonAt(const MCMission& mission, const MCSource& source)
{
    ReadWins();
    const std::string file = Lowered(mission.Solo.Name);
    const std::string package = source.Package.value_or(std::string());
    std::optional<SDL_Time> won;

    for (const MCWin& win : _Wins)
    {
        const bool carried =
            win.Package == package || std::ranges::find(mission.AlsoIn, win.Package) != mission.AlsoIn.end();

        if ((win.Key == mission.Key || (carried && Lowered(win.File) == file)) && (!won.has_value() || win.When > *won))
        {
            won = win.When;
        }
    }

    return won;
}

void MCSoloMissions::Won(std::string_view name, const std::optional<std::string>& package)
{
    ReadWins();
    // Its key as listed; one not listed (started elsewhere than SOLO MISSIONS) kept by its file alone.
    uint64_t key = 0;

    for (const MCSource& source : _Sources)
    {
        for (const MCMission& mission : source.Missions)
        {
            const bool carried =
                source.Package == package ||
                (package.has_value() && std::ranges::find(mission.AlsoIn, *package) != mission.AlsoIn.end());

            if (carried && Lowered(mission.Solo.Name) == Lowered(name))
            {
                key = mission.Key;
            }
        }
    }

    MCWin win{.Key = key,
              .Package = package.value_or(std::string()),
              .File = std::string(name),
              .When = MCSaves::Game().Now()};
    std::erase_if(_Wins, [&win](const MCWin& kept)
                  { return kept.Package == win.Package && Lowered(kept.File) == Lowered(win.File); });
    _Wins.push_back(std::move(win));

    if (_Wins.size() > MostWins)
    {
        _Wins.erase(_Wins.begin());
    }

    _Revision++;
    WriteWins();
}

void MCSoloMissions::ReadWins()
{
    if (std::exchange(_WinsRead, true))
    {
        return;
    }

    const std::filesystem::path path = WinsPath();
    std::error_code error;

    if (path.empty() || !std::filesystem::exists(path, error))
    {
        return;
    }

    const std::uintmax_t bytes = std::filesystem::file_size(path, error);
    std::ifstream file;

    if (!error && bytes <= MostWinsBytes)
    {
        file.open(path, std::ios::binary);
    }

    // One that can't be read now (held by another program): the wins of this run aren't written over it.
    if (error || (bytes <= MostWinsBytes && !file.is_open()))
    {
        SDL_Log("Solo missions: the wins in %s can't be read (%s): this run's aren't kept",
                MCFileSystem::ToUtf8(path).c_str(), error ? error.message().c_str() : "it can't be opened");
        _WinsHeld = true;
        return;
    }

    const std::string text = file.is_open()
                                 ? std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>())
                                 : std::string();

    if (file.bad())
    {
        SDL_Log("Solo missions: the wins in %s can't be read: this run's aren't kept",
                MCFileSystem::ToUtf8(path).c_str());
        _WinsHeld = true;
        return;
    }

    const nlohmann::json json = nlohmann::json::parse(text, nullptr, false);

    // One too long or not a list of wins: set aside (the next win would write over it), none kept.
    if (bytes > MostWinsBytes || json.is_discarded() || !json.is_object() || !json.contains(WinsMember) ||
        !json[WinsMember].is_array())
    {
        std::filesystem::path aside = path;
        aside += MCFileSystem::FromUtf8(SetAsideSuffix);
        std::filesystem::rename(path, aside, error);

        if (error)
        {
            SDL_Log("Solo missions: the wins in %s aren't a list of wins and can't be set aside (%s): this run's "
                    "aren't kept",
                    MCFileSystem::ToUtf8(path).c_str(), error.message().c_str());
            _WinsHeld = true;
            return;
        }

        SDL_Log("Solo missions: the wins in %s aren't a list of wins: set aside as %s, none kept",
                MCFileSystem::ToUtf8(path).c_str(), MCFileSystem::ToUtf8(aside).c_str());
        return;
    }

    for (const nlohmann::json& entry : json[WinsMember])
    {
        if (!entry.is_object() || !entry.contains(KeyMember) || !entry[KeyMember].is_string() ||
            !entry.contains(PackageMember) || !entry[PackageMember].is_string() || !entry.contains(FileMember) ||
            !entry[FileMember].is_string() || !entry.contains(WhenMember) || !entry[WhenMember].is_number_integer())
        {
            SDL_Log("Solo missions: a win in %s isn't one: left out", MCFileSystem::ToUtf8(path).c_str());
            continue;
        }

        const std::string key = entry[KeyMember].get<std::string>();
        uint64_t value = 0;

        if (const auto [end, failed] = std::from_chars(key.data(), key.data() + key.size(), value, 16);
            failed != std::errc() || end != key.data() + key.size())
        {
            SDL_Log("Solo missions: a win's key in %s (\"%s\") isn't one: left out", MCFileSystem::ToUtf8(path).c_str(),
                    key.c_str());
            continue;
        }

        _Wins.push_back(MCWin{.Key = value,
                              .Package = entry[PackageMember].get<std::string>(),
                              .File = entry[FileMember].get<std::string>(),
                              .When = entry[WhenMember].get<SDL_Time>()});

        if (_Wins.size() == MostWins)
        {
            break;
        }
    }
}

void MCSoloMissions::WriteWins() const
{
    const std::filesystem::path path = WinsPath();

    if (path.empty() || _WinsHeld)
    {
        SDL_Log("Solo missions: %s: the win is kept until the game ends",
                path.empty() ? "no user folder" : "the wins' file couldn't be read");
        return;
    }

    nlohmann::json wins = nlohmann::json::array();

    for (const MCWin& win : _Wins)
    {
        wins.push_back({{KeyMember, std::format("{:016x}", win.Key)},
                        {PackageMember, win.Package},
                        {FileMember, win.File},
                        {WhenMember, win.When}});
    }

    const std::string text = nlohmann::json{{FormatMember, WinsFormat}, {WinsMember, std::move(wins)}}.dump(WinsIndent);
    // Written beside it, then in its place: a write cut short leaves the wins as they were.
    std::filesystem::path writing = path;
    writing += MCFileSystem::FromUtf8(WritingSuffix);
    std::ofstream file(writing, std::ios::binary | std::ios::trunc);
    file << text;
    file.close();
    std::error_code error;

    if (!file)
    {
        SDL_Log("Solo missions: the wins can't be written to %s", MCFileSystem::ToUtf8(writing).c_str());
        return;
    }

    std::filesystem::rename(writing, path, error);

    if (error)
    {
        SDL_Log("Solo missions: the wins can't take %s's place (%s)", MCFileSystem::ToUtf8(path).c_str(),
                error.message().c_str());
    }
}
