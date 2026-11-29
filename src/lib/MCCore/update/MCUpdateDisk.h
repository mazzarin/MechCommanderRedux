#pragma once

// Only standard headers and lib/MCSha256.h: MCUpdateDisk.cpp is built without the precompiled header on Windows.
#include "lib/MCSha256.h"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

/// <summary>
/// Port-only: the file operations updates make durable (update/MCContentSwap.h). A system keeps writes in its cache
/// and may lose or reorder those not flushed when the machine stops, so the swap flushes each file it writes and each
/// folder whose entries it changed before relying on them. The game uses the disk (<see cref="MakeDisk"/>); the tests
/// use one in memory that loses the unflushed changes at any step.
/// </summary>
class MCUpdateDisk
{
public:
    struct MCStat
    {
        bool Exists = false;
        bool Folder = false;
        uint64_t Size = 0;
        /// <summary>The time written, in the file system's ticks (MCInstalled::WrittenAt).</summary>
        int64_t Written = 0;
        /// <summary>
        /// Why it can't be told what's there (no access, a failing drive); empty when it can. Only a path the system
        /// says isn't there is missing: a decision to keep or remove a file never takes an error for that.
        /// </summary>
        std::string Error;
    };

    virtual ~MCUpdateDisk() = default;

    virtual MCStat Stat(const std::filesystem::path& path) = 0;

    /// <summary>
    /// Whether what's at <paramref name="path"/> is itself a link, never followed (on Windows any reparse point: a
    /// symbolic link, a junction); false when nothing is there; or why it can't be told.
    /// </summary>
    virtual std::expected<bool, std::string> IsLink(const std::filesystem::path& path) = 0;
    virtual std::expected<MCSha256::MCDigest, std::string> Hash(const std::filesystem::path& path) = 0;
    virtual std::expected<std::string, std::string> ReadText(const std::filesystem::path& path) = 0;

    /// <summary>
    /// The files in <paramref name="folder"/> and its folders, as paths relative to it ('/' apart, UTF-8); none when
    /// it isn't there, or what failed.
    /// </summary>
    virtual std::expected<std::vector<std::string>, std::string> Files(const std::filesystem::path& folder) = 0;

    /// <summary>Makes the folder and those on its way.</summary>
    virtual bool MakeFolders(const std::filesystem::path& path) = 0;

    /// <summary>
    /// Moves a file, replacing what's at <paramref name="to"/>; both on one disk, so it's all or nothing. Only for the
    /// update's own records (<see cref="WriteDurably"/>, the journal's names): an update's files move with
    /// <see cref="Move"/>.
    /// </summary>
    virtual bool Rename(const std::filesystem::path& from, const std::filesystem::path& to) = 0;

    /// <summary>
    /// Moves a file to <paramref name="to"/>, where nothing may be: false when something is (it's never replaced) or
    /// the move fails. Both on one disk, so it's all or nothing. On a volume whose system can't refuse a move where
    /// something is (<see cref="MCMoves"/>), it looks first.
    /// </summary>
    virtual bool Move(const std::filesystem::path& from, const std::filesystem::path& to) = 0;

    /// <summary>Deletes a file, or a folder and all it holds.</summary>
    virtual bool Remove(const std::filesystem::path& path) = 0;

    /// <summary>Deletes a folder when it holds nothing (false otherwise, or when it isn't a folder).</summary>
    virtual bool RemoveIfEmpty(const std::filesystem::path& path) = 0;

    /// <summary>Writes a file anew and flushes its bytes (its entry in its folder isn't flushed).</summary>
    virtual bool WriteFlushed(const std::filesystem::path& path, std::string_view bytes) = 0;

    /// <summary>Flushes a file's bytes, written another way (the staged files).</summary>
    virtual bool FlushFile(const std::filesystem::path& path) = 0;

    /// <summary>Flushes a folder's entries: what was moved, made or deleted in it.</summary>
    virtual bool FlushFolder(const std::filesystem::path& path) = 0;

    /// <summary>The bytes free to this program on the disk holding <paramref name="path"/>, or what failed.</summary>
    virtual std::expected<uint64_t, std::string> FreeBytes(const std::filesystem::path& path) = 0;
};

/// <summary>
/// How the disk moves an update's files where nothing may be (MCUpdateDisk::Move): as the system does in one step (on
/// the Mac renamex_np's RENAME_EXCL; Windows' MoveFileExW without replacing), falling back on a volume without it to
/// looking at the place first, then the rename; or always looking first (the tests', for that fallback).
/// </summary>
enum class MCMoves : uint8_t
{
    InOneStep,
    LookingFirst,
};

/// <summary>The disk.</summary>
std::unique_ptr<MCUpdateDisk> MakeDisk(MCMoves moves = MCMoves::InOneStep);

/// <summary>
/// A file made anew for writing (staging's outputs: an entry unpacked, a file patched): whatever is at its path (a file
/// cut short, a link) is deleted first, a folder refused, then it's created only where nothing is, never through a link
/// (O_EXCL and O_NOFOLLOW; Windows' CREATE_NEW on the reparse point itself), and read and written at any position.
/// </summary>
class MCNewFile
{
public:
    /// <summary>
    /// Who may read it: anyone (the game's files), or its owner alone from the moment it's made (a sign-in's tokens;
    /// on Windows the folder's own permissions decide either way).
    /// </summary>
    enum class MCReaders
    {
        Anyone,
        Owner,
    };

    /// <returns>The file, open to read and write, or why it can't be made.</returns>
    static std::expected<MCNewFile, std::string> Create(const std::filesystem::path& path,
                                                        MCReaders readers = MCReaders::Anyone);

    MCNewFile(MCNewFile&& other) noexcept;
    MCNewFile& operator=(MCNewFile&&) = delete;
    MCNewFile(const MCNewFile&) = delete;
    MCNewFile& operator=(const MCNewFile&) = delete;
    ~MCNewFile();

    /// <summary>Writes <paramref name="bytes"/> at <paramref name="at"/>; false when they can't all be (logged).</summary>
    bool WriteAt(uint64_t at, std::span<const char> bytes);

    /// <summary>Reads as many bytes as <paramref name="bytes"/> holds from <paramref name="at"/>; false when they can't all be.</summary>
    bool ReadAt(uint64_t at, std::span<char> bytes);

    /// <summary>Closes it; false when that fails (logged: what was written may not all be there).</summary>
    bool Close();

private:
    MCNewFile(std::filesystem::path path, intptr_t handle) : _Path(std::move(path)), _Handle(handle) {}

    std::filesystem::path _Path;
    /// <summary>The descriptor (the Mac's) or HANDLE (Windows'); <see cref="Closed"/> once closed.</summary>
    intptr_t _Handle;
    static constexpr intptr_t Closed = -1;
};

/// <summary>
/// Keeps an update's writes and moves inside the game folder: just before each, every part of the path below the folder
/// is looked at, and a link (a junction on Windows) anywhere refuses it, so a folder swapped for a link since the plan
/// (by a program granted only the game folder, say) never takes the game's writes elsewhere. Every part is looked at
/// each time, none remembered: a folder swapped during a long download is caught at the next write. From any thread.
/// </summary>
class MCNoLinks
{
public:
    MCNoLinks(MCUpdateDisk& disk, std::filesystem::path gameFolder) : _Disk(disk), _Game(std::move(gameFolder)) {}

    /// <returns>Nothing, or why <paramref name="path"/> can't be used (a link on its way, naming it; outside the folder).</returns>
    std::expected<void, std::string> Check(const std::filesystem::path& path);

private:
    MCUpdateDisk& _Disk;
    std::filesystem::path _Game;
};

/// <summary>Whether something is at <paramref name="path"/>, or why it can't be told (MCUpdateDisk::MCStat::Error).</summary>
std::expected<bool, std::string> IsThere(MCUpdateDisk& disk, const std::filesystem::path& path);

/// <summary>
/// Writes <paramref name="path"/> durably, inside <paramref name="within"/> (the game folder; the user folder for
/// update.json): its folders made, with no part of its way below <paramref name="within"/> a link (MCNoLinks), looked at
/// before they're made and again after; a temporary file beside it written and flushed, renamed over it, the folder
/// flushed. Whatever happens, the file is then either all the old bytes or all the new.
/// </summary>
bool WriteDurably(MCUpdateDisk& disk, const std::filesystem::path& within, const std::filesystem::path& path,
                  std::string_view bytes);

/// <summary>
/// Puts a file written in full beside its place (<paramref name="written"/>, the game's save or settings written another
/// way) in that place durably: its bytes flushed, renamed over <paramref name="path"/>, the folder flushed. Whatever stops
/// the machine, <paramref name="path"/> is then either all the old bytes or all the new.
/// </summary>
/// <returns>Whether each step worked (<paramref name="written"/> is left where it is when one fails).</returns>
bool PutDurably(MCUpdateDisk& disk, const std::filesystem::path& written, const std::filesystem::path& path);

/// <summary>
/// Port-only (Redux HD): a name beside <paramref name="path"/> for one write of it, its own: the file's name, then this
/// process's id and its count of such names, then .tmp ("prefs.cfg.4123-7.tmp"). Two copies of the game sharing a folder
/// (or two writes of one) writing the same file never write into each other's.
/// </summary>
std::filesystem::path BesideName(const std::filesystem::path& path);

/// <summary>
/// Port-only (Redux HD): writes <paramref name="bytes"/> to <paramref name="path"/> durably (the game's settings and
/// saves): beside it under a name of its own (<see cref="BesideName"/>) written and flushed, renamed over it, its folder
/// flushed. Whatever stops the machine, <paramref name="path"/> is then either all the old bytes or all the new.
/// </summary>
/// <returns>Whether each step worked (when one fails, what was written beside is deleted, and the log says why).</returns>
bool PutBytesDurably(MCUpdateDisk& disk, const std::filesystem::path& path, std::string_view bytes);
