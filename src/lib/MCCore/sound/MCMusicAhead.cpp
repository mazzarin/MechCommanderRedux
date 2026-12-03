#include "stdafx.h"
#include "sound/MCMusicAhead.h"
#include "gameos/MCSoundResource.h"
#include "platform/MCFrameLog.h"
#include "sound/MCHdAudio.h"
#include "sprite/MCHdArt.h"

namespace
{
    /// <summary>Bytes in a KB, for the frame log's note.</summary>
    constexpr double BytesPerKb = 1024.0;

    /// <summary>What a track is opened for: the HD audio setting and the HD art pack it was looked for in.</summary>
    struct MCMusicSettings
    {
        int HdAudio = HdAudioOff;
        uint64_t PackVersion = 0;

        bool operator==(const MCMusicSettings&) const = default;
    };

    /// <summary>The settings a track opened now is for (the game's thread's).</summary>
    MCMusicSettings SettingsNow()
    {
        return {.HdAudio = GHdAudio, .PackVersion = MCHdArt::PackVersion()};
    }

    /// <summary>
    /// A track to open: its name, its HD music as looked for, the settings it was looked for with, and the holds' count
    /// of let-gos when it was handed over (one opened for a game since let go of isn't kept).
    /// </summary>
    struct MCMusicJob
    {
        std::string Name;
        std::optional<std::filesystem::path> HdMusic;
        MCMusicSettings Settings;
        uint64_t Generation = 0;
    };

    /// <summary>A track held, or being opened (no stream yet).</summary>
    struct MCHeldMusic
    {
        std::shared_ptr<MCSoundResource> Stream;
        std::optional<std::filesystem::path> HdMusic;
        MCMusicSettings Settings;
        /// <summary>Set once the thread has opened it (no stream: it couldn't, and its play will open it).</summary>
        bool Done = false;
    };

    /// <summary>The thread that opens the tracks, its jobs, the tracks held, and what it opened since the last finish.</summary>
    struct MCHolding
    {
        /// <summary>Guards what follows, which the game's thread and the holding thread share.</summary>
        std::mutex Lock;
        /// <summary>Told of every job handed over and every job done.</summary>
        std::condition_variable_any Changed;
        std::deque<MCMusicJob> Jobs;
        /// <summary>Set while the thread opens a track.</summary>
        bool Working = false;
        /// <summary>The tracks held or being opened, by name.</summary>
        std::map<std::string, MCHeldMusic, std::less<>> Held;
        /// <summary>The tracks opened, and their primes' bytes, since the last MCMusicAhead::FinishHolding.</summary>
        size_t Opened = 0;
        size_t PrimedBytes = 0;
        /// <summary>How many times every track was let go of (MCMusicAhead::LetGo).</summary>
        uint64_t Generation = 0;
        /// <summary>The holding thread, started with the first job; last, so it stops before the rest goes.</summary>
        std::jthread Thread;
    };

    MCHolding& Holding()
    {
        static MCHolding holding;
        return holding;
    }

    /// <summary>Opens the jobs' tracks one at a time, each into its place, until asked to stop.</summary>
    void OpenAhead(std::stop_token stop)
    {
        MCHolding& holding = Holding();
        std::unique_lock lock(holding.Lock);

        while (holding.Changed.wait(lock, stop, [&holding] { return !holding.Jobs.empty(); }))
        {
            const MCMusicJob job = std::move(holding.Jobs.front());
            holding.Jobs.pop_front();
            holding.Working = true;
            lock.unlock();
            std::shared_ptr<MCSoundResource> stream = MCSoundResource::OpenAhead(job.Name, job.HdMusic);
            lock.lock();
            holding.Working = false;

            // Into the place it was opened for only: a track let go of meanwhile, or held again for other settings or
            // another game, drops it.
            if (const auto found = holding.Held.find(job.Name); found != holding.Held.end() && !found->second.Done &&
                                                                found->second.Settings == job.Settings &&
                                                                job.Generation == holding.Generation)
            {
                holding.Opened += stream != nullptr ? 1 : 0;
                holding.PrimedBytes += stream != nullptr ? stream->PrimedBytes() : 0;
                found->second.Stream = std::move(stream);
                found->second.Done = true;
            }

            holding.Changed.notify_all();
        }
    }

    /// <summary>Puts <paramref name="job"/>'s track in place to be opened, and hands it to the thread (under the lock).</summary>
    void Queue(MCHolding& holding, MCMusicJob job)
    {
        job.Generation = holding.Generation;
        holding.Held.insert_or_assign(job.Name, MCHeldMusic{.HdMusic = job.HdMusic, .Settings = job.Settings});
        holding.Jobs.push_back(std::move(job));

        if (!holding.Thread.joinable())
        {
            holding.Thread = std::jthread(OpenAhead);
        }

        holding.Changed.notify_all();
    }
}

void MCMusicAhead::Hold(std::span<const std::string> names)
{
    MCHolding& holding = Holding();
    const MCMusicSettings now = SettingsNow();
    const std::set<std::string_view> wanted(names.begin(), names.end());
    std::vector<std::string> missing;

    {
        const std::scoped_lock lock(holding.Lock);
        std::erase_if(holding.Held, [&wanted, &now](const auto& held)
                      { return !wanted.contains(held.first) || held.second.Settings != now; });
        // Their jobs not started yet go too.
        std::erase_if(holding.Jobs,
                      [&holding](const MCMusicJob& job)
                      {
                          const auto found = holding.Held.find(job.Name);
                          return found == holding.Held.end() || found->second.Settings != job.Settings;
                      });

        for (const std::string_view name : wanted)
        {
            if (!holding.Held.contains(name))
            {
                missing.emplace_back(name);
            }
        }
    }

    // The HD music looked for out of the lock: a look at the pack's folder each.
    std::vector<MCMusicJob> jobs;
    jobs.reserve(missing.size());

    for (std::string& name : missing)
    {
        std::optional<std::filesystem::path> hdMusic = MCHdAudio::Music(name);
        jobs.push_back({.Name = std::move(name), .HdMusic = std::move(hdMusic), .Settings = now});
    }

    const std::scoped_lock lock(holding.Lock);

    for (MCMusicJob& job : jobs)
    {
        Queue(holding, std::move(job));
    }
}

void MCMusicAhead::FinishHolding()
{
    MCHolding& holding = Holding();
    const auto from = std::chrono::steady_clock::now();
    std::unique_lock lock(holding.Lock);
    holding.Changed.wait(lock, [&holding] { return holding.Jobs.empty() && !holding.Working; });

    if (holding.Opened > 0)
    {
        MCFrameLog::Note(
            std::format("music held ahead: {} tracks ({:.0f} KB primed), the load's end waited {:.1f} ms for them",
                        holding.Opened, static_cast<double>(holding.PrimedBytes) / BytesPerKb,
                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count()));
    }

    holding.Opened = 0;
    holding.PrimedBytes = 0;
}

std::shared_ptr<MCSoundResource> MCMusicAhead::Take(std::string_view name)
{
    MCHolding& holding = Holding();
    const std::scoped_lock lock(holding.Lock);
    const auto found = holding.Held.find(name);

    if (found == holding.Held.end() || !found->second.Done)
    {
        return nullptr;
    }

    const MCMusicSettings now = SettingsNow();
    std::shared_ptr<MCSoundResource> stream = std::move(found->second.Stream);
    std::optional<std::filesystem::path> hdMusic = found->second.HdMusic;

    // Held for other HD audio settings (the player changed them since): let go of, and opened again for these, its HD
    // music looked for again (once a change).
    if (found->second.Settings != now)
    {
        stream.reset();
        hdMusic = MCHdAudio::Music(name);
    }
    else if (stream == nullptr)
    {
        // It couldn't be opened ahead: its play opens it, as ever.
        return nullptr;
    }

    Queue(holding, {.Name = std::string(name), .HdMusic = std::move(hdMusic), .Settings = now});
    return stream;
}

void MCMusicAhead::LetGo()
{
    MCHolding& holding = Holding();
    std::unique_lock lock(holding.Lock);
    ++holding.Generation;
    holding.Jobs.clear();
    holding.Held.clear();
    holding.Opened = 0;
    holding.PrimedBytes = 0;
    // A track being opened (a file's open and its first read at most) is let finish before the game's files go.
    holding.Changed.wait(lock, [&holding] { return !holding.Working; });
}
