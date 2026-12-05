#include "stdafx.h"
#include "logistics/MCSaves.h"
#include "lib/MCFile.h"
#include "lib/MCFitIniFile.h"
#include "lib/MCPacketFile.h"
#include "logistics/MCMissionLogisticsBridge.h"
#include "logistics/MCMissionNames.h"
#include "main/MCFanCampaign.h"
#include "main/MCGamePaths.h"
#include "main/MCGameStrings.h"
#include "main/MCLogistics.h"
#include "main/MCLogisticsShared.h"
#include "main/MCTelemetry.h"
#include "mission/MCMission.h"
#include "platform/MCFileSystem.h"
#include "sound/MCSoundSystem.h"

namespace
{
    /// <summary>A save's load result before its job has run (LoadCampaign's are 0 or its errors).</summary>
    constexpr int32_t NotLoaded = -1;
    /// <summary>A save's load result when the save was refused by its check, before its load began.</summary>
    constexpr int32_t RefusedUnread = -2;
    /// <summary>The briefing's music, on once a save is loaded (MCMission's BriefingTrack).</summary>
    constexpr int32_t BriefingMusic = 0x16;
    constexpr std::string_view SaveExtension = ".sav";
    /// <summary>Port-only (stage 7): a single mission's file, and its campaign's master file's name before its own.</summary>
    constexpr std::string_view SoloExtension = ".sol";
    constexpr std::string_view SoloMasterPrefix = "campaign";
    /// <summary>The marks the game's paths take for a folder's end ("data\savegame\"), and the disk's.</summary>
    constexpr std::string_view FolderMarks = "\\/";
    /// <summary>A mission file's extension (a master mission file's, a scenario's).</summary>
    constexpr std::string_view MissionExtension = ".fit";
    /// <summary>Between the thousands of resource points (<see cref="MCSaves::PointsText"/>).</summary>
    constexpr char ThousandsMark = ',';
    /// <summary>The campaigns' master mission files, by the saves' [Planet] Setting (Port Arthur's, Cermak's).</summary>
    constexpr std::array<std::string_view, 2> MasterFiles = {"mechcmdr1", "xmechcmdr1"};
    static_assert(MasterFiles.size() == static_cast<size_t>(MCSaves::MCCampaign::Expansion) + 1);
    /// <summary>The game's names for its own saves ("PortArthurBefore_Op%i_Mis%i"), by campaign, and their length.</summary>
    constexpr std::array<uint32_t, 2> BeforeNames = {0x37b, 0x387};
    constexpr std::array<uint32_t, 2> AfterNames = {0x37a, 0x386};
    constexpr int SaveNameLength = 199;
    /// <summary>The default name for a save the player doesn't name ("savegame%03i"), its length and its numbers.</summary>
    constexpr uint32_t DefaultName = 0x37c;
    constexpr int DefaultNameLength = 0x95;
    constexpr int32_t DefaultNames = 1000;
    /// <summary>The longest default save name (the original's 0x68-byte buffer).</summary>
    constexpr size_t MaxDefaultNameLength = 0x67;
    /// <summary>The longest briefing name the game reads (GetCurrentMission's).</summary>
    constexpr size_t BriefingChars = 0x7f;
    /// <summary>
    /// The most a save's packet may unpack to (MCLogisticsCampaign.cpp's MostSavePacket: far over any real save's).
    /// </summary>
    constexpr int32_t MostSavePacket = 16 << 20;
    /// <summary>
    /// OB-201 (fixed): the longest save file read (MCLogisticsCampaign.cpp's MostSaveFile: far over any the game
    /// writes).
    /// </summary>
    constexpr uint32_t MostSaveFile = 16 << 20;
    /// <summary>
    /// The room a save needs on the disk: a campaign's save is some tens of kilobytes, so with less than this the disk
    /// is as good as full and the save is refused before it's half written.
    /// </summary>
    constexpr std::uintmax_t RoomForASave = 8 << 20;
    constexpr int64_t NanosecondsPerSecond = 1'000'000'000;
    /// <summary>The names Windows keeps for its devices (MSDN's "Naming Files, Paths, and Namespaces"), lower case.</summary>
    constexpr std::array<std::string_view, 4> Devices = {"con", "prn", "aux", "nul"};
    /// <summary>The numbered ones: COM and LPT with a digit or a superscript 1, 2 or 3 (in UTF-8).</summary>
    constexpr std::array<std::string_view, 2> NumberedDevices = {"com", "lpt"};
    constexpr size_t NumberedDeviceLength = 3;
    constexpr std::array<std::string_view, 13> DeviceNumbers = {"0", "1", "2", "3",        "4",        "5",       "6",
                                                                "7", "8", "9", "\xc2\xb9", "\xc2\xb2", "\xc2\xb3"};
    /// <summary>The control characters, which no save's name takes: below the space, and DEL.</summary>
    constexpr unsigned char FirstPrintable = 0x20;
    constexpr unsigned char DeleteCharacter = 0x7f;

    bool IsControl(char letter)
    {
        const auto code = static_cast<unsigned char>(letter);
        return code < FirstPrintable || code == DeleteCharacter;
    }

    constexpr int64_t SecondsPerDay = 24 * 60 * 60;
    constexpr std::array<std::string_view, 12> Months = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                                         "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

    using MCMissionNames::Lowered;

    std::string SaveFile(std::string_view name)
    {
        return GamePath(SavePath, name, SaveExtension);
    }

    /// <summary>The operation and mission numbers <paramref name="name"/> has by <paramref name="format"/>, if it has it.</summary>
    std::optional<std::pair<int32_t, int32_t>> NumbersBy(std::string_view name, const std::string& format)
    {
        int32_t operation = 0;
        int32_t mission = 0;
        int consumed = -1;
        const std::string whole(name);
        // The game's format with %n after it: only a name it makes whole is one of its own.
        const std::string withEnd = format + "%n";

        // NOLINTNEXTLINE(cert-err34-c): the numbers are checked by %n's count, not sscanf's result.
        if (std::sscanf(whole.c_str(), withEnd.c_str(), &operation, &mission, &consumed) == 2 &&
            consumed == static_cast<int>(whole.size()))
        {
            return std::pair{operation, mission};
        }

        return std::nullopt;
    }

    /// <summary>The local date and time of <paramref name="time"/>.</summary>
    SDL_DateTime LocalOf(SDL_Time time)
    {
        SDL_DateTime date{};

        if (!SDL_TimeToDateTime(time, &date, true))
        {
            SDL_Log("MCSaves: the time %lld can't be told in local time: %s", static_cast<long long>(time),
                    SDL_GetError());
        }

        return date;
    }

    bool SameDay(const SDL_DateTime& a, const SDL_DateTime& b)
    {
        return a.year == b.year && a.month == b.month && a.day == b.day;
    }

    /// <summary>How long ago, by the calendar, <paramref name="saved"/> is from <paramref name="now"/>.</summary>
    enum class MCDay : uint8_t
    {
        Today,
        Yesterday,
        ThisYear,
        Earlier,
    };

    MCDay DayOf(const SDL_DateTime& saved, SDL_Time now)
    {
        const SDL_DateTime today = LocalOf(now);

        if (SameDay(saved, today))
        {
            return MCDay::Today;
        }

        if (SameDay(saved, LocalOf(now - SecondsPerDay * NanosecondsPerSecond)))
        {
            return MCDay::Yesterday;
        }

        return saved.year == today.year ? MCDay::ThisYear : MCDay::Earlier;
    }

    std::string_view MonthOf(const SDL_DateTime& date)
    {
        return Months[static_cast<size_t>(std::clamp(date.month, 1, static_cast<int>(Months.size())) - 1)];
    }

    /// <summary>A file's time <paramref name="written"/>, as SDL tells time.</summary>
    SDL_Time SdlTimeOf(std::filesystem::file_time_type written)
    {
        // The file clock's epoch is the library's own: measured from now on both clocks.
        const auto sinceNow = written - std::filesystem::file_time_type::clock::now();
        const auto atSystem = std::chrono::system_clock::now() +
                              std::chrono::duration_cast<std::chrono::system_clock::duration>(sinceNow);
        return std::chrono::duration_cast<std::chrono::nanoseconds>(atSystem.time_since_epoch()).count();
    }

    /// <summary>
    /// Port-only (SPEC-campaigns.md): opens <paramref name="gamePath"/> into <paramref name="file"/> from the data in play,
    /// or read whole through <paramref name="reader"/> (a campaign's not in play); MCFile::Open's result.
    /// </summary>
    int32_t OpenIn(MCFile& file, const std::string& gamePath, MCOptionalRef<MCFanCampaign::MCReader> reader)
    {
        if (!reader.has_value())
        {
            return file.Open(gamePath);
        }

        std::optional<std::vector<uint8_t>> bytes = reader->get().Read(gamePath);
        return bytes.has_value() ? file.OpenImage(gamePath, std::move(*bytes)) : FILE_NOT_FOUND;
    }

    /// <summary>A text file's contents; the error opening it gave (FILE_NOT_FOUND for none) when it can't be read.</summary>
    std::expected<std::string, int32_t> ReadTextFile(const std::string& gamePath,
                                                     MCOptionalRef<MCFanCampaign::MCReader> reader)
    {
        MCFile file;

        if (const int32_t opened = OpenIn(file, gamePath, reader); opened != 0)
        {
            return std::unexpected(opened);
        }

        std::string text(file.FileSize(), '\0');
        const int32_t read = file.Read(std::span(reinterpret_cast<uint8_t*>(text.data()), text.size()));
        file.Close();

        if (read < 0 || static_cast<size_t>(read) != text.size())
        {
            SDL_Log("MCSaves: %s read short (%d of %zu bytes)", gamePath.c_str(), read, text.size());
            return std::unexpected(READ_ERR);
        }

        return text;
    }

    /// <summary>What a scenario's mission file and briefing say of it, as the menus name it.</summary>
    struct MCMissionFacts
    {
        std::string Operation;
        std::string Mission;
        /// <summary>The tons that drop (its MaxTonnage); 0 when it doesn't say.</summary>
        int32_t Tons = 0;
        /// <summary>Its briefing file.</summary>
        std::string Briefing;
        /// <summary>
        /// Its title as the menus show it, its briefing read (MCMissionNames::Title, the file's name asked for last); else
        /// empty.
        /// </summary>
        std::string Title;
        /// <summary>Where its read stopped (a single mission's SOLO MISSIONS row says why).</summary>
        MCSaves::MCSoloStop Stop;
    };

    /// <summary>
    /// What <paramref name="scenario"/>'s mission file and briefing say of it, <paramref name="fileName"/> the name its
    /// title falls back to last (a single mission's).
    /// </summary>
    MCMissionFacts FactsOf(std::string_view scenario, std::string_view fileName = {},
                           MCOptionalRef<MCFanCampaign::MCReader> reader = std::nullopt)
    {
        using MCSoloFault = MCSaves::MCSoloFault;
        MCFitIniFile file;
        std::string briefing;
        const std::string missionFile = std::format("{}{}", scenario, MissionExtension);
        const std::string missionPath = GamePath(MissionPath, scenario, MissionExtension);

        if (const int32_t opened = OpenIn(file, missionPath, reader); opened != 0)
        {
            SDL_Log("MCSaves: the mission file %s can't be read (%d)", missionPath.c_str(), opened);
            return {
                .Stop = {.Fault = MCSoloFault::NoMission, .File = missionFile, .Missing = opened == FILE_NOT_FOUND}};
        }

        if (file.SeekBlock("Campaign") != 0 || !ReadText(file, "BriefingFile", BriefingChars, briefing))
        {
            SDL_Log("MCSaves: the mission file %s names no briefing", missionPath.c_str());
            return {.Stop = {.Fault = MCSoloFault::NoBriefingFile, .File = missionFile}};
        }

        MCMissionFacts facts{.Tons = file.Read<int32_t>("MaxTonnage").value_or(0), .Briefing = briefing};
        const std::string briefingPath = GamePath(MissionPath, briefing);
        const std::expected<std::string, int32_t> text = ReadTextFile(briefingPath, reader);

        if (!text.has_value())
        {
            SDL_Log("MCSaves: the briefing %s can't be read (%d)", briefingPath.c_str(), text.error());
            facts.Stop = {
                .Fault = MCSoloFault::NoBriefing, .File = briefing, .Missing = text.error() == FILE_NOT_FOUND};
            return facts;
        }

        const MCMissionNames::MCWritten written = MCMissionNames::FromBriefing(*text);
        facts.Operation = MCMissionNames::Operation(written.Operation);
        facts.Mission = MCMissionNames::Mission(briefing, written.Mission);
        // Port-only (the WIP 15 review): its briefing's rule (MCCampaignMenu::ReadMission's).
        facts.Title = MCMissionNames::Title(briefing, *text, fileName);

        if (facts.Mission.empty())
        {
            SDL_Log("MCSaves: the briefing %s has no title in 1998's layout, and the missions' names lack it",
                    briefingPath.c_str());
            facts.Stop = {.Fault = MCSoloFault::NoTitle, .File = briefing};
        }

        return facts;
    }

    /// <summary>
    /// Opens the settings (the first packet) of the save <paramref name="gamePath"/> into <paramref name="settings"/>
    /// (<paramref name="packets"/> holding it); false, and the log told, when it can't be read.
    /// </summary>
    bool OpenSettings(const std::string& gamePath, MCPacketFile& packets, MCFitIniFile& settings)
    {
        packets.SetMostLength(MostSaveFile);
        const int32_t opened = packets.Open(gamePath);
        packets.SetMostUnpacked(MostSavePacket);

        // One that can't be read is listed by its name (issue #25: the original read on in a file it couldn't open).
        if (opened != 0 || packets.SeekPacket(0) != 0 ||
            settings.Open(packets, static_cast<uint32_t>(packets.GetPacketSize())) != 0)
        {
            SDL_Log("MCSaves: the save %s can't be read", gamePath.c_str());
            return false;
        }

        return true;
    }

    /// <summary>How many units a save's force has under <paramref name="block"/>'s <paramref name="count"/> (0 for none).</summary>
    int32_t ForceCount(MCFitIniFile& settings, std::string_view block, std::string_view count)
    {
        return settings.SeekBlock(block) == 0 ? settings.Read<int32_t>(count).value_or(0) : 0;
    }

    /// <summary>
    /// <paramref name="settings"/>' entry <paramref name="name"/> in its block <paramref name="block"/>; none without the
    /// block. (A default MCFitResult holds a 0: a save cut short before its points read as one with 0 RP.)
    /// </summary>
    template <MCFitValue T> MCFitResult<T> ReadIn(MCFitIniFile& settings, std::string_view block, std::string_view name)
    {
        if (settings.SeekBlock(block) != 0)
        {
            return std::unexpected(MCFitError::BlockNotFound);
        }

        return settings.Read<T>(name);
    }

    /// <summary>A save's mission number (its General block's) and its points (its ResourcePoints block's).</summary>
    std::pair<MCFitResult<int32_t>, MCFitResult<uint32_t>> MissionAndPoints(MCFitIniFile& settings)
    {
        return {ReadIn<int32_t>(settings, "General", "MissionNumber"),
                ReadIn<uint32_t>(settings, "ResourcePoints", "numPoints")};
    }
}

auto MCSaves::ReadSettings(const std::string& gamePath) -> std::optional<MCSettings>
{
    MCPacketFile packets;
    MCFitIniFile settings;

    if (!OpenSettings(gamePath, packets, settings))
    {
        return std::nullopt;
    }

    const int32_t planet = ReadIn<int32_t>(settings, "Planet", "Setting").value_or(0);
    const auto [mission, points] = MissionAndPoints(settings);

    if (planet < 0 || static_cast<size_t>(planet) >= MasterFiles.size())
    {
        SDL_Log("MCSaves: the save %s names campaign %d, which the game doesn't have", gamePath.c_str(), planet);
        return std::nullopt;
    }

    if (!mission.has_value() || !points.has_value())
    {
        SDL_Log("MCSaves: the save %s names no mission or no points", gamePath.c_str());
        return std::nullopt;
    }

    return MCSettings{
        .Campaign = static_cast<MCCampaign>(planet), .MissionNumber = *mission, .ResourcePoints = *points};
}

auto MCSaves::ReadScenarios(std::string_view master, MCOptionalRef<MCFanCampaign::MCReader> reader)
    -> std::vector<MCScenario>
{
    std::vector<MCScenario> scenarios = OpenScenarios(master, reader).value_or(std::vector<MCScenario>{});

    // Port-only (SPEC-campaigns.md): the leading scenarios whose mission file the data hasn't marked, up to the first it
    // has (one file opened for most campaigns).
    for (MCScenario& scenario : scenarios)
    {
        MCFile file;

        if (OpenIn(file, GamePath(MissionPath, scenario.File, MissionExtension), reader) == 0)
        {
            break;
        }

        scenario.Absent = true;
    }

    return scenarios;
}

std::string MCSaves::FirstOf(const std::vector<MCScenario>& scenarios)
{
    const auto first = std::ranges::find(scenarios, false, &MCScenario::Absent);
    // None there (a test's data without mission files): the first listed, as the master names it.
    return first != scenarios.end() ? first->File : scenarios.empty() ? std::string() : scenarios.front().File;
}

auto MCSaves::OpenScenarios(std::string_view master, MCOptionalRef<MCFanCampaign::MCReader> reader)
    -> std::expected<std::vector<MCScenario>, int32_t>
{
    MCFitIniFile file;
    const std::string gamePath = GamePath(MissionPath, master, MissionExtension);
    const int32_t opened = OpenIn(file, gamePath, reader);

    // Port-only (the WIP 15 review): read as the load reads it (MCMission::ReloadCampaign), its blocks all there, so
    // SOLO MISSIONS lists no campaign file the load can't play as one it can.
    const std::expected<MCMissionLists, int32_t> lists =
        opened == 0 ? MCMission::ReadMissionLists(file, true, false) : std::unexpected(opened);

    if (!lists.has_value())
    {
        SDL_Log("MCSaves: the master mission file %s can't be read (%d)", gamePath.c_str(), lists.error());
        return std::unexpected(lists.error());
    }

    std::vector<MCScenario> scenarios;

    for (const std::string& name : lists->Scenarios)
    {
        scenarios.push_back(MCScenario{.File = name});
    }

    // Those past its LastScenario aren't played: the campaign ends there (MCMission::Run).
    for (size_t index = lists->LastScenario.has_value() ? size_t{*lists->LastScenario} + 1 : scenarios.size();
         index < scenarios.size(); index++)
    {
        scenarios[index].InCampaign = false;
    }

    if (file.SeekBlock("OpInfo") == 0)
    {
        for (size_t index = 0; index < scenarios.size(); index++)
        {
            scenarios[index].Operation = file.Read<int32_t>(std::format("Scenario{}Operation", index)).value_or(0);
            scenarios[index].Mission = file.Read<int32_t>(std::format("Scenario{}Mission", index)).value_or(0);
        }
    }

    return scenarios;
}

MCSaves& MCSaves::Game()
{
    static MCSaves saves;
    return saves;
}

bool MCSaves::MCSeen::Same(const MCSeen& other) const
{
    return Name == other.Name && InUserFolder == other.InUserFolder && InGameFolder == other.InGameFolder &&
           File == other.File && Size == other.Size && Written == other.Written && Package == other.Package &&
           Removed == other.Removed;
}

auto MCSaves::LookIn(const std::string& folder, const std::vector<MCSeen>& known,
                     std::vector<MCLookedCampaign> campaigns) -> MCLooked
{
    MCLooked looked{.Folder = folder};
    looked.Solos = !MCFileSystem::FindFileSources(GamePath(folder, "*", SoloExtension)).empty();

    // Port-only (SPEC-campaigns.md): each campaign's saves, the data in play's as the game's files find them, another's
    // through its reader (a fan campaign's in its writes, the release's in the user and game folders).
    for (const MCLookedCampaign& campaign : campaigns)
    {
        const MCOptionalRef<MCFanCampaign::MCReader> reader = MCOptionalOf(campaign.Reader);
        const std::string pattern = GamePath(folder, "*", SaveExtension);
        const uint64_t readBefore = looked.Reads;

        for (const MCFoundFile& found :
             reader.has_value() ? reader->get().FindFileSources(pattern) : MCFileSystem::FindFileSources(pattern))
        {
            MCSeen seen{.Name = MCFileSystem::ToUtf8(MCFileSystem::FromUtf8(found.Name).stem()),
                        .InUserFolder = found.InUserFolder,
                        .InGameFolder = found.InGameFolder,
                        .Package = campaign.Package,
                        .Removed = campaign.Removed};
            const std::string gamePath = GamePath(folder, seen.Name, SaveExtension);
            seen.File = reader.has_value() ? reader->get().Resolve(gamePath) : MCFileSystem::Resolve(gamePath);

            // Port-only (Redux HD): a file the game's path for its name doesn't name (a Mac save renamed with a backslash
            // in it, "\Kaio.sav", whose path reads as Kaio.sav's) is left off, so nothing reads, loads or deletes another
            // save in its name.
            if (Lowered(MCFileSystem::ToUtf8(seen.File.filename())) != Lowered(found.Name))
            {
                SDL_Log("MCSaves: the save file %s is left off: its name reads as %s's", found.Name.c_str(),
                        MCFileSystem::ToUtf8(seen.File).c_str());
                continue;
            }

            std::error_code error;
            seen.Size = std::filesystem::file_size(seen.File, error);

            if (!error)
            {
                seen.Written = std::filesystem::last_write_time(seen.File, error);
            }

            if (error)
            {
                SDL_Log("MCSaves: the save %s's size and time can't be told (%s)",
                        MCFileSystem::ToUtf8(seen.File).c_str(), error.message().c_str());
                seen.Size = 0;
                seen.Written = {};
            }
            else
            {
                seen.Saved = SdlTimeOf(seen.Written);
            }

            // A save whose file is as it was is as it was read.
            if (const auto was = std::ranges::find_if(known, [&](const MCSeen& entry) { return entry.Same(seen); });
                was != known.end())
            {
                seen.Saved = was->Saved;
                seen.Settings = was->Settings;
            }
            else
            {
                // Another campaign's save by where its file is: the game's paths lead into the data in play.
                seen.Settings = ReadSettings(reader.has_value() ? MCFileSystem::ToUtf8(seen.File) : gamePath);
                looked.Reads++;
            }

            looked.Saves.push_back(std::move(seen));
        }

        // Its archives opened here, off the game's thread, for its saves' missions' names (TakeIn's).
        if (reader.has_value() && !campaign.Removed && looked.Reads > readBefore)
        {
            reader->get().OpenArchives();
        }
    }

    looked.Campaigns = std::move(campaigns);
    return looked;
}

auto MCSaves::CampaignsToLook() -> std::vector<MCLookedCampaign>
{
    std::vector<MCLookedCampaign> campaigns{InPlayCampaign()};
    const std::optional<std::string> inPlay = MCFanCampaign::InPlayId();

    if (inPlay.has_value())
    {
        campaigns.push_back({.Reader = std::make_shared<MCFanCampaign::MCReader>(std::nullopt)});
    }

    for (const MCFanCampaign::MCPackage& package :
         MCFanCampaign::Known(MCFileSystem::GameRoot(), MCFileSystem::UserRoot()))
    {
        if (package.Id != inPlay)
        {
            campaigns.push_back({.Package = package.Id,
                                 .Name = package.Name,
                                 .Removed = package.Removed,
                                 .Reader = std::make_shared<MCFanCampaign::MCReader>(package.Id)});
        }
    }

    return campaigns;
}

auto MCSaves::InPlayCampaign() -> MCLookedCampaign
{
    const std::optional<MCFanCampaign::MCPlayed>& played = MCFanCampaign::InPlay();
    return played.has_value() ? MCLookedCampaign{.Package = played->Id, .Name = played->Name} : MCLookedCampaign{};
}

bool MCSaves::InPlay(const std::optional<std::string>& package)
{
    return MCFanCampaign::InPlayId() == package;
}

auto MCSaves::KeptFacts(const MCLookedCampaign& campaign) -> MCFacts&
{
    DataChanged();
    MCFacts& facts = _Facts[campaign.Package.value_or(std::string())];

    // A package changed (another version got) since its data was read: read again.
    if (facts.Name != campaign.Name)
    {
        facts = MCFacts{.Name = campaign.Name};
    }

    return facts;
}

void MCSaves::TakeIn(MCLooked looked)
{
    _Reads += looked.Reads;
    _Looks++;

    // A look begun before the save folder changed (the tests' own) tells of the other folder: the next look tells.
    if (looked.Folder != SavePath)
    {
        return;
    }

    const bool same = !DataChanged() && looked.Folder == _SeenFolder && looked.Solos == _Solos &&
                      std::ranges::equal(looked.Saves, _Seen, [](const MCSeen& a, const MCSeen& b)
                                         { return a.Same(b) && a.Settings == b.Settings; });

    if (same)
    {
        return;
    }

    _Seen = std::move(looked.Saves);
    _SeenFolder = std::move(looked.Folder);
    _Solos = looked.Solos;
    _Saves.clear();

    for (const MCSeen& seen : _Seen)
    {
        MCSave& save = _Saves.emplace_back(MCSave{.Name = seen.Name,
                                                  .Saved = seen.Saved,
                                                  .InUserFolder = seen.InUserFolder,
                                                  .InGameFolder = seen.InGameFolder});

        save.Package = seen.Package;
        save.Removed = seen.Removed;

        // A damaged save is listed by its name alone, off CONTINUE and CAMPAIGNS (Latest).
        if (seen.Settings.has_value())
        {
            // Port-only (SPEC-campaigns.md): named from its own campaign's data, the data in play's or through its reader.
            const auto data = std::ranges::find_if(looked.Campaigns, [&](const MCLookedCampaign& campaign)
                                                   { return campaign.Package == seen.Package; });
            ReadSave(save, *seen.Settings,
                     data != looked.Campaigns.end() && !InPlay(seen.Package) ? *data : InPlayCampaign());
        }
    }

    std::ranges::stable_sort(_Saves, [](const MCSave& a, const MCSave& b)
                             { return a.Saved != b.Saved ? a.Saved > b.Saved : Lowered(a.Name) < Lowered(b.Name); });
    _Revision++;
}

void MCSaves::FinishLook()
{
    if (_Look == nullptr)
    {
        return;
    }

    const std::unique_ptr<MCLookJob> look = std::move(_Look);
    look->Thread.join();

    if (look->Writing.has_value())
    {
        _Written = WrittenOf(*look->Writing, look->Committed);
    }

    TakeIn(std::move(look->Looked));
}

void MCSaves::Refresh()
{
    FinishLook();
    TakeIn(LookIn(SavePath, _Seen, CampaignsToLook()));
}

void MCSaves::TakeLook()
{
    if (_Look == nullptr)
    {
        Refresh();
        return;
    }

    FinishLook();
}

void MCSaves::Look()
{
    if (_Look != nullptr)
    {
        return;
    }

    _Look = std::make_unique<MCLookJob>();
    MCLookJob& look = *_Look;
    look.Thread = std::jthread(
        [&look, folder = SavePath, known = _Seen, campaigns = CampaignsToLook()]() mutable
        {
            look.Looked = LookIn(folder, known, std::move(campaigns));
            look.Done.store(true, std::memory_order_release);
        });
}

void MCSaves::Update()
{
    if (_Look != nullptr && _Look->Done.load(std::memory_order_acquire))
    {
        FinishLook();
    }
}

bool MCSaves::DataChanged()
{
    const std::array<std::filesystem::path, DataRoots> roots = {MCFileSystem::GameRoot(), MCFileSystem::LauncherRoot()};

    if (roots == _DataRoots)
    {
        return false;
    }

    _DataRoots = roots;
    _Facts.clear();
    return true;
}

auto MCSaves::ScenariosOf(MCCampaign campaign) -> const std::vector<MCScenario>&
{
    return ScenariosOf(campaign, InPlayCampaign());
}

auto MCSaves::ScenariosOf(MCCampaign campaign, const MCLookedCampaign& data) -> const std::vector<MCScenario>&
{
    std::optional<std::vector<MCScenario>>& scenarios = KeptFacts(data).Scenarios[static_cast<size_t>(campaign)];

    // Kept once read: one that can't be read yet (the game's data not found) is looked for again next time.
    if (!scenarios.has_value() || scenarios->empty())
    {
        scenarios = ReadScenarios(MasterFiles[static_cast<size_t>(campaign)], MCOptionalOf(data.Reader));
    }

    return *scenarios;
}

void MCSaves::ReadSave(MCSave& save, const MCSettings& settings, const MCLookedCampaign& data)
{
    const size_t campaign = static_cast<size_t>(settings.Campaign);
    // Port-only (SPEC-campaigns.md): a removed package's data can't be read: its save by its name's numbers alone.
    static const std::vector<MCScenario> None;
    const std::vector<MCScenario>& scenarios = data.Removed ? None : ScenariosOf(settings.Campaign, data);
    save.Campaign = settings.Campaign;
    save.ResourcePoints = settings.ResourcePoints;
    const int32_t missionNumber = settings.MissionNumber;
    // The game's own saves name their mission (the one begun or played); a named save is the briefing's it was made at.
    std::optional<size_t> scenario;

    if (missionNumber >= 0 && static_cast<size_t>(missionNumber) < scenarios.size())
    {
        scenario = static_cast<size_t>(missionNumber);
        // Port-only (stage 7): the mission it opens on is its number's (an after save's, the next one).
        save.OpensOperation = scenarios[*scenario].Operation;
        save.OpensMission = scenarios[*scenario].Mission;
        save.OpensScenario = scenarios[*scenario].File;
    }

    const auto byNumbers = [&](MCWhen when, uint32_t format)
    {
        const std::optional<std::pair<int32_t, int32_t>> numbers =
            NumbersBy(save.Name, LoadGameString(format, SaveNameLength));

        if (!numbers.has_value())
        {
            return false;
        }

        save.When = when;
        const auto found =
            std::ranges::find_if(scenarios, [&](const MCScenario& entry)
                                 { return entry.Operation == numbers->first && entry.Mission == numbers->second; });

        if (found != scenarios.end())
        {
            scenario = static_cast<size_t>(found - scenarios.begin());
        }
        else if (data.Removed)
        {
            save.Operation = numbers->first;
            save.Mission = numbers->second;
        }

        return true;
    };

    if (!byNumbers(MCWhen::Before, BeforeNames[campaign]) && !byNumbers(MCWhen::After, AfterNames[campaign]))
    {
        save.When = MCWhen::Named;
    }

    // A removed package's save: listed by its numbers, never loaded (Removed).
    if (data.Removed)
    {
        save.OpensOperation = save.Operation;
        save.OpensMission = save.Mission;
        save.Read = true;
        return;
    }

    if (!scenario.has_value())
    {
        SDL_Log("MCSaves: the save %s's mission %d isn't in its campaign", save.Name.c_str(), missionNumber);
        return;
    }

    NameMission(save, scenarios[*scenario], data);

    // A save whose number names no mission of its campaign opens on the one it names.
    if (save.OpensOperation == 0)
    {
        save.OpensOperation = save.Operation;
        save.OpensMission = save.Mission;
        save.OpensScenario = save.Scenario;
    }

    save.Read = true;
}

void MCSaves::NameMission(MCSave& save, const MCScenario& scenario)
{
    NameMission(save, scenario, InPlayCampaign());
}

void MCSaves::NameMission(MCSave& save, const MCScenario& scenario, const MCLookedCampaign& data)
{
    save.Operation = scenario.Operation;
    save.Mission = scenario.Mission;
    save.Scenario = scenario.File;
    auto [names, made] = KeptFacts(data).Named.try_emplace(Lowered(scenario.File));

    if (made)
    {
        MCMissionFacts facts = FactsOf(scenario.File, {}, MCOptionalOf(data.Reader));
        names->second = MCNamed{std::move(facts.Operation), std::move(facts.Mission)};
    }

    save.OperationName = names->second.Operation;
    save.MissionName = names->second.Mission;
}

auto MCSaves::Unsaved(MCCampaign campaign, int32_t mission, uint32_t points) -> MCSave
{
    MCSave save{.Campaign = campaign, .When = MCWhen::Named, .ResourcePoints = points};
    MCSaves& saves = Game();
    const std::vector<MCScenario>& scenarios = saves.ScenariosOf(campaign);

    if (mission < 0 || static_cast<size_t>(mission) >= scenarios.size())
    {
        SDL_Log("MCSaves: the campaign's mission %d isn't in its master mission file", mission);
        return save;
    }

    saves.NameMission(save, scenarios[static_cast<size_t>(mission)]);
    save.OpensOperation = save.Operation;
    save.OpensMission = save.Mission;
    save.OpensScenario = save.Scenario;
    save.Read = true;
    return save;
}

size_t MCSaves::MissionsOf(MCCampaign campaign)
{
    return static_cast<size_t>(std::ranges::count_if(ScenariosOf(campaign), &MCScenario::InCampaign));
}

std::string MCSaves::FirstScenarioOf(MCCampaign campaign)
{
    return FirstOf(ScenariosOf(campaign));
}

size_t MCSaves::MissionsOf(MCCampaign campaign, const std::optional<std::string>& package)
{
    return static_cast<size_t>(std::ranges::count_if(ScenariosOf(campaign, package), &MCScenario::InCampaign));
}

std::string MCSaves::FirstScenarioOf(MCCampaign campaign, const std::optional<std::string>& package)
{
    return FirstOf(ScenariosOf(campaign, package));
}

auto MCSaves::ScenariosOf(MCCampaign campaign, const std::optional<std::string>& package)
    -> const std::vector<MCScenario>&
{
    if (InPlay(package))
    {
        return ScenariosOf(campaign);
    }

    MCLookedCampaign data{.Package = package};

    if (package.has_value())
    {
        const std::vector<MCFanCampaign::MCPackage> installed = MCFanCampaign::Installed(MCFileSystem::GameRoot());
        const auto found = std::ranges::find(installed, *package, &MCFanCampaign::MCPackage::Id);

        if (found == installed.end())
        {
            static const std::vector<MCScenario> None;
            return None;
        }

        data.Name = found->Name;
    }

    // Read once, then kept (KeptFacts): the reader made only when they aren't.
    if (const std::optional<std::vector<MCScenario>>& kept = KeptFacts(data).Scenarios[static_cast<size_t>(campaign)];
        !kept.has_value() || kept->empty())
    {
        data.Reader = std::make_shared<MCFanCampaign::MCReader>(package);
    }

    return ScenariosOf(campaign, data);
}

auto MCSaves::ReadSolo(std::string name) -> MCSolo
{
    // Port-only (Redux HD): each step that stops it named, with the file it looked for, so its row says why (a
    // player's copies under other names, 28 Nov: listed by their files' names, nothing saying why).
    MCSolo solo{.Name = name,
                .Stop = {.Fault = MCSoloFault::Unreadable, .File = name + std::string(SoloExtension)},
                .MissionName = name};
    MCPacketFile packets;
    MCFitIniFile settings;
    const std::string soloPath = GamePath(SavePath, solo.Name, SoloExtension);
    solo.Files.push_back(soloPath);

    if (!OpenSettings(soloPath, packets, settings))
    {
        return solo;
    }

    const auto [missionNumber, points] = MissionAndPoints(settings);

    if (!missionNumber.has_value() || !points.has_value())
    {
        SDL_Log("MCSaves: the single mission %s names no mission or no points", soloPath.c_str());
        return solo;
    }

    // Its campaign of one mission, as the game loads it (MCLogistics::ReadCampaignStart's "campaign" and its name).
    const std::string master = std::format("{}{}", SoloMasterPrefix, solo.Name);
    const std::string masterFile = master + std::string(MissionExtension);
    solo.Files.push_back(GamePath(MissionPath, master, MissionExtension));
    const std::expected<std::vector<MCScenario>, int32_t> scenarios = OpenScenarios(master);

    // A campaign file listing no scenario (which the load can't read) doesn't have its mission.
    if (!scenarios.has_value() && scenarios.error() != MCMission::EmptyList)
    {
        solo.Stop = {
            .Fault = MCSoloFault::NoCampaign, .File = masterFile, .Missing = scenarios.error() == FILE_NOT_FOUND};
        return solo;
    }

    const size_t listed = scenarios.has_value() ? scenarios->size() : 0;

    if (*missionNumber < 0 || static_cast<size_t>(*missionNumber) >= listed)
    {
        SDL_Log("MCSaves: the single mission %s names mission %d, past its campaign file %s's %zu", soloPath.c_str(),
                *missionNumber, masterFile.c_str(), listed);
        solo.Stop = {.Fault = MCSoloFault::MissionPast, .File = masterFile};
        return solo;
    }

    solo.ResourcePoints = *points;
    solo.Units = ForceCount(settings, "Mechs", "NumMechs") + ForceCount(settings, "AssMechs", "NumAssMechs") +
                 ForceCount(settings, "Vehicles", "NumVehicles") +
                 ForceCount(settings, "AssVehicles", "NumAssVehicles");
    const std::string& scenario = (*scenarios)[static_cast<size_t>(*missionNumber)].File;
    solo.Files.push_back(GamePath(MissionPath, scenario, MissionExtension));
    MCMissionFacts facts = FactsOf(scenario, solo.Name);
    solo.Stop = std::move(facts.Stop);
    solo.Briefing = std::move(facts.Briefing);
    solo.Tons = facts.Tons;

    if (!solo.Briefing.empty())
    {
        solo.Files.push_back(GamePath(MissionPath, solo.Briefing));
    }

    // Named as its briefing heads it (with no title in 1998's layout it plays all the same, named by its briefing's
    // first heading, else by its file's); one whose briefing can't be read, by its file's.
    if (!facts.Title.empty())
    {
        solo.MissionName = std::move(facts.Title);
    }

    return solo;
}

auto MCSaves::SoloOf(std::string_view master) -> std::string
{
    const bool named = master.size() > SoloMasterPrefix.size() &&
                       Lowered(master.substr(0, SoloMasterPrefix.size())) == Lowered(SoloMasterPrefix);
    return named ? std::string(master.substr(SoloMasterPrefix.size())) : std::string();
}

auto MCSaves::StampOf(const std::string& gamePath) -> MCFileStamp
{
    MCFileStamp stamp{.File = MCFileSystem::Resolve(gamePath)};
    std::error_code error;
    stamp.There = std::filesystem::is_regular_file(stamp.File, error);

    // One in the game's archives (no file of its own) is there as long as they are: it stamps as missing, unchanged.
    if (stamp.There)
    {
        stamp.Size = std::filesystem::file_size(stamp.File, error);
        stamp.Written = error ? std::filesystem::file_time_type{} : std::filesystem::last_write_time(stamp.File, error);
    }

    if (error)
    {
        SDL_Log("MCSaves: %s's size and time can't be told (%s): read again each time", gamePath.c_str(),
                error.message().c_str());
        // Never equal to a stamp taken before: the single mission reads again.
        stamp.There = false;
        stamp.Written = std::filesystem::file_time_type::max();
    }

    return stamp;
}

auto MCSaves::KeptSolos() -> const std::vector<MCSolo>&
{
    // Whether every file a kept one's read opened is as it was then.
    const auto unchanged = [](const MCKeptSolo& solo)
    {
        for (size_t file = 0; file < solo.Stamps.size(); file++)
        {
            if (StampOf(solo.Solo.Files[file]) != solo.Stamps[file])
            {
                return false;
            }
        }

        return true;
    };

    std::vector<MCKeptSolo> kept;

    for (const MCFoundFile& found : MCFileSystem::FindFileSources(GamePath(SavePath, "*", SoloExtension)))
    {
        std::string name = MCFileSystem::ToUtf8(MCFileSystem::FromUtf8(found.Name).stem());
        std::string path = GamePath(SavePath, name, SoloExtension);
        const auto was = std::ranges::find(_KeptSolos, path, &MCKeptSolo::Path);

        if (was != _KeptSolos.end() && unchanged(*was))
        {
            kept.push_back(std::move(*was));
            continue;
        }

        MCKeptSolo read{.Path = std::move(path), .Solo = ReadSolo(std::move(name))};
        _SoloReads++;
        std::ranges::transform(read.Solo.Files, std::back_inserter(read.Stamps), StampOf);
        kept.push_back(std::move(read));
    }

    std::ranges::sort(kept, [](const MCKeptSolo& a, const MCKeptSolo& b)
                      { return Lowered(a.Solo.Name) < Lowered(b.Solo.Name); });
    _KeptSolos = std::move(kept);
    _Solo.clear();
    std::ranges::transform(_KeptSolos, std::back_inserter(_Solo), &MCKeptSolo::Solo);
    return _Solo;
}

const std::vector<MCSaves::MCSave>& MCSaves::All() const
{
    return _Saves;
}

std::vector<std::reference_wrapper<const MCSaves::MCSave>> MCSaves::Of(std::optional<MCCampaign> campaign) const
{
    return Of(campaign, MCFanCampaign::InPlayId());
}

std::vector<std::reference_wrapper<const MCSaves::MCSave>> MCSaves::Of(std::optional<MCCampaign> campaign,
                                                                       const std::optional<std::string>& package) const
{
    std::vector<std::reference_wrapper<const MCSave>> saves;

    for (const MCSave& save : _Saves)
    {
        // A save that can't be read is every campaign's: it can be deleted wherever it's listed.
        if (save.Package == package && (!campaign.has_value() || !save.Read || save.Campaign == *campaign))
        {
            saves.emplace_back(save);
        }
    }

    return saves;
}

MCOptionalRef<const MCSaves::MCSave> MCSaves::Latest(std::optional<MCCampaign> campaign) const
{
    return Latest(campaign, MCFanCampaign::InPlayId());
}

MCOptionalRef<const MCSaves::MCSave> MCSaves::Latest(std::optional<MCCampaign> campaign,
                                                     const std::optional<std::string>& package) const
{
    const auto found = std::ranges::find_if(_Saves,
                                            [&](const MCSave& save)
                                            {
                                                return save.Read && !save.Removed && save.Package == package &&
                                                       (!campaign.has_value() || save.Campaign == *campaign);
                                            });
    return found != _Saves.end() ? MCOptionalRef<const MCSave>(*found) : std::nullopt;
}

MCOptionalRef<const MCSaves::MCSave> MCSaves::LatestOfAll() const
{
    const auto found = std::ranges::find_if(_Saves, [](const MCSave& save) { return save.Read && !save.Removed; });
    return found != _Saves.end() ? MCOptionalRef<const MCSave>(*found) : std::nullopt;
}

MCOptionalRef<const MCSaves::MCSave> MCSaves::Find(std::string_view name) const
{
    return Find(name, MCFanCampaign::InPlayId());
}

MCOptionalRef<const MCSaves::MCSave> MCSaves::Find(std::string_view name,
                                                   const std::optional<std::string>& package) const
{
    const std::string wanted = Lowered(name);
    const auto found = std::ranges::find_if(_Saves, [&](const MCSave& save)
                                            { return save.Package == package && Lowered(save.Name) == wanted; });
    return found != _Saves.end() ? MCOptionalRef<const MCSave>(*found) : std::nullopt;
}

auto MCSaves::WrittenOver(std::string_view name) const -> MCWrittenOver
{
    if (const MCOptionalRef<const MCSave> listed = Find(name); listed.has_value())
    {
        return {.Exists = true, .Listed = listed};
    }

    if (!CanName(name) || !FileExists(SaveFile(name)))
    {
        return {};
    }

    const std::filesystem::path file = MCFileSystem::Resolve(SaveFile(name));

    for (const MCSeen& seen : _Seen | std::views::filter([](const MCSeen& entry) { return InPlay(entry.Package); }))
    {
        std::error_code error;

        if (std::filesystem::equivalent(seen.File, file, error))
        {
            return {.Exists = true, .Listed = Find(seen.Name)};
        }

        if (error)
        {
            SDL_Log("MCSaves: the save %s can't be told from %s (%s)", MCFileSystem::ToUtf8(seen.File).c_str(),
                    MCFileSystem::ToUtf8(file).c_str(), error.message().c_str());
        }
    }

    return {.Exists = true};
}

bool MCSaves::Delete(std::string_view name)
{
    return Delete(name, MCFanCampaign::InPlayId());
}

bool MCSaves::Delete(std::string_view name, const std::optional<std::string>& package)
{
    // Port-only (Redux HD): a name with a folder's mark in it names another save's file (the list leaves such files
    // off).
    if (name.find_first_of(FolderMarks) != std::string_view::npos)
    {
        SDL_Log("MCSaves: the save %.*s isn't deleted: its name names another file", static_cast<int>(name.size()),
                name.data());
        return false;
    }

    // The original cleared the file's read-only attribute first. Port-only (SPEC-campaigns.md): another campaign's save
    // where its campaign keeps it.
    const std::string file = SaveFile(name);
    const bool removed = !InPlay(package) ? MCFanCampaign::MCReader(package).RemoveSave(file)
                         : _Remove        ? _Remove(file)
                                          : MCFileSystem::RemoveSave(file);

    if (!removed)
    {
        SDL_Log("MCSaves: the save %.*s couldn't be deleted", static_cast<int>(name.size()), name.data());
        return false;
    }

    // Port-only (Redux HD): taken off the list as it goes (a look under way taken in first), the folder not looked at
    // again in DELETE's press.
    FinishLook();
    const std::string deleted = Lowered(name);
    std::erase_if(_Seen, [&](const MCSeen& seen) { return seen.Package == package && Lowered(seen.Name) == deleted; });
    std::erase_if(_Saves, [&](const MCSave& save) { return save.Package == package && Lowered(save.Name) == deleted; });
    _Revision++;
    return true;
}

bool MCSaves::HasRoom() const
{
    if (_Room)
    {
        return _Room() >= RoomForASave;
    }

    std::error_code error;
    const std::filesystem::path root =
        MCFileSystem::UserRoot().empty() ? MCFileSystem::GameRoot() : MCFileSystem::UserRoot();
    const std::filesystem::space_info space = std::filesystem::space(root, error);

    if (error)
    {
        SDL_Log("MCSaves: the room on %s's disk can't be told (%s)", MCFileSystem::ToUtf8(root).c_str(),
                error.message().c_str());
        return true;
    }

    return space.available >= RoomForASave;
}

MCSaves::MCWritten MCSaves::Write(std::string_view name)
{
    if (const std::optional<MCWritten> refused = BeginWrite(name); refused.has_value())
    {
        return *refused;
    }

    FinishLook();
    return WriteEnded().value_or(MCWritten::Failed);
}

std::optional<MCSaves::MCWritten> MCSaves::BeginWrite(std::string_view name)
{
    if (!CanName(name))
    {
        SDL_Log("MCSaves: '%.*s' can't name a save's file", static_cast<int>(name.size()), name.data());
        return MCWritten::BadName;
    }

    if (!HasRoom())
    {
        SDL_Log("MCSaves: no room on the disk to save %.*s", static_cast<int>(name.size()), name.data());
        return MCWritten::DiskFull;
    }

    // A look under way taken in first; the save then read again whatever its file's size and time say (a disk whose
    // times are coarse may give the old one's).
    FinishLook();
    _Written.reset();
    std::expected<MCMissionLogisticsBridge::MCSaveParts, int32_t> parts = MCMissionLogisticsBridge::PackSaveGame(name);

    if (!parts.has_value())
    {
        // Only memory was touched: the saves on the disk, and the list, are as they were.
        return WrittenOf(name, parts.error());
    }

    const std::string written = Lowered(name);
    std::erase_if(_Seen, [&](const MCSeen& seen) { return InPlay(seen.Package) && Lowered(seen.Name) == written; });
    _Look = std::make_unique<MCLookJob>();
    MCLookJob& look = *_Look;
    look.Writing = std::string(name);
    look.Thread = std::jthread(
        [&look, parts = std::move(*parts), folder = SavePath, known = _Seen, commit = _Commit,
         campaigns = CampaignsToLook()]() mutable
        {
            look.Committed = commit ? commit(parts) : MCMissionLogisticsBridge::CommitSave(parts);
            look.Looked = LookIn(folder, known, std::move(campaigns));
            look.Done.store(true, std::memory_order_release);
        });
    return std::nullopt;
}

std::optional<MCSaves::MCWritten> MCSaves::WriteEnded()
{
    Update();
    return std::exchange(_Written, std::nullopt);
}

MCSaves::MCWritten MCSaves::WrittenOf(std::string_view name, int32_t result) const
{
    if (result == 0)
    {
        return MCWritten::Saved;
    }

    SDL_Log("MCSaves: saving %.*s failed (%d)", static_cast<int>(name.size()), name.data(), result);
    return HasRoom() ? MCWritten::Failed : MCWritten::DiskFull;
}

std::optional<std::string> MCSaves::FreeName()
{
    for (int32_t number = 0; number < DefaultNames; number++)
    {
        std::string candidate = MCFormatPrintf(LoadGameString(DefaultName, DefaultNameLength).c_str(), number);
        candidate.resize(std::min(candidate.size(), MaxDefaultNameLength));

        if (!FileExists(SaveFile(candidate)))
        {
            return candidate;
        }
    }

    return std::nullopt;
}

bool MCSaves::CanName(std::string_view name)
{
    // The characters no file system's name takes, or that would put the save in another folder.
    constexpr std::string_view NotInAName = "\\/:*?\"<>|";

    if (name.empty() || name.find_first_not_of(' ') == std::string_view::npos ||
        name.find_first_of(NotInAName) != std::string_view::npos ||
        std::ranges::any_of(name, [](char letter) { return IsControl(letter); }))
    {
        return false;
    }

    // Windows drops a name's last dots and spaces, so "Kaio." would save as another name ("." and ".." are folders).
    if (name.back() == '.' || name.back() == ' ')
    {
        return false;
    }

    // A device's name is a file's whatever its extension ("con.sav", "LPT1 .txt"): the part before the first dot,
    // without its last spaces.
    std::string stem = Lowered(name.substr(0, name.find('.')));
    stem.erase(stem.find_last_not_of(' ') + 1);

    if (std::ranges::find(Devices, stem) != Devices.end())
    {
        return false;
    }

    const std::string_view numbered(stem);
    return !(numbered.size() > NumberedDeviceLength &&
             std::ranges::find(NumberedDevices, numbered.substr(0, NumberedDeviceLength)) != NumberedDevices.end() &&
             std::ranges::find(DeviceNumbers, numbered.substr(NumberedDeviceLength)) != DeviceNumbers.end());
}

uint64_t MCSaves::Revision() const
{
    return _Revision;
}

std::string MCSaves::PointsText(uint32_t points)
{
    constexpr size_t Group = 3;
    std::string digits = std::to_string(points);

    for (size_t at = digits.size(); at > Group; at -= Group)
    {
        digits.insert(at - Group, 1, ThousandsMark);
    }

    return digits;
}

std::string_view MCSaves::CampaignName(MCCampaign campaign)
{
    return campaign == MCCampaign::Expansion ? "Expansion campaign" : "Original campaign";
}

std::string_view MCSaves::CampaignShortName(MCCampaign campaign)
{
    return campaign == MCCampaign::Expansion ? "Expansion" : "Original";
}

std::string MCSaves::DateText(SDL_Time saved) const
{
    if (saved == 0)
    {
        return {};
    }

    const SDL_DateTime date = LocalOf(saved);
    const std::string time = std::format("{:02}:{:02}", date.hour, date.minute);

    switch (DayOf(date, Now()))
    {
        case MCDay::Today:
            return "Today " + time;
        case MCDay::Yesterday:
            return "Yesterday " + time;
        case MCDay::ThisYear:
            return std::format("{} {} {}", date.day, MonthOf(date), time);
        case MCDay::Earlier:
            break;
    }

    return std::format("{} {} {}", date.day, MonthOf(date), date.year);
}

std::string MCSaves::DateSentence(SDL_Time saved) const
{
    if (saved == 0)
    {
        return {};
    }

    const SDL_DateTime date = LocalOf(saved);
    const std::string time = std::format("{:02}:{:02}", date.hour, date.minute);

    switch (DayOf(date, Now()))
    {
        case MCDay::Today:
            return "today at " + time;
        case MCDay::Yesterday:
            return "yesterday at " + time;
        case MCDay::ThisYear:
            return std::format("on {} {} at {}", date.day, MonthOf(date), time);
        case MCDay::Earlier:
            break;
    }

    return std::format("on {} {} {}", date.day, MonthOf(date), date.year);
}

void MCSaves::SetClock(std::function<SDL_Time()> clock)
{
    _Clock = std::move(clock);
}

SDL_Time MCSaves::Now() const
{
    if (_Clock)
    {
        return _Clock();
    }

    SDL_Time now = 0;

    if (!SDL_GetCurrentTime(&now))
    {
        SDL_Log("MCSaves: the time now can't be told: %s", SDL_GetError());
    }

    return now;
}

MCSavedGameLoad MCSaves::LoadSavedGameAhead(std::string_view name, bool campaign)
{
    MCSavedGameLoad load{.Result = std::make_shared<int32_t>(NotLoaded)};
    load.Job.push_back(
        {.Part = "saves.check",
         .Run = [name = std::string(name), campaign, result = load.Result]
         {
             const std::string_view extension = campaign ? SaveExtension : SoloExtension;
             const std::string gamePath = GamePath(SavePath, name, extension);
             MCPacketFile packets;
             MCFitIniFile settings;

             // Port-only (Redux HD): the save checked before the campaign playing is let go (the load empties its lists
             // as it begins, and a refused one leaves no campaign): one that doesn't open, whose checksum is wrong or
             // whose settings don't read, or that the load would refuse later (MCLogistics::RefusalAhead: a mission
             // past its campaign's end, too many copies of a unit, a component entry gone), is refused with the
             // campaign kept, RETURN TO GAME back to it.
             MCTelemetry::MCRefusedLoad refused{.Kind = std::string(extension.substr(1)), .Player = true};

             if (!OpenSettings(gamePath, packets, settings))
             {
                 refused.Reason = FileExists(gamePath) ? MCTelemetry::MCLoadRefusal::Unreadable
                                                       : MCTelemetry::MCLoadRefusal::Unopened;
             }
             else
             {
                 refused.Bytes = packets.FileSize();
                 refused.Packets = packets.GetNumPackets();

                 if (MCLogistics::RefusalAhead(name, !campaign, settings, refused) == 0)
                 {
                     std::vector<MCScreenChange::MCPiece> pieces{{.Run = [campaign]
                                                                  {
                                                                      Solo = !campaign;
                                                                      LastLogisticsMissionState = 0;
                                                                  }}};
                     std::ranges::move(GlobalLog()->LoadCampaignPieces(name, extension, false, true, result),
                                       std::back_inserter(pieces));
                     MCScreenChange::RunNext(std::move(pieces));
                     return;
                 }
             }

             SDL_Log("MCSaves: the save %s isn't loaded; the campaign playing is kept", gamePath.c_str());
             *result = RefusedUnread;
             MCTelemetry::LoadRefused(refused);
         }});
    return load;
}

bool MCSaves::ShowSavedGame(int32_t result)
{
    SoundSystem()->StopDigitalMusic();

    if (result != 0)
    {
        return false;
    }

    GlobalLog()->SetUpBriefingScreen();
    SoundSystem()->PlayDigitalMusic(BriefingMusic, true);
    return true;
}
