#include "stdafx.h"
#include "lib/MCFile.h"
#include "lib/MCFastFileSet.h"
#include "lib/MCFilesAhead.h"
#include "lib/MCPacketFile.h"
#include "lib/MCReleaseData.h"
#include "main/MCGameContext.h"
#include "platform/MCFileSystem.h"

bool FileExists(std::string_view fileName)
{
    return MCFileSystem::Exists(fileName);
}

std::optional<uint32_t> FileSizeOf(std::string_view fileName)
{
    if (const std::optional<std::vector<uint8_t>> put = MCFileSystem::PutImageAt(fileName); put.has_value())
    {
        return static_cast<uint32_t>(put->size());
    }

    std::error_code error;
    const std::filesystem::path path = MCFileSystem::Resolve(fileName);

    if (std::filesystem::is_regular_file(path, error))
    {
        const std::uintmax_t size = std::filesystem::file_size(path, error);
        return error ? std::nullopt : std::optional(static_cast<uint32_t>(size));
    }

    if (const std::optional<std::span<const uint8_t>> image = MCFileSystem::FindImage(fileName); image.has_value())
    {
        return static_cast<uint32_t>(image->size());
    }

    return MCGameContext::Current().FastFiles().SizeOf(fileName);
}

std::string GamePath(std::string_view directory, std::string_view name, std::string_view extension)
{
    std::string path;
    path.reserve(directory.size() + name.size() + extension.size());
    path += directory;
    path += name;
    path += extension;
    return path;
}

MCFile::MCFile() = default;

MCFile::~MCFile()
{
    Close();
}

bool MCFile::Eof()
{
    return GetLength() <= _LogicalPosition;
}

std::shared_ptr<MCFile::OpenState> MCFile::DiskState() const
{
    if (!_IsChild)
    {
        return _State != nullptr && _State->Disk.has_value() ? _State : nullptr;
    }

    for (std::shared_ptr<OpenState> state = _ParentState.lock(); state != nullptr; state = state->Parent.lock())
    {
        if (state->Disk.has_value())
        {
            return state;
        }
    }

    return nullptr;
}

bool MCFile::Orphaned() const
{
    return _IsChild && DiskState() == nullptr;
}

void MCFile::CloseIfOrphaned()
{
    if (Orphaned())
    {
        Close();
    }
}

int32_t MCFile::Open(std::string_view fileName, MCFileMode mode)
{
    _FileName = fileName;
    _FileMode = mode;
    _WriteFailed = false;

    // Port-only (Redux HD): made in memory, never on the disk, its bytes taken as it closes (CloseToImage).
    if (mode == MCFileMode::CreateInMemory)
    {
        _State.reset();
        _IsChild = false;
        _ParentState.reset();
        _FileImage.clear();
        _InRam = true;
        _Length = 0;
        _LogicalPosition = 0;
        return NO_ERR;
    }

    // Read whole into memory: a file like this takes no children.
    const auto inRam = [this](std::vector<uint8_t>&& image)
    {
        _FileImage = std::move(image);
        _InRam = true;
        _Length = static_cast<uint32_t>(_FileImage.size());
        _LogicalPosition = 0;
        return NO_ERR;
    };

    // Port-only: a file read ahead (lib/MCFilesAhead.h) was looked for already, as below: an archive's entry, or none.
    if (mode == MCFileMode::Read)
    {
        if (std::optional<MCFilesAhead::MCAheadFile> ahead = MCFilesAhead::Take(_FileName); ahead.has_value())
        {
            MCFilesAhead::Looked(_FileName);
            _State.reset();

            if (!ahead->Found)
            {
                _FileName.clear();
                return FILE_NOT_FOUND;
            }

            return inRam(std::move(ahead->Bytes));
        }
    }

    // Port-only: a file the game made for itself (MCFileSystem::PutImage) reads as a FastFile entry does, whatever
    // the folders hold.
    std::optional<std::vector<uint8_t>> put =
        mode == MCFileMode::Read ? MCFileSystem::PutImageAt(_FileName) : std::nullopt;

    // Port-only (Redux HD): in a match, a file the release's own copy holds is read only from it (lib/MCReleaseData.h).
    const MCReleaseData::MCHeld held =
        mode == MCFileMode::Read && !put.has_value() ? MCReleaseData::Find(_FileName) : MCReleaseData::MCHeld{};

    // Port: files opened to write live in the user folder; a file the release's copy holds loose is read from there.
    std::filesystem::path path;

    if (!put.has_value())
    {
        path = held.Loose.has_value()     ? *held.Loose
               : mode == MCFileMode::Read ? MCFileSystem::Resolve(_FileName)
                                          : MCFileSystem::ResolveWrite(_FileName);
    }

    std::optional<MCDiskFile> disk =
        put.has_value() || held.InArchive
            ? std::nullopt
            : MCDiskFile::Open(path, mode == MCFileMode::Create ? MCDiskFileMode::Create : MCDiskFileMode::Read,
                               MCDiskFileReads::Buffered);
    _State.reset();

    if (!disk.has_value())
    {
        if (mode == MCFileMode::Create)
        {
            return FILE_NOT_FOUND;
        }

        if (held)
        {
            if (auto entry = held.InArchive ? MCReleaseData::ReadArchived(_FileName) : std::nullopt; entry.has_value())
            {
                return inRam(std::move(*entry));
            }

            _FileName.clear();
            return FILE_NOT_FOUND;
        }

        // Port: a file the context's source holds in memory (a test's) reads as a FastFile entry does.
        if (put.has_value())
        {
            return inRam(std::move(*put));
        }

        if (const auto image = MCFileSystem::FindImage(_FileName); image.has_value())
        {
            return inRam(std::vector<uint8_t>(image->begin(), image->end()));
        }

        // Port-only: a file looked for in the archives, found or not, may be read ahead next time (lib/MCFilesAhead.h).
        if (mode == MCFileMode::Read)
        {
            MCFilesAhead::Looked(_FileName);
        }

        if (auto entry = MCGameContext::Current().FastFiles().Read(_FileName); entry.has_value())
        {
            return inRam(std::move(*entry));
        }

        _FileName.clear();
        return FILE_NOT_FOUND;
    }

    _LogicalPosition = 0;
    _Length = 0;
    _IsChild = false;
    _ParentState.reset();
    _State = std::make_shared<OpenState>(OpenState{.Disk = std::move(disk), .Path = std::move(path)});
    _Length = GetLength();
    _State->Length = _Length;
    _ParentOffset = 0;
    _PhysicalLength = _Length;
    return NO_ERR;
}

int32_t MCFile::Open(MCFile& parent, uint32_t length)
{
    // Port: a packed packet (LZD: the room packets of RizZen's 2019 fan maps, both their facts and their description) is
    // read whole and unpacked, as the original read every child of a packet file; read as a window into the file, its
    // packed bytes showed as the description (the room's and CHOOSE MAP's). A raw packet is still a window.
    const bool packed = parent.GetFileClass() == MCFileClass::Packet &&
                        static_cast<MCPacketFile&>(parent).GetStorageType() == MCPacketStorage::Lzd;
    return OpenChild(parent, length, packed);
}

int32_t MCFile::OpenChild(MCFile& parent, uint32_t length, bool readWhole)
{
    _IsChild = true;
    _WriteFailed = false;
    _ParentState = parent._State;

    if (parent._FileMode != MCFileMode::Read)
    {
        return CANT_WRITE_TO_CHILD;
    }

    _PhysicalLength = length;
    _ParentOffset = parent._LogicalPosition;
    _LogicalPosition = 0;
    _FileName = parent.GetFilename();
    _FileMode = parent._FileMode;

    if (parent._State == nullptr || parent.Orphaned())
    {
        return TOO_MANY_CHILDREN;
    }

    if (readWhole)
    {
        _State.reset();
        _InRam = true;
        _FileImage.assign(length, 0);

        if (parent.GetFileClass() == MCFileClass::Packet)
        {
            auto& packets = static_cast<MCPacketFile&>(parent);

            // Port: a packet that can't be read or unpacked (ReadPacket's 0) is refused, never left as zeros.
            if (length > 0 && packets.ReadPacket(packets.GetCurrentPacket(), std::span(_FileImage)) <= 0)
            {
                SDL_Log("MCFile: %s packet %d couldn't be read or unpacked (%u bytes)", _FileName.c_str(),
                        packets.GetCurrentPacket(), length);
                _FileImage.clear();
                return READ_ERR;
            }

            return NO_ERR;
        }

        parent.ReadRawAt(_ParentOffset, _FileImage);
        return NO_ERR;
    }

    _State = std::make_shared<OpenState>(OpenState{.Parent = parent._State});
    return NO_ERR;
}

int32_t MCFile::Create(std::string_view fileName)
{
    return Open(fileName, MCFileMode::Create);
}

void MCFile::Close()
{
    _FileName.clear();
    _Length = 0;
    // The children lose this state, so they read as closed from now on.
    _State.reset();
    _IsChild = false;
    _ParentState.reset();
    _InRam = false;
    _FileImage = {};
}

std::vector<uint8_t> MCFile::CloseToImage()
{
    std::vector<uint8_t> image;

    if (_InRam && _FileMode == MCFileMode::CreateInMemory)
    {
        image = std::move(_FileImage);
    }

    MCFile::Close();
    return image;
}

int32_t MCFile::OpenImage(std::string_view fileName, std::vector<uint8_t> image)
{
    Close();
    _FileName = fileName;
    _FileMode = MCFileMode::Read;
    _WriteFailed = false;
    _FileImage = std::move(image);
    _InRam = true;
    _Length = static_cast<uint32_t>(_FileImage.size());
    _LogicalPosition = 0;
    return NO_ERR;
}

int32_t MCFile::Seek(int32_t pos, int32_t from)
{
    CloseIfOrphaned();
    const int32_t length = static_cast<int32_t>(GetLength());
    int32_t newPosition = static_cast<int32_t>(_LogicalPosition);

    switch (from)
    {
        case SEEK_SET:
        {
            if (length < pos)
            {
                return READ_PAST_EOF;
            }

            newPosition = pos;
            break;
        }
        case SEEK_CUR:
        {
            if (GetLength() < _LogicalPosition + static_cast<uint32_t>(pos))
            {
                return READ_PAST_EOF;
            }

            newPosition = static_cast<int32_t>(_LogicalPosition) + pos;
            break;
        }
        case SEEK_END:
        {
            if (length < std::abs(pos) || pos > 0)
            {
                return READ_PAST_EOF;
            }

            newPosition = length + pos;
            break;
        }
    }

    if (newPosition == -1)
    {
        return INVALID_SEEK;
    }

    _LogicalPosition = static_cast<uint32_t>(newPosition);
    return NO_ERR;
}

int32_t MCFile::ReadRawAt(uint32_t pos, std::span<uint8_t> buffer)
{
    if (buffer.empty() || Orphaned())
    {
        return 0;
    }

    if (_InRam)
    {
        // Port fix: never copy past the image (the original trusts the caller).
        const uint32_t size = GetLength();

        if (pos >= size)
        {
            return 0;
        }

        const size_t count = std::min<size_t>(buffer.size(), size - pos);
        std::copy_n(_FileImage.begin() + pos, count, buffer.begin());
        return static_cast<int32_t>(count);
    }

    // A file in memory takes no children, so a child always reads its parents' disk file.
    const std::shared_ptr<OpenState> disk = DiskState();

    if (disk == nullptr)
    {
        return 0;
    }

    return static_cast<int32_t>(disk->Disk->ReadAt(_ParentOffset + pos, buffer));
}

uint8_t MCFile::ReadByte()
{
    CloseIfOrphaned();
    uint8_t value = 0;

    if (IsOpen())
    {
        ReadRawAt(_LogicalPosition, std::span(&value, 1));
        ++_LogicalPosition;
    }

    return value;
}

int16_t MCFile::ReadWord()
{
    CloseIfOrphaned();
    std::array<uint8_t, 2> bytes{};

    if (IsOpen())
    {
        ReadRawAt(_LogicalPosition, bytes);
        _LogicalPosition += 2;
    }

    return std::bit_cast<int16_t>(bytes);
}

int16_t MCFile::ReadShort()
{
    return ReadWord();
}

int32_t MCFile::ReadLong()
{
    CloseIfOrphaned();
    std::array<uint8_t, 4> bytes{};

    if (IsOpen())
    {
        ReadRawAt(_LogicalPosition, bytes);
        _LogicalPosition += 4;
    }

    return std::bit_cast<int32_t>(bytes);
}

float MCFile::ReadFloat()
{
    return std::bit_cast<float>(ReadLong());
}

int32_t MCFile::Read(std::span<uint8_t> buffer)
{
    CloseIfOrphaned();

    if (!IsOpen())
    {
        return 0;
    }

    const int32_t got = ReadRawAt(_LogicalPosition, buffer);
    _LogicalPosition += static_cast<uint32_t>(got);
    return got;
}

std::string MCFile::ReadLine(int32_t maxLength)
{
    CloseIfOrphaned();

    if (!IsOpen() || maxLength <= 0)
    {
        return {};
    }

    // Look at up to maxLength bytes, cut at the first CR, and step over CR LF.
    std::vector<uint8_t> window(static_cast<size_t>(maxLength) + 2, 0);
    const int32_t got = ReadRawAt(_LogicalPosition, std::span(window).first(static_cast<size_t>(maxLength) + 1));
    const int32_t limit = std::min(got, maxLength);
    int32_t length = 0;

    while (length < limit && window[length] != '\r')
    {
        ++length;
    }

    // Port fix: stop at LF too, for data files saved with Unix line endings.
    if (const auto lf = std::find(window.begin(), window.begin() + length, '\n'); lf != window.begin() + length)
    {
        length = static_cast<int32_t>(lf - window.begin());
    }

    // Original behaviour (OB-135): a line cut at maxLength skips the byte after the cut.
    _LogicalPosition += static_cast<uint32_t>(length + 1);

    if (window[length] == '\r' && window[length + 1] == '\n')
    {
        ++_LogicalPosition;
    }

    return std::string(window.begin(), window.begin() + length);
}

int32_t MCFile::ReadLine(std::span<char> buffer, int32_t maxLength)
{
    CloseIfOrphaned();

    if (!IsOpen() || maxLength <= 0)
    {
        return 0;
    }

    SDL_assert(buffer.size() > static_cast<size_t>(maxLength));
    const std::string line = ReadLine(maxLength);
    std::ranges::copy(line, buffer.begin());
    buffer[line.size()] = 0;
    return static_cast<int32_t>(line.size()) + 1;
}

int32_t MCFile::ReadLine(std::span<uint8_t> buffer, int32_t maxLength)
{
    // The same bytes, seen as text.
    return ReadLine(std::span(reinterpret_cast<char*>(buffer.data()), buffer.size()), maxLength);
}

int32_t MCFile::WriteRaw(std::span<const uint8_t> data)
{
    // Port-only (Redux HD): a file made in memory grows as it's written.
    if (_InRam && _FileMode == MCFileMode::CreateInMemory)
    {
        const size_t end = size_t{_LogicalPosition} + data.size();
        _FileImage.resize(std::max(_FileImage.size(), end));
        std::ranges::copy(data, _FileImage.begin() + _LogicalPosition);
        _LogicalPosition = static_cast<uint32_t>(end);
        _Length = static_cast<uint32_t>(_FileImage.size());
        return static_cast<int32_t>(data.size());
    }

    if (_IsChild || !IsOpen() || _State == nullptr || !_State->Disk.has_value())
    {
        _WriteFailed = _WriteFailed || !data.empty();
        return 0;
    }

    const size_t put = _State->Disk->WriteAt(_LogicalPosition, data);
    _LogicalPosition += static_cast<uint32_t>(put);
    _WriteFailed = _WriteFailed || put != data.size();
    return static_cast<int32_t>(put);
}

int32_t MCFile::WriteByte(uint8_t value)
{
    if (_IsChild || !IsOpen())
    {
        return 0;
    }

    return WriteRaw(std::span(&value, 1)) == 1 ? NO_ERR : WRITE_ERR;
}

int32_t MCFile::WriteLong(int32_t value)
{
    if (_IsChild || !IsOpen())
    {
        return 0;
    }

    return WriteRaw(std::bit_cast<std::array<uint8_t, 4>>(value)) == 4 ? NO_ERR : WRITE_ERR;
}

int32_t MCFile::WriteString(std::string_view text)
{
    if (_IsChild || !IsOpen())
    {
        return -1;
    }

    WriteRaw(std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
    return static_cast<int32_t>(text.size());
}

int32_t MCFile::WriteLine(std::string_view text)
{
    const int32_t written = WriteString(text);

    if (written >= 0)
    {
        WriteString("\r\n");
    }

    return written;
}

int32_t MCFile::Write(std::span<const uint8_t> data)
{
    if (_IsChild || !IsOpen())
    {
        return 0;
    }

    return WriteRaw(data);
}

bool MCFile::IsOpen() const
{
    // A child is open while its parents are (its own bytes in memory included).
    return _IsChild ? DiskState() != nullptr : _InRam || DiskState() != nullptr;
}

uint32_t MCFile::GetLength()
{
    CloseIfOrphaned();

    if (_IsChild)
    {
        _Length = _PhysicalLength;
        return _PhysicalLength;
    }

    if (_State != nullptr && _State->Disk.has_value() && (_Length == 0 || _FileMode != MCFileMode::Read))
    {
        _Length = _State->Disk->Length();
    }

    return _Length;
}

void MCFile::Skip(int32_t bytesToSkip)
{
    if (bytesToSkip != 0)
    {
        Seek(static_cast<int32_t>(_LogicalPosition) + bytesToSkip);
    }
}

namespace
{
    /// <summary>
    /// A reader of <paramref name="length"/> bytes from <paramref name="base"/> of the file on disk <paramref name="state"/>
    /// holds, opened again by its path; none unless its length is still what it was at the open (the folders' files may
    /// have changed since).
    /// </summary>
    template <typename State>
    std::optional<std::tuple<MCDiskFile, uint32_t, uint32_t>> ReopenDisk(const State& state, uint32_t base,
                                                                         uint32_t length)
    {
        if (state.Path.empty())
        {
            return std::nullopt;
        }

        std::optional<MCDiskFile> disk = MCDiskFile::Open(state.Path, MCDiskFileMode::Read, MCDiskFileReads::Direct);

        if (!disk.has_value() || disk->Length() != state.Length)
        {
            return std::nullopt;
        }

        return std::tuple(std::move(*disk), base, length);
    }
}

std::optional<MCFileReader> MCFile::OpenReader() const
{
    if (_FileMode != MCFileMode::Read || !IsOpen())
    {
        return std::nullopt;
    }

    if (_InRam)
    {
        return MCFileReader(std::nullopt, _FileImage, 0, static_cast<uint32_t>(_FileImage.size()));
    }

    const std::shared_ptr<OpenState> state = DiskState();

    if (state == nullptr)
    {
        return std::nullopt;
    }

    auto disk = ReopenDisk(*state, _IsChild ? _ParentOffset : 0, _IsChild ? _PhysicalLength : _Length);

    if (!disk.has_value())
    {
        return std::nullopt;
    }

    auto& [file, base, length] = *disk;
    return MCFileReader(std::move(file), {}, base, length);
}

std::optional<MCFileReader> MCFile::OpenRootReader() const
{
    if (!_IsChild || _InRam || _FileMode != MCFileMode::Read)
    {
        return OpenReader();
    }

    const std::shared_ptr<OpenState> state = DiskState();

    if (state == nullptr)
    {
        return std::nullopt;
    }

    auto disk = ReopenDisk(*state, 0, state->Length);

    if (!disk.has_value())
    {
        return std::nullopt;
    }

    auto& [file, base, length] = *disk;
    return MCFileReader(std::move(file), {}, base, length);
}

MCAddressKey MCFile::RootKey() const
{
    if (_InRam)
    {
        return MCAddressKey::Of(*this);
    }

    const std::shared_ptr<OpenState> state = DiskState();
    return state != nullptr ? MCAddressKey::Of(*state) : MCAddressKey();
}

uint32_t MCFile::RootOffset() const
{
    return _IsChild && !_InRam ? _ParentOffset : 0;
}

MCFileReader::MCFileReader(std::optional<MCDiskFile> disk, std::span<const uint8_t> bytes, uint32_t base,
                           uint32_t length)
    : _Disk(std::move(disk)), _Bytes(bytes), _Base(base), _Length(length)
{
}

size_t MCFileReader::ReadAt(uint32_t offset, std::span<uint8_t> buffer)
{
    if (offset >= _Length)
    {
        return 0;
    }

    const std::span<uint8_t> asked = buffer.first(std::min<size_t>(buffer.size(), _Length - offset));

    if (_Disk.has_value())
    {
        return _Disk->ReadAt(_Base + offset, asked);
    }

    const size_t count = std::min(asked.size(), _Bytes.size() - std::min<size_t>(offset, _Bytes.size()));
    std::copy_n(_Bytes.begin() + offset, count, asked.begin());
    return count;
}
