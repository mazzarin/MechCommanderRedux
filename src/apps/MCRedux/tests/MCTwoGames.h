#pragma once
// Two games, each a process of its own, on the loopback (a LAN match's test, co-op's): their frames paced by the clock
// so both games' battles go on together, the waits for each other, and the files they signal by.
#include "MCTest.h"
#include "MCTestGuest.h"
#include "TestGame.h"
#include "mission/MCScenario.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string_view>
#include <thread>

namespace MCTwoGames
{
    /// <summary>How long a game waits for the other, which boots and loads beside it on a loaded machine.</summary>
    inline constexpr std::chrono::seconds PeerWait{90};
    /// <summary>The match's seconds in one of the clock's, the same in both games, and the least time a frame takes.</summary>
    inline constexpr float MatchSpeed = 4.0f;
    inline constexpr std::chrono::milliseconds LeastFrame{16};

    /// <summary>The guest's: the host's word that its test has ended (none in the host's own game).</summary>
    inline std::filesystem::path HostEnded;

    /// <summary>
    /// Runs a frame as long as the clock's time since the last (at <see cref="MatchSpeed"/>), so that both games' matches
    /// go on together: the tests' frames are a fixed length, however fast each game runs them.
    /// </summary>
    inline void PacedFrame()
    {
        static std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
        std::this_thread::sleep_until(last + LeastFrame);
        const auto now = std::chrono::steady_clock::now();
        const float seconds = std::chrono::duration<float>(now - last).count() * MatchSpeed;
        last = now;
        MCTestGame::RunFrame(std::min(seconds, MCScenario::MaxFrameLength));
    }

    /// <summary>
    /// Plays <paramref name="frame"/>s until <paramref name="done"/>, for <see cref="PeerWait"/> at most, and no longer
    /// than the host's test: whether it did.
    /// </summary>
    inline bool PlayUntil(const std::function<bool()>& done, const std::function<void()>& frame = PacedFrame)
    {
        const auto deadline = std::chrono::steady_clock::now() + PeerWait;

        while (!done())
        {
            if (std::chrono::steady_clock::now() >= deadline ||
                (!HostEnded.empty() && std::filesystem::exists(HostEnded)))
            {
                return false;
            }

            frame();
        }

        return true;
    }

    /// <summary>
    /// Plays <paramref name="frame"/>s until <paramref name="done"/>, ending the test when that doesn't come, saying
    /// <paramref name="what"/> was waited for and what the game's dialog says.
    /// </summary>
    inline void PlayTo(std::string_view what, const std::function<bool()>& done,
                       const std::function<void()>& frame = PacedFrame)
    {
        if (!PlayUntil(done, frame))
        {
            FAIL(std::format("waited for {}; the dialog says \"{}\"", what, MCTestGuest::DialogText()));
        }
    }

    /// <summary>Writes <paramref name="text"/> as the file <paramref name="path"/>, whole once it's there.</summary>
    inline void Say(const std::filesystem::path& path, std::string_view text)
    {
        std::filesystem::path unfinished = path;
        unfinished += ".part";
        std::ofstream(unfinished) << text;
        std::filesystem::rename(unfinished, path);
    }
}
