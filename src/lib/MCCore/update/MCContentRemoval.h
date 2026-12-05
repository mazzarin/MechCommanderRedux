#pragma once

class MCUpdateDisk;

/// <summary>
/// Port-only: removing the game's content from a game folder (SPEC-install-and-updates.md's Uninstalling), which the
/// Windows uninstaller has the game do (<c>MCRedux --remove-content</c>) before it puts back what the setup replaced
/// and removes the program: the installer never owns content, so the game is its one remover. Under the game's lock,
/// taken exclusive so no copy plays meanwhile, a swap a crash stopped midway, or a repair's giving it up, is finished
/// first (nothing goes while what it set aside isn't back in place or in <c>Redux backup/</c>); then each file the
/// installed record says an update placed goes, when its hash is still the recorded one; then the update folder
/// (<c>Redux update/</c>, the record, the sets chosen and the locks with it); then each folder those files left empty.
/// Files the player added or changed since stay, with their folders, and so do those a copy taken over already had as
/// the release has them (not placed). What updates replaced in that copy is in <c>Redux backup/</c>, which the
/// uninstaller puts back, so the copy is as it was.
/// </summary>
namespace MCContentRemoval
{
    /// <summary>How long removal waits for running copies of the game to quit.</summary>
    constexpr std::chrono::seconds GameWait{15};

    /// <summary>What removal does about other copies of the game running from the folder.</summary>
    enum class MCRunningCopies
    {
        /// <summary>Waited for to quit; still running, nothing is removed.</summary>
        WaitFor,
        /// <summary>
        /// Removed from under them, unless one is swapping or removing (the lock held exclusive): the player's choice
        /// under Wine, where a copy can be left running out of sight in another prefix, and a running program's files
        /// can still be deleted.
        /// </summary>
        RemoveAnyway,
    };

    /// <summary>Why removal didn't finish.</summary>
    struct MCRemovalError
    {
        std::string Reason;
        /// <summary>Another copy of the game held the folder past the wait (MCRunningCopies::WaitFor): nothing went.</summary>
        bool CopyRunning = false;
    };

    /// <summary>What removal did with the recorded files.</summary>
    struct MCRemoved
    {
        /// <summary>The files removed.</summary>
        size_t Removed = 0;
        /// <summary>The recorded files left: those the player changed since, and those found in place in a copy taken over.</summary>
        size_t Kept = 0;
    };

    /// <summary>
    /// Removes the content of <paramref name="gameFolder"/>, waiting up to <paramref name="wait"/> for running copies
    /// of the game to quit, or, with MCRunningCopies::RemoveAnyway, waiting for none. A folder with no update folder has
    /// none to remove.
    /// </summary>
    /// <returns>What it removed and left, or why it couldn't (a copy still running, an update it can't finish, then
    /// nothing gone; a record it can't read; a file it can't look at, read or remove: what it could remove is gone, and
    /// the record stays for another try).</returns>
    std::expected<MCRemoved, MCRemovalError> Remove(MCUpdateDisk& disk, const std::filesystem::path& gameFolder,
                                                    std::chrono::milliseconds wait = GameWait,
                                                    MCRunningCopies copies = MCRunningCopies::WaitFor);
}
