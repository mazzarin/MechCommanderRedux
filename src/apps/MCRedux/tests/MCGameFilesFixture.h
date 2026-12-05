#pragma once

#include "MCContentFixture.h"
#include "MCFastFileFixture.h"
#include "lib/MCFile.h"

#include <filesystem>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

// The game's files as a test lays out folders of them (an install, a launcher's copy, a fan campaign's package) and
// reads them back as the game finds them.

namespace MCGameFilesFixture
{
    /// <summary>An archive at <paramref name="path"/> of <paramref name="entries"/> (game path, text).</summary>
    inline void WriteArchive(const std::filesystem::path& path,
                             std::initializer_list<std::pair<std::string_view, std::string_view>> entries)
    {
        std::vector<MCFastFileFixture::FastEntry> built;

        for (const auto& [name, text] : entries)
        {
            built.push_back({.Name = std::string(name), .Data = std::vector<uint8_t>(text.begin(), text.end())});
        }

        MCContentFixture::Write(path, MCContentFixture::Text(MCFastFileFixture::BuildFastFile(built)));
    }

    /// <summary>
    /// Whether <paramref name="path"/> is the file at <paramref name="file"/> (on a disk that ignores case, the game takes
    /// a path as spelled when it's there).
    /// </summary>
    inline bool IsFile(const std::filesystem::path& path, const std::filesystem::path& file)
    {
        std::error_code error;
        return std::filesystem::equivalent(path, file, error);
    }

    /// <summary>The bytes the game reads for <paramref name="gamePath"/> (MCFile: loose, else the archives), or none.</summary>
    inline std::optional<std::string> GameFile(std::string_view gamePath)
    {
        MCFile file;

        if (file.Open(gamePath) != NO_ERR)
        {
            return std::nullopt;
        }

        std::vector<uint8_t> bytes(file.GetLength());
        file.Read(bytes);
        return std::string(bytes.begin(), bytes.end());
    }
}
