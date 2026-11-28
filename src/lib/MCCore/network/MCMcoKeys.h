#pragma once

// Port-only (Redux HD; SPEC-mco-rooms.md's "The account"): what MechCommander Online's sign-in is kept by between
// starts, and where: a file in the user folder (network/MCMcoRooms.h uses it; the tests keep it in memory).

#include <expected>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

/// <summary>What a sign-in is kept by between starts: its tokens and its player, never its password.</summary>
struct MCMcoKept
{
    std::string ClientId;
    std::string PeerToken;
    /// <summary>The account's session token; none for a guest's profile.</summary>
    std::string AccountToken;
    std::string Username;
    bool operator==(const MCMcoKept&) const = default;
};

/// <summary>Where the sign-in is kept.</summary>
class MCMcoKeys
{
public:
    virtual ~MCMcoKeys() = default;
    /// <summary>The sign-in kept, if one is (and reads as one).</summary>
    virtual std::optional<MCMcoKept> Load() = 0;
    /// <summary>Keeps <paramref name="kept"/> in place of what was; whether it could.</summary>
    virtual bool Save(const MCMcoKept& kept) = 0;
    /// <summary>Forgets the sign-in (SIGN OUT).</summary>
    virtual void Erase() = 0;
};

/// <summary>
/// The sign-in kept in the user folder's <see cref="FileName"/>, which only its owner may read (on the Mac by its
/// permissions; on Windows by the folder's own, in the user's profile). A save is written beside it, flushed and moved
/// over it, so a stop at any moment leaves the old sign-in or the new one, whole. From any thread.
/// </summary>
class MCMcoKeysFile final : public MCMcoKeys
{
public:
    static constexpr std::string_view FileName = "mco-sign-in.json";

    explicit MCMcoKeysFile(const std::filesystem::path& folder) : _File(folder / FileName) {}

    std::optional<MCMcoKept> Load() override;
    bool Save(const MCMcoKept& kept) override;
    void Erase() override;

private:
    std::mutex _Lock;
    std::filesystem::path _File;
};

/// <summary>The user folder's file keeping this computer's device seed for MCO (MCMcoApi::DeviceId's).</summary>
inline constexpr std::string_view MCMcoSeedFile = "mco.cfg";
/// <summary>
/// The user folder's file keeping MCO's switch as last heard (network/MCMcoSwitch.h): its own, never the seed's (an
/// earlier build kept both in mco.cfg, each writing over the other).
/// </summary>
inline constexpr std::string_view MCMcoSwitchFile = "mco-switch.cfg";

/// <summary>
/// This computer's device seed, kept in <paramref name="userFolder"/>'s <see cref="MCMcoSeedFile"/>: read, or made there
/// the first time (or why it can't be written). An earlier build's switch found there in the seed's place is moved to
/// <see cref="MCMcoSwitchFile"/> first, unless that file has one already.
/// </summary>
std::expected<std::string, std::string> MCMcoDeviceSeed(const std::filesystem::path& userFolder);

/// <summary>A sign-in as it's kept: one line of text (JSON), and back.</summary>
std::string MCMcoKeptText(const MCMcoKept& kept);
std::optional<MCMcoKept> MCMcoKeptFrom(std::string_view text);
