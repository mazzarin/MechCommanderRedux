#include "stdafx.h"
#include "MCContentFixture.h"
#include "MCGameFilesFixture.h"
#include "MCScratchFolder.h"
#include "MCTest.h"
#include "TestGame.h"
#include "gameos/MCSoundResource.h"
#include "lib/MCFastFileSet.h"
#include "lib/MCFile.h"
#include "main/MCFanCampaign.h"
#include "main/MCGameContext.h"
#include "main/MCSystemConfig.h"
#include "platform/MCFileSystem.h"

// A fan campaign (SPEC-campaigns.md): a package of the files a fan release changed, in the install's Campaigns\<id>\,
// played over the install's data as its authors copied their files over their game folder (MCFileSystem::
// SetCampaignRoots): its loose files, then the install's, then the archives of both in name order, a package's archive
// named as the install's in its place; the game's writes in the user folder's Campaigns\<id>\, but the player's own
// files (main/MCFanCampaign.h).

namespace
{
    using namespace MCContentFixture;
    using namespace MCGameFilesFixture;

    constexpr std::string_view Group = "mc_fan_campaign_tests";

    /// <summary>The package the tests play, and its name in its campaign.json.</summary>
    constexpr std::string_view Id = "fan-pack";
    constexpr std::string_view Name = "Fan Pack 1.0";

    /// <summary>The files a campaign gives: its campaign and start files, and a briefing.</summary>
    constexpr std::string_view CampaignMaster = "data\\missions\\mechcmdr1.fit";
    constexpr std::string_view StartFile = "data\\savegame\\start0.pkk";
    constexpr std::string_view Briefing = "data\\missions\\brf0101.txt";
    constexpr std::string_view GameSystem = "data\\missions\\gamesys.fit";
    constexpr std::string_view LooseFile = "data\\missions\\loose.fit";
    /// <summary>A music track: the install's WAV, the package's FLAC (as the import writes a package's music).</summary>
    constexpr std::string_view Music = "data\\sound\\music48.wav";
    constexpr std::string_view PackagedMusic = "MUSIC48.flac";

    /// <summary>A save of the game's own campaigns in the user folder, one the install ships, and one of the campaign's.</summary>
    constexpr std::string_view OwnSave = "data\\savegame\\mine.sav";
    constexpr std::string_view ShippedSave = "data\\savegame\\shipped.sav";
    constexpr std::string_view PackageSave = "data\\savegame\\packaged.sav";
    constexpr std::string_view CampaignSave = "data\\savegame\\fan.sav";

    /// <summary>A player's own file (MCFileSystem::IsPlayersFile) a package holds, which it may never give.</summary>
    constexpr std::string_view PackagedKeys = "keys.cfg";

    /// <summary>The install's game: two of the original's archives, its loose files, a save it ships.</summary>
    void WriteInstall(const std::filesystem::path& folder)
    {
        Write(folder / "SYSTEM.CFG", "the install's system");
        WriteArchive(folder / "ART.FST",
                     {{"data\\art\\a.tga", "the install's art"}, {"data\\art\\b.tga", "the install's art"}});
        WriteArchive(folder / "MISSION.FST", {{GameSystem, "the install's game system"},
                                              {Briefing, "the install's briefing"},
                                              {CampaignMaster, "the install's campaign"}});
        Write(folder / "data" / "savegame" / "START0.PKK", "the install's start");
        Write(folder / "data" / "missions" / "loose.fit", "the install's loose");
        Write(folder / "data" / "savegame" / "shipped.sav", "a save the install ships");
        Write(folder / "data" / "sound" / "MUSIC48.WAV", "the install's music");
    }

    /// <summary>The package's folder in <paramref name="install"/>.</summary>
    std::filesystem::path PackageIn(const std::filesystem::path& install)
    {
        return install / MCFileSystem::FromUtf8(MCFanCampaign::Folder) / MCFileSystem::FromUtf8(Id);
    }

    /// <summary>
    /// A package as the import makes it, in <paramref name="install"/>'s Campaigns\: its campaign.json; its SYSTEM.CFG,
    /// campaign and start files loose; 00_FAN.FST, named before the original's archives; its own ART.FST in place of
    /// the install's; ZFAN.FST, named after them; a music track's FLAC; and a save and a player's own file (keys.cfg),
    /// which a package never carries.
    /// </summary>
    void WritePackage(const std::filesystem::path& install)
    {
        const std::filesystem::path package = PackageIn(install);
        Write(package / MCFileSystem::FromUtf8(MCFanCampaign::Manifest),
              std::format(R"({{"id": "{}", "name": "{}", "version": "1"}})", Id, Name));
        Write(package / "SYSTEM.CFG", "the package's system");
        WriteArchive(package / "00_FAN.FST",
                     {{"data\\art\\a.tga", "the package's early art"}, {GameSystem, "the package's game system"}});
        WriteArchive(package / "ART.FST", {{"data\\art\\a.tga", "the package's ART.FST"},
                                           {"data\\art\\c.tga", "only the package's ART.FST"}});
        WriteArchive(package / "ZFAN.FST",
                     {{Briefing, "the package's late briefing"}, {"data\\art\\z.tga", "the package's new art"}});
        Write(package / "data" / "missions" / "mechcmdr1.fit", "the package's campaign");
        Write(package / "data" / "savegame" / "start0.pkk", "the package's start");
        Write(package / "data" / "savegame" / "packaged.sav", "a save in the package");
        Write(package / "data" / "sound" / PackagedMusic, "the package's music");
        Write(package / PackagedKeys, "the package's controls");
    }

    /// <summary>An install holding the package, and the user folder with a save of the game's own campaigns.</summary>
    struct MCCampaignFolders
    {
        explicit MCCampaignFolders(std::string_view name)
            : Install(Group, std::string(name) + "-install"), User(Group, std::string(name) + "-user")
        {
            WriteInstall(Install.Path());
            WritePackage(Install.Path());
            Write(User.Path() / "data" / "savegame" / "mine.sav", "the player's save of the game's own campaign");
            Write(User.Path() / "prefs.cfg", "the player's settings");
        }

        /// <summary>Where the campaign's writes go: the user folder's Campaigns\&lt;id&gt;.</summary>
        std::filesystem::path Writes() const
        {
            return User.Path() / MCFileSystem::FromUtf8(MCFanCampaign::Folder) / MCFileSystem::FromUtf8(Id);
        }

        MCScratchFolder Install;
        MCScratchFolder User;
    };

    /// <summary>
    /// The game's files set up as the start sets them (Main.cpp): the install and the user folder, the package played
    /// when <paramref name="campaign"/> (as --campaign names it), and every FastFile opened as SystemInit opens them.
    /// Undone with the scope.
    /// </summary>
    class MCCampaignFiles
    {
    public:
        explicit MCCampaignFiles(const MCCampaignFolders& folders, bool campaign = true)
        {
            _Scope.Context().SetFiles(std::make_unique<MCDiskFileSource>());
            _Scope.Context().SetFastFiles(std::make_unique<MCFastFileSet>());
            MCFileSystem::SetGameRoot(folders.Install.Path());
            MCFileSystem::SetUserRoot(folders.User.Path());
            MCFanCampaign::Play(campaign ? MCFanCampaign::Choose(folders.Install.Path(), folders.User.Path(), Id)
                                         : std::nullopt);
            OpenGameFastFiles();
        }

    private:
        MCTestContextScope _Scope;
    };
}

/// <summary>
/// A fan campaign plays as if its files were copied over the game folder: a file is read from the package's loose
/// files, then the install's, then the archives of both in name order (00_FAN.FST before the install's, ZFAN.FST after
/// them, and the package's ART.FST in place of the install's, its files alone); a music track's FLAC in the package
/// plays in place of the install's WAV; a file the game wrote for the campaign comes first.
/// </summary>
TEST_CASE("fan campaign: its files play over the install's, loose first, then every archive in name order")
{
    const MCCampaignFolders folders("lookup");
    const MCCampaignFiles files(folders);

    CHECK((MCFileSystem::FindFiles("*.fst") ==
           std::vector<std::string>{"00_FAN.FST", "ART.FST", "MISSION.FST", "ZFAN.FST"}));
    CHECK(IsFile(MCFileSystem::Resolve("art.fst"), PackageIn(folders.Install.Path()) / "ART.FST"));
    CHECK(IsFile(MCFileSystem::Resolve("MISSION.FST"), folders.Install.Path() / "MISSION.FST"));

    // Loose: the package's, then the install's.
    CHECK(GameFile("system.cfg") == "the package's system");
    CHECK(GameFile(CampaignMaster) == "the package's campaign");
    CHECK(GameFile(StartFile) == "the package's start");
    CHECK(GameFile(LooseFile) == "the install's loose");

    // The archives in name order: 00_FAN.FST first, the package's ART.FST in place of the install's.
    CHECK(GameFile("data\\art\\a.tga") == "the package's early art");
    CHECK(GameFile(GameSystem) == "the package's game system");
    CHECK(!GameFile("data\\art\\b.tga"));
    CHECK(GameFile("data\\art\\c.tga") == "only the package's ART.FST");
    CHECK(GameFile(Briefing) == "the install's briefing");
    CHECK(GameFile("data\\art\\z.tga") == "the package's new art");

    // A music track's FLAC in the package plays in place of the install's WAV (gameos/MCSoundResource.h).
    const std::optional<std::filesystem::path> music = MCSoundResource::FlacInPlaceOf(Music);
    REQUIRE(music.has_value());
    CHECK(IsFile(*music, PackageIn(folders.Install.Path()) / "data" / "sound" / PackagedMusic));

    // A file the game wrote for the campaign comes first.
    Write(folders.Writes() / "data" / "missions" / "mechcmdr1.fit", "the campaign's own write");
    CHECK(GameFile(CampaignMaster) == "the campaign's own write");
}

/// <summary>
/// Without a campaign the game's own data plays as before: the package isn't read, though it's in the install's
/// folder.
/// </summary>
TEST_CASE("fan campaign: the game's own campaigns never read a package")
{
    const MCCampaignFolders folders("own");
    const MCCampaignFiles files(folders, false);

    CHECK(MCFileSystem::CampaignRoot().empty());
    CHECK((MCFileSystem::FindFiles("*.fst") == std::vector<std::string>{"ART.FST", "MISSION.FST"}));
    CHECK(GameFile("system.cfg") == "the install's system");
    CHECK(GameFile(CampaignMaster) == "the install's campaign");
    CHECK(GameFile(StartFile) == "the install's start");
    CHECK(GameFile("data\\art\\a.tga") == "the install's art");
    CHECK(!MCSoundResource::FlacInPlaceOf(Music).has_value());
    CHECK((MCFileSystem::FindFiles("data\\savegame\\*.sav") == std::vector<std::string>{"mine.sav", "shipped.sav"}));
}

/// <summary>
/// Nothing the game does in a campaign reaches the install or the package, nor the user folder but the player's own
/// files: a file created, one readied for update (copied from the package first), a rename, a copy, a delete and a new
/// folder all happen in the campaign's folder; PREFS.CFG and the registry's file stay in the user folder; the game's
/// own campaigns' save there stays byte for byte.
/// </summary>
TEST_CASE("fan campaign: the game writes its campaign's folder, and the player's own files in the user folder")
{
    const MCCampaignFolders folders("writes");
    const std::map<std::string, std::string> installBefore = FolderContents(folders.Install.Path());
    const std::map<std::string, std::string> userBefore = FolderContents(folders.User.Path());
    {
        const MCCampaignFiles files(folders);
        const std::filesystem::path writes = folders.Writes();

        MCFile created;
        REQUIRE_EQ(created.Create("data\\savegame\\new.pkk"), NO_ERR);
        const std::string_view text = "the campaign's start of a mission";
        created.Write(std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
        created.Close();
        CHECK(Read(writes / "data" / "savegame" / "new.pkk") == text);

        const std::filesystem::path updated = MCFileSystem::ResolveWrite(CampaignMaster, true);
        CHECK(IsFile(updated, writes / "data" / "missions" / "mechcmdr1.fit"));
        CHECK(Read(updated) == "the package's campaign");
        CHECK(MCFileSystem::RenameFile(StartFile, "data\\savegame\\renamed.pkk"));
        CHECK(Read(writes / "data" / "savegame" / "renamed.pkk") == "the package's start");
        CHECK(MCFileSystem::CopyFile(LooseFile, "data\\missions\\copy.fit"));
        CHECK(Read(writes / "data" / "missions" / "copy.fit") == "the install's loose");
        CHECK(!MCFileSystem::RemoveFile("ZFAN.FST"));
        CHECK(MCFileSystem::Exists("ZFAN.FST"));
        CHECK(MCFileSystem::MakeDirectory("data\\temp"));
        CHECK(std::filesystem::is_directory(writes / "data" / "temp"));

        // The player's own files: the user folder's, as without a campaign; a package's never read, listed or copied.
        CHECK(IsFile(MCFileSystem::Resolve("PREFS.CFG"), folders.User.Path() / "prefs.cfg"));
        CHECK(MCFileSystem::ResolveWrite("registry.cfg", false) == folders.User.Path() / "registry.cfg");
        CHECK(!MCFileSystem::Exists(PackagedKeys));
        CHECK(MCFileSystem::ResolveWrite(PackagedKeys, true) == folders.User.Path() / PackagedKeys);
        CHECK(!std::filesystem::exists(folders.User.Path() / PackagedKeys));
        CHECK((MCFileSystem::FindFiles("*.cfg") == std::vector<std::string>{"prefs.cfg", "SYSTEM.CFG"}));
        CHECK(MCFileSystem::IsPlayersFile("prefs.cfg"));
        CHECK(MCFileSystem::IsPlayersFile(".\\internet.cfg"));
        CHECK(!MCFileSystem::IsPlayersFile("SYSTEM.CFG"));
        CHECK(!MCFileSystem::IsPlayersFile("data\\prefs.cfg"));
        CHECK(!MCFileSystem::IsPlayersFile("ART.FST"));
    }

    CHECK(FolderContents(folders.Install.Path()) == installBefore);
    std::map<std::string, std::string> userAfter = FolderContents(folders.User.Path());
    std::erase_if(userAfter, [](const auto& file) { return file.first.starts_with(MCFanCampaign::Folder); });
    CHECK(userAfter == userBefore);
}

/// <summary>
/// A campaign's saves are its own: LOAD lists the campaign folder's alone, not the game's own campaigns' in the user
/// folder, the install's or the package's; deleting one never touches the install. Without the campaign the game's own
/// are there as before.
/// </summary>
TEST_CASE("fan campaign: its saves are its own")
{
    const MCCampaignFolders folders("saves");
    Write(folders.Writes() / "data" / "savegame" / "fan.sav", "the campaign's save");
    {
        const MCCampaignFiles files(folders);
        CHECK((MCFileSystem::FindFiles("data\\savegame\\*.sav") == std::vector<std::string>{"fan.sav"}));
        CHECK(MCFileSystem::Exists(CampaignSave));
        CHECK(!MCFileSystem::Exists(OwnSave));
        CHECK(!MCFileSystem::Exists(ShippedSave));
        CHECK(!MCFileSystem::Exists(PackageSave));
        CHECK(!GameFile(ShippedSave));
        CHECK(MCFileSystem::ResolveWrite(ShippedSave, true) == folders.Writes() / "data" / "savegame" / "shipped.sav");
        CHECK(!std::filesystem::exists(folders.Writes() / "data" / "savegame" / "shipped.sav"));

        CHECK(MCFileSystem::RemoveSave(ShippedSave));
        CHECK(std::filesystem::is_regular_file(folders.Install.Path() / "data" / "savegame" / "shipped.sav"));
        CHECK(MCFileSystem::RemoveSave(CampaignSave));
        CHECK(!std::filesystem::exists(folders.Writes() / "data" / "savegame" / "fan.sav"));
    }

    const MCCampaignFiles own(folders, false);
    CHECK((MCFileSystem::FindFiles("data\\savegame\\*.sav") == std::vector<std::string>{"mine.sav", "shipped.sav"}));
}

/// <summary>
/// A start with --campaign plays the campaign it names; a package the install doesn't have (removed) and a name no
/// package can have play the game's own. A package is its folder holding a campaign.json that names it.
/// </summary>
TEST_CASE("fan campaign: a start plays the one named, else the game's own")
{
    for (const std::string_view id : {"dh42", "x-ray-dsc", "a", "0", "abcdefghijklmnopqrstuvwxyz012345"})
    {
        MCTest::Scope scope(id);
        CHECK(MCFanCampaign::IsId(id));
    }

    for (const std::string_view id :
         {"", "-x", "DH42", "a/b", "a\\b", "..", ".", "a b", "a.b", "a:b", "abcdefghijklmnopqrstuvwxyz0123456"})
    {
        MCTest::Scope scope(id);
        CHECK(!MCFanCampaign::IsId(id));
    }

    const MCCampaignFolders folders("choose");
    const std::filesystem::path install = folders.Install.Path();
    const std::filesystem::path user = folders.User.Path();

    const auto found = MCFanCampaign::Find(install, user, Id);
    REQUIRE(found.has_value());
    CHECK_EQ(found->Id, std::string(Id));
    CHECK_EQ(found->Name, std::string(Name));
    CHECK(found->Package == PackageIn(install));
    CHECK(found->Writes == folders.Writes());

    // The one named, else the game's own (none played).
    CHECK(MCFanCampaign::Choose(install, user, Id).has_value());

    for (const std::string_view id : {"removed", "../fan-pack", "FAN-PACK", ""})
    {
        MCTest::Scope scope(id);
        CHECK(!MCFanCampaign::Choose(install, user, id).has_value());
    }

    // A folder isn't a package without a campaign.json naming it.
    const std::filesystem::path manifest = PackageIn(install) / MCFileSystem::FromUtf8(MCFanCampaign::Manifest);

    for (const std::string_view text :
         {R"({"id": "another"})", R"({"name": "Fan Pack"})", R"({"id": 7})", "[1, 2]", "{\"id\": \"fan-pack\"", ""})
    {
        MCTest::Scope scope(text);
        Write(manifest, text);
        CHECK(!MCFanCampaign::Find(install, user, Id).has_value());
    }

    Write(manifest, R"({"id": "fan-pack"})");
    const auto unnamed = MCFanCampaign::Find(install, user, Id);
    REQUIRE(unnamed.has_value());
    CHECK_EQ(unnamed->Name, std::string(Id));
    std::filesystem::remove(manifest);
    CHECK(!MCFanCampaign::Find(install, user, Id).has_value());
}
