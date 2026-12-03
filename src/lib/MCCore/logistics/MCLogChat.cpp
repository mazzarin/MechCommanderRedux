#include "stdafx.h"
#include "logistics/MCLogChat.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCSessionManager.h"
#include "logistics/MCChatView.h"
#include "main/MCLogistics.h"
#include "network/MCMultiPlayer.h"

namespace
{
    /// <summary>The sayer of a line from a player no longer in the session (OB-162).</summary>
    constexpr std::string_view UnknownSender = "?";
    /// <summary>
    /// OB-271 (fixed): the name's colour code of a sayer the room hasn't numbered yet: none of the players'
    /// colours (MCLogistics::PlayerColors), so the remade chat shows the name as no player's (MCChatView::Read).
    /// </summary>
    constexpr int32_t UnnumberedColour = 0;
    /// <summary>Between a name and its text in a line of MCO's room, as MCMcoSeats words it ("Clanner: text").</summary>
    constexpr std::string_view McoNameEnd = ": ";
}

auto MCLogChat::HandleNetworkMessage(uint32_t fromPlayerId, std::span<const uint8_t> message) -> void
{
    // Team messages are in colour 6, messages to all in 4; the text follows the 9-byte header.
    const std::span<const uint8_t> text = message.subspan(9);
    ProcessChatString(fromPlayerId, std::string_view(reinterpret_cast<const char*>(text.data()), text.size()),
                      message[8] != 0 ? 6 : 4, MCChatKindOf(message));
}

auto MCLogChat::ProcessChatString(uint32_t fromPlayerId, std::string_view text, int32_t textColor,
                                  std::optional<MCChatKind> kind) -> void
{
    text = text.substr(0, text.find('\0'));
    auto player = MultiPlayer()->SessionManager->GetPlayer(fromPlayerId);
    // OB-162 (fixed): a sender no longer in the session shows as "?" in player 0's colour (the original read its name
    // and number through null).
    std::string name = fromPlayerId != 0 && player != nullptr ? player->Name : std::string(UnknownSender);

    if (textColor == -1)
    {
        textColor = 6;
    }

    // Port-only (Redux HD): the name boxes take any letter (UTF-8), the chat's text is 1998's bytes: the line's bytes
    // hold the name as those bytes can (each converted once, never the name's UTF-8 read as 1998's bytes), the name
    // itself kept beside them, as the team cards show it.
    // OB-271 (fixed): a sayer the room hasn't numbered yet (-1) has no colour of the players' (the original read before
    // them).
    const int32_t playerNumber = player != nullptr ? player->PlayerNumber : 0;
    const std::array<int32_t, 6>& colours = GlobalLog()->PlayerColors;
    const int32_t nameColour = playerNumber >= 0 && static_cast<size_t>(playerNumber) < colours.size()
                                   ? colours[static_cast<size_t>(playerNumber)]
                                   : UnnumberedColour;
    Append(
        HistoryLine{.Text = std::format("%fc{}{}: %fc{}{}", nameColour, MCChatView::AsChatBytes(name), textColor, text),
                    .Kind = kind,
                    .Sender = std::move(name)});
}

auto MCLogChat::AddLine(std::string_view line, std::optional<MCChatKind> kind) -> void
{
    Append(HistoryLine{.Text = std::string(line), .Kind = kind});
}

auto MCLogChat::AddMcoLine(std::string_view line) -> void
{
    const size_t nameEnd = line.find(McoNameEnd);

    if (nameEnd == 0 || nameEnd == line.npos || nameEnd + McoNameEnd.size() >= line.size())
    {
        AddLine(line);
        return;
    }

    Append(
        HistoryLine{.Text = std::string(line), .Sender = MCChatView::AsUtf8(line.substr(0, nameEnd)), .FromMco = true});
}

auto MCLogChat::Append(HistoryLine line) -> void
{
    // The original moved the history picture up by the text's height, wiped the strip along the bottom and wrote the
    // text there, so it kept what the pane held. Port-only (hotfix 0.8.1): the remade chat scrolls back through the
    // last MostLines.
    Lines.push_back(std::move(line));
    LinesAdded++;

    if (Lines.size() > MostLines)
    {
        Lines.erase(Lines.begin(), Lines.begin() + static_cast<std::ptrdiff_t>(Lines.size() - MostLines));
    }
}

auto MCLogChat::Clear() -> void
{
    Lines.clear();
    HideText();
    Clears++;
}
