#include "stdafx.h"
#include "network/MCMcoSwitch.h"

#include "lib/MCFitIniFile.h"
#include "lib/MCThreadKeeper.h"
#include "network/MCMcoKeys.h"
#include "network/MCMcoSeats.h"
#include "platform/MCFileSystem.h"
#include <condition_variable>
#include <mutex>
#include <thread>

namespace
{
    /// <summary>The rooms part as last heard: a FIT file in the user folder, its own (never the device seed's).</summary>
    constexpr std::string_view SwitchFile = MCMcoSwitchFile;
    constexpr std::string_view SwitchBlock = "Mco";
    constexpr std::string_view RoomsEntry = "Rooms";
    /// <summary>What a game that has never heard the switch takes it as.</summary>
    constexpr bool RoomsNeverHeard = true;

    /// <summary>The rooms part, once read from the user folder (or heard).</summary>
    std::optional<bool> Rooms;

    bool ReadRooms()
    {
        MCFitIniFile file;

        if (file.Open(MCFileSystem::SettingsToRead(SwitchFile)) != 0 || file.SeekBlock(SwitchBlock) != 0)
        {
            return RoomsNeverHeard;
        }

        return file.Read<bool>(RoomsEntry).value_or(RoomsNeverHeard);
    }

    void KeepRooms(bool rooms)
    {
        MCFitIniFile file;

        if (const int32_t result = file.Create(MCFileSystem::SettingsToWrite(SwitchFile)); result != 0)
        {
            SDL_Log("MCO switch: cannot create %s (%#x); MCO's rooms %s this run only", SwitchFile.data(),
                    static_cast<uint32_t>(result), rooms ? "show" : "stay hidden");
            return;
        }

        file.WriteBlock(SwitchBlock);
        file.WriteIdBoolean(RoomsEntry, rooms);
    }

    /// <summary>
    /// Port-only (Redux HD): the rooms part's writes, each on a thread the process's keeper joins (MCThreadKeeper), so
    /// INTERNET's frame never waits on the disk: one at a time (FileLock), each the newest heard; how many are under way.
    /// </summary>
    std::mutex FileLock;
    std::mutex StateLock;
    std::condition_variable Written;
    bool Newest = RoomsNeverHeard;
    int32_t Pending = 0;

    void KeepRoomsLater(bool rooms)
    {
        {
            const std::scoped_lock lock(StateLock);
            Newest = rooms;
            Pending++;
        }

        MCThreadKeeper::Process().Keep(std::thread(
            []
            {
                {
                    const std::scoped_lock file(FileLock);
                    bool newest = RoomsNeverHeard;

                    {
                        const std::scoped_lock lock(StateLock);
                        newest = Newest;
                    }

                    KeepRooms(newest);
                }

                const std::scoped_lock lock(StateLock);
                Pending--;
                Written.notify_all();
            }));
    }

    /// <summary>Waits for the rooms part's writes under way.</summary>
    void WaitWritten()
    {
        std::unique_lock lock(StateLock);
        Written.wait(lock, [] { return Pending == 0; });
    }
}

void MCMcoSwitch::Load()
{
    Rooms = ReadRooms();
}

void MCMcoSwitch::Heard(const MCMcoSwitchSaid& said)
{
    if (said.Hosts != MCMcoSeats::HostsOn())
    {
        SDL_Log("MCO switch: INTERNET's games %s on MechCommander Online too",
                said.Hosts ? "are hosted" : "aren't hosted");
        MCMcoSeats::SetHostsOn(said.Hosts);
    }

    if (said.Rooms != RoomsOn())
    {
        SDL_Log("MCO switch: MechCommander Online's rooms %s in INTERNET", said.Rooms ? "show" : "are hidden");
        Rooms = said.Rooms;
        KeepRoomsLater(said.Rooms);
    }
}

bool MCMcoSwitch::RoomsOn()
{
    if (!Rooms.has_value())
    {
        Rooms = ReadRooms();
    }

    return *Rooms;
}

void MCMcoSwitch::ReadAgainForTests()
{
    WaitWritten();
    Rooms.reset();
}
