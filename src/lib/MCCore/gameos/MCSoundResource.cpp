#include "stdafx.h"
#include "gameos/MCSoundResource.h"
#include "gameos/MCSoundChannel.h"
#include "lib/MCDiskFile.h"
#include "lib/MCFatal.h"
#include "lib/MCFile.h"
#include "platform/MCFileSystem.h"
#include "platform/MCFlac.h"
#include "sound/MCHdAudio.h"

namespace
{
    /// <summary>"RIFF".</summary>
    constexpr uint32_t RIFF_ID = 0x46464952;
    /// <summary>"WAVE".</summary>
    constexpr uint32_t WAVE_ID = 0x45564157;
    /// <summary>"fmt ".</summary>
    constexpr uint32_t FORMAT_ID = 0x20746d66;
    /// <summary>"data".</summary>
    constexpr uint32_t DATA_ID = 0x61746164;

    /// <summary>A stream's file's kind, and its FLAC's in its place (MCSoundResource::FlacInPlaceOf).</summary>
    constexpr std::string_view WaveKind = ".wav";
    constexpr std::string_view FlacKind = ".flac";

    constexpr uint64_t MsPerSecond = 1000;

    /// <summary>The little-endian 32-bit value at <paramref name="offset"/> of <paramref name="image"/>.</summary>
    /// <summary>The 32-bit value at <paramref name="offset"/> of <paramref name="image"/> (0 past its end).</summary>
    uint32_t ReadU32(std::span<const uint8_t> image, size_t offset)
    {
        uint32_t value = 0;

        if (offset <= image.size() && image.size() - offset >= sizeof(value))
        {
            std::memcpy(&value, image.data() + offset, sizeof(value));
        }

        return value;
    }

    /// <summary>The wave format of a decoded HD replacement (PCM).</summary>
    tWAVEFORMATEX WaveFormatOf(const MCSoundFormat& format)
    {
        return {1,
                format.Channels,
                format.Rate,
                format.BytesPerSecond(),
                static_cast<uint16_t>(format.BlockAlign()),
                format.Bits,
                0};
    }
}

MCSoundResource::MCSoundResource(std::span<const uint8_t> image, std::optional<uint64_t> hdId)
    : Type(MCSoundResourceType::Memory)
{
    ReadWaveInfo(image);

    // An HD replacement plays from the pack's decoded copy: the original's image isn't kept.
    if (!TryHdSample(image, hdId))
    {
        _Image.assign(image.begin(), image.end());
    }
}

MCSoundResource::MCSoundResource(MCSoundResourceType type, std::string_view fileName) : Type(type), _FileName(fileName)
{
    if (type == MCSoundResourceType::File)
    {
        LoadFile();
    }
    else if (type == MCSoundResourceType::Stream)
    {
        const std::expected<uint64_t, MCOpenError> frames = OpenStream();

        if (!frames)
        {
            Fatal(frames.error().Code, frames.error().Message);
        }

        // Port-only: a track's own FLAC is music a fan campaign changed, which HD's never stands in for.
        if (_Flac == nullptr)
        {
            TryHdStream(*frames);
        }
    }
}

MCSoundResource::MCSoundResource(Ahead, std::string_view fileName)
    : Type(MCSoundResourceType::Stream), _FileName(fileName)
{
}

std::shared_ptr<MCSoundResource> MCSoundResource::OpenAhead(std::string_view fileName,
                                                            const std::optional<std::filesystem::path>& hdMusic)
{
    auto resource = std::make_shared<MCSoundResource>(Ahead{}, fileName);
    const std::expected<uint64_t, MCOpenError> frames = resource->OpenStream();

    if (!frames)
    {
        SDL_Log("Music: %s isn't opened ahead (%s); its play opens it", resource->_FileName.c_str(),
                frames.error().Message.c_str());
        return nullptr;
    }

    // As TryHdStream takes the HD music, its end checked here, off the game's thread, rather than through MCHdAudio's
    // record of the ends it checked ahead (the game's thread's).
    if (hdMusic.has_value() && resource->_Flac == nullptr)
    {
        if (std::unique_ptr<MCFlac> flac = MCFlac::Open(*hdMusic);
            flac != nullptr && MCHdAudio::MatchesLength(*flac, *frames, resource->Format.nSamplesPerSec) &&
            flac->CheckEnd())
        {
            resource->UseHdStream(std::move(flac));
        }
    }

    resource->Prime(MCSoundChannel::PrimeBytes(resource->Format));
    return resource;
}

MCSoundResource::~MCSoundResource()
{
    if (_Stream != nullptr)
    {
        _Stream->Close();
    }
}

void MCSoundResource::LoadFile()
{
    // Read whole: one call of exactly its bytes.
    std::optional<MCDiskFile> file =
        MCDiskFile::Open(MCFileSystem::Resolve(_FileName), MCDiskFileMode::Read, MCDiskFileReads::Direct);

    // The original tested CreateFile's result against null, not INVALID_HANDLE_VALUE, so the Fatal never fired.
    if (!file.has_value())
    {
        Fatal(-1, "Cannot load sound resource!");
        return;
    }

    _Image.resize(file->Length());
    file->ReadAt(0, _Image);
    ReadWaveInfo(_Image);

    if (TryHdSample(_Image))
    {
        _Image = {};
    }
}

bool MCSoundResource::TryHdSample(std::span<const uint8_t> image, std::optional<uint64_t> id)
{
    std::shared_ptr<const MCHdAudio::Decoded> decoded = MCHdAudio::Sample(image, id);

    if (decoded == nullptr)
    {
        return false;
    }

    Format = WaveFormatOf(decoded->Format);
    WaveSize = static_cast<uint32_t>(decoded->Pcm.size());
    _WaveOffset = 0;
    _Hd = std::move(decoded);
    return true;
}

void MCSoundResource::TryHdStream(uint64_t sourceFrames)
{
    const auto path = MCHdAudio::Music(_FileName);

    if (!path.has_value())
    {
        return;
    }

    auto flac = MCFlac::Open(*path);

    // A file cut short falls back before playback starts; the check decodes only the last frame, once a file (ahead,
    // as the sound system prepares), so a track change doesn't hold the frame up. A bad frame further in plays as
    // silence.
    if (!flac || !MCHdAudio::MatchesLength(*flac, sourceFrames, Format.nSamplesPerSec) ||
        !MCHdAudio::MusicEndPlays(*path, *flac))
    {
        return;
    }

    UseHdStream(std::move(flac));
}

void MCSoundResource::UseHdStream(std::unique_ptr<MCFlac> flac)
{
    Format = WaveFormatOf(flac->Format());
    // DurationMs stays the original's: the game uses it for music scheduling and fades.
    _Flac = std::move(flac);

    if (_Stream != nullptr)
    {
        _Stream->Close();
        _Stream.reset();
    }
}

std::optional<std::filesystem::path> MCSoundResource::FlacInPlaceOf(std::string_view fileName)
{
    const size_t dot = fileName.find_last_of('.');

    if (dot == std::string_view::npos || fileName.size() - dot != WaveKind.size() ||
        !std::ranges::equal(fileName.substr(dot), WaveKind,
                            [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == b; }))
    {
        return std::nullopt;
    }

    std::filesystem::path flac = MCFileSystem::Resolve(std::string(fileName.substr(0, dot)) + std::string(FlacKind));
    std::error_code error;
    return std::filesystem::is_regular_file(flac, error) ? std::optional(std::move(flac)) : std::nullopt;
}

bool MCSoundResource::MusicExists(std::string_view fileName)
{
    return FlacInPlaceOf(fileName).has_value() || FileExists(fileName);
}

std::optional<uint64_t> MCSoundResource::OpenFlacInPlace(const std::filesystem::path& path)
{
    std::unique_ptr<MCFlac> flac = MCFlac::Open(path);

    if (flac == nullptr || flac->Frames() == 0 || flac->Format().Rate == 0 || !flac->CheckEnd())
    {
        SDL_Log("Music: %s won't play (cut short, or not FLAC); its WAV plays where there is one",
                MCFileSystem::ToUtf8(path).c_str());
        return std::nullopt;
    }

    const uint64_t frames = flac->Frames();
    Format = WaveFormatOf(flac->Format());
    DurationMs = static_cast<uint32_t>(frames * MsPerSecond / flac->Format().Rate);
    _Flac = std::move(flac);
    return frames;
}

void MCSoundResource::ReadWaveInfo(std::span<const uint8_t> image)
{
    const uint32_t riffSize = ReadU32(image, 4);

    if (ReadU32(image, 0) != RIFF_ID || ReadU32(image, 8) != WAVE_ID)
    {
        Fatal(-1, "Unknown Sound File Format!");
    }

    // Issue #25: the chunks are walked only within the file (a RIFF size under 4 wrapped the original's end around),
    // and a data chunk is cut to the bytes the file holds.
    size_t chunk = 0xc;
    const size_t end = std::min(image.size(), 0xc + static_cast<size_t>(std::max<uint32_t>(riffSize, 4)) - 4);

    while (chunk + 8 <= end)
    {
        const uint32_t chunkId = ReadU32(image, chunk);
        const uint32_t chunkSize = ReadU32(image, chunk + 4);
        const size_t chunkData = chunk + 8;

        if (chunkId == FORMAT_ID)
        {
            if (chunkSize < 0xe)
            {
                Fatal(-1, "Cannot find FMT section!");
            }

            // The fields the game reads (a PCM chunk has no cbSize: it stays 0).
            Format = {};
            const size_t copied = std::min<size_t>({chunkSize, sizeof(Format), image.size() - chunkData});
            std::memcpy(&Format, image.subspan(chunkData, copied).data(), copied);
        }
        else if (chunkId == DATA_ID)
        {
            _WaveOffset = chunkData;
            WaveSize = static_cast<uint32_t>(std::min<size_t>(chunkSize, image.size() - chunkData));
        }

        chunk = chunkData + ((chunkSize + 1) & ~1u);
    }
}

uint32_t MCSoundResource::Read(std::span<uint8_t> buffer, bool loop, int32_t depth)
{
    const std::unique_lock stream = LockStream();
    const auto whole = static_cast<uint32_t>(buffer.size());
    // Port-only: a stream opened ahead reads its prime from memory (OpenAhead), then its file or HD music.
    const auto primed = static_cast<uint32_t>(ReadPrimed(buffer));
    const std::span<uint8_t> rest = buffer.subspan(primed);

    if (rest.empty())
    {
        return whole;
    }

    if (_Flac != nullptr)
    {
        ReadFlac(rest, loop);
        return whole;
    }

    const auto bytes = static_cast<uint32_t>(rest.size());

    if (depth > 3)
    {
        Fatal(static_cast<int32_t>(bytes), " Recursed more than 3 times into SoundResource::Read");
    }

    uint32_t bytesRead = 0;

    if (_Stream != nullptr)
    {
        bytesRead = static_cast<uint32_t>(_Stream->Read(rest));
    }

    if (bytesRead == bytes)
    {
        return whole;
    }

    if (loop)
    {
        Rewind();
        return Read(rest.subspan(bytesRead), true, depth + 1) + bytesRead + primed;
    }

    std::ranges::fill(rest.subspan(bytesRead), Format.wBitsPerSample == 8 ? uint8_t{0x80} : uint8_t{0});
    return whole;
}

void MCSoundResource::ReadFlac(std::span<uint8_t> buffer, bool loop)
{
    // The ring is sized and filled in whole frames; a partial frame at the end (none is expected) stays silent.
    const size_t whole = buffer.size() - buffer.size() % Format.nBlockAlign;
    size_t done = 0;
    bool rewound = false;

    while (done < whole)
    {
        const size_t read = _Flac->Read(buffer.subspan(done, whole - done));
        done += read;

        if (done == whole)
        {
            break;
        }

        // The end (or a bad frame): a looping stream starts again, unless it just did and read nothing.
        if (!loop || (read == 0 && rewound) || !_Flac->Seek(0))
        {
            break;
        }

        rewound = true;
    }

    std::ranges::fill(buffer.subspan(done), uint8_t{0});
}

void MCSoundResource::Rewind()
{
    const std::unique_lock stream = LockStream();

    // Port-only: a stream opened ahead starts again from its prime, in memory: its file or HD music is put past the
    // prime when a read goes on past it (ReadPrimed), so a play's rewind and prime on the game's thread read nothing.
    if (!_Primed.empty())
    {
        _PrimedAt = 0;
        _ReadsPrimed = true;
        return;
    }

    if (_Flac != nullptr)
    {
        _Flac->Seek(0);
        return;
    }

    if (_Stream != nullptr)
    {
        _Stream->Seek(_DataStart, SEEK_SET);
    }
}

auto MCSoundResource::OpenStream() -> std::expected<uint64_t, MCOpenError>
{
    // Port-only (Redux HD's fan campaigns): a package's music, as FLAC in place of its WAV.
    if (const std::optional<std::filesystem::path> flac = FlacInPlaceOf(_FileName))
    {
        if (const std::optional<uint64_t> frames = OpenFlacInPlace(*flac))
        {
            return *frames;
        }
    }

    _Stream = std::make_unique<MCFile>();
    MCFile& file = *_Stream;
    const int32_t result = file.Open(_FileName);

    if (result != 0)
    {
        return std::unexpected(MCOpenError{result, std::format("Could not open Music File {}", _FileName)});
    }

    if (static_cast<uint32_t>(file.ReadLong()) != RIFF_ID)
    {
        return std::unexpected(MCOpenError{-1, std::format("Music File {} Not a RIFF file", _FileName)});
    }

    file.ReadLong();

    if (static_cast<uint32_t>(file.ReadLong()) != WAVE_ID)
    {
        return std::unexpected(MCOpenError{-1, std::format("Music File {} Not a WAVE file", _FileName)});
    }

    uint32_t chunkId = static_cast<uint32_t>(file.ReadLong());

    while (chunkId != FORMAT_ID && !file.Eof())
    {
        const int32_t chunkSize = file.ReadLong();
        file.Seek((chunkSize + 1) & ~1, SEEK_CUR);
        chunkId = static_cast<uint32_t>(file.ReadLong());
    }

    if (file.Eof())
    {
        return std::unexpected(MCOpenError{-1, std::format("Music File {} Has No FMT Chunk!", _FileName)});
    }

    int32_t formatEnd = file.ReadLong();
    formatEnd += static_cast<int32_t>(file.GetLogicalPosition());
    uint32_t value = static_cast<uint32_t>(file.ReadLong());
    Format.wFormatTag = static_cast<uint16_t>(value);

    if (static_cast<int16_t>(value) != 1)
    {
        return std::unexpected(MCOpenError{-1, std::format("Music File {} Not Microsoft Format (PCM)", _FileName)});
    }

    Format.nChannels = static_cast<uint16_t>(value >> 16);
    Format.nSamplesPerSec = static_cast<uint32_t>(file.ReadLong());
    Format.nAvgBytesPerSec = static_cast<uint32_t>(file.ReadLong());
    value = static_cast<uint32_t>(file.ReadLong());
    Format.nBlockAlign = static_cast<uint16_t>(value);
    Format.wBitsPerSample = static_cast<uint16_t>(value >> 16);
    Format.cbSize = 0;
    file.Seek(formatEnd, SEEK_SET);
    chunkId = static_cast<uint32_t>(file.ReadLong());

    while (chunkId != DATA_ID && !file.Eof())
    {
        const int32_t chunkSize = file.ReadLong();
        file.Seek((chunkSize + 1) & ~1, SEEK_CUR);
        chunkId = static_cast<uint32_t>(file.ReadLong());
    }

    if (file.Eof())
    {
        return std::unexpected(MCOpenError{-1, std::format("Music File {} Has No DATA Chunk!", _FileName)});
    }

    const uint32_t size = static_cast<uint32_t>(file.ReadLong());
    const int32_t frameBits = static_cast<int32_t>(Format.wBitsPerSample * Format.nChannels);
    const int32_t frameBytes = (frameBits + ((frameBits >> 31) & 7)) >> 3;
    const uint32_t dataSize = size & ~static_cast<uint32_t>(frameBytes - 1);
    _DataStart = static_cast<int32_t>(file.GetLogicalPosition());
    Rewind();
    // A file with no byte rate has no length to tell (issue #25: the original divided by it).
    DurationMs = Format.nAvgBytesPerSec == 0
                     ? 0
                     : static_cast<uint32_t>(static_cast<int64_t>(dataSize) * 1000 / Format.nAvgBytesPerSec);
    return frameBytes <= 0 ? 0 : dataSize / static_cast<uint32_t>(frameBytes);
}

void MCSoundResource::Prime(uint32_t bytes)
{
    const std::unique_lock stream = LockStream();
    _Primed.resize(bytes);
    size_t read = 0;

    if (_Flac != nullptr)
    {
        // In whole sample frames, as ReadFlac reads, and short of the end: the HD music is put past the prime by its
        // frame (MCFlac::Seek), which has to be one it holds.
        const uint64_t frame = std::max<uint16_t>(Format.nBlockAlign, 1);
        const uint64_t most = std::min<uint64_t>(bytes / frame, _Flac->Frames() > 0 ? _Flac->Frames() - 1 : 0);
        read = _Flac->Read(std::span(_Primed).first(static_cast<size_t>(most * frame)));
    }
    else if (_Stream != nullptr)
    {
        read = static_cast<size_t>(std::max(_Stream->Read(_Primed), 0));
    }

    _Primed.resize(read);
    _Primed.shrink_to_fit();
    _PrimedAt = 0;
    _ReadsPrimed = !_Primed.empty();
    _PastPrimed = true;
}

size_t MCSoundResource::ReadPrimed(std::span<uint8_t> buffer)
{
    if (!_ReadsPrimed)
    {
        return 0;
    }

    const size_t copied = std::min(buffer.size(), _Primed.size() - _PrimedAt);
    std::copy_n(_Primed.begin() + static_cast<ptrdiff_t>(_PrimedAt), copied, buffer.begin());
    _PrimedAt += copied;

    // The read goes on from the prime's end: the file or HD music goes there, unless it is there already.
    if (copied < buffer.size())
    {
        if (!_PastPrimed && _Flac != nullptr)
        {
            _Flac->Seek(_Primed.size() / std::max<uint16_t>(Format.nBlockAlign, 1));
        }
        else if (!_PastPrimed && _Stream != nullptr)
        {
            _Stream->Seek(_DataStart + static_cast<int32_t>(_Primed.size()), SEEK_SET);
        }

        _ReadsPrimed = false;
        _PastPrimed = false;
    }

    return copied;
}
