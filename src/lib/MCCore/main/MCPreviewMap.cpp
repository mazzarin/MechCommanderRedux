#include "stdafx.h"
#include "main/MCPreviewMap.h"
#include "camera/MCCamera.h"
#include "gui/MCGuiCallback.h"
#include "gui/MCGuiGlobals.h"
#include "gui/MCGuiSystem.h"
#include "lib/MCFatal.h"
#include "lib/MCFile.h"
#include "lib/MCFitIniFile.h"
#include "lib/MCPacketFile.h"
#include "logistics/MCMatchMaps.h"
#include "main/MCGamePaths.h"
#include "main/MCGameSession.h"
#include "main/MCMatchComputerUnits.h"
#include "main/MCMissionGlobals.h"
#include "mission/MCMission.h"
#include "mission/MCScenario.h"
#include "network/MCMapPacket.h"
#include "network/MCMapSettings.h"
#include "network/MCMatchFeatures.h"
#include "platform/MCFileSystem.h"
#include "platform/MCUtf8Path.h"
#include "terrain/MCTerrain.h"

namespace
{
    /// <summary>The game segment a preview starts as (GlobalGameSegment): any but 0, the campaign.</summary>
    constexpr int32_t PreviewSegment = 1;
    /// <summary>The computer units' ControlType: the AI's, as the match's server writes them (MCWriteComputerUnits).</summary>
    constexpr uint32_t ComputerControl = 2;
    /// <summary>The numbers of the preview's first part and pilot: no player's go before them.</summary>
    constexpr int32_t FirstPart = 1;
    constexpr int32_t FirstWarrior = 1;
    /// <summary>The room packet's packet of the map's facts, and their block.</summary>
    constexpr int32_t FactsPacket = 0;
    constexpr std::string_view FactsBlock = "Multiplayer";
    /// <summary>The exit code of a preview that can't start.</summary>
    constexpr int32_t CantStart = 1;
    /// <summary>The line a match's start file stops copying its mission at, and a FIT file's last line.</summary>
    constexpr std::string_view CampaignBlock = "[Campaign]";
    constexpr std::string_view FitEnd = "FITend";
    /// <summary>How a FIT file's block's line starts.</summary>
    constexpr char BlockStart = '[';
    /// <summary>The mission's block and key naming its map's terrain (data\terrain\NAME.*).</summary>
    constexpr std::string_view TerrainBlock = "TerrainSystem";
    constexpr std::string_view TerrainKey = "TerrainFileName";
    /// <summary>
    /// The mission's block and key naming its units' orders' file (data\missions\warriors\NAME.fit), as the map editor
    /// writes them, and what the preview's own is named after the mission (as a match's after its start file).
    /// </summary>
    constexpr std::string_view WarriorsBlock = "Warriors";
    constexpr std::string_view OrdersKey = "BrainParameterFile";
    constexpr std::string_view PreviewOrdersSuffix = "PreviewParams";
    /// <summary>A FIT file's first line.</summary>
    constexpr std::string_view FitStart = "FITini";
    /// <summary>The extension of a FIT file, a mission's or an orders file.</summary>
    constexpr std::string_view FitExtension = ".fit";
    /// <summary>The DOS wildcard after a name for the files named from it: a mission's (.fit, .abl, _MP.abi), a terrain's.</summary>
    constexpr std::string_view NamedFrom = "*";
    /// <summary>The characters a name the preview builds paths and wildcards from may not have: wildcards, folders.</summary>
    constexpr std::string_view NotInNames = "*?\\/";
    /// <summary>The middle of the map, in world units, where the camera starts.</summary>
    constexpr float MapMiddle = 0.0f;

    /// <summary>Where a preview is.</summary>
    enum class MCPhase : uint8_t
    {
        /// <summary>The mission loading.</summary>
        Loading,
        /// <summary>The map revealed and the camera set, the scenario starting up.</summary>
        StartingUp,
        /// <summary>Paused once the start-up was over; the player's from then on.</summary>
        Shown,
    };

    struct MCPreview
    {
        /// <summary>The map's name (its room packet's), its mission's and what it needs.</summary>
        std::string Name;
        std::string Mission;
        uint32_t Features = 0;
        std::shared_ptr<MCGuiCallback> Callback;
        MCPhase Phase = MCPhase::Loading;
    };

    std::optional<MCPreview>& current()
    {
        static std::optional<MCPreview> instance;
        return instance;
    }

    /// <summary>Says in the log why the preview of <paramref name="name"/> can't start, and ends the game.</summary>
    [[noreturn]] void Stop(std::string_view name, std::string_view why)
    {
        SDL_Log("Preview of %s: %s; the game ends", std::string(name).c_str(), std::string(why).c_str());
        KillTheGame(CantStart);
    }

    /// <summary>
    /// Whether <paramref name="name"/> (a map's, a mission's or a terrain's, from the command line or a map's files) can
    /// name files in the game's folders, and wildcards of them: no folder, drive or wildcard of its own.
    /// </summary>
    bool IsPlainName(std::string_view name)
    {
        return MCFileSystem::IsContainedPath(name) && name.find_first_of(NotInNames) == std::string_view::npos;
    }

    /// <summary>The bytes of the file at <paramref name="path"/> on the disk; none, logged, where it can't be read.</summary>
    std::optional<std::vector<uint8_t>> ReadDiskFile(const std::filesystem::path& path)
    {
        std::error_code error;
        const uintmax_t size = std::filesystem::file_size(path, error);
        std::ifstream stream(path, std::ios::binary);
        std::vector<uint8_t> bytes(error ? 0 : static_cast<size_t>(size));

        if (error || !stream ||
            !stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
        {
            SDL_Log("Preview: can't read the game folder's %s%s; the user folder's copy is read",
                    MCFileSystem::ToUtf8(path).c_str(), error ? std::format(" ({})", error.message()).c_str() : "");
            return std::nullopt;
        }

        return bytes;
    }

    /// <summary>
    /// The game paths of the files <paramref name="pattern"/> matches in <paramref name="folder"/> that the user folder
    /// and the game folder both hold: the map editor saves a map in the game folder, and the user folder's copy, which
    /// the game reads first, may be an older one.
    /// </summary>
    std::vector<std::string> HeldTwice(std::string_view folder, std::string_view pattern)
    {
        std::vector<std::string> paths;

        for (const MCFoundFile& found : MCFileSystem::FindFileSources(GamePath(folder, pattern)))
        {
            if (found.InUserFolder && found.InGameFolder)
            {
                paths.push_back(GamePath(folder, found.Name));
            }
        }

        return paths;
    }

    /// <summary>The game folder's copy of <paramref name="gamePath"/>: an absolute path, the game folder's alone (MCFileSystem::Resolve).</summary>
    std::string GameFolderCopy(std::string_view gamePath)
    {
        return std::format("{}/{}", MCFileSystem::ToUtf8(MCFileSystem::GameRoot()), gamePath);
    }

    /// <summary>
    /// The files <paramref name="pattern"/> matches in <paramref name="folder"/> that both folders hold (<see
    /// cref="HeldTwice"/>), read from now on as the game folder holds them (MCFileSystem::PutImage), whole, as a FastFile's
    /// entry is; each added to <paramref name="passedOver"/>.
    /// </summary>
    void PreferGameFolder(std::string_view folder, std::string_view pattern, std::vector<std::string>& passedOver)
    {
        for (std::string& gamePath : HeldTwice(folder, pattern))
        {
            // Read from the disk, not by MCFile: the maker runs under the put files' lock, which MCFile::Open takes.
            std::filesystem::path place = MCFileSystem::Resolve(GameFolderCopy(gamePath));
            MCFileSystem::PutImage(gamePath, [place = std::move(place)] { return ReadDiskFile(place); });
            passedOver.push_back(std::move(gamePath));
        }
    }

    /// <summary>Has the game read <paramref name="gamePath"/> as <paramref name="text"/> from now on (MCFileSystem::PutImage).</summary>
    void PutText(std::string_view gamePath, std::string_view text)
    {
        MCFileSystem::PutImage(gamePath, [bytes = std::vector<uint8_t>(text.begin(), text.end())]
                               { return std::optional<std::vector<uint8_t>>(bytes); });
    }

    /// <summary>What a map's room packet says of it: its mission, and what it needs of every game.</summary>
    struct MCMapFacts
    {
        std::string Mission;
        MCMatchNeeds Needs;
    };

    /// <summary>
    /// The facts of map <paramref name="name"/>'s room packet <paramref name="path"/> ([Multiplayer]'s MissionName and
    /// Needs, as a room reads them); a packet that isn't there or names no mission ends the game.
    /// </summary>
    MCMapFacts ReadFacts(std::string_view name, const std::string& path)
    {
        MCPacketFile packets;

        if (packets.Open(path) != 0)
        {
            Stop(name, std::format("there's no map {} ({})", name, path));
        }

        MCFitIniFile facts;

        if (packets.SeekPacket(FactsPacket) != 0 || facts.Open(packets, packets.GetPacketSize()) != 0 ||
            facts.SeekBlock(FactsBlock) != 0)
        {
            Stop(name, std::format("{}'s first packet has no [{}] block", path, FactsBlock));
        }

        const MCFitResult<std::string> mission = facts.Read<std::string>(MCMissionNameKey);

        if (!mission.has_value() || !IsPlainName(*mission))
        {
            Stop(name, std::format("{} names no mission ({}: \"{}\")", path, MCMissionNameKey, mission.value_or("")));
        }

        return MCMapFacts{.Mission = *mission,
                          .Needs = MCMatchNeedsOf(facts.Read<std::string>(MCMatchNeedsKey).value_or(""))};
    }

    /// <summary>The whole of the game's file <paramref name="path"/>, the mission of map <paramref name="name"/>.</summary>
    std::string ReadMission(std::string_view name, const std::string& path)
    {
        MCFile file;

        if (file.Open(path) != 0)
        {
            Stop(name, std::format("its mission {} isn't there", path));
        }

        std::string text(file.GetLength(), '\0');

        if (file.Read(std::span(reinterpret_cast<uint8_t*>(text.data()), text.size())) !=
            static_cast<int32_t>(text.size()))
        {
            Stop(name, std::format("its mission {} can't be read", path));
        }

        return text;
    }

    /// <summary>
    /// The preview's work at each frame: once the mission's scenario runs, the whole map revealed for good (the original's
    /// AlwaysRevealed: the Inner Sphere's eyes, the player's, are never cleared; every unit in them a seen contact by the
    /// sensors' next pass) and the camera let go on the map's middle; once its start-up is over, the game paused.
    /// </summary>
    void Frame()
    {
        if (!current().has_value() || current()->Phase == MCPhase::Shown || Mission() == nullptr ||
            Mission()->State != MCMissionState::Scenario || Scenario() == nullptr)
        {
            return;
        }

        MCPreview& preview = *current();

        if (preview.Phase == MCPhase::Loading)
        {
            Scenario()->AlwaysRevealed = 1;
            RevealAll();
            MCSetEyeOnGround(MapMiddle, MapMiddle);
            preview.Phase = MCPhase::StartingUp;
        }

        // As the pause's Escape takes it (gui/MCGuiInput.cpp): past the start-up's turns, the sensors' passes run.
        if (!Scenario()->StartingUp && Scenario()->StartUpTurns < Turn)
        {
            GamePaused = true;
            preview.Phase = MCPhase::Shown;
            SDL_Log("Preview of %s: its mission %s shown, paused", preview.Name.c_str(), preview.Mission.c_str());
        }
    }
}

namespace MCPreviewMap
{
    MCPreviewMission MissionText(std::string_view path, std::string_view original, uint32_t features,
                                 std::string_view ordersFile)
    {
        std::string text;
        std::string campaign;
        // Where the mission's lines go: before its [Campaign] block, after it, and from the block after it on.
        enum class MCWhere : uint8_t
        {
            Head,
            Campaign,
            Rest,
        } where = MCWhere::Head;

        // The mission up to its [Campaign] block (or its end), as a match's start file takes it; that block kept too.
        for (const auto part : std::views::split(original, '\n'))
        {
            std::string_view line(part.begin(), part.end());

            if (line.ends_with('\r'))
            {
                line.remove_suffix(1);
            }

            if (line.contains(FitEnd))
            {
                break;
            }

            if (line.contains(CampaignBlock))
            {
                where = MCWhere::Campaign;
            }
            else if (where == MCWhere::Campaign && line.starts_with(BlockStart))
            {
                where = MCWhere::Rest;
            }

            if (where != MCWhere::Rest)
            {
                (where == MCWhere::Head ? text : campaign).append(line).push_back('\n');
            }
        }

        size_t units = 0;
        MCComputerUnitsText unitsText;

        if ((features & MCMatchFeature::ComputerUnits) != 0)
        {
            MCFitIniFile mission;

            if (const int32_t result = mission.OpenImage(path, std::vector<uint8_t>(original.begin(), original.end()));
                result != 0)
            {
                Fatal(result, std::format("The preview's mission {} isn't a FIT file", path));
            }

            const MCComputerUnits computerUnits = MCReadComputerUnits(mission);
            unitsText = MCWriteComputerUnits(computerUnits, FirstPart, FirstWarrior, ComputerControl);
            units = computerUnits.Units.size();
        }

        text += unitsText.Warriors + unitsText.Parts;
        text += std::format("[Parts]\nul NumParts = {0}\nb AlliedTeam = False\n[Warriors]\nul NumWarriors = {0}\n"
                            "uc CaptureChance = 0\n",
                            units);
        std::string orders;

        // Port-only (Redux HD): the units' orders, in a file of the preview's own, as a match's start file has.
        if (!unitsText.Orders.empty())
        {
            text += std::format("st {} = \"{}\"\n", OrdersKey, ordersFile);
            orders = std::format("{}\n{}{}\n", FitStart, unitsText.Orders, FitEnd);
        }

        text += '\n';
        text += unitsText.Groups;
        // Port-only (Redux HD): and its [Campaign] block, where the pause finds the map's picture (its MapFile), as a
        // match's finds its mission's.
        text += campaign;
        text += std::format("\n{}\n\n", FitEnd);
        return MCPreviewMission{.Text = std::move(text), .Orders = std::move(orders)};
    }

    void Arm(std::string_view name)
    {
        if (!IsPlainName(name))
        {
            Stop(name, "that isn't a map's name");
        }

        // The map's files the game folder holds, where the editor saves them, over the user folder's copies. Its room
        // packet read from there here, the preview's one reader of it: a packet file read from memory opens no packets.
        std::vector<std::string> passedOver = HeldTwice(SavePath, std::format("{}{}", name, MCMatchMapExtension));
        const std::string packetPath = GamePath(SavePath, name, MCMatchMapExtension);
        MCMapFacts facts = ReadFacts(name, passedOver.empty() ? packetPath : GameFolderCopy(passedOver.front()));

        if (!facts.Needs.Playable())
        {
            Stop(name, std::format("it needs {}, which this game doesn't have", MCNamesJoined(facts.Needs.Unknown)));
        }

        PreferGameFolder(MissionPath, facts.Mission + std::string(NamedFrom), passedOver);
        const std::string missionPath = GamePath(MissionPath, facts.Mission, FitExtension);
        const std::string original = ReadMission(name, missionPath);
        MCFitIniFile mission;

        if (mission.OpenImage(missionPath, std::vector<uint8_t>(original.begin(), original.end())) != 0)
        {
            Stop(name, std::format("its mission {} isn't a FIT file", missionPath));
        }

        // What its weather and time of day need too, as a room works it out (MCMPGameConfiguration's).
        const uint32_t features = facts.Needs.Features | MCNeedsOf(MCMissionSettingsOf(mission));

        if (mission.SeekBlock(TerrainBlock) == 0)
        {
            if (const std::string terrain = mission.Read<std::string>(TerrainKey).value_or(""); IsPlainName(terrain))
            {
                PreferGameFolder(TerrainPath, terrain + std::string(NamedFrom), passedOver);
            }
        }

        // And its units' orders' file, which the editor saves beside the game's pilots.
        if (mission.SeekBlock(WarriorsBlock) == 0)
        {
            if (const std::string orders = mission.Read<std::string>(OrdersKey).value_or(""); IsPlainName(orders))
            {
                PreferGameFolder(WarriorPath, orders + std::string(FitExtension), passedOver);
            }
        }

        if (!passedOver.empty())
        {
            std::string files;

            for (const std::string& file : passedOver)
            {
                files += (files.empty() ? "" : ", ") + file;
            }

            SDL_Log("Preview of %s: the user folder's %s passed over for the game folder's", std::string(name).c_str(),
                    files.c_str());
        }

        // The mission as a match's start file carries it, in place of its own, and its units' orders in a file of its own.
        const std::string ordersFile = facts.Mission + std::string(PreviewOrdersSuffix);
        const MCPreviewMission text = MissionText(missionPath, original, features, ordersFile);
        PutText(missionPath, text.Text);

        if (!text.Orders.empty())
        {
            PutText(GamePath(WarriorPath, ordersFile, FitExtension), text.Orders);
        }

        GlobalGameSegment = PreviewSegment;
        SDL_Log("Preview of %s: its mission %s, needing %#x", std::string(name).c_str(), facts.Mission.c_str(),
                features);
        current().emplace(MCPreview{.Name = std::string(name),
                                    .Mission = std::move(facts.Mission),
                                    .Features = features,
                                    .Callback = std::make_shared<MCGuiCallback>()});
        current()->Callback->SetExec(Frame);
        GuiSystem().AddCallback(current()->Callback);
    }

    bool Running()
    {
        return current().has_value();
    }

    const std::string& Mission()
    {
        static const std::string none;
        return current().has_value() ? current()->Mission : none;
    }

    uint32_t Features()
    {
        return current().has_value() ? current()->Features : 0;
    }
}
