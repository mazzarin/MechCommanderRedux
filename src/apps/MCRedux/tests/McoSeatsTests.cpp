#include "stdafx.h"
#include "MCTest.h"
#include "logistics/MCLogChat.h"
#include "network/MCMcoSeats.h"
#include "network/MCMultiPlayer.h"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <map>
#include <set>

#include <string>
#include <vector>

// Port-only (Redux HD; SPEC-mco-hosting.md, "Seats"): what an internet game's host and guests say of its MCO room.

namespace
{
    const std::string RoomId = "0123456789abcdef0123456789abcdef";
    const std::string ClientId = "fedcba9876543210fedcba9876543210";
}

TEST_CASE("mco seats: the host's word of its MCO room reaches the guest whole, and nothing else is taken for one")
{
    const MCMcoSeats::MCRoomSaid said{.RoomId = RoomId, .Name = "Steel Rain", .Password = "K7QF", .MaxPlayers = 6};
    MCMPMcoRoomMessage message = MCMcoSeats::RoomMessage(said);
    CHECK(MCMcoSeats::RoomSaidIn(LinkupBytes(message)) == std::optional(said));

    // A long name is cut to the service's game names (24 characters); a public game has no password.
    MCMPMcoRoomMessage longer =
        MCMcoSeats::RoomMessage({.RoomId = RoomId, .Name = std::string(40, 'A'), .Password = {}, .MaxPlayers = 4});
    const std::optional<MCMcoSeats::MCRoomSaid> cut = MCMcoSeats::RoomSaidIn(LinkupBytes(longer));
    REQUIRE(cut.has_value());
    CHECK_EQ(cut->Name, std::string(24, 'A'));
    CHECK(cut->Password.empty());

    // Not an MCO room's id, no name, or a room's size MCO doesn't take; too short.
    MCMPMcoRoomMessage bad = message;
    bad.RoomId[3] = 'x';
    CHECK(!MCMcoSeats::RoomSaidIn(LinkupBytes(bad)).has_value());
    bad = message;
    bad.Name.fill('\0');
    CHECK(!MCMcoSeats::RoomSaidIn(LinkupBytes(bad)).has_value());
    bad = message;
    bad.Name.fill('A');
    CHECK(!MCMcoSeats::RoomSaidIn(LinkupBytes(bad)).has_value());
    bad = message;
    bad.MaxPlayers = 7;
    CHECK(!MCMcoSeats::RoomSaidIn(LinkupBytes(bad)).has_value());
    CHECK(!MCMcoSeats::RoomSaidIn(LinkupBytes(message, sizeof(message) - 1)).has_value());
}

TEST_CASE("mco seats: a guest's seat reaches the host as asked, taken with its MCO id, or none")
{
    using MCMcoSeats::MCSeat;
    using MCMcoSeats::MCSeatSaid;

    for (const MCSeatSaid& said : {MCSeatSaid{.Seat = MCSeat::Asked}, MCSeatSaid{.Seat = MCSeat::None},
                                   MCSeatSaid{.Seat = MCSeat::Taken, .ClientId = ClientId}})
    {
        MCMPMcoSeatMessage message = MCMcoSeats::SeatMessage(said);
        CHECK(MCMcoSeats::SeatSaidIn(LinkupBytes(message)) == std::optional(said));
    }

    // A seat taken without an MCO id, or with one that isn't; a seat MCO doesn't name; too short.
    MCMPMcoSeatMessage bad = MCMcoSeats::SeatMessage({.Seat = MCSeat::Taken, .ClientId = "not an id"});
    CHECK(!MCMcoSeats::SeatSaidIn(LinkupBytes(bad)).has_value());
    bad = MCMcoSeats::SeatMessage({.Seat = MCSeat::Taken});
    CHECK(!MCMcoSeats::SeatSaidIn(LinkupBytes(bad)).has_value());
    bad.Seat = 3;
    CHECK(!MCMcoSeats::SeatSaidIn(LinkupBytes(bad)).has_value());
    MCMPMcoSeatMessage asked = MCMcoSeats::SeatMessage({.Seat = MCSeat::Asked});
    CHECK(!MCMcoSeats::SeatSaidIn(LinkupBytes(asked, sizeof(asked) - 1)).has_value());
}

TEST_CASE("mco seats: a guest has no seat when its build isn't Redux HD's, it stays silent past the wait, or MCO gave "
          "it none")
{
    using MCMcoSeats::MCSeat;
    const auto told = std::chrono::steady_clock::now();
    const auto later = told + MCMcoSeats::AnswerWait;
    constexpr uint32_t reduxHd = MCMatchRule::Supported;
    constexpr uint32_t upstream = MCMatchRule::Supported & ~MCMatchRule::Rematch;

    // Not yet heard from: its place kept.
    CHECK(!MCMcoSeats::HasNoSeat({}, later));
    CHECK(MCMcoSeats::HasNoSeat({.Rules = upstream}, told));
    // Told the room: kept until the wait is up; an earlier Redux HD build never answers.
    CHECK(!MCMcoSeats::HasNoSeat({.Rules = reduxHd}, later));
    CHECK(!MCMcoSeats::HasNoSeat({.Rules = reduxHd, .Told = told}, told));
    CHECK(MCMcoSeats::HasNoSeat({.Rules = reduxHd, .Told = told}, later));
    // Asked and waiting on MCO, or seated: kept however long; given none: not.
    CHECK(!MCMcoSeats::HasNoSeat({.Rules = reduxHd, .Told = told, .Said = MCSeat::Asked}, later));
    CHECK(!MCMcoSeats::HasNoSeat({.Rules = reduxHd, .Told = told, .Said = MCSeat::Taken}, later));
    CHECK(MCMcoSeats::HasNoSeat({.Rules = reduxHd, .Told = told, .Said = MCSeat::None}, told));
}

TEST_CASE("mco seats: MCO's room takes no more players than the game has room for, and never fewer than it seats")
{
    // A 6-player game with every guest seated, then two without a seat.
    CHECK_EQ(MCMcoSeats::RoomMost(6, 0, 3), 6);
    CHECK_EQ(MCMcoSeats::RoomMost(6, 2, 3), 4);
    // Never below the seats taken, nor MCO's fewest.
    CHECK_EQ(MCMcoSeats::RoomMost(4, 3, 3), 3);
    CHECK_EQ(MCMcoSeats::RoomMost(2, 2, 1), 2);
}

/// <summary>
/// Port-only (Redux HD): who waits goes by MCO ids, so a player in the game who shares a waiting MCO player's name never
/// hides them (a guest's seat by its name only while it's on its way, its word not yet come).
/// </summary>
TEST_CASE("mco seats: MCO's waiting players are the room's seats that aren't the host's or in the game, by MCO id")
{
    const std::vector<MCMcoApi::MCRoomPlayer> seats{
        {.ClientId = "a", .Username = "ANN", .Ready = true, .Host = true},
        {.ClientId = "b", .Username = "BOB", .Ready = true},
        {.ClientId = "c", .Username = "CLANNER", .Ready = false},
    };

    using MCMcoSeats::MCWaiting;
    const std::vector<MCWaiting> clanner{{.Name = "CLANNER", .Ready = false, .ClientId = "c"}};
    CHECK((MCMcoSeats::WaitingIn(seats, {"b"}, {}) == clanner));
    CHECK((MCMcoSeats::WaitingIn(seats, {"b", "c"}, {}).empty()));
    // A guest on its way: a seat of its MCO name waits only once its word has come.
    CHECK((MCMcoSeats::WaitingIn(seats, {"b"}, {"CLANNER"}).empty()));
    const std::vector<MCWaiting> both{{.Name = "BOB", .Ready = true, .ClientId = "b"},
                                      {.Name = "CLANNER", .Ready = false, .ClientId = "c"}};
    CHECK((MCMcoSeats::WaitingIn(seats, {}, {}) == both));
}

/// <summary>
/// Port-only (Redux HD; review #16): MCO's players let in keep their places, BEGIN PLANNING off, until each game joins,
/// leaves MCO's room, or MCMcoSeats::ArriveWait passes.
/// </summary>
TEST_CASE("mco seats: MCO's players let in are on their way until their games join, they leave MCO's room, or the wait "
          "passes")
{
    using Clock = std::chrono::steady_clock;
    const Clock::time_point since = Clock::now();
    const Clock::time_point soon = since + std::chrono::seconds(1);
    const std::vector<MCMcoApi::MCRoomPlayer> seats{
        {.ClientId = "a", .Username = "ANN", .Ready = true, .Host = true},
        {.ClientId = "b", .Username = "BOB", .Ready = true},
        {.ClientId = "c", .Username = "CLANNER", .Ready = true},
    };

    const std::set<std::string> letIn{"b", "c"};

    CHECK((MCMcoSeats::ArrivingIn(letIn, {}, seats, since, soon) == letIn));
    // BOB's game joined: CLANNER is still on his way.
    CHECK((MCMcoSeats::ArrivingIn(letIn, {"b"}, seats, since, soon) == std::set<std::string>{"c"}));
    // CLANNER left MCO's room: he won't come.
    CHECK((MCMcoSeats::ArrivingIn(letIn, {}, {seats[0], seats[1]}, since, soon) == std::set<std::string>{"b"}));
    // The host's seat is never on its way; past the wait, no one is.
    CHECK(MCMcoSeats::ArrivingIn({"a"}, {}, seats, since, soon).empty());
    CHECK(MCMcoSeats::ArrivingIn(letIn, {}, seats, since, since + MCMcoSeats::ArriveWait).empty());
}

/// <summary>
/// Port-only (Redux HD; review WIP 15's #2): a player come over MCO's relay is the one seat let in under its name that
/// isn't known as another's, kept from then on for REMOVE; with two let in as "Player" (MCO's name for each new guest)
/// either could be, so REMOVE kicks neither. By name alone at REMOVE, it banned the first of them from MCO's room.
/// </summary>
TEST_CASE("mco seats: a player come over MCO's relay is the seat let in under its name, never one of two alike")
{
    using MCMcoSeats::MCArrival;
    const std::vector<MCMcoApi::MCRoomPlayer> seats{
        {.ClientId = "a", .Username = "ANN", .Ready = true, .Host = true},
        {.ClientId = "b", .Username = "Player", .Ready = true},
        {.ClientId = "c", .Username = "Player", .Ready = true},
        {.ClientId = "d", .Username = "KERENSKY", .Ready = true},
    };

    const std::set<std::string> letIn{"b", "c", "d"};
    CHECK((MCMcoSeats::ArrivedAs(seats, letIn, {}, "KERENSKY") == MCArrival{.Seat = "d"}));
    // Two let in as Player: either could be the one come.
    CHECK((MCMcoSeats::ArrivedAs(seats, letIn, {}, "Player") == MCArrival{.Ambiguous = true}));
    // One known as another player's (it came first, the only Player let in then): the other is this one.
    CHECK((MCMcoSeats::ArrivedAs(seats, letIn, {"b"}, "Player") == MCArrival{.Seat = "c"}));
    // A Player waiting, not let in, is never the one come.
    CHECK((MCMcoSeats::ArrivedAs(seats, {"c", "d"}, {}, "Player") == MCArrival{.Seat = "c"}));
    // None let in under the name and free (or not yet heard as let in): none known; and never the host's seat.
    CHECK((MCMcoSeats::ArrivedAs(seats, letIn, {"b", "c"}, "Player") == MCArrival{}));
    CHECK((MCMcoSeats::ArrivedAs(seats, {}, {}, "KERENSKY") == MCArrival{}));
    CHECK((MCMcoSeats::ArrivedAs(seats, {"a", "b", "c", "d"}, {}, "ANN") == MCArrival{}));
}

/// <summary>
/// Port-only (Redux HD): a guest's word of its seat counts only for a seat that came to the room after the guest was told
/// the room, or one there as the host first heard it (a game rolled over): a modified guest can't name a waiting MCO
/// player's seat as its own, to hide them, have them kicked by its REMOVE, or be handed the room.
/// </summary>
TEST_CASE("mco seats: a guest's word of its seat counts only for a seat that came after it was told the room")
{
    using Clock = std::chrono::steady_clock;
    using MCMcoSeats::MCSeat;
    constexpr uint32_t Liar = 3;
    const Clock::time_point roomFrom = Clock::now();
    const Clock::time_point told = roomFrom + std::chrono::seconds(10);
    // ANN hosts; BOB sat as the room was first heard (a rolled-over game's guest); CLANNER waited before the guest was
    // told; DAN came after.
    const std::vector<MCMcoApi::MCRoomPlayer> seats{
        {.ClientId = "a", .Username = "ANN", .Ready = true, .Host = true},
        {.ClientId = "b", .Username = "BOB", .Ready = true},
        {.ClientId = "c", .Username = "CLANNER", .Ready = false},
        {.ClientId = "d", .Username = "DAN", .Ready = true},
    };

    const std::map<std::string, Clock::time_point> heard{{"a", roomFrom},
                                                         {"b", roomFrom},
                                                         {"c", roomFrom + std::chrono::seconds(5)},
                                                         {"d", told + std::chrono::seconds(1)}};

    const auto ids = [](const std::vector<MCMcoApi::MCRoomPlayer>& its)
    {
        std::vector<std::string> named;
        std::ranges::transform(its, std::back_inserter(named), &MCMcoApi::MCRoomPlayer::ClientId);
        return named;
    };

    const std::vector<MCMcoApi::MCRoomPlayer> its = MCMcoSeats::SeatsFor(seats, heard, roomFrom, told);
    CHECK((ids(its) == std::vector<std::string>{"a", "b", "d"}));
    CHECK(MCMcoSeats::SeatsFor(seats, heard, roomFrom, std::nullopt).empty());

    // CLANNER's seat, there before the guest was told: not taken at its word; its own, after: taken.
    CHECK(!MCMcoSeats::SeatOf({{Liar, {.Seat = MCSeat::Taken, .ClientId = "c"}}}, its, Liar).has_value());
    CHECK(MCMcoSeats::SeatOf({{Liar, {.Seat = MCSeat::Taken, .ClientId = "d"}}}, its, Liar) ==
          std::optional<std::string>("d"));
    CHECK(!MCMcoSeats::SeatOf({{Liar, {.Seat = MCSeat::Taken, .ClientId = "a"}}}, its, Liar).has_value());
}

/// <summary>
/// Port-only (Redux HD): a host naming MCO room after room (a modified game's word) has its guest sit in the first at
/// once, then only the newest, once a gap that doubles each time has passed: the guest's game never asks MCO for seat
/// after seat. A new host (the game rolled over) is heard afresh; with the switch's hosts part off, no seat at all.
/// </summary>
TEST_CASE("mco seats: a guest sits in its host's first MCO room at once, then in the newest named only after a gap "
          "that doubles, and in none with hosting off")
{
    using Clock = std::chrono::steady_clock;
    using MCMcoSeats::MCRoomsNamed;
    using Named = MCRoomsNamed::MCNamed;
    constexpr uint32_t Host = 1;
    constexpr uint32_t NextHost = 2;
    constexpr int Notices = 1000;
    const auto room = [](char digit)
    {
        return MCMcoSeats::MCRoomSaid{
            .RoomId = std::string(MCMcoApi::ClientIdDigits, digit), .Name = "Steel Rain", .MaxPlayers = 6};
    };

    CHECK_EQ(MCMcoSeats::SitGap(0), std::chrono::milliseconds(0));
    CHECK_EQ(MCMcoSeats::SitGap(1), std::chrono::milliseconds(MCMcoSeats::SitGapFirst));
    CHECK_EQ(MCMcoSeats::SitGap(2), std::chrono::milliseconds(MCMcoSeats::SitGapFirst * 2));
    CHECK_EQ(MCMcoSeats::SitGap(40), std::chrono::milliseconds(MCMcoSeats::SitGapMost));

    // The first room at once, once.
    const Clock::time_point start = Clock::now();
    MCRoomsNamed rooms;
    CHECK(rooms.Named(Host, room('a'), "", true) == Named::Kept);
    std::optional<MCMcoSeats::MCRoomSaid> due = rooms.Due(true, start);
    REQUIRE(due.has_value());
    CHECK_EQ(due->RoomId, room('a').RoomId);
    CHECK(!rooms.Due(true, start).has_value());

    // A thousand more, two rooms by turns: none until the gap, then the newest alone, once.
    for (int notice = 0; notice < Notices; notice++)
    {
        CHECK(rooms.Named(Host, room(notice % 2 == 0 ? 'b' : 'c'), room('a').RoomId, true) == Named::Kept);
    }

    CHECK(!rooms.Due(true, start + MCMcoSeats::SitGapFirst - std::chrono::milliseconds(1)).has_value());
    due = rooms.Due(true, start + MCMcoSeats::SitGapFirst);
    REQUIRE(due.has_value());
    CHECK_EQ(due->RoomId, room('c').RoomId);
    CHECK(!rooms.Due(true, start + MCMcoSeats::SitGapMost).has_value());

    // The room sat in, named again (the room handed on to a new host): its seat told again, nothing more sat in.
    CHECK(rooms.Named(Host, room('c'), room('c').RoomId, true) == Named::Sitting);
    CHECK(!rooms.Due(true, start + MCMcoSeats::SitGapMost).has_value());

    // The next waits twice as long since the last.
    const Clock::time_point second = start + MCMcoSeats::SitGapFirst;
    rooms.Named(Host, room('d'), room('c').RoomId, true);
    CHECK(!rooms.Due(true, second + MCMcoSeats::SitGapFirst).has_value());
    CHECK(rooms.Due(true, second + MCMcoSeats::SitGapFirst * 2).has_value());

    // A new host (the game rolled over): its first room at once.
    const Clock::time_point third = second + MCMcoSeats::SitGapFirst * 2;
    rooms.Named(NextHost, room('e'), room('d').RoomId, true);
    CHECK(rooms.Due(true, third).has_value());

    // Hosting off (the switch): no seat, and nothing kept for after.
    CHECK(rooms.Named(NextHost, room('f'), room('e').RoomId, false) == Named::Off);
    CHECK(!rooms.Due(true, third + std::chrono::hours(1)).has_value());
    rooms.Named(NextHost, room('f'), room('e').RoomId, true);
    CHECK(!rooms.Due(false, third + std::chrono::hours(1)).has_value());
    CHECK(!rooms.Due(true, third + std::chrono::hours(1)).has_value());
}

TEST_CASE("mco seats: our list counts MCO's waiting players in the host's room, never past its most")
{
    using MCMcoSeats::MCWaiting;
    const std::vector<MCWaiting> waiting{{.Name = "CLANNER", .Ready = true}, {.Name = "KERENSKY"}};
    const std::vector<std::string> all{"ANN", "BOB", "CLANNER", "KERENSKY"};
    CHECK((MCMcoSeats::RoomPlayers({"ANN", "BOB"}, waiting, 6) == all));
    // A join meanwhile filled the places the door held: the room the service gets is never over its most.
    const std::vector<std::string> three{"ANN", "BOB", "CLANNER"};
    CHECK((MCMcoSeats::RoomPlayers({"ANN", "BOB"}, waiting, 3) == three));
    const std::vector<std::string> full{"ANN", "BOB"};
    CHECK((MCMcoSeats::RoomPlayers({"ANN", "BOB"}, waiting, 2) == full));
    CHECK((MCMcoSeats::RoomPlayers({"ANN", "BOB"}, {}, 6) == full));
}

TEST_CASE("mco seats: a removed player's seat is kicked by its MCO id alone")
{
    const std::vector<MCMcoApi::MCRoomPlayer> seats{
        {.ClientId = "a", .Username = "ANN", .Ready = true, .Host = true},
        {.ClientId = "b", .Username = "BOB", .Ready = true},
        {.ClientId = "c", .Username = "CLANNER", .Ready = false},
    };

    using MCMcoSeats::MCKeptOut;
    const std::vector<std::string> bob{"b"};
    CHECK((MCMcoSeats::KeptOutSeats(seats, {MCKeptOut{.ClientId = "b", .Name = "ROBERT"}}) == bob));
    // Port-only (Redux HD): a name alone kicks no one (MCO names every new guest "Player").
    CHECK(MCMcoSeats::KeptOutSeats(seats, {MCKeptOut{.Name = "CLANNER"}}).empty());
    // The host is never taken out of its own room.
    CHECK(MCMcoSeats::KeptOutSeats(seats, {MCKeptOut{.ClientId = "a", .Name = "ANN"}}).empty());
    CHECK(MCMcoSeats::KeptOutSeats(seats, {}).empty());
    // One whose seat was known is kept out by it alone: another MCO player of its name sits down undisturbed.
    CHECK((MCMcoSeats::KeptOutSeats(seats, {MCKeptOut{.ClientId = "b", .Name = "CLANNER"}}) == bob));
    CHECK(MCMcoSeats::KeptOutSeats(seats, {MCKeptOut{.ClientId = "d", .Name = "CLANNER"}}).empty());
}

/// <summary>
/// REMOVE and the handover go by a guest's MCO seat only as MCO's room lists it as a player's and no other guest says
/// it's theirs: a modified game's word alone never names another player's seat.
/// </summary>
TEST_CASE(
    "mco seats: a guest's word of its MCO seat counts only for a seat the room lists as a player's, claimed by it "
    "alone")
{
    using MCMcoSeats::MCSeat;
    using MCMcoSeats::MCSeatSaid;
    constexpr uint32_t Bob = 2;
    constexpr uint32_t Liar = 3;
    constexpr uint32_t Asking = 4;
    const std::vector<MCMcoApi::MCRoomPlayer> seats{
        {.ClientId = "a", .Username = "ANN", .Ready = true, .Host = true},
        {.ClientId = "b", .Username = "BOB", .Ready = true},
        {.ClientId = "c", .Username = "CLANNER", .Ready = false},
    };

    const std::map<uint32_t, MCSeatSaid> honest{{Bob, {.Seat = MCSeat::Taken, .ClientId = "b"}},
                                                {Asking, {.Seat = MCSeat::Asked}}};
    CHECK(MCMcoSeats::SeatOf(honest, seats, Bob) == std::optional<std::string>("b"));
    CHECK(!MCMcoSeats::SeatOf(honest, seats, Asking).has_value());
    CHECK(!MCMcoSeats::SeatOf(honest, seats, Liar).has_value());

    // A seat the room doesn't list, or the host's, is nobody's to claim.
    CHECK(!MCMcoSeats::SeatOf({{Liar, {.Seat = MCSeat::Taken, .ClientId = "x"}}}, seats, Liar).has_value());
    CHECK(!MCMcoSeats::SeatOf({{Liar, {.Seat = MCSeat::Taken, .ClientId = "a"}}}, seats, Liar).has_value());

    // Two guests saying one seat is theirs: neither is taken at its word.
    const std::map<uint32_t, MCSeatSaid> both{{Bob, {.Seat = MCSeat::Taken, .ClientId = "b"}},
                                              {Liar, {.Seat = MCSeat::Taken, .ClientId = "b"}}};
    CHECK(!MCMcoSeats::SeatOf(both, seats, Bob).has_value());
    CHECK(!MCMcoSeats::SeatOf(both, seats, Liar).has_value());
}

TEST_CASE("mco seats: who waits in the host's MCO room reaches its guests whole, six at most")
{
    using MCMcoSeats::MCWaiting;
    const std::vector<MCWaiting> waiting{{.Name = "CLANNER", .Ready = true}, {.Name = "SHINOBI", .Ready = false}};
    MCMPMcoWaitingMessage message = MCMcoSeats::WaitingMessage(waiting);
    CHECK(MCMcoSeats::WaitingSaidIn(LinkupBytes(message)) == std::optional(waiting));
    MCMPMcoWaitingMessage none = MCMcoSeats::WaitingMessage({});
    CHECK(MCMcoSeats::WaitingSaidIn(LinkupBytes(none)) == std::optional(std::vector<MCWaiting>()));
    MCMPMcoWaitingMessage many = MCMcoSeats::WaitingMessage(std::vector<MCWaiting>(8, {.Name = "X"}));
    CHECK_EQ(many.Count, 6);

    MCMPMcoWaitingMessage bad = message;
    bad.Count = 7;
    CHECK(!MCMcoSeats::WaitingSaidIn(LinkupBytes(bad)).has_value());
    bad = message;
    bad.Players[1].Name.fill('\0');
    CHECK(!MCMcoSeats::WaitingSaidIn(LinkupBytes(bad)).has_value());
    bad = message;
    bad.Players[0].Ready = 2;
    CHECK(!MCMcoSeats::WaitingSaidIn(LinkupBytes(bad)).has_value());
}

/// <summary>
/// SPEC-mco-hosting.md's "The chat": the host brings in only MCO's waiting players' lines and MCO's own about them, each
/// once; its own, a seated guest's and a player's let in stay out.
/// </summary>
TEST_CASE("mco seats: MCO's room lines the host brings into the session: its waiting players' and MCO's own about them")
{
    const std::vector<MCMcoChatLine> chat{
        {.Id = 1, .Name = "ANN", .Text = "hi all", .SenderId = "host"},
        {.Id = 2, .Text = "CLANNER joined the room.", .Event = "joined", .About = "CLANNER"},
        {.Id = 3, .Name = "CLANNER", .Text = "anyone up for a match", .SenderId = "clanner"},
        {.Id = 4, .Name = "BOB", .Text = "on my way", .SenderId = "bob"},
        {.Id = 5, .Text = "CLANNER sent a GIF.", .SenderId = "clanner"},
        {.Id = 6, .Text = "BOB joined the room.", .Event = "joined", .About = "BOB"},
        {.Id = 7, .Text = "ANN renamed the room.", .Event = "name_changed", .About = "ANN"},
        {.Id = 8, .Text = "SHINOBI lost their connection.", .Event = "disconnected", .About = "SHINOBI"},
        {.Id = 9, .Text = "KERENSKY left the room.", .Event = "left", .About = "KERENSKY"},
        {.Name = "ANN", .Text = "on its way", .RequestId = "r1"},
    };

    // CLANNER waits; SHINOBI waited and has gone; KERENSKY waited and was let in; BOB is a seated guest.
    const std::set<std::string> waitingIds{"clanner"};
    const std::set<std::string> waitingNames{"CLANNER"};
    const std::set<std::string> waited{"CLANNER", "SHINOBI"};
    CHECK((MCMcoSeats::SessionLinesOf(chat, 0, waitingIds, waitingNames, waited) ==
           std::vector<std::string>{"CLANNER joined.", "CLANNER: anyone up for a match", "CLANNER sent a GIF.",
                                    "SHINOBI left."}));

    // Those looked at already, once each.
    CHECK((MCMcoSeats::SessionLinesOf(chat, 3, waitingIds, waitingNames, waited) ==
           std::vector<std::string>{"CLANNER sent a GIF.", "SHINOBI left."}));
    CHECK(MCMcoSeats::SessionLinesOf(chat, 9, waitingIds, waitingNames, waited).empty());
    // No one waiting: nothing.
    CHECK(MCMcoSeats::SessionLinesOf(chat, 0, {}, {}, {}).empty());
}

TEST_CASE("mco seats: a line of the host's MCO room reaches its guests whole, never with the chat's codes")
{
    MCMPMcoChatMessage message = MCMcoSeats::ChatMessage("CLANNER: anyone up for a match");
    CHECK(MCMcoSeats::ChatSaidIn(LinkupBytes(message)) == std::optional<std::string>("CLANNER: anyone up for a match"));

    // Cut to the chat's longest.
    MCMPMcoChatMessage longest = MCMcoSeats::ChatMessage(std::string(300, 'x'));
    CHECK(MCMcoSeats::ChatSaidIn(LinkupBytes(longest)) == std::optional(std::string(MCLogChat::MaxLength, 'x')));

    // Empty, unterminated, or with a colour code: none.
    MCMPMcoChatMessage bad = MCMcoSeats::ChatMessage("");
    CHECK(!MCMcoSeats::ChatSaidIn(LinkupBytes(bad)).has_value());
    bad.Line.fill('x');
    CHECK(!MCMcoSeats::ChatSaidIn(LinkupBytes(bad)).has_value());
    bad = MCMcoSeats::ChatMessage("%fc3CLANNER: hi");
    CHECK(!MCMcoSeats::ChatSaidIn(LinkupBytes(bad)).has_value());
}
