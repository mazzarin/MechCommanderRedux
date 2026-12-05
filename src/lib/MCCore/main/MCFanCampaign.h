#pragma once

#include "gui/MCScreenChange.h"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/// <summary>
/// Port-only (Redux HD's fan campaigns, SPEC-campaigns.md): a fan campaign's package played in place of the game's own
/// data. A package is the files a fan release changed (its campaign and start files, missions, archives, art) and its
/// <c>campaign.json</c>, in the game folder's <c>Campaigns\&lt;id&gt;\</c> (tools/campaigns/import_campaign.py in the
/// workspace makes it). Played, it lies over the game's data as its authors copied their files over their game folder
/// (MCFileSystem::SetCampaignRoots), and the game's writes for it (its saves, the temp files) go in the user folder's
/// <c>Campaigns\&lt;id&gt;\</c>. The game starts in its own data (the command line's <c>--campaign &lt;id&gt;</c> starts it
/// in a campaign instead: the tests'), and CAMPAIGNS, LOAD GAME and CONTINUE change it in place (<see cref="Change"/>).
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
        /// <summary>Its name as the menus give it, its version left off ("Darkest Hours").</summary>
        std::string Title;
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
    /// for none. Before the game opens its data (SystemInit); after, <see cref="Change"/> changes it.
    /// </summary>
    void Play(std::optional<MCPlayed> played);

    /// <summary>The package whose data the game plays now (<see cref="Play"/>'s); none: the game's own.</summary>
    const std::optional<MCPlayed>& InPlay();

    /// <summary>The id of the package in play (<see cref="InPlay"/>); none: the game's own.</summary>
    std::optional<std::string> InPlayId();

    /// <summary>
    /// Port-only (SPEC-campaigns.md, "One at a time, changed in place"): the game's data changed to package
    /// <paramref name="id"/>'s laid over the game's own (none: the game's own), with no restart. What reads the game's
    /// files off the game's thread is stopped or waited for (the files and music read ahead, the match maps' look, the
    /// saves' look, the menus' readers, the operation's video opened ahead); the archives are let go of with what was kept
    /// from them (the descriptions, the data hashes, logistics' pictures), the package laid over the data and the
    /// archives opened again; what's kept across missions is read again at its next use (MCReleaseData::Changed: the
    /// component list, logistics' tables), and the menus' game pictures as they're next read ahead (MCRmlArt::
    /// GameDataChanged: the screen fading out keeps drawing its own until <see cref="Shown"/>). Nothing when it plays
    /// already. The game's thread's, between screens: a change of screen's first piece (<see cref="ChangePiece"/>), or a
    /// swap in place over the painting (MULTIPLAYER's, SOLO MISSIONS').
    /// </summary>
    /// <returns>Whether the data is <paramref name="id"/>'s now: false for a package the game folder hasn't (removed),
    /// the log saying why, the data as it was.</returns>
    bool Change(const std::optional<std::string>& id);

    /// <summary>The change to <paramref name="id"/>'s data (<see cref="Change"/>) as a change of screen's first piece.</summary>
    MCScreenChange::MCPiece ChangePiece(std::optional<std::string> id);

    /// <summary>
    /// A change's screen dark (its show's first step), or a swap in place done: the game's pictures the screen fading out
    /// drew let go of, so their next draws take the new data's (MCRmlArt::ReleaseChangedArt).
    /// </summary>
    void Shown();

    /// <summary>
    /// The package whose campaign the game holds: the one in play when a campaign last started or a save last loaded
    /// (<see cref="Hold"/>), kept while MULTIPLAYER and SOLO MISSIONS play the game's own data and changed back to as the
    /// main menu comes back; none: the game's own.
    /// </summary>
    const std::optional<std::string>& Held();

    /// <summary>A campaign started or a save loaded: the package in play is the one held (<see cref="Held"/>).</summary>
    void Hold();

    /// <summary>A campaign a package holds, as its <c>campaign.json</c> gives it.</summary>
    struct MCCampaign
    {
        /// <summary>Its slot: Desperate Measures' (<c>xmechcmdr1</c>, <c>xstart0</c>), else MechCommander's.</summary>
        bool Expansion = false;
        std::string Name;
        /// <summary>
        /// Its credit: its CAMPAIGNS row's ("Akula, remade by RizZen and magicX") and its page's (the row's unless
        /// longer: "RizZen and NimoStar, with Andrew Kato").
        /// </summary>
        std::string Credit;
        std::string PageCredit;
        /// <summary>Its missions; 0 when it doesn't say.</summary>
        size_t Missions = 0;
    };

    /// <summary>A package in the game folder: its id, its names, its folder, its size and its campaigns.</summary>
    struct MCPackage
    {
        std::string Id;
        /// <summary>Its name ("Darkest Hours 4.2"), and as the menus give it, its version left off ("Darkest Hours").</summary>
        std::string Name;
        std::string Title;
        std::filesystem::path Folder;
        /// <summary>Its files' bytes, as its <c>campaign.json</c> counts them.</summary>
        uint64_t Bytes = 0;
        /// <summary>Its campaigns, MechCommander's slot first.</summary>
        std::vector<MCCampaign> Campaigns;
    };

    /// <summary>
    /// The packages in <paramref name="gameFolder"/>'s <c>Campaigns</c> folder, by id: each a folder holding a
    /// <c>campaign.json</c> that names it and a campaign; one that doesn't is left out, the log saying why. Each
    /// <c>campaign.json</c> read once, and again once it changes (its size or time). The game's thread's.
    /// </summary>
    std::vector<MCPackage> Installed(const std::filesystem::path& gameFolder);

    /// <summary>
    /// The credit a campaign's <c>campaign.json</c> gives for one without its own: its authors, each without the note in
    /// brackets after it, joined ("magicX, Salgoth and WolfCross").
    /// </summary>
    std::string CreditOf(const std::vector<std::string>& authors);
}
