#include "stdafx.h"
#include "MCContentFixture.h"
#include "MCScratchFolder.h"
#include "MCTest.h"
#include "lib/MCSha256.h"
#include "platform/MCFileSystem.h"
#include "update/MCContentFolder.h"
#include "update/MCContentList.h"
#include "update/MCContentPlan.h"
#include "update/MCInstalled.h"
#include "update/MCReleaseFile.h"
#include "update/MCSignedFile.h"
#include "update/MCUpdateJson.h"

#include <regex>

namespace
{
    using MCContentFixture::KeyList;
    using MCContentFixture::KeyPair;
    using MCContentPlan::MCAction;
    using MCContentSwap::MCKeep;

    /// <summary>A scratch folder of the test's own, deleted with it.</summary>
    class ScratchFolder : public MCScratchFolder
    {
    public:
        explicit ScratchFolder(std::string_view name) : MCScratchFolder("mc_content_update_tests", name) {}
    };

    MCReleaseFile::MCRelease Release(uint64_t number)
    {
        MCReleaseFile::MCRelease release;
        release.Number = number;
        release.Version = std::format("0.2.{}", number);
        release.Notes = "Fixes.";
        release.List = MCSha256::Of(std::format("list {}", number));
        release.ListSize = 1000 + number;
        release.Programs["mac"] = MCReleaseFile::MCProgram{.Build = 500 + number, .Size = 7'000'000};
        release.Programs["windows"] = MCReleaseFile::MCProgram{.Build = 500 + number,
                                                               .Size = 12'000'000,
                                                               .Sha256 = MCSha256::Of("setup"),
                                                               .Url = "https://example.invalid/setup.exe",
                                                               .Silent = "/VERYSILENT"};
        return release;
    }

    /// <summary><c>release.json</c> at <paramref name="issue"/>, current release <paramref name="current"/>, signed.</summary>
    std::string Releases(const KeyPair& key, uint64_t issue, uint64_t current,
                         std::optional<std::pair<uint64_t, double>> rollout = std::nullopt)
    {
        MCReleaseFile::MCReleases releases{.Format = 1, .Issue = issue, .Current = Release(current)};

        if (rollout)
        {
            releases.Rollout = Release(rollout->first);
            releases.RolloutShare = rollout->second;
        }

        return key.Envelope(MCSignedFile::ReleaseType, MCReleaseFile::ReleasesPayload(releases));
    }

    std::string Base64Of(std::string_view text)
    {
        return MCUpdateJson::ToBase64(std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
    }

    /// <summary>Writes <paramref name="text"/> as the whole of a file, its folders made (the content fixture's).</summary>
    constexpr auto& WriteText = MCContentFixture::Write;

    /// <summary>A listed file with <paramref name="text"/> as its bytes.</summary>
    MCContentList::MCFile Listed(std::string path, std::string_view text, std::string zip = "base-1.zip",
                                 std::string set = std::string(MCContentList::GameSet))
    {
        return MCContentList::MCFile{.Path = std::move(path),
                                     .Set = std::move(set),
                                     .Size = text.size(),
                                     .Sha256 = MCSha256::Of(text),
                                     .Zip = std::move(zip)};
    }

    std::optional<MCContentPlan::MCStep> StepFor(const MCContentPlan::MCPlan& plan, std::string_view path)
    {
        const auto found = std::ranges::find(plan.Steps, path, &MCContentPlan::MCStep::Path);
        return found == plan.Steps.end() ? std::nullopt : std::optional(*found);
    }

    std::optional<MCAction> ActionFor(const MCContentPlan::MCPlan& plan, std::string_view path)
    {
        const std::optional<MCContentPlan::MCStep> step = StepFor(plan, path);
        return step ? std::optional(step->Action) : std::nullopt;
    }

    const std::set<std::string, std::less<>> GameOnly = {std::string(MCContentList::GameSet)};
    const std::set<std::string, std::less<>> GameAndHd = {std::string(MCContentList::GameSet),
                                                          std::string(MCContentList::HdSet)};
}

TEST_CASE("sha256: the standard's test vector, a file read in parts, and hex both ways")
{
    CHECK_EQ(MCSha256::Hex(MCSha256::Of("abc")),
             std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    const ScratchFolder scratch("sha256");
    std::string big(3 << 20, '\0');

    for (size_t i = 0; i < big.size(); ++i)
    {
        big[i] = static_cast<char>((i * 2654435761u) >> 24);
    }

    WriteText(scratch.Path() / "big.bin", big);
    const auto file = MCSha256::OfFile(scratch.Path() / "big.bin");
    REQUIRE(file.has_value());
    CHECK(*file == MCSha256::Of(big));
    CHECK(MCSha256::FromHex(MCSha256::Hex(*file)) == *file);
    CHECK(MCSha256::FromHex("BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD") == MCSha256::Of("abc"));
    CHECK(!MCSha256::FromHex("ba7816bf").has_value());
    CHECK(!MCSha256::FromHex(std::string(64, 'g')).has_value());
    CHECK(!MCSha256::OfFile(scratch.Path() / "missing.bin").has_value());

    // Taken in pieces: a file's start, then bytes as they come; a read asked to stop stops before its next megabyte.
    constexpr size_t Start = (1 << 20) + 12345;
    MCSha256::MCHasher pieces;
    CHECK_EQ(pieces.AddFile(scratch.Path() / "big.bin", Start).value_or(0), uint64_t{Start});
    pieces.Add(std::span(big).subspan(Start));
    CHECK(pieces.Finish() == MCSha256::Of(big));
    int asked = 0;
    const auto stopped = MCSha256::OfFile(scratch.Path() / "big.bin", [&] { return ++asked < 2; });
    CHECK_EQ(stopped.error_or(""), std::string(MCSha256::StoppedError));
    CHECK_EQ(asked, 2);
}

TEST_CASE("update files: a signed file opens with its key and type, never another key, type or a changed byte")
{
    const KeyPair key(1);
    const KeyPair other(2);
    const std::string payload = R"({"hello": "world"})";
    const std::string envelope = key.Envelope(MCSignedFile::ReleaseType, payload);
    const std::array<MCSignedFile::MCPublicKey, 1> keys = {key.Public};
    const std::array<MCSignedFile::MCPublicKey, 1> otherKeys = {other.Public};
    const std::array bothKeys = {other.Public, key.Public};

    const auto opened = MCSignedFile::Open(envelope, MCSignedFile::ReleaseType, keys);
    REQUIRE(opened.has_value());
    CHECK_EQ(*opened, payload);
    CHECK(MCSignedFile::Open(envelope, MCSignedFile::ReleaseType, bothKeys).has_value());
    CHECK(!MCSignedFile::Open(envelope, MCSignedFile::ReleaseType, otherKeys).has_value());
    // A key list can't be passed off as a release file, nor the other way: the type is signed with the payload.
    CHECK(!MCSignedFile::Open(envelope, MCSignedFile::KeyListType, keys).has_value());
    const std::string relabelled = std::regex_replace(envelope, std::regex("release\\+json"), "keys+json");
    CHECK(!MCSignedFile::Open(relabelled, MCSignedFile::KeyListType, keys).has_value());

    // Another payload under the same signature fails.
    const std::string swapped = std::regex_replace(envelope, std::regex("\"payload\": \"[^\"]+\""),
                                                   "\"payload\": \"" + Base64Of(R"({"hello": "there"})") + "\"");
    CHECK(swapped != envelope);
    CHECK(!MCSignedFile::Open(swapped, MCSignedFile::ReleaseType, keys).has_value());

    // Not JSON, no signatures, a signature of the wrong length: refused, with a reason.
    const auto notJson = MCSignedFile::Open("hello", MCSignedFile::ReleaseType, keys);
    REQUIRE(!notJson.has_value());
    CHECK(notJson.error().find("isn't JSON") != std::string::npos);
    const std::array<std::vector<uint8_t>, 1> shortSignature = {std::vector<uint8_t>(10, 1)};
    CHECK(!MCSignedFile::Open(MCSignedFile::Envelope(MCSignedFile::ReleaseType, payload, shortSignature),
                              MCSignedFile::ReleaseType, keys)
               .has_value());
    CHECK(!MCSignedFile::Open(MCSignedFile::Envelope(MCSignedFile::ReleaseType, payload, {}), MCSignedFile::ReleaseType,
                              keys)
               .has_value());
}

TEST_CASE("update files: release.json is taken only from a release key the root's list names, never older")
{
    const KeyPair root(10);
    const KeyPair first(11);
    const KeyPair second(12);
    const std::array<MCSignedFile::MCPublicKey, 1> roots = {root.Public};

    const auto taken = MCReleaseFile::Check(KeyList(root, 2, {first.Public}), Releases(first, 5, 7), roots, {});
    REQUIRE(taken.has_value());
    CHECK_EQ(taken->Releases.Current.Number, uint64_t{7});
    CHECK_EQ(taken->Releases.Current.Version, std::string("0.2.7"));
    CHECK_EQ(taken->Releases.Current.Programs.at("mac").Build, uint64_t{507});
    CHECK(taken->Releases.Current.Programs.at("windows").Sha256 == MCSha256::Of("setup"));
    CHECK_EQ(taken->Releases.Current.Programs.at("windows").Silent, std::string("/VERYSILENT"));
    CHECK(!taken->Releases.Current.Programs.at("mac").Sha256.has_value());

    // A release key the list doesn't name, or a list the root didn't sign.
    CHECK(!MCReleaseFile::Check(KeyList(root, 2, {first.Public}), Releases(second, 5, 7), roots, {}).has_value());
    CHECK(!MCReleaseFile::Check(KeyList(second, 2, {second.Public}), Releases(second, 5, 7), roots, {}).has_value());

    // Never older than what was read: the same issue again is taken.
    const MCReleaseFile::MCKept kept = MCReleaseFile::Keep({}, *taken);
    CHECK_EQ(kept.KeyListIssue, uint64_t{2});
    CHECK_EQ(kept.ReleaseIssue, uint64_t{5});
    CHECK(MCReleaseFile::Check(KeyList(root, 2, {first.Public}), Releases(first, 5, 7), roots, kept).has_value());
    const auto olderRelease =
        MCReleaseFile::Check(KeyList(root, 2, {first.Public}), Releases(first, 4, 8), roots, kept);
    REQUIRE(!olderRelease.has_value());
    CHECK(olderRelease.error().find("older") != std::string::npos);
    CHECK(!MCReleaseFile::Check(KeyList(root, 1, {first.Public}), Releases(first, 6, 8), roots, kept).has_value());

    // The release key replaced: the new list names the second key, and the first's files are refused from then.
    const std::string replaced = KeyList(root, 3, {second.Public});
    CHECK(MCReleaseFile::Check(replaced, Releases(second, 6, 8), roots, kept).has_value());
    CHECK(!MCReleaseFile::Check(replaced, Releases(first, 6, 8), roots, kept).has_value());

    // The list's lowest release overrides a release.json numbered below it.
    const auto belowLowest =
        MCReleaseFile::Check(KeyList(root, 4, {first.Public}, 10), Releases(first, 7, 9), roots, kept);
    REQUIRE(!belowLowest.has_value());
    CHECK(belowLowest.error().find("lowest") != std::string::npos);
}

TEST_CASE("update files: a rollout reaches its share of copies and no others; widening brings more")
{
    MCReleaseFile::MCReleases releases{.Format = 1, .Issue = 1, .Current = Release(7)};
    releases.Rollout = Release(8);
    constexpr uint32_t Copies = 10'000;
    const auto taking = [&](double share)
    {
        releases.RolloutShare = share;
        std::vector<bool> took;

        for (uint32_t i = 0; i < Copies; ++i)
        {
            const auto number = static_cast<uint32_t>(uint64_t{i} * (uint64_t{1} << 32) / Copies);
            took.push_back(MCReleaseFile::For(releases, number).Number == 8);
        }

        return took;
    };

    const std::vector<bool> none = taking(0.0);
    const std::vector<bool> quarter = taking(25.0);
    const std::vector<bool> half = taking(50.0);
    const std::vector<bool> all = taking(100.0);
    CHECK_EQ(std::ranges::count(none, true), 0);
    CHECK_EQ(std::ranges::count(quarter, true), Copies / 4);
    CHECK_EQ(std::ranges::count(half, true), Copies / 2);
    CHECK_EQ(std::ranges::count(all, true), Copies);

    for (uint32_t i = 0; i < Copies; ++i)
    {
        CHECK(!quarter[i] || half[i]);
    }

    releases.RolloutShare = 100.0;
    CHECK_EQ(MCReleaseFile::For(releases, UINT32_MAX).Number, uint64_t{8});
    releases.Rollout.reset();
    CHECK_EQ(MCReleaseFile::For(releases, 0).Number, uint64_t{7});

    // A rollout that isn't newer, or a share past 100, is refused.
    MCReleaseFile::MCReleases notNewer{
        .Format = 1, .Issue = 1, .Current = Release(7), .Rollout = Release(7), .RolloutShare = 10.0};
    CHECK(!MCReleaseFile::ReadReleases(MCReleaseFile::ReleasesPayload(notNewer)).has_value());
    MCReleaseFile::MCReleases tooMuch{
        .Format = 1, .Issue = 1, .Current = Release(7), .Rollout = Release(8), .RolloutShare = 150.0};
    CHECK(!MCReleaseFile::ReadReleases(MCReleaseFile::ReleasesPayload(tooMuch)).has_value());
}

TEST_CASE("update files: release.json's mirrors are read and kept; a file naming them reads as one without them, as "
          "every build passes by a key it doesn't know")
{
    // release.json as the release script writes it with mirrors (tools/release/make_release.py), and the earlier
    // releases still supported, which the mirrors' sync reads: a key this build doesn't know, as "mirrors" is to every
    // build before it.
    constexpr std::string_view Written = R"({
  "format": 1,
  "issue": 4,
  "current": {
    "release": 3,
    "version": "0.2.3",
    "notes": "Fixes.",
    "programs": {
      "mac": {"build": 640, "size": 7000000}
    },
    "content": {"list": "3a7bd3e2360a3d29eea436fcfb7e44c735d117c42d1c1835420b6b9942dd4f1b", "size": 1203}
  },
  "mirrors": ["https://mirror.example/redux", "https://another.example/mc/"],
  "supported": [{"release": 2, "list": "4a7bd3e2360a3d29eea436fcfb7e44c735d117c42d1c1835420b6b9942dd4f1b", "size": 1202}]
})";
    const std::vector<std::string> mirrors = {"https://mirror.example/redux", "https://another.example/mc/"};
    auto read = MCReleaseFile::ReadReleases(Written);
    REQUIRE(read.has_value());
    CHECK(read->Mirrors == mirrors);
    CHECK_EQ(read->Current.Number, uint64_t{3});

    // As a build before mirrors read it: the file without the keys it doesn't know reads the same.
    MCUpdateJson::MCJson older = MCUpdateJson::Object(Written);
    older.erase("mirrors");
    older.erase("supported");
    const auto olderRead = MCReleaseFile::ReadReleases(older.dump());
    REQUIRE(olderRead.has_value());
    CHECK(olderRead->Mirrors.empty());
    MCReleaseFile::MCReleases withoutMirrors = *read;
    withoutMirrors.Mirrors.clear();
    CHECK_EQ(MCReleaseFile::ReleasesPayload(*olderRead), MCReleaseFile::ReleasesPayload(withoutMirrors));
    CHECK(!MCUpdateJson::Object(MCReleaseFile::ReleasesPayload(withoutMirrors)).contains("mirrors"));

    // Written and read back; checked as signed, they come with the release.
    const auto again = MCReleaseFile::ReadReleases(MCReleaseFile::ReleasesPayload(*read));
    REQUIRE(again.has_value());
    CHECK(again->Mirrors == mirrors);
    const KeyPair root(13);
    const KeyPair key(14);
    const std::array<MCSignedFile::MCPublicKey, 1> roots = {root.Public};
    const auto taken = MCReleaseFile::Check(KeyList(root, 1, {key.Public}),
                                            key.Envelope(MCSignedFile::ReleaseType, std::string(Written)), roots, {});
    REQUIRE(taken.has_value());
    CHECK(taken->Releases.Mirrors == mirrors);

    // Kept in update.json with the issues, for a change of sets; one from before mirrors reads with none.
    const MCReleaseFile::MCKept kept = MCReleaseFile::Keep({}, *taken);
    CHECK(kept.Mirrors == mirrors);
    const auto keptRead = MCReleaseFile::ReadKept(MCReleaseFile::KeptText(kept));
    REQUIRE(keptRead.has_value());
    CHECK(*keptRead == kept);
    const auto keptBefore = MCReleaseFile::ReadKept(R"({"keyListIssue": 1, "releaseIssue": 4, "epoch": 0})");
    REQUIRE(keptBefore.has_value());
    CHECK(keptBefore->Mirrors.empty());
    CHECK(!MCUpdateJson::Object(MCReleaseFile::KeptText(*keptBefore)).contains("mirrors"));

    // More than release.json may name, or one that isn't a string, is refused.
    MCReleaseFile::MCReleases tooMany = *read;
    tooMany.Mirrors.assign(MCReleaseFile::MaxMirrors + 1, "https://mirror.example/redux");
    CHECK(!MCReleaseFile::ReadReleases(MCReleaseFile::ReleasesPayload(tooMany)).has_value());
    MCUpdateJson::MCJson numbered = MCUpdateJson::Object(Written);
    numbered["mirrors"] = {"https://mirror.example/redux", 7};
    CHECK(!MCReleaseFile::ReadReleases(numbered.dump()).has_value());
}

TEST_CASE("update files: release.json's lowest release a copy may stay on is read as the release script writes it; a "
          "copy below its build for its platform is below it, and a build before it reads the file without it")
{
    // As tools/release/make_release.py writes it with --required: release 9's builds, the current release 10.
    constexpr std::string_view Written = R"({
  "format": 1,
  "issue": 7,
  "current": {
    "release": 10,
    "version": "0.7.1",
    "notes": "Fixes.",
    "programs": {
      "mac": {"build": 1320, "size": 7000000},
      "windows": {"build": 1320, "size": 12000000}
    },
    "content": {"list": "3a7bd3e2360a3d29eea436fcfb7e44c735d117c42d1c1835420b6b9942dd4f1b", "size": 1203}
  },
  "required": {"release": 9, "builds": {"mac": 1290, "windows": 1291}}
})";
    const auto read = MCReleaseFile::ReadReleases(Written);
    REQUIRE(read.has_value());
    REQUIRE(read->Required.has_value());
    CHECK_EQ(read->Required->Release, uint64_t{9});
    CHECK_EQ(read->Required->Builds.at("mac"), uint64_t{1290});
    CHECK_EQ(read->Required->Builds.at("windows"), uint64_t{1291});

    // Below it: an older build on its platform. At or above it, or on a platform it doesn't name, not.
    CHECK(MCReleaseFile::BelowRequired(*read, "mac", 1289));
    CHECK(!MCReleaseFile::BelowRequired(*read, "mac", 1290));
    CHECK(MCReleaseFile::BelowRequired(*read, "windows", 1290));
    CHECK(!MCReleaseFile::BelowRequired(*read, "windows", 1320));
    CHECK(!MCReleaseFile::BelowRequired(*read, "linux", 1));

    // Written and read back alike.
    const auto again = MCReleaseFile::ReadReleases(MCReleaseFile::ReleasesPayload(*read));
    REQUIRE(again.has_value());
    CHECK(again->Required == read->Required);

    // Without it, no copy is below it, and the file writes none: as a build before it (release 8) reads every file.
    MCUpdateJson::MCJson without = MCUpdateJson::Object(Written);
    without.erase("required");
    const auto withoutRead = MCReleaseFile::ReadReleases(without.dump());
    REQUIRE(withoutRead.has_value());
    CHECK(!withoutRead->Required.has_value());
    CHECK(!MCReleaseFile::BelowRequired(*withoutRead, "mac", 1));
    CHECK(!MCUpdateJson::Object(MCReleaseFile::ReleasesPayload(*withoutRead)).contains("required"));

    // A lowest release newer than the current one, a build that isn't a count, or no builds, is refused.
    MCUpdateJson::MCJson newer = MCUpdateJson::Object(Written);
    newer["required"]["release"] = 11;
    CHECK(!MCReleaseFile::ReadReleases(newer.dump()).has_value());
    MCUpdateJson::MCJson negative = MCUpdateJson::Object(Written);
    negative["required"]["builds"]["mac"] = -3;
    CHECK(!MCReleaseFile::ReadReleases(negative.dump()).has_value());
    MCUpdateJson::MCJson noBuilds = MCUpdateJson::Object(Written);
    noBuilds["required"].erase("builds");
    CHECK(!MCReleaseFile::ReadReleases(noBuilds.dump()).has_value());
}

TEST_CASE("update files: Windows' program files, zip and setup level are read as the release script writes them, "
          "and written back the same; a release from before them reads with none; bad names are refused")
{
    constexpr std::string_view Hash = "3a7bd3e2360a3d29eea436fcfb7e44c735d117c42d1c1835420b6b9942dd4f1b";
    const std::string written = std::format(R"({{
  "format": 1,
  "issue": 5,
  "current": {{
    "release": 5,
    "version": "0.6.1",
    "notes": "Fixes.",
    "programs": {{
      "windows": {{"build": 900, "size": 30000000, "sha256": "{0}",
                   "url": "https://example.test/setup.exe", "silent": "/VERYSILENT",
                   "files": [{{"name": "SDL3.dll", "size": 3, "sha256": "{0}"}},
                             {{"name": "MCRedux.exe", "size": 20, "sha256": "{0}"}},
                             {{"name": "MechCommander Redux HD README.txt", "size": 7, "sha256": "{0}"}}],
                   "zip": {{"url": "https://example.test/program.zip", "size": 40, "sha256": "{0}"}},
                   "setupLevel": 2}}
    }},
    "content": {{"list": "{0}", "size": 1203}}
  }}
}})",
                                            Hash);
    const auto read = MCReleaseFile::ReadReleases(written);
    REQUIRE_EQ(read.error_or(""), std::string());
    const MCReleaseFile::MCProgram& windows = read->Current.Programs.at("windows");
    REQUIRE_EQ(windows.Files.size(), size_t{3});
    CHECK_EQ(windows.Files[1].Name, std::string("MCRedux.exe"));
    CHECK_EQ(windows.Files[1].Size, uint64_t{20});
    CHECK_EQ(MCSha256::Hex(windows.Files[1].Sha256), std::string(Hash));
    REQUIRE(windows.Zip.has_value());
    CHECK_EQ(windows.Zip->Url, std::string("https://example.test/program.zip"));
    CHECK_EQ(windows.Zip->Size, uint64_t{40});
    CHECK_EQ(windows.SetupLevel, uint64_t{2});

    const auto again = MCReleaseFile::ReadReleases(MCReleaseFile::ReleasesPayload(*read));
    REQUIRE(again.has_value());
    CHECK_EQ(MCReleaseFile::ReleasesPayload(*again), MCReleaseFile::ReleasesPayload(*read));

    // A release from before them: none, and the payload written without them.
    MCUpdateJson::MCJson older = MCUpdateJson::Object(written);
    MCUpdateJson::MCJson& program = older["current"]["programs"]["windows"];
    program.erase("files");
    program.erase("zip");
    program.erase("setupLevel");
    const auto olderRead = MCReleaseFile::ReadReleases(older.dump());
    REQUIRE(olderRead.has_value());
    const MCReleaseFile::MCProgram& before = olderRead->Current.Programs.at("windows");
    CHECK(before.Files.empty());
    CHECK(!before.Zip.has_value());
    CHECK_EQ(before.SetupLevel, uint64_t{0});
    CHECK(!MCUpdateJson::Object(MCReleaseFile::ReleasesPayload(*olderRead))["current"]["programs"]["windows"].contains(
        "files"));

    // A name in a folder, out of the folder, twice by Windows' case, or past the most a program names.
    for (const std::string_view name : {"bin/MCRedux.exe", "../MCRedux.exe", "mcredux.EXE", "COM1.dll"})
    {
        MCUpdateJson::MCJson bad = MCUpdateJson::Object(written);
        bad["current"]["programs"]["windows"]["files"][0]["name"] = name;

        if (MCReleaseFile::ReadReleases(bad.dump()).has_value())
        {
            FAIL_CHECK(std::format("a program file named \"{}\" is taken", name));
        }
    }

    MCReleaseFile::MCReleases tooMany = *read;
    MCReleaseFile::MCProgram& many = tooMany.Current.Programs.at("windows");

    while (many.Files.size() <= MCReleaseFile::MaxProgramFiles)
    {
        many.Files.push_back({.Name = std::format("file{}.dll", many.Files.size()), .Size = 1});
    }

    CHECK(!MCReleaseFile::ReadReleases(MCReleaseFile::ReleasesPayload(tooMany)).has_value());
}

TEST_CASE("update files: a Windows program with its menus' folder lists every file in programFiles and none in files, "
          "so an older game, which reads only files, runs the setup; names outside the folder are refused")
{
    constexpr std::string_view Hash = "3a7bd3e2360a3d29eea436fcfb7e44c735d117c42d1c1835420b6b9942dd4f1b";
    const std::string written = std::format(R"({{
  "format": 1,
  "issue": 5,
  "current": {{
    "release": 10,
    "version": "0.8.0",
    "programs": {{
      "windows": {{"build": 1200, "size": 30000000, "sha256": "{0}",
                   "url": "https://example.test/setup.exe", "silent": "/VERYSILENT",
                   "programFiles": [{{"name": "MCRedux.exe", "size": 20, "sha256": "{0}"}},
                                    {{"name": "ui/look.rcss", "size": 5, "sha256": "{0}"}},
                                    {{"name": "ui/fonts/SairaSemiCondensed-Bold.ttf", "size": 9, "sha256": "{0}"}}],
                   "zip": {{"url": "https://example.test/program.zip", "size": 40, "sha256": "{0}"}},
                   "setupLevel": 3}}
    }},
    "content": {{"list": "{0}", "size": 1203}}
  }}
}})",
                                            Hash);
    const auto read = MCReleaseFile::ReadReleases(written);
    REQUIRE_EQ(read.error_or(""), std::string());
    const MCReleaseFile::MCProgram& windows = read->Current.Programs.at("windows");
    REQUIRE_EQ(windows.Files.size(), size_t{3});
    CHECK_EQ(windows.Files[2].Name, std::string("ui/fonts/SairaSemiCondensed-Bold.ttf"));
    CHECK_EQ(windows.Files[2].Size, uint64_t{9});

    // Written back under programFiles alone: no files for an older game to swap into a copy without the folder.
    const MCUpdateJson::MCJson payload = MCUpdateJson::Object(MCReleaseFile::ReleasesPayload(*read));
    const MCUpdateJson::MCJson& entry = payload["current"]["programs"]["windows"];
    CHECK(entry.contains("programFiles"));
    CHECK(!entry.contains("files"));
    const auto again = MCReleaseFile::ReadReleases(MCReleaseFile::ReleasesPayload(*read));
    REQUIRE(again.has_value());
    CHECK_EQ(MCReleaseFile::ReleasesPayload(*again), MCReleaseFile::ReleasesPayload(*read));

    // Both lists, a name in the folder under files (an older game would refuse the whole file), or one outside the
    // program's folder.
    MCUpdateJson::MCJson both = MCUpdateJson::Object(written);
    both["current"]["programs"]["windows"]["files"] = both["current"]["programs"]["windows"]["programFiles"];
    CHECK(!MCReleaseFile::ReadReleases(both.dump()).has_value());
    MCUpdateJson::MCJson older = MCUpdateJson::Object(written);
    older["current"]["programs"]["windows"]["files"] = older["current"]["programs"]["windows"]["programFiles"];
    older["current"]["programs"]["windows"].erase("programFiles");
    CHECK(!MCReleaseFile::ReadReleases(older.dump()).has_value());

    for (const std::string_view name :
         {"bin/MCRedux.exe", "UI/look.rcss", "ui/../MCRedux.exe", "ui/fonts/../../x.dll", "ui/COM1.rcss"})
    {
        MCUpdateJson::MCJson bad = MCUpdateJson::Object(written);
        bad["current"]["programs"]["windows"]["programFiles"][1]["name"] = name;

        if (MCReleaseFile::ReadReleases(bad.dump()).has_value())
        {
            FAIL_CHECK(std::format("a program file named \"{}\" is taken", name));
        }
    }

    CHECK_EQ(MCReleaseFile::ProgramFileProblem("ui/look.rcss", true), std::string());
    CHECK_EQ(MCReleaseFile::ProgramFileProblem("MCRedux.exe", true), std::string());
    CHECK(!MCReleaseFile::ProgramFileProblem("ui/look.rcss", false).empty());

    MCReleaseFile::MCReleases tooMany = *read;
    MCReleaseFile::MCProgram& many = tooMany.Current.Programs.at("windows");

    while (many.Files.size() <= MCReleaseFile::MaxProgramFolderFiles)
    {
        many.Files.push_back({.Name = std::format("ui/art/{}.png", many.Files.size()), .Size = 1});
    }

    CHECK(!MCReleaseFile::ReadReleases(MCReleaseFile::ReleasesPayload(tooMany)).has_value());
}

TEST_CASE("update files: a key list of a later epoch starts release.json's issues again and its releases come after "
          "any earlier; an earlier epoch, or a key list below the build's lowest issue, is refused")
{
    const KeyPair root(13);
    const KeyPair stolen(14);
    const KeyPair replacement(15);
    const std::array<MCSignedFile::MCPublicKey, 1> roots = {root.Public};
    constexpr uint64_t TooHigh = std::numeric_limits<uint64_t>::max() - 1;

    // A stolen release key signs release.json numbered too high to outbid, and a copy takes it.
    const auto poisoned =
        MCReleaseFile::Check(KeyList(root, 2, {stolen.Public}), Releases(stolen, TooHigh, TooHigh), roots, {});
    REQUIRE(poisoned.has_value());
    CHECK_EQ(poisoned->Releases.Current.Epoch, uint64_t{0});
    MCReleaseFile::MCKept kept = MCReleaseFile::Keep({}, *poisoned);
    kept.Skipped = 9;
    CHECK(!MCReleaseFile::Check(KeyList(root, 3, {replacement.Public}, 5), Releases(replacement, 1, 5), roots, kept)
               .has_value());

    // The root signs a key list of the next epoch: its release.json starts the issues again, and its releases come
    // after the earlier epoch's, still no lower than the list's lowest.
    const std::string recovered = KeyList(root, 3, {replacement.Public}, 5, 1);
    const auto taken = MCReleaseFile::Check(recovered, Releases(replacement, 1, 5), roots, kept);
    REQUIRE(taken.has_value());
    CHECK_EQ(taken->Releases.Current.Epoch, uint64_t{1});
    CHECK(MCReleaseFile::OrderOf(taken->Releases.Current) > MCReleaseFile::OrderOf(poisoned->Releases.Current));
    CHECK(!MCReleaseFile::Check(recovered, Releases(replacement, 1, 4), roots, kept).has_value());
    const MCReleaseFile::MCKept afterwards = MCReleaseFile::Keep(kept, *taken);
    CHECK_EQ(afterwards.Epoch, uint64_t{1});
    CHECK_EQ(afterwards.ReleaseIssue, uint64_t{1});
    CHECK_EQ(afterwards.KeyListIssue, uint64_t{3});
    CHECK_EQ(afterwards.Skipped, uint64_t{0});

    // Within the epoch everything is as before; an earlier epoch's list, however high its issue, is refused.
    CHECK(!MCReleaseFile::Check(recovered, Releases(stolen, 2, 6), roots, afterwards).has_value());
    CHECK(!MCReleaseFile::Check(KeyList(root, 4, {replacement.Public}, 5, 1), Releases(replacement, 0, 6), roots,
                                afterwards)
               .has_value());
    const auto earlier =
        MCReleaseFile::Check(KeyList(root, 9, {replacement.Public}, 5), Releases(replacement, 2, 6), roots, afterwards);
    REQUIRE(!earlier.has_value());
    CHECK(earlier.error().find("epoch") != std::string::npos);

    // update.json keeps the epoch; one written before epochs reads as epoch 0, as does a key list without one.
    const auto reread = MCReleaseFile::ReadKept(MCReleaseFile::KeptText(afterwards));
    REQUIRE(reread.has_value());
    CHECK(*reread == afterwards);
    const auto before = MCReleaseFile::ReadKept(R"({"keyListIssue": 2, "releaseIssue": 7})");
    REQUIRE(before.has_value());
    CHECK_EQ(before->Epoch, uint64_t{0});
    const auto noEpoch = MCReleaseFile::ReadKeyList(std::format(R"({{"format": 1, "issue": 1, "releaseKeys": ["{}"], )"
                                                                R"("lowestRelease": 0}})",
                                                                MCUpdateJson::ToBase64(root.Public)));
    REQUIRE(noEpoch.has_value());
    CHECK_EQ(noEpoch->Epoch, uint64_t{0});

    // A fresh copy keeps nothing: the build's own lowest issue refuses the older key lists.
    const auto belowBuild =
        MCReleaseFile::Check(KeyList(root, 2, {stolen.Public}), Releases(stolen, 1, 5), roots, {}, 3);
    REQUIRE(!belowBuild.has_value());
    CHECK(belowBuild.error().find("lowest this build takes") != std::string::npos);
    CHECK(MCReleaseFile::Check(recovered, Releases(replacement, 1, 5), roots, {}, 3).has_value());
}

TEST_CASE("update files: the Mac's program is held to release.json's: its build, newer than the one running, its "
          "archive's signature and size, and no delta updates")
{
    MCReleaseFile::MCEdSignature signature{};
    signature.fill(7);
    MCReleaseFile::MCEdSignature other = signature;
    other.back() = 8;
    MCReleaseFile::MCEdSignature retired = signature;
    retired.front() = 1;
    // Both release keys' signatures while one is replaced: either archive item is the one release.json names.
    const MCReleaseFile::MCProgram held{.Build = 600, .Size = 7'000'000, .EdSignatures = {retired, signature}};
    const MCReleaseFile::MCFeedItem item{
        .Build = "600", .EdSignature = MCUpdateJson::ToBase64(signature), .Size = 7'000'000};
    CHECK_EQ(MCReleaseFile::FeedItemProblem(held, "500", item), std::string());

    const auto refused = [&](std::string_view running, const MCReleaseFile::MCFeedItem& changed,
                             const MCReleaseFile::MCProgram& program = {})
    { return !MCReleaseFile::FeedItemProblem(program.Build != 0 ? program : held, running, changed).empty(); };

    CHECK(refused("500", {.Build = "601", .EdSignature = item.EdSignature, .Size = item.Size}));
    CHECK(refused("500", {.Build = "0600", .EdSignature = item.EdSignature, .Size = item.Size}));
    CHECK(refused("600", item));
    CHECK(refused("700", item));
    CHECK(refused("", item));
    CHECK(refused("5x0", item));
    CHECK(refused("500", {.Build = "600", .EdSignature = MCUpdateJson::ToBase64(other), .Size = item.Size}));
    CHECK(refused("500", {.Build = "600", .EdSignature = " " + item.EdSignature, .Size = item.Size}));
    CHECK(refused("500", {.Build = "600", .EdSignature = "", .Size = item.Size}));
    CHECK(refused("500", {.Build = "600", .EdSignature = item.EdSignature, .Size = item.Size + 1}));
    CHECK(refused("500", {.Build = "600", .EdSignature = item.EdSignature, .Size = item.Size, .Deltas = 1}));
    CHECK(refused("500", {.Build = "600", .EdSignature = item.EdSignature, .Size = item.Size, .Delta = true}));
    CHECK(refused("500", item, {.Build = 600, .Size = 7'000'000}));
    CHECK_EQ(MCReleaseFile::FeedItemProblem(
                 held, "500", {.Build = "600", .EdSignature = MCUpdateJson::ToBase64(retired), .Size = item.Size}),
             std::string());

    // release.json carries it, in base64; one that isn't 64 bytes is refused.
    MCReleaseFile::MCReleases releases{.Format = 1, .Issue = 1, .Current = Release(7)};
    releases.Current.Programs["mac"].EdSignatures = held.EdSignatures;
    const auto read = MCReleaseFile::ReadReleases(MCReleaseFile::ReleasesPayload(releases));
    REQUIRE(read.has_value());
    CHECK(read->Current.Programs.at("mac").EdSignatures == held.EdSignatures);
    CHECK(read->Current.Programs.at("windows").EdSignatures.empty());
    MCUpdateJson::MCJson json = MCUpdateJson::Object(MCReleaseFile::ReleasesPayload(releases));
    json["current"]["programs"]["mac"]["edSignatures"] =
        MCUpdateJson::MCJson::array({MCUpdateJson::ToBase64(std::span(signature).first(63))});
    CHECK(MCReleaseFile::ReadReleases(json.dump()).error_or("").find("63 bytes") != std::string::npos);
    json["current"]["programs"]["mac"]["edSignatures"] = MCUpdateJson::ToBase64(signature);
    CHECK(MCReleaseFile::ReadReleases(json.dump()).error_or("").find("isn't an array") != std::string::npos);
}

TEST_CASE("content list: the 2x set's variants are read and written as the release script lists them; a copy with the "
          "2x set takes each in its file's place; a game before them reads the files alone; clashes are refused")
{
    MCContentList::MCList list{.Format = 1, .Release = 9, .LowestProgram = 1};
    list.Zips = {{"base-9.zip", 100, MCSha256::Of("base")},
                 {"hd-9.zip", 200, MCSha256::Of("hd")},
                 {"hd2x-9.zip", 50, MCSha256::Of("hd2x")}};
    list.Files = {Listed("data/a.fit", "a", "base-9.zip"), Listed("HD/terrain.hda", "terrain at 3x", "hd-9.zip", "hd"),
                  Listed("HD/audio/fire.flac", "fire", "hd-9.zip", "hd")};
    list.Variants = {Listed("HD/terrain.hda", "2x", "hd2x-9.zip", "hd2x")};
    const std::string written = MCContentList::Write(list);
    const auto read = MCContentList::Read(written);
    REQUIRE(read.has_value());
    REQUIRE_EQ(read->Variants.size(), size_t{1});
    CHECK_EQ(read->Variants[0].Set, std::string("hd2x"));
    CHECK_EQ(MCContentList::Write(*read), written);

    // The 2x set: its variant in the file's place, the sound as the full set's; the full set and the game alone as
    // ever.
    const auto paths = [](const std::vector<MCContentList::MCFile>& files)
    {
        std::vector<std::pair<std::string, std::string>> found;

        for (const MCContentList::MCFile& file : files)
        {
            found.emplace_back(file.Path, file.Set);
        }

        return found;
    };

    using MCPaths = std::vector<std::pair<std::string, std::string>>;
    const MCPaths twoX = {{"data/a.fit", "game"}, {"HD/terrain.hda", "hd2x"}, {"HD/audio/fire.flac", "hd"}};
    const MCPaths full = {{"data/a.fit", "game"}, {"HD/terrain.hda", "hd"}, {"HD/audio/fire.flac", "hd"}};
    const MCPaths gameAlone = {{"data/a.fit", "game"}};
    CHECK(paths(MCContentList::ForSets(*read, {"game", "hd", "hd2x"})) == twoX);
    CHECK(paths(MCContentList::ForSets(*read, {"game", "hd"})) == full);
    CHECK(paths(MCContentList::ForSets(*read, {"game"})) == gameAlone);
    const auto bytes = MCContentList::SetBytes(*read);
    CHECK_EQ(bytes.at("hd"), uint64_t{std::string_view("terrain at 3x").size() + 4});
    CHECK_EQ(bytes.at("hd2x"), uint64_t{2 + 4});

    // As a game before variants reads it (release 8's reader knows "files" alone): the full set, nothing refused.
    MCUpdateJson::MCJson older = MCUpdateJson::Object(written);
    older.erase("variants");
    const auto olderRead = MCContentList::Read(older.dump());
    REQUIRE(olderRead.has_value());
    CHECK(olderRead->Variants.empty());
    CHECK_EQ(olderRead->Files.size(), read->Files.size());
    CHECK(!MCUpdateJson::Object(MCContentList::Write(*olderRead)).contains("variants"));

    // A variant of its own path is its set's alone.
    MCContentList::MCList own = list;
    own.Variants.push_back(Listed("HD/only2x.hda", "only", "hd2x-9.zip", "hd2x"));
    const auto ownRead = MCContentList::Read(MCContentList::Write(own));
    REQUIRE(ownRead.has_value());
    CHECK(paths(MCContentList::ForSets(*ownRead, {"game", "hd"})).size() == 3);
    const std::pair<std::string, std::string> onlyTwoX = {"HD/only2x.hda", "hd2x"};
    CHECK(paths(MCContentList::ForSets(*ownRead, {"game", "hd", "hd2x"})).back() == onlyTwoX);

    // Refused: a variant of a set the files have, two of one set at one path, one spelled otherwise than its file, one
    // of its own path where a file's folder is, one in a zip the list doesn't name.
    const auto refused = [&](MCContentList::MCFile variant)
    {
        MCContentList::MCList bad = list;
        bad.Variants.push_back(std::move(variant));
        return !MCContentList::Read(MCContentList::Write(bad)).has_value();
    };

    CHECK(refused(Listed("data/a.fit", "b", "hd2x-9.zip", "hd")));
    CHECK(refused(Listed("HD/terrain.hda", "again", "hd2x-9.zip", "hd2x")));
    CHECK(refused(Listed("hd/TERRAIN.hda", "case", "hd2x-9.zip", "hd2x")));
    CHECK(refused(Listed("HD/audio/fire.flac/inner", "folder", "hd2x-9.zip", "hd2x")));
    CHECK(refused(Listed("HD/other.hda", "zip", "elsewhere.zip", "hd2x")));
}

TEST_CASE(
    "content list: a fan campaign's package is listed in its sets and its facts are read and written; a game "
    "before them plans none of its files; a file outside its package's folder, or another set's in Campaigns/, is "
    "refused")
{
    // Port-only (Redux HD's fan campaigns, SPEC-campaigns.md's A package).
    MCContentList::MCList list{.Format = 2, .Release = 14, .LowestProgram = 1};
    list.Zips = {{"base-14.zip", 100, MCSha256::Of("base")},
                 {"hd-14.zip", 200, MCSha256::Of("hd")},
                 {"campaign-dh42-14.zip", 30, MCSha256::Of("dh42")},
                 {"campaign-dh42-hd-14.zip", 40, MCSha256::Of("dh42 hd")}};
    list.Files = {Listed("data/a.fit", "a", "base-14.zip"), Listed("HD/terrain.hda", "terrain", "hd-14.zip", "hd"),
                  Listed("Campaigns/dh42/campaign.json", "{}", "campaign-dh42-14.zip", "campaign:dh42"),
                  Listed("Campaigns/dh42/missions/m01.fit", "m01", "campaign-dh42-14.zip", "campaign:dh42"),
                  Listed("Campaigns/dh42/HD/brief.hda", "brief", "campaign-dh42-hd-14.zip", "campaign:dh42:hd")};
    list.Packages = {{.Id = "dh42",
                      .Version = "4.2",
                      .Name = "Darkest Hours 4.2",
                      .Campaigns = {{.Slot = "original",
                                     .Name = "Darkest Hours",
                                     .Authors = {"RizZen"},
                                     .Missions = 24,
                                     .Includes = {"X-Ray User Campaign (24)"},
                                     .Credit = "RizZen"},
                                    {.Slot = "expansion",
                                     .Name = "Darkest Hours: Expansion",
                                     .Missions = 26,
                                     .Credit = "RizZen and magicX",
                                     .CreditPage = "RizZen and magicX, with a fan"}}}};
    const std::string written = MCContentList::Write(list);
    const auto read = MCContentList::Read(written);
    REQUIRE(read.has_value());
    CHECK(read->Packages == list.Packages);
    CHECK_EQ(MCContentList::Write(*read), written);
    CHECK_EQ(MCContentList::SetBytes(*read).at("campaign:dh42"), uint64_t{5});

    CHECK_EQ(MCContentList::CampaignSet("dh42"), std::string("campaign:dh42"));
    CHECK_EQ(MCContentList::CampaignHdSet("dh42"), std::string("campaign:dh42:hd"));
    CHECK(MCContentList::CampaignOf("campaign:dh42:hd") == std::optional<std::string_view>("dh42"));
    CHECK(MCContentList::CampaignOf("campaign:dh42") == std::optional<std::string_view>("dh42"));
    CHECK(!MCContentList::CampaignOf("hd").has_value());
    CHECK(MCContentList::IsCampaignHdSet("campaign:dh42:hd"));
    CHECK(!MCContentList::IsCampaignHdSet("campaign:dh42"));
    CHECK(!MCContentList::IsCampaignHdSet("hd"));

    // A copy of the game's sets (as every game plans, a game before packages too) holds none of a package's files.
    for (const MCContentList::MCFile& file : MCContentList::ForSets(*read, {"game", "hd"}))
    {
        CHECK(!file.Path.starts_with("Campaigns/"));
    }

    CHECK_EQ(MCContentList::ForSets(*read, {"game", "campaign:dh42"}).size(), size_t{3});

    // As a game before packages reads it: "packages" is read past, nothing refused.
    MCUpdateJson::MCJson older = MCUpdateJson::Object(written);
    older.erase("packages");
    const auto olderRead = MCContentList::Read(older.dump());
    REQUIRE(olderRead.has_value());
    CHECK(olderRead->Packages.empty());
    CHECK(!MCUpdateJson::Object(MCContentList::Write(*olderRead)).contains("packages"));

    // Refused: a package's file outside its folder (or in another's, or spelled otherwise), its HD outside HD/, its
    // other files in HD/, a set no package can be, another set's file in Campaigns/; a package named twice or with an id
    // no package can have.
    const auto refused = [&](MCContentList::MCFile file)
    {
        MCContentList::MCList bad = list;
        bad.Files.push_back(std::move(file));
        return !MCContentList::Read(MCContentList::Write(bad)).has_value();
    };

    CHECK(refused(Listed("data/b.fit", "b", "campaign-dh42-14.zip", "campaign:dh42")));
    CHECK(refused(Listed("Campaigns/prom/b.fit", "b", "campaign-dh42-14.zip", "campaign:dh42")));
    CHECK(refused(Listed("campaigns/DH42/b.fit", "b", "campaign-dh42-14.zip", "campaign:dh42")));
    CHECK(refused(Listed("Campaigns/dh42/b.hda", "b", "campaign-dh42-hd-14.zip", "campaign:dh42:hd")));
    CHECK(refused(Listed("Campaigns/dh42/hd/b.fit", "b", "campaign-dh42-14.zip", "campaign:dh42")));
    CHECK(refused(Listed("Campaigns/Bad Id/b.fit", "b", "campaign-dh42-14.zip", "campaign:Bad Id")));
    CHECK(refused(Listed("Campaigns/dh42/b.fit", "b", "base-14.zip", "game")));
    CHECK(refused(Listed("CAMPAIGNS/x.fit", "b", "hd-14.zip", "hd")));

    MCContentList::MCList twice = list;
    twice.Packages.push_back(list.Packages.front());
    CHECK(!MCContentList::Read(MCContentList::Write(twice)).has_value());

    MCContentList::MCList badId = list;
    badId.Packages.front().Id = "-dh42";
    CHECK(!MCContentList::Read(MCContentList::Write(badId)).has_value());
}

TEST_CASE(
    "content list: the fan campaigns' shared HD is listed in Campaigns/HD/, which no package can be, and a package "
    "needing it says so; a game before it reads the list as before")
{
    // Port-only (Redux HD's fan campaigns: one shared fan HD set, art keyed by its pixels made and downloaded once).
    MCContentList::MCList list{.Format = 2, .Release = 14, .LowestProgram = 1};
    list.Zips = {{"base-14.zip", 100, MCSha256::Of("base")},
                 {"campaign-dh42-14.zip", 30, MCSha256::Of("dh42")},
                 {"campaigns-hd-14.zip", 50, MCSha256::Of("shared")}};
    list.Files = {Listed("data/a.fit", "a", "base-14.zip"),
                  Listed("Campaigns/dh42/campaign.json", "{}", "campaign-dh42-14.zip", "campaign:dh42"),
                  Listed("Campaigns/HD/maps/briefing.hda", "maps", "campaigns-hd-14.zip", "campaigns:hd"),
                  Listed("Campaigns/HD/campaign-hd.json", "{}", "campaigns-hd-14.zip", "campaigns:hd")};
    list.Packages = {{.Id = "dh42",
                      .Version = "4.2",
                      .Name = "Darkest Hours 4.2",
                      .Campaigns = {{.Slot = "original", .Name = "DH"}}},
                     {.Id = "prom", .Version = "1", .Name = "Prometheus", .SharedHd = true}};
    const std::string written = MCContentList::Write(list);
    const auto read = MCContentList::Read(written);
    REQUIRE(read.has_value());
    CHECK(read->Packages == list.Packages);
    CHECK(!read->Packages.front().SharedHd);
    CHECK(read->Packages.back().SharedHd);
    CHECK_EQ(MCContentList::Write(*read), written);
    CHECK(!MCUpdateJson::Object(written)["packages"][0].contains("shared_hd"));
    CHECK_EQ(MCContentList::SetBytes(*read).at(std::string(MCContentList::CampaignsHdSet)), uint64_t{2 + 4});
    CHECK(!MCContentList::CampaignOf(MCContentList::CampaignsHdSet).has_value());
    CHECK_EQ(MCContentList::ForSets(*read, {"game", "campaigns:hd"}).size(), size_t{3});
    CHECK(!MCContentList::IsPackageId("hd"));
    CHECK(!MCContentList::IsPackageId("HD"));
    CHECK(MCContentList::IsPackageId("hd2"));

    // As a game before packages reads it: nothing refused, and the shared HD is a set it never plans.
    MCUpdateJson::MCJson older = MCUpdateJson::Object(written);
    older.erase("packages");
    REQUIRE(MCContentList::Read(older.dump()).has_value());
    CHECK_EQ(MCContentList::ForSets(*read, {"game", "hd"}).size(), size_t{1});

    // Refused: its files outside Campaigns/HD/ (or spelled otherwise), another set's in Campaigns/HD/, a package named
    // "hd" (its folder would be Campaigns/HD/ where names ignore case), shared_hd not true or false.
    const auto refused = [&](MCContentList::MCFile file)
    {
        MCContentList::MCList bad = list;
        bad.Files.push_back(std::move(file));
        return !MCContentList::Read(MCContentList::Write(bad)).has_value();
    };

    CHECK(refused(Listed("HD/maps/x.hda", "x", "campaigns-hd-14.zip", "campaigns:hd")));
    CHECK(refused(Listed("Campaigns/hd/maps/x.hda", "x", "campaigns-hd-14.zip", "campaigns:hd")));
    CHECK(refused(Listed("Campaigns/dh42/HD/x.hda", "x", "campaigns-hd-14.zip", "campaigns:hd")));
    CHECK(refused(Listed("Campaigns/HD/x.fit", "x", "campaign-dh42-14.zip", "campaign:dh42")));
    CHECK(refused(Listed("Campaigns/HD/x.hda", "x", "base-14.zip", "hd")));
    CHECK(refused(Listed("Campaigns/hd/x.fit", "x", "campaign-dh42-14.zip", "campaign:hd")));

    MCContentList::MCList hdId = list;
    hdId.Packages.front().Id = "hd";
    CHECK(!MCContentList::Read(MCContentList::Write(hdId)).has_value());

    MCUpdateJson::MCJson notTrue = MCUpdateJson::Object(written);
    notTrue["packages"][1]["shared_hd"] = 1;
    CHECK(!MCContentList::Read(notTrue.dump()).has_value());
}

TEST_CASE("content list: a definitive package says so, an add-on doesn't; the flag is true or false")
{
    // Port-only (Redux HD's fan campaigns: the definitive downloads every copy has, you, 5 Dec).
    MCContentList::MCList list{.Format = 2, .Release = 14, .LowestProgram = 1};
    list.Packages = {{.Id = "dh42", .Version = "4.2", .Name = "Darkest Hours 4.2", .Definitive = true},
                     {.Id = "addon", .Version = "1", .Name = "An add-on"}};
    const std::string written = MCContentList::Write(list);
    const auto read = MCContentList::Read(written);
    REQUIRE(read.has_value());
    CHECK(read->Packages == list.Packages);
    CHECK(read->Packages.front().Definitive);
    CHECK(!read->Packages.back().Definitive);
    CHECK(!MCUpdateJson::Object(written)["packages"][1].contains("definitive"));

    MCUpdateJson::MCJson notTrue = MCUpdateJson::Object(written);
    notTrue["packages"][0]["definitive"] = "yes";
    CHECK(!MCContentList::Read(notTrue.dump()).has_value());
}

TEST_CASE("content list: paths outside the folder, alike but for case, or that Windows can't hold are refused")
{
    for (const std::string_view good :
         {"data/missions/m01.fit", "HD/terrain.hda", "ART.FST", "a/b c/d.e", "data/Redux update/x", "MCX.EXE",
          "SMACKW32.DLL", "data/console.fit", "nul-a.txt"})
    {
        CHECK_EQ(MCContentList::PathProblem(good), std::string());
    }

    for (const std::string_view bad : {"",
                                       "/etc/passwd",
                                       "../up",
                                       "data/../../up",
                                       "data//x",
                                       "data/./x",
                                       "data/",
                                       "C:/x",
                                       "data\\x",
                                       "a?b",
                                       "data/con",
                                       "data/LPT1.txt",
                                       "data/aux.fit",
                                       "data/x.",
                                       "data/x ",
                                       "Redux update/installed.json",
                                       "redux BACKUP/MCX.EXE",
                                       "tab\there",
                                       "Redux update",
                                       "Pilóto/測試.txt",
                                       "data/caf\xc3\xa9.fit",
                                       "PROGRA~1/x",
                                       "data/$MFT",
                                       "a$b/c",
                                       "NUL .txt",
                                       "data/nul. .fit",
                                       "com1 .x",
                                       "CONIN$",
                                       "data/conout$.txt"})
    {
        CHECK(!MCContentList::PathProblem(bad).empty());
    }

    CHECK(MCContentList::PathProblem("NUL .txt").find("device") != std::string::npos);
    CHECK(MCContentList::PathProblem("data/x~1.fit").find("another file") != std::string::npos);
    CHECK(MCContentList::PathProblem("Pilóto/x").find("ASCII") != std::string::npos);

    CHECK(MCContentList::PathProblem("data/com10").empty());
    CHECK(MCContentList::PathProblem(std::string(201, 'a')).find("longer") != std::string::npos);

    MCContentList::MCList list{.Format = 1, .Release = 3, .LowestProgram = 540};
    list.Zips.push_back({"base-1.zip", 100, MCSha256::Of("zip")});
    list.Files.push_back(Listed("data/a.fit", "a"));
    const auto read = MCContentList::Read(MCContentList::Write(list));
    REQUIRE(read.has_value());
    CHECK_EQ(read->Files.size(), size_t{1});
    CHECK_EQ(read->LowestProgram, uint64_t{540});

    MCContentList::MCList clash = list;
    clash.Files.push_back(Listed("DATA/A.FIT", "b"));
    const auto clashed = MCContentList::Read(MCContentList::Write(clash));
    REQUIRE(!clashed.has_value());
    CHECK(clashed.error().find("twice") != std::string::npos);

    MCContentList::MCList folderClash = list;
    folderClash.Files.push_back(Listed("Data/A.fit/inner", "b"));
    CHECK(!MCContentList::Read(MCContentList::Write(folderClash)).has_value());

    MCContentList::MCList unlistedZip = list;
    unlistedZip.Files.push_back(Listed("data/b.fit", "b", "base-2.zip"));
    CHECK(!MCContentList::Read(MCContentList::Write(unlistedZip)).has_value());

    MCContentList::MCList badPath = list;
    badPath.Files.push_back(Listed("../escape", "b"));
    CHECK(!MCContentList::Read(MCContentList::Write(badPath)).has_value());
}

TEST_CASE("content plan: kept, patched, fetched, the player's replaced and kept, old files removed, only the zips "
          "needed")
{
    const ScratchFolder scratch("plan");
    const std::filesystem::path& root = scratch.Path();
    // On disk: a file as released, an earlier one with a patch, one without, a mod, a file installed by an earlier
    // release and dropped since, and one dropped that the player changed. "DATA" is spelled as a CD has it.
    WriteText(root / "ART.FST", "art v2");
    WriteText(root / "DATA" / "patched.fit", "patched v1");
    WriteText(root / "DATA" / "fetched.fit", "fetched v1");
    WriteText(root / "DATA" / "mod.fit", "the player's own");
    WriteText(root / "DATA" / "dropped.fit", "dropped v1");
    WriteText(root / "DATA" / "changed.fit", "changed by the player");

    MCInstalled::MCRecord installed;
    installed.Release = 1;
    installed.Sets = GameOnly;
    installed.Files["DATA/DROPPED.FIT"] = {
        .Path = "DATA/dropped.fit", .Set = "game", .Sha256 = MCSha256::Of("dropped v1"), .Size = 10};
    installed.Files["DATA/CHANGED.FIT"] = {
        .Path = "DATA/changed.fit", .Set = "game", .Sha256 = MCSha256::Of("changed v1"), .Size = 10};

    MCContentList::MCList list{.Format = 1, .Release = 2, .LowestProgram = 540};
    list.Zips = {{"base-1.zip", 1000, MCSha256::Of("z1")},
                 {"base-2.zip", 2000, MCSha256::Of("z2")},
                 {"update-2.zip", 300, MCSha256::Of("z3")},
                 {"hd-1.zip", 5000, MCSha256::Of("z4")}};
    list.Files.push_back(Listed("ART.FST", "art v2", "base-1.zip"));
    MCContentList::MCFile patched = Listed("data/patched.fit", "patched v2", "update-2.zip");
    patched.Patches.push_back({MCSha256::Of("patched v1"), "patches/patched-1-2.hdiff", 40, MCSha256::Of("p")});
    list.Files.push_back(patched);
    list.Files.push_back(Listed("data/fetched.fit", "fetched v2", "update-2.zip"));
    list.Files.push_back(Listed("data/mod.fit", "mod v2", "base-2.zip"));
    list.Files.push_back(Listed("data/missions/new.fit", "new", "update-2.zip"));
    list.Files.push_back(Listed("HD/terrain.hda", "terrain", "hd-1.zip", std::string(MCContentList::HdSet)));
    const MCSha256::MCDigest listHash = MCSha256::Of("list 2");

    MCContentFolder folder(root);
    const auto plan = MCContentPlan::Make(folder, installed, list, listHash, GameOnly);
    REQUIRE(plan.has_value());
    CHECK(ActionFor(*plan, "ART.FST") == MCAction::Keep);
    CHECK(ActionFor(*plan, "data/patched.fit") == MCAction::Patch);
    CHECK(ActionFor(*plan, "data/fetched.fit") == MCAction::Fetch);
    CHECK(ActionFor(*plan, "data/mod.fit") == MCAction::Fetch);
    CHECK(ActionFor(*plan, "data/missions/new.fit") == MCAction::Fetch);
    CHECK(ActionFor(*plan, "DATA/dropped.fit") == MCAction::Remove);
    CHECK(ActionFor(*plan, "DATA/changed.fit") == MCAction::Remove);
    CHECK(!ActionFor(*plan, "HD/terrain.hda").has_value());
    CHECK(plan->Changes());

    // Kept in Redux backup: every file replaced or removed that an update didn't place as it is (the folder's own, the
    // mod, the one the player changed); the file the earlier release placed goes.
    CHECK(StepFor(*plan, "data/patched.fit")->Keep == MCKeep::Always);
    CHECK(StepFor(*plan, "data/fetched.fit")->Keep == MCKeep::Always);
    CHECK(StepFor(*plan, "data/mod.fit")->Keep == MCKeep::Always);
    CHECK(StepFor(*plan, "DATA/changed.fit")->Keep == MCKeep::Always);
    CHECK(StepFor(*plan, "DATA/dropped.fit")->Keep == MCKeep::IfChanged);

    // Files go where the folders are on disk; the patch is the one from the copy found.
    CHECK_EQ(StepFor(*plan, "data/fetched.fit")->OnDisk, std::string("DATA/fetched.fit"));
    CHECK_EQ(StepFor(*plan, "data/missions/new.fit")->OnDisk, std::string("DATA/missions/new.fit"));
    CHECK_EQ(StepFor(*plan, "data/patched.fit")->Patch->Name, std::string("patches/patched-1-2.hdiff"));

    // Only the zips holding a fetched file: base-1.zip holds only what's kept; hd-1.zip a set not chosen.
    REQUIRE_EQ(plan->Zips.size(), size_t{2});
    CHECK_EQ(plan->Zips[0].Name, std::string("base-2.zip"));
    CHECK_EQ(plan->Zips[1].Name, std::string("update-2.zip"));
    CHECK_EQ(plan->DownloadBytes, uint64_t{2000 + 300 + 40});
    CHECK_EQ(plan->StagedBytes, uint64_t{std::string_view("patched v2").size() + std::string_view("fetched v2").size() +
                                         std::string_view("mod v2").size() + std::string_view("new").size()});

    // The record: every listed file the release's as it'll be, placed by the update, but the one found as released.
    CHECK_EQ(plan->Record.Release, uint64_t{2});
    CHECK(plan->Record.List == listHash);
    CHECK(plan->Record.Files.at("DATA/PATCHED.FIT").Sha256 == MCSha256::Of("patched v2"));
    CHECK(plan->Record.Files.at("DATA/MOD.FIT").Sha256 == MCSha256::Of("mod v2"));
    CHECK(plan->Record.Files.at("DATA/MOD.FIT").Placed);
    CHECK(!plan->Record.Files.at("ART.FST").Placed);
    CHECK(!plan->Record.Files.contains("DATA/DROPPED.FIT"));
    CHECK(!plan->Record.Files.contains("DATA/CHANGED.FIT"));

    // With HD chosen, its file is fetched from its zip too.
    MCContentFolder again(root);
    const auto withHd = MCContentPlan::Make(again, installed, list, listHash, GameAndHd);
    REQUIRE(withHd.has_value());
    CHECK(ActionFor(*withHd, "HD/terrain.hda") == MCAction::Fetch);
    CHECK_EQ(withHd->Zips.size(), size_t{3});
}

TEST_CASE("content plan: a file as recorded keeps its hash; one changed since is hashed; HD dropped is removed")
{
    const ScratchFolder scratch("plan-record");
    const std::filesystem::path& root = scratch.Path();
    WriteText(root / "ART.FST", "art v2");
    WriteText(root / "HD" / "terrain.hda", "terrain v1");
    MCContentList::MCList list{.Format = 1, .Release = 2};
    list.Zips = {{"base-1.zip", 1000, MCSha256::Of("z1")}, {"hd-1.zip", 5000, MCSha256::Of("z2")}};
    list.Files.push_back(Listed("ART.FST", "art v2", "base-1.zip"));
    list.Files.push_back(Listed("HD/terrain.hda", "terrain v1", "hd-1.zip", std::string(MCContentList::HdSet)));

    MCContentFolder folder(root);
    const auto first = MCContentPlan::Make(folder, {}, list, MCSha256::Of("list"), GameAndHd);
    REQUIRE(first.has_value());
    CHECK(!first->Changes());

    // The record read back as written.
    const auto record = MCInstalled::FromText(MCInstalled::Text(first->Record));
    REQUIRE(record.has_value());
    CHECK_EQ(record->Files.size(), size_t{2});
    CHECK(record->Sets == GameAndHd);
    CHECK_EQ(record->Files.at("ART.FST").Written, first->Record.Files.at("ART.FST").Written);

    // Bytes changed behind the record's back but size and time put back: the recorded hash is trusted, so it stays.
    const std::filesystem::path art = root / "ART.FST";
    const auto written = std::filesystem::last_write_time(art);
    WriteText(art, "art v3");
    std::filesystem::last_write_time(art, written);
    MCContentFolder second(root);
    const auto trusted = MCContentPlan::Make(second, *record, list, MCSha256::Of("list"), GameAndHd);
    REQUIRE(trusted.has_value());
    CHECK(ActionFor(*trusted, "ART.FST") == MCAction::Keep);

    // Its time moved on: it's hashed, and found not to be the release's: fetched again, the one found kept in Redux
    // backup (found in place, no update placed it).
    CHECK(!record->Files.at("ART.FST").Placed);
    std::filesystem::last_write_time(art, written + std::chrono::seconds(5));
    MCContentFolder third(root);
    const auto rehashed = MCContentPlan::Make(third, *record, list, MCSha256::Of("list"), GameAndHd);
    REQUIRE(rehashed.has_value());
    CHECK(ActionFor(*rehashed, "ART.FST") == MCAction::Fetch);
    CHECK(StepFor(*rehashed, "ART.FST")->Keep == MCKeep::Always);

    // HD removed from the copy's sets: its files go, deleted though found in place (GET downloads them again).
    MCContentFolder fourth(root);
    const auto dropped = MCContentPlan::Make(fourth, *record, list, MCSha256::Of("list"), GameOnly);
    REQUIRE(dropped.has_value());
    CHECK(ActionFor(*dropped, "HD/terrain.hda") == MCAction::Remove);
    CHECK(StepFor(*dropped, "HD/terrain.hda")->Keep == MCKeep::Never);
    CHECK(!dropped->Record.Sets.contains(std::string(MCContentList::HdSet)));
}

TEST_CASE("content plan: on Windows the program's own files are left to it, never planned or recorded; on the Mac "
          "they're content")
{
    const ScratchFolder scratch("plan-program");
    const std::filesystem::path& root = scratch.Path();
    // The Windows setup put the game in MCX.EXE's place and Redux's editor in MCEditor.exe's; the release lists the
    // original's, and an earlier copy recorded the game's MCX.EXE as placed.
    WriteText(root / "MCX.EXE", "the game");
    WriteText(root / "MCEditor.exe", "Redux's editor");
    WriteText(root / "data" / "m01.fit", "mission v1");
    MCInstalled::MCRecord installed;
    installed.Release = 1;
    installed.Sets = GameOnly;
    installed.Files["MCX.EXE"] = {.Path = "MCX.EXE", .Set = "game", .Sha256 = MCSha256::Of("the game"), .Size = 8};
    MCContentList::MCList list{.Format = 1, .Release = 2};
    list.Zips = {{"base-1.zip", 1000, MCSha256::Of("z1")}};
    list.Files.push_back(Listed("MCX.EXE", "the original", "base-1.zip"));
    list.Files.push_back(Listed("mceditor.EXE", "the original editor", "base-1.zip"));
    list.Files.push_back(Listed("data/m01.fit", "mission v2", "base-1.zip"));

    MCContentFolder windowsFolder(root);
    const auto windows = MCContentPlan::Make(windowsFolder, installed, list, MCSha256::Of("list"), GameOnly, {},
                                             MCReleaseFile::WindowsPlatform);
    REQUIRE(windows.has_value());
    CHECK(!StepFor(*windows, "MCX.EXE"));
    CHECK(!StepFor(*windows, "mceditor.EXE"));
    CHECK(ActionFor(*windows, "data/m01.fit") == MCAction::Fetch);
    CHECK_EQ(windows->Steps.size(), size_t{1});
    CHECK(!windows->Record.Files.contains("MCX.EXE"));
    CHECK(!windows->Record.Files.contains("MCEDITOR.EXE"));
    CHECK_EQ(windows->Record.SetBytes.at("game"), uint64_t{10});
    CHECK(!windows->Hashes.contains("MCX.EXE"));

    // HD OPTIONS' REMOVE from such a record leaves them too.
    MCContentFolder removalFolder(root);
    const auto removal = MCContentPlan::Removal(removalFolder, installed, GameOnly, {}, MCReleaseFile::WindowsPlatform);
    REQUIRE(removal.has_value());
    CHECK(removal->Steps.empty());
    CHECK(!removal->Record.Files.contains("MCX.EXE"));

    // On the Mac the game folder holds no program: MCX.EXE and MCEditor.exe are the release's.
    MCContentFolder macFolder(root);
    const auto mac =
        MCContentPlan::Make(macFolder, installed, list, MCSha256::Of("list"), GameOnly, {}, MCReleaseFile::MacPlatform);
    REQUIRE(mac.has_value());
    CHECK(ActionFor(*mac, "MCX.EXE") == MCAction::Fetch);
    CHECK(ActionFor(*mac, "mceditor.EXE") == MCAction::Fetch);
    CHECK(mac->Record.Files.contains("MCX.EXE"));
    CHECK(MCContentPlan::LeftToProgram(MCReleaseFile::WindowsPlatform, "mechcommander redux README.txt"));
    CHECK(!MCContentPlan::LeftToProgram(MCReleaseFile::MacPlatform, "MCX.EXE"));
    CHECK(!MCContentPlan::LeftToProgram(MCReleaseFile::WindowsPlatform, "data/MCX.EXE"));
}

TEST_CASE("content plan: a folder or link in a file's place stops the plan, naming it")
{
    const ScratchFolder scratch("plan-blocked");
    const std::filesystem::path& root = scratch.Path();
    std::filesystem::create_directories(root / "data" / "a.fit");
    MCContentList::MCList list{.Format = 1, .Release = 2};
    list.Zips = {{"base-1.zip", 1000, MCSha256::Of("z1")}};
    list.Files.push_back(Listed("data/a.fit", "a", "base-1.zip"));
    MCContentFolder folder(root);
    const auto blocked = MCContentPlan::Make(folder, {}, list, MCSha256::Of("list"), GameOnly);
    REQUIRE(!blocked.has_value());
    CHECK(blocked.error().find("in its way") != std::string::npos);

#ifndef _WIN32
    // Windows makes links only for administrators or in developer mode: the Mac checks a link along the way.
    std::filesystem::remove_all(root / "data");
    std::filesystem::create_directories(root / "elsewhere");
    std::filesystem::create_directory_symlink(root / "elsewhere", root / "data");
    MCContentFolder linked(root);
    const auto link = MCContentPlan::Make(linked, {}, list, MCSha256::Of("list"), GameOnly);
    REQUIRE(!link.has_value());
    CHECK(link.error().find("link") != std::string::npos);
#endif
}

TEST_CASE("content plan: a folder that can't be listed stops the plan, naming it; one that isn't there holds nothing")
{
    const ScratchFolder scratch("plan-unlisted");
    const std::filesystem::path& root = scratch.Path();
    WriteText(root / "data" / "a.fit", "a");
    WriteText(root / "data" / "dropped.fit", "dropped");
    MCContentList::MCList list{.Format = 1, .Release = 2};
    list.Zips = {{"base-1.zip", 1000, MCSha256::Of("z1")}};
    list.Files.push_back(Listed("data/a.fit", "a", "base-1.zip"));
    MCInstalled::MCRecord installed;
    installed.Files["DATA/DROPPED.FIT"] = {
        .Path = "data/dropped.fit", .Set = "game", .Sha256 = MCSha256::Of("dropped"), .Size = 7};

#ifndef _WIN32
    // The Mac stands in for any listing that fails: a folder this account can't read.
    const std::filesystem::path data = root / "data";
    std::filesystem::permissions(data, std::filesystem::perms::none);
    MCContentFolder folder(root);
    const auto unlisted = MCContentPlan::Make(folder, installed, list, MCSha256::Of("list"), GameOnly);
    MCContentList::MCList recordedOnly = list;
    recordedOnly.Files.clear();
    const auto removal = MCContentPlan::Make(folder, installed, recordedOnly, MCSha256::Of("list"), GameOnly);
    std::filesystem::permissions(data, std::filesystem::perms::owner_all);
    REQUIRE(!unlisted.has_value());
    CHECK(unlisted.error().find("can't be listed") != std::string::npos);
    CHECK(unlisted.error().find(MCFileSystem::ToUtf8(data)) != std::string::npos);
    REQUIRE(!removal.has_value());
    CHECK(removal.error().find("can't be listed") != std::string::npos);

    // The failed listing isn't kept: listed again, the files are there.
    const auto listed = MCContentPlan::Make(folder, installed, list, MCSha256::Of("list"), GameOnly);
    REQUIRE(listed.has_value());
    CHECK(ActionFor(*listed, "data/a.fit") == MCAction::Keep);
    CHECK(ActionFor(*listed, "data/dropped.fit") == MCAction::Remove);
#endif

    // A game folder that isn't there: every file is fetched, placed as listed.
    MCContentFolder missing(root / "not-there");
    const auto fresh = MCContentPlan::Make(missing, {}, list, MCSha256::Of("list"), GameOnly);
    REQUIRE(fresh.has_value());
    CHECK(ActionFor(*fresh, "data/a.fit") == MCAction::Fetch);
    CHECK_EQ(StepFor(*fresh, "data/a.fit")->OnDisk, std::string("data/a.fit"));
}
