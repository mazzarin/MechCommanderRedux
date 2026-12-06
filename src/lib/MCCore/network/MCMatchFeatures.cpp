// Plain C++, built without the precompiled header (MCCore.vcxproj, src/mac's MC_CORE_NO_PCH): the map editor builds it
// too (MCEditor.vcxproj), for the words and lines of what a map needs.

#include "network/MCMatchFeatures.h"

#include <algorithm>
#include <cctype>
#include <format>

namespace
{
    /// <summary>Whether <paramref name="a"/> and <paramref name="b"/> are the same word, whatever their capitals.</summary>
    bool SameWord(std::string_view a, std::string_view b)
    {
        return std::ranges::equal(a, b,
                                  [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
    }
}

MCMatchNeeds MCMatchNeedsOf(std::string_view words)
{
    constexpr std::string_view Between = " \t,";
    MCMatchNeeds needs;

    for (size_t at = words.find_first_not_of(Between); at != std::string_view::npos;
         at = words.find_first_not_of(Between, at))
    {
        const size_t end = std::min(words.find_first_of(Between, at), words.size());
        const std::string_view word = words.substr(at, end - at);
        at = end;
        const auto known = std::ranges::find_if(MCMatchFeatureNames, [word](const MCMatchFeatureName& feature)
                                                { return SameWord(feature.Word, word); });

        if (known != MCMatchFeatureNames.end())
        {
            needs.Features |= known->Bit;
        }
        else if (!std::ranges::contains(needs.Unknown, word))
        {
            needs.Unknown.emplace_back(word);
        }
    }

    return needs;
}

std::vector<std::string> MCFeatureRows(uint32_t features)
{
    std::vector<std::string> shown;

    // A co-op room's: CO-OP names the units' features it relies on, which a game with co-op has.
    if ((features & MCMatchFeature::Coop) != 0)
    {
        features &= ~MCMatchFeature::CoopRelies;
    }

    for (const MCMatchFeatureName& feature : MCMatchFeatureNames)
    {
        if ((features & feature.Bit) != 0 && !std::ranges::contains(shown, feature.Shown))
        {
            shown.emplace_back(feature.Shown);
        }
    }

    return shown;
}

std::string MCNamesJoined(std::span<const std::string> names)
{
    std::string joined = names.empty() ? std::string() : names.front();

    for (size_t i = 1; i < names.size(); i++)
    {
        joined += std::format("{}{}", i + 1 == names.size() ? " AND " : ", ", names[i]);
    }

    return joined;
}

std::string MCFeaturesShown(uint32_t features)
{
    return MCNamesJoined(MCFeatureRows(features));
}

bool MCIsFeatureRow(std::string_view row)
{
    return std::ranges::contains(MCMatchFeatureNames, row, &MCMatchFeatureName::Shown);
}

int32_t MCThirdSide::Alignment() const
{
    constexpr int32_t InnerSphereAlignment = 1;
    constexpr int32_t ClanAlignment = -1;

    if (!Ally.has_value())
    {
        return MCRenegadesAlignment;
    }

    return *Ally == 0 ? InnerSphereAlignment : ClanAlignment;
}

std::optional<int32_t> MCThirdSideAllyOf(std::string_view word)
{
    constexpr std::string_view Blanks = " \t";
    const size_t first = word.find_first_not_of(Blanks);

    if (first == std::string_view::npos)
    {
        return std::nullopt;
    }

    const std::string_view trimmed = word.substr(first, word.find_last_not_of(Blanks) - first + 1);

    for (size_t team = 0; team < MCThirdSideAllies.size(); team++)
    {
        if (SameWord(MCThirdSideAllies[team], trimmed))
        {
            return static_cast<int32_t>(team);
        }
    }

    return std::nullopt;
}

bool MCIsPluralRow(std::string_view row)
{
    return std::ranges::any_of(MCMatchFeatureNames, [row](const MCMatchFeatureName& feature)
                               { return feature.Shown == row && feature.Plural; });
}

std::string MCNeedsWords(uint32_t features)
{
    std::string words;

    for (const MCMatchFeatureName& feature : MCMatchFeatureNames)
    {
        if ((features & feature.Bit) != 0)
        {
            words += std::format("{}{}", words.empty() ? "" : " ", feature.Word);
        }
    }

    return words;
}
