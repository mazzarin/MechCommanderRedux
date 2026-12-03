#pragma once

class MCSoundResource;

/// <summary>
/// Port-only (the workspace's SPEC-first-use.md: music): the music a mission can play, each track's stream opened ahead
/// on a thread of its own (MCSoundResource::OpenAhead: its file and HD music opened, its first samples read), so its
/// play opens and reads nothing on the game's thread. A track taken is opened again behind it, for its next play.
/// </summary>
namespace MCMusicAhead
{
    /// <summary>
    /// Holds each of <paramref name="names"/> (the game's music files, as MCSoundSystem::PlayDigitalMusic names them)
    /// ahead, and lets go of the tracks held that aren't among them (another mission's). Each one's HD audio pack music
    /// is looked for here, on the calling thread.
    /// </summary>
    void Hold(std::span<const std::string> names);

    /// <summary>
    /// Waits till the thread has opened every track handed to <see cref="Hold"/> (the end of a mission's loading), and
    /// notes them in the frame log.
    /// </summary>
    void FinishHolding();

    /// <summary>
    /// The stream held for <paramref name="name"/>, taken, another then opened ahead in its place; none when there is
    /// none to take: not handed to <see cref="Hold"/>, still being opened, or held for other HD audio settings (let go
    /// of, and held again for these).
    /// </summary>
    std::shared_ptr<MCSoundResource> Take(std::string_view name);

    /// <summary>
    /// Lets go of every track held, once the thread has finished opening the one it is on: before the game's files are
    /// closed (the game's end) and with the sound system.
    /// </summary>
    void LetGo();
}
