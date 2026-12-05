#include "stdafx.h"
#include "main/MCFanCampaign.h"
#include "platform/MCFileSystem.h"
#include "platform/MCUtf8Path.h"

#include <nlohmann/json.hpp>

namespace
{
    /// <summary>The longest id a package may have (it names folders).</summary>
    constexpr size_t MostIdCharacters = 32;

    /// <summary>
    /// The largest <c>campaign.json</c> read: a package's lists its campaigns and their authors in a few KB, so a larger
    /// file isn't one.
    /// </summary>
    constexpr std::uintmax_t MostManifestBytes = 1 << 20;

    /// <summary>Whether <paramref name="c"/> may be in an id: an ASCII lower-case letter, digit or '-'.</summary>
    bool IsIdCharacter(char c)
    {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
    }

    /// <summary>
    /// The package's name in its <c>campaign.json</c> at <paramref name="path"/>, once it's checked to name
    /// <paramref name="id"/>; else why not.
    /// </summary>
    std::expected<std::string, std::string> ManifestName(const std::filesystem::path& path, std::string_view id)
    {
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

        const auto named = manifest.find("id");

        if (named == manifest.end() || !named->is_string() || named->get<std::string>() != id)
        {
            return std::unexpected(std::format("its {} doesn't name it", MCFanCampaign::Manifest));
        }

        const auto name = manifest.find("name");
        return name != manifest.end() && name->is_string() && !name->get<std::string>().empty()
                   ? name->get<std::string>()
                   : std::string(id);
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

    const auto name = ManifestName(package / MCFileSystem::FromUtf8(Manifest), id);

    if (!name)
    {
        return std::unexpected(
            std::format("the campaign {} in {}: {}", id, MCFileSystem::ToUtf8(package), name.error()));
    }

    return MCPlayed{.Id = std::string(id),
                    .Name = *name,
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

    if (!played.has_value())
    {
        MCFileSystem::SetCampaignRoots({}, {});
        return;
    }

    MCFileSystem::SetCampaignRoots(played->Package, played->Writes);
    SDL_Log("Campaign: %s (%s), from %s; its saves in %s", played->Name.c_str(), played->Id.c_str(),
            MCFileSystem::ToUtf8(played->Package).c_str(), MCFileSystem::ToUtf8(played->Writes).c_str());
}
