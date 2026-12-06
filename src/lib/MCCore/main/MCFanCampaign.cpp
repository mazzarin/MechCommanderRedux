#include "stdafx.h"
#include "main/MCFanCampaign.h"
#include "lib/MCFastFileSet.h"
#include "lib/MCFilesAhead.h"
#include "lib/MCReleaseData.h"
#include "logistics/MCLogPort.h"
#include "logistics/MCMatchMaps.h"
#include "logistics/MCOperationVideo.h"
#include "logistics/MCSaves.h"
#include "logistics/MCSoloMissions.h"
#include "main/MCGameContext.h"
#include "main/MCSystemConfig.h"
#include "main/MCUpdater.h"
#include "platform/MCFileSystem.h"
#include "platform/MCServices.h"
#include "platform/MCUtf8Path.h"
#include "sound/MCMusicAhead.h"
#include "sprite/MCHdArt.h"
#include "ui/MCRmlArt.h"

#include <nlohmann/json.hpp>

namespace
{
    /// <summary>The longest id a package may have (it names folders).</summary>
    constexpr size_t MostIdCharacters = 32;

    /// <summary>
    /// The largest <c>campaign.json</c> read: a package's lists its campaigns, their authors and its files (Xenocide &amp;
    /// Bengal Lancers' 2,000 of them in 360 KB), so a larger file isn't one.
    /// </summary>
    constexpr std::uintmax_t MostManifestBytes = 4 << 20;

    /// <summary>How a list of authors is joined: "magicX, Salgoth and WolfCross".</summary>
    constexpr std::string_view ListComma = ", ";
    constexpr std::string_view ListAnd = " and ";

    /// <summary>The change of screen's piece the change of data is (the frame log's part).</summary>
    constexpr std::string_view ChangePart = "campaign.data";

    /// <summary>
    /// <c>campaign.json</c>'s members the game reads: the package's id, name, version, size and campaigns; a campaign's
    /// slot, name, authors, credit and missions.
    /// </summary>
    constexpr std::string_view IdMember = "id";
    constexpr std::string_view NameMember = "name";
    constexpr std::string_view VersionMember = "version";
    constexpr std::string_view BytesMember = "bytes";
    constexpr std::string_view CampaignsMember = "campaigns";
    constexpr std::string_view SlotMember = "slot";
    constexpr std::string_view AuthorsMember = "authors";
    constexpr std::string_view CreditMember = "credit";
    constexpr std::string_view MissionsMember = "missions";

    /// <summary>
    /// <c>campaign.json</c>'s members the game reads past the import's own: a campaign's short name, page credit and
    /// summary, a record's title.
    /// </summary>
    constexpr std::string_view ShortMember = "short";
    constexpr std::string_view SummaryMember = "summary";
    constexpr std::string_view CreditPageMember = "credit_page";
    constexpr std::string_view TitleMember = "title";

    /// <summary>The archives' pattern (the game's FastFiles, MCSystemConfig's OpenGameFastFiles).</summary>
    constexpr std::string_view ArchivePattern = "*.fst";

    /// <summary>Whether <paramref name="c"/> may be in an id: an ASCII lower-case letter, digit or '-'.</summary>
    bool IsIdCharacter(char c)
    {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
    }

    /// <summary>The package in play (MCFanCampaign::Play's), and the one whose campaign the game holds.</summary>
    struct MCState
    {
        std::optional<MCFanCampaign::MCPlayed> InPlay;
        std::optional<std::string> Held;
    };

    MCState& State()
    {
        static MCState state;
        return state;
    }

    /// <summary>
    /// Whether the updater is changing package <paramref name="id"/>'s files (step 2's MCUpdater: a GET or REMOVE under
    /// way, or a REMOVE chosen and waiting): its campaign isn't started meanwhile.
    /// </summary>
    bool UpdaterChanging(std::string_view id)
    {
        const std::vector<MCUpdater::MCCampaignPackage>& packages = MCUpdater::CampaignPackages();
        const auto row = std::ranges::find(packages, id, &MCUpdater::MCCampaignPackage::Id);
        return row != packages.end() && (row->Stage == MCUpdater::MCStage::Downloading || !row->Chosen);
    }

    /// <summary>A string member <paramref name="name"/> of <paramref name="object"/>; none when it isn't one.</summary>
    std::optional<std::string> StringIn(const nlohmann::json& object, std::string_view name)
    {
        const auto found = object.find(name);
        return found != object.end() && found->is_string() ? std::optional(found->get<std::string>()) : std::nullopt;
    }

    /// <summary>A whole number member <paramref name="name"/> of <paramref name="object"/>, 0 or more; none when it isn't one.</summary>
    std::optional<uint64_t> CountIn(const nlohmann::json& object, std::string_view name)
    {
        const auto found = object.find(name);
        return found != object.end() && found->is_number_unsigned() ? std::optional(found->get<uint64_t>())
                                                                    : std::nullopt;
    }

    /// <summary>A campaign of a package's <c>campaign.json</c>; none when it isn't one (no slot or name).</summary>
    std::optional<MCFanCampaign::MCCampaign> CampaignIn(const nlohmann::json& entry)
    {
        if (!entry.is_object())
        {
            return std::nullopt;
        }

        const std::optional<std::string> slot = StringIn(entry, SlotMember);
        const std::optional<std::string> name = StringIn(entry, NameMember);

        if (!slot.has_value() || (*slot != MCFanCampaign::OriginalSlot && *slot != MCFanCampaign::ExpansionSlot) ||
            !name.has_value() || name->empty())
        {
            return std::nullopt;
        }

        std::vector<std::string> authors;

        if (const auto listed = entry.find(AuthorsMember); listed != entry.end() && listed->is_array())
        {
            for (const nlohmann::json& author : *listed)
            {
                if (author.is_string())
                {
                    authors.push_back(author.get<std::string>());
                }
            }
        }

        MCFanCampaign::MCCampaign campaign{.Expansion = *slot == MCFanCampaign::ExpansionSlot,
                                           .Name = *name,
                                           .Credit =
                                               StringIn(entry, CreditMember).value_or(MCFanCampaign::CreditOf(authors)),
                                           .Short = StringIn(entry, ShortMember).value_or(*name),
                                           .Missions = static_cast<size_t>(CountIn(entry, MissionsMember).value_or(0)),
                                           .Summary = StringIn(entry, SummaryMember).value_or(std::string())};
        campaign.PageCredit = StringIn(entry, CreditPageMember).value_or(campaign.Credit);
        return campaign;
    }

    /// <summary>
    /// The package <paramref name="id"/> in folder <paramref name="folder"/> as its <c>campaign.json</c> describes it,
    /// once it's checked to name it; else why not.
    /// </summary>
    std::expected<MCFanCampaign::MCPackage, std::string> ReadManifest(const std::filesystem::path& folder,
                                                                      std::string_view id)
    {
        const std::filesystem::path path = folder / MCFileSystem::FromUtf8(MCFanCampaign::Manifest);
        std::error_code error;
        const std::uintmax_t bytes = std::filesystem::file_size(path, error);

        if (error)
        {
            return std::unexpected(std::format("its {} can't be read ({})", MCFanCampaign::Manifest, error.message()));
        }

        if (bytes > MostManifestBytes)
        {
            return std::unexpected(
                std::format("its {} is {} bytes, more than a package's", MCFanCampaign::Manifest, bytes));
        }

        std::ifstream file(path, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

        if (file.bad())
        {
            return std::unexpected(std::format("its {} can't be read", MCFanCampaign::Manifest));
        }

        const nlohmann::json manifest = nlohmann::json::parse(text, nullptr, false);

        if (manifest.is_discarded() || !manifest.is_object())
        {
            return std::unexpected(std::format("its {} isn't a JSON object", MCFanCampaign::Manifest));
        }

        if (StringIn(manifest, IdMember) != id)
        {
            return std::unexpected(std::format("its {} doesn't name it", MCFanCampaign::Manifest));
        }

        const std::string name = StringIn(manifest, NameMember).value_or(std::string(id));
        MCFanCampaign::MCPackage package{.Id = std::string(id),
                                         .Name = name.empty() ? std::string(id) : name,
                                         .Folder = folder,
                                         .Bytes = CountIn(manifest, BytesMember).value_or(0)};
        // A package's record in the user folder (WriteRecord's) gives its title as the package's gave it.
        package.Title = StringIn(manifest, TitleMember)
                            .value_or(MCFanCampaign::TitleOf(package.Name, StringIn(manifest, VersionMember)));

        if (const auto campaigns = manifest.find(CampaignsMember); campaigns != manifest.end() && campaigns->is_array())
        {
            for (const nlohmann::json& entry : *campaigns)
            {
                std::optional<MCFanCampaign::MCCampaign> campaign = CampaignIn(entry);

                // One a slot: a second for a slot taken is left out.
                if (campaign.has_value() &&
                    std::ranges::none_of(package.Campaigns, [&](const MCFanCampaign::MCCampaign& listed)
                                         { return listed.Expansion == campaign->Expansion; }))
                {
                    package.Campaigns.push_back(std::move(*campaign));
                }
            }
        }

        std::ranges::stable_sort(package.Campaigns, {}, &MCFanCampaign::MCCampaign::Expansion);
        return package;
    }

    /// <summary>A <c>campaign.json</c> as read, with its file's size and time when it was (Installed's).</summary>
    struct MCKeptManifest
    {
        std::uintmax_t Size = 0;
        std::filesystem::file_time_type Written;
        std::expected<MCFanCampaign::MCPackage, std::string> Package;
    };

    std::map<std::filesystem::path, MCKeptManifest>& KeptManifests()
    {
        static std::map<std::filesystem::path, MCKeptManifest> kept;
        return kept;
    }

    /// <summary>The records of packages played, in the user folder, as read (Known's).</summary>
    std::map<std::filesystem::path, MCKeptManifest>& KeptRecords()
    {
        static std::map<std::filesystem::path, MCKeptManifest> kept;
        return kept;
    }

    /// <summary>
    /// The packages in <paramref name="folder"/> (a game folder's <c>Campaigns</c>, or a user folder's records), each a
    /// folder holding a <c>campaign.json</c> naming it and a campaign, by id; each read once, and again once it changes
    /// (its size or time), <paramref name="kept"/> keeping them.
    /// </summary>
    std::vector<MCFanCampaign::MCPackage> PackagesIn(const std::filesystem::path& folder,
                                                     std::map<std::filesystem::path, MCKeptManifest>& kept)
    {
        std::vector<MCFanCampaign::MCPackage> packages;
        std::map<std::filesystem::path, MCKeptManifest> seen;
        std::error_code error;

        for (std::filesystem::directory_iterator entries(folder, error), end; !error && entries != end;
             entries.increment(error))
        {
            const std::string id = MCFileSystem::ToUtf8(entries->path().filename());
            std::error_code entryError;

            if (!MCFanCampaign::IsId(id) || !entries->is_directory(entryError))
            {
                continue;
            }

            const std::filesystem::path manifest = entries->path() / MCFileSystem::FromUtf8(MCFanCampaign::Manifest);
            MCKeptManifest read;
            read.Size = std::filesystem::file_size(manifest, entryError);
            read.Written =
                entryError ? std::filesystem::file_time_type{} : std::filesystem::last_write_time(manifest, entryError);

            if (const auto was = kept.find(manifest);
                was != kept.end() && was->second.Size == read.Size && was->second.Written == read.Written)
            {
                read.Package = std::move(was->second.Package);
            }
            else
            {
                read.Package = ReadManifest(entries->path(), id);

                if (read.Package.has_value() && read.Package->Campaigns.empty())
                {
                    read.Package = std::unexpected(std::format("its {} names no campaign", MCFanCampaign::Manifest));
                }

                if (!read.Package)
                {
                    SDL_Log("Campaign: the package in %s is left out: %s",
                            MCFileSystem::ToUtf8(entries->path()).c_str(), read.Package.error().c_str());
                }
            }

            if (read.Package.has_value())
            {
                packages.push_back(*read.Package);
            }

            seen.emplace(manifest, std::move(read));
        }

        kept = std::move(seen);
        std::ranges::sort(packages, {}, &MCFanCampaign::MCPackage::Id);
        return packages;
    }

    /// <summary>A file's bytes; none, the log told, when it can't be read whole.</summary>
    std::optional<std::vector<uint8_t>> ReadWhole(const std::filesystem::path& path)
    {
        std::ifstream file(path, std::ios::binary);
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

        if (!file.is_open() || file.bad())
        {
            SDL_Log("Campaign: %s can't be read", MCFileSystem::ToUtf8(path).c_str());
            return std::nullopt;
        }

        return bytes;
    }

    /// <summary>
    /// What's kept of package <paramref name="played"/> in its writes folder as it's played (its record, a
    /// <c>campaign.json</c> of its id, names and campaigns), so its saves are named once the game folder no longer has it
    /// (MCFanCampaign::Known). Written only when it differs; the log told when it can't be.
    /// </summary>
    void WriteRecord(const MCFanCampaign::MCPlayed& played)
    {
        const std::expected<MCFanCampaign::MCPackage, std::string> package = ReadManifest(played.Package, played.Id);

        if (!package)
        {
            SDL_Log("Campaign: %s's record isn't kept: %s", played.Id.c_str(), package.error().c_str());
            return;
        }

        nlohmann::json campaigns = nlohmann::json::array();

        for (const MCFanCampaign::MCCampaign& campaign : package->Campaigns)
        {
            campaigns.push_back(
                {{std::string(SlotMember),
                  std::string(campaign.Expansion ? MCFanCampaign::ExpansionSlot : MCFanCampaign::OriginalSlot)},
                 {std::string(NameMember), campaign.Name},
                 {std::string(ShortMember), campaign.Short},
                 {std::string(CreditMember), campaign.Credit},
                 {std::string(CreditPageMember), campaign.PageCredit},
                 {std::string(MissionsMember), campaign.Missions}});
        }

        const std::string text = nlohmann::json{
            {std::string(IdMember), package->Id},
            {std::string(NameMember), package->Name},
            {std::string(TitleMember), package->Title},
            {std::string(CampaignsMember),
             std::move(campaigns)}}.dump(1);
        const std::filesystem::path path = played.Writes / MCFileSystem::FromUtf8(MCFanCampaign::Manifest);
        std::error_code error;

        if (std::filesystem::exists(path, error))
        {
            if (const std::optional<std::vector<uint8_t>> was = ReadWhole(path);
                was.has_value() &&
                std::ranges::equal(*was, text, {}, {}, [](char c) { return static_cast<uint8_t>(c); }))
            {
                return;
            }
        }

        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file << text;
        file.close();

        if (!file)
        {
            SDL_Log("Campaign: %s's record %s can't be written: its saves are named while it's installed",
                    played.Id.c_str(), MCFileSystem::ToUtf8(path).c_str());
        }
    }
}

bool MCFanCampaign::IsId(std::string_view id)
{
    return !id.empty() && id.size() <= MostIdCharacters && id.front() != '-' && std::ranges::all_of(id, IsIdCharacter);
}

auto MCFanCampaign::Find(const std::filesystem::path& gameFolder, const std::filesystem::path& userFolder,
                         std::string_view id) -> std::expected<MCPlayed, std::string>
{
    if (!IsId(id))
    {
        return std::unexpected(std::format("\"{}\" can't name a campaign", id));
    }

    const std::filesystem::path package = gameFolder / MCFileSystem::FromUtf8(Folder) / MCFileSystem::FromUtf8(id);
    std::error_code error;

    if (!std::filesystem::is_directory(package, error))
    {
        return std::unexpected(
            std::format("the game folder has no campaign {} ({})", id, MCFileSystem::ToUtf8(package)));
    }

    const auto manifest = ReadManifest(package, id);

    if (!manifest)
    {
        return std::unexpected(
            std::format("the campaign {} in {}: {}", id, MCFileSystem::ToUtf8(package), manifest.error()));
    }

    return MCPlayed{.Id = std::string(id),
                    .Name = manifest->Name,
                    .Title = manifest->Title,
                    .Package = package,
                    .Writes = userFolder / MCFileSystem::FromUtf8(Folder) / MCFileSystem::FromUtf8(id)};
}

auto MCFanCampaign::Choose(const std::filesystem::path& gameFolder, const std::filesystem::path& userFolder,
                           std::string_view id) -> std::optional<MCPlayed>
{
    auto found = Find(gameFolder, userFolder, id);

    if (!found)
    {
        SDL_Log("Campaign: %s; the game's own campaigns play", found.error().c_str());
        return std::nullopt;
    }

    return std::move(*found);
}

void MCFanCampaign::Play(std::optional<MCPlayed> played)
{
    std::error_code error;

    // Its saves' folder made now: a campaign whose saves can't be kept plays as the game's own, and says why.
    if (played.has_value() && (std::filesystem::create_directories(played->Writes, error), error))
    {
        SDL_Log("Campaign: %s (%s) can't keep its saves, as %s can't be made (%s); the game's own campaigns play",
                played->Name.c_str(), played->Id.c_str(), MCFileSystem::ToUtf8(played->Writes).c_str(),
                error.message().c_str());
        played.reset();
    }

    State().InPlay = played;

    if (!played.has_value())
    {
        MCFileSystem::SetCampaignRoots({}, {});
        return;
    }

    WriteRecord(*played);
    MCFileSystem::SetCampaignRoots(played->Package, played->Writes);
    SDL_Log("Campaign: %s (%s), from %s; its saves in %s", played->Name.c_str(), played->Id.c_str(),
            MCFileSystem::ToUtf8(played->Package).c_str(), MCFileSystem::ToUtf8(played->Writes).c_str());
}

auto MCFanCampaign::InPlay() -> const std::optional<MCPlayed>&
{
    return State().InPlay;
}

std::optional<std::string> MCFanCampaign::InPlayId()
{
    const std::optional<MCPlayed>& played = State().InPlay;
    return played.has_value() ? std::optional(played->Id) : std::nullopt;
}

bool MCFanCampaign::Change(const std::optional<std::string>& id)
{
    if (InPlayId() == id)
    {
        return true;
    }

    std::optional<MCPlayed> played;

    if (id.has_value())
    {
        if (UpdaterChanging(*id))
        {
            SDL_Log("Campaign: the data stays as it is: the updater is changing %s's files", id->c_str());
            return false;
        }

        auto found = Find(MCFileSystem::GameRoot(), MCFileSystem::UserRoot(), *id);

        if (!found)
        {
            SDL_Log("Campaign: the data stays as it is: %s", found.error().c_str());
            return false;
        }

        played = std::move(*found);
    }

    const auto start = std::chrono::steady_clock::now();

    // Nothing reads the game's files while they change: the readers off the game's thread stopped or waited for.
    MCRmlArt::SettleReaders();
    MCSaves::Game().Settle();
    MCSoloMissions::Game().Settle();
    MCFilesAhead::Forget();
    MCMatchMapCatalogue::Game().Finish();
    MCMusicAhead::LetGo();
    MCVideoMenu::Unprepare();

    // The archives let go of with what was kept from them, as the game session's end lets go of them.
    MCGameContext& context = MCGameContext::Current();
    context.FastFiles().Clear();
    MCReleaseData::Close();
    context.DescriptionTexts().reset();
    ClearLogArt();

    Play(std::move(played));
    OpenGameFastFiles();

    // HD art's packs found again for the new data now (the campaign's own HD and its unmade list), as its next frame
    // would: what this change's later pieces read ahead for the briefing is read from the right ones.
    MCHdArt::SetPackFolder(MCHdArt::PackFolder());

    // What's kept across missions read again at its next use, and the menus' game pictures as they're next read ahead.
    MCReleaseData::Changed();
    MCRmlArt::GameDataChanged();

    const bool changed = InPlayId() == id;
    SDL_Log("Campaign: the game's data changed to %s in %.1f ms",
            InPlay().has_value() ? InPlay()->Name.c_str() : "the game's own",
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    return changed;
}

MCScreenChange::MCPiece MCFanCampaign::ChangePiece(std::optional<std::string> id,
                                                   std::vector<MCScreenChange::MCPiece> then,
                                                   std::function<void()> refused)
{
    return {.Part = ChangePart,
            .Run = [id = std::move(id), then = std::move(then), refused = std::move(refused)]
            {
                if (Change(id))
                {
                    MCScreenChange::RunNext(then);
                    return;
                }

                SDL_Log("Campaign: the change to %s refused; its load or start left undone",
                        id.has_value() ? id->c_str() : "the game's own data");
                refused();
            }};
}

void MCFanCampaign::Shown()
{
    MCRmlArt::ReleaseChangedArt();
}

auto MCFanCampaign::Held() -> const std::optional<std::string>&
{
    return State().Held;
}

void MCFanCampaign::Hold()
{
    State().Held = InPlayId();
}

auto MCFanCampaign::Installed(const std::filesystem::path& gameFolder) -> std::vector<MCPackage>
{
    // No game folder (a test's files in memory): none, rather than a Campaigns folder where the game runs.
    return gameFolder.empty() ? std::vector<MCPackage>{}
                              : PackagesIn(gameFolder / MCFileSystem::FromUtf8(Folder), KeptManifests());
}

auto MCFanCampaign::Known(const std::filesystem::path& gameFolder, const std::filesystem::path& userFolder)
    -> std::vector<MCPackage>
{
    std::vector<MCPackage> packages = Installed(gameFolder);

    if (userFolder.empty())
    {
        return packages;
    }

    for (MCPackage& removed : PackagesIn(userFolder / MCFileSystem::FromUtf8(Folder), KeptRecords()))
    {
        if (std::ranges::none_of(packages, [&](const MCPackage& installed) { return installed.Id == removed.Id; }))
        {
            removed.Removed = true;
            packages.push_back(std::move(removed));
        }
    }

    return packages;
}

auto MCFanCampaign::MCPackage::CampaignIn(bool expansion) const -> const MCCampaign*
{
    const auto found =
        std::ranges::find_if(Campaigns, [&](const MCCampaign& campaign) { return campaign.Expansion == expansion; });
    return found != Campaigns.end() ? &*found : nullptr;
}

std::string MCFanCampaign::TitleOf(const std::string& name, const std::optional<std::string>& version)
{
    if (version.has_value() && !version->empty() && name.size() > version->size() + 1 && name.ends_with(*version) &&
        name[name.size() - version->size() - 1] == ' ')
    {
        return name.substr(0, name.size() - version->size() - 1);
    }

    return name;
}

std::string MCFanCampaign::CreditOf(const std::vector<std::string>& authors)
{
    std::vector<std::string> names;

    for (const std::string& author : authors)
    {
        // Its note in brackets left off: "RizZen (its designer, as its campaign file names him)".
        std::string name = author.substr(0, author.find(" ("));

        while (!name.empty() && name.back() == ' ')
        {
            name.pop_back();
        }

        if (!name.empty())
        {
            names.push_back(std::move(name));
        }
    }

    std::string credit;

    for (size_t index = 0; index < names.size(); index++)
    {
        credit += index == 0 ? std::string_view() : index + 1 == names.size() ? ListAnd : ListComma;
        credit += names[index];
    }

    return credit;
}

// ---- MCFanCampaign::MCReader ----

struct MCFanCampaign::MCReader::MCParts
{
    /// <summary>One read at a time: the archives are opened at the first, and read through one set.</summary>
    std::mutex Lock;
    MCDiskFileSource Files;
    /// <summary>Its archives, once opened.</summary>
    std::unique_ptr<MCFastFileSet> Archives;

    /// <summary>The archives opened, if they aren't (Lock held).</summary>
    void OpenArchives()
    {
        if (Archives != nullptr)
        {
            return;
        }

        Archives = std::make_unique<MCFastFileSet>();

        for (const std::string& name : Files.FindFiles(ArchivePattern))
        {
            // Left out, as the game's own opening leaves one out (OpenGameFastFiles): the rest of the set reads.
            if (const auto opened = Archives->OpenAt(Files.Resolve(name)); !opened)
            {
                SDL_Log("Campaign: the archive %s left out of a campaign read: %s", name.c_str(),
                        opened.error().c_str());
            }
        }
    }
};

MCFanCampaign::MCReader::MCReader(std::optional<std::string> id)
    : _Id(std::move(id)), _Parts(std::make_unique<MCParts>())
{
    MCDiskFileSource& files = _Parts->Files;
    files.SetGameRoot(MCFileSystem::GameRoot());
    files.SetUserRoot(MCFileSystem::UserRoot());
    files.SetLauncherRoot(MCFileSystem::LauncherRoot());

    if (_Id.has_value())
    {
        const std::filesystem::path folder = MCFileSystem::FromUtf8(Folder) / MCFileSystem::FromUtf8(*_Id);
        files.SetCampaignRoots(MCFileSystem::GameRoot() / folder, MCFileSystem::UserRoot() / folder);
    }
}

MCFanCampaign::MCReader::~MCReader() = default;

std::vector<MCFoundFile> MCFanCampaign::MCReader::FindFileSources(std::string_view gamePattern)
{
    const std::scoped_lock lock(_Parts->Lock);
    return _Parts->Files.FindFileSources(gamePattern);
}

std::filesystem::path MCFanCampaign::MCReader::Resolve(std::string_view gamePath)
{
    const std::scoped_lock lock(_Parts->Lock);
    return _Parts->Files.Resolve(gamePath);
}

bool MCFanCampaign::MCReader::RemoveSave(std::string_view gamePath)
{
    const std::scoped_lock lock(_Parts->Lock);
    return _Parts->Files.RemoveSave(gamePath);
}

std::optional<std::vector<uint8_t>> MCFanCampaign::MCReader::Read(std::string_view gamePath)
{
    // A file the game made for itself (MCFileSystem::PutImage) before the folders', as MCFile::Open reads it.
    if (std::optional<std::vector<uint8_t>> put = MCFileSystem::PutImageAt(gamePath); put.has_value())
    {
        return put;
    }

    const std::scoped_lock lock(_Parts->Lock);
    const std::filesystem::path path = _Parts->Files.Resolve(gamePath);
    std::error_code error;

    // A loose file before the archives', as the game's files read (MCFile::Open).
    if (std::filesystem::is_regular_file(path, error))
    {
        return ReadWhole(path);
    }

    _Parts->OpenArchives();
    return _Parts->Archives->Read(gamePath);
}

void MCFanCampaign::MCReader::OpenArchives()
{
    const std::scoped_lock lock(_Parts->Lock);
    _Parts->OpenArchives();
}
