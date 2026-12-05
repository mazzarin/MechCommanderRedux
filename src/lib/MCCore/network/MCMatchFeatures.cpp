#include "stdafx.h"
#include "network/MCMatchFeatures.h"
#include "MCPort.h"
#include "network/MCMultiPlayer.h"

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
                                                { return MCPort::StrICmp(feature.Word, word) == 0; });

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

    for (const MCMatchFeatureName& feature : MCMatchFeatureNames)
    {
        if ((features & feature.Bit) != 0 && !std::ranges::contains(shown, feature.Shown))
        {
            shown.emplace_back(feature.Shown);
        }
    }

    return shown;
}

std::string MCFeaturesShown(uint32_t features)
{
    return MCNamesJoined(MCFeatureRows(features));
}

bool MCIsFeatureRow(std::string_view row)
{
    return std::ranges::contains(MCMatchFeatureNames, row, &MCMatchFeatureName::Shown);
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
