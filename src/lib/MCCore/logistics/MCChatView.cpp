#include "stdafx.h"
#include "logistics/MCChatView.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCSessionManager.h"
#include "logistics/MCLogChat.h"
#include "logistics/MCRoomModel.h"
#include "main/MCGameStrings.h"
#include "main/MCLogistics.h"
#include "network/MCMcoSeats.h"
#include "network/MCMultiPlayer.h"
#include "ui/MCRmlDialog.h"
#include "ui/MCRmlModel.h"

namespace
{
    /// <summary>The players' colours by their number (the look's names; the chat's colours, gamesys.fit's order).</summary>
    constexpr std::array<std::string_view, MCRoomModel::MaxPlayers> PlayerColours = {"orange", "red",   "cream",
                                                                                     "cyan",   "green", "white"};
    /// <summary>A line of the chat's that no player said (a join, a leave, the code): grey.</summary>
    constexpr std::string_view GameColour = "grey";
    /// <summary>
    /// Port-only (hotfix 0.8.1): the name of a sayer in MCO's room who isn't in the match's session (a player waiting
    /// there), as INTERNET's MCO room shows its names.
    /// </summary>
    constexpr std::string_view McoColour = "white";
    /// <summary>The chat's colour codes (SMUTI's): "%fc" and a digit.</summary>
    constexpr std::string_view ColourCode = "%fc";
    /// <summary>Between a player's name and their text in a line (MCLogChat::ProcessChatString's).</summary>
    constexpr std::string_view NameEnd = ": ";
    /// <summary>The text colour of a line to the sender's team (MCLogChatInput's).</summary>
    constexpr char TeamTextColour = '4';
    /// <summary>As the 1998 chat box sends it (MCLogChatInput): to all in colour 6, to the team in 4.</summary>
    constexpr int32_t AllColour = 6;
    constexpr int32_t TeamColour = 4;

    /// <summary>The characters the 1998 chat box takes (MCLogChatInput): printable ASCII, and 0xbf-0xfd.</summary>
    constexpr Uint32 FirstPrintable = 0x20;
    constexpr Uint32 LastPrintable = 0x7e;
    constexpr Uint32 FirstAccented = 0xbf;
    constexpr Uint32 LastAccented = 0xfd;
    /// <summary>The chat formatter's code character, which the 1998 box never took.</summary>
    constexpr Uint32 ChatCode = '%';
    constexpr unsigned char FirstNonAscii = 0x80;
    /// <summary>The most bytes one code point takes in UTF-8, with room for SDL_UCS4ToUTF8's.</summary>
    constexpr size_t Utf8Most = 4;
    constexpr char Space = ' ';

    // Port-only (Redux HD): emoji, which the 1998 chat box never had (MCO's players and the Mac's emoji picker send
    // them), said as short text, one swap for each emoji however many code points draw it.

    /// <summary>A common emoji by its code point, and the text it's said as.</summary>
    struct MCEmojiText
    {
        Uint32 Point;
        std::string_view Text;
    };

    constexpr std::string_view SmileText = ":)";
    constexpr std::string_view GrinText = ":D";
    constexpr std::string_view FrownText = ":(";
    constexpr std::string_view LaughingText = "(laughing)";

    /// <summary>The common emoji said as text (by Unicode's names); another is <see cref="OtherEmojiText"/>.</summary>
    constexpr std::array EmojiTexts = {
        MCEmojiText{.Point = 0x1F642, .Text = SmileText},       // slightly smiling face
        MCEmojiText{.Point = 0x1F60A, .Text = SmileText},       // smiling face with smiling eyes
        MCEmojiText{.Point = 0x263A, .Text = SmileText},        // smiling face
        MCEmojiText{.Point = 0x1F600, .Text = GrinText},        // grinning face
        MCEmojiText{.Point = 0x1F601, .Text = GrinText},        // beaming face with smiling eyes
        MCEmojiText{.Point = 0x1F609, .Text = ";)"},            // winking face
        MCEmojiText{.Point = 0x1F61B, .Text = ":P"},            // face with tongue
        MCEmojiText{.Point = 0x1F641, .Text = FrownText},       // slightly frowning face
        MCEmojiText{.Point = 0x1F622, .Text = FrownText},       // crying face
        MCEmojiText{.Point = 0x1F62D, .Text = FrownText},       // loudly crying face
        MCEmojiText{.Point = 0x1F602, .Text = LaughingText},    // face with tears of joy
        MCEmojiText{.Point = 0x1F923, .Text = LaughingText},    // rolling on the floor laughing
        MCEmojiText{.Point = 0x1F44D, .Text = "(thumbs up)"},   // thumbs up
        MCEmojiText{.Point = 0x1F44E, .Text = "(thumbs down)"}, // thumbs down
        MCEmojiText{.Point = 0x2764, .Text = "<3"},             // red heart
    };

    /// <summary>Any other emoji, and one joined of several (a family, a job): a line of them is never blank.</summary>
    constexpr std::string_view OtherEmojiText = "(emoji)";

    /// <summary>Code points from <see cref="First"/> to <see cref="Last"/>, both in.</summary>
    struct MCPointRange
    {
        Uint32 First;
        Uint32 Last;

        constexpr bool Holds(Uint32 point) const { return point >= First && point <= Last; }
    };

    /// <summary>
    /// The code points an emoji starts with, by hand from Unicode's emoji data (Extended_Pictographic, by block; no
    /// library in the tree has the table, SDL only steps UTF-8): those drawn as emoji with no U+FE0F after them.
    /// </summary>
    constexpr std::array EmojiStarts = {
        MCPointRange{.First = 0x231A, .Last = 0x231B},   // Miscellaneous Technical: watch, hourglass
        MCPointRange{.First = 0x23E9, .Last = 0x23FA},   // Miscellaneous Technical: the media buttons, alarm clock
        MCPointRange{.First = 0x25FD, .Last = 0x25FE},   // Geometric Shapes: the medium-small squares
        MCPointRange{.First = 0x2600, .Last = 0x27BF},   // Miscellaneous Symbols, Dingbats
        MCPointRange{.First = 0x2B1B, .Last = 0x2B1C},   // Miscellaneous Symbols and Arrows: the large squares
        MCPointRange{.First = 0x2B50, .Last = 0x2B55},   // Miscellaneous Symbols and Arrows: star, large circle
        MCPointRange{.First = 0x1F000, .Last = 0x1FAFF}, // Mahjong Tiles to Symbols and Pictographs Extended-A
    };

    /// <summary>What draws as part of the emoji before it, with no mark of its own.</summary>
    constexpr std::array EmojiParts = {
        MCPointRange{.First = 0xFE00, .Last = 0xFE0F},   // Variation Selectors (U+FE0F: drawn as an emoji)
        MCPointRange{.First = 0x1F3FB, .Last = 0x1F3FF}, // the skin tones (Emoji_Modifier)
        MCPointRange{.First = 0x20E3, .Last = 0x20E3},   // Combining Enclosing Keycap
        MCPointRange{.First = 0xE0020, .Last = 0xE007F}, // Tags: a region's flag's letters and their end
    };

    /// <summary>Two of them are a country's flag (REGIONAL INDICATOR SYMBOL LETTER A-Z).</summary>
    constexpr MCPointRange RegionalIndicators{.First = 0x1F1E6, .Last = 0x1F1FF};
    /// <summary>ZERO WIDTH JOINER: the emoji either side of it one (a family, a profession).</summary>
    constexpr Uint32 EmojiJoiner = 0x200D;
    /// <summary>VARIATION SELECTOR-16: the symbol before it drawn as an emoji (one that's text without it).</summary>
    constexpr Uint32 EmojiPresentation = 0xFE0F;
    /// <summary>
    /// The most of a word a full line's cut takes back to its last whole word: a longer run with no space (a link, a
    /// row of one letter) is cut where the line fills, so a line is never left with nothing said.
    /// </summary>
    constexpr size_t LongestCutWord = 24;

    bool IsChatCharacter(Uint32 point)
    {
        return (point >= FirstPrintable && point <= LastPrintable && point != ChatCode) ||
               (point >= FirstAccented && point <= LastAccented);
    }

    bool InAny(std::span<const MCPointRange> ranges, Uint32 point)
    {
        return std::ranges::any_of(ranges, [point](const MCPointRange& range) { return range.Holds(point); });
    }

    /// <summary>
    /// Whether an emoji starts at <paramref name="points"/>[<paramref name="at"/>]: one of <see cref="EmojiStarts"/>,
    /// or a symbol the chat doesn't take asked to be drawn as one.
    /// </summary>
    bool EmojiAt(std::span<const Uint32> points, size_t at)
    {
        const Uint32 point = points[at];
        return InAny(EmojiStarts, point) ||
               (point >= FirstNonAscii && !IsChatCharacter(point) && point != EmojiJoiner &&
                !InAny(EmojiParts, point) && at + 1 < points.size() && points[at + 1] == EmojiPresentation);
    }

    /// <summary>One emoji (<see cref="EmojiAt"/>): where its code points end, and whether it joins several.</summary>
    struct MCEmojiSpan
    {
        size_t End = 0;
        bool Joined = false;
    };

    MCEmojiSpan EmojiFrom(std::span<const Uint32> points, size_t at)
    {
        MCEmojiSpan emoji{.End = at + 1};

        if (RegionalIndicators.Holds(points[at]) && emoji.End < points.size() &&
            RegionalIndicators.Holds(points[emoji.End]))
        {
            ++emoji.End;
        }

        while (true)
        {
            while (emoji.End < points.size() && InAny(EmojiParts, points[emoji.End]))
            {
                ++emoji.End;
            }

            if (emoji.End + 1 >= points.size() || points[emoji.End] != EmojiJoiner || !EmojiAt(points, emoji.End + 1))
            {
                return emoji;
            }

            emoji.End += 2;
            emoji.Joined = true;
        }
    }

    /// <summary>What an emoji starting with <paramref name="first"/> is said as.</summary>
    std::string_view EmojiText(Uint32 first, bool joined)
    {
        const auto found = std::ranges::find(EmojiTexts, first, &MCEmojiText::Point);
        return !joined && found != EmojiTexts.end() ? found->Text : OtherEmojiText;
    }

    /// <summary>The code points of <paramref name="text"/> (UTF-8) to its first NUL.</summary>
    std::vector<Uint32> CodePointsOf(std::string_view text)
    {
        std::vector<Uint32> points;
        const char* at = text.data();
        size_t left = text.size();

        while (left > 0)
        {
            const Uint32 point = SDL_StepUTF8(&at, &left);

            if (point == 0)
            {
                break;
            }

            points.push_back(point);
        }

        return points;
    }

    /// <summary>
    /// A chat line's bytes made a piece at a time within MCLogChat::MaxLength: an emoji's text apart from the words
    /// beside it (punctuation after it kept close), whole or not at all; a full line cut at its last whole word.
    /// </summary>
    class MCChatBytes
    {
    public:
        /// <summary>A character the chat takes added; false when the line is full (cut at a whole word).</summary>
        bool AddCharacter(Uint32 point)
        {
            const bool space = point == static_cast<Uint32>(Space);
            const bool apart = _AfterEmoji && !space && !SDL_ispunct(static_cast<int>(point));

            if (!Fits((apart ? 1 : 0) + 1))
            {
                CutAt(space ? _Bytes.size() : _WordStart);
                return false;
            }

            if (apart)
            {
                _Bytes.push_back(Space);
                _WordStart = _Bytes.size();
            }

            _Bytes.push_back(static_cast<char>(point));
            _WordStart = space ? _Bytes.size() : _WordStart;
            _AfterEmoji = false;
            return true;
        }

        /// <summary>An emoji's text added; false when it doesn't fit whole (the line ends before it).</summary>
        bool AddEmoji(std::string_view text)
        {
            const bool apart = !_Bytes.empty() && _Bytes.back() != Space;

            if (!Fits((apart ? 1 : 0) + text.size()))
            {
                CutAt(_Bytes.size());
                return false;
            }

            if (apart)
            {
                _Bytes.push_back(Space);
            }

            _Bytes.append(text);
            _WordStart = _Bytes.size();
            _AfterEmoji = true;
            return true;
        }

        std::string Take() { return std::move(_Bytes); }

    private:
        bool Fits(size_t more) const { return _Bytes.size() + more <= static_cast<size_t>(MCLogChat::MaxLength); }

        /// <summary>
        /// The full line ended at <paramref name="wordStart"/> (the cut word's start) when the cut takes back no more
        /// than a word (<see cref="LongestCutWord"/>), and without the spaces it then ends with.
        /// </summary>
        void CutAt(size_t wordStart)
        {
            if (_Bytes.size() - wordStart <= LongestCutWord)
            {
                _Bytes.resize(wordStart);

                while (!_Bytes.empty() && _Bytes.back() == Space)
                {
                    _Bytes.pop_back();
                }
            }
        }

        std::string _Bytes;
        /// <summary>Where the word being added starts: the end, after a space or an emoji's text.</summary>
        size_t _WordStart = 0;
        bool _AfterEmoji = false;
    };

    /// <summary>Text with the chat's colour codes taken out.</summary>
    std::string Uncoded(std::string_view text)
    {
        std::string plain;
        size_t at = 0;

        while (at < text.size())
        {
            if (text.substr(at).starts_with(ColourCode) && at + ColourCode.size() < text.size())
            {
                at += ColourCode.size() + 1;
                continue;
            }

            plain.push_back(text[at++]);
        }

        return plain;
    }

    /// <summary>A sentence of the game's own, by its string's id and the buffer its sender cut it to.</summary>
    struct MCGameSentence
    {
        uint32_t Id;
        int Length;
    };

    /// <summary>
    /// The game's own sentences a game sends as its player's chat line (1998's, said under that player's name): DEPLOY's
    /// "%s has entered the mission." (MCDeploy), the host's "%s has left the game." and a new server's line
    /// (MCMultiPlayer::PlayerLeftGame, SetServer).
    /// </summary>
    constexpr std::array<MCGameSentence, 3> GameSentences = {MCGameSentence{.Id = 0x379, .Length = 199},
                                                             MCGameSentence{.Id = 0x382, .Length = 0xfe},
                                                             MCGameSentence{.Id = 0x378, .Length = 0xfe}};
    /// <summary>Where a game sentence takes a name.</summary>
    constexpr std::string_view NameMark = "%s";

    /// <summary>
    /// Whether <paramref name="text"/> (the chat's bytes) is one of <see cref="GameSentences"/>, with any name where it
    /// takes one: what every build and the 1998 game send, so read as the game's line whoever's game sent it.
    /// </summary>
    bool IsGameSentence(std::string_view text)
    {
        return std::ranges::any_of(
            GameSentences,
            [text](const MCGameSentence& game)
            {
                const std::string sentence = LoadGameString(game.Id, game.Length);
                const size_t mark = sentence.find(NameMark);

                if (sentence.empty() || mark == sentence.npos)
                {
                    return !sentence.empty() && text == sentence;
                }

                const std::string_view before = std::string_view(sentence).substr(0, mark);
                const std::string_view after = std::string_view(sentence).substr(mark + NameMark.size());
                return text.size() > before.size() + after.size() && text.starts_with(before) && text.ends_with(after);
            });
    }

    /// <summary>The chat's unseen mark (MCChatView::Unread).</summary>
    bool UnreadLines = false;

    /// <summary>The player number whose chat colour is the code's digit <paramref name="digit"/>; none for another.</summary>
    std::optional<int32_t> NumberOfColour(char digit)
    {
        const std::shared_ptr<MCLogistics> logistics = GlobalLog();

        if (logistics == nullptr)
        {
            return std::nullopt;
        }

        const auto found = std::ranges::find(logistics->PlayerColors, digit - '0');
        return found != logistics->PlayerColors.end()
                   ? std::optional(static_cast<int32_t>(found - logistics->PlayerColors.begin()))
                   : std::nullopt;
    }

    /// <summary>
    /// Port-only (hotfix 0.8.1): the colour of <paramref name="name"/>, a sayer in MCO's room: the session's player of
    /// that name's, when they're in the match; MCO's own otherwise.
    /// </summary>
    std::string McoNameColour(std::string_view name)
    {
        const std::shared_ptr<MCMultiPlayer> game = MultiPlayer();

        if (game != nullptr && game->SessionManager != nullptr)
        {
            for (const std::shared_ptr<MCFidpPlayer>& player : game->SessionManager->GetPlayers(nullptr))
            {
                if (player != nullptr && player->Name == name)
                {
                    return MCChatView::ColourOf(player->PlayerNumber);
                }
            }
        }

        return std::string(McoColour);
    }
}

void MCChatView::Bind(MCRmlModel& model, std::string name)
{
    _Name = std::move(name);
    model.List(_Name, _Lines, std::pair{"game", &MCLine::Game}, std::pair{"name", &MCLine::Name},
               std::pair{"colour", &MCLine::Colour}, std::pair{"text", &MCLine::Text},
               std::pair{"team", &MCLine::Team});
}

void MCChatView::BindLast(MCRmlModel& model, std::string name, size_t count)
{
    _LastName = std::move(name);
    _LastCount = count;
    model.List(_LastName, _Last, std::pair{"game", &MCLine::Game}, std::pair{"name", &MCLine::Name},
               std::pair{"colour", &MCLine::Colour}, std::pair{"text", &MCLine::Text},
               std::pair{"team", &MCLine::Team});
}

void MCChatView::Show(MCRmlModel& model)
{
    const std::shared_ptr<MCLogistics> logistics = GlobalLog();
    const std::shared_ptr<MCLogChat> chat = logistics != nullptr ? logistics->Chat : nullptr;

    if (chat == nullptr || chat->LinesAdded == _Seen)
    {
        return;
    }

    _Seen = chat->LinesAdded;
    std::vector<MCLine> lines = Read(*chat);

    if (lines == _Lines)
    {
        return;
    }

    _Lines = std::move(lines);
    model.Changed(_Name);

    if (_LastName.empty())
    {
        return;
    }

    std::vector<MCLine> last(_Lines.end() - static_cast<std::ptrdiff_t>(std::min(_LastCount, _Lines.size())),
                             _Lines.end());

    if (last != _Last)
    {
        _Last = std::move(last);
        model.Changed(_LastName);
    }
}

void MCChatView::Forget()
{
    _Seen = 0;
}

bool MCChatView::NewRoom()
{
    const std::shared_ptr<MCLogistics> logistics = GlobalLog();
    const std::shared_ptr<const MCLogChat> chat = logistics != nullptr ? logistics->Chat : nullptr;

    if (chat == nullptr)
    {
        return false;
    }

    const bool same = _RoomOf.lock() == chat && _RoomClears == chat->Clears;
    _RoomOf = chat;
    _RoomClears = chat->Clears;
    return !same;
}

std::vector<MCChatView::MCLine> MCChatView::Read(const MCLogChat& chat)
{
    std::vector<MCLine> lines;
    const std::string nameEnd = std::format("{}{}", NameEnd, ColourCode);

    // A player's line is "%fc<their colour>name: %fc<text colour>text" (MCLogChat::ProcessChatString); the rest are the
    // game's own (who joined, who left, the code), as are the game's sentences sent as a player's line. Names, text and
    // the game's lines all in UTF-8: a name can hold the chat's accented bytes too (an MCO player's).
    for (const MCLogChat::HistoryLine& history : chat.Lines)
    {
        const std::string_view text = history.Text;

        // Port-only (hotfix 0.8.1): a line of MCO's room, "name: text" (MCLogChat::AddMcoLine), its sayer's.
        if (history.FromMco && history.Sender.has_value())
        {
            const size_t said = text.find(NameEnd);
            lines.push_back(MCLine{.Name = *history.Sender,
                                   .Colour = McoNameColour(*history.Sender),
                                   .Text = AsUtf8(Uncoded(text.substr(said + NameEnd.size())))});
            continue;
        }

        const size_t split = text.find(nameEnd);
        const bool said = text.starts_with(ColourCode) && text.size() > ColourCode.size() && split != text.npos &&
                          split + nameEnd.size() < text.size();
        // Port-only (hotfix 0.8.1): a player's line whose sayer the room hadn't numbered (no player's colour) is still
        // theirs, the name in no player's colour.
        const std::optional<int32_t> number = !said ? std::nullopt
                                              : history.Sender.has_value()
                                                  ? std::optional(NumberOfColour(text[ColourCode.size()]).value_or(-1))
                                                  : NumberOfColour(text[ColourCode.size()]);

        if (!said || !number.has_value())
        {
            lines.push_back(MCLine{.Game = true,
                                   .Colour = std::string(GameColour),
                                   .Text = MCRmlDialogs::AsSentence(AsUtf8(Uncoded(text)))});
            continue;
        }

        const size_t textColourAt = split + nameEnd.size();
        const std::string saidText = Uncoded(text.substr(textColourAt + 1));

        // The game's own sentence sent as its player's line ("FALCON: Falcon has entered the mission."): the game's.
        // Port-only (Redux HD): as its sender's game marked it (MCChatKind), so a player who types one is shown saying
        // it; a line unmarked (an earlier build's, 1998's) by its text.
        if (history.Kind.has_value() ? *history.Kind == MCChatKind::Notice : IsGameSentence(saidText))
        {
            lines.push_back(MCLine{
                .Game = true, .Colour = std::string(GameColour), .Text = MCRmlDialogs::AsSentence(AsUtf8(saidText))});
            continue;
        }

        // The sayer as the session names them when the line kept it (a player's line, MCLogChat::ProcessChatString),
        // else the name in the line's bytes (one added whole: MCO's room's, a test's).
        lines.push_back(
            MCLine{.Game = false,
                   .Name = history.Sender.has_value()
                               ? *history.Sender
                               : AsUtf8(Uncoded(text.substr(ColourCode.size() + 1, split - ColourCode.size() - 1))),
                   .Colour = ColourOf(*number),
                   .Text = AsUtf8(saidText),
                   .Team = text[textColourAt] == TeamTextColour});
    }

    return lines;
}

std::string MCChatView::ColourOf(int32_t playerNumber)
{
    return playerNumber >= 0 && static_cast<size_t>(playerNumber) < PlayerColours.size()
               ? std::string(PlayerColours[static_cast<size_t>(playerNumber)])
               : std::string(GameColour);
}

void MCChatView::Say(std::string_view text, bool toTeam)
{
    const std::shared_ptr<MCMultiPlayer> game = MultiPlayer();
    const std::shared_ptr<MCLogistics> logistics = GlobalLog();
    const std::shared_ptr<MCLogChat> chat = logistics != nullptr ? logistics->Chat : nullptr;
    const std::string line = AsChatBytes(text);

    if (game == nullptr || chat == nullptr || line.empty() || game->SessionManager == nullptr ||
        game->SessionManager->MyPlayer() == nullptr)
    {
        return;
    }

    game->SendChat(toTeam ? game->HomeTeamGroupID : 0, line, MCChatKind::Said);
    chat->ProcessChatString(game->SessionManager->MyPlayer()->Id, line, toTeam ? TeamColour : AllColour,
                            MCChatKind::Said);

    // Port-only (Redux HD; SPEC-mco-hosting.md's "The chat"): a line to all said in the internet game's MCO room too,
    // from this game's own seat there, as the session got it; a team's stays in the session.
    if (!toTeam)
    {
        MCMcoSeats::Said(AsUtf8(line));
    }
}

std::string MCChatView::AsChatBytes(std::string_view typed)
{
    return ChatBytesOf(typed, false);
}

std::string MCChatView::AsNameBytes(std::string_view name)
{
    return ChatBytesOf(name, true);
}

std::string MCChatView::ChatBytesOf(std::string_view typed, bool name)
{
    const std::vector<Uint32> points = CodePointsOf(typed);
    MCChatBytes line;

    for (size_t at = 0; at < points.size();)
    {
        if (EmojiAt(points, at))
        {
            const MCEmojiSpan emoji = EmojiFrom(points, at);

            if (!line.AddEmoji(EmojiText(points[at], emoji.Joined)))
            {
                break;
            }

            at = emoji.End;
            continue;
        }

        if (name && points[at] == ChatCode)
        {
            if (!line.AddCharacter(ChatCode) || !line.AddCharacter(ChatCode))
            {
                break;
            }
        }
        else if (IsChatCharacter(points[at]) && !line.AddCharacter(points[at]))
        {
            break;
        }

        ++at;
    }

    return line.Take();
}

std::string MCChatView::AsUtf8(std::string_view bytes)
{
    std::string text;

    for (const char c : bytes)
    {
        const auto byte = static_cast<unsigned char>(c);

        if (byte < FirstNonAscii)
        {
            text.push_back(c);
            continue;
        }

        std::array<char, Utf8Most> utf8{};
        const char* end = SDL_UCS4ToUTF8(byte, utf8.data());
        text.append(utf8.data(), static_cast<size_t>(end - utf8.data()));
    }

    return text;
}

bool MCChatView::Unread()
{
    return UnreadLines;
}

void MCChatView::SetUnread(bool unread)
{
    UnreadLines = unread;
}
