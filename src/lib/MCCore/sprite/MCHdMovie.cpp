#include "stdafx.h"
#include "sprite/MCHdMovie.h"
#include "lib/MCDiskFile.h"
#include "lib/MCFirstUse.h"
#include "main/MCTelemetry.h"
#include "platform/MCFrameLog.h"
#include "platform/MCMemoryLedger.h"
#include "platform/MCRenderer.h"
#include "platform/MCSmacker.h"
#include "platform/MCUtf8Path.h"

#include <atomic>
#include <condition_variable>
#include <dav1d/dav1d.h>

namespace
{
    /// <summary>
    /// An IVF file: a header (its signature, version, header size, codec, width, height, rate, scale, frame count),
    /// then each frame's size and timestamp before its bytes, all little-endian.
    /// </summary>
    constexpr size_t IvfHeaderBytes = 32;
    constexpr size_t IvfFrameHeaderBytes = 12;
    constexpr std::string_view IvfSignature = "DKIF";
    constexpr std::string_view Av1Codec = "AV01";
    constexpr size_t IvfCodecAt = 8;
    constexpr size_t IvfHeaderSizeAt = 6;
    constexpr size_t IvfWidthAt = 12;
    constexpr size_t IvfHeightAt = 14;
    constexpr size_t IvfFramesAt = 24;
    /// <summary>
    /// The largest frame read, in bytes and in pixels a side: far over any movie's, but a broken file can't have the
    /// game allocate gigabytes.
    /// </summary>
    constexpr uint32_t MaxFrameBytes = 64 * 1024 * 1024;
    constexpr int32_t MaxSide = 8192;
    /// <summary>
    /// dav1d's threads, and the frames they decode at once (which the frames ahead allow: none is wanted the moment
    /// it is sent). With the pack's movies made for it (tools/seedvr2/pack_movies.py: fast decoding, 4 tile columns),
    /// the opening (2560x1392) takes 1.7 ms a frame on average on an M4 Pro with the arm64 assembly and 4.2 with the C
    /// code alone (as on Windows), against 6.2 and 18.8 two threads took a frame at a time, before; 32 with the C code
    /// alone on its efficiency cores (about three times slower). Its slowest frames still take several times as long.
    /// </summary>
    constexpr int DecoderThreads = 4;
    constexpr int FramesInFlight = 4;
    /// <summary>
    /// Port-only: a held movie's first frame is decoded on the holding thread alone, a frame at a time (nothing waits
    /// on it but the load's end; dav1d's frames are the same whatever its threads).
    /// </summary>
    constexpr int HoldThreads = 1;
    constexpr int HoldFramesInFlight = 1;
    constexpr double BytesPerMb = 1024.0 * 1024.0;
    /// <summary>
    /// The frames decoded ahead of the one shown, which take up the slow frames' time: 0.8 seconds of a movie, 64 MB of
    /// the opening's planes. Played in real time with the C code alone on the M4 Pro's efficiency cores (about three
    /// times slower), the opening never waits for a frame; decoded as it was shown, two threads a frame at a time, one
    /// frame in nine held the game past the 67 ms a frame shows, on the performance cores.
    /// </summary>
    constexpr size_t FramesAhead = 12;
    constexpr size_t RgbaBytes = 4;

    /// <summary>
    /// A factor of SDL's YUV conversion as its table writes it (yuv_rgb_internal.h's V: 6-bit fixed point, rounded up
    /// from a half; a negative one is a positive one's negation).
    /// </summary>
    constexpr int32_t Fixed(double value)
    {
        constexpr double FixedOne = 64.0;
        constexpr double Half = 0.5;
        return static_cast<int16_t>(value * FixedOne + Half);
    }

    /// <summary>SDL's table's rows (its YCbCrType), and a limited range's black, where its Y starts.</summary>
    enum class YuvRow : uint8_t
    {
        Bt601Full,
        Bt601Limited,
        Bt709Full,
        Bt709Limited,
        Bt2020Full,
        Rows
    };

    constexpr int32_t Black = 16;

    /// <summary>SDL's table (YUV2RGB): ITU-T T.871 for full-range BT.601, then the ITU-R ones.</summary>
    constexpr std::array<MCYuvFactors, static_cast<size_t>(YuvRow::Rows)> SdlYuvTable = {{
        {0, Fixed(1.0), Fixed(1.402), -Fixed(0.3441), -Fixed(0.7141), Fixed(1.772)},
        {Black, Fixed(1.1644), Fixed(1.596), -Fixed(0.3918), -Fixed(0.813), Fixed(2.0172)},
        {0, Fixed(1.0), Fixed(1.581), -Fixed(0.1881), -Fixed(0.47), Fixed(1.8629)},
        {Black, Fixed(1.1644), Fixed(1.7927), -Fixed(0.2132), -Fixed(0.5329), Fixed(2.1124)},
        {0, Fixed(1.0), Fixed(1.4760), -Fixed(0.1647), -Fixed(0.5719), Fixed(1.8832)},
    }};

    /// <summary>SDL's factors for <paramref name="row"/>.</summary>
    constexpr MCYuvFactors RowOf(YuvRow row)
    {
        return SdlYuvTable[static_cast<size_t>(row)];
    }

    uint16_t Le16(std::span<const uint8_t> bytes, size_t at)
    {
        return static_cast<uint16_t>(bytes[at] | bytes[at + 1] << 8);
    }

    uint32_t Le32(std::span<const uint8_t> bytes, size_t at)
    {
        return static_cast<uint32_t>(Le16(bytes, at)) | static_cast<uint32_t>(Le16(bytes, at + 2)) << 16;
    }

    bool HasText(std::span<const uint8_t> bytes, size_t at, std::string_view text)
    {
        return std::ranges::equal(bytes.subspan(at, text.size()), text,
                                  [](uint8_t byte, char letter) { return byte == static_cast<uint8_t>(letter); });
    }

    /// <summary>What an IVF file's header says: where its frames start, their size and how many there are.</summary>
    struct MCIvfHeader
    {
        uint16_t Bytes = 0;
        int32_t Width = 0;
        int32_t Height = 0;
        uint32_t Frames = 0;
    };

    /// <summary>
    /// The header at the start of <paramref name="bytes"/> (the movie <paramref name="name"/>), checked: an IVF file of
    /// AV1 frames of a size that can be shown; else why not.
    /// </summary>
    std::expected<MCIvfHeader, std::string> ParseHeader(std::span<const uint8_t> bytes, std::string_view name)
    {
        if (bytes.size() < IvfHeaderBytes || !HasText(bytes, 0, IvfSignature))
        {
            return std::unexpected(std::format("{} isn't an IVF file", name));
        }

        if (!HasText(bytes, IvfCodecAt, Av1Codec))
        {
            return std::unexpected(std::format("{} doesn't hold AV1", name));
        }

        const MCIvfHeader header{.Bytes = Le16(bytes, IvfHeaderSizeAt),
                                 .Width = Le16(bytes, IvfWidthAt),
                                 .Height = Le16(bytes, IvfHeightAt),
                                 .Frames = Le32(bytes, IvfFramesAt)};

        if (header.Bytes < IvfHeaderBytes || header.Width == 0 || header.Height == 0 || header.Width > MaxSide ||
            header.Height > MaxSide)
        {
            return std::unexpected(std::format("{}'s header is broken ({} bytes, {}x{})", name, header.Bytes,
                                               header.Width, header.Height));
        }

        return header;
    }

    void Log(void*, const char* format, va_list arguments)
    {
        SDL_LogMessageV(SDL_LOG_CATEGORY_APPLICATION, SDL_LOG_PRIORITY_WARN, format, arguments);
    }

    /// <summary>How the frame's YUV maps to RGB, as its sequence header says (BT.709 when it doesn't).</summary>
    SDL_Colorspace ColorspaceOf(const Dav1dSequenceHeader& header)
    {
        const bool full = header.color_range != 0;

        switch (header.mtrx)
        {
            case DAV1D_MC_BT470BG:
            case DAV1D_MC_BT601:
                return full ? SDL_COLORSPACE_BT601_FULL : SDL_COLORSPACE_BT601_LIMITED;
            case DAV1D_MC_BT2020_NCL:
                return full ? SDL_COLORSPACE_BT2020_FULL : SDL_COLORSPACE_BT2020_LIMITED;
            default:
                return full ? SDL_COLORSPACE_BT709_FULL : SDL_COLORSPACE_BT709_LIMITED;
        }
    }

    /// <summary>A decoded picture, given back to dav1d when done with.</summary>
    struct Picture
    {
        Dav1dPicture Value{};

        Picture() = default;
        Picture(const Picture&) = delete;
        Picture& operator=(const Picture&) = delete;
        ~Picture() { dav1d_picture_unref(&Value); }
    };

    /// <summary>A frame decoded ahead: its three planes, one after another (MCHdArt::ColorFormat::Yuv420).</summary>
    struct Decoded
    {
        std::vector<uint8_t> Planes;
        /// <summary>How its YUV maps to RGB.</summary>
        SDL_Colorspace Colorspace = SDL_COLORSPACE_UNKNOWN;
    };
}

/// <summary>
/// Port-only (the workspace's SPEC-first-use.md: pilot videos): a movie read ahead of its play (MCHdMovie::HoldAhead):
/// its file whole and its first frame decoded, filled by the holding thread, then only read.
/// </summary>
struct MCHdMovieHold
{
    /// <summary>The file, and its name as the log and the errors give it.</summary>
    std::filesystem::path Path;
    std::string Name;
    /// <summary>Set by the holding thread once it has filled the rest (released to the threads that see it set).</summary>
    std::atomic<bool> Done = false;
    /// <summary>Why it couldn't be held; else the rest is filled.</summary>
    std::optional<std::string> Error;
    /// <summary>The file's bytes, whole, and what its header says.</summary>
    std::vector<uint8_t> Bytes;
    MCIvfHeader Header;
    /// <summary>The first frame, as the decoder makes it.</summary>
    Decoded First;
    /// <summary>Its bytes in the memory ledger, among the HD pack's held streams.</summary>
    MCMemoryLedger::MCShare Ledger{MCMemoryLedger::MCHolder::HdHold};
};

namespace
{
    /// <summary>
    /// Port-only: the thread that holds movies ahead (MCHdMovie::HoldAhead), its jobs, and what it held since the last
    /// MCHdMovie::FinishHolding.
    /// </summary>
    struct MCHolding
    {
        /// <summary>Guards what follows, which the game's thread and the holding thread share.</summary>
        std::mutex Lock;
        /// <summary>Told of every job handed over and every job done.</summary>
        std::condition_variable_any Changed;
        std::deque<std::shared_ptr<MCHdMovieHold>> Jobs;
        /// <summary>Set while the thread fills a hold.</summary>
        bool Working = false;
        /// <summary>The movies held, and their bytes, since the last MCHdMovie::FinishHolding (its frame log note).</summary>
        size_t Held = 0;
        size_t Bytes = 0;
        /// <summary>The holding thread, started with the first job; last, so it stops before the rest goes.</summary>
        std::jthread Thread;
    };

    MCHolding& Holding()
    {
        static MCHolding holding;
        return holding;
    }
}

struct MCHdMovie::Impl
{
    /// <summary>The file, read a frame at a time through its growing buffer (a movie opened from the disk).</summary>
    std::optional<MCDiskFile> File;
    /// <summary>
    /// Port-only: or the file's bytes held in memory (a held movie's, <see cref="MCHdMovie::HoldAhead"/>), and where
    /// the next read starts in them.
    /// </summary>
    std::shared_ptr<const MCHdMovieHold> Held;
    size_t HeldAt = 0;
    /// <summary>
    /// Port-only: the pictures the decoder gives back first that <see cref="Ready"/> has already (a held movie's first
    /// frame), dropped. The worker's alone once it starts.
    /// </summary>
    uint32_t Skip = 0;
    std::string Name;
    /// <summary>The movie's number, which its frames carry (MCHdArt::Frame::Movie).</summary>
    uint64_t Id = MCHdArt::NewFrameId();
    Dav1dContext* Decoder = nullptr;
    /// <summary>The frame read last, until dav1d has taken all of it.</summary>
    Dav1dData Pending{};
    bool FileDone = false;
    /// <summary>Why the file can't be read on, given once the frames dav1d still decodes are out.</summary>
    std::optional<std::string> ReadError;

    /// <summary>Guards what follows, which <see cref="Worker"/> fills and the frames shown take.</summary>
    std::mutex Lock;
    /// <summary>Told when a frame is decoded or taken, and when the decoding ends.</summary>
    std::condition_variable_any Changed;
    /// <summary>The frames decoded and not yet taken, in order: at most <see cref="FramesAhead"/>.</summary>
    std::deque<Decoded> Ready;
    /// <summary>Why the decoding stopped, after <see cref="Ready"/>'s frames, if not at the file's end.</summary>
    std::optional<std::string> Error;
    /// <summary>Set when every frame has been decoded (or <see cref="Error"/>).</summary>
    bool Ended = false;
    /// <summary>The frames <see cref="MCHdMovie::Next"/> has taken (it waits for the first however long).</summary>
    uint32_t Taken = 0;
    /// <summary>Decodes the frames ahead, from <see cref="MCHdMovie::Open"/> until the movie is closed.</summary>
    std::jthread Worker;

    ~Impl()
    {
        // The worker uses the decoder until it stops, a frame's decoding at most.
        Worker.request_stop();

        if (Worker.joinable())
        {
            Worker.join();
        }

        dav1d_data_unref(&Pending);
        dav1d_close(&Decoder);
    }

    /// <summary>
    /// Reads the file's next bytes into <paramref name="into"/>: from the disk, or (Port-only) from the bytes held.
    /// </summary>
    /// <returns>How many it read: fewer at the file's end.</returns>
    size_t ReadBytes(std::span<uint8_t> into)
    {
        if (File.has_value())
        {
            return File->Read(into);
        }

        const std::span<const uint8_t> left = std::span(Held->Bytes).subspan(std::min(HeldAt, Held->Bytes.size()));
        const size_t count = std::min(into.size(), left.size());
        std::copy_n(left.begin(), count, into.begin());
        HeldAt += count;
        return count;
    }

    /// <summary>
    /// Starts dav1d with <paramref name="threads"/> threads decoding up to <paramref name="framesInFlight"/> frames at
    /// once.
    /// </summary>
    std::expected<void, std::string> StartDecoder(int threads, int framesInFlight)
    {
        Dav1dSettings settings;
        dav1d_default_settings(&settings);
        settings.n_threads = threads;
        settings.max_frame_delay = framesInFlight;
        settings.frame_size_limit = static_cast<unsigned>(MaxSide) * MaxSide;
        settings.logger = {nullptr, Log};

        if (const int opened = dav1d_open(&Decoder, &settings); opened < 0)
        {
            return std::unexpected(std::format("{}: dav1d didn't start (error {})", Name, opened));
        }

        return {};
    }

    /// <summary>Reads the file's next frame into <see cref="Pending"/>.</summary>
    /// <returns>False at the file's end.</returns>
    std::expected<bool, std::string> ReadFrame()
    {
        std::array<uint8_t, IvfFrameHeaderBytes> header;
        const size_t got = ReadBytes(header);

        if (got == 0)
        {
            return false;
        }

        if (got != header.size())
        {
            return std::unexpected(std::format("{} is cut short in a frame's header", Name));
        }

        const uint32_t size = Le32(header, 0);

        if (size == 0 || size > MaxFrameBytes)
        {
            return std::unexpected(std::format("{} has a frame of {} bytes", Name, size));
        }

        uint8_t* const data = dav1d_data_create(&Pending, size);

        if (data == nullptr)
        {
            return std::unexpected(std::format("{}: no memory for a frame of {} bytes", Name, size));
        }

        if (ReadBytes(std::span(data, size)) != size)
        {
            dav1d_data_unref(&Pending);
            return std::unexpected(std::format("{} is cut short in a frame", Name));
        }

        return true;
    }

    /// <summary>The picture dav1d gives back next, into <paramref name="picture"/>.</summary>
    /// <returns>Whether it gave one: false once it has none left.</returns>
    std::expected<bool, std::string> GetPicture(Dav1dPicture& picture) const
    {
        const int got = dav1d_get_picture(Decoder, &picture);

        if (got != 0 && got != DAV1D_ERR(EAGAIN))
        {
            return std::unexpected(std::format("{}: dav1d couldn't decode a frame (error {})", Name, got));
        }

        return got == 0;
    }

    /// <summary>Decodes the next picture into <paramref name="picture"/>.</summary>
    /// <returns>False when there are no more.</returns>
    std::expected<bool, std::string> NextPicture(Dav1dPicture& picture)
    {
        // Each frame is sent before a picture is asked for, as dav1d's own player does: asked twice with nothing sent
        // between, dav1d gives back the frames it decodes at once, one by one until it has none, and only then takes
        // more.
        while (!FileDone || Pending.sz > 0)
        {
            if (Pending.sz == 0)
            {
                const std::expected<bool, std::string> read = ReadFrame();

                if (!read || !*read)
                {
                    ReadError = read ? std::nullopt : std::optional(read.error());
                    FileDone = true;
                    break;
                }
            }

            if (const int sent = dav1d_send_data(Decoder, &Pending); sent < 0 && sent != DAV1D_ERR(EAGAIN))
            {
                return std::unexpected(std::format("{}: dav1d refused a frame (error {})", Name, sent));
            }

            const std::expected<bool, std::string> got = GetPicture(picture);

            if (!got || *got)
            {
                return got;
            }
        }

        // The file's end, or a frame that can't be read: asked with nothing sent, dav1d gives back the frames it still
        // decodes, one by one; asked then, it has none left.
        const std::expected<bool, std::string> got = GetPicture(picture);

        if (!got || *got || !ReadError.has_value())
        {
            return got;
        }

        return std::unexpected(*ReadError);
    }

    /// <summary>Checks <paramref name="picture"/> is a frame this can show: the header's size, 8-bit 4:2:0.</summary>
    std::expected<void, std::string> Check(const Dav1dPicture& picture, int32_t width, int32_t height) const
    {
        if (picture.p.w != width || picture.p.h != height)
        {
            return std::unexpected(
                std::format("{} has a {}x{} frame in a {}x{} movie", Name, picture.p.w, picture.p.h, width, height));
        }

        if (picture.p.layout != DAV1D_PIXEL_LAYOUT_I420 || picture.p.bpc != 8 || picture.seq_hdr == nullptr)
        {
            return std::unexpected(std::format("{}'s frames aren't 8-bit 4:2:0", Name));
        }

        return {};
    }

    /// <summary>
    /// Decodes the next frame, <paramref name="width"/> x <paramref name="height"/>, into <paramref name="decoded"/>.
    /// </summary>
    /// <returns>False when there are no more.</returns>
    std::expected<bool, std::string> DecodeNext(Decoded& decoded, int32_t width, int32_t height)
    {
        Picture picture;
        const std::expected<bool, std::string> got = NextPicture(picture.Value);

        if (!got || !*got)
        {
            return got;
        }

        if (const std::expected<void, std::string> fits = Check(picture.Value, width, height); !fits)
        {
            return std::unexpected(fits.error());
        }

        // The frame keeps the three planes one after another (IYUV); dav1d keeps them apart, each with its own stride.
        const auto lumaWidth = static_cast<size_t>(width);
        const auto lumaHeight = static_cast<size_t>(height);
        const size_t chromaWidth = (lumaWidth + 1) / 2;
        const size_t chromaHeight = (lumaHeight + 1) / 2;
        decoded.Planes.resize(lumaWidth * lumaHeight + 2 * chromaWidth * chromaHeight);
        decoded.Colorspace = ColorspaceOf(*picture.Value.seq_hdr);
        uint8_t* out = decoded.Planes.data();
        const auto copyPlane = [&](int plane, size_t rowBytes, size_t rows)
        {
            const auto* in = static_cast<const uint8_t*>(picture.Value.data[plane]);
            const auto stride = static_cast<size_t>(picture.Value.stride[plane == 0 ? 0 : 1]);

            for (size_t row = 0; row < rows; ++row, out += rowBytes)
            {
                std::memcpy(out, in + row * stride, rowBytes);
            }
        };

        copyPlane(0, lumaWidth, lumaHeight);
        copyPlane(1, chromaWidth, chromaHeight);
        copyPlane(2, chromaWidth, chromaHeight);
        return true;
    }

    /// <summary>
    /// <see cref="Worker"/>'s work: starts dav1d (off the game's thread: it starts threads of its own), then decodes
    /// frame after frame while fewer than <see cref="FramesAhead"/> wait, to the file's end, a frame that fails, or
    /// <paramref name="stop"/>.
    /// </summary>
    void Decode(std::stop_token stop, int32_t width, int32_t height)
    {
        if (const std::expected<void, std::string> started = StartDecoder(DecoderThreads, FramesInFlight); !started)
        {
            {
                const std::lock_guard lock(Lock);
                Error = started.error();
                Ended = true;
            }

            Changed.notify_all();
            return;
        }

        while (true)
        {
            {
                std::unique_lock lock(Lock);

                if (!Changed.wait(lock, stop, [this] { return Ready.size() < FramesAhead; }) || stop.stop_requested())
                {
                    // Stopped (the movie fell behind, or is closing): a frame asked for after finds the end.
                    Ended = true;
                    Changed.notify_all();
                    return;
                }
            }

            Decoded decoded;
            const std::expected<bool, std::string> made = DecodeNext(decoded, width, height);
            const bool more = made.value_or(false);

            // Port-only: a held movie's first frame, which Ready had from the start.
            if (more && Skip > 0)
            {
                --Skip;
                continue;
            }

            {
                const std::lock_guard lock(Lock);

                if (more)
                {
                    Ready.push_back(std::move(decoded));
                }
                else
                {
                    Error = made ? std::nullopt : std::optional(made.error());
                    Ended = true;
                }
            }

            Changed.notify_all();

            if (!more)
            {
                return;
            }
        }
    }

    /// <summary>
    /// The next frame decoded, waiting for it while the worker is behind: up to <paramref name="within"/>, when given.
    /// </summary>
    /// <returns>None at the movie's end.</returns>
    std::expected<std::optional<Decoded>, std::string> Take(std::optional<std::chrono::milliseconds> within)
    {
        std::unique_lock lock(Lock);
        const auto due = [this] { return !Ready.empty() || Ended; };

        if (!within.has_value())
        {
            Changed.wait(lock, due);
        }
        else if (!Changed.wait_for(lock, *within, due))
        {
            return std::unexpected(
                std::format("{} fell behind: a frame wasn't decoded in {} ms", Name, within->count()));
        }

        if (Ready.empty())
        {
            if (Error.has_value())
            {
                return std::unexpected(*Error);
            }

            return std::nullopt;
        }

        Decoded next = std::move(Ready.front());
        Ready.pop_front();
        lock.unlock();
        Changed.notify_all();
        return next;
    }
};

MCHdMovie::MCHdMovie(Key) : _Impl(std::make_unique<Impl>())
{
}

MCHdMovie::~MCHdMovie() = default;

namespace
{
    /// <summary>
    /// <paramref name="opened"/>, the HD frames for <paramref name="movie"/>, when they fit it: as many as its, its size
    /// scaled by a whole number; none else, the log saying why (the original plays).
    /// </summary>
    std::unique_ptr<MCHdMovie> Fitted(std::expected<std::unique_ptr<MCHdMovie>, std::string> opened,
                                      const MCSmackTag& movie)
    {
        if (!opened)
        {
            SDL_Log("HD movie: %s; the original plays", opened.error().c_str());
            return nullptr;
        }

        const MCSmackerPlayer& player = *movie.Player;
        const MCHdMovie& hd = **opened;

        if (!hd.ScaleOver(player.Width(), player.Height()).has_value() || hd.Frames() != player.Frames())
        {
            SDL_Log("HD movie: %s's %u frames of %dx%d don't fit the movie's %u of %dx%d; the original plays",
                    movie.FileName.c_str(), hd.Frames(), hd.Width(), hd.Height(), player.Frames(), player.Width(),
                    player.Height());
            return nullptr;
        }

        return std::move(*opened);
    }
}

auto MCHdMovie::Open(const std::filesystem::path& path) -> std::expected<std::unique_ptr<MCHdMovie>, std::string>
{
    // Port-only (lib/MCFirstUse.h): a movie the game's thread opens in play (its file and its header).
    const MCFirstUseScope use(
        MCFirstUseKind::Movie, [&] { return "opened: " + MCFileSystem::ToUtf8(path.filename()); }, 0);
    auto movie = std::make_unique<MCHdMovie>(Key{});
    Impl& impl = *movie->_Impl;
    impl.Name = MCFileSystem::ToUtf8(path.filename());
    impl.File = MCDiskFile::Open(path, MCDiskFileMode::Read, MCDiskFileReads::Buffered);
    std::array<uint8_t, IvfHeaderBytes> bytes;
    const size_t got = impl.File.has_value() ? impl.File->Read(bytes) : 0;
    const std::expected<MCIvfHeader, std::string> header = ParseHeader(std::span(bytes).first(got), impl.Name);

    if (!header)
    {
        return std::unexpected(header.error());
    }

    impl.File->SetPosition(header->Bytes);
    movie->_Width = header->Width;
    movie->_Height = header->Height;
    movie->_Frames = header->Frames;
    movie->StartDecoding();
    return movie;
}

auto MCHdMovie::Open(std::shared_ptr<const MCHdMovieHold> held)
    -> std::expected<std::unique_ptr<MCHdMovie>, std::string>
{
    if (held == nullptr || !held->Done.load(std::memory_order_acquire))
    {
        return std::unexpected(std::format("{} isn't held yet", held != nullptr ? held->Name : "a movie"));
    }

    if (held->Error.has_value())
    {
        return std::unexpected(*held->Error);
    }

    auto movie = std::make_unique<MCHdMovie>(Key{});
    Impl& impl = *movie->_Impl;
    impl.Name = held->Name;
    impl.HeldAt = held->Header.Bytes;
    movie->_Width = held->Header.Width;
    movie->_Height = held->Header.Height;
    movie->_Frames = held->Header.Frames;
    // Its first frame there at once (a copy: the hold keeps its own for the movie's next play); the decoder's first
    // picture, the same, dropped.
    impl.Ready.push_back(held->First);
    impl.Skip = 1;
    impl.Held = std::move(held);
    movie->StartDecoding();
    return movie;
}

void MCHdMovie::StartDecoding()
{
    // From here the worker alone reads the file and uses the decoder.
    Impl& impl = *_Impl;
    impl.Worker = std::jthread([&impl, width = _Width, height = _Height](std::stop_token stop)
                               { impl.Decode(stop, width, height); });
}

auto MCHdMovie::Fill(const std::shared_ptr<MCHdMovieHold>& hold) -> std::expected<void, std::string>
{
    std::optional<MCDiskFile> file = MCDiskFile::Open(hold->Path, MCDiskFileMode::Read, MCDiskFileReads::Direct);

    if (!file.has_value())
    {
        return std::unexpected(std::format("{} can't be opened", hold->Name));
    }

    hold->Bytes.resize(file->Length());

    if (file->Read(hold->Bytes) != hold->Bytes.size())
    {
        return std::unexpected(std::format("{} reads short", hold->Name));
    }

    const std::expected<MCIvfHeader, std::string> header = ParseHeader(hold->Bytes, hold->Name);

    if (!header)
    {
        return std::unexpected(header.error());
    }

    hold->Header = *header;
    // Its first frame, decoded as play's decoder will decode it, from the bytes just read.
    Impl first;
    first.Name = hold->Name;
    first.Held = hold;
    first.HeldAt = header->Bytes;

    if (const std::expected<void, std::string> started = first.StartDecoder(HoldThreads, HoldFramesInFlight); !started)
    {
        return std::unexpected(started.error());
    }

    const std::expected<bool, std::string> decoded = first.DecodeNext(hold->First, header->Width, header->Height);

    if (!decoded)
    {
        return std::unexpected(decoded.error());
    }

    if (!*decoded)
    {
        return std::unexpected(std::format("{} has no frames", hold->Name));
    }

    return {};
}

auto MCHdMovie::HoldAhead(const std::filesystem::path& path) -> std::shared_ptr<const MCHdMovieHold>
{
    auto hold = std::make_shared<MCHdMovieHold>();
    hold->Path = path;
    hold->Name = MCFileSystem::ToUtf8(path.filename());
    MCHolding& holding = Holding();
    const std::scoped_lock lock(holding.Lock);
    holding.Jobs.push_back(hold);

    if (!holding.Thread.joinable())
    {
        holding.Thread = std::jthread(
            [](std::stop_token stop)
            {
                MCHolding& state = Holding();
                std::unique_lock held(state.Lock);

                while (state.Changed.wait(held, stop, [&state] { return !state.Jobs.empty(); }))
                {
                    const std::shared_ptr<MCHdMovieHold> job = std::move(state.Jobs.front());
                    state.Jobs.pop_front();
                    state.Working = true;
                    held.unlock();
                    const std::expected<void, std::string> filled = Fill(job);
                    const size_t bytes = filled ? job->Bytes.size() + job->First.Planes.size() : 0;

                    if (filled)
                    {
                        job->Ledger.SetBytes(bytes);
                    }
                    else
                    {
                        SDL_Log("HD movie: %s isn't held ahead (%s); the original plays", job->Name.c_str(),
                                filled.error().c_str());
                        job->Error = filled.error();
                        job->Bytes = {};
                    }

                    held.lock();
                    state.Held += filled ? 1 : 0;
                    state.Bytes += bytes;
                    job->Done.store(true, std::memory_order_release);
                    state.Working = false;
                    state.Changed.notify_all();
                }
            });
    }

    holding.Changed.notify_all();
    return hold;
}

void MCHdMovie::FinishHolding()
{
    MCHolding& holding = Holding();
    const auto from = std::chrono::steady_clock::now();
    std::unique_lock lock(holding.Lock);
    holding.Changed.wait(lock, [&holding] { return holding.Jobs.empty() && !holding.Working; });

    if (holding.Held > 0)
    {
        MCFrameLog::Note(
            std::format("HD movies held ahead: {} ({:.1f} MB), the load's end waited {:.1f} ms for them", holding.Held,
                        static_cast<double>(holding.Bytes) / BytesPerMb,
                        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count()));
    }

    holding.Held = 0;
    holding.Bytes = 0;
}

auto MCHdMovie::Over(const MCSmackTag& movie, std::shared_ptr<const MCHdMovieHold> held) -> std::unique_ptr<MCHdMovie>
{
    if (!MCRenderer::ShowsHdPictures())
    {
        return nullptr;
    }

    // Port-only: a movie held ahead (a pilot's video) opens from memory once held; any other, or one not held yet
    // (none is in play: held under the loading bar), from the pack.
    if (held == nullptr || !held->Done.load(std::memory_order_acquire))
    {
        return ForPicture(movie);
    }

    return Fitted(Open(std::move(held)), movie);
}

auto MCHdMovie::ForPicture(const MCSmackTag& movie) -> std::unique_ptr<MCHdMovie>
{
    const std::optional<std::filesystem::path> path = MCHdArt::FindMovie(movie.FileName);

    if (!path.has_value())
    {
        return nullptr;
    }

    return Fitted(Open(*path), movie);
}

auto MCHdMovie::ScaleOver(int32_t width, int32_t height) const -> std::optional<int32_t>
{
    if (width <= 0 || height <= 0 || _Width % width != 0 || _Height % height != 0 || _Width / width != _Height / height)
    {
        return std::nullopt;
    }

    return _Width / width;
}

auto MCHdMovie::Next(std::span<const uint8_t> original, int32_t width, int32_t height, int32_t pitch,
                     std::chrono::milliseconds wait)
    -> std::expected<std::shared_ptr<const MCHdArt::Frame>, std::string>
{
    Impl& impl = *_Impl;
    const std::optional<int32_t> scale = ScaleOver(width, height);

    if (!scale)
    {
        return std::unexpected(std::format("{}'s {}x{} frames aren't a {}x{} movie's scaled by a whole number",
                                           impl.Name, _Width, _Height, width, height));
    }

    if (pitch < width || original.size() < static_cast<size_t>(height - 1) * pitch + width)
    {
        return std::unexpected(std::format("{}: the original's {}x{} frame is given in {} bytes", impl.Name, width,
                                           height, original.size()));
    }

    // Port-only (lib/MCFirstUse.h): the first frame, waited for however long, is a first use in play; one there already
    // (a held movie's) is no wait.
    std::optional<MCFirstUseScope> first;

    if (impl.Taken == 0 && !Ahead())
    {
        first.emplace(MCFirstUseKind::Movie, [&] { return "first frame: " + impl.Name; }, 0);
    }

    std::expected<std::optional<Decoded>, std::string> decoded =
        impl.Take(impl.Taken == 0 ? std::nullopt : std::optional(wait));
    first.reset();
    ++impl.Taken;

    if (!decoded)
    {
        // The movie is shown no more: its decoding stops after the frame it is on, rather than decoding frames ahead
        // that nothing takes while the original plays. Port (personal): the reports count it (main/MCTelemetry.h).
        impl.Worker.request_stop();
        MCTelemetry::MovieFellBehind();
    }

    if (!decoded || !decoded->has_value())
    {
        return std::unexpected(decoded ? std::format("{} has no more frames", impl.Name) : decoded.error());
    }

    Decoded& planes = **decoded;

    if (!Factors(planes.Colorspace).has_value())
    {
        return std::unexpected(std::format("{}'s frames are in a colour space that can't be shown (SDL's {:#x})",
                                           impl.Name, static_cast<uint32_t>(planes.Colorspace)));
    }

    // The planes as decoded: the GPU makes the colours (MCVulkanRenderer's movie pictures).
    auto frame = std::make_shared<MCHdArt::Frame>();
    frame->Id = MCHdArt::NewFrameId();
    frame->Width = _Width;
    frame->Height = _Height;
    frame->Scale = *scale;
    frame->Format = MCHdArt::ColorFormat::Yuv420;
    frame->Colors = std::move(planes.Planes);
    frame->Colorspace = planes.Colorspace;
    frame->Movie = impl.Id;

    frame->Indices.resize(static_cast<size_t>(width) * height * MCHdArt::IndexBytes);

    for (int32_t y = 0; y < height; ++y)
    {
        for (int32_t x = 0; x < width; ++x)
        {
            const size_t at = (static_cast<size_t>(y) * width + x) * MCHdArt::IndexBytes;
            frame->Indices[at] = original[static_cast<size_t>(y) * pitch + x];
            frame->Indices[at + 1] = MCHdArt::HasIndex;
        }
    }

    return frame;
}

bool MCHdMovie::Ahead() const
{
    Impl& impl = *_Impl;
    const std::scoped_lock lock(impl.Lock);
    return !impl.Ready.empty() || impl.Ended;
}

auto MCHdMovie::Validate() -> std::expected<uint32_t, std::string>
{
    uint32_t frames = 0;

    while (true)
    {
        const std::expected<std::optional<Decoded>, std::string> decoded = _Impl->Take(std::nullopt);

        if (!decoded)
        {
            return std::unexpected(decoded.error());
        }

        if (!decoded->has_value())
        {
            return frames;
        }

        ++frames;
    }
}

auto MCHdMovie::Factors(SDL_Colorspace colorspace) -> std::optional<MCYuvFactors>
{
    // As SDL picks its table's row (SDL_yuv.c's GetYUVConversionType).
    const bool limited = SDL_ISCOLORSPACE_LIMITED_RANGE(colorspace);

    if (SDL_ISCOLORSPACE_MATRIX_BT601(colorspace))
    {
        return RowOf(limited ? YuvRow::Bt601Limited : YuvRow::Bt601Full);
    }

    if (SDL_ISCOLORSPACE_MATRIX_BT709(colorspace))
    {
        return RowOf(limited ? YuvRow::Bt709Limited : YuvRow::Bt709Full);
    }

    if (SDL_ISCOLORSPACE_MATRIX_BT2020_NCL(colorspace) && SDL_ISCOLORSPACE_FULL_RANGE(colorspace))
    {
        return RowOf(YuvRow::Bt2020Full);
    }

    return std::nullopt;
}

auto MCHdMovie::Rgba(const MCHdArt::Frame& frame) -> std::expected<std::vector<uint8_t>, std::string>
{
    const auto width = static_cast<size_t>(frame.Width);
    const auto height = static_cast<size_t>(frame.Height);
    const size_t planes = width * height + 2 * ((width + 1) / 2) * ((height + 1) / 2);

    if (frame.Format != MCHdArt::ColorFormat::Yuv420 || frame.Colors.size() != planes)
    {
        return std::unexpected(std::format("a {}x{} frame of {} bytes isn't a movie's planes", frame.Width,
                                           frame.Height, frame.Colors.size()));
    }

    std::vector<uint8_t> colors(width * height * RgbaBytes);

    // Opaque, so the colours are premultiplied as they are.
    if (!SDL_ConvertPixelsAndColorspace(frame.Width, frame.Height, SDL_PIXELFORMAT_IYUV, frame.Colorspace, 0,
                                        frame.Colors.data(), frame.Width, SDL_PIXELFORMAT_RGBA32, SDL_COLORSPACE_SRGB,
                                        0, colors.data(), frame.Width * static_cast<int>(RgbaBytes)))
    {
        return std::unexpected(
            std::format("SDL couldn't convert a {}x{} frame ({})", frame.Width, frame.Height, SDL_GetError()));
    }

    return colors;
}
