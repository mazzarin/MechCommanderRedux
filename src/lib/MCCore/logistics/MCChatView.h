#pragma once

// Port-only (SPEC-menus.md's stage 4, the room's chat; stage 8's briefing views it too): the chat (logistics/MCLogChat)
// as the remade screens show it, and what they say to it. Each line with its sayer's name in their colour (the chat's
// SMUTI colour codes read), the game's own lines (a join, a leave, the code, and its sentences a player's game sends) grey, a line to a team marked; what's typed
// sent as the 1998 chat box (MCLogChatInput) sent it; whether a line came that the player hasn't seen.

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class MCLogChat;
class MCRmlModel;

/// <summary>The chat's lines in a remade screen's model, and its say.</summary>
class MCChatView
{
public:
    /// <summary>A line as a remade screen binds it.</summary>
    struct MCLine
    {
        /// <summary>The game's own line, no player's.</summary>
        bool Game = false;
        std::string Name;
        /// <summary>The name's colour class (the look's, <see cref="ColourOf"/>); grey for the game's lines.</summary>
        std::string Colour;
        std::string Text;
        /// <summary>Said to the sayer's team.</summary>
        bool Team = false;

        bool operator==(const MCLine&) const = default;
    };

    /// <summary>The lines put in <paramref name="model"/> as the list <paramref name="name"/> (game, name, colour, text, team).</summary>
    void Bind(MCRmlModel& model, std::string name);

    /// <summary>
    /// Port-only (hotfix 0.8.1): the chat's last <paramref name="count"/> lines put in <paramref name="model"/> as the
    /// list <paramref name="name"/> too (BRIEFING's strip, under its two lines), so a strip never makes the whole history.
    /// </summary>
    void BindLast(MCRmlModel& model, std::string name, size_t count);

    /// <summary>The chat's lines read again when it has new ones, <paramref name="model"/> told when they changed.</summary>
    void Show(MCRmlModel& model);

    /// <summary>The lines read afresh at the next <see cref="Show"/> (the screen shown again).</summary>
    void Forget();

    /// <summary>
    /// Port-only (the WIP 15 review): whether the chat was cleared since this view last asked (its room left:
    /// MCLogistics::ClearChat), or is another chat; true at the first ask. A screen's box for the chat's lines empties
    /// then, not each time the screen shows, as the 1998 chat's typed line went with the chat (MCLogChat::Clear).
    /// </summary>
    bool NewRoom();

    const std::vector<MCLine>& Lines() const { return _Lines; }

    /// <summary>The chat's lines as a remade screen shows them, oldest first.</summary>
    static std::vector<MCLine> Read(const MCLogChat& chat);

    /// <summary>A player's name's colour class (the look's), by the player's number as the chat's colours go; grey for none.</summary>
    static std::string ColourOf(int32_t playerNumber);

    /// <summary>
    /// What's typed (<paramref name="text"/>, UTF-8) said to all or to the player's team, as the 1998 chat box said it:
    /// sent to the room, and put in the chat. Nothing without a game, or when nothing typed is the box's.
    /// </summary>
    static void Say(std::string_view text, bool toTeam);

    /// <summary>
    /// What's typed (UTF-8) as the 1998 chat box sends it: its characters (printable ASCII, and 0xbf-0xfd: the code
    /// points they are) one byte each, '%' (the chat formatter's code) and anything else left out, at most the chat's
    /// MaxLength, a full line cut at its last whole word. Port-only (Redux HD): each emoji as short text (":)",
    /// "(thumbs up)"; "(emoji)" for another), its skin tone, joined parts or flag's two letters no extra mark, apart
    /// from the words beside it and whole or not at all.
    /// </summary>
    static std::string AsChatBytes(std::string_view typed);
    /// <summary>
    /// A player's name in the chat's 1998 bytes for the game's notices: as AsChatBytes, and a '%' kept as the chat
    /// formatter's "%%" (the WIP 16 review: Ace% showed as Ace), not taken for a code.
    /// </summary>
    static std::string AsNameBytes(std::string_view name);

    /// <summary>A line's bytes as the chat holds them, in UTF-8 for the remade screens (0xbf-0xfd the code points).</summary>
    static std::string AsUtf8(std::string_view bytes);

    /// <summary>
    /// Whether a match's chat has a line the player hasn't seen: one came while the chat wasn't open, and it hasn't been
    /// opened since (1998's CHAT button blinked on the briefing, PURCHASING and the 'MECH BAY while it had).
    /// </summary>
    static bool Unread();

    /// <summary>
    /// The unseen mark set (a line came with the chat closed) or cleared (the chat opened; logistics started, or left
    /// for the main menu).
    /// </summary>
    static void SetUnread(bool unread);

private:
    /// <summary><paramref name="typed"/> in the chat's 1998 bytes; a <paramref name="name"/>'s '%' kept as "%%".</summary>
    static std::string ChatBytesOf(std::string_view typed, bool name);
    std::string _Name;
    std::vector<MCLine> _Lines;
    /// <summary>Port-only (hotfix 0.8.1): the last lines' list (<see cref="BindLast"/>): its name, its lines, how many.</summary>
    std::string _LastName;
    std::vector<MCLine> _Last;
    size_t _LastCount = 0;
    /// <summary>The chat's count of lines added when last read.</summary>
    size_t _Seen = 0;
    /// <summary>The chat <see cref="NewRoom"/> last asked of (none before the first ask), and its clears then.</summary>
    std::weak_ptr<const MCLogChat> _RoomOf;
    size_t _RoomClears = 0;
};
