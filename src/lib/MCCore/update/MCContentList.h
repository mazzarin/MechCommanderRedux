#pragma once

// Standard headers and lib/MCSha256.h only: update/MCUpdateLock.h, built without the precompiled header on Windows,
// takes the update folder's name from here.
#include "lib/MCSha256.h"

#include <array>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

/// <summary>
/// Port-only: a release's content list (SPEC-install-and-updates.md's The content list), named on the host by its
/// SHA-256, which the signed <c>release.json</c> gives (update/MCReleaseFile.h). It covers only the managed folder,
/// the game data (which holds HD as <c>HD/</c>), never the program: every file of the release, each with its path,
/// set, size, SHA-256 and the zip holding its current bytes; and, for a file a release changed in part, its patches,
/// each from one earlier release's copy. (The release script keeps each file's earlier hashes in the list, as
/// "earlier", for its own patches; the game doesn't read them.)
///
/// Paths are relative to the game folder, '/' apart, as the release has them. The rules the release script follows
/// are checked again here (<see cref="PathProblem"/>), so a list can't name anything outside the folder, anything
/// Windows can't hold, or two files whose names differ only in case.
/// </summary>
namespace MCContentList
{
    /// <summary>
    /// The format this game reads, and every one before it; a list of a higher one needs a newer program. Format 2 is
    /// a list with the 2x set (<see cref="MCList::Variants"/>), from release 9 on: a game before it, which can't plan
    /// that set, takes the program alone, and the new program gets the art (SPEC-install-and-updates.md's Formats only
    /// grow).
    /// </summary>
    constexpr uint64_t KnownFormat = 2;

    /// <summary>
    /// The sets, as the list names them: the original's data, the HD pack, and the HD pack's 2x art, which goes only
    /// with the HD set (<see cref="MCList::Variants"/>: the HD set with its 2x files in place).
    /// </summary>
    constexpr std::string_view GameSet = "game";
    constexpr std::string_view HdSet = "hd";
    constexpr std::string_view Hd2xSet = "hd2x";

    /// <summary>The HD pack's folder in the game folder, and a fan campaign's HD in its package's.</summary>
    constexpr std::string_view HdFolder = "HD";

    /// <summary>
    /// Port-only (Redux HD's fan campaigns, SPEC-campaigns.md's A package): a package's sets. <c>campaign:&lt;id&gt;</c>
    /// is its files, all in <c>Campaigns/&lt;id&gt;/</c> (main/MCFanCampaign.h's folder), and
    /// <c>campaign:&lt;id&gt;:hd</c> its HD, all in <c>Campaigns/&lt;id&gt;/HD/</c>, which goes only with the HD set; the
    /// id is MCFanCampaign::IsId's. No other set's file is in <c>Campaigns/</c>. A game before these sets plans none of
    /// them: it fetches only its own sets' files and removes only those it recorded, so the list's format stays.
    /// </summary>
    constexpr std::string_view CampaignSetPrefix = "campaign:";
    constexpr std::string_view CampaignHdSuffix = ":hd";

    /// <summary>The set of the package <paramref name="id"/>'s files.</summary>
    std::string CampaignSet(std::string_view id);

    /// <summary>The set of the package <paramref name="id"/>'s HD.</summary>
    std::string CampaignHdSet(std::string_view id);

    /// <summary>The package <paramref name="set"/> is a set of (its files' or its HD's); none for any other set.</summary>
    std::optional<std::string_view> CampaignOf(std::string_view set);

    /// <summary>Whether <paramref name="set"/> is a package's HD (<see cref="CampaignHdSet"/>).</summary>
    bool IsCampaignHdSet(std::string_view set);

    /// <summary>
    /// The fan campaigns' shared HD: art keyed by its pixels (pictures, maps, portraits), which two packages can never
    /// draw differently, made and downloaded once, all in <c>Campaigns/HD/</c>. The copy has it with the HD set while a
    /// package it has needs it (<see cref="MCPackage::SharedHd"/>); a list may not hold it yet, which a copy takes as
    /// nothing to get.
    /// </summary>
    constexpr std::string_view CampaignsHdSet = "campaigns:hd";

    /// <summary>
    /// Whether <paramref name="id"/> can be a package's: one main/MCFanCampaign.h's IsId takes, but the shared HD's
    /// folder's name in any case (<c>Campaigns/hd/</c> is <c>Campaigns/HD/</c> where names ignore case).
    /// </summary>
    bool IsPackageId(std::string_view id);

    /// <summary>One campaign of a package (a slot it fills), as its <c>campaign.json</c> describes it.</summary>
    struct MCCampaignFacts
    {
        /// <summary>The slot it fills: "original" (MechCommander's) or "expansion" (Desperate Measures').</summary>
        std::string Slot;
        std::string Name;
        std::vector<std::string> Authors;
        uint64_t Missions = 0;
        /// <summary>What a merge holds ("X-Ray User Campaign (24)"); empty for a campaign of its own.</summary>
        std::vector<std::string> Includes;
        /// <summary>
        /// Its credit as CAMPAIGNS' row shows it ("RizZen and NimoStar"), and as its page does (empty: the row's); both
        /// empty when its <c>campaign.json</c> gives none.
        /// </summary>
        std::string Credit;
        std::string CreditPage;

        bool operator==(const MCCampaignFacts&) const = default;
    };

    /// <summary>
    /// A fan campaign's package as the list names it, with its <c>campaign.json</c>'s facts, so CAMPAIGNS can show one
    /// not got (main/MCUpdater.h's MCCampaignPackage).
    /// </summary>
    struct MCPackage
    {
        std::string Id;
        std::string Version;
        std::string Name;
        std::vector<MCCampaignFacts> Campaigns;
        /// <summary>Whether it needs the shared HD (<see cref="CampaignsHdSet"/>) where the copy has HD.</summary>
        bool SharedHd = false;
        /// <summary>
        /// Whether every copy has it (a definitive download, you, 5 Dec): a new install and an update bring it unless the
        /// player took it out (MCContentUpdater::MCChoice::Removed); otherwise an add-on, which only GET brings.
        /// </summary>
        bool Definitive = false;
        /// <summary>
        /// Port-only (SOLO MISSIONS' page of a package not got): the solo missions it brings, as its <c>campaign.json</c>
        /// counts them; none when the list doesn't say.
        /// </summary>
        std::optional<uint64_t> Solos;

        bool operator==(const MCPackage&) const = default;
    };

    /// <summary>
    /// The folders in the game folder updates keep for themselves, never content. Every path in the update folder is
    /// made from its name (<see cref="InUpdateFolder"/>).
    /// </summary>
    constexpr std::string_view UpdateFolder = "Redux update";
    constexpr std::string_view BackupFolder = "Redux backup";

    /// <summary>A name given as a template argument (<see cref="InUpdateFolder"/>'s), ended by a zero.</summary>
    template <size_t Size> struct MCName
    {
        std::array<char, Size> Chars{};

        // Not explicit: a string literal becomes one as a template argument.
        constexpr MCName(const char (&name)[Size])
        {
            for (size_t i = 0; i < Size; ++i)
            {
                Chars[i] = name[i];
            }
        }
    };

    /// <summary>The characters of <see cref="UpdateFolder"/>, '/' and <c>Name</c>, ended by a zero.</summary>
    template <MCName Name> constexpr auto InUpdateFolderChars()
    {
        std::array<char, UpdateFolder.size() + 1 + Name.Chars.size()> chars{};
        size_t at = 0;

        for (const char c : UpdateFolder)
        {
            chars[at++] = c;
        }

        chars[at++] = '/';

        for (const char c : Name.Chars)
        {
            chars[at++] = c;
        }

        return chars;
    }

    /// <summary>The characters <see cref="InUpdateFolder"/> names, made once.</summary>
    template <MCName Name> struct MCInUpdateFolder
    {
        static constexpr auto Chars = InUpdateFolderChars<Name>();
    };

    /// <summary>
    /// The path of <c>Name</c> in the update folder, relative to the game folder ("Redux update/installed.json"):
    /// <c>InUpdateFolder&lt;"installed.json"&gt;</c>.
    /// </summary>
    template <MCName Name>
    constexpr std::string_view InUpdateFolder{MCInUpdateFolder<Name>::Chars.data(),
                                              MCInUpdateFolder<Name>::Chars.size() - 1};

    /// <summary>A zip the content comes in: stored (not compressed), never changed once uploaded.</summary>
    struct MCZip
    {
        /// <summary>Its path on the host, under the release's folder.</summary>
        std::string Name;
        uint64_t Size = 0;
        MCSha256::MCDigest Sha256{};
    };

    /// <summary>A patch that turns one earlier release's copy of a file into this one (lib/MCFilePatch.h).</summary>
    struct MCPatch
    {
        /// <summary>The copy it applies to.</summary>
        MCSha256::MCDigest From{};
        /// <summary>Its path on the host, size and hash.</summary>
        std::string Name;
        uint64_t Size = 0;
        MCSha256::MCDigest Sha256{};
    };

    /// <summary>A file of the release.</summary>
    struct MCFile
    {
        /// <summary>Its path in the game folder ("data/missions/m01.fit", "HD/terrain.hda").</summary>
        std::string Path;
        /// <summary>Its set (<see cref="GameSet"/>, <see cref="HdSet"/>).</summary>
        std::string Set;
        uint64_t Size = 0;
        MCSha256::MCDigest Sha256{};
        /// <summary>The zip holding it (<see cref="MCList::Zips"/>' name).</summary>
        std::string Zip;
        std::vector<MCPatch> Patches;
    };

    /// <summary>The list.</summary>
    struct MCList
    {
        uint64_t Format = 0;
        /// <summary>The content release it describes.</summary>
        uint64_t Release = 0;
        /// <summary>The lowest program build the content needs.</summary>
        uint64_t LowestProgram = 0;
        std::vector<MCZip> Zips;
        std::vector<MCFile> Files;
        /// <summary>
        /// Other sets' copies of the files (the 2x set's, <see cref="Hd2xSet"/>): a copy with a variant's set takes it in
        /// place of the file at its path, so a file with no variant (HD's sound and movies) is the same in both and comes
        /// once. A variant at a path no file has is its set's alone. Each variant's set is one the files don't have.
        /// <c>variants</c>: a list with them is format 2 (<see cref="KnownFormat"/>); one of format 1 is read the same.
        /// </summary>
        std::vector<MCFile> Variants;
        /// <summary>
        /// Port-only (Redux HD): the fan campaigns' packages the release holds (<c>packages</c>, which a game before them
        /// reads past), each id once; their files are in their sets (<see cref="CampaignSet"/>).
        /// </summary>
        std::vector<MCPackage> Packages;
    };

    /// <summary>
    /// <paramref name="list"/>'s files a copy with <paramref name="sets"/> holds: each file of those sets, or its
    /// variant of one of them in its place, then the variants of their own paths; in the list's order.
    /// </summary>
    std::vector<MCFile> ForSets(const MCList& list, const std::set<std::string, std::less<>>& sets);

    /// <summary>
    /// Each set's bytes: the files' by their sets; a variant set's, those of the sets it varies with its variants in
    /// place (the HD set with its 2x art), what HD OPTIONS shows for it.
    /// </summary>
    std::map<std::string, uint64_t, std::less<>> SetBytes(const MCList& list);

    /// <summary>The list <paramref name="payload"/> holds, every rule checked.</summary>
    std::expected<MCList, std::string> Read(std::string_view payload);

    /// <summary>The list as the release script writes it (the tests make lists with it).</summary>
    std::string Write(const MCList& list);

    /// <summary>
    /// What's wrong with <paramref name="path"/> as a content path, or empty: absolute, '\', a part empty, "." or
    /// "..", one Windows can't hold (a reserved name such as CON, LPT1 or CONIN$, also with spaces or dots before its
    /// extension, a character such as ':' or '?', a control character, a trailing dot or space), a letter outside
    /// ASCII, '~' or '$' (which can make a name mean another file on Windows), or the folders updates keep or anything in
    /// them (<see cref="UpdateFolder"/>, <see cref="BackupFolder"/>).
    /// </summary>
    std::string PathProblem(std::string_view path);

    /// <summary><paramref name="path"/> with its ASCII letters upper-cased: two paths alike in it are the same file.</summary>
    std::string FoldedPath(std::string_view path);
}
