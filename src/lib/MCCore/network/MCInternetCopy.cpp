#include "stdafx.h"
#include "network/MCInternetCopy.h"

#include "lib/MCFitIniFile.h"
#include "lib/MCRandomId.h"
#include <format>
#include <optional>
#include <string>

namespace
{
    constexpr std::string_view CopyFile = "internet.cfg";
    constexpr std::string_view CopyBlock = "Internet";
    constexpr std::string_view IdEntry = "Id";

    /// <summary>
    /// Port-only (Redux HD): the ID of a run that couldn't keep one in internet.cfg, the same for every game it joins or
    /// hosts (each asks again), until the file is read back holding it.
    /// </summary>
    std::optional<std::string> RunsOwn;
    /// <summary>The log has said this run's ID isn't kept (once a run).</summary>
    bool UnkeptSaid = false;

    /// <summary>The ID internet.cfg holds, if it can be read and holds one.</summary>
    std::optional<std::string> KeptId()
    {
        if (MCFitIniFile file; file.Open(CopyFile) == 0 && file.SeekBlock(CopyBlock) == 0)
        {
            if (MCFitResult<std::string> id = file.Read<std::string>(IdEntry); id.has_value() && MCIsRandomId(*id))
            {
                return std::move(*id);
            }
        }

        return std::nullopt;
    }

    /// <summary>Writes <paramref name="id"/> in internet.cfg: 0, or why the file couldn't be made.</summary>
    int32_t WriteId(std::string_view id)
    {
        MCFitIniFile file;

        if (const int32_t result = file.Create(CopyFile); result != 0)
        {
            return result;
        }

        file.WriteBlock(CopyBlock);
        file.WriteIdString(IdEntry, id);
        file.Close();
        return 0;
    }
}

std::string MCInternetCopyId()
{
    if (std::optional<std::string> kept = KeptId(); kept.has_value())
    {
        RunsOwn.reset();
        return std::move(*kept);
    }

    // Port-only (Redux HD): a run's own ID once it has one, so a copy that can't keep its ID isn't another copy at each
    // join (a removed player's cooldown went by the ID). Kept by the run until the file is read back holding it: a file
    // made but not written (a full disk, a quota) holds none.
    std::string id = RunsOwn.value_or(MCRandomId());
    RunsOwn = id;
    const int32_t written = WriteId(id);

    if (KeptId() == id)
    {
        RunsOwn.reset();
        return id;
    }

    if (!UnkeptSaid)
    {
        UnkeptSaid = true;
        const std::string why = written != 0 ? std::format("not made: {:#x}", static_cast<uint32_t>(written))
                                             : std::string("written, but not read back");
        SDL_Log("Internet games: cannot keep this copy's ID in %s (%s); it lasts this run only", CopyFile.data(),
                why.c_str());
    }

    return id;
}
