#pragma once

#include "platform/MCWin32Defs.h"
#include "sound/MCHdAudio.h"

class MCFile;
class MCFlac;

/// <summary>Where a sound resource's samples come from.</summary>
enum class MCSoundResourceType : int32_t
{
    /// <summary>A wave file, read whole into memory.</summary>
    File = 0,
    /// <summary>A wave file image the caller has in memory (the resource keeps a copy).</summary>
    Memory = 1,
    /// <summary>A wave file streamed from disk as it plays (music).</summary>
    Stream = 2,
};

/// <summary>
/// A wave: a file loaded whole, a caller's memory image, or a file streamed from disk. Knows its format, where its
/// samples are, and for a stream how to read and rewind them. The <see cref="MCSoundRenderer"/> owns every resource.
/// </summary>
/// <remarks>Original source: <c>game os\sound renderer\sound resource.cpp</c>.</remarks>
class MCSoundResource
{
    /// <summary>Only <see cref="OpenAhead"/> makes a stream resource that it opens itself.</summary>
    struct Ahead
    {
        explicit Ahead() = default;
    };

public:
    /// <summary>
    /// A memory resource of the caller's RIFF WAVE image, copied (the original referred to the caller's memory, which
    /// had to outlive it; a resource is only read when it is played, right after it is made), or its HD replacement.
    /// Fatal when it isn't one.
    /// </summary>
    /// <param name="hdId">The image's <see cref="MCHdAudio::SampleId"/> when its caller keeps it (none: it is worked
    /// out here).</param>
    explicit MCSoundResource(std::span<const uint8_t> image, std::optional<uint64_t> hdId = std::nullopt);
    /// <summary>A file resource (read whole) or a stream resource (opened for reading as it plays). Fatal on a file
    /// that can't be opened or isn't a PCM wave.</summary>
    MCSoundResource(MCSoundResourceType type, std::string_view fileName);
    /// <summary>A stream resource with nothing open yet (<see cref="OpenAhead"/>'s).</summary>
    MCSoundResource(Ahead, std::string_view fileName);
    /// <summary>
    /// Port-only (the workspace's SPEC-first-use.md: music): the stream <paramref name="fileName"/> opened ahead of its
    /// play, off the game's thread: its header read, the HD audio pack's music <paramref name="hdMusic"/>
    /// (MCHdAudio::Music's, looked for on the game's thread) opened and checked in place of its samples when it fits,
    /// and its first samples (MCSoundChannel::PrimeBytes) read into memory, so its play's prime reads nothing. None,
    /// with the reason logged, for a file whose play would stop the game: the play opens it then, and stops there.
    /// </summary>
    static std::shared_ptr<MCSoundResource> OpenAhead(std::string_view fileName,
                                                      const std::optional<std::filesystem::path>& hdMusic);
    /// <summary>
    /// Port-only (Redux HD's fan campaigns, SPEC-campaigns.md): the loose FLAC a stream <paramref name="fileName"/> (a
    /// <c>.wav</c>) plays from in its place, where the game's files have one of its name (<c>.flac</c>): a fan
    /// campaign's package carries its music so. It plays first, as the package lies over the install, and HD's music
    /// never stands in for it (music a campaign changed). None: the WAV.
    /// </summary>
    static std::optional<std::filesystem::path> FlacInPlaceOf(std::string_view fileName);
    /// <summary>
    /// Whether the stream <paramref name="fileName"/> can play: its WAV or its FLAC (<see cref="FlacInPlaceOf"/>) is
    /// there.
    /// </summary>
    static bool MusicExists(std::string_view fileName);
    /// <summary>Closes the stream.</summary>
    ~MCSoundResource();

    MCSoundResource(const MCSoundResource&) = delete;
    MCSoundResource& operator=(const MCSoundResource&) = delete;

    /// <summary>
    /// Reads up to <paramref name="bytes"/> of stream; at the end, a looping stream rewinds and reads on, otherwise
    /// the rest is filled with silence.
    /// </summary>
    /// <param name="depth">How deep the looping read has recursed; Fatal above 3.</param>
    /// <returns>The buffer's size.</returns>
    uint32_t Read(std::span<uint8_t> buffer, bool loop, int32_t depth = 1);
    /// <summary>Seeks the stream back to its data.</summary>
    void Rewind();
    /// <summary>
    /// Holds the stream's reads and rewinds (<see cref="Read"/> and <see cref="Rewind"/> take it too): the game's thread
    /// primes a stream while the timer thread may be filling it.
    /// </summary>
    [[nodiscard]] std::unique_lock<std::recursive_mutex> LockStream() const { return std::unique_lock(_StreamLock); }

    /// <summary>Where the samples come from.</summary>
    MCSoundResourceType Type = MCSoundResourceType::File;
    /// <summary>The data chunk in the image, or the HD replacement's decoded samples (empty for a stream).</summary>
    std::span<const uint8_t> WaveData() const
    {
        const std::span<const uint8_t> image = _Hd != nullptr ? std::span(_Hd->Pcm) : std::span(_Image);
        return image.subspan(std::min(_WaveOffset, image.size()))
            .first(std::min<size_t>(WaveSize, image.size() - std::min(_WaveOffset, image.size())));
    }

    /// <summary>
    /// The HD replacement's decoded samples, shared (null without one): a buffer plays them where they are, as the
    /// pack's audio keeps them (<see cref="MCHdAudio::Sample"/>).
    /// </summary>
    std::shared_ptr<const std::vector<uint8_t>> SharedWaveData() const
    {
        return _Hd != nullptr ? std::shared_ptr<const std::vector<uint8_t>>(_Hd, &_Hd->Pcm) : nullptr;
    }

    /// <summary>The data chunk's size.</summary>
    uint32_t WaveSize = 0;
    /// <summary>The format: read from the image's "fmt " chunk, or from a stream's file.</summary>
    tWAVEFORMATEX Format{};
    /// <summary>A stream's length in ms.</summary>
    uint32_t DurationMs = 0;

    /// <summary>Port-only: the bytes of a stream opened ahead that its reads take from memory (OpenAhead's).</summary>
    size_t PrimedBytes() const { return _Primed.size(); }

private:
    /// <summary>Reads the whole file into memory and finds its format and data. Fatal when it can't open it.
    /// </summary>
    void LoadFile();
    /// <summary>Walks <paramref name="image"/>'s RIFF WAVE chunks for "fmt " and "data". Fatal when it isn't one.
    /// </summary>
    void ReadWaveInfo(std::span<const uint8_t> image);
    /// <summary>Why a stream can't be played: the code and message the game stops with.</summary>
    struct MCOpenError
    {
        int32_t Code = -1;
        std::string Message;
    };

    /// <summary>
    /// Opens the file as a stream: checks RIFF/WAVE and PCM, reads the format, finds the data chunk, and works out
    /// the duration. Port-only: its FLAC in its place when there's one that plays (<see cref="FlacInPlaceOf"/>).
    /// </summary>
    /// <returns>Its samples' frames, or why it can't be played (the original stopped the game there).</returns>
    std::expected<uint64_t, MCOpenError> OpenStream();
    /// <summary>
    /// Plays the FLAC at <paramref name="path"/> in place of the stream's WAV (<see cref="FlacInPlaceOf"/>): its
    /// format and length. Its frames, or none (logged) when it won't play: cut short, or not FLAC.
    /// </summary>
    std::optional<uint64_t> OpenFlacInPlace(const std::filesystem::path& path);
    /// <summary>
    /// Plays the HD audio pack's replacement for the wave <paramref name="image"/> (of <paramref name="id"/>, when
    /// known), when there is one (<see cref="MCHdAudio::Sample"/>).
    /// </summary>
    /// <returns>Whether there is.</returns>
    bool TryHdSample(std::span<const uint8_t> image, std::optional<uint64_t> id = std::nullopt);
    /// <summary>
    /// The HD audio pack's music for the stream, when it has some as long as the original's
    /// <paramref name="sourceFrames"/> and not cut short; the original's file is closed then.
    /// </summary>
    void TryHdStream(uint64_t sourceFrames);
    /// <summary>Plays <paramref name="flac"/>, the HD music, in place of the stream's file (closed) or FLAC.</summary>
    void UseHdStream(std::unique_ptr<MCFlac> flac);
    /// <summary>Read for the HD music: as the wave's, silence past the end unless it loops.</summary>
    void ReadFlac(std::span<uint8_t> buffer, bool loop);
    /// <summary>Reads the stream's first <paramref name="bytes"/> of samples into memory (OpenAhead's prime).</summary>
    void Prime(uint32_t bytes);
    /// <summary>
    /// Copies what the prime holds from the read's place on into <paramref name="buffer"/>; when the read goes on past
    /// the prime, puts the file or HD music just past it first, if it was read elsewhere since.
    /// </summary>
    /// <returns>How many bytes it copied.</returns>
    size_t ReadPrimed(std::span<uint8_t> buffer);

    /// <summary>The file name, for a file or stream.</summary>
    std::string _FileName;
    /// <summary>A file or memory resource's whole wave image (none kept when it plays an HD replacement).</summary>
    std::vector<uint8_t> _Image;
    /// <summary>The HD replacement played, decoded (the pack's audio keeps it too).</summary>
    std::shared_ptr<const MCHdAudio::Decoded> _Hd;
    /// <summary>Where the data chunk starts in the image.</summary>
    size_t _WaveOffset = 0;
    /// <summary>A stream's open file.</summary>
    std::unique_ptr<MCFile> _Stream;
    /// <summary>A stream's data chunk position in the file.</summary>
    int32_t _DataStart = 0;
    /// <summary>The HD music's decoder, when it plays in place of the stream's file.</summary>
    std::unique_ptr<MCFlac> _Flac;
    /// <summary>
    /// Port-only: a stream opened ahead's first samples (OpenAhead), which its reads take from memory; where the next
    /// read in them starts, and whether the reads are in them (from its opening or a rewind till one goes past them);
    /// and whether the file or HD music is just past them (else the read going past them puts it there).
    /// </summary>
    std::vector<uint8_t> _Primed;
    size_t _PrimedAt = 0;
    bool _ReadsPrimed = false;
    bool _PastPrimed = false;
    /// <summary>Held while the stream is read or rewound (<see cref="LockStream"/>).</summary>
    mutable std::recursive_mutex _StreamLock;
};
