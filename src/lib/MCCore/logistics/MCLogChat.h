#pragma once

/// <summary>
/// The multiplayer chat of the logistics screens: the history, the line being typed and the team/all choice. Each
/// screen that shows the chat has its own window of it (<see cref="MCLogChatWindow"/>); they all show this, so the
/// history and a half-typed line stay the same from one screen to the next.
/// </summary>
/// <remarks>
/// Original source: <c>logistics\logscrn.cpp</c> (<c>LogChatWindow</c>) and <c>logistics\logsession.cpp</c>
/// (<c>lChatInput</c>). The original's chat was one window that the logistics screens moved from screen to screen; its
/// state is this model, owned by the logistics screen (<c>MCLogistics::Chat</c>).
/// </remarks>
enum class MCChatKind : uint8_t;

class MCLogChat
{
public:
    /// <summary>
    /// A line of the history. Port-only (Redux HD): what its sender's game marked it (network/MCMultiPlayerMessages.h's
    /// MCChatKind); none for a line from an earlier build or 1998's, or one the game added itself.
    /// </summary>
    struct HistoryLine
    {
        std::string Text;
        std::optional<MCChatKind> Kind;
        /// <summary>
        /// Port-only (Redux HD): a player's line's sayer as the session names them (UTF-8: any letter the name boxes
        /// take), kept apart from <see cref="Text"/>'s 1998 bytes, where the name is only as the chat's bytes can hold
        /// it; an MCO room's line's sayer (<see cref="AddMcoLine"/>); none for a line added whole (<see cref="AddLine"/>),
        /// whose name is in its bytes.
        /// </summary>
        std::optional<std::string> Sender;
        /// <summary>
        /// Port-only (hotfix 0.8.1): a line said in MechCommander Online's room, "name: text" in <see cref="Text"/>
        /// with no colour codes, its sayer in <see cref="Sender"/> (<see cref="AddMcoLine"/>).
        /// </summary>
        bool FromMco = false;
    };

    /// <summary>The most characters a chat line takes (a game rule: the chat message's size).</summary>
    static constexpr int32_t MaxLength = 0xff;

    /// <summary>
    /// Port-only (hotfix 0.8.1): the most lines the history keeps, the oldest dropped past it: an evening's talk. 1998's
    /// kept what its pane's picture held; the remade chat scrolls back through these. Measured: each line kept is laid
    /// out again with every new one (RmlUi lays out the whole screen), a frame's 11 to 13 ms with a new line at 250
    /// lines on an M4 Pro, 16 at 500, 21 at 1000; a chat shown afresh lays out all of them (25 ms at 250, 174 at 1000).
    /// </summary>
    static constexpr size_t MostLines = 250;

    /// <summary>
    /// A chat message from the network: the team flag at +8 of <paramref name="message"/>, the text at +9. Port-only
    /// (Redux HD): its kind, when its sender's game said it after the text's NUL (MCChatKindOf).
    /// </summary>
    void HandleNetworkMessage(uint32_t fromPlayerId, std::span<const uint8_t> message);

    /// <summary>
    /// Adds "<c>name: text</c>" to the history in the sender's colour and <paramref name="textColor"/> (-1 = 6),
    /// scrolling the old lines up; the line marked <paramref name="kind"/> (none: unmarked).
    /// </summary>
    void ProcessChatString(uint32_t fromPlayerId, std::string_view text, int32_t textColor,
                           std::optional<MCChatKind> kind = std::nullopt);

    /// <summary>
    /// Port: adds <paramref name="line"/> (text with <c>SMUTI</c> codes) to the bottom of the history, after the older
    /// lines (the second half of <see cref="ProcessChatString"/>), marked <paramref name="kind"/>.
    /// </summary>
    void AddLine(std::string_view line, std::optional<MCChatKind> kind = std::nullopt);

    /// <summary>
    /// Port-only (hotfix 0.8.1): adds a line of MechCommander Online's room (the chat's bytes, as its waiting players'
    /// lines come: "name: text"; network/MCMcoSeats.h), its sayer kept apart so the remade chat shows the name as a
    /// player's; a line with no name before its ": " (MCO's own: who joined, who left) is the game's, as AddLine's.
    /// </summary>
    void AddMcoLine(std::string_view line);

    /// <summary>Clears the history, and empties the line being typed as shown (<see cref="HideText"/>).</summary>
    void Clear();

    /// <summary>What the input line shows: <see cref="Text"/> up to its first NUL.</summary>
    std::string_view ShownText() const { return std::string_view(Text.c_str()); }

    /// <summary>
    /// Empties the input line as the chat window's reset does: the text shown ends at once, but what was typed stays
    /// behind it (OB-164).
    /// </summary>
    void HideText() { Text[0] = 0; }

    /// <summary>
    /// Port: the history, oldest first (the original kept it as the pixels of the pane's picture), at most
    /// <see cref="MostLines"/>.
    /// </summary>
    std::vector<HistoryLine> Lines;
    /// <summary>Port: the lines added since the chat was made (the session screen's MATCH OPTIONS tab watches it).</summary>
    size_t LinesAdded = 0;
    /// <summary>
    /// Port-only (the WIP 15 review): the times the chat was cleared (<see cref="Clear"/>: its room left), which the
    /// remade screens' chat boxes empty with, as its input line does (MCChatView::NewRoom).
    /// </summary>
    size_t Clears = 0;
    /// <summary>
    /// The characters typed (<see cref="TextLength"/> of them), NUL-filled to <see cref="MaxLength"/> + 1. What is
    /// shown and sent ends at the first NUL (see <see cref="HideText"/>).
    /// </summary>
    std::string Text = std::string(MaxLength + 1, '\0');
    /// <summary>The number of characters typed.</summary>
    int32_t TextLength = 0;
    /// <summary>The caret's x in the input line.</summary>
    int32_t CursorX = 0;
    /// <summary>The caret's y in the input line.</summary>
    int32_t CursorY = 0;
    /// <summary>The caret's blink phase.</summary>
    bool CursorOn = false;
    /// <summary>The team button is down: a line goes to the team only.</summary>
    bool TeamOnly = false;

private:
    /// <summary><paramref name="line"/> at the bottom of the history, the oldest past <see cref="MostLines"/> dropped.</summary>
    void Append(HistoryLine line);
};
