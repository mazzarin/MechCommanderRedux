#include "stdafx.h"
#include "network/MCInternetCopy.h"

#include "lib/MCFitIniFile.h"
#include "lib/MCRandomId.h"
#include <optional>

namespace
{
    constexpr std::string_view CopyFile = "internet.cfg";
    constexpr std::string_view CopyBlock = "Internet";
    constexpr std::string_view IdEntry = "Id";

    /// <summary>
    /// Port-only (Redux HD): the ID of a run that couldn't keep one in internet.cfg, the same for every game it joins or
    /// hosts (each asks again), and kept there once the file can be written.
    /// </summary>
    std::optional<std::string> RunsOwn;
}

std::string MCInternetCopyId()
{
    if (MCFitIniFile file; file.Open(CopyFile) == 0 && file.SeekBlock(CopyBlock) == 0)
    {
        if (MCFitResult<std::string> id = file.Read<std::string>(IdEntry); id.has_value() && MCIsRandomId(*id))
        {
            return std::move(*id);
        }
    }

    // Port-only (Redux HD): a run's own ID once it has one, so a copy that can't keep its ID isn't another copy at each
    // join (a removed player's cooldown went by the ID).
    std::string id = RunsOwn.value_or(MCRandomId());
    MCFitIniFile file;

    if (const int32_t result = file.Create(CopyFile); result != 0)
    {
        if (!RunsOwn.has_value())
        {
            SDL_Log("Internet games: cannot create %s (%#x); this copy's ID lasts this run only", CopyFile.data(),
                    static_cast<uint32_t>(result));
        }

        RunsOwn = id;
        return id;
    }

    file.WriteBlock(CopyBlock);
    file.WriteIdString(IdEntry, id);
    RunsOwn.reset();
    return id;
}
