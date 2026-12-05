#pragma once

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

/// <summary>
/// Port-only (Redux HD's fan campaigns, SPEC-campaigns.md): a fan campaign's package played in place of the game's own
/// data. A package is the files a fan release changed (its campaign and start files, missions, archives, art) and its
/// <c>campaign.json</c>, in the game folder's <c>Campaigns\&lt;id&gt;\</c> (tools/campaigns/import_campaign.py in the
/// workspace makes it). Played, it lies over the game's data as its authors copied their files over their game folder
/// (MCFileSystem::SetCampaignRoots), and the game's writes for it (its saves, the temp files) go in the user folder's
/// <c>Campaigns\&lt;id&gt;\</c>. The game starts in its own data; the command line's <c>--campaign &lt;id&gt;</c>
/// starts it in a campaign instead (the tests'; CAMPAIGNS will change campaigns in place).
/// </summary>
namespace MCFanCampaign
{
    /// <summary>The folder a package is in, in the game folder, and its writes, in the user folder.</summary>
    inline constexpr std::string_view Folder = "Campaigns";

    /// <summary>A package's description: its id, version, name, its campaigns and their authors.</summary>
    inline constexpr std::string_view Manifest = "campaign.json";

    /// <summary>The command line's word naming the campaign a start plays.</summary>
    inline constexpr std::string_view Option = "--campaign";

    /// <summary>
    /// Whether <paramref name="id"/> can name a package: 1 to 32 of the ASCII letters a-z, digits and '-', not starting
    /// with '-'. It names folders, so nothing else is taken.
    /// </summary>
    bool IsId(std::string_view id);

    /// <summary>A package played: its id and name, its folder and the folder its writes go to.</summary>
    struct MCPlayed
    {
        std::string Id;
        /// <summary>The package's name, as its <c>campaign.json</c> gives it ("Darkest Hours 4.2").</summary>
        std::string Name;
        std::filesystem::path Package;
        std::filesystem::path Writes;
    };

    /// <summary>
    /// The package <paramref name="id"/> in <paramref name="gameFolder"/>, its writes in <paramref name="userFolder"/>:
    /// its folder there, holding a <c>campaign.json</c> that names it. Else why it can't play.
    /// </summary>
    std::expected<MCPlayed, std::string> Find(const std::filesystem::path& gameFolder,
                                              const std::filesystem::path& userFolder, std::string_view id);

    /// <summary>
    /// The package <paramref name="id"/> (the command line's) a start plays, as <see cref="Find"/> finds it. None, and
    /// why logged, when the game folder doesn't have it (removed) or no package can have that name: the game's own data
    /// plays.
    /// </summary>
    std::optional<MCPlayed> Choose(const std::filesystem::path& gameFolder, const std::filesystem::path& userFolder,
                                   std::string_view id);

    /// <summary>
    /// Plays <paramref name="played"/>, laid over the game's data (MCFileSystem::SetCampaignRoots), or the game's own data
    /// for none. Before the game opens its data (SystemInit).
    /// </summary>
    void Play(std::optional<MCPlayed> played);
}
