#include "stdafx.h"
#include "main/MCFanCampaign.h"
#include "lib/MCFastFileSet.h"
#include "lib/MCFilesAhead.h"
#include "lib/MCReleaseData.h"
#include "logistics/MCLogPort.h"
#include "logistics/MCMatchMaps.h"
#include "logistics/MCOperationVideo.h"
#include "logistics/MCSaves.h"
#include "main/MCGameContext.h"
#include "main/MCSystemConfig.h"
#include "platform/MCFileSystem.h"
#include "platform/MCUtf8Path.h"
#include "sound/MCMusicAhead.h"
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

    /// <summary>The slots a campaign fills, as <c>campaign.json</c> names them.</summary>
    constexpr std::string_view OriginalSlot = "original";
    constexpr std::string_view ExpansionSlot = "expansion";

    /// <summary>How a list of authors is joined: "magicX, Salgoth and WolfCross".</summary>
    constexpr std::string_view ListComma = ", ";
    constexpr std::string_view ListAnd = " and ";

    /// <summary>The change of screen's piece the change of data is (the frame log's part).</summary>
    constexpr std::string_view ChangePart = "campaign.data";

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

    /// <summary>The package's name as the menus give it: its version left off its end ("Darkest Hours 4.2": "Darkest Hours").</summary>
    std::string TitleOf(const std::string& name, const std::optional<std::string>& version)
    {
        if (version.has_value() && !version->empty() && name.size() > version->size() + 1 && name.ends_with(*version) &&
            name[name.size() - version->size() - 1] == ' ')
        {
            return name.substr(0, name.size() - version->size() - 1);
        }

        return name;
    }

    /// <summary>A campaign of a package's <c>campaign.json</c>; none when it isn't one (no slot or name).</summary>
    std::optional<MCFanCampaign::MCCampaign> CampaignIn(const nlohmann::json& entry)
    {
        if (!entry.is_object())
        {
            return std::nullopt;
        }

        const std::optional<std::string> slot = StringIn(entry, "slot");
        const std::optional<std::string> name = StringIn(entry, "name");

        if (!slot.has_value() || (*slot != OriginalSlot && *slot != ExpansionSlot) || !name.has_value() ||
            name->empty())
        {
            return std::nullopt;
        }

        std::vector<std::string> authors;

        if (const auto listed = entry.find("authors"); listed != entry.end() && listed->is_array())
        {
            for (const nlohmann::json& author : *listed)
            {
                if (author.is_string())
                {
                    authors.push_back(author.get<std::string>());
                }
            }
        }

        MCFanCampaign::MCCampaign campaign{.Expansion = *slot == ExpansionSlot,
                                           .Name = *name,
                                           .Credit =
                                               StringIn(entry, "credit").value_or(MCFanCampaign::CreditOf(authors)),
                                           .Missions = static_cast<size_t>(CountIn(entry, "missions").value_or(0))};
        campaign.PageCredit = StringIn(entry, "credit_page").value_or(campaign.Credit);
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

        if (StringIn(manifest, "id") != id)
        {
            return std::unexpected(std::format("its {} doesn't name it", MCFanCampaign::Manifest));
        }

        const std::string name = StringIn(manifest, "name").value_or(std::string(id));
        MCFanCampaign::MCPackage package{.Id = std::string(id),
                                         .Name = name.empty() ? std::string(id) : name,
                                         .Folder = folder,
                                         .Bytes = CountIn(manifest, "bytes").value_or(0)};
        package.Title = TitleOf(package.Name, StringIn(manifest, "version"));

        if (const auto campaigns = manifest.find("campaigns"); campaigns != manifest.end() && campaigns->is_array())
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

    // What's kept across missions read again at its next use, and the menus' game pictures as they're next read ahead.
    MCReleaseData::Changed();
    MCRmlArt::GameDataChanged();

    const bool changed = InPlayId() == id;
    SDL_Log("Campaign: the game's data changed to %s in %.1f ms",
            InPlay().has_value() ? InPlay()->Name.c_str() : "the game's own",
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    return changed;
}

MCScreenChange::MCPiece MCFanCampaign::ChangePiece(std::optional<std::string> id)
{
    return {.Part = ChangePart, .Run = [id = std::move(id)] { Change(id); }};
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
    std::vector<MCPackage> packages;
    std::map<std::filesystem::path, MCKeptManifest>& kept = KeptManifests();
    std::map<std::filesystem::path, MCKeptManifest> seen;
    const std::filesystem::path folder = gameFolder / MCFileSystem::FromUtf8(Folder);
    std::error_code error;

    for (std::filesystem::directory_iterator entries(folder, error), end; !error && entries != end;
         entries.increment(error))
    {
        const std::string id = MCFileSystem::ToUtf8(entries->path().filename());
        std::error_code entryError;

        if (!IsId(id) || !entries->is_directory(entryError))
        {
            continue;
        }

        const std::filesystem::path manifest = entries->path() / MCFileSystem::FromUtf8(Manifest);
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
                read.Package = std::unexpected(std::format("its {} names no campaign", Manifest));
            }

            if (!read.Package)
            {
                SDL_Log("Campaign: the package in %s is left out: %s", MCFileSystem::ToUtf8(entries->path()).c_str(),
                        read.Package.error().c_str());
            }
        }

        if (read.Package.has_value())
        {
            packages.push_back(*read.Package);
        }

        seen.emplace(manifest, std::move(read));
    }

    kept = std::move(seen);
    std::ranges::sort(packages, {}, &MCPackage::Id);
    return packages;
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
