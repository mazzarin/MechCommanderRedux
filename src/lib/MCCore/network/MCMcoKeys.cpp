#include "stdafx.h"
#include "network/MCMcoKeys.h"

#include "lib/MCRandomId.h"
#include "platform/MCUtf8Path.h"
#include "update/MCUpdateDisk.h"

#include <SDL3/SDL_log.h>

#include <algorithm>
#include <cstdint>
#include <format>
#include <fstream>
#include <memory>
#include <system_error>

namespace
{
    /// <summary>The file a save is written to before it's moved over the sign-in's.</summary>
    constexpr std::string_view WritingSuffix = ".writing";
    /// <summary>Far more than a sign-in's line: a file this long isn't one, and isn't read.</summary>
    constexpr std::uintmax_t KeptMostBytes = 4096;

    /// <summary>The seed's line in its file: the key, then the seed.</summary>
    constexpr std::string_view SeedKey = "DeviceSeed=";

    /// <summary>The seed in <paramref name="file"/>, if it holds one.</summary>
    std::optional<std::string> SeedIn(const std::filesystem::path& file)
    {
        std::ifstream in(file);
        std::string line;

        while (in && std::getline(in, line))
        {
            if (line.starts_with(SeedKey) && MCIsRandomId(line.substr(SeedKey.size())))
            {
                return line.substr(SeedKey.size());
            }
        }

        return std::nullopt;
    }

    /// <summary>Overwrites the sign-in's text before it's let go.</summary>
    void Wipe(std::string& text)
    {
        std::ranges::fill(text, '\0');
        text.clear();
    }

    /// <summary>Writes <paramref name="text"/> as a new file only its owner may read; whether it could (logged).</summary>
    bool WriteOwnerOnly(const std::filesystem::path& path, std::string_view text)
    {
        auto file = MCNewFile::Create(path, MCNewFile::MCReaders::Owner);

        if (!file)
        {
            SDL_Log("MechCommander Online: the sign-in can't be written (%s)", file.error().c_str());
            return false;
        }

        return file->WriteAt(0, text) && file->Close();
    }
}

std::optional<MCMcoKept> MCMcoKeysFile::Load()
{
    const std::scoped_lock lock(_Lock);
    const std::string shown = MCFileSystem::ToUtf8(_File);
    std::error_code error;

    if (!std::filesystem::exists(_File, error))
    {
        if (error)
        {
            SDL_Log("MechCommander Online: %s can't be looked at (%s)", shown.c_str(), error.message().c_str());
        }

        return std::nullopt;
    }

    if (const std::uintmax_t size = std::filesystem::file_size(_File, error); error || size > KeptMostBytes)
    {
        SDL_Log("MechCommander Online: %s isn't read: %s", shown.c_str(),
                error ? error.message().c_str() : "it's too long to be a sign-in");
        return std::nullopt;
    }

    auto text = MakeDisk()->ReadText(_File);

    if (!text)
    {
        SDL_Log("MechCommander Online: the sign-in isn't read (%s)", text.error().c_str());
        return std::nullopt;
    }

    std::optional<MCMcoKept> kept = MCMcoKeptFrom(*text);
    Wipe(*text);

    if (!kept)
    {
        SDL_Log("MechCommander Online: %s isn't a sign-in; the next one kept replaces it", shown.c_str());
    }

    return kept;
}

bool MCMcoKeysFile::Save(const MCMcoKept& kept)
{
    const std::scoped_lock lock(_Lock);
    const std::unique_ptr<MCUpdateDisk> disk = MakeDisk();
    const std::filesystem::path folder = _File.parent_path();
    std::filesystem::path writing = _File;
    writing += WritingSuffix;

    std::string text = MCMcoKeptText(kept);
    const bool saved = disk->MakeFolders(folder) && WriteOwnerOnly(writing, text) && disk->FlushFile(writing) &&
                       disk->Rename(writing, _File) && disk->FlushFolder(folder);
    Wipe(text);

    if (!saved)
    {
        SDL_Log("MechCommander Online: the sign-in couldn't be kept in %s", MCFileSystem::ToUtf8(_File).c_str());
        // A half-written save holds tokens too. Only its owner can read it, and the next save replaces it, so one
        // that can't be removed now is left.
        std::error_code error;
        std::filesystem::remove(writing, error);
    }

    return saved;
}

void MCMcoKeysFile::Erase()
{
    const std::scoped_lock lock(_Lock);
    std::error_code error;
    std::filesystem::remove(_File, error);

    if (error)
    {
        SDL_Log("MechCommander Online: the sign-in in %s couldn't be removed (%s)", MCFileSystem::ToUtf8(_File).c_str(),
                error.message().c_str());
    }
}

std::expected<std::string, std::string> MCMcoDeviceSeed(const std::filesystem::path& userFolder)
{
    const std::filesystem::path file = userFolder / MCMcoSeedFile;

    if (std::optional<std::string> seed = SeedIn(file))
    {
        return std::move(*seed);
    }

    // A file without the seed is an earlier build's MCO switch, written over it: the switch keeps its value in its own
    // file (the seed it replaced is gone).
    std::error_code error;
    const std::filesystem::path switchFile = userFolder / MCMcoSwitchFile;

    if (std::filesystem::exists(file, error) && !std::filesystem::exists(switchFile, error))
    {
        std::filesystem::rename(file, switchFile, error);

        if (error)
        {
            SDL_Log("MechCommander Online: an earlier build's switch in %s isn't moved to %s (%s); it's written over",
                    MCFileSystem::ToUtf8(file).c_str(), MCFileSystem::ToUtf8(switchFile).c_str(),
                    error.message().c_str());
        }
        else
        {
            SDL_Log("MechCommander Online: an earlier build's switch in %s moved to %s",
                    MCFileSystem::ToUtf8(file).c_str(), MCFileSystem::ToUtf8(switchFile).c_str());
        }
    }

    std::string seed = MCRandomId();
    std::filesystem::create_directories(userFolder, error);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << SeedKey << seed << '\n';
    out.close();

    if (!out)
    {
        return std::unexpected(std::format("Can't write {}", MCFileSystem::ToUtf8(file)));
    }

    return seed;
}
