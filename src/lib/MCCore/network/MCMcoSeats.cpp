#include "stdafx.h"
#include "network/MCMcoSeats.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCFidpSession.h"
#include "linkup/MCSessionManager.h"
#include "logistics/MCChatView.h"
#include "logistics/MCLogChat.h"
#include "main/MCLogistics.h"
#include "network/MCInternetGame.h"
#include "network/MCMcoRooms.h"
#include "network/MCMultiPlayer.h"
#include "network/MCRemove.h"
#include "platform/MCDirectPlay.h"
#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <map>
#include <utility>

static_assert(std::tuple_size_v<decltype(MCMPMcoChatMessage::Line)> == MCLogChat::MaxLength + 1);

namespace
{
    using Clock = std::chrono::steady_clock;

    /// <summary>MCO's room lines as the session shows them (SPEC-mco-hosting.md's "The chat").</summary>
    constexpr std::string_view McoLineFormat = "{}: {}";
    constexpr std::string_view JoinedFormat = "{} joined.";
    constexpr std::string_view LeftFormat = "{} left.";
    constexpr std::string_view JoinedEvent = "joined";
    /// <summary>MCO's events of a player gone from its room, each said as its leaving.</summary>
    constexpr std::array<std::string_view, 4> GoneEvents = {"left", "removed", "disconnected", "lease_expired"};
    /// <summary>The chat's code character (its SMUTI colours): never in a line passed on, whose colour is the game's.</summary>
    constexpr char ChatCode = '%';
    /// <summary>How often the host's MCO tending runs with nothing changed: for its waits (a guest's answer, a removal's 10 minutes).</summary>
    constexpr auto TendEvery = std::chrono::seconds(1);
    /// <summary>FNV-1a's 64-bit prime, mixing what the host's tending is worked from into one number.</summary>
    constexpr uint64_t MixPrime = 0x100000001b3ull;

    /// <summary>
    /// SPEC-mco-hosting.md's "When MCO doesn't answer": the room's grey line as MCO's waiting players go with the room
    /// MCO stopped answering for (the game tries again itself, so no "Try again later").
    /// </summary>
    constexpr std::string_view UnreachableLine = "MechCommander Online can't be reached.";

    /// <summary>A player's line of MCO's room as the session words it ("Clanner: text"); a picture's, its sayer named in it.</summary>
    std::string SaidAs(const MCMcoChatLine& line)
    {
        return line.Name.empty() ? line.Text : std::format(McoLineFormat, line.Name, line.Text);
    }

    /// <summary>A host's MCO room for its internet game, as far as it has gone.</summary>
    struct MCHostSide
    {
        /// <summary>The internet game it's for: a new one starts again.</summary>
        const MCInternetGame* For = nullptr;
        /// <summary>HostBoth was asked, and when last.</summary>
        bool Asked = false;
        Clock::time_point AskedAt;
        /// <summary>The room as hosted, for the guests: its name, password and most players.</summary>
        std::string Name;
        std::string Password;
        int32_t Most = 0;
        /// <summary>The room's id once MCO took it, and its seats as last heard (the host's first).</summary>
        std::string RoomId;
        std::vector<MCMcoApi::MCRoomPlayer> RoomSeats;
        uint64_t Revision = 0;
        /// <summary>
        /// Port-only (Redux HD): when this host first heard the room, and each seat in it (by MCO id), so a guest's word
        /// names only a seat that came after it was told the room (MCMcoSeats::SeatsFor).
        /// </summary>
        Clock::time_point RoomFrom;
        std::map<std::string, Clock::time_point> Heard;
        /// <summary>The seats of MCO's players let in (LET IN, or the match started there), by MCO id.</summary>
        std::set<std::string> LetIn;
        /// <summary>
        /// Port-only (the WIP 16 review): every seat let in this match as MCO last named it, kept after it leaves MCO's
        /// room or the game: an arrival is matched against them all (MCMcoSeats::ArrivedAs), so two players of one name,
        /// one gone from the room, aren't taken one for the other (REMOVE banning the one who stayed).
        /// </summary>
        std::vector<MCMcoApi::MCRoomPlayer> LetInSeats;
        /// <summary>
        /// Port-only (Redux HD): the seats of those let in not yet in the game (MCMcoSeats::ArrivingIn), and when they
        /// were let in: their places held at the door, BEGIN PLANNING off (MCMcoSeats::Admitting). The match called off
        /// as none came (MCMcoRooms::CallOffBoth): held until it is.
        /// </summary>
        std::set<std::string> Arriving;
        Clock::time_point LetInAt;
        bool CallingOff = false;
        /// <summary>
        /// Port-only (Redux HD): a LET IN under way, apart from the places it holds (Host.Arriving, which empty as its
        /// players leave MCO's room): on until those let in have all come or gone, or MCO's match is over, so it's called
        /// off when none came.
        /// </summary>
        bool LetInUnderWay = false;
        /// <summary>
        /// Port-only (Redux HD): each player come over MCO's relay, by its id in the session, and the seat let in that it
        /// is, as known the moment it came (MCMcoSeats::ArrivedAs): empty when MCO had let in more than one player of its
        /// name, whose REMOVE kicks no seat.
        /// </summary>
        std::map<uint32_t, std::string> Arrived;
        /// <summary>
        /// Port-only (Redux HD): the players the game holds places for (HeldFor), as last tended, for our list's room
        /// (MCMcoSeats::FillRoom) each frame.
        /// </summary>
        std::vector<MCMcoSeats::MCWaiting> Held;
        /// <summary>Each guest told the room: the room's id, and when.</summary>
        std::map<uint32_t, std::pair<std::string, Clock::time_point>> Told;
        /// <summary>Each guest's seat as it said.</summary>
        std::map<uint32_t, MCMcoSeats::MCSeatSaid> Seats;
        /// <summary>The description and most players MCO was last asked for.</summary>
        std::optional<std::pair<std::string, int32_t>> Described;
        /// <summary>MCO's session is on (LET IN, or the match started there): no one waits until it closes.</summary>
        bool Live = false;
        /// <summary>The room was given up as MCO stopped answering (MCMcoSeen::BothUnreachable).</summary>
        bool Unreachable = false;
        /// <summary>MCO's waiting players, and what the guests were last told of them.</summary>
        std::vector<MCMcoSeats::MCWaiting> Waiting;
        std::map<uint32_t, std::vector<MCMcoSeats::MCWaiting>> ToldWaiting;
        /// <summary>The places the game's door was last told to hold for them (MCDirectPlay::SetReserved).</summary>
        uint32_t Reserved = 0;
        /// <summary>
        /// What the room was last tended from (TendedFrom), when it's tended again with nothing changed, and the count of
        /// what the guests said of their seats and the players removed since it started.
        /// </summary>
        uint64_t TendedFrom = 0;
        Clock::time_point TendAt;
        uint64_t Said = 0;
        /// <summary>Each removed player's seat kicked, by its MCO id: the room's revision then (once a poll).</summary>
        std::map<std::string, uint64_t> Kicked;
        /// <summary>
        /// The room's chat as last heard, the newest of its ids looked at for the session, and the names of MCO's players
        /// who have waited in it (as its lines name them).
        /// </summary>
        std::vector<MCMcoChatLine> Chat;
        int64_t ChatSeen = 0;
        std::set<std::string> Waited;
    };

    /// <summary>A guest's seat in its host's MCO room.</summary>
    struct MCGuestSide
    {
        /// <summary>The rooms its host named, sat in as they're due (S2: never seat after seat on a host's word).</summary>
        MCMcoSeats::MCRoomsNamed Rooms;
        /// <summary>The room it sits in (asked for, or taken).</summary>
        std::string RoomId;
        /// <summary>The seat it last told the host.</summary>
        std::optional<MCMcoSeats::MCSeatSaid> Told;
        /// <summary>MCO's players waiting, as the host last said.</summary>
        std::vector<MCMcoSeats::MCWaiting> Waiting;
        uint64_t Revision = 0;
    };

    /// <summary>The tests' MCO (MCMcoSeats::SetWaitingForTests): its waiting players, and its LET IN.</summary>
    struct MCTestsMco
    {
        std::vector<MCMcoSeats::MCWaiting> Waiting;
        /// <summary>Whether LET IN fails from its next press on, and whether its last press failed.</summary>
        bool Fails = false;
        bool Failed = false;
        int32_t LetIns = 0;
    };

    MCHostSide Host;

    /// <summary>
    /// Every seat let in this match: those kept (MCHostSide::LetInSeats) and those in MCO's room let in since.
    /// </summary>
    std::vector<MCMcoApi::MCRoomPlayer> LetInSeatsNow()
    {
        std::vector<MCMcoApi::MCRoomPlayer> seats = Host.LetInSeats;

        for (const MCMcoApi::MCRoomPlayer& seat : Host.RoomSeats)
        {
            if (!seat.Host && Host.LetIn.contains(seat.ClientId) &&
                std::ranges::none_of(seats, [&](const MCMcoApi::MCRoomPlayer& kept)
                                     { return kept.ClientId == seat.ClientId; }))
            {
                seats.push_back(seat);
            }
        }

        return seats;
    }

    MCGuestSide Guest;

    /// <summary>
    /// Port-only (Redux HD): the host's MCO room kept through its REMATCH's leave (MCMcoSeats::KeepForRematch): for the
    /// internet game of that code hosted again, until when.
    /// </summary>
    struct MCKeptRoom
    {
        std::string Code;
        Clock::time_point Until;
    };

    /// <summary>The internet game's next end keeps its MCO room (MCMcoSeats::KeepForRematch).</summary>
    bool KeepNext = false;
    std::optional<MCKeptRoom> Kept;
    /// <summary>The players the host removed, kept out of its MCO room a while (past one internet game: its host's).</summary>
    std::vector<MCMcoSeats::MCKeptOut> KeptOut;
    bool HostsSwitch = false;
    std::optional<MCTestsMco> TestsMco;

    /// <summary>Whether the game was started by a launcher (MCO's, or another's): its room is where it put it.</summary>
    bool LaunchersGame()
    {
        return LobbyLaunchArgs.Active && !LobbyLaunchArgs.FromMenus;
    }

    /// <summary><paramref name="text"/> in <paramref name="field"/>, cut to leave its zero.</summary>
    template <size_t N> void Put(std::array<char, N>& field, std::string_view text)
    {
        field.fill('\0');
        std::ranges::copy(text.substr(0, N - 1), field.begin());
    }

    /// <summary>The text in <paramref name="field"/>; none without its zero.</summary>
    template <size_t N> std::optional<std::string> Got(const std::array<char, N>& field)
    {
        const auto end = std::ranges::find(field, '\0');
        return end != field.end() ? std::optional(std::string(field.begin(), end)) : std::nullopt;
    }

    bool InSession(MCSessionManager& manager, uint32_t id)
    {
        return manager.GetPlayer(id) != nullptr;
    }

    /// <summary>The host's guests in the session (not itself).</summary>
    std::vector<uint32_t> GuestsOf(MCSessionManager& manager)
    {
        std::vector<uint32_t> guests;

        for (const std::shared_ptr<MCFidpPlayer>& player : manager.GetPlayers(nullptr))
        {
            if (player != nullptr && player->Id != manager.MyPlayerID)
            {
                guests.push_back(player->Id);
            }
        }

        return guests;
    }

    /// <summary>The internet game hosted on MCO too, once its code is known and the session is up.</summary>
    void AskHost(MCSessionManager& manager, const MCFidpSession& session)
    {
        if (!HostsSwitch || LaunchersGame())
        {
            return;
        }

        const uint16_t port = manager.DirectPlay != nullptr ? manager.DirectPlay->HostPort() : uint16_t{0};

        if (port == 0)
        {
            return;
        }

        MCInternetGame& internet = *manager.Internet;
        Host.Asked = true;
        Host.AskedAt = Clock::now();
        // Named as our service's list shows the game, so INTERNET leaves out this MCO room only for this game.
        Host.Name = MCServiceGameName(session.Name);
        Host.Password = internet.Public() ? std::string() : internet.Code();
        Host.Most = MCMcoApi::MatchCapacity(static_cast<int32_t>(session.SessionDesc.dwMaxPlayers));
        const std::shared_ptr<MCFidpPlayer> me = manager.GetPlayer(manager.MyPlayerID);
        MCMcoBoth both{.Name = Host.Name,
                       .MaxPlayers = Host.Most,
                       .Password = Host.Password,
                       .GuestName = me != nullptr ? me->Name : std::string(),
                       .GamePort = port,
                       .Carry = internet.Carrier()};

        // A guest the game rolled over to sat in its old host's room: that room is handed on to it (the old host's
        // LEAVE), or, the old host gone without a word, it hosts its own (SPEC-mco-hosting.md's "When the host leaves").
        if (!Guest.RoomId.empty())
        {
            SDL_Log("MCO seats: game %s rolled over to this game; taking its MechCommander Online room over",
                    internet.Code().c_str());
            Guest = {};
            MCMcoRooms::Now().TakeBoth(std::move(both));
            return;
        }

        SDL_Log("MCO seats: hosting game %s on MechCommander Online too", internet.Code().c_str());
        MCMcoRooms::Now().HostBoth(std::move(both));
    }

    /// <summary>The MCO room as the model last heard it.</summary>
    void HearRoom()
    {
        MCMcoRooms& mco = MCMcoRooms::Now();

        if (const uint64_t revision = mco.Revision(); revision != Host.Revision)
        {
            Host.Revision = revision;
            const MCMcoSeen seen = mco.Seen();
            const bool ours = seen.Room.has_value() && seen.Room->Both && seen.Room->Hosting;
            std::string roomId = ours ? seen.Room->RoomId : std::string();

            const Clock::time_point now = Clock::now();

            // A new room is described afresh, its chat and its seats its own.
            if (roomId != Host.RoomId)
            {
                Host.Described.reset();
                Host.ChatSeen = 0;
                Host.Waited.clear();
                Host.RoomFrom = now;
                Host.Heard.clear();
                Host.Arrived.clear();
            }

            Host.RoomId = std::move(roomId);
            Host.RoomSeats = ours ? seen.Room->Players : std::vector<MCMcoApi::MCRoomPlayer>();
            Host.Chat = ours ? seen.Room->Chat : std::vector<MCMcoChatLine>();

            // Each seat as first heard; one gone and back (a guest that left the game and came again) heard anew.
            // Port-only (Redux HD): by a set of the seats, never each heard against every seat.
            std::set<std::string> seated;

            for (const MCMcoApi::MCRoomPlayer& seat : Host.RoomSeats)
            {
                seated.insert(seat.ClientId);
            }

            std::erase_if(Host.Heard, [&](const auto& heard) { return !seated.contains(heard.first); });

            // Those let in, as MCO names them, kept (MCHostSide::LetInSeats).
            Host.LetInSeats = LetInSeatsNow();

            for (const MCMcoApi::MCRoomPlayer& seat : Host.RoomSeats)
            {
                Host.Heard.try_emplace(seat.ClientId, now);
            }

            // MCO's session on: those waiting are let in (into the session, named as their accounts).
            const bool live = ours && seen.Match != MCMcoMatchStage::None;

            if (live && !Host.Live)
            {
                for (const MCMcoSeats::MCWaiting& one : Host.Waiting)
                {
                    Host.LetIn.insert(one.ClientId);
                    Host.Arriving.insert(one.ClientId);
                }

                // Port-only (the WIP 16 review): MCO launches every READY seat at START, one readied in the second
                // before it (not yet among those waiting) too: let in as they are, not matched by name or cut off.
                for (const MCMcoApi::MCRoomPlayer& seat : Host.RoomSeats)
                {
                    if (!seat.Host && seat.Ready && Host.LetIn.insert(seat.ClientId).second)
                    {
                        Host.Arriving.insert(seat.ClientId);
                    }
                }

                Host.LetInAt = now;
                Host.LetInUnderWay = !Host.Waiting.empty();
            }

            // Port-only (Redux HD): MCO's match failed or over, no one is on their way: those still in MCO's room wait
            // again (LET IN's failure said, MCMcoSeats::LetInFailed).
            if (!live)
            {
                Host.Arriving.clear();
                Host.LetInUnderWay = false;
                Host.CallingOff = false;
            }

            Host.Live = live;
            Host.Unreachable = seen.BothUnreachable;
        }
    }

    /// <summary>Whether <paramref name="rules"/> are a Redux HD build's, which a room's word may reach.</summary>
    bool ReduxHd(uint32_t rules)
    {
        return (rules & MCMatchRule::Rematch) != 0;
    }

    /// <summary>Each Redux HD guest told the room (an earlier build ignores it), once a room.</summary>
    void TellGuests(MCMultiPlayer& game, MCSessionManager& manager)
    {
        for (const uint32_t guest : GuestsOf(manager))
        {
            const auto rules = game.PlayerRules.find(guest);
            const auto told = Host.Told.find(guest);

            if (rules == game.PlayerRules.end() || !ReduxHd(rules->second) ||
                (told != Host.Told.end() && told->second.first == Host.RoomId))
            {
                continue;
            }

            MCMPMcoRoomMessage message = MCMcoSeats::RoomMessage(
                {.RoomId = Host.RoomId, .Name = Host.Name, .Password = Host.Password, .MaxPlayers = Host.Most});
            manager.SendPlainMessage(guest, LinkupBytes(message));
            Host.Told[guest] = {Host.RoomId, Clock::now()};
            Host.Seats.erase(guest);
        }
    }

    /// <summary>The session's players' names.</summary>
    std::set<std::string> NamesOf(MCSessionManager& manager)
    {
        std::set<std::string> names;

        for (const std::shared_ptr<MCFidpPlayer>& player : manager.GetPlayers(nullptr))
        {
            if (player != nullptr)
            {
                names.insert(player->Name);
            }
        }

        return names;
    }

    /// <summary>
    /// Port-only (Redux HD): whether the session's player <paramref name="id"/> came over MCO's relay, its link naming
    /// no guest of our service (MCInternetGame::GuestAt), as MCO's players let in come.
    /// </summary>
    bool CameByRelay(MCSessionManager& manager, uint32_t id)
    {
        const std::optional<uint32_t> ip =
            manager.DirectPlay != nullptr ? manager.DirectPlay->PlayerIp(id) : std::optional<uint32_t>();
        const std::optional<std::string> guest =
            ip.has_value() && manager.Internet != nullptr ? manager.Internet->GuestAt(*ip) : std::nullopt;
        return guest.has_value() && guest->empty();
    }

    /// <summary>
    /// The seat of MCO's player let in that the session's player <paramref name="id"/> is (MCO's launcher names its
    /// game's player as its account): a seat let in only, never another MCO player of the name. Port-only (Redux HD):
    /// only for a player come over MCO's relay (a Redux HD guest of the name is no MCO player), and none another player
    /// was matched to first (<paramref name="claimed"/>: MCO names its new guests alike).
    /// </summary>
    std::optional<std::string> LetInSeat(MCSessionManager& manager, uint32_t id,
                                         const std::set<std::string>& claimed = {})
    {
        const std::shared_ptr<MCFidpPlayer> player = manager.GetPlayer(id);

        if (player == nullptr || !CameByRelay(manager, id))
        {
            return std::nullopt;
        }

        const auto seat = std::ranges::find_if(Host.RoomSeats,
                                               [&](const MCMcoApi::MCRoomPlayer& one)
                                               {
                                                   return !one.Host && Host.LetIn.contains(one.ClientId) &&
                                                          !claimed.contains(one.ClientId) &&
                                                          one.Username == player->Name;
                                               });
        return seat != Host.RoomSeats.end() ? std::optional(seat->ClientId) : std::nullopt;
    }

    /// <summary>Whether <paramref name="guest"/> is one of MCO's players let in: its seat is MCO's own.</summary>
    bool FromMco(MCSessionManager& manager, uint32_t guest)
    {
        return LetInSeat(manager, guest).has_value();
    }

    /// <summary>The seats guest <paramref name="guest"/> may say is its own (MCMcoSeats::SeatsFor).</summary>
    std::vector<MCMcoApi::MCRoomPlayer> SeatsFor(uint32_t guest)
    {
        const auto told = Host.Told.find(guest);
        return MCMcoSeats::SeatsFor(Host.RoomSeats, Host.Heard, Host.RoomFrom,
                                    told != Host.Told.end() && told->second.first == Host.RoomId
                                        ? std::optional(told->second.second)
                                        : std::nullopt);
    }

    /// <summary>Guest <paramref name="guest"/>'s seat in the room, as its word and the room have it (MCMcoSeats::SeatOf).</summary>
    std::optional<std::string> SeatOfGuest(uint32_t guest)
    {
        return MCMcoSeats::SeatOf(Host.Seats, SeatsFor(guest), guest);
    }

    /// <summary>The room's seats known as the session's players', and the guests whose own word gives theirs.</summary>
    struct MCKnownSeats
    {
        std::set<std::string> Seats;
        std::set<uint32_t> Guests;
    };

    /// <summary>The Redux HD guests' seats in the room, as their word and the room have them (SeatOfGuest), by guest.</summary>
    std::map<uint32_t, std::string> GuestSeats(MCSessionManager& manager)
    {
        std::map<uint32_t, std::string> seats;

        for (const uint32_t guest : GuestsOf(manager))
        {
            if (std::optional<std::string> seat = SeatOfGuest(guest))
            {
                seats.emplace(guest, std::move(*seat));
            }
        }

        return seats;
    }

    /// <summary>
    /// Port-only (Redux HD): the room's seats known as the session's players': each Redux HD guest's (GuestSeats), and
    /// each MCO player's let in as known when it came (Host.Arrived, those gone from the session forgotten).
    /// </summary>
    MCKnownSeats KnownSeats(MCSessionManager& manager)
    {
        MCKnownSeats known;

        for (const auto& [guest, seat] : GuestSeats(manager))
        {
            known.Seats.insert(seat);
            known.Guests.insert(guest);
        }

        std::erase_if(Host.Arrived, [&](const auto& arrived) { return !InSession(manager, arrived.first); });

        for (const auto& [id, seat] : Host.Arrived)
        {
            if (!seat.empty())
            {
                known.Seats.insert(seat);
            }
        }

        return known;
    }

    /// <summary>
    /// Port-only (Redux HD): each player come over MCO's relay since last noted, kept with the seat let in that it is as
    /// it comes (MCMcoSeats::ArrivedAs, none of <paramref name="known"/>'s, to which it's added), so REMOVE never takes
    /// another MCO player of its name for it; with more than one such seat, kept as unknown. One no seat is let in for
    /// yet is noted at a later tending.
    /// </summary>
    void NoteArrivals(MCSessionManager& manager, MCKnownSeats& known)
    {
        for (const uint32_t guest : GuestsOf(manager))
        {
            const std::shared_ptr<MCFidpPlayer> player = manager.GetPlayer(guest);

            if (player == nullptr || known.Guests.contains(guest) || Host.Arrived.contains(guest) ||
                !CameByRelay(manager, guest))
            {
                continue;
            }

            // Port-only (the WIP 16 review): against every seat let in this match, gone from MCO's room or not.
            const std::vector<MCMcoApi::MCRoomPlayer> letInSeats = LetInSeatsNow();
            std::set<std::string> everLetIn;

            for (const MCMcoApi::MCRoomPlayer& seat : letInSeats)
            {
                everLetIn.insert(seat.ClientId);
            }

            const MCMcoSeats::MCArrival arrival =
                MCMcoSeats::ArrivedAs(letInSeats, everLetIn, known.Seats, player->Name);

            if (arrival.Ambiguous)
            {
                SDL_Log("MCO seats: %s came over MCO's relay as one of several MCO players of that name let in; which "
                        "seat is theirs isn't known, so REMOVE won't kick one",
                        player->Name.c_str());
                Host.Arrived.emplace(guest, std::string());
            }
            else if (!arrival.Seat.empty())
            {
                Host.Arrived.emplace(guest, arrival.Seat);
                known.Seats.insert(arrival.Seat);
            }
        }
    }

    /// <summary>
    /// Each guest told the room told who waits in it, as that changes; with the room gone, each told someone waited is
    /// told no one does.
    /// </summary>
    void TellWaiting(MCSessionManager& manager)
    {
        std::erase_if(Host.ToldWaiting, [&](const auto& told) { return !InSession(manager, told.first); });

        for (const auto& [guest, room] : Host.Told)
        {
            const auto told = Host.ToldWaiting.find(guest);

            if ((room.first != Host.RoomId && (!Host.RoomId.empty() || told == Host.ToldWaiting.end())) ||
                (told != Host.ToldWaiting.end() && told->second == Host.Waiting))
            {
                continue;
            }

            MCMPMcoWaitingMessage message = MCMcoSeats::WaitingMessage(Host.Waiting);
            manager.SendPlainMessage(guest, LinkupBytes(message));
            Host.ToldWaiting[guest] = Host.Waiting;
        }
    }

    /// <summary>The guests with no seat in the room (MCMcoSeats::HasNoSeat), MCO's own players let in aside.</summary>
    size_t Unseated(MCMultiPlayer& game, MCSessionManager& manager)
    {
        const Clock::time_point now = Clock::now();
        return static_cast<size_t>(std::ranges::count_if(
            GuestsOf(manager),
            [&](uint32_t guest)
            {
                if (FromMco(manager, guest))
                {
                    return false;
                }

                MCMcoSeats::MCGuestSeat known;

                if (const auto rules = game.PlayerRules.find(guest); rules != game.PlayerRules.end())
                {
                    known.Rules = rules->second;
                }

                if (const auto told = Host.Told.find(guest); told != Host.Told.end())
                {
                    known.Told = told->second.second;
                }

                if (const auto seat = Host.Seats.find(guest); seat != Host.Seats.end())
                {
                    known.Said = seat->second.Seat;
                }

                return MCMcoSeats::HasNoSeat(known, now);
            }));
    }

    /// <summary><paramref name="line"/> (UTF-8) in the session's chat: the host's own, and each Redux HD guest's.</summary>
    void SayInSession(MCMultiPlayer& game, MCSessionManager& manager, std::string_view line)
    {
        const std::shared_ptr<MCLogistics> logistics = GlobalLog();
        const std::string bytes = MCChatView::AsChatBytes(line);

        if (logistics == nullptr || logistics->Chat == nullptr || bytes.empty())
        {
            return;
        }

        logistics->Chat->AddMcoLine(bytes);
        MCMPMcoChatMessage message = MCMcoSeats::ChatMessage(bytes);

        for (const uint32_t guest : GuestsOf(manager))
        {
            if (const auto rules = game.PlayerRules.find(guest);
                rules != game.PlayerRules.end() && ReduxHd(rules->second))
            {
                manager.SendPlainMessage(guest, LinkupBytes(message));
            }
        }
    }

    /// <summary>
    /// MCO's room lines from its waiting players, and MCO's own about them, into the session once each
    /// (MCMcoSeats::SessionLinesOf). None while MCO's session is on: its players are in the session,
    /// talking through it.
    /// </summary>
    void BringChatIn(MCMultiPlayer& game, MCSessionManager& manager)
    {
        std::set<std::string> waitingIds;
        std::set<std::string> waitingNames;

        for (const MCMcoSeats::MCWaiting& one : Host.Waiting)
        {
            waitingNames.insert(MCMcoApi::Printable(one.Name));
            waitingIds.insert(one.ClientId);
        }

        Host.Waited.insert(waitingNames.begin(), waitingNames.end());
        std::set<std::string> waited = Host.Waited;

        for (const std::string& name : NamesOf(manager))
        {
            waited.erase(MCMcoApi::Printable(name));
        }

        const std::vector<std::string> lines =
            Host.Live ? std::vector<std::string>()
                      : MCMcoSeats::SessionLinesOf(Host.Chat, Host.ChatSeen, waitingIds, waitingNames, waited);

        for (const MCMcoChatLine& line : Host.Chat)
        {
            Host.ChatSeen = std::max(Host.ChatSeen, line.Id);
        }

        for (const std::string& line : lines)
        {
            SayInSession(game, manager, line);
        }
    }

    /// <summary>
    /// MCO's players the host's game holds places for: those waiting, then those let in and on their way
    /// (Host.Arriving), named as their seats are.
    /// </summary>
    std::vector<MCMcoSeats::MCWaiting> HeldFor()
    {
        std::vector<MCMcoSeats::MCWaiting> held = Host.Waiting;

        for (const MCMcoApi::MCRoomPlayer& seat : Host.RoomSeats)
        {
            if (Host.Arriving.contains(seat.ClientId))
            {
                held.push_back({.Name = seat.Username, .Ready = seat.Ready, .ClientId = seat.ClientId});
            }
        }

        return held;
    }

    /// <summary>The game's door holds <paramref name="places"/> for MCO's waiting players, told as that changes.</summary>
    void Reserve(MCSessionManager& manager, uint32_t places)
    {
        if (places != Host.Reserved)
        {
            Host.Reserved = places;
            manager.DirectPlay->SetReserved(places);
        }
    }

    /// <summary>
    /// SPEC-mco-hosting.md's "When MCO doesn't answer", the host's half: the room gone, its waiting players go with it,
    /// their places at the door freed and the guests told; MCO not answering said in the room's grey line once.
    /// </summary>
    void LetWaitingGo(MCMultiPlayer& game, MCSessionManager& manager)
    {
        if (Host.Waiting.empty() && Host.Reserved == 0)
        {
            return;
        }

        SDL_Log("MCO seats: the internet game's MCO room is gone; its %zu waiting players go with it%s",
                Host.Waiting.size(), Host.Unreachable ? " (MCO isn't answering)" : "");
        const bool cards = !Host.Waiting.empty();
        Host.Waiting.clear();
        Host.Held.clear();
        Reserve(manager, 0);
        TellWaiting(manager);

        if (cards && Host.Unreachable)
        {
            SayInSession(game, manager, UnreachableLine);
        }
    }

    /// <summary>
    /// What the host's tending is worked from, besides the clock, mixed into one number: MCO's room as last heard, the
    /// session's players (their ids, names and rules), what the guests said and who was removed, and the mission.
    /// </summary>
    uint64_t TendedFrom(MCMultiPlayer& game, MCSessionManager& manager, std::string_view mission)
    {
        uint64_t mixed = Host.Revision;
        const auto mix = [&](uint64_t value) { mixed = (mixed ^ value) * MixPrime; };

        for (const std::shared_ptr<MCFidpPlayer>& player : manager.GetPlayers(nullptr))
        {
            if (player != nullptr)
            {
                mix(player->Id);
                mix(std::hash<std::string>{}(player->Name));
            }
        }

        for (const auto& [id, rules] : game.PlayerRules)
        {
            mix(id);
            mix(rules);
        }

        mix(Host.Said);
        mix(std::hash<std::string_view>{}(mission));
        return mixed;
    }

    /// <summary>
    /// Port-only (Redux HD): the MCO room kept through the host's REMATCH tied to <paramref name="internet"/>, its room
    /// hosted again: MCO's guests come in on its session's port and links; what each guest said of its seat, by its id in
    /// the match's session, is forgotten (the new session numbers its players afresh), and its door's places held anew.
    /// </summary>
    void TieKept(MCSessionManager& manager, MCInternetGame& internet)
    {
        const uint16_t port = manager.DirectPlay != nullptr ? manager.DirectPlay->HostPort() : uint16_t{0};
        SDL_Log("MCO seats: game %s hosted again for its rematch keeps its MechCommander Online room (port %u)",
                internet.Code().c_str(), port);
        Host.For = &internet;
        Host.Told.clear();
        Host.Seats.clear();
        Host.Arrived.clear();
        Host.ToldWaiting.clear();
        Host.Reserved = 0;
        Host.TendedFrom = 0;
        MCMcoRooms::Now().RetieBoth(port, internet.Carrier());
    }

    void TendHost(MCMultiPlayer& game, MCSessionManager& manager)
    {
        MCInternetGame& internet = *manager.Internet;
        const std::shared_ptr<MCFidpSession> session = manager.CurrentSession();

        if (!internet.Hosting() || internet.Code().empty() || session == nullptr)
        {
            return;
        }

        if (Host.For != &internet)
        {
            // Port-only (Redux HD): the room kept through the host's REMATCH is the room hosted again's, in its place on
            // the service (the same code): MCO's players wait on in it.
            if (Kept.has_value() && Kept->Code == internet.Code() && !Host.RoomId.empty())
            {
                TieKept(manager, internet);
            }
            else
            {
                if (Kept.has_value() && Host.Asked)
                {
                    SDL_Log("MCO seats: the room kept for game %s's rematch isn't this game's; leaving it",
                            Kept->Code.c_str());
                    MCMcoRooms::Now().LeaveBoth();
                }

                Host = {.For = &internet};
            }

            Kept.reset();
        }

        HearRoom();

        // No room (not yet asked, or gone: off for a battle, refused, MCO not answering): asked for again in the room.
        if (Host.RoomId.empty())
        {
            LetWaitingGo(game, manager);

            if (!game.InMission && (!Host.Asked || Clock::now() - Host.AskedAt >= MCMcoSeats::RehostEvery))
            {
                AskHost(manager, *session);
            }

            return;
        }

        // Port-only (Redux HD): worked again only as something it's worked from changes, or every TendEvery for its
        // waits; not every menu frame (its chat's walk and the names' copies).
        const std::shared_ptr<MCLogistics> logistics = GlobalLog();
        const std::string_view mission =
            logistics != nullptr && logistics->Room.Made() ? std::string_view(logistics->Room.MissionName) : "";

        const uint64_t from = TendedFrom(game, manager, mission);

        if (from == Host.TendedFrom && Clock::now() < Host.TendAt)
        {
            return;
        }

        Host.TendedFrom = from;
        Host.TendAt = Clock::now() + TendEvery;

        // A guest gone takes its seat with it.
        std::erase_if(Host.Told, [&](const auto& told) { return !InSession(manager, told.first); });
        std::erase_if(Host.Seats, [&](const auto& seat) { return !InSession(manager, seat.first); });
        TellGuests(game, manager);

        // Port-only (Redux HD): in the session by MCO id: a guest's seat as its word and the room have it, an MCO
        // player let in (named as its account; its seat as known when it came, else one of those of its name); a guest's
        // on its way by its MCO name, for AnswerWait at most.
        MCKnownSeats known = KnownSeats(manager);
        NoteArrivals(manager, known);
        std::set<std::string> inSession = known.Seats;
        std::set<std::string> joining;
        const Clock::time_point heardAt = Clock::now();

        for (const uint32_t guest : GuestsOf(manager))
        {
            const auto arrived = Host.Arrived.find(guest);

            if (known.Guests.contains(guest) || (arrived != Host.Arrived.end() && !arrived->second.empty()))
            {
                continue;
            }

            const std::shared_ptr<MCFidpPlayer> player = manager.GetPlayer(guest);

            if (player == nullptr)
            {
                continue;
            }

            if (const std::optional<std::string> letIn = LetInSeat(manager, guest, inSession))
            {
                inSession.insert(*letIn);
                continue;
            }

            const auto told = Host.Told.find(guest);
            const auto said = Host.Seats.find(guest);

            if (told != Host.Told.end() && told->second.first == Host.RoomId &&
                heardAt - told->second.second < MCMcoSeats::AnswerWait &&
                (said == Host.Seats.end() || said->second.Seat == MCMcoSeats::MCSeat::Asked))
            {
                joining.insert(MCMcoRooms::GuestName(player->Name));
            }
        }

        // Port-only (Redux HD): with MCO's match over, those let in are only those still in the game; one whose game left
        // waits again as any MCO player.
        if (!Host.Live)
        {
            std::erase_if(Host.LetIn, [&](const std::string& id) { return !inSession.contains(id); });
            std::erase_if(Host.LetInSeats,
                          [&](const MCMcoApi::MCRoomPlayer& seat) { return !Host.LetIn.contains(seat.ClientId); });
        }

        // A removed player back in the room is taken out again (once a poll), and never waits.
        const Clock::time_point now = Clock::now();
        std::erase_if(KeptOut,
                      [&](const MCMcoSeats::MCKeptOut& kept) { return now - kept.At >= MCRemove::KeptOutFor; });
        const std::vector<std::string> kicks = MCMcoSeats::KeptOutSeats(Host.RoomSeats, KeptOut);

        for (const std::string& clientId : kicks)
        {
            if (const auto kicked = Host.Kicked.find(clientId);
                kicked == Host.Kicked.end() || kicked->second != Host.Revision)
            {
                Host.Kicked[clientId] = Host.Revision;
                MCMcoRooms::Now().Kick(clientId);
            }
        }

        std::vector<MCMcoApi::MCRoomPlayer> seats;
        std::ranges::copy_if(Host.RoomSeats, std::back_inserter(seats), [&](const MCMcoApi::MCRoomPlayer& seat)
                             { return std::ranges::find(kicks, seat.ClientId) == kicks.end(); });

        // Port-only (Redux HD): those let in hold their places until their games join, they leave MCO's room, or
        // ArriveWait passes; none of them come (the wait over, or all gone from MCO's room), and the match is called off,
        // their places held until it is. The LET IN is followed apart from its places (Host.LetInUnderWay): with them
        // all gone before the wait, it's called off then, not left on with no one waiting and no LET IN.
        if (Host.LetInUnderWay && !Host.CallingOff)
        {
            std::set<std::string> arriving =
                MCMcoSeats::ArrivingIn(Host.Arriving, inSession, Host.RoomSeats, Host.LetInAt, heardAt);
            const bool noneCame =
                std::ranges::none_of(Host.LetIn, [&](const std::string& id) { return inSession.contains(id); });

            if (arriving.empty() && noneCame)
            {
                // LET IN said to have failed while one it let in is still in MCO's room, waiting again.
                const bool stayed = std::ranges::any_of(Host.RoomSeats, [&](const MCMcoApi::MCRoomPlayer& seat)
                                                        { return Host.Arriving.contains(seat.ClientId); });
                const std::string why = stayed ? std::format("{} s passed", MCMcoSeats::ArriveWait.count())
                                               : std::string("all left MCO's room");
                SDL_Log(
                    "MCO seats: none of the %zu MCO players let in joined game %s (%s); its MCO match is called off",
                    Host.Arriving.size(), internet.Code().c_str(), why.c_str());
                Host.CallingOff = true;
                MCMcoRooms::Now().CallOffBoth(stayed);
            }
            else
            {
                Host.Arriving = std::move(arriving);
                // All those let in come or gone, one at least come: the LET IN is done.
                Host.LetInUnderWay = !Host.Arriving.empty();
            }
        }

        // After LET IN no one waits: an MCO player whose game closed waits for the next match, its place not held.
        // Port-only (Redux HD): those the places are held for kept for our list's room, worked out once a tending.
        Host.Waiting =
            Host.Live ? std::vector<MCMcoSeats::MCWaiting>() : MCMcoSeats::WaitingIn(seats, inSession, joining);
        Host.Held = HeldFor();
        Reserve(manager, static_cast<uint32_t>(Host.Held.size()));
        TellWaiting(manager);
        BringChatIn(game, manager);

        // The mission picked is the room's description; MCO takes no more players than the game has room for.
        const int32_t most = MCMcoSeats::RoomMost(static_cast<int32_t>(session->SessionDesc.dwMaxPlayers),
                                                  Unseated(game, manager), Host.RoomSeats.size());

        if (const std::pair<std::string, int32_t> described{std::string(mission), most}; Host.Described != described)
        {
            Host.Described = described;
            MCMcoRooms::Now().Describe(std::string(mission), most);
        }
    }

    /// <summary>The host told this guest's seat, when it isn't what it last told.</summary>
    void TellSeat(MCSessionManager& manager, const MCMcoSeats::MCSeatSaid& said)
    {
        if (Guest.Told != said)
        {
            MCMPMcoSeatMessage message = MCMcoSeats::SeatMessage(said);
            manager.SendPlainMessage(manager.ServerID, LinkupBytes(message));
            Guest.Told = said;
        }
    }

    /// <summary>
    /// The room the host named sat in once it's due (MCMcoSeats::MCRoomsNamed), the seat it sat in let go first; the
    /// host told it's asked for.
    /// </summary>
    void SitWhenDue(MCSessionManager& manager)
    {
        std::optional<MCMcoSeats::MCRoomSaid> due = Guest.Rooms.Due(MCMcoSeats::HostsOn(), Clock::now());

        if (!due.has_value())
        {
            return;
        }

        MCMcoRooms& mco = MCMcoRooms::Now();

        if (!Guest.RoomId.empty())
        {
            mco.Unsit();
        }

        Guest.RoomId = due->RoomId;
        Guest.Told.reset();
        Guest.Waiting.clear();
        Guest.Revision = 0;
        TellSeat(manager, {.Seat = MCMcoSeats::MCSeat::Asked});
        // The player's name for its MCO guest, should INTERNET never have opened MCO's lobby (its rooms switched off).
        const std::shared_ptr<MCFidpPlayer> me = manager.GetPlayer(manager.MyPlayerID);
        mco.Sit(std::move(due->RoomId), std::move(due->Name), due->MaxPlayers, std::move(due->Password),
                me != nullptr ? me->Name : std::string());
    }

    void TendGuest(MCSessionManager& manager)
    {
        SitWhenDue(manager);

        if (Guest.RoomId.empty())
        {
            return;
        }

        MCMcoRooms& mco = MCMcoRooms::Now();
        const uint64_t revision = mco.Revision();

        if (revision == Guest.Revision)
        {
            return;
        }

        Guest.Revision = revision;
        const MCMcoSeen seen = mco.Seen();

        // Told once MCO has answered for this room, and again if the seat goes.
        if (seen.SeatRoom != Guest.RoomId)
        {
            return;
        }

        TellSeat(manager, seen.Seated
                              ? MCMcoSeats::MCSeatSaid{.Seat = MCMcoSeats::MCSeat::Taken, .ClientId = seen.ClientId}
                              : MCMcoSeats::MCSeatSaid{});
    }

    /// <summary>The game whose internet game is tended, with MCO in it; none otherwise.</summary>
    std::shared_ptr<MCMultiPlayer> InternetGame()
    {
        std::shared_ptr<MCMultiPlayer> game = MultiPlayer();
        return game != nullptr && game->SessionManager != nullptr && game->SessionManager->Internet != nullptr &&
                       MCMcoRooms::Available()
                   ? game
                   : nullptr;
    }
}

void MCMcoSeats::Frame()
{
    // Port-only (Redux HD): a room kept for a rematch that no room hosted again took in time (its reopening failed) is
    // left.
    if (Kept.has_value() && Clock::now() >= Kept->Until)
    {
        SDL_Log("MCO seats: game %s's room wasn't hosted again in time for its rematch; leaving its MCO room",
                Kept->Code.c_str());
        Ended();
    }

    const std::shared_ptr<MCMultiPlayer> game = InternetGame();

    if (game == nullptr)
    {
        return;
    }

    if (MCSessionManager& manager = *game->SessionManager; manager.IsHost)
    {
        TendHost(*game, manager);
    }
    else
    {
        TendGuest(manager);
    }
}

void MCMcoSeats::FillRoom(MCServiceRoom& room)
{
    if (Host.RoomId.empty())
    {
        return;
    }

    room.Mco = Host.RoomId;
    room.Players = RoomPlayers(std::move(room.Players), Host.Held, room.Max);
}

std::vector<std::string> MCMcoSeats::RoomPlayers(std::vector<std::string> players,
                                                 const std::vector<MCWaiting>& waiting, int32_t most)
{
    // Never more than the room's most: the service refuses such a room, ending the game. The door holds the waiting
    // players' places, so only a join meanwhile overfills it.
    for (const MCWaiting& one : waiting)
    {
        if (std::cmp_greater_equal(players.size(), most))
        {
            break;
        }

        players.push_back(one.Name);
    }

    return players;
}

void MCMcoSeats::HostSaidRoom(uint32_t fromId, std::span<const uint8_t> bytes)
{
    const std::shared_ptr<MCMultiPlayer> game = MultiPlayer();

    if (game == nullptr || game->SessionManager == nullptr || game->SessionManager->Internet == nullptr ||
        game->SessionManager->IsHost || fromId != game->SessionManager->ServerID)
    {
        return;
    }

    MCSessionManager& manager = *game->SessionManager;
    std::optional<MCRoomSaid> said = RoomSaidIn(bytes);

    if (!said.has_value() || !MCMcoRooms::Available())
    {
        if (!said.has_value())
        {
            SDL_Log("MCO seats: the host's word of its MCO room isn't one; no seat taken");
        }

        TellSeat(manager, {});
        return;
    }

    // Port-only (Redux HD): sat in as it's due (MCRoomsNamed), a host's word never asking MCO for seat after seat, and
    // none while the switch's hosts part is off.
    switch (Guest.Rooms.Named(fromId, std::move(*said), Guest.RoomId, HostsOn()))
    {
        case MCRoomsNamed::MCNamed::Off:
        {
            if (Guest.Told != MCSeatSaid{})
            {
                SDL_Log("MCO seats: no seat in the host's MCO room: the service's switch has hosting there off");
            }

            TellSeat(manager, {});
            return;
        }
        case MCRoomsNamed::MCNamed::Sitting:
        {
            // The same room from a new host (the game rolled over, its MCO room handed on with it): the seat told to it
            // again.
            Guest.Told.reset();
            Guest.Revision = 0;
            return;
        }
        case MCRoomsNamed::MCNamed::Kept:
        {
            SitWhenDue(manager);
            return;
        }
    }
}

void MCMcoSeats::GuestSaidSeat(uint32_t fromId, std::span<const uint8_t> bytes)
{
    const std::shared_ptr<MCMultiPlayer> game = InternetGame();
    const std::optional<MCSeatSaid> seat = SeatSaidIn(bytes);

    if (game == nullptr || !game->SessionManager->IsHost || Host.RoomId.empty())
    {
        return;
    }

    if (!seat.has_value())
    {
        SDL_Log("MCO seats: player %u's word of its seat isn't one; it's taken as none", fromId);
    }

    Host.Seats[fromId] = seat.value_or(MCSeatSaid{});
    Host.Said++;
}

void MCMcoSeats::Ended()
{
    // Port-only (Redux HD): the host's REMATCH keeps its MCO room for the room hosted again (TendHost ties it), MCO's
    // match ended. Left, MCO's players waiting in it couldn't be let into the rematch.
    if (std::exchange(KeepNext, false) && MCMcoRooms::Available() && Host.For != nullptr && !Host.RoomId.empty())
    {
        SDL_Log("MCO seats: game %s's MechCommander Online room kept for its rematch", Host.For->Code().c_str());
        Kept = MCKeptRoom{.Code = Host.For->Code(), .Until = Clock::now() + RematchKeep};
        Host.For = nullptr;
        Guest = {};
        MCMcoRooms::Now().BothMatchOver();
        return;
    }

    Kept.reset();

    if (MCMcoRooms::Available())
    {
        if (Host.Asked)
        {
            MCMcoRooms::Now().LeaveBoth();
        }

        if (!Guest.RoomId.empty())
        {
            MCMcoRooms::Now().Unsit();
        }
    }

    Host = {};
    Guest = {};
}

void MCMcoSeats::KeepForRematch()
{
    KeepNext = true;
}

bool MCMcoSeats::HoldsMcoPlayers()
{
    const std::shared_ptr<MCMultiPlayer> game = InternetGame();

    if (game == nullptr || !game->SessionManager->IsHost || Host.RoomId.empty())
    {
        return false;
    }

    // MCO's players: the seats that aren't the host's, nor its Redux HD guests' (whom the rematch tells itself).
    const std::map<uint32_t, std::string> guests = GuestSeats(*game->SessionManager);
    return std::ranges::any_of(Host.RoomSeats,
                               [&](const MCMcoApi::MCRoomPlayer& seat)
                               {
                                   return !seat.Host && std::ranges::none_of(guests, [&](const auto& guest)
                                                                             { return guest.second == seat.ClientId; });
                               });
}

void MCMcoSeats::HandOn(uint32_t successor)
{
    if (!MCMcoRooms::Available() || Host.RoomId.empty())
    {
        return;
    }

    const std::optional<std::string> seat = SeatOfGuest(successor);

    if (!seat.has_value())
    {
        SDL_Log("MCO seats: the game's new host (player %u) has no seat in its MCO room that the room lists as its "
                "alone, there since it was told the room; the room closes as this game leaves",
                successor);
        return;
    }

    SDL_Log("MCO seats: the game's MCO room goes with it to its new host (player %u)", successor);
    MCMcoRooms::Now().HandOnBoth(*seat);
}

bool MCMcoSeats::KeepOut(std::optional<uint32_t> playerId, std::string_view name, std::string_view seat)
{
    // The waiting player of the card: its seat when the card has one, else by name.
    const auto theirs = [&](const MCWaiting& waiting)
    { return seat.empty() ? waiting.Name == name : waiting.ClientId == seat; };

    // The tests' MCO: its waiting player goes.
    if (TestsMco.has_value())
    {
        const auto waiting = std::ranges::find_if(TestsMco->Waiting, theirs);

        if (waiting == TestsMco->Waiting.end())
        {
            return false;
        }

        TestsMco->Waiting.erase(waiting);
        return true;
    }

    // Port-only (Redux HD): its seat by MCO id alone: a guest's as its word and the room have it, MCO's player let in
    // (its seat as known when it came: none when MCO had let in more than one player of its name), or the waiting
    // player's card's own; never another MCO player of the same name.
    std::optional<std::string> clientId;

    if (playerId.has_value())
    {
        clientId = SeatOfGuest(*playerId);

        if (const std::shared_ptr<MCMultiPlayer> game = InternetGame(); !clientId.has_value() && game != nullptr)
        {
            MCKnownSeats known = KnownSeats(*game->SessionManager);
            NoteArrivals(*game->SessionManager, known);

            if (const auto arrived = Host.Arrived.find(*playerId);
                arrived != Host.Arrived.end() && !arrived->second.empty())
            {
                clientId = arrived->second;
            }
        }
    }
    else if (const auto waiting = std::ranges::find_if(Host.Waiting, theirs); waiting != Host.Waiting.end())
    {
        clientId = waiting->ClientId;
    }

    if (!clientId.has_value() || clientId->empty())
    {
        SDL_Log(
            "MCO seats: %.*s has no seat in the internet game's MCO room that's known as theirs; none kept out there",
            static_cast<int>(name.size()), name.data());
        return false;
    }

    KeptOut.push_back({.ClientId = *clientId, .Name = std::string(name), .At = Clock::now()});
    Host.Said++;
    const auto ofSeat = [&](const MCWaiting& one) { return one.ClientId == *clientId; };
    std::erase_if(Host.Waiting, ofSeat);
    std::erase_if(Host.Held, ofSeat);

    if (Host.RoomId.empty() || !MCMcoRooms::Available())
    {
        return false;
    }

    SDL_Log("MCO seats: %.*s removed from the internet game's MCO room", static_cast<int>(name.size()), name.data());
    Host.Kicked[*clientId] = Host.Revision;
    MCMcoRooms::Now().Kick(*clientId);
    return true;
}

std::vector<std::string> MCMcoSeats::KeptOutSeats(const std::vector<MCMcoApi::MCRoomPlayer>& seats,
                                                  const std::vector<MCKeptOut>& kept)
{
    std::vector<std::string> ids;

    for (const MCMcoApi::MCRoomPlayer& seat : seats)
    {
        // Port-only (Redux HD): by id alone, so another MCO player of the same name isn't kicked for the ten minutes.
        if (!seat.Host && std::ranges::any_of(kept, [&](const MCKeptOut& one)
                                              { return !one.ClientId.empty() && one.ClientId == seat.ClientId; }))
        {
            ids.push_back(seat.ClientId);
        }
    }

    return ids;
}

std::optional<std::string> MCMcoSeats::SeatOf(const std::map<uint32_t, MCSeatSaid>& said,
                                              const std::vector<MCMcoApi::MCRoomPlayer>& seats, uint32_t guest)
{
    const auto claim = said.find(guest);

    if (claim == said.end() || claim->second.Seat != MCSeat::Taken || claim->second.ClientId.empty())
    {
        return std::nullopt;
    }

    const std::string& clientId = claim->second.ClientId;
    const bool listed = std::ranges::any_of(seats, [&](const MCMcoApi::MCRoomPlayer& seat)
                                            { return !seat.Host && seat.ClientId == clientId; });
    const bool claimedElsewhere = std::ranges::any_of(
        said, [&](const auto& other)
        { return other.first != guest && other.second.Seat == MCSeat::Taken && other.second.ClientId == clientId; });

    if (!listed || claimedElsewhere)
    {
        return std::nullopt;
    }

    return clientId;
}

std::vector<MCMcoApi::MCRoomPlayer> MCMcoSeats::SeatsFor(const std::vector<MCMcoApi::MCRoomPlayer>& seats,
                                                         const std::map<std::string, Clock::time_point>& heard,
                                                         Clock::time_point roomFrom,
                                                         std::optional<Clock::time_point> told)
{
    std::vector<MCMcoApi::MCRoomPlayer> its;

    if (!told.has_value())
    {
        return its;
    }

    std::ranges::copy_if(seats, std::back_inserter(its),
                         [&](const MCMcoApi::MCRoomPlayer& seat)
                         {
                             const auto first = heard.find(seat.ClientId);
                             return first != heard.end() && (first->second >= *told || first->second == roomFrom);
                         });
    return its;
}

std::chrono::milliseconds MCMcoSeats::SitGap(int32_t sat)
{
    std::chrono::milliseconds gap{0};

    for (int32_t each = 0; each < sat && gap < SitGapMost; each++)
    {
        gap = each == 0 ? std::chrono::milliseconds(SitGapFirst) : gap * 2;
    }

    return std::min<std::chrono::milliseconds>(gap, SitGapMost);
}

MCMcoSeats::MCRoomsNamed::MCNamed MCMcoSeats::MCRoomsNamed::Named(uint32_t from, MCRoomSaid said,
                                                                  std::string_view sitting, bool hostsOn)
{
    if (!hostsOn)
    {
        _Kept.reset();
        return MCNamed::Off;
    }

    // A new host (the game rolled over): its first room at once.
    if (_From != from)
    {
        _From = from;
        _Sat = 0;
    }

    _Kept.reset();

    if (said.RoomId == sitting)
    {
        return MCNamed::Sitting;
    }

    _Kept = std::move(said);
    return MCNamed::Kept;
}

std::optional<MCMcoSeats::MCRoomSaid> MCMcoSeats::MCRoomsNamed::Due(bool hostsOn, Clock::time_point now)
{
    if (!hostsOn)
    {
        _Kept.reset();
        return std::nullopt;
    }

    if (!_Kept.has_value() || (_Sat > 0 && now - _SatAt < SitGap(_Sat)))
    {
        return std::nullopt;
    }

    _Sat++;
    _SatAt = now;
    std::optional<MCRoomSaid> due = std::move(_Kept);
    _Kept.reset();
    return due;
}

std::vector<MCMcoSeats::MCWaiting> MCMcoSeats::Waiting()
{
    if (TestsMco.has_value())
    {
        return TestsMco->Waiting;
    }

    const std::shared_ptr<MCMultiPlayer> game = InternetGame();

    if (game == nullptr)
    {
        return {};
    }

    return game->SessionManager->IsHost ? Host.Waiting : Guest.Waiting;
}

void MCMcoSeats::HostSaidWaiting(uint32_t fromId, std::span<const uint8_t> bytes)
{
    const std::shared_ptr<MCMultiPlayer> game = InternetGame();

    if (game == nullptr || game->SessionManager->IsHost || fromId != game->SessionManager->ServerID)
    {
        return;
    }

    if (std::optional<std::vector<MCWaiting>> waiting = WaitingSaidIn(bytes))
    {
        Guest.Waiting = std::move(*waiting);
    }
    else
    {
        SDL_Log("MCO seats: the host's word of who waits in its MCO room isn't one; it's left as it was");
    }
}

void MCMcoSeats::Said(std::string_view text)
{
    const std::shared_ptr<MCMultiPlayer> game = InternetGame();

    // Port-only (hotfix 0.8.1; the tester's note): no internet game, but a match MCO's room started
    // (MCMcoRooms::InMatch), in its room before GO: the line is said in MCO's room too, from this game's seat there,
    // as MCO's launcher's chat says it, where a base Redux host on its READY ROOM (no chat) reads it. Each game says
    // only its own lines; MCO's room's lines aren't brought back into the match (but once, at its start:
    // CarryRoomChat).
    if (const std::shared_ptr<MCMultiPlayer> match = MultiPlayer();
        game == nullptr && match != nullptr && !match->InMission && !match->PrepareScenarioReceived &&
        MCMcoRooms::Available() && MCMcoRooms::InMatch())
    {
        MCMcoRooms::Now().Say(std::string(text));
        return;
    }

    // In the room only: a battle's chat stays in the game.
    if (game == nullptr || game->InMission || game->PrepareScenarioReceived)
    {
        return;
    }

    if (game->SessionManager->IsHost ? !Host.RoomId.empty() : !Guest.RoomId.empty())
    {
        MCMcoRooms::Now().SayBoth(std::string(text));
    }
}

void MCMcoSeats::HostSaidChat(uint32_t fromId, std::span<const uint8_t> bytes)
{
    const std::shared_ptr<MCMultiPlayer> game = InternetGame();
    const std::shared_ptr<MCLogistics> logistics = GlobalLog();

    if (game == nullptr || game->SessionManager->IsHost || fromId != game->SessionManager->ServerID ||
        logistics == nullptr || logistics->Chat == nullptr)
    {
        return;
    }

    if (const std::optional<std::string> line = ChatSaidIn(bytes))
    {
        logistics->Chat->AddMcoLine(*line);
    }
    else
    {
        SDL_Log("MCO seats: the host's line from its MCO room isn't one; it's left out");
    }
}

std::vector<std::string> MCMcoSeats::SessionLinesOf(std::span<const MCMcoChatLine> chat, int64_t after,
                                                    const std::set<std::string>& waitingIds,
                                                    const std::set<std::string>& waitingNames,
                                                    const std::set<std::string>& waited)
{
    std::vector<std::string> lines;

    for (const MCMcoChatLine& line : chat)
    {
        // Those looked at already, and the player's own line on its way (no id yet).
        if (line.Id <= after)
        {
            continue;
        }

        if (line.Event.empty())
        {
            // A waiting player's line; a picture's is said as what it was, its sayer named in it.
            if (waitingIds.contains(line.SenderId))
            {
                lines.push_back(SaidAs(line));
            }
        }
        else if (line.Event == JoinedEvent)
        {
            if (waitingNames.contains(line.About))
            {
                lines.push_back(std::format(JoinedFormat, line.About));
            }
        }
        else if (std::ranges::find(GoneEvents, std::string_view(line.Event)) != GoneEvents.end() &&
                 waited.contains(line.About))
        {
            lines.push_back(std::format(LeftFormat, line.About));
        }
    }

    return lines;
}

std::vector<std::string> MCMcoSeats::RoomLinesOf(std::span<const MCMcoChatLine> chat)
{
    std::vector<std::string> lines;

    for (const MCMcoChatLine& line : chat)
    {
        lines.push_back(SaidAs(line));
    }

    return lines;
}

MCMPMcoChatMessage MCMcoSeats::ChatMessage(std::string_view line)
{
    MCMPMcoChatMessage message{};
    message.Header = PlainHeader(MCMPMessageType::McoChat);
    Put(message.Line, line);
    return message;
}

std::optional<std::string> MCMcoSeats::ChatSaidIn(std::span<const uint8_t> bytes)
{
    if (bytes.size() < sizeof(MCMPMcoChatMessage))
    {
        return std::nullopt;
    }

    std::optional<std::string> line = Got(ReadLinkupMessage<MCMPMcoChatMessage>(bytes).Line);

    // A line as the chat holds it: some text, none of the chat's codes.
    if (!line || line->empty() || line->find(ChatCode) != std::string::npos)
    {
        return std::nullopt;
    }

    return line;
}

void MCMcoSeats::LetIn()
{
    if (TestsMco.has_value())
    {
        TestsMco->LetIns++;
        TestsMco->Failed = TestsMco->Fails;
        return;
    }

    if (const std::shared_ptr<MCMultiPlayer> game = InternetGame();
        game != nullptr && game->SessionManager->IsHost && !Host.RoomId.empty())
    {
        MCMcoRooms::Now().StartBoth(false);
    }
}

std::optional<std::string> MCMcoSeats::JoinName(uint32_t ip)
{
    const std::shared_ptr<MCMultiPlayer> game = InternetGame();

    if (game == nullptr || !game->SessionManager->IsHost)
    {
        return std::nullopt;
    }

    // MCO's relay brings a game our service doesn't know: its link names no guest.
    const std::optional<std::string> guest = game->SessionManager->Internet->GuestAt(ip);

    if (!guest.has_value() || !guest->empty())
    {
        return std::nullopt;
    }

    std::string name = MCMcoRooms::Now().SessionName();
    return name.empty() ? std::nullopt : std::optional(std::move(name));
}

bool MCMcoSeats::Admitting()
{
    if (TestsMco.has_value())
    {
        return false;
    }

    const std::shared_ptr<MCMultiPlayer> game = InternetGame();
    return game != nullptr && game->SessionManager->IsHost && !Host.Arriving.empty();
}

bool MCMcoSeats::LetInFailed()
{
    if (TestsMco.has_value())
    {
        return TestsMco->Failed;
    }

    // MCO's refusal stays until its next ask, and LET IN's ask clears it at once (MCMcoRooms::StartBoth). Port-only
    // (Redux HD): the refusal alone read, as the room asks each frame.
    const std::shared_ptr<MCMultiPlayer> game = InternetGame();
    return game != nullptr && game->SessionManager->IsHost &&
           MCMcoRooms::Now().Refusal() == MCMcoRooms::LetInFailedText;
}

void MCMcoSeats::MatchStarts()
{
    if (const std::shared_ptr<MCMultiPlayer> game = InternetGame();
        game != nullptr && game->SessionManager->IsHost && !Host.RoomId.empty())
    {
        MCMcoRooms::Now().StartBoth(true);
    }
}

void MCMcoSeats::MatchOver()
{
    if (const std::shared_ptr<MCMultiPlayer> game = InternetGame();
        game != nullptr && game->SessionManager->IsHost && Host.Asked)
    {
        MCMcoRooms::Now().BothMatchOver();
    }
}

void MCMcoSeats::SetHostsOn(bool on)
{
    HostsSwitch = on;
}

bool MCMcoSeats::HostsOn()
{
    return HostsSwitch;
}

MCMPMcoRoomMessage MCMcoSeats::RoomMessage(const MCRoomSaid& said)
{
    MCMPMcoRoomMessage message{};
    message.Header = PlainHeader(MCMPMessageType::McoRoom);
    Put(message.RoomId, said.RoomId);
    Put(message.Name, said.Name);
    Put(message.Password, said.Password);
    message.MaxPlayers = static_cast<int8_t>(std::clamp(said.MaxPlayers, MCMcoApi::MatchFewest, MCMcoApi::RoomMost));
    return message;
}

std::optional<MCMcoSeats::MCRoomSaid> MCMcoSeats::RoomSaidIn(std::span<const uint8_t> bytes)
{
    if (bytes.size() < sizeof(MCMPMcoRoomMessage))
    {
        return std::nullopt;
    }

    const auto message = ReadLinkupMessage<MCMPMcoRoomMessage>(bytes);
    std::optional<std::string> roomId = Got(message.RoomId);
    std::optional<std::string> name = Got(message.Name);
    std::optional<std::string> password = Got(message.Password);

    if (!roomId || !MCMcoApi::IsHex(*roomId, MCMcoApi::ClientIdDigits) || !name || name->empty() || !password ||
        message.MaxPlayers < MCMcoApi::MatchFewest || message.MaxPlayers > MCMcoApi::RoomMost)
    {
        return std::nullopt;
    }

    return MCRoomSaid{.RoomId = std::move(*roomId),
                      .Name = std::move(*name),
                      .Password = std::move(*password),
                      .MaxPlayers = message.MaxPlayers};
}

MCMPMcoSeatMessage MCMcoSeats::SeatMessage(const MCSeatSaid& said)
{
    MCMPMcoSeatMessage message{};
    message.Header = PlainHeader(MCMPMessageType::McoSeat);
    message.Seat = std::to_underlying(said.Seat);
    Put(message.ClientId, said.Seat == MCSeat::Taken ? std::string_view(said.ClientId) : std::string_view());
    return message;
}

std::optional<MCMcoSeats::MCSeatSaid> MCMcoSeats::SeatSaidIn(std::span<const uint8_t> bytes)
{
    if (bytes.size() < sizeof(MCMPMcoSeatMessage))
    {
        return std::nullopt;
    }

    const auto message = ReadLinkupMessage<MCMPMcoSeatMessage>(bytes);
    std::optional<std::string> clientId = Got(message.ClientId);
    const auto seat = static_cast<MCSeat>(message.Seat);
    const bool taken = seat == MCSeat::Taken;

    if (message.Seat > std::to_underlying(MCSeat::Taken) || !clientId ||
        taken != MCMcoApi::IsHex(*clientId, MCMcoApi::ClientIdDigits) || (!taken && !clientId->empty()))
    {
        return std::nullopt;
    }

    return MCSeatSaid{.Seat = seat, .ClientId = std::move(*clientId)};
}

bool MCMcoSeats::HasNoSeat(const MCGuestSeat& guest, Clock::time_point now)
{
    if (!guest.Rules.has_value())
    {
        return false;
    }

    if (!ReduxHd(*guest.Rules))
    {
        return true;
    }

    if (guest.Said.has_value())
    {
        return *guest.Said == MCSeat::None;
    }

    return guest.Told.has_value() && now - *guest.Told >= AnswerWait;
}

int32_t MCMcoSeats::RoomMost(int32_t gameMost, size_t unseated, size_t seatsTaken)
{
    const int32_t open = gameMost - static_cast<int32_t>(std::min<size_t>(unseated, MCMcoApi::RoomMost));
    return MCMcoApi::MatchCapacity(
        std::max(open, static_cast<int32_t>(std::min<size_t>(seatsTaken, MCMcoApi::RoomMost))));
}

std::vector<MCMcoSeats::MCWaiting> MCMcoSeats::WaitingIn(const std::vector<MCMcoApi::MCRoomPlayer>& seats,
                                                         const std::set<std::string>& inSession,
                                                         const std::set<std::string>& joining)
{
    std::vector<MCWaiting> waiting;

    for (const MCMcoApi::MCRoomPlayer& seat : seats)
    {
        if (!seat.Host && !inSession.contains(seat.ClientId) && !joining.contains(seat.Username))
        {
            waiting.push_back({.Name = seat.Username, .Ready = seat.Ready, .ClientId = seat.ClientId});
        }
    }

    return waiting;
}

std::set<std::string> MCMcoSeats::ArrivingIn(const std::set<std::string>& arriving,
                                             const std::set<std::string>& inSession,
                                             const std::vector<MCMcoApi::MCRoomPlayer>& seats,
                                             std::chrono::steady_clock::time_point since,
                                             std::chrono::steady_clock::time_point now)
{
    std::set<std::string> still;

    if (now - since >= ArriveWait)
    {
        return still;
    }

    for (const std::string& id : arriving)
    {
        if (!inSession.contains(id) && std::ranges::any_of(seats, [&](const MCMcoApi::MCRoomPlayer& seat)
                                                           { return !seat.Host && seat.ClientId == id; }))
        {
            still.insert(id);
        }
    }

    return still;
}

MCMcoSeats::MCArrival MCMcoSeats::ArrivedAs(const std::vector<MCMcoApi::MCRoomPlayer>& seats,
                                            const std::set<std::string>& letIn, const std::set<std::string>& taken,
                                            std::string_view name)
{
    MCArrival arrival;

    for (const MCMcoApi::MCRoomPlayer& seat : seats)
    {
        if (seat.Host || !letIn.contains(seat.ClientId) || taken.contains(seat.ClientId) || seat.Username != name)
        {
            continue;
        }

        if (!arrival.Seat.empty())
        {
            return {.Ambiguous = true};
        }

        arrival.Seat = seat.ClientId;
    }

    return arrival;
}

MCMPMcoWaitingMessage MCMcoSeats::WaitingMessage(const std::vector<MCWaiting>& waiting)
{
    MCMPMcoWaitingMessage message{};
    message.Header = PlainHeader(MCMPMessageType::McoWaiting);
    message.Count = static_cast<uint8_t>(std::min(waiting.size(), message.Players.size()));

    for (size_t i = 0; i < message.Count; ++i)
    {
        Put(message.Players[i].Name, waiting[i].Name);
        message.Players[i].Ready = waiting[i].Ready ? 1 : 0;
    }

    return message;
}

std::optional<std::vector<MCMcoSeats::MCWaiting>> MCMcoSeats::WaitingSaidIn(std::span<const uint8_t> bytes)
{
    if (bytes.size() < sizeof(MCMPMcoWaitingMessage))
    {
        return std::nullopt;
    }

    const auto message = ReadLinkupMessage<MCMPMcoWaitingMessage>(bytes);

    if (message.Count > message.Players.size())
    {
        return std::nullopt;
    }

    std::vector<MCWaiting> waiting;

    for (size_t i = 0; i < message.Count; ++i)
    {
        std::optional<std::string> name = Got(message.Players[i].Name);

        if (!name || name->empty() || message.Players[i].Ready > 1)
        {
            return std::nullopt;
        }

        waiting.push_back({.Name = std::move(*name), .Ready = message.Players[i].Ready == 1});
    }

    return waiting;
}

void MCMcoSeats::SetWaitingForTests(std::optional<std::vector<MCWaiting>> waiting)
{
    if (!waiting.has_value())
    {
        TestsMco.reset();
        return;
    }

    if (!TestsMco.has_value())
    {
        TestsMco.emplace();
    }

    TestsMco->Waiting = std::move(*waiting);
}

void MCMcoSeats::FailLetInForTests(bool fail)
{
    if (!TestsMco.has_value())
    {
        TestsMco.emplace();
    }

    TestsMco->Fails = fail;
}

int32_t MCMcoSeats::LetInsForTests()
{
    return TestsMco.has_value() ? TestsMco->LetIns : 0;
}
