#include "stdafx.h"
#include "logistics/MCLogisticsTabs.h"
#include "logistics/MCBriefingText.h"
#include "logistics/MCDeploy.h"
#include "logistics/MCMatchMaps.h"
#include "logistics/MCPurMechList.h"
#include "logistics/MCPurPilotList.h"
#include "logistics/MCPurVehicleList.h"
#include "logistics/MCStore.h"
#include "logistics/MCUnitLimits.h"
#include "main/MCGameStrings.h"
#include "main/MCInventoryList.h"
#include "main/MCLogMech.h"
#include "main/MCLogMechList.h"
#include "main/MCLogVehicle.h"
#include "main/MCLogVehicleList.h"
#include "main/MCLogWarrior.h"
#include "main/MCLogWarriorList.h"
#include "main/MCLogistics.h"
#include "network/MCMultiPlayer.h"
#include "object/MCMasterComponent.h"
#include "sound/MCSoundSystem.h"
#include "ui/MCRmlArt.h"
#include "ui/MCRmlDialog.h"
#include "ui/MCRmlKit.h"
#include "ui/MCRmlLayer.h"
#include "ui/MCRmlModel.h"
#include "logistics/MCMenuDialog.h"
#include "main/MCLogisticsShared.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/SystemInterface.h>

namespace
{
    using MCPlace = MCLogisticsTabs::MCPlace;
    using MCTab = MCCampaignScreen::MCTab;

    /// <summary>The cards' ids: their place's prefix and their index (force3, store0); the lab's MechWarrior's.</summary>
    constexpr std::string_view ForcePrefix = "force";
    constexpr std::string_view StoredPrefix = "stored";
    constexpr std::string_view StorePrefix = "store";
    constexpr std::string_view StockPrefix = "stock";
    constexpr std::string_view FitPrefix = "fit";
    constexpr std::string_view PilotId = "pilot";
    /// <summary>A FORCE card's MechWarrior's photo (its class): a drag from it carries them, not the 'Mech.</summary>
    constexpr const char* PhotoClass = "photo";
    /// <summary>The columns a drag is let go over (their elements' ids).</summary>
    constexpr std::string_view UnitsId = "units";
    constexpr std::string_view StoreId = "store";
    constexpr std::string_view InfoId = "info";
    constexpr std::string_view LabId = "lab";
    constexpr std::string_view InventoryId = "inventory";
    constexpr const char* DealCountId = "deal-count";
    constexpr const char* DealCancelId = "deal-cancel";
    constexpr const char* DealConfirmId = "deal-confirm";
    constexpr const char* ChoicesAttribute = "data-choices";

    /// <summary>How far the mouse moves with a card held before it is a drag (pixels).</summary>
    constexpr float DragPixels = 4.0f;
    /// <summary>Where the lifted card sits from the pointer (pixels).</summary>
    constexpr float LiftedOffset = 6.0f;
    constexpr double WhySeconds = 2.0;
    constexpr int LeftButton = 0;
    constexpr int RightButton = 1;

    /// <summary>1998's sounds: a pick-up, a put-down, a refusal.</summary>
    constexpr uint32_t PickedSound = 0x35;
    constexpr uint32_t PlacedSound = 0x34;
    constexpr uint32_t RefusedSound = 0x33;
    /// <summary>1998's click: the purchase dialog's arrows, a store 'Mech's variant chosen.</summary>
    constexpr uint32_t ClickSound = 0xf;
    /// <summary>1998's messages: too poor, the force full, too heavy, short of points to repair; the refit's question.</summary>
    constexpr uint32_t TooPoorMessage = 0x4d;
    constexpr uint32_t ForceFullMessage = 0x285;
    constexpr uint32_t TooHeavyMessage = 99;
    constexpr uint32_t ShortOfPointsMessage = 0x57;
    constexpr uint32_t RefitHeadString = 0x54;
    constexpr uint32_t RefitFootString = 0x62;
    /// <summary>The rank words (0x70 green to 0x73 elite).</summary>
    constexpr uint32_t RankStrings = 0x70;
    constexpr int32_t HighestRank = 3;
    constexpr int StringBuffer = 0xfe;
    /// <summary>The pilot's speech when boarding or leaving a 'Mech, and when hired or sold.</summary>
    constexpr int32_t PilotSpeech = 2;

    /// <summary>1998's purchase dialog's types: a buy is even, a sale odd; the arrows work for buys and a part's sale.</summary>
    constexpr int32_t BuyMechType = 0;
    constexpr int32_t SellMechType = 1;
    constexpr int32_t HireType = 2;
    constexpr int32_t FireType = 3;
    constexpr int32_t BuyPartType = 4;
    constexpr int32_t SellPartType = 5;
    constexpr int32_t BuyVehicleType = 6;
    constexpr int32_t SellVehicleType = 7;

    /// <summary>1998's battle rating bar: full at 18010.</summary>
    constexpr double FullRating = 18010.0;
    constexpr int WholePercent = 100;
    constexpr float HealthPips = 6.0f;
    /// <summary>A share of a bar, as its width ("18.7%").</summary>
    constexpr std::string_view PercentFormat = "{:.1f}%";
    /// <summary>The engine slider's levels: 0 at three hits to 3 whole.</summary>
    constexpr int EngineLevels = 3;
    /// <summary>The longest name the frames' cards hold at their size ("Light Autocannon"); longer ones are set smaller.</summary>
    constexpr size_t LongNameLetters = 16;

    /// <summary>Whether a good's name, with its variant's letter, is longer than a card's name holds at its own size.</summary>
    bool LongName(const MCLogisticsTabs::MCGood& good)
    {
        return good.Who.size() + (good.Letter.empty() ? 0 : MCCampaignScreen::LetterLetters) > LongNameLetters;
    }

    /// <summary>The skills in the order 1998's bars show them (the array's: Piloting, Jumping, Sensors, Gunnery).</summary>
    constexpr std::array<size_t, MCLogWarrior::NumSkills> SkillOrder = {3, 0, 1, 2};
    constexpr std::array<std::string_view, MCLogWarrior::NumSkills> SkillWords = {"Gunnery", "Piloting", "Jumping",
                                                                                  "Sensors"};

    /// <summary>A MechWarrior's four skills (<paramref name="skills"/> in the array's order) as their bars read them.</summary>
    template <typename Skills> std::vector<MCLogisticsTabs::MCStat> SkillStats(const Skills& skills)
    {
        std::vector<MCLogisticsTabs::MCStat> stats;
        stats.reserve(SkillOrder.size());

        for (size_t at = 0; at < SkillOrder.size(); ++at)
        {
            stats.push_back({std::string(SkillWords[at]), std::to_string(static_cast<int>(skills[SkillOrder[at]]))});
        }

        return stats;
    }

    /// <summary>The words the remade screens add (1998's say nothing there).</summary>
    constexpr std::string_view BuyWord = "Buy";
    constexpr std::string_view SellWord = "Sell";
    constexpr std::string_view RequiredWhy = "The mission needs it";
    constexpr std::string_view SoldOutNote = "0 left";
    constexpr std::string_view LeftFormat = "{} left";
    constexpr std::string_view InStoreFormat = "{} in store";
    constexpr std::string_view OwnedNote = "owned";
    /// <summary>A unit the INVENTORY stores, before its tons.</summary>
    constexpr std::string_view StoredWord = "Stored";
    /// <summary>The hint line's keys for the tabs, and for the list's switch (each screen has one).</summary>
    constexpr std::string_view TabKeys = "Q E";
    constexpr std::string_view TabKeysDo = "Change tab";
    constexpr std::string_view ListKeys = "Z C";
    constexpr std::string_view ListKeysDo = "Change list";
    /// <summary>The force's count against the most it holds; the INVENTORY's.</summary>
    constexpr std::string_view ForceCountFormat = "{} / {}";
    /// <summary>The FORCE's head after its count: its tons, then the mission's drop limit.</summary>
    constexpr std::string_view ForceWeightFormat = " · {}";
    constexpr std::string_view DropLimitFormat = "drop limit {}";
    constexpr std::string_view CountFormat = "{} {}";
    constexpr std::string_view MechWord = "mech";
    constexpr std::string_view MechsWord = "mechs";
    constexpr std::string_view VehicleWord = "vehicle";
    constexpr std::string_view VehiclesWord = "vehicles";
    constexpr std::string_view MechWarriorWord = "MechWarrior";
    constexpr std::string_view MechWarriorsWord = "MechWarriors";
    constexpr std::string_view PartWord = "part";
    constexpr std::string_view PartsWord = "parts";
    constexpr std::string_view PointsFormat = "{} RP";
    /// <summary>The refit window's title (REFIT ALL's names its 'Mech), its price line and the head of what comes off.</summary>
    constexpr std::string_view RefitMechHeadingFormat = "Refit {}";
    constexpr std::string_view RefitForceHeading = "Refit the force";
    constexpr std::string_view RefitBuyFormat = "Buy {} for {} RP.";
    constexpr std::string_view RefitDropsHead = "Not in the store, so these come off:";
    constexpr std::string_view RefitDropFormat = "{}: {}";
    /// <summary>Short of the price: what the store's parts would have cost, over 1998's question.</summary>
    constexpr std::string_view RefitShortFormat = "Not enough RP for the store's parts ({} RP).";
    constexpr std::string_view RefitWord = "Refit";
    constexpr std::string_view CancelWord = "Cancel";
    constexpr std::string_view OkWord = "OK";
    /// <summary>A part named more than once in a list: how many, after it ("SR Missile Pack ×2").</summary>
    constexpr std::string_view TimesFormat = "{} ×{}";
    constexpr std::string_view ListSeparator = ", ";
    constexpr std::string_view OfFormat = "{} of {}";
    constexpr std::string_view PayloadOfFormat = "of {:.1f} tons";
    constexpr std::string_view TonsFormat = "{:.1f} tons";
    constexpr std::string_view FreeFormat = "{:.1f} tons free";
    constexpr std::string_view WhatFormat = "{} · {}";
    constexpr std::string_view SpeedFormat = "{} m/s";
    constexpr std::string_view WholeWord = "Whole";
    constexpr std::string_view DamagedWord = "Damaged";
    constexpr std::string_view EquipmentWord = "Equipment";

    /// <summary>A list's count with its word, agreeing with it: "1 MechWarrior", "3 parts".</summary>
    std::string CountText(size_t count, std::string_view one, std::string_view many)
    {
        return std::format(CountFormat, count, count == 1 ? one : many);
    }

    /// <summary><paramref name="lines"/> joined by <paramref name="between"/>.</summary>
    std::string Joined(const std::vector<std::string>& lines, std::string_view between)
    {
        std::string text;

        for (const std::string& line : lines)
        {
            text += text.empty() ? line : std::format("{}{}", between, line);
        }

        return text;
    }

    /// <summary>
    /// Part names in their order, each once, how many after one named more than once ("SR Missile Pack ×2"), joined by
    /// <paramref name="between"/>.
    /// </summary>
    std::string Counted(const std::vector<std::string>& names, std::string_view between)
    {
        std::vector<std::pair<std::string, int32_t>> counted;

        for (const std::string& name : names)
        {
            const auto seen = std::ranges::find(counted, name, &std::pair<std::string, int32_t>::first);

            if (seen != counted.end())
            {
                ++seen->second;
                continue;
            }

            counted.emplace_back(name, 1);
        }

        std::vector<std::string> lines;

        for (const auto& [name, count] : counted)
        {
            lines.push_back(count > 1 ? std::format(TimesFormat, name, count) : name);
        }

        return Joined(lines, between);
    }

    /// <summary>The force 'Mechs (the player's own) with a weapon, piece of equipment or jammer damaged, in its order.</summary>
    std::vector<std::shared_ptr<MCLogMech>> ForceToRefit()
    {
        std::vector<std::shared_ptr<MCLogMech>> damaged;

        for (const std::shared_ptr<MCLogMech>& mech : GlobalLog()->ForceMechList->Mechs)
        {
            if (mech->LocalPart != 0 && MCMechBay::ItemsDamaged(*mech))
            {
                damaged.push_back(mech);
            }
        }

        return damaged;
    }

    /// <summary>The 'Mechs a refit window asks about, held weakly while it stands, and those still about when it is answered.</summary>
    std::vector<std::weak_ptr<MCLogMech>> Held(const std::vector<std::shared_ptr<MCLogMech>>& mechs)
    {
        return {mechs.begin(), mechs.end()};
    }

    std::vector<std::shared_ptr<MCLogMech>> StillHeld(const std::vector<std::weak_ptr<MCLogMech>>& held)
    {
        std::vector<std::shared_ptr<MCLogMech>> mechs;

        for (const std::weak_ptr<MCLogMech>& weak : held)
        {
            if (std::shared_ptr<MCLogMech> mech = weak.lock(); mech != nullptr)
            {
                mechs.push_back(std::move(mech));
            }
        }

        return mechs;
    }

    /// <summary>
    /// Each of <paramref name="mechs"/> out of the drop and refitted from the spares (MCMechBay::Refit, 1998's REFIT
    /// ALL); with <paramref name="strip"/>, what is still damaged then comes off (1998's question's OK).
    /// </summary>
    /// <returns>Each 'Mech's parts that had no spare, by name, in its order.</returns>
    std::vector<std::vector<std::string>> RefitEach(const std::vector<std::shared_ptr<MCLogMech>>& mechs, bool strip)
    {
        constexpr char NameSeparator = ',';
        std::vector<std::vector<std::string>> missing;

        for (const std::shared_ptr<MCLogMech>& mech : mechs)
        {
            MCMechBay::OutOfDrop(*mech);
            std::vector<std::shared_ptr<MCLogInventoryItem>> used;
            const std::string names = MCMechBay::Refit(*mech, used);
            std::vector<std::string>& parts = missing.emplace_back();

            for (size_t start = 0; start < names.size();)
            {
                const size_t end = std::min(names.find(NameSeparator, start), names.size());
                parts.push_back(names.substr(start, end - start));
                start = end + 1;
            }

            if (strip)
            {
                MCMechBay::StripUnrepaired(*mech);
            }
        }

        GlobalLog()->ReIndexInventory();
        return missing;
    }

    double RmlNow()
    {
        Rml::SystemInterface* system = Rml::GetSystemInterface();
        return system != nullptr ? system->GetElapsedTime() : 0.0;
    }

    std::string Points(int32_t points)
    {
        return std::format(PointsFormat, MCGroupedPoints(points));
    }

    /// <summary>A repair or refit button's price, the line under its word ("1,200 RP"), or none when it costs nothing.</summary>
    std::string PriceLine(int32_t cost)
    {
        return cost > 0 ? Points(cost) : std::string();
    }

    std::string GameWord(uint32_t id)
    {
        return LoadGameString(id, StringBuffer);
    }

    std::string ClassWord(float tons)
    {
        return GameWord(WeightClassString(tons));
    }

    std::string RankWord(int32_t rank)
    {
        return rank >= 0 && rank <= HighestRank ? GameWord(RankStrings + static_cast<uint32_t>(rank)) : std::string();
    }

    std::string TonsAndClass(float tons)
    {
        return std::format(WhatFormat, MCCampaignMenu::TonsText(static_cast<int32_t>(std::lround(tons))),
                           ClassWord(tons));
    }

    /// <summary>A part's 1998 icon, as the art names it.</summary>
    std::string PartSource(const MCLogInventoryItem& part)
    {
        return std::format("{}logart/lscicc{:02}", MCRmlArt::Scheme, part.RangeIndex);
    }

    /// <summary>The store's or the lab's picture of a part: its 1998 icon.</summary>
    std::string PartPicture(const MCLogInventoryItem& part)
    {
        return std::format("image({} contain center center)", PartSource(part));
    }

    /// <summary>A MechWarrior for hire's portrait, as the art names it.</summary>
    std::string PilotForHireSource(int32_t nameIndex)
    {
        return std::format("{}logart/pilot{:02}", MCRmlArt::Scheme, nameIndex);
    }

    std::string PilotPicture(int32_t nameIndex)
    {
        return MCCampaignMenu::Portrait(PilotForHireSource(nameIndex));
    }

    /// <summary>A part's line under its name: its range (a weapon's) and its tons as fitted.</summary>
    std::string PartWhat(uint8_t masterID)
    {
        const MCStore::MCComponentTexts texts = MCStore::ComponentTexts(masterID);
        const bool weapon = IsWeapon(ComponentForm(masterID));
        return std::format(WhatFormat, weapon ? texts.Range : std::string(EquipmentWord), texts.Weight);
    }

    /// <summary>What the store has left of a good: a count, none when unlimited (a match's store).</summary>
    std::string LeftNote(int32_t available)
    {
        return available < 0 ? std::string() : std::format(LeftFormat, available);
    }

    /// <summary>The variant <paramref name="purMech"/> shows; none when it shows none, or one it lacks.</summary>
    MCOptionalRef<const MCPurMechData> ShownVariant(const MCPurMech& purMech)
    {
        const int32_t variant = purMech.CurVariant;
        return variant >= 0 && static_cast<size_t>(variant) < purMech.Variants.size()
                   ? MCOptionalOf<const MCPurMechData>(purMech.Variants[static_cast<size_t>(variant)].get())
                   : std::nullopt;
    }

    /// <summary>A store 'Mech's variants in 1998's order (its buttons'): their words, as the VARIANT rows name them.</summary>
    constexpr std::array<std::string_view, MCPurMech::NumVariants> VariantWords = {"Armor", "Weapons", "Jump jets"};
    /// <summary>
    /// The words of a store 'Mech's description saying what its variant changes ("This variant has extra armor and no
    /// jump-jets."; the rare ones' "This rare variant has ..."), and how the VARIANT rows put them (the user's mocks,
    /// 26 Nov: "Extra armor, no jump jets", "Less armor and weapons"), in order.
    /// </summary>
    constexpr std::string_view VariantHas = "variant has ";
    constexpr std::array<std::pair<std::string_view, std::string_view>, 3> VariantRewords = {
        {{"jump-jets", "jump jets"},
         {" and no ", ", no "},
         {"jump jets at the expense of armor and weapons", "less armor and weapons"}}};

    /// <summary>Where the sentence naming a variant's change stands in <paramref name="text"/>: its start and end.</summary>
    std::optional<std::pair<size_t, size_t>> VariantSentence(std::string_view text)
    {
        const size_t has = text.find(VariantHas);

        if (has == std::string_view::npos)
        {
            return std::nullopt;
        }

        constexpr std::string_view SentenceEnd = ". ";
        const size_t before = text.rfind(SentenceEnd, has);
        const size_t end = text.find('.', has);
        return std::pair{before == std::string_view::npos ? size_t{0} : before + SentenceEnd.size(),
                         end == std::string_view::npos ? text.size() : end + 1};
    }

    /// <summary>What a variant changes, in its description's own words ("Extra armor, no jump jets"); none unsaid.</summary>
    std::string VariantSays(std::string_view description)
    {
        const std::optional<std::pair<size_t, size_t>> sentence = VariantSentence(description);

        if (!sentence.has_value())
        {
            return {};
        }

        const size_t from = description.find(VariantHas, sentence->first) + VariantHas.size();
        const size_t to = description[sentence->second - 1] == '.' ? sentence->second - 1 : sentence->second;
        std::string says(description.substr(from, to - from));

        for (const auto& [was, put] : VariantRewords)
        {
            for (size_t at = says.find(was); at != std::string::npos; at = says.find(was, at + put.size()))
            {
                says.replace(at, was.size(), put);
            }
        }

        if (!says.empty())
        {
            says.front() = static_cast<char>(std::toupper(static_cast<unsigned char>(says.front())));
        }

        return says;
    }

    /// <summary>A description without the sentence naming its variant's change (the VARIANT rows say it).</summary>
    std::string WithoutVariantSentence(const std::string& description)
    {
        const std::optional<std::pair<size_t, size_t>> sentence = VariantSentence(description);

        if (!sentence.has_value())
        {
            return description;
        }

        std::string rest = description.substr(0, sentence->first) + description.substr(sentence->second);

        while (!rest.empty() && std::isspace(static_cast<unsigned char>(rest.back())) != 0)
        {
            rest.pop_back();
        }

        return rest;
    }

    /// <summary>An owned unit's name as a heading: a 'Mech's chassis with its variant's letter; a vehicle's whole.</summary>
    MCCampaignMenu::MCVariantName UnitName(const MCLogPart& unit)
    {
        return unit.PartType == 1 ? MCCampaignMenu::VariantName(unit.FileName)
                                  : MCCampaignMenu::MCVariantName{.Chassis = unit.FileName};
    }

    /// <summary>A store 'Mech's variants: each one's letter, how many are left, the one shown.</summary>
    std::vector<MCLogisticsTabs::MCVariantRow> VariantsOf(const MCPurMech& purMech, bool worded)
    {
        std::vector<MCLogisticsTabs::MCVariantRow> rows;

        for (size_t variant = 0; variant < purMech.Variants.size() && variant < VariantWords.size(); ++variant)
        {
            const MCPurMechData* data = purMech.Variants[variant].get();

            if (data == nullptr)
            {
                continue;
            }

            MCLogisticsTabs::MCVariantRow row{.Variant = static_cast<int>(variant),
                                              .Letter = MCCampaignMenu::VariantName(data->Name).Letter,
                                              .On = static_cast<int32_t>(variant) == purMech.CurVariant,
                                              .Off = data->NumAvailable == 0};

            if (worded)
            {
                row.Word = std::string(VariantWords[variant]);
                row.Says = VariantSays(MCBriefingText::Plain(data->Description));
                row.Left = LeftNote(data->NumAvailable);
            }

            rows.push_back(std::move(row));
        }

        return rows;
    }

    /// <summary>Whether a payload lists <paramref name="item"/>: a weapon or piece of equipment it carries.</summary>
    bool InKit(const MCLogInventoryItem& item)
    {
        const MCComponentForm form = ComponentForm(item.MasterID);
        return (IsWeapon(form) || IsEquipment(form)) && item.Count > 0;
    }

    /// <summary>A payload's rows: each weapon and piece of equipment, how many.</summary>
    std::vector<MCLogisticsTabs::MCKitRow> KitOf(const MCInventoryList& inventory)
    {
        std::vector<MCLogisticsTabs::MCKitRow> rows;

        for (const std::shared_ptr<MCLogInventoryItem>& item : inventory.Items)
        {
            if (InKit(*item))
            {
                rows.push_back({.Count = item->Count, .Name = item->Name});
            }
        }

        return rows;
    }

    /// <summary>
    /// An owned 'Mech's payload as the details list it: a row a part, its damaged copies a row of their own marked
    /// DAMAGED (the user's, 26 Nov: a 'Mech for sale showed nothing of its broken weapons).
    /// </summary>
    std::vector<MCLogisticsTabs::MCKitRow> OwnedKitOf(const MCInventoryList& inventory)
    {
        std::vector<MCLogisticsTabs::MCKitRow> rows;

        for (const std::shared_ptr<MCLogInventoryItem>& item : inventory.Items)
        {
            if (!InKit(*item))
            {
                continue;
            }

            const auto damaged =
                static_cast<int>(std::ranges::count_if(item->Stats, [](const std::shared_ptr<MCLogInventoryStat>& copy)
                                                       { return copy != nullptr && copy->Hits != 0; }));
            const int broken = std::min(damaged, item->Count);

            if (item->Count > broken)
            {
                rows.push_back({.Count = item->Count - broken, .Name = item->Name});
            }

            if (broken > 0)
            {
                rows.push_back({.Count = broken, .Name = item->Name, .State = std::string(DamagedWord)});
            }
        }

        return rows;
    }

    /// <summary>The MechWarrior aboard <paramref name="mech"/>: a teammate's 'Mech's as the match sent it.</summary>
    std::shared_ptr<MCLogWarrior> AboardOf(const MCLogistics& logistics, const MCLogMech& mech)
    {
        std::shared_ptr<MCLogWarrior> warrior;

        if (mech.LocalPart == 0)
        {
            warrior = mech.NetworkPilot.lock();
        }
        else if (mech.PilotIndex >= 0)
        {
            logistics.AssignedWarriorList->GetWarriorInfo(mech.PilotIndex, warrior);
        }

        return warrior;
    }

    int RatingPercent(int32_t rating)
    {
        return std::clamp(static_cast<int>(std::lround(rating / FullRating * WholePercent)), 0, WholePercent);
    }

    /// <summary><paramref name="rating"/> as a share of 1998's battle rating bar, its width ("18.7%").</summary>
    std::string RatingShare(double rating)
    {
        return std::format(PercentFormat, rating / FullRating * WholePercent);
    }

    /// <summary>
    /// Whether <paramref name="thing"/> is in <paramref name="list"/>: a unit in the force's or the INVENTORY's list, a
    /// MechWarrior among the spares, a part among the spare components.
    /// </summary>
    template <typename Listed, typename Thing>
    bool In(const std::vector<std::shared_ptr<Listed>>& list, const Thing& thing)
    {
        return std::ranges::any_of(list, [&thing](const std::shared_ptr<Listed>& in) { return in.get() == &thing; });
    }

    /// <summary>
    /// A unit or a MechWarrior the store refuses, as 1998's drop: too poor, its message; sold out, its refusal sound.
    /// </summary>
    bool Refused(MCStore::MCRefusal refusal)
    {
        if (refusal == MCStore::MCRefusal::None)
        {
            return false;
        }

        PlayLogSound(RefusedSound);

        if (refusal == MCStore::MCRefusal::TooPoor)
        {
            ShowLogMessage(TooPoorMessage);
        }

        return true;
    }

    uint64_t Mixed(uint64_t hash, uint64_t value)
    {
        constexpr uint64_t Prime = 1099511628211ull;
        return (hash ^ value) * Prime;
    }

    uint64_t Address(const void* thing)
    {
        return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(thing));
    }
}

// MCThing

bool MCLogisticsTabs::MCThing::Same(const MCThing& other) const
{
    const auto same = [](const auto& a, const auto& b) { return !a.owner_before(b) && !b.owner_before(a); };
    return Place == other.Place && ItemNum == other.ItemNum && same(Unit, other.Unit) &&
           same(StoreMech, other.StoreMech) && same(StorePilot, other.StorePilot) &&
           same(StoreVehicle, other.StoreVehicle) && same(Part, other.Part) && same(Warrior, other.Warrior);
}

bool MCLogisticsTabs::MCThing::Gone() const
{
    return Unit.expired() && StoreMech.expired() && StorePilot.expired() && StoreVehicle.expired() && Part.expired() &&
           Warrior.expired();
}

// MCLogisticsTabs

MCLogisticsTabs::MCLogisticsTabs(MCCampaignScreen& screen)
    : _Screen(screen), _LabRating(RatingShare(0)), _LabPenalty(RatingShare(0))
{
}

MCLogisticsTabs::~MCLogisticsTabs() = default;

void MCLogisticsTabs::Bind(MCRmlModel& model)
{
    _Model = model;
    model.Value("forceCount", _ForceCount);
    model.Value("forceWeight", _ForceWeight);
    model.Value("storeCount", _StoreCount);
    model.Value("stockCount", _StockCount);
    model.Value("stockKind", _StockKind);
    // The cards' type is the campaign's (its "ready" list registered it first).
    model.List("force", _Force, std::pair{"kind", &MCCampaignScreen::MCCard::Kind});
    model.List("stored", _Stored, std::pair{"kind", &MCCampaignScreen::MCCard::Kind});
    // The goods' nested lists' rows first (RmlUi registers a member's type before its owner's): a store 'Mech's
    // variants, a MechWarrior's skills.
    model.List("variantRows", _VariantRows, std::pair{"variant", &MCVariantRow::Variant},
               std::pair{"letter", &MCVariantRow::Letter}, std::pair{"word", &MCVariantRow::Word},
               std::pair{"says", &MCVariantRow::Says}, std::pair{"left", &MCVariantRow::Left},
               std::pair{"on", &MCVariantRow::On}, std::pair{"off", &MCVariantRow::Off});
    model.List("stats", _Stats, std::pair{"label", &MCStat::Label}, std::pair{"value", &MCStat::Value});
    model.List("store", _Store, std::pair{"picture", &MCGood::Picture}, std::pair{"who", &MCGood::Who},
               std::pair{"what", &MCGood::What}, std::pair{"letter", &MCGood::Letter},
               std::pair{"variants", &MCGood::Variants}, std::pair{"price", &MCGood::Price},
               std::pair{"note", &MCGood::Note}, std::pair{"why", &MCGood::Why}, std::pair{"off", &MCGood::Off},
               std::pair{"picked", &MCGood::Picked}, std::pair{"part", &MCGood::Part}, std::pair{"long", &MCGood::Long},
               std::pair{"warrior", &MCGood::Warrior}, std::pair{"health", &MCGood::Health},
               std::pair{"skills", &MCGood::Skills});
    model.List("stock", _StockGoods, std::pair{"picture", &MCGood::Picture});
    model.List("lifted", _Lifted, std::pair{"picture", &MCGood::Picture});
    model.Value("liftedLeft", _LiftedLeft);
    model.Value("liftedTop", _LiftedTop);
    model.Value("infoShown", _InfoShown);
    model.Value("infoName", _InfoName);
    model.Value("infoWhat", _InfoWhat);
    model.Value("infoPicture", _InfoPicture);
    model.Value("infoLetter", _InfoLetter);
    model.Event("variant",
                [this](const Rml::VariantList& arguments)
                {
                    if (!arguments.empty())
                    {
                        ChooseVariant(arguments.front().Get<int>());
                    }
                });
    model.Value("rated", _Rated);
    model.Value("rating", _Rating);
    model.List("kit", _Kit, std::pair{"count", &MCKitRow::Count}, std::pair{"name", &MCKitRow::Name},
               std::pair{"state", &MCKitRow::State});
    model.Value("description", _Description);
    model.Value("infoCost", _InfoCost);
    model.Value("infoNote", _InfoNote);
    model.Value("dealWord", _DealWord);
    model.Value("canDeal", _CanDeal);
    model.Value("dealOpen", _DealOpen);
    model.Value("dealTitle", _DealTitle);
    model.Value("dealPicture", _DealPicture);
    model.Value("dealName", _DealName);
    model.Value("dealWhat", _DealWhat);
    model.Value("dealEach", _DealEach);
    model.Value("dealTotal", _DealTotal);
    model.Value("dealLeft", _DealLeft);
    model.Value("labKind", _LabKind);
    model.Value("labName", _LabName);
    model.Value("labLetter", _LabLetter);
    model.Value("labWhat", _LabWhat);
    model.Value("labPicture", _LabPicture);
    model.Value("labStored", _LabStored);
    model.Value("armorNow", _Armor.Now);
    model.Value("armorCost", _Armor.Cost);
    model.Value("armorKnob", _Armor.Knob);
    model.Value("structureNow", _Structure.Now);
    model.Value("structureCost", _Structure.Cost);
    model.Value("structureKnob", _Structure.Knob);
    model.Value("engineNow", _Engine.Now);
    model.Value("engineCost", _Engine.Cost);
    model.Value("engineKnob", _Engine.Knob);
    model.Value("repairs", _Repairs);
    model.Value("hasPilot", _HasPilot);
    model.Value("seat", _Seat);
    model.Value("pilotName", _PilotName);
    model.Value("pilotRank", _PilotRank);
    model.Value("pilotPicture", _PilotPicture);
    model.Value("pilotHealth", _PilotHealth);
    model.List("skills", _Skills, std::pair{"label", &MCStat::Label});
    model.Value("payloadNow", _PayloadNow);
    model.Value("payloadOf", _PayloadOf);
    model.Value("labSpeed", _LabSpeed);
    model.Value("labRating", _LabRating);
    model.Value("labPenalty", _LabPenalty);
    model.List("fits", _Fits, std::pair{"range", &MCFitRow::Range}, std::pair{"name", &MCFitRow::Name},
               std::pair{"tons", &MCFitRow::Tons}, std::pair{"state", &MCFitRow::State});
    model.Value("free", _Free);
    model.Value("repairAllPrice", _RepairAllPrice);
    model.Value("canRepairAll", _CanRepairAll);
    model.Value("canRefit", _CanRefit);
    model.Value("refitAllPrice", _RefitAllPrice);
    model.Value("refitForcePrice", _RefitForcePrice);
    model.Value("canRefitForce", _CanRefitForce);
    model.Value("forceRepairs", _ForceRepairs);
    model.Value("repairForcePrice", _RepairForcePrice);
    model.Value("canRepairForce", _CanRepairForce);
}

void MCLogisticsTabs::Show(MCTab tab)
{
    Leave();

    // The 'MECH BAY opens on the force's first 'Mech, as 1998's did; PURCHASING on nothing picked.
    if (tab == MCTab::MechBay && _LabPart.expired())
    {
        const std::shared_ptr<MCLogistics> logistics = GlobalLog();

        if (logistics != nullptr && !logistics->ForceMechList->Mechs.empty())
        {
            const std::shared_ptr<MCLogMech>& first = logistics->ForceMechList->Mechs.front();
            _LabPart = first;
            _Knobs = MCMechBay::KnobsOf(*first);
        }
    }

    _Fingerprint = 0;
    Fill();

    // Port-only (SPEC-menus.md: no late read): the store's other kinds' pictures as it stands now, read ahead.
    if (tab == MCTab::Purchasing)
    {
        _Screen.ReadLaterPictures();
    }
}

std::vector<std::string> MCLogisticsTabs::PicturesAhead() const
{
    std::vector<std::string> sources;
    const std::shared_ptr<MCLogistics> logistics = GlobalLog();

    // No campaign's data yet (the screen prepared before its load): none.
    if (logistics == nullptr || logistics->PurchaseComponents == nullptr || logistics->ComponentInventory == nullptr ||
        logistics->PurPilotList == nullptr || logistics->WarriorList == nullptr)
    {
        return sources;
    }

    // COMPONENTS: the store's and the INVENTORY's parts (FillStore's and FillStock's).
    for (const std::shared_ptr<MCLogInventoryItem>& item : MCStore::ListedParts())
    {
        sources.push_back(PartSource(*item));
    }

    for (const std::shared_ptr<MCLogInventoryItem>& item : logistics->ComponentInventory->Items)
    {
        if (item->ListIndex >= 0)
        {
            sources.push_back(PartSource(*item));
        }
    }

    // MECHWARRIORS: those for hire, and those no mech carries (their portraits, the lab's pilot's too).
    for (const std::shared_ptr<MCPurPilotData>& pilot : logistics->PurPilotList->Pilots)
    {
        if (pilot->Status == MCPurPilotData::ForHire)
        {
            sources.push_back(PilotForHireSource(pilot->NameIndex));
        }
    }

    for (const std::shared_ptr<MCLogWarrior>& warrior : logistics->WarriorList->Warriors)
    {
        sources.push_back(MCCampaignMenu::PilotSource(warrior->Picture));
    }

    return sources;
}

void MCLogisticsTabs::Leave()
{
    if (_Deal.has_value())
    {
        DealCancel();
    }

    _Hold.reset();
    _Landing.reset();
    _Hovered.reset();
    _Lifted.clear();
}

std::vector<MCRmlKeyHint> MCLogisticsTabs::Keys() const
{
    if (_Deal.has_value())
    {
        return {{"← →", "How many"}, {"Enter", _DealTitle}, {"Esc", "Cancel"}};
    }

    // Z and C step the screen's one switch (PURCHASING's kinds, the 'MECH BAY's INVENTORY), beside Q and E in the
    // hint line (the user's, 26 Nov).
    const MCRmlKeyHint list{std::string(ListKeys), std::string(ListKeysDo)};
    const MCRmlKeyHint tabs{std::string(TabKeys), std::string(TabKeysDo)};

    if (Purchasing())
    {
        return {{"Enter", "Buy or sell"}, {"Space", "Pick"}, list, tabs};
    }

    return {{"Enter", "Fit, board, or in and out of the force"}, {"Space", "Pick"}, list, tabs};
}

void MCLogisticsTabs::Changed()
{
    if (_Model.has_value())
    {
        _Model->get().Changed();
    }
}

// Reading the data

uint64_t MCLogisticsTabs::Fingerprint() const
{
    const std::shared_ptr<MCLogistics> logistics = GlobalLog();

    if (logistics == nullptr)
    {
        return 0;
    }

    uint64_t hash = Mixed(static_cast<uint64_t>(ResourcePoints), static_cast<uint64_t>(_Kind));
    const auto units = [&hash](const auto& list)
    {
        hash = Mixed(hash, list.size());

        for (const auto& unit : list)
        {
            hash = Mixed(hash, Address(unit.get()));

            if constexpr (requires { unit->CalcStatus(); })
            {
                hash = Mixed(hash, static_cast<uint64_t>(std::lround(unit->CalcStatus() * WholePercent)));
            }
        }
    };

    units(logistics->ForceMechList->Mechs);
    units(logistics->MechList->Mechs);
    units(logistics->ForceVehicleList->Vehicles);
    units(logistics->VehicleList->Vehicles);

    for (const std::shared_ptr<MCLogMech>& mech : logistics->ForceMechList->Mechs)
    {
        hash = Mixed(hash, static_cast<uint64_t>(mech->PilotIndex + 1));
        // A refit window's answer (REFIT FORCE's reaches past the lab's 'Mech): its parts and the drop.
        hash = Mixed(hash, static_cast<uint64_t>(MCMechBay::ItemsDamaged(*mech)) * 2 +
                               static_cast<uint64_t>(mech->Deployed != 0));
    }

    for (const auto& list : {&logistics->WarriorList->Warriors, &logistics->AssignedWarriorList->Warriors})
    {
        for (const std::shared_ptr<MCLogWarrior>& warrior : *list)
        {
            hash = Mixed(hash, Address(warrior.get()));
        }
    }

    for (const auto& list : {&logistics->ComponentInventory->Items, &logistics->PurchaseComponents->Items})
    {
        for (const std::shared_ptr<MCLogInventoryItem>& item : *list)
        {
            hash = Mixed(hash, static_cast<uint64_t>(item->Count) * 1024 + static_cast<uint64_t>(item->ListIndex + 1));
        }
    }

    for (const std::shared_ptr<MCPurMech>& purMech : logistics->PurMechList->Mechs)
    {
        const MCOptionalRef<const MCPurMechData> data = ShownVariant(*purMech);
        hash = Mixed(hash, static_cast<uint64_t>(purMech->CurVariant + 1) * 4096 +
                               static_cast<uint64_t>(data.has_value() ? data->get().NumAvailable + 1 : 0));
    }

    for (const std::shared_ptr<MCPurPilotData>& pilot : logistics->PurPilotList->Pilots)
    {
        hash = Mixed(hash, static_cast<uint64_t>(pilot->Status));
    }

    for (const std::shared_ptr<MCPurVehicle>& purVehicle : logistics->PurVehicleList->Vehicles)
    {
        hash = Mixed(hash, static_cast<uint64_t>(purVehicle->Data->NumAvailable + 1));
    }

    // The lab's 'Mech: its repairs and its payload.
    if (const std::shared_ptr<MCLogPart> lab = _LabPart.lock(); lab != nullptr && lab->PartType == 1)
    {
        const auto& mech = static_cast<const MCLogMech&>(*lab);
        hash = Mixed(hash, static_cast<uint64_t>(MCMechBay::Points(mech.Armor, false)));
        hash = Mixed(hash, static_cast<uint64_t>(MCMechBay::Points(mech.Internals, false)));
        const std::shared_ptr<MCLogInventoryStat> engine = MCMechBay::EngineOf(mech);
        hash = Mixed(hash, engine != nullptr ? engine->Hits : 0);
        hash = Mixed(hash, static_cast<uint64_t>(std::lround(mech.UsedTonnage * 2)));

        for (const std::shared_ptr<MCLogInventoryItem>& item : mech.Inventory->Items)
        {
            hash = Mixed(hash, static_cast<uint64_t>(item->MasterID) * 256 + item->Stats.size());

            for (const std::shared_ptr<MCLogInventoryStat>& stat : item->Stats)
            {
                hash = Mixed(hash, stat->Hits);
            }
        }
    }

    return hash;
}

bool MCLogisticsTabs::OnFrame()
{
    bool changed = false;

    if (_WhyUntil > 0 && RmlNow() >= _WhyUntil)
    {
        _WhyUntil = 0;
        _WhyThing.reset();
        _Fingerprint = 0;
    }

    // A picked or shown thing gone (sold, a match's teammate took it): nothing picked.
    if (_Picked.has_value() && _Picked->Gone())
    {
        _Picked.reset();
        _Fingerprint = 0;
    }

    if (_Deal.has_value() && _Deal->Thing.Gone())
    {
        DealCancel();
        changed = true;
    }

    if (const uint64_t fingerprint = Fingerprint(); fingerprint != _Fingerprint)
    {
        _Fingerprint = fingerprint;
        Fill();
        changed = true;
    }

    return changed;
}

void MCLogisticsTabs::Fill()
{
    if (GlobalLog() == nullptr)
    {
        return;
    }

    // A 'Mech in the lab that left (sold): the lab empty.
    if (const std::shared_ptr<MCLogPart> lab = _LabPart.lock(); lab == nullptr)
    {
        _LabPart.reset();
    }

    _StockKind = static_cast<int>(Shelf());
    FillUnits();
    FillForceRepair();
    FillStore();
    FillStock();
    FillDetails();
    FillLab();
    FillDeal();
    MarkSwitches();
    Changed();
}

void MCLogisticsTabs::MarkSwitches() const
{
    const MCOptionalRef<Rml::ElementDocument> document = _Screen.Document();

    if (!document.has_value())
    {
        return;
    }

    // The switches as the lists stand, however they were chosen (a click, the tests).
    for (const auto& [id, choice] : {std::pair{"kinds", _Kind}, std::pair{"stock-kinds", _StockKind}})
    {
        if (Rml::Element* control = document->get().GetElementById(id);
            control != nullptr && MCRmlKit::Choice(*control) != choice)
        {
            MCRmlKit::SetChoice(*control, choice);
        }
    }
}

void MCLogisticsTabs::FillUnits()
{
    const MCLogistics& logistics = *GlobalLog();
    _Force.clear();
    _Stored.clear();
    _ForceThings.clear();
    _StoredThings.clear();
    const std::shared_ptr<MCLogPart> lab = _LabPart.lock();
    float forceTons = 0.0f;

    const auto add = [&](const std::shared_ptr<MCLogPart>& part, MCPlace place)
    {
        MCCampaignScreen::MCCard card = _Screen.UnitCard(*part, -1);

        if (place == MCPlace::Force)
        {
            forceTons += part->CurTonnage;
        }

        const MCThing thing{.Unit = part, .Place = place};
        card.Picked = Purchasing() ? _Picked.has_value() && !_Picked->Unit.owner_before(thing.Unit) &&
                                         !thing.Unit.owner_before(_Picked->Unit)
                                   : part == lab;

        if (_WhyThing.has_value() && _WhyThing->Same(thing))
        {
            card.Why = _WhyText;
        }

        // The FORCE card a held MechWarrior would board, edged cyan.
        card.Target = place == MCPlace::Force && _Landing == _Force.size();
        (place == MCPlace::Force ? _Force : _Stored).push_back(std::move(card));
        (place == MCPlace::Force ? _ForceThings : _StoredThings).push_back(thing);
    };

    for (const std::shared_ptr<MCLogMech>& mech : logistics.ForceMechList->Mechs)
    {
        add(mech, MCPlace::Force);
    }

    for (const std::shared_ptr<MCLogVehicle>& vehicle : logistics.ForceVehicleList->Vehicles)
    {
        add(vehicle, MCPlace::Force);
    }

    // The INVENTORY's MECHS its 'Mechs alone, its VEHICLES its vehicles (each its own list: the user's, 26 Nov).
    if (Stock() != MCStock::Vehicles)
    {
        for (const std::shared_ptr<MCLogMech>& mech : logistics.MechList->Mechs)
        {
            add(mech, MCPlace::Stored);
        }
    }

    if (Stock() != MCStock::Mechs)
    {
        for (const std::shared_ptr<MCLogVehicle>& vehicle : logistics.VehicleList->Vehicles)
        {
            add(vehicle, MCPlace::Stored);
        }
    }

    _ForceCount = std::format(ForceCountFormat, _Force.size(), MCMechBay::ForceUnits);
    // After the count, the force's tons and the mission's drop limit (in a match the player's share, as DEPLOY's).
    const std::string tons = MCCampaignMenu::TonsText(static_cast<int32_t>(std::lround(forceTons)));
    _ForceWeight = std::format(
        ForceWeightFormat,
        MaxDeployTonnage > 0 ? std::format(WhatFormat, tons, std::format(DropLimitFormat, MaxDeployTonnage)) : tons);
}

MCLogisticsTabs::MCStock MCLogisticsTabs::Shelf() const
{
    switch (Kind())
    {
        case MCKind::MechWarriors:
            return MCStock::MechWarriors;
        case MCKind::Components:
            return MCStock::Components;
        case MCKind::Vehicles:
            return MCStock::Vehicles;
        case MCKind::Mechs:
            return MCStock::Mechs;
    }

    return MCStock::Mechs;
}

void MCLogisticsTabs::FillStore()
{
    _Store.clear();
    _StoreThings.clear();

    if (!Purchasing())
    {
        _StoreCount.clear();
        return;
    }

    const MCLogistics& logistics = *GlobalLog();
    const auto add = [this](MCGood good, MCThing thing)
    {
        thing.Place = MCPlace::Store;
        good.Picked = _Picked.has_value() && _Picked->Same(thing);
        good.Long = LongName(good);
        _Store.push_back(std::move(good));
        _StoreThings.push_back(std::move(thing));
    };

    switch (Kind())
    {
        case MCKind::Mechs:
        {
            for (const std::shared_ptr<MCPurMech>& purMech : logistics.PurMechList->Mechs)
            {
                const MCOptionalRef<const MCPurMechData> shownData = ShownVariant(*purMech);

                if (!shownData.has_value())
                {
                    continue;
                }

                // Its chassis alone (the user's, 26 Nov: no variant letter on the store's cards), its variants as pips
                // under its picture.
                const MCPurMechData& data = *shownData;
                MCCampaignMenu::MCVariantName name = MCCampaignMenu::VariantName(data.Name);
                add(MCGood{.Picture = MCCampaignMenu::Pictured(MCRmlArt::WholeUnitSource(true, data.NameIndex)),
                           .Who = std::move(name.Chassis),
                           .What = TonsAndClass(data.CurTonnage),
                           .Variants = VariantsOf(*purMech, false),
                           .Price = Points(data.Cost),
                           .Note = data.NumAvailable == 0 ? std::string(SoldOutNote) : LeftNote(data.NumAvailable),
                           .Off = data.NumAvailable == 0},
                    MCThing{.StoreMech = purMech});
            }

            break;
        }
        case MCKind::MechWarriors:
        {
            for (const std::shared_ptr<MCPurPilotData>& pilot : logistics.PurPilotList->Pilots)
            {
                if (pilot->Status != MCPurPilotData::ForHire)
                {
                    continue;
                }

                add(MCGood{.Picture = PilotPicture(pilot->NameIndex),
                           .Who = pilot->Callsign,
                           .What = RankWord(pilot->Rank),
                           .Price = Points(pilot->Cost)},
                    MCThing{.StorePilot = pilot});
            }

            break;
        }
        case MCKind::Components:
        {
            for (const std::shared_ptr<MCLogInventoryItem>& item : MCStore::ListedParts())
            {
                add(MCGood{.Picture = PartPicture(*item),
                           .Who = MasterComponentList[item->MasterID].Name,
                           .What = PartWhat(item->MasterID),
                           .Price = Points(MasterComponentList[item->MasterID].ResourcePoints),
                           .Note = item->Count == 0 ? std::string(SoldOutNote) : LeftNote(item->Count),
                           .Off = item->Count == 0,
                           .Part = true},
                    MCThing{.Part = item});
            }

            break;
        }
        case MCKind::Vehicles:
        {
            for (const std::shared_ptr<MCPurVehicle>& purVehicle : logistics.PurVehicleList->Vehicles)
            {
                const MCPurVehicleData& data = *purVehicle->Data;
                add(MCGood{.Picture = MCCampaignMenu::Pictured(MCRmlArt::WholeUnitSource(false, data.NameIndex)),
                           .Who = data.Name,
                           .What = MCCampaignMenu::TonsText(static_cast<int32_t>(std::lround(data.CurTonnage))),
                           .Price = Points(data.Cost),
                           .Note = data.NumAvailable == 0 ? std::string(SoldOutNote) : LeftNote(data.NumAvailable),
                           .Off = data.NumAvailable == 0},
                    MCThing{.StoreVehicle = purVehicle});
            }

            break;
        }
    }

    constexpr std::array<std::pair<std::string_view, std::string_view>, 4> StoreWords = {
        {{MechWord, MechsWord},
         {MechWarriorWord, MechWarriorsWord},
         {PartWord, PartsWord},
         {VehicleWord, VehiclesWord}}};
    const auto& [one, many] = StoreWords[static_cast<size_t>(Kind())];
    _StoreCount = CountText(_Store.size(), one, many);
}

void MCLogisticsTabs::FillStock()
{
    _StockGoods.clear();
    _StockThings.clear();
    const MCLogistics& logistics = *GlobalLog();

    // MECHS or VEHICLES: the units stored (FillUnits made their cards), "3 mechs", "1 vehicle".
    if (StocksUnits())
    {
        const bool vehicles = Stock() == MCStock::Vehicles;
        _StockCount = CountText(_Stored.size(), vehicles ? VehicleWord : MechWord, vehicles ? VehiclesWord : MechsWord);
        return;
    }

    const bool pilots = Stock() == MCStock::MechWarriors;
    const std::shared_ptr<MCLogMech> mech = WorkedMech();
    const auto add = [this](MCGood good, MCThing thing)
    {
        thing.Place = MCPlace::Stock;
        good.Picked = _Picked.has_value() && _Picked->Same(thing);
        good.Long = LongName(good);

        if (_WhyThing.has_value() && _WhyThing->Same(thing))
        {
            good.Why = _WhyText;
            good.Off = true;
        }

        _StockGoods.push_back(std::move(good));
        _StockThings.push_back(std::move(thing));
    };

    if (pilots)
    {
        for (const std::shared_ptr<MCLogWarrior>& warrior : logistics.WarriorList->Warriors)
        {
            MCGood good{.Picture = MCCampaignMenu::Portrait(MCCampaignMenu::PilotSource(warrior->Picture)),
                        .Who = warrior->Callsign,
                        .What = RankWord(warrior->Rank),
                        .Warrior = true,
                        .Health = static_cast<int>(std::clamp(std::round(warrior->Health), 0.0f, HealthPips)),
                        .Skills = SkillStats(warrior->Skills)};
            // The 'MECH BAY: a MechWarrior boards the lab's 'Mech when it is a force 'Mech of the player's own.
            good.Off = !Purchasing() && (mech == nullptr || !MCMechBay::CanBoard(*mech));
            add(std::move(good), MCThing{.Warrior = warrior});
        }
    }
    else
    {
        std::vector<std::shared_ptr<MCLogInventoryItem>> parts;

        for (const std::shared_ptr<MCLogInventoryItem>& item : logistics.ComponentInventory->Items)
        {
            if (item->ListIndex >= 0)
            {
                parts.push_back(item);
            }
        }

        std::ranges::stable_sort(parts, {}, &MCLogInventoryItem::ListIndex);

        for (const std::shared_ptr<MCLogInventoryItem>& item : parts)
        {
            MCGood good{.Picture = PartPicture(*item),
                        .Who = MasterComponentList[item->MasterID].Name,
                        .What = PartWhat(item->MasterID),
                        .Price = std::to_string(item->Count),
                        .Note = std::string(OwnedNote),
                        .Part = true};

            // The 'MECH BAY: dim with the reason it can't go into the lab's 'Mech (1998's CantMount).
            if (!Purchasing() && mech != nullptr)
            {
                const MCMechBay::MCFit why =
                    MCMechBay::WhyNotFit(item->MasterID, MCMechBay::FittedTons(item->MasterID), std::cref(*mech));

                if (why != MCMechBay::MCFit::None)
                {
                    good.Off = true;
                    good.Why = MCLogisticsTabsWords::FitWhy(why);
                }
            }

            add(std::move(good), MCThing{.Part = item});
        }
    }

    _StockCount = pilots ? CountText(_StockGoods.size(), MechWarriorWord, MechWarriorsWord)
                         : CountText(_StockGoods.size(), PartWord, PartsWord);
}

void MCLogisticsTabs::FillDetails()
{
    _InfoShown = false;
    _InfoName.clear();
    _InfoLetter.clear();
    _InfoWhat.clear();
    _InfoPicture = MCCampaignScreen::NoPicture;
    _VariantRows.clear();
    _Stats.clear();
    _Rated = false;
    _Kit.clear();
    _Description.clear();
    _InfoCost.clear();
    _InfoNote.clear();
    _DealWord = std::string(BuyWord);
    _CanDeal = false;

    if (!Purchasing())
    {
        return;
    }

    const std::optional<MCThing>& shown = _Hovered.has_value() && !_Hovered->Gone() ? _Hovered : _Picked;

    if (!shown.has_value())
    {
        return;
    }

    // A unit where it is now, not where it was picked (a sale only from the INVENTORY).
    const MCThing thing = Now(*shown);
    _InfoShown = true;

    if (const std::shared_ptr<MCPurMech> purMech = thing.StoreMech.lock(); purMech != nullptr)
    {
        const MCOptionalRef<const MCPurMechData> shownData = ShownVariant(*purMech);

        if (!shownData.has_value())
        {
            _InfoShown = false;
            return;
        }

        // Its chassis; its VARIANT rows name each variant (1998's buttons), the one shown teal.
        const MCPurMechData& data = *shownData;
        _InfoName = MCCampaignMenu::VariantName(data.Name).Chassis;
        _InfoWhat = TonsAndClass(data.CurTonnage);
        _InfoPicture = MCCampaignMenu::Pictured(MCRmlArt::WholeUnitSource(true, data.NameIndex));
        _VariantRows = VariantsOf(*purMech, true);
        const int32_t internals = std::ranges::fold_left(data.CurInternalStructure, 0, std::plus<>());
        _Stats = {{"Tons", MCCampaignMenu::TonsText(static_cast<int32_t>(std::lround(data.CurTonnage)))},
                  {"Class", ClassWord(data.CurTonnage)},
                  {"Speed", std::format(SpeedFormat, data.MaxRunSpeed)},
                  {"Armor", GameWord(ArmorClassString(data.ArmorTonnage))},
                  {"Structure", GameWord(InternalClassString(internals))}};
        _Rated = true;
        _Rating = RatingPercent(data.BattleRating);

        if (data.Inventory != nullptr)
        {
            _Kit = KitOf(*data.Inventory);
        }

        // Its description without what its VARIANT row says.
        _Description = WithoutVariantSentence(MCBriefingText::Plain(data.Description));
        _InfoCost = MCGroupedPoints(data.Cost);
        _InfoNote = data.NumAvailable < 0 ? std::string() : std::format(InStoreFormat, data.NumAvailable);
        _CanDeal = MCStore::WhyNotBuy(*purMech) == MCStore::MCRefusal::None;
    }
    else if (const std::shared_ptr<MCPurPilotData> pilot = thing.StorePilot.lock(); pilot != nullptr)
    {
        _InfoName = pilot->Callsign;
        _InfoWhat = RankWord(pilot->Rank);
        _InfoPicture = PilotPicture(pilot->NameIndex);
        const std::array<char, MCLogWarrior::NumSkills> skills = {pilot->Piloting, pilot->Jumping, pilot->Sensors,
                                                                  pilot->Gunnery};

        _Stats = SkillStats(skills);

        _Description = MCBriefingText::Plain(pilot->Description);
        _InfoCost = MCGroupedPoints(pilot->Cost);
        _CanDeal = MCStore::WhyNotHire(*pilot) == MCStore::MCRefusal::None;
    }
    else if (const std::shared_ptr<MCPurVehicle> purVehicle = thing.StoreVehicle.lock(); purVehicle != nullptr)
    {
        const MCPurVehicleData& data = *purVehicle->Data;
        _InfoName = data.Name;
        _InfoWhat = MCCampaignMenu::TonsText(static_cast<int32_t>(std::lround(data.CurTonnage)));
        _InfoPicture = MCCampaignMenu::Pictured(MCRmlArt::WholeUnitSource(false, data.NameIndex));
        _Stats = {{"Speed", std::format(SpeedFormat, data.MaxMoveSpeed)},
                  {"Armor", GameWord(ArmorClassString(data.ArmorTonnage))}};

        if (data.Inventory != nullptr)
        {
            _Kit = KitOf(*data.Inventory);
        }

        _Description = MCBriefingText::Plain(data.Description);
        _InfoCost = MCGroupedPoints(data.Cost);
        _InfoNote = data.NumAvailable < 0 ? std::string() : std::format(InStoreFormat, data.NumAvailable);
        _CanDeal = MCStore::WhyNotBuy(*purVehicle) == MCStore::MCRefusal::None;
    }
    else if (const std::shared_ptr<MCLogInventoryItem> part = thing.Part.lock(); part != nullptr)
    {
        const MCMasterComponent& component = MasterComponentList[part->MasterID];
        const MCStore::MCComponentTexts texts = MCStore::ComponentTexts(part->MasterID);
        _InfoName = component.Name;
        _InfoWhat = PartWhat(part->MasterID);
        _InfoPicture = PartPicture(*part);
        _Stats = {
            {"Range", texts.Range}, {"Damage", texts.Damage}, {"Recycle", texts.Recycle}, {"Weight", texts.Weight}};
        _Description = MCBriefingText::Plain(part->Description);

        if (thing.Place == MCPlace::Store)
        {
            _InfoCost = MCGroupedPoints(component.ResourcePoints);
            _InfoNote = part->Count < 0 ? std::string() : std::format(InStoreFormat, part->Count);
            _CanDeal = MCStore::WhyNotBuy(*part) == MCStore::MCRefusal::None;
        }
        else
        {
            // A spare sells; a 'Mech's own (picked in its payload) doesn't.
            _DealWord = std::string(SellWord);
            _CanDeal = Sells(thing);

            if (thing.Place == MCPlace::Stock)
            {
                _InfoCost = MCGroupedPoints(MCStore::SalePrice(*part));
                _InfoNote = std::format("{} {}", part->Count, OwnedNote);
            }
        }
    }
    else if (const std::shared_ptr<MCLogWarrior> warrior = thing.Warrior.lock(); warrior != nullptr)
    {
        _InfoName = warrior->Callsign;
        _InfoWhat = RankWord(warrior->Rank);
        _InfoPicture = MCCampaignMenu::Portrait(MCCampaignMenu::PilotSource(warrior->Picture));

        _Stats = SkillStats(warrior->Skills);

        _Description = MCBriefingText::Plain(warrior->Description);
        _DealWord = std::string(SellWord);
        _CanDeal = Sells(thing);

        // A spare sells; one aboard a 'Mech doesn't (1998 sold from the INVENTORY's rows alone).
        if (_CanDeal)
        {
            _InfoCost = MCGroupedPoints(MCStore::SalePrice(*warrior));
        }
    }
    else if (const std::shared_ptr<MCLogPart> unit = thing.Unit.lock(); unit != nullptr)
    {
        MCCampaignMenu::MCVariantName name = UnitName(*unit);
        _InfoName = std::move(name.Chassis);
        _InfoLetter = std::move(name.Letter);
        _InfoWhat = TonsAndClass(unit->CurTonnage);
        _InfoPicture = MCCampaignMenu::Pictured(MCRmlArt::UnitSource(*unit));
        _DealWord = std::string(SellWord);
        _Rated = unit->PartType == 1;
        _Rating = RatingPercent(unit->BattleRating);

        if (unit->PartType == 1)
        {
            auto& mech = static_cast<MCLogMech&>(*unit);
            _Stats = {{"Tons", MCCampaignMenu::TonsText(static_cast<int32_t>(std::lround(mech.CurTonnage)))},
                      {"Class", ClassWord(mech.CurTonnage)},
                      {"Speed", std::format(SpeedFormat, mech.MaxRunSpeed)},
                      {"Armor", GameWord(ArmorClassString(mech.ArmorTonnage))}};
            _Kit = OwnedKitOf(*mech.Inventory);
        }

        // Only a stored unit sells (1998's inventory alone did), and none the mission needs.
        if (unit->Required)
        {
            _InfoNote = std::string(RequiredWhy);
        }
        else if (Sells(thing))
        {
            _InfoCost = MCGroupedPoints(unit->PartType == 1 ? MCStore::SalePrice(static_cast<MCLogMech&>(*unit))
                                                            : MCStore::SalePrice(static_cast<MCLogVehicle&>(*unit)));
            _CanDeal = true;
        }
    }
    else
    {
        _InfoShown = false;
    }
}

std::shared_ptr<MCLogMech> MCLogisticsTabs::WorkedMech() const
{
    const std::shared_ptr<MCLogPart> lab = _LabPart.lock();
    const std::shared_ptr<MCLogistics> logistics = GlobalLog();

    if (lab == nullptr || lab->PartType != 1 || logistics == nullptr || !In(logistics->ForceMechList->Mechs, *lab))
    {
        return nullptr;
    }

    return std::static_pointer_cast<MCLogMech>(lab);
}

void MCLogisticsTabs::FillLab()
{
    _LabKind = 0;
    _LabName.clear();
    _LabLetter.clear();
    _LabWhat.clear();
    _LabSpeed.clear();
    _LabRating = RatingShare(0);
    _LabPenalty = RatingShare(0);
    _LabPicture = MCCampaignScreen::NoPicture;
    _LabStored = false;
    _Repairs = false;
    _RefitAllPrice.clear();
    _HasPilot = false;
    _Seat = false;
    _Fits.clear();
    _FitThings.clear();
    _Skills.clear();

    const std::shared_ptr<MCLogPart> lab = _LabPart.lock();

    if (Purchasing() || lab == nullptr)
    {
        return;
    }

    const MCLogistics& logistics = *GlobalLog();
    MCCampaignMenu::MCVariantName name = UnitName(*lab);
    _LabName = std::move(name.Chassis);
    _LabLetter = std::move(name.Letter);
    _LabWhat = TonsAndClass(lab->CurTonnage);
    _LabPicture = MCCampaignMenu::Pictured(MCRmlArt::UnitSource(*lab));
    // A unit the INVENTORY stores says so, and goes into the force from here (INTO THE FORCE).
    _LabStored = In(logistics.MechList->Mechs, *lab) || In(logistics.VehicleList->Vehicles, *lab);

    if (_LabStored)
    {
        _LabWhat = std::format(WhatFormat, StoredWord, _LabWhat);
    }

    if (lab->PartType != 1)
    {
        // A vehicle: its outline coloured for damage, its tons and class, nothing else.
        _LabKind = 2;
        return;
    }

    auto& mech = static_cast<MCLogMech&>(*lab);
    const std::shared_ptr<MCLogMech> worked = WorkedMech();
    // A force 'Mech is worked on; a stored one is shown as it is (1998 never showed one in the lab). No repairs in a
    // match.
    _LabKind = worked != nullptr ? 1 : 3;
    _Repairs = worked != nullptr && MultiPlayer() == nullptr;
    _LabSpeed = std::format(SpeedFormat, mech.MaxRunSpeed);

    const int32_t armor = MCMechBay::Points(mech.Armor, false);
    const int32_t armorMost = MCMechBay::Points(mech.Armor, true);
    const int32_t structure = MCMechBay::Points(mech.Internals, false);
    const int32_t structureMost = MCMechBay::Points(mech.Internals, true);
    const std::shared_ptr<MCLogInventoryStat> engine = MCMechBay::EngineOf(mech);
    const int hits = engine != nullptr ? std::min<int>(engine->Hits, EngineLevels) : 0;
    const auto rest = [&mech](MCMechBay::MCKnob knob)
    {
        const int32_t cost = MCMechBay::RestCost(mech, knob);
        return cost > 0 ? Points(cost) : std::string();
    };

    _Armor = {.Now = std::format(OfFormat, armor, armorMost),
              .Cost = rest(MCMechBay::MCKnob::Armor),
              .Knob = MCMechBay::KnobAt(mech, MCMechBay::MCKnob::Armor)};
    _Structure = {.Now = std::format(OfFormat, structure, structureMost),
                  .Cost = rest(MCMechBay::MCKnob::Internal),
                  .Knob = MCMechBay::KnobAt(mech, MCMechBay::MCKnob::Internal)};
    _Engine = {.Now = hits == 0 ? std::string(WholeWord) : std::string(DamagedWord),
               .Cost = rest(MCMechBay::MCKnob::Engine),
               .Knob = EngineLevels - hits};
    const int32_t allCost = MCMechBay::RestCost(mech, MCMechBay::MCKnob::Armor) +
                            MCMechBay::RestCost(mech, MCMechBay::MCKnob::Internal) +
                            MCMechBay::RestCost(mech, MCMechBay::MCKnob::Engine);
    _RepairAllPrice = PriceLine(allCost);
    _CanRepairAll = MCMechBay::StructureDamaged(mech);

    // The MechWarrior aboard.
    if (worked != nullptr)
    {
        if (const std::shared_ptr<MCLogWarrior> warrior = AboardOf(logistics, mech); warrior != nullptr)
        {
            _HasPilot = true;
            _PilotName = warrior->Callsign;
            _PilotRank = RankWord(warrior->Rank);
            _PilotPicture = MCCampaignMenu::Pictured(MCCampaignMenu::PilotSource(warrior->Picture));
            _PilotHealth = static_cast<int>(std::clamp(std::round(warrior->Health), 0.0f, HealthPips));

            _Skills = SkillStats(warrior->Skills);
        }
    }

    // No MechWarrior aboard (a stored 'Mech never has one): the pilot's place an empty seat.
    _Seat = !_HasPilot;

    // COMBAT EFFECTIVENESS: 1998's battle rating bar (PaintBR) laid flat, filled to the 'Mech's rating of 18010; a
    // MechWarrior ranked under its weight class takes their modifier off the bar's top end, drawn red.
    const double rating = std::clamp(static_cast<double>(mech.BattleRating), 0.0, FullRating);
    const double taken =
        _HasPilot && mech.PilotModifier < 0 ? std::min(-static_cast<double>(mech.PilotModifier), rating) : 0.0;
    _LabRating = RatingShare(rating - taken);
    _LabPenalty = RatingShare(taken);

    // The payload: the weapons' weight against the free weight (1998's tonnage bar), each fitted copy a row.
    _PayloadNow = std::format("{:.1f}", mech.WeaponTonnage);
    _PayloadOf = std::format(PayloadOfFormat, mech.FreeTonnage);

    _Free = std::format(FreeFormat, std::max(mech.CurTonnage - mech.UsedTonnage, 0.0f));
    _CanRefit = false;

    // A match lists only the player's own 'Mechs' weapons (1998's ShowsInventory).
    if (MultiPlayer() != nullptr && worked == nullptr)
    {
        return;
    }

    // In 1998's order: the short-, medium- and long-range weapons, each by damage, lowest first, then the equipment.
    for (const MCMechBay::MCFittedCopy& fitted : MCMechBay::FittedCopies(mech))
    {
        const MCLogInventoryItem& item = *fitted.Item;
        const bool weapon = IsWeapon(ComponentForm(item.MasterID));
        _Fits.push_back({.Range = weapon ? MCStore::ComponentTexts(item.MasterID).Range : std::string(EquipmentWord),
                         .Name = item.Name,
                         .Tons = std::format(TonsFormat, MCMechBay::FittedTons(item.MasterID)),
                         .State = fitted.Copy->Hits != 0 ? std::string(DamagedWord) : std::string()});
        _FitThings.push_back(MCThing{
            .Part = fitted.Item, .ItemNum = static_cast<uint8_t>(fitted.Copy->ItemNum), .Place = MCPlace::Fitted});
    }

    _CanRefit = MCMechBay::ItemsDamaged(mech);

    // What the store's parts for REFIT ALL cost (the user's, 27 Nov), as REPAIR ALL says its price.
    if (_Repairs && _CanRefit)
    {
        _RefitAllPrice = PriceLine(MCMechBay::PlanRefit({worked}).Cost);
    }
}

void MCLogisticsTabs::FillDeal()
{
    _DealOpen = _Deal.has_value();

    if (!_Deal.has_value())
    {
        return;
    }

    const MCDeal& deal = *_Deal;
    const int64_t total = static_cast<int64_t>(deal.Each) * deal.Count;
    _DealTitle = std::string(deal.Sale ? SellWord : BuyWord);
    _DealEach = Points(deal.Each);
    _DealTotal = Points(static_cast<int32_t>(total));
    const int64_t left = deal.Sale ? ResourcePoints + total : ResourcePoints - total;
    _DealLeft = MCGroupedPoints(static_cast<int32_t>(std::clamp<int64_t>(left, 0, INT32_MAX)));
}

// The cards under the mouse and the keys

std::optional<std::pair<MCPlace, size_t>> MCLogisticsTabs::CardOf(MCOptionalRef<const Rml::Element> element)
{
    // Up RmlUi's tree from the element: a FORCE card's MechWarrior's photo is theirs, the rest of the card its 'Mech's.
    bool photo = false;

    for (const Rml::Element* at = element.has_value() ? &element->get() : nullptr; at != nullptr;
         at = at->GetParentNode())
    {
        const std::string& id = at->GetId();
        photo = photo || at->IsClassSet(PhotoClass);

        if (id == PilotId)
        {
            return std::pair{MCPlace::Pilot, size_t{0}};
        }

        if (const std::optional<size_t> index = MCCampaignMenu::NumberAfter(id, ForcePrefix);
            index.has_value() && photo)
        {
            return std::pair{MCPlace::Aboard, *index};
        }

        for (const auto& [prefix, place] :
             {std::pair{ForcePrefix, MCPlace::Force}, std::pair{StoredPrefix, MCPlace::Stored},
              std::pair{StorePrefix, MCPlace::Store}, std::pair{StockPrefix, MCPlace::Stock},
              std::pair{FitPrefix, MCPlace::Fitted}})
        {
            if (const std::optional<size_t> index = MCCampaignMenu::NumberAfter(id, prefix); index.has_value())
            {
                return std::pair{place, *index};
            }
        }
    }

    return std::nullopt;
}

std::optional<MCLogisticsTabs::MCSpot> MCLogisticsTabs::SpotAt(float x, float y) const
{
    const MCOptionalRef<Rml::ElementDocument> document = _Screen.Document();

    if (!document.has_value())
    {
        return std::nullopt;
    }

    // The cards first: a unit card is its group; then the columns' boxes.
    Rml::Element* under = _Screen.Layer().Context().GetElementAtPoint(Rml::Vector2f(x, y));

    if (const std::optional<std::pair<MCPlace, size_t>> card = CardOf(MCOptionalOf(under)); card.has_value())
    {
        switch (card->first)
        {
            case MCPlace::Pilot:
                return MCSpot{.Place = MCPlace::Fitted};
            case MCPlace::Aboard:
                return MCSpot{.Place = MCPlace::Force, .Card = card->second};
            default:
                return MCSpot{.Place = card->first, .Card = card->second};
        }
    }

    // The INVENTORY's column is its MECHS' while they show, else its goods'.
    const MCPlace inventory = StocksUnits() ? MCPlace::Stored : MCPlace::Stock;

    for (const auto& [id, place] :
         {std::pair{UnitsId, MCPlace::Force}, std::pair{StoreId, MCPlace::Store}, std::pair{InfoId, MCPlace::Store},
          std::pair{LabId, MCPlace::Fitted}, std::pair{InventoryId, inventory}})
    {
        Rml::Element* column = document->get().GetElementById(std::string(id));

        if (column == nullptr || !column->IsVisible(true))
        {
            continue;
        }

        const Rml::Vector2f corner = column->GetAbsoluteOffset(Rml::BoxArea::Border);
        const Rml::Vector2f size = column->GetBox().GetSize(Rml::BoxArea::Border);

        if (x >= corner.x && x < corner.x + size.x && y >= corner.y && y < corner.y + size.y)
        {
            return MCSpot{.Place = place};
        }
    }

    return std::nullopt;
}

MCLogisticsTabs::MCThing MCLogisticsTabs::Now(const MCThing& thing)
{
    const std::shared_ptr<MCLogistics> logistics = GlobalLog();

    if (logistics == nullptr || thing.Place == MCPlace::Store)
    {
        return thing;
    }

    MCThing now = thing;

    if (const std::shared_ptr<MCLogPart> unit = thing.Unit.lock();
        unit != nullptr && (thing.Place == MCPlace::Force || thing.Place == MCPlace::Stored))
    {
        const bool mech = unit->PartType == 1;

        if (mech ? In(logistics->ForceMechList->Mechs, *unit) : In(logistics->ForceVehicleList->Vehicles, *unit))
        {
            now.Place = MCPlace::Force;
        }
        else if (mech ? In(logistics->MechList->Mechs, *unit) : In(logistics->VehicleList->Vehicles, *unit))
        {
            now.Place = MCPlace::Stored;
        }
    }
    else if (const std::shared_ptr<MCLogWarrior> warrior = thing.Warrior.lock(); warrior != nullptr)
    {
        // A MechWarrior picked among the spares that the 'MECH BAY has since put aboard a 'Mech is its: aboard.
        now.Place = In(logistics->WarriorList->Warriors, *warrior) ? MCPlace::Stock : MCPlace::Aboard;
    }
    else if (const std::shared_ptr<MCLogInventoryItem> part = thing.Part.lock(); part != nullptr)
    {
        // A spare part, or a 'Mech's own item (the 'MECH BAY's payload: picked there, it stays the 'Mech's).
        now.Place = In(logistics->ComponentInventory->Items, *part) ? MCPlace::Stock : MCPlace::Fitted;
    }

    return now;
}

bool MCLogisticsTabs::Sells(const MCThing& now, int32_t count)
{
    // As 1998's INVENTORY rows alone sold: a stored unit the mission doesn't need, a MechWarrior no 'Mech carries, a
    // spare part with the copies left.
    if (const std::shared_ptr<MCLogPart> unit = now.Unit.lock(); unit != nullptr)
    {
        return now.Place == MCPlace::Stored && !unit->Required;
    }

    if (!now.Warrior.expired())
    {
        return now.Place == MCPlace::Stock;
    }

    if (const std::shared_ptr<MCLogInventoryItem> part = now.Part.lock(); part != nullptr)
    {
        return now.Place == MCPlace::Stock && part->Count >= count;
    }

    return false;
}

std::optional<MCLogisticsTabs::MCThing> MCLogisticsTabs::ThingAt(MCPlace place, size_t index) const
{
    const auto from = [index](const std::vector<MCThing>& things) -> std::optional<MCThing>
    { return index < things.size() ? std::optional(things[index]) : std::nullopt; };

    switch (place)
    {
        case MCPlace::Force:
            return from(_ForceThings);
        case MCPlace::Stored:
            return from(_StoredThings);
        case MCPlace::Store:
            return from(_StoreThings);
        case MCPlace::Stock:
            return from(_StockThings);
        case MCPlace::Fitted:
            return from(_FitThings);
        case MCPlace::Pilot:
            return _HasPilot ? std::optional(MCThing{.Unit = _LabPart, .Place = MCPlace::Pilot}) : std::nullopt;
        case MCPlace::Aboard:
            return index < _Force.size() && _Force[index].Piloted ? from(_ForceThings) : std::nullopt;
    }

    return std::nullopt;
}

std::shared_ptr<MCLogPart> MCLogisticsTabs::UnitAt(MCPlace place, size_t index) const
{
    const std::optional<MCThing> thing = ThingAt(place, index);
    return thing.has_value() ? thing->Unit.lock() : nullptr;
}

void MCLogisticsTabs::OnMouse(Rml::Event& event)
{
    const auto x = event.GetParameter<float>("mouse_x", 0.0f);
    const auto y = event.GetParameter<float>("mouse_y", 0.0f);
    const int button = event.GetParameter<int>("button", LeftButton);

    // The deal window takes the mouse: its own buttons are its clicks.
    if (_Deal.has_value())
    {
        return;
    }

    switch (event.GetId())
    {
        case Rml::EventId::Mousemove:
        {
            if (_Hold.has_value())
            {
                if (!_Hold->Dragging && std::hypot(x - _Hold->StartX, y - _Hold->StartY) >= DragPixels)
                {
                    _Hold->Dragging = true;
                    PlayLogSound(PickedSound);
                    using MCGoods = MCOptionalRef<const std::vector<MCGood>>;
                    const MCGoods goods = _Hold->From == MCPlace::Store   ? MCGoods(_Store)
                                          : _Hold->From == MCPlace::Stock ? MCGoods(_StockGoods)
                                                                          : std::nullopt;
                    MCGood lifted;

                    if (goods.has_value() && _Hold->Index < goods->get().size())
                    {
                        lifted = goods->get()[_Hold->Index];
                    }
                    else if (const std::vector<MCCampaignScreen::MCCard>& cards =
                                 _Hold->From == MCPlace::Force ? _Force : _Stored;
                             (_Hold->From == MCPlace::Force || _Hold->From == MCPlace::Stored) &&
                             _Hold->Index < cards.size())
                    {
                        const MCCampaignScreen::MCCard& card = cards[_Hold->Index];
                        // Its first line as its card's: a callsign, or a 'Mech's chassis with its variant's letter.
                        lifted = {.Picture = card.Outline,
                                  .Who = card.Who.empty() ? card.What : card.Who,
                                  .What = card.Tons,
                                  .Letter = card.Unpiloted ? card.Letter : std::string()};
                    }
                    else if (_Hold->From == MCPlace::Fitted && _Hold->Index < _Fits.size())
                    {
                        lifted = {.Who = _Fits[_Hold->Index].Name, .What = _Fits[_Hold->Index].Tons};
                    }
                    else if (_Hold->From == MCPlace::Pilot)
                    {
                        lifted = {.Picture = _PilotPicture, .Who = _PilotName, .What = _PilotRank};
                    }
                    else if (const std::shared_ptr<MCLogMech> mech = PilotSource(_Hold->From, _Hold->Index);
                             mech != nullptr)
                    {
                        // A FORCE card's photo: their MechWarrior, not the 'Mech.
                        if (const std::shared_ptr<MCLogWarrior> warrior = AboardOf(*GlobalLog(), *mech);
                            warrior != nullptr)
                        {
                            lifted = {.Picture = _Force[_Hold->Index].Pilot,
                                      .Who = warrior->Callsign,
                                      .What = RankWord(warrior->Rank)};
                        }
                    }

                    lifted.Picked = false;
                    lifted.Off = false;
                    lifted.Long = LongName(lifted);
                    _Lifted = {lifted};
                }

                if (_Hold->Dragging)
                {
                    _LiftedLeft = std::format("{:.0f}px", x + LiftedOffset);
                    _LiftedTop = std::format("{:.0f}px", y + LiftedOffset);

                    if (const std::optional<size_t> landing = LandingAt(x, y); landing != _Landing)
                    {
                        _Landing = landing;
                        FillUnits();
                    }

                    Changed();
                }

                return;
            }

            // PURCHASING's details: what is under the pointer.
            if (!Purchasing())
            {
                return;
            }

            const std::optional<std::pair<MCPlace, size_t>> card = CardOf(MCOptionalOf(event.GetTargetElement()));
            const std::optional<MCThing> over = card.has_value() ? ThingAt(card->first, card->second) : std::nullopt;

            if (over.has_value() != _Hovered.has_value() || (over.has_value() && !over->Same(*_Hovered)))
            {
                _Hovered = over;
                FillDetails();
                Changed();
            }

            return;
        }
        case Rml::EventId::Mouseup:
        {
            if (button != LeftButton || !_Hold.has_value())
            {
                return;
            }

            const MCHold hold = *_Hold;
            _Hold.reset();
            _Landing.reset();
            _Lifted.clear();

            if (hold.Dragging)
            {
                const std::optional<MCSpot> spot = SpotAt(x, y);
                Drop(hold.From, hold.Index, spot.has_value() ? std::optional(spot->Place) : std::nullopt,
                     spot.has_value() ? spot->Card : std::nullopt);
            }
            else
            {
                Pick(hold.From, hold.Index);
            }

            Changed();
            return;
        }
        case Rml::EventId::Mousedown:
        {
            const std::optional<std::pair<MCPlace, size_t>> card = CardOf(MCOptionalOf(event.GetTargetElement()));

            if (!card.has_value())
            {
                return;
            }

            if (button == RightButton)
            {
                Send(card->first, card->second);
            }
            else if (button == LeftButton)
            {
                _Hold = MCHold{.From = card->first, .Index = card->second, .StartX = x, .StartY = y};
            }

            return;
        }
        default:
            return;
    }
}

bool MCLogisticsTabs::OnKey(int key, MCOptionalRef<const Rml::Element> focus)
{
    if (_Deal.has_value())
    {
        switch (key)
        {
            case Rml::Input::KI_LEFT:
            case Rml::Input::KI_RIGHT:
            {
                // 1998's arrows: a click, or the refusal at an end.
                const int count = _Deal->Count + (key == Rml::Input::KI_LEFT ? -1 : 1);

                if (count < 1 || count > _DealCountMost)
                {
                    PlayLogSound(RefusedSound);
                    return true;
                }

                PlayLogSound(ClickSound);
                DealCount(count);

                if (const MCOptionalRef<Rml::ElementDocument> document = _Screen.Document(); document.has_value())
                {
                    if (Rml::Element* stepper = document->get().GetElementById(DealCountId); stepper != nullptr)
                    {
                        MCRmlKit::SetChoice(*stepper, count - 1);
                    }
                }

                return true;
            }
            case Rml::Input::KI_RETURN:
            case Rml::Input::KI_NUMPADENTER:
            {
                if (focus.has_value() && focus->get().GetId() == DealCancelId)
                {
                    DealCancel();
                }
                else
                {
                    DealConfirm();
                }

                return true;
            }
            case Rml::Input::KI_TAB:
            case Rml::Input::KI_ESCAPE:
                return false;
            default:
                // Nothing behind the window takes a key (Q and E's tabs, the cards).
                return true;
        }
    }

    const std::optional<std::pair<MCPlace, size_t>> card = CardOf(focus);
    const std::string focusId = focus.has_value() ? focus->get().GetId() : std::string();

    // A repair slider with the focus: Left and Right move it a step, as 1998's knob a pixel.
    for (const auto& [id, knob] :
         {std::pair{"armor", MCMechBay::MCKnob::Armor}, std::pair{"structure", MCMechBay::MCKnob::Internal},
          std::pair{"engine", MCMechBay::MCKnob::Engine}})
    {
        if (focusId == id && (key == Rml::Input::KI_LEFT || key == Rml::Input::KI_RIGHT))
        {
            const MCRepair& repair = knob == MCMechBay::MCKnob::Armor      ? _Armor
                                     : knob == MCMechBay::MCKnob::Internal ? _Structure
                                                                           : _Engine;
            MoveSlider(knob, repair.Knob + (key == Rml::Input::KI_LEFT ? -1 : 1));
            return true;
        }
    }

    if (!card.has_value())
    {
        return false;
    }

    switch (key)
    {
        case Rml::Input::KI_RETURN:
        case Rml::Input::KI_NUMPADENTER:
        {
            Send(card->first, card->second);
            return true;
        }
        case Rml::Input::KI_SPACE:
        {
            Pick(card->first, card->second);
            return true;
        }
        default:
            return false;
    }
}

bool MCLogisticsTabs::Back()
{
    if (_Deal.has_value())
    {
        DealCancel();
        return true;
    }

    if (_Hold.has_value())
    {
        _Hold.reset();
        _Lifted.clear();

        if (std::exchange(_Landing, std::nullopt).has_value())
        {
            FillUnits();
        }

        Changed();
        return true;
    }

    return false;
}

// The moves

void MCLogisticsTabs::StartAtMechs()
{
    _Kind = static_cast<int>(MCKind::Mechs);
    _Picked.reset();
    _Hovered.reset();
    _Fingerprint = 0;
}

void MCLogisticsTabs::ChooseKind(MCKind kind)
{
    _Kind = static_cast<int>(kind);
    _Picked.reset();
    _Hovered.reset();
    _Fingerprint = 0;
    Fill();
}

void MCLogisticsTabs::ChooseStock(MCStock stock)
{
    if (stock == Shelf())
    {
        return;
    }

    // One choice on both tabs, the store's kind (the user's, 27 Nov). PURCHASING's switch changes what the store
    // shows, so nothing stays picked there; the 'MECH BAY's leaves the lab and the details as they are.
    const MCKind kind = stock == MCStock::MechWarriors ? MCKind::MechWarriors
                        : stock == MCStock::Components ? MCKind::Components
                        : stock == MCStock::Vehicles   ? MCKind::Vehicles
                                                       : MCKind::Mechs;

    if (Purchasing())
    {
        ChooseKind(kind);
        return;
    }

    _Kind = static_cast<int>(kind);
    _Fingerprint = 0;
    Fill();
}

void MCLogisticsTabs::ChooseVariant(int variant)
{
    // 1998's variant buttons (the details' VARIANT rows): the store mech shows (and sells) the variant chosen, with
    // 1998's click when it changes; one none are left of shows too, as 1998's button did.
    const std::optional<MCThing>& shown = _Hovered.has_value() ? _Hovered : _Picked;
    const std::shared_ptr<MCPurMech> purMech = shown.has_value() ? shown->StoreMech.lock() : nullptr;

    if (purMech == nullptr || variant < 0 || static_cast<size_t>(variant) >= purMech->Variants.size() ||
        purMech->Variants[static_cast<size_t>(variant)] == nullptr)
    {
        return;
    }

    if (purMech->CurVariant != variant)
    {
        PlayLogSound(ClickSound);
    }

    purMech->CurVariant = variant;
    _Fingerprint = 0;
    Fill();
}

void MCLogisticsTabs::Pick(MCPlace place, size_t index)
{
    const std::optional<MCThing> thing = ThingAt(place, index);

    if (!thing.has_value())
    {
        return;
    }

    if (Purchasing())
    {
        _Picked = thing;
        _Hovered.reset();
    }
    else if (const std::shared_ptr<MCLogPart> unit = thing->Unit.lock();
             unit != nullptr && (place == MCPlace::Force || place == MCPlace::Stored || place == MCPlace::Aboard))
    {
        // The 'MECH BAY: the unit into the lab, its knobs where it arrived.
        PlayLogSound(PlacedSound);
        _LabPart = unit;

        if (unit->PartType == 1)
        {
            _Knobs = MCMechBay::KnobsOf(static_cast<const MCLogMech&>(*unit));
        }
    }
    else
    {
        _Picked = thing;
    }

    _Fingerprint = 0;
    Fill();
}

void MCLogisticsTabs::Send(MCPlace place, size_t index)
{
    const std::optional<MCThing> thing = ThingAt(place, index);

    if (!thing.has_value())
    {
        return;
    }

    switch (place)
    {
        case MCPlace::Force:
        case MCPlace::Stored:
        {
            // PURCHASING: a stored unit's sale, as a store card's purchase; the 'MECH BAY: in or out of the force.
            if (Purchasing())
            {
                OfferDeal(*thing);
            }
            else
            {
                MoveUnit(*thing);
            }

            break;
        }
        case MCPlace::Store:
            OfferDeal(*thing);
            break;
        case MCPlace::Stock:
        {
            if (Purchasing())
            {
                OfferDeal(*thing);
            }
            else if (const std::shared_ptr<MCLogInventoryItem> part = thing->Part.lock(); part != nullptr)
            {
                FitPart(*part);
            }
            else if (const std::shared_ptr<MCLogWarrior> warrior = thing->Warrior.lock(); warrior != nullptr)
            {
                // Into the lab's 'Mech.
                if (const std::shared_ptr<MCLogMech> mech = WorkedMech(); mech != nullptr)
                {
                    BoardPilot(*warrior, *mech);
                }
                else
                {
                    PlayLogSound(RefusedSound);
                }
            }

            break;
        }
        case MCPlace::Fitted:
            TakeOutPart(index);
            break;
        case MCPlace::Pilot:
        case MCPlace::Aboard:
        {
            // The lab's MechWarrior, or a FORCE card's by their photo, out to the INVENTORY.
            if (const std::shared_ptr<MCLogMech> mech = PilotSource(place, index); mech != nullptr)
            {
                PilotLeaves(*mech);
            }

            break;
        }
    }

    _Fingerprint = 0;
    Fill();
}

void MCLogisticsTabs::Drop(MCPlace from, size_t index, std::optional<MCPlace> onto, std::optional<size_t> card)
{
    const std::optional<MCThing> thing = ThingAt(from, index);

    if (!thing.has_value())
    {
        return;
    }

    // The INVENTORY's column, whichever of its lists shows.
    const bool inventory = onto == MCPlace::Stored || onto == MCPlace::Stock;
    // The 'Mech a MechWarrior let go there boards (the user's, 26 Nov): a FORCE card's, or the lab's.
    const std::shared_ptr<MCLogMech> boarded = Purchasing()                                 ? nullptr
                                               : onto == MCPlace::Force && card.has_value() ? ForceMechAt(*card)
                                               : onto == MCPlace::Fitted                    ? WorkedMech()
                                                                                            : nullptr;
    const std::shared_ptr<MCLogMech> source = PilotSource(from, index);
    const std::shared_ptr<MCLogWarrior> spare = from == MCPlace::Stock ? thing->Warrior.lock() : nullptr;

    // Where each card goes (anywhere else, it goes back where it was).
    if ((from == MCPlace::Force && inventory) || (from == MCPlace::Stored && onto == MCPlace::Force))
    {
        MoveUnit(*thing);
    }
    else if ((from == MCPlace::Stored || from == MCPlace::Stock) && Purchasing() && onto == MCPlace::Store)
    {
        OfferDeal(*thing);
    }
    else if (from == MCPlace::Store && inventory)
    {
        OfferDeal(*thing);
    }
    else if (from == MCPlace::Stock && !Purchasing() && onto == MCPlace::Fitted)
    {
        Send(from, index);
    }
    else if ((from == MCPlace::Fitted || from == MCPlace::Pilot || from == MCPlace::Aboard) && inventory)
    {
        Send(from, index);
    }
    else if (spare != nullptr && !Purchasing() && onto == MCPlace::Force)
    {
        // An INVENTORY MechWarrior onto a FORCE card: aboard it (its MechWarrior, if any, to the INVENTORY).
        if (boarded != nullptr)
        {
            BoardPilot(*spare, *boarded);
        }
        else
        {
            PlayLogSound(RefusedSound);
        }
    }
    else if (source != nullptr && boarded != nullptr && boarded != source)
    {
        // The lab's MechWarrior, or a FORCE card's by their photo, into another 'Mech (the one aboard to the INVENTORY).
        MovePilot(*source, *boarded);
    }
    else
    {
        // Back where it came from: a card on its own place, a photo on its own card.
        const bool back = onto == from || (from == MCPlace::Aboard && onto == MCPlace::Force && card == index) ||
                          (from == MCPlace::Pilot && boarded != nullptr && boarded == source);
        PlayLogSound(back ? PlacedSound : RefusedSound);
    }

    _Fingerprint = 0;
    Fill();
}

void MCLogisticsTabs::MoveUnit(const MCThing& thing)
{
    const std::shared_ptr<MCLogPart> unit = thing.Unit.lock();

    if (unit == nullptr)
    {
        return;
    }

    if (thing.Place == MCPlace::Force)
    {
        OutOfForce(*unit);
    }
    else if (IntoForce(*unit))
    {
        // Into the lab, its knobs where it arrived, to be worked on.
        _LabPart = unit;

        if (unit->PartType == 1)
        {
            _Knobs = MCMechBay::KnobsOf(static_cast<const MCLogMech&>(*unit));
        }
    }
}

void MCLogisticsTabs::IntoTheForce()
{
    const std::shared_ptr<MCLogPart> lab = _LabPart.lock();

    if (lab == nullptr || !_LabStored)
    {
        return;
    }

    MoveUnit(MCThing{.Unit = lab, .Place = MCPlace::Stored});
    _Fingerprint = 0;
    Fill();
}

bool MCLogisticsTabs::IntoForce(MCLogPart& unit)
{
    PlayLogSound(PickedSound);
    const bool joined = unit.PartType == 1 ? MCMechBay::JoinForce(static_cast<MCLogMech&>(unit))
                                           : MCMechBay::JoinForce(static_cast<MCLogVehicle&>(unit));

    if (!joined)
    {
        PlayLogSound(RefusedSound);
        ShowLogMessage(ForceFullMessage);
    }
    else
    {
        PlayLogSound(PlacedSound);
    }

    if (unit.PartType == 1)
    {
        GlobalLog()->NumberMechs();
    }
    else
    {
        GlobalLog()->NumberVehicles();
    }

    return joined;
}

void MCLogisticsTabs::OutOfForce(MCLogPart& unit)
{
    PlayLogSound(PlacedSound);

    if (unit.PartType == 1)
    {
        auto& mech = static_cast<MCLogMech&>(unit);
        MCMechBay::OutOfDrop(mech);

        if (MCMechBay::LeaveForce(mech))
        {
            GlobalLog()->NumberPilots();
        }

        GlobalLog()->NumberMechs();
        return;
    }

    MCMechBay::LeaveForce(static_cast<MCLogVehicle&>(unit));
    GlobalLog()->NumberVehicles();
}

void MCLogisticsTabs::FitPart(MCLogInventoryItem& part)
{
    const std::shared_ptr<MCLogMech> mech = WorkedMech();
    const MCMechBay::MCFit why =
        MCMechBay::WhyNotFit(part.MasterID, MCMechBay::FittedTons(part.MasterID),
                             mech != nullptr ? MCOptionalRef<const MCLogMech>(std::cref(*mech)) : std::nullopt);

    if (mech == nullptr || why != MCMechBay::MCFit::None || part.Count <= 0)
    {
        PlayLogSound(RefusedSound);
        return;
    }

    // 1998's pick-up takes one copy off the row (the last one's row goes); its drop on the 'Mech fits it, or gives it
    // back.
    PlayLogSound(PickedSound);

    if (--part.Count == 0)
    {
        GlobalLog()->ReIndexInventory();
    }

    if (!MCMechBay::Fit(*mech, part.MasterID))
    {
        ShowLogMessage(TooHeavyMessage);
        ++part.Count;
        GlobalLog()->ReIndexInventory();
        PlayLogSound(RefusedSound);
        return;
    }

    PlayLogSound(PlacedSound);
}

void MCLogisticsTabs::TakeOutPart(size_t fitted)
{
    const std::shared_ptr<MCLogMech> mech = WorkedMech();
    const std::optional<MCThing> thing = ThingAt(MCPlace::Fitted, fitted);
    const std::shared_ptr<MCLogInventoryItem> item = thing.has_value() ? thing->Part.lock() : nullptr;

    if (mech == nullptr || item == nullptr)
    {
        PlayLogSound(RefusedSound);
        return;
    }

    PlayLogSound(PickedSound);
    const std::optional<MCMechBay::MCTaken> taken = MCMechBay::TakeOut(*mech, *item, thing->ItemNum);

    if (!taken.has_value())
    {
        return;
    }

    // Into the component inventory (a damaged part is thrown away): a spare back from none gets its row again.
    MCMechBay::OutOfDrop(*mech);
    PlayLogSound(PlacedSound);
    std::shared_ptr<MCLogInventoryItem> spare;

    if (MCMechBay::ToSpares(*taken, spare) == MCMechBay::MCSpareRow::Listed)
    {
        GlobalLog()->ReIndexInventory();
    }
}

void MCLogisticsTabs::BoardPilot(MCLogWarrior& warrior, MCLogMech& mech)
{
    if (!MCMechBay::CanBoard(mech))
    {
        PlayLogSound(RefusedSound);
        return;
    }

    // 1998's pick-up assigns the MechWarrior; its drop on the 'Mech boards it. One aboard goes back to the INVENTORY
    // first (1998 took only an empty 'Mech: its pilot was dragged off before).
    PlayLogSound(PickedSound);

    if (mech.PilotIndex >= 0 && MCMechBay::PilotOut(mech) != nullptr)
    {
        GlobalLog()->NumberPilots();
    }

    MCMechBay::Assign(warrior);
    MCMechBay::Board(warrior, mech, mech.SlotIndex);
    GlobalLog()->NumberPilots();
    SoundSystem()->PlayPilotSpeech(warrior.PilotAudio, PilotSpeech);
}

void MCLogisticsTabs::PilotLeaves(MCLogMech& mech)
{
    // 1998's pilot spot lifts only a 'Mech's own MechWarrior (MCMechRepairBlock: PilotIndex checked first).
    if (mech.PilotIndex < 0)
    {
        return;
    }

    PlayLogSound(PickedSound);

    if (const std::shared_ptr<MCLogWarrior> pilot = MCMechBay::PilotOut(mech); pilot != nullptr)
    {
        GlobalLog()->NumberPilots();
        SoundSystem()->PlayPilotSpeech(pilot->PilotAudio, PilotSpeech);
    }
}

void MCLogisticsTabs::MovePilot(MCLogMech& from, MCLogMech& to)
{
    // Port-only (the user's, 26 Nov): out of one 'Mech to the INVENTORY, as 1998's drag onto it, then aboard the other,
    // as an INVENTORY card's drag onto it; nothing moves unless both may (the other a 'Mech of the player's own).
    if (&from == &to || from.PilotIndex < 0 || !MCMechBay::CanBoard(from) || !MCMechBay::CanBoard(to))
    {
        PlayLogSound(RefusedSound);
        return;
    }

    const std::shared_ptr<MCLogWarrior> pilot = MCMechBay::PilotOut(from);

    if (pilot == nullptr)
    {
        PlayLogSound(RefusedSound);
        return;
    }

    GlobalLog()->NumberPilots();
    BoardPilot(*pilot, to);
}

std::shared_ptr<MCLogMech> MCLogisticsTabs::ForceMechAt(size_t index) const
{
    const std::shared_ptr<MCLogPart> unit = index < _ForceThings.size() ? _ForceThings[index].Unit.lock() : nullptr;
    const std::shared_ptr<MCLogistics> logistics = GlobalLog();

    if (unit == nullptr || unit->PartType != 1 || logistics == nullptr || !In(logistics->ForceMechList->Mechs, *unit))
    {
        return nullptr;
    }

    return std::static_pointer_cast<MCLogMech>(unit);
}

std::shared_ptr<MCLogMech> MCLogisticsTabs::PilotSource(MCPlace from, size_t index) const
{
    switch (from)
    {
        case MCPlace::Pilot:
            return WorkedMech();
        case MCPlace::Aboard:
            return ForceMechAt(index);
        default:
            return nullptr;
    }
}

std::optional<size_t> MCLogisticsTabs::LandingAt(float x, float y) const
{
    if (!_Hold.has_value() || Purchasing())
    {
        return std::nullopt;
    }

    // Only a MechWarrior lands on a FORCE card: an INVENTORY card's, the lab's, or a FORCE card's photo's.
    const std::optional<MCThing> held = ThingAt(_Hold->From, _Hold->Index);
    const std::shared_ptr<MCLogMech> source = PilotSource(_Hold->From, _Hold->Index);
    const bool warrior = (held.has_value() && !held->Warrior.expired()) || source != nullptr;
    const std::optional<MCSpot> spot = warrior ? SpotAt(x, y) : std::nullopt;

    if (!spot.has_value() || spot->Place != MCPlace::Force || !spot->Card.has_value())
    {
        return std::nullopt;
    }

    const std::shared_ptr<MCLogMech> mech = ForceMechAt(*spot->Card);
    return mech != nullptr && mech != source && MCMechBay::CanBoard(*mech) ? spot->Card : std::nullopt;
}

void MCLogisticsTabs::MoveSlider(MCMechBay::MCKnob knob, int position)
{
    const std::shared_ptr<MCLogMech> mech = WorkedMech();

    if (mech == nullptr || !_Repairs)
    {
        return;
    }

    // The engine's slider counts levels (3 whole); 1998's knob is the place of that level.
    const int32_t place =
        knob == MCMechBay::MCKnob::Engine
            ? MCMechBay::EngineKnob(static_cast<uint8_t>(EngineLevels - std::clamp(position, 0, EngineLevels)))
            : std::clamp<int32_t>(position, MCMechBay::KnobLeft, MCMechBay::KnobRight);

    if (place == MCMechBay::KnobAt(*mech, knob))
    {
        return;
    }

    MCMechBay::OutOfDrop(*mech);

    if (!MCMechBay::MoveKnob(*mech, _Knobs, knob, place).has_value())
    {
        PlayLogSound(RefusedSound);
    }

    _Fingerprint = 0;
    Fill();
}

void MCLogisticsTabs::RepairAll()
{
    const std::shared_ptr<MCLogMech> mech = WorkedMech();

    if (mech == nullptr || !_Repairs || !MCMechBay::StructureDamaged(*mech))
    {
        return;
    }

    MCMechBay::OutOfDrop(*mech);
    PlayLogSound(PickedSound);

    if (MCMechBay::RepairAll(*mech))
    {
        ShowLogMessage(ShortOfPointsMessage);
        PlayLogSound(RefusedSound);
    }

    _Fingerprint = 0;
    Fill();
}

void MCLogisticsTabs::FillForceRepair()
{
    _ForceRepairs = !Purchasing() && MultiPlayer() == nullptr;
    _CanRepairForce = false;
    _CanRefitForce = false;
    int32_t cost = 0;
    int32_t refitCost = 0;

    // What each force 'Mech's REPAIR ALL would cost, as its label says.
    if (_ForceRepairs)
    {
        for (const std::shared_ptr<MCLogMech>& mech : GlobalLog()->ForceMechList->Mechs)
        {
            if (mech->LocalPart != 0 && MCMechBay::StructureDamaged(*mech))
            {
                _CanRepairForce = true;
                cost += MCMechBay::RestCost(*mech, MCMechBay::MCKnob::Armor) +
                        MCMechBay::RestCost(*mech, MCMechBay::MCKnob::Internal) +
                        MCMechBay::RestCost(*mech, MCMechBay::MCKnob::Engine);
            }
        }

        // And what REFIT FORCE's parts from the store would cost.
        const std::vector<std::shared_ptr<MCLogMech>> refitted = ForceToRefit();
        _CanRefitForce = !refitted.empty();
        refitCost = _CanRefitForce ? MCMechBay::PlanRefit(refitted).Cost : 0;
    }

    _RepairForcePrice = PriceLine(cost);
    _RefitForcePrice = PriceLine(refitCost);
}

void MCLogisticsTabs::RepairForce()
{
    if (!_ForceRepairs || !_CanRepairForce)
    {
        return;
    }

    // Each damaged force 'Mech's REPAIR ALL in the force's order (each out of the drop, as its own), until the points
    // run short: then 1998's message once, as REPAIR ALL's, and the rest left as they are.
    PlayLogSound(PickedSound);
    const std::vector<std::shared_ptr<MCLogMech>> force = GlobalLog()->ForceMechList->Mechs;

    for (const std::shared_ptr<MCLogMech>& mech : force)
    {
        if (mech->LocalPart == 0 || !MCMechBay::StructureDamaged(*mech))
        {
            continue;
        }

        MCMechBay::OutOfDrop(*mech);

        if (MCMechBay::RepairAll(*mech))
        {
            ShowLogMessage(ShortOfPointsMessage);
            PlayLogSound(RefusedSound);
            break;
        }
    }

    _Fingerprint = 0;
    Fill();
}

void MCLogisticsTabs::RefitAll()
{
    const std::shared_ptr<MCLogMech> mech = WorkedMech();

    // Only with a weapon, equipment or jammer damaged, as 1998's button (its CanRepairItems): otherwise nothing, the
    // mech left in the drop.
    if (mech == nullptr || !_Repairs || !MCMechBay::ItemsDamaged(*mech))
    {
        return;
    }

    Refit({mech}, std::format(RefitMechHeadingFormat, MechName(*mech)), false);
}

void MCLogisticsTabs::RefitForce()
{
    if (!_ForceRepairs || !_CanRefitForce)
    {
        return;
    }

    Refit(ForceToRefit(), std::string(RefitForceHeading), true);
}

std::string MCLogisticsTabs::MechName(const MCLogMech& mech) const
{
    const MCCampaignScreen::MCCard card = _Screen.UnitCard(mech, -1);
    return card.Who.empty() ? card.What : card.Who;
}

void MCLogisticsTabs::Refit(const std::vector<std::shared_ptr<MCLogMech>>& mechs, const std::string& heading,
                            bool force)
{
    const MCMechBay::MCRefitPlan plan = MCMechBay::PlanRefit(mechs);

    if (!plan.Damaged)
    {
        return;
    }

    PlayLogSound(PickedSound);

    // The resource points don't pay for the store's parts: the spares alone, then 1998's question (the user's, 27 Nov).
    if (plan.Cost > ResourcePoints)
    {
        RefitFromSpares(mechs, heading, plan.Cost, force);
        return;
    }

    // Nothing to buy and nothing coming off: refitted at once, no window (the user's).
    if (plan.Cost == 0 && plan.Drops.empty())
    {
        static_cast<void>(RefitEach(mechs, false));
        _Fingerprint = 0;
        Fill();
        return;
    }

    // The price, then what comes off, each 'Mech's on its own line for the force (the user's, 27 Nov: "a price then an
    // itemized list of what mechs would drop components because they aren't available in the store").
    std::vector<std::string> said;

    if (plan.Cost > 0)
    {
        size_t parts = 0;

        for (const MCMechBay::MCRefitBuy& buy : plan.Buys)
        {
            parts += static_cast<size_t>(buy.Count);
        }

        said.push_back(std::format(RefitBuyFormat, CountText(parts, PartWord, PartsWord), MCGroupedPoints(plan.Cost)));
    }

    if (!plan.Drops.empty())
    {
        std::vector<std::string> drops{std::string(RefitDropsHead)};

        for (const MCMechBay::MCRefitDrop& drop : plan.Drops)
        {
            drops.push_back(force
                                ? std::format(RefitDropFormat, MechName(*drop.Mech), Counted(drop.Parts, ListSeparator))
                                : Counted(drop.Parts, "\n"));
        }

        said.push_back(Joined(drops, "\n"));
    }

    MCRmlDialogs::Show(MCRmlDialog::MCSay{.Heading = heading,
                                          .Text = Joined(said, "\n"),
                                          .Main = std::string(RefitWord),
                                          .Other = std::string(CancelWord),
                                          .OnMain = [held = Held(mechs)]
                                          {
                                              // Planned again on the answer: the window stood over the screen, so
                                              // nothing changed meanwhile, the price checked all the same.
                                              const std::vector<std::shared_ptr<MCLogMech>> mechs = StillHeld(held);
                                              const MCMechBay::MCRefitPlan again = MCMechBay::PlanRefit(mechs);

                                              if (again.Cost > ResourcePoints)
                                              {
                                                  return;
                                              }

                                              MCMechBay::BuyForRefit(again);
                                              static_cast<void>(RefitEach(mechs, true));
                                          }});
}

void MCLogisticsTabs::RefitFromSpares(const std::vector<std::shared_ptr<MCLogMech>>& mechs, const std::string& heading,
                                      int32_t cost, bool force)
{
    const std::vector<std::vector<std::string>> missing = RefitEach(mechs, false);
    std::vector<std::string> lines;

    for (size_t at = 0; at < mechs.size(); at++)
    {
        if (missing[at].empty())
        {
            continue;
        }

        // 1998's question has a part a line; the force's a 'Mech a line, its parts after its name.
        lines.push_back(force ? std::format(RefitDropFormat, MechName(*mechs[at]), Counted(missing[at], ListSeparator))
                              : Joined(missing[at], "\n"));
    }

    _Fingerprint = 0;
    Fill();

    // A store's part costs only where there was no spare, so one is always missing; nothing asked otherwise.
    if (lines.empty())
    {
        return;
    }

    // 1998's refit dialog, what the store's parts would have cost first: whether to strip the damaged parts left.
    MCRmlDialogs::Show(MCRmlDialog::MCSay{
        .Heading = heading,
        .Text = std::format("{}\n{}\n{}\n{}", std::format(RefitShortFormat, MCGroupedPoints(cost)),
                            GameWord(RefitHeadString), Joined(lines, "\n"), GameWord(RefitFootString)),
        .Main = std::string(OkWord),
        .Other = std::string(CancelWord),
        .OnMain = [held = Held(mechs)]
        {
            for (const std::shared_ptr<MCLogMech>& mech : StillHeld(held))
            {
                MCMechBay::StripUnrepaired(*mech);
            }

            GlobalLog()->ReIndexInventory();
        }});
    PlayLogSound(RefusedSound);
}

// The deal window

void MCLogisticsTabs::OfferDeal(const MCThing& offered)
{
    // A unit picked in the INVENTORY that the 'MECH BAY has since put in the force (and DEPLOY in the drop) is the
    // force's: it doesn't sell.
    const MCThing thing = Now(offered);
    MCDeal deal{.Thing = thing};
    std::string what;
    std::string picture(MCCampaignScreen::NoPicture);

    if (const std::shared_ptr<MCPurMech> purMech = thing.StoreMech.lock(); purMech != nullptr)
    {
        const MCOptionalRef<const MCPurMechData> shownData = ShownVariant(*purMech);

        // 1998's pick-up refuses with the force at its size; its drop refuses when the points don't pay.
        if (!shownData.has_value() || Refused(MCStore::WhyNotBuy(*purMech)) || CheckMaxUnits())
        {
            return;
        }

        const MCPurMechData& data = *shownData;
        deal = {.Thing = thing, .Each = data.Cost, .Most = MaxPurchase(data.NumAvailable), .Type = BuyMechType};
        _DealName = data.Name;
        what = TonsAndClass(data.CurTonnage);
        picture = MCCampaignMenu::Pictured(MCRmlArt::WholeUnitSource(true, data.NameIndex));
    }
    else if (const std::shared_ptr<MCPurPilotData> pilot = thing.StorePilot.lock(); pilot != nullptr)
    {
        if (Refused(MCStore::WhyNotHire(*pilot)))
        {
            return;
        }

        deal = {.Thing = thing, .Each = pilot->Cost, .Most = 1, .Type = HireType};
        _DealName = pilot->Callsign;
        what = RankWord(pilot->Rank);
        picture = PilotPicture(pilot->NameIndex);
    }
    else if (const std::shared_ptr<MCPurVehicle> purVehicle = thing.StoreVehicle.lock(); purVehicle != nullptr)
    {
        const MCPurVehicleData& data = *purVehicle->Data;

        if (Refused(MCStore::WhyNotBuy(*purVehicle)) || CheckMaxUnits())
        {
            return;
        }

        deal = {.Thing = thing, .Each = data.Cost, .Most = MaxPurchase(data.NumAvailable), .Type = BuyVehicleType};
        _DealName = data.Name;
        what = MCCampaignMenu::TonsText(static_cast<int32_t>(std::lround(data.CurTonnage)));
        picture = MCCampaignMenu::Pictured(MCRmlArt::WholeUnitSource(false, data.NameIndex));
    }
    else if (const std::shared_ptr<MCLogInventoryItem> part = thing.Part.lock(); part != nullptr)
    {
        const MCMasterComponent& component = MasterComponentList[part->MasterID];
        _DealName = component.Name;
        what = PartWhat(part->MasterID);
        picture = PartPicture(*part);

        if (thing.Place == MCPlace::Store)
        {
            // 1998's part store says it can't be bought however it can't (sold out too).
            if (MCStore::WhyNotBuy(*part) != MCStore::MCRefusal::None)
            {
                PlayLogSound(RefusedSound);
                ShowLogMessage(TooPoorMessage);
                return;
            }

            // A part the store has no limit of counts to 1998's most.
            deal = {.Thing = thing,
                    .Each = component.ResourcePoints,
                    .Most = MCStore::MostParts(part->Count),
                    .Type = BuyPartType};
        }
        else
        {
            // None left to sell (the last sold, the part still picked), or a 'Mech's own (picked in its payload): no
            // sale, as 1998's empty row offered none and its payload none at all.
            if (!Sells(thing))
            {
                PlayLogSound(RefusedSound);
                return;
            }

            deal = {.Thing = thing,
                    .Sale = true,
                    .Each = MCStore::SalePrice(*part),
                    .Most = part->Count,
                    .Type = SellPartType};
        }
    }
    else if (const std::shared_ptr<MCLogWarrior> warrior = thing.Warrior.lock(); warrior != nullptr)
    {
        // A spare picked that the 'MECH BAY has since put aboard: no sale (it fired them while still aboard).
        if (!Sells(thing))
        {
            PlayLogSound(RefusedSound);
            return;
        }

        deal = {.Thing = thing, .Sale = true, .Each = MCStore::SalePrice(*warrior), .Most = 1, .Type = FireType};
        _DealName = warrior->Callsign;
        what = RankWord(warrior->Rank);
        picture = MCCampaignMenu::Portrait(MCCampaignMenu::PilotSource(warrior->Picture));
    }
    else if (const std::shared_ptr<MCLogPart> unit = thing.Unit.lock(); unit != nullptr)
    {
        // Only a stored unit sells (a force's isn't on PURCHASING), and none the mission needs: 1998 never offered
        // its sale, and its card says why.
        if (!Sells(thing))
        {
            PlayLogSound(RefusedSound);

            if (unit->Required)
            {
                _WhyThing = thing;
                _WhyText = std::string(RequiredWhy);
                _WhyUntil = RmlNow() + WhySeconds;
            }

            return;
        }

        const bool mech = unit->PartType == 1;
        deal = {.Thing = thing,
                .Sale = true,
                .Each = mech ? MCStore::SalePrice(static_cast<MCLogMech&>(*unit))
                             : MCStore::SalePrice(static_cast<MCLogVehicle&>(*unit)),
                .Most = 1,
                .Type = mech ? SellMechType : SellVehicleType};
        _DealName = unit->FileName;
        what = TonsAndClass(unit->CurTonnage);
        picture = MCCampaignMenu::Pictured(MCRmlArt::UnitSource(*unit));
    }
    else
    {
        return;
    }

    PlayLogSound(PlacedSound);
    _DealWhat = std::move(what);
    _DealPicture = std::move(picture);

    // 1998's dialog: from one, up while under the most and the points pay for one more (the arrows only for a buy and a
    // part's sale).
    int32_t most = 1;
    const bool arrows = (deal.Type & 1) == 0 || deal.Type == SellPartType;

    while (arrows && most < deal.Most && MCStore::PaysFor(deal.Sale ? -deal.Each : deal.Each, most))
    {
        ++most;
    }

    deal.Count = 1;
    _Deal = deal;
    _DealCountMost = most;

    if (const MCOptionalRef<Rml::ElementDocument> document = _Screen.Document(); document.has_value())
    {
        if (Rml::Element* count = document->get().GetElementById(DealCountId); count != nullptr)
        {
            std::string choices = "1";

            for (int32_t n = 2; n <= most; ++n)
            {
                choices += std::format("|{}", n);
            }

            count->SetAttribute(ChoicesAttribute, choices);
            MCRmlKit::SetChoice(*count, 0);
        }

        if (Rml::Element* confirm = document->get().GetElementById(DealConfirmId); confirm != nullptr)
        {
            confirm->Focus(true);
        }
    }

    FillDeal();
    _Screen.SetKeys();
    Changed();
}

void MCLogisticsTabs::DealCount(int count)
{
    if (!_Deal.has_value())
    {
        return;
    }

    _Deal->Count = std::clamp(count, 1, std::max(_DealCountMost, 1));
    FillDeal();
    Changed();
}

void MCLogisticsTabs::DealCancel()
{
    if (!_Deal.has_value())
    {
        return;
    }

    _Deal.reset();
    FillDeal();
    _Screen.SetKeys();
    Changed();
}

void MCLogisticsTabs::DealConfirm()
{
    if (!_Deal.has_value())
    {
        return;
    }

    const MCDeal deal = *_Deal;
    _Deal.reset();
    // A sale where it is now, as its offer was: one moved meanwhile (a match's teammate, the tests) isn't sold.
    const MCThing thing = Now(deal.Thing);

    if (deal.Sale && !Sells(thing, deal.Count))
    {
        PlayLogSound(RefusedSound);
    }
    else if (const std::shared_ptr<MCPurMech> purMech = thing.StoreMech.lock(); purMech != nullptr)
    {
        MCStore::BuyMechs(*purMech, deal.Count, deal.Each);
        GlobalLog()->NumberMechs();
        CheckNumUnits();
    }
    else if (const std::shared_ptr<MCPurPilotData> pilot = thing.StorePilot.lock(); pilot != nullptr)
    {
        MCStore::HirePilot(*pilot, deal.Each);
        GlobalLog()->NumberPilots();
        SoundSystem()->PlayPilotSpeech(pilot->PilotAudio, PilotSpeech);

        if (_Picked.has_value() && _Picked->Same(thing))
        {
            _Picked.reset();
        }
    }
    else if (const std::shared_ptr<MCPurVehicle> purVehicle = thing.StoreVehicle.lock(); purVehicle != nullptr)
    {
        MCStore::BuyVehicles(*purVehicle, deal.Count, deal.Each);
        GlobalLog()->NumberVehicles();
        CheckNumUnits();
    }
    else if (const std::shared_ptr<MCLogInventoryItem> part = thing.Part.lock(); part != nullptr)
    {
        if (!deal.Sale)
        {
            std::shared_ptr<MCLogInventoryItem> spare;

            // A spare new, or back from none, gets its row; a counted one keeps its own.
            if (MCStore::BuyParts(*part, deal.Count, deal.Each, spare) == MCStore::MCPartRow::Listed)
            {
                GlobalLog()->ReIndexInventory();
            }
        }
        else if (MCStore::SellParts(*part, deal.Count, deal.Each))
        {
            GlobalLog()->ReIndexInventory();
        }
    }
    else if (const std::shared_ptr<MCLogWarrior> warrior = thing.Warrior.lock(); warrior != nullptr)
    {
        // 1998's sale took the MechWarrior up (assigning it) before the dialog.
        SoundSystem()->PlayPilotSpeech(warrior->PilotAudio, PilotSpeech);
        MCMechBay::Assign(*warrior);
        MCStore::FirePilot(*warrior, deal.Each);
        GlobalLog()->NumberPilots();
    }
    else if (const std::shared_ptr<MCLogPart> unit = thing.Unit.lock(); unit != nullptr)
    {
        if (unit->PartType == 1)
        {
            MCStore::SellMech(static_cast<MCLogMech&>(*unit), deal.Each);
            GlobalLog()->ReIndexInventory();
            GlobalLog()->NumberMechs();
        }
        else
        {
            MCStore::SellVehicle(static_cast<MCLogVehicle&>(*unit), deal.Each);
            GlobalLog()->NumberVehicles();
        }
    }

    _Fingerprint = 0;
    Fill();
    _Screen.SetKeys();
}

void MCLogisticsTabs::PressDeal()
{
    const std::optional<MCThing>& shown = _Hovered.has_value() && !_Hovered->Gone() ? _Hovered : _Picked;

    if (!shown.has_value())
    {
        return;
    }

    OfferDeal(*shown);
}

// MCLogisticsTabsWords

std::string MCLogisticsTabsWords::FitWhy(MCMechBay::MCFit why)
{
    switch (why)
    {
        case MCMechBay::MCFit::None:
            return {};
        case MCMechBay::MCFit::NoMech:
            return "No 'Mech";
        case MCMechBay::MCFit::TooHeavy:
            return "Too heavy";
        case MCMechBay::MCFit::OneFitted:
            return "One fitted";
        case MCMechBay::MCFit::Banned:
            return "Banned in this match";
        case MCMechBay::MCFit::NotThisMech:
            return "Not for this 'Mech";
    }

    return {};
}
