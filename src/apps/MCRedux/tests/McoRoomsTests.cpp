#include "stdafx.h"
#include "MCScratchFolder.h"
#include "MCTest.h"
#include "fakes/MCFakeMcoRelay.h"
#include "fakes/MCFakeMcoService.h"
#include "network/MCMcoRooms.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>

// Port-only (Redux HD; SPEC-mco-rooms.md): MechCommander Online in the game (network/MCMcoRooms.h) against a stand-in
// for MCO's services (tests/fakes/MCFakeMcoService.h) and its relay (tests/fakes/MCFakeMcoRelay.h): the account, the
// lobby's rooms, a room joined and hosted, and a match from the host's START to a guest's game answered through the
// relay.

namespace
{
    using Clock = std::chrono::steady_clock;
    using MCFakeMcoService::MCService;
    using Json = nlohmann::json;

    /// <summary>How long the model gets to hear MCO (each of its polls comes every 20-30 ms here).</summary>
    constexpr int HeardMs = 5000;
    constexpr auto PollLeast = std::chrono::milliseconds(20);
    constexpr auto PollMost = std::chrono::milliseconds(30);
    constexpr auto LookEvery = std::chrono::milliseconds(5);
    /// <summary>How long the host's game is waited for in these tests.</summary>
    constexpr int HostGameMs = 3000;
    using MCFakeMcoService::Content;
    using MCFakeMcoService::MCMemoryKeys;
    using MCFakeMcoService::OtherContent;
    using MCFakeMcoService::OthersRoom;
    constexpr _GUID TestGame{0x12345678, 0x1234, 0x5678, {1, 2, 3, 4, 5, 6, 7, 8}};

    template <class Done> bool Within(int ms, Done&& done)
    {
        const Clock::time_point until = Clock::now() + std::chrono::milliseconds(ms);

        while (!done())
        {
            if (Clock::now() >= until)
            {
                return false;
            }

            std::this_thread::sleep_for(LookEvery);
        }

        return true;
    }

    MCMcoSetup TestSetup(MCService& mco, std::shared_ptr<MCMcoKeys> keys,
                         MCOptionalRef<MCFakeMcoRelay::MCRelay> relay = std::nullopt, std::string content = Content,
                         std::function<uint16_t()> port = {})
    {
        MCMcoSetup setup = MCFakeMcoService::Setup(mco, std::move(keys), {}, std::move(content), PollLeast, PollMost);
        setup.GamePort = std::move(port);
        setup.HostGameMs = HostGameMs;

        if (relay)
        {
            setup.Dial = [&relay = relay->get()](const MCMcoApi::MCMatch&) { return relay.Dial(); };
        }

        return setup;
    }

    /// <summary>Signed in to the stand-in's account, the lobby open; whether the rooms came.</summary>
    bool SignedInWithLobby(MCMcoRooms& rooms)
    {
        rooms.OpenLobby();
        rooms.SignIn(std::string(MCFakeMcoService::Email), std::string(MCFakeMcoService::Password));
        return Within(HeardMs,
                      [&]
                      {
                          const MCMcoSeen seen = rooms.Seen();
                          return seen.Account == MCMcoAccount::SignedIn && seen.Listed;
                      });
    }

}

TEST_CASE("mco rooms: signing in keeps the account's tokens, never its password, and while "
          "INTERNET is open the lobby lists MCO's Redux rooms on its stock build")
{
    MCService mco;
    mco.AddRoom(OthersRoom(std::string(32, '1'), "Solaris Night"));
    mco.AddRoom(
        {.RoomId = std::string(32, '2'), .Name = "Old build", .Build = "official-0.2.1.50", .Content = Content});
    mco.AddPlayer(std::string(32, '1'), "BOB", true, true);
    const auto keys = std::make_shared<MCMemoryKeys>();
    MCMcoRooms rooms(TestSetup(mco, keys));

    REQUIRE(SignedInWithLobby(rooms));
    const MCMcoSeen seen = rooms.Seen();
    CHECK_EQ(seen.Username, std::string(MCFakeMcoService::AccountName));
    CHECK(!seen.Busy);
    REQUIRE_EQ(seen.Rooms.size(), size_t{1});
    CHECK_EQ(seen.Rooms[0].Name, std::string("Solaris Night"));
    CHECK_EQ(seen.Rooms[0].Host, std::string("BOB"));
    CHECK_EQ(seen.Rooms[0].Players, 1);

    // The tokens kept; the password nowhere in them.
    const std::optional<MCMcoKept> kept = keys->Now();
    REQUIRE(kept.has_value());
    CHECK(MCMcoApi::IsHex(kept->AccountToken, MCMcoApi::TokenDigits));
    CHECK(MCMcoApi::IsHex(kept->PeerToken, MCMcoApi::TokenDigits));
    CHECK(!MCMcoKeptText(*kept).contains(MCFakeMcoService::Password));
    CHECK(MCMcoKeptFrom(MCMcoKeptText(*kept)) == kept);
    CHECK(mco.Asked("activate") == 1);
    CHECK(mco.LastFields("activate")["take_over"] == "false");
    CHECK(mco.Asked("register_peer") >= 1);
    CHECK(mco.Asked("redux_stock_status") == 1);

    // INTERNET closed: out of the lobby, its polls stopped.
    rooms.CloseLobby();
    REQUIRE(Within(HeardMs, [&] { return mco.Asked("unregister_peer") == 1; }));
    const size_t polls = mco.Asked("lobby_poll");
    std::this_thread::sleep_for(PollMost * 4);
    CHECK_EQ(mco.Asked("lobby_poll"), polls);
    CHECK(!rooms.Seen().Listed);
}

TEST_CASE("mco rooms: a wrong password, MCO unreachable and the three-account limit are each said in a sentence")
{
    MCService mco;
    MCMcoRooms rooms(TestSetup(mco, std::make_shared<MCMemoryKeys>()));

    rooms.SignIn(std::string(MCFakeMcoService::Email), "wrong");
    REQUIRE(Within(HeardMs, [&] { return !rooms.Seen().Refusal.empty(); }));
    CHECK_EQ(rooms.Seen().Refusal, std::string(MCMcoRooms::WrongSignInText));
    CHECK_EQ(rooms.Seen().Account, MCMcoAccount::SignedOut);

    mco.CanCreate = false;
    rooms.CreateAccount("MAVERICK", "new@example.com", "a password");
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Refusal == MCMcoRooms::ThreeAccountsText; }));
    CHECK_EQ(mco.Asked("create"), size_t{0});

    mco.Unreachable = true;
    rooms.SignIn(std::string(MCFakeMcoService::Email), std::string(MCFakeMcoService::Password));
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Refusal == MCMcoRooms::UnreachableText; }));
    CHECK(!rooms.Seen().Busy);

    // MCO's own words otherwise; a reply MCO's launcher couldn't read is MCO having changed.
    CHECK_EQ(MCMcoRooms::RefusalText({.Message = "That room is gone.", .Code = "room_not_found", .Status = 403}),
             std::string("That room is gone."));
    CHECK_EQ(MCMcoRooms::RefusalText({.Code = std::string(MCMcoApi::InvalidResponseCode)}),
             std::string(MCMcoRooms::ChangedText));
    CHECK_EQ(MCMcoRooms::RefusalText({.Status = 429}), std::string(MCMcoRooms::TooManyText));
    CHECK_EQ(MCMcoRooms::RefusalText({.Status = 503}), std::string(MCMcoRooms::UnreachableText));
}

TEST_CASE("mco rooms: an account signed in on another computer asks first, and moves here only when told")
{
    MCService mco;
    mco.ActiveElsewhere = true;
    const auto keys = std::make_shared<MCMemoryKeys>();
    MCMcoRooms rooms(TestSetup(mco, keys));

    rooms.SignIn(std::string(MCFakeMcoService::Email), std::string(MCFakeMcoService::Password));
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Account == MCMcoAccount::OtherComputer; }));
    CHECK(!keys->Now().has_value());

    // CANCEL: signed out, nothing taken.
    rooms.TakeOver(false);
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Account == MCMcoAccount::SignedOut; }));
    CHECK_EQ(mco.Asked("activate"), size_t{1});

    // SIGN IN HERE: activated taking it over.
    rooms.SignIn(std::string(MCFakeMcoService::Email), std::string(MCFakeMcoService::Password));
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Account == MCMcoAccount::OtherComputer; }));
    rooms.TakeOver(true);
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Account == MCMcoAccount::SignedIn; }));
    CHECK(mco.LastFields("activate")["take_over"] == "true");
    CHECK(keys->Now().has_value());
}

TEST_CASE("mco rooms: a later start resumes the kept sign-in, an account's through MCO and a guest's as it was; SIGN "
          "OUT forgets it")
{
    MCService mco;
    const auto keys = std::make_shared<MCMemoryKeys>();

    {
        MCMcoRooms first(TestSetup(mco, keys));
        REQUIRE(SignedInWithLobby(first));
    }

    {
        MCMcoRooms later(TestSetup(mco, keys));
        later.Resume();
        REQUIRE(Within(HeardMs, [&] { return later.Seen().Account == MCMcoAccount::SignedIn; }));
        CHECK_EQ(mco.Asked("login"), size_t{1});
        CHECK_EQ(mco.Asked("session"), size_t{1});
        CHECK_EQ(later.Seen().Username, std::string(MCFakeMcoService::AccountName));

        later.SignOut();
        REQUIRE(Within(HeardMs, [&] { return mco.Asked("logout") == 1; }));
        REQUIRE(Within(HeardMs, [&] { return !keys->Now().has_value(); }));
        CHECK_EQ(later.Seen().Account, MCMcoAccount::SignedOut);
    }

    // A guest's profile: kept with its own client id and peer token, back at the next start without asking MCO.
    {
        MCMcoRooms guest(TestSetup(mco, keys));
        guest.OpenLobby();
        guest.PlayAsGuest("HAWKEYE");
        REQUIRE(Within(HeardMs, [&] { return guest.Seen().Account == MCMcoAccount::Guest && guest.Seen().Listed; }));
        const std::optional<MCMcoKept> kept = keys->Now();
        REQUIRE(kept.has_value());
        CHECK(kept->AccountToken.empty());
        CHECK_EQ(kept->Username, std::string("HAWKEYE"));
        CHECK(MCMcoApi::IsHex(kept->ClientId, MCMcoApi::ClientIdDigits));
    }

    const size_t asked = mco.Actions().size();
    MCMcoRooms again(TestSetup(mco, keys));
    again.Resume();
    REQUIRE(Within(HeardMs, [&] { return again.Seen().Account == MCMcoAccount::Guest; }));
    CHECK_EQ(again.Seen().Username, std::string("HAWKEYE"));
    CHECK_EQ(mco.Actions().size(), asked);

    // A name MCO wouldn't take is said, and nothing asked.
    MCMcoRooms named(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    named.PlayAsGuest(std::string(MCMcoApi::NameMost + 1, 'X'));
    REQUIRE(Within(HeardMs, [&] { return !named.Seen().Refusal.empty(); }));
    CHECK_EQ(named.Seen().Account, MCMcoAccount::SignedOut);
}

/// <summary>
/// Port-only (Redux HD; review WIP 15, MCO 4): a kept sign-in MCO can't take for a moment (unreachable, too busy) is
/// kept and tried again once its wait has passed, so the run's MCO isn't lost to one failed resume; one MCO says has
/// ended is forgotten.
/// </summary>
TEST_CASE("mco rooms: a kept sign-in MCO doesn't take for a moment is kept and resumed later; one it says has ended is "
          "forgotten")
{
    MCService mco;
    const auto keys = std::make_shared<MCMemoryKeys>();

    {
        MCMcoRooms first(TestSetup(mco, keys));
        REQUIRE(SignedInWithLobby(first));
    }

    // MCO unreachable at the start, then too busy: the sign-in kept through both.
    mco.Unreachable = true;
    MCMcoRooms later(TestSetup(mco, keys));
    later.Resume();
    REQUIRE(Within(HeardMs, [&] { return later.Seen().Refusal == MCMcoRooms::UnreachableText; }));
    CHECK(keys->Now().has_value());
    mco.Unreachable = false;
    mco.SessionBusy = true;
    const size_t busy = mco.Asked("session");
    REQUIRE(Within(HeardMs,
                   [&]
                   {
                       later.OpenLobby("HAWKEYE");
                       std::this_thread::sleep_for(PollMost);
                       return mco.Asked("session") > busy;
                   }));
    REQUIRE(keys->Now().has_value());
    CHECK(!keys->Now()->AccountToken.empty());

    // MCO answering again: the next ask once due resumes the account, never a guest in its place.
    mco.SessionBusy = false;
    REQUIRE(Within(HeardMs,
                   [&]
                   {
                       later.OpenLobby("HAWKEYE");
                       std::this_thread::sleep_for(PollMost);
                       return later.Seen().Account == MCMcoAccount::SignedIn;
                   }));
    CHECK_EQ(later.Seen().Username, std::string(MCFakeMcoService::AccountName));
    REQUIRE(Within(HeardMs, [&] { return later.Seen().Listed; }));

    // A sign-in MCO says has ended (its token no longer good): forgotten.
    const auto ended = std::make_shared<MCMemoryKeys>();
    REQUIRE(ended->Save({.ClientId = std::string(MCMcoApi::ClientIdDigits, 'c'),
                         .AccountToken = std::string(MCMcoApi::TokenDigits, 'd'),
                         .Username = std::string(MCFakeMcoService::AccountName)}));
    MCMcoRooms stale(TestSetup(mco, ended));
    stale.Resume();
    REQUIRE(Within(HeardMs, [&] { return !ended->Now().has_value(); }));
    CHECK_EQ(stale.Seen().Account, MCMcoAccount::SignedOut);
}

TEST_CASE("mco rooms: a room on other game data is refused; a joined room's players are polled, and its host leaving "
          "closes it with a sentence naming them")
{
    MCService mco;
    const std::string roomId(32, '1');
    const std::string otherId(32, '2');
    mco.AddRoom(OthersRoom(roomId, "Solaris Night"));
    mco.AddRoom(OthersRoom(otherId, "Other data", OtherContent));
    mco.AddPlayer(roomId, "BOB", true, true);
    MCMcoRooms rooms(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    REQUIRE(SignedInWithLobby(rooms));
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Rooms.size() == 2; }));

    rooms.Join(otherId, "");
    REQUIRE(Within(HeardMs, [&] { return !rooms.Seen().Refusal.empty(); }));
    CHECK_EQ(rooms.Seen().Refusal, std::string(MCMcoRooms::OtherDataText));
    CHECK(!rooms.Seen().Room.has_value());

    rooms.Join(roomId, "");
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Room && rooms.Seen().Room->Players.size() == 2; }));
    MCMcoRoomSeen room = *rooms.Seen().Room;
    CHECK_EQ(room.Name, std::string("Solaris Night"));
    CHECK_EQ(room.Host, std::string("BOB"));
    CHECK(!room.Hosting);
    // Redux HD's player is READY throughout, as MCO's launcher is by default.
    CHECK(mco.LastFields("register_peer")["is_ready"] == "1");
    CHECK(mco.LastFields("register_peer")["engine_content"] == Content);

    mco.HostLeaves(roomId);
    REQUIRE(Within(HeardMs, [&] { return !rooms.Seen().Left.empty(); }));
    CHECK_EQ(rooms.Seen().Left, std::string("BOB left. The room has closed."));
    CHECK(!rooms.Seen().Room.has_value());
    rooms.ClearLeft();
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Left.empty(); }));
}

TEST_CASE("mco rooms: INTERNET's lobby plays as MCO's guest under its player name with no sign-in, the same guest each "
          "start, and a new name is the guest's")
{
    MCService mco;
    const std::string roomId(32, '1');
    mco.AddRoom(OthersRoom(roomId, "Solaris Night"));
    mco.AddPlayer(roomId, "BOB", true, true);
    const auto keys = std::make_shared<MCMemoryKeys>();
    std::string clientId;

    {
        MCMcoRooms rooms(TestSetup(mco, keys));
        rooms.OpenLobby("HAWKEYE");
        REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Rooms.size() == 1; }));
        CHECK(rooms.Seen().Account == MCMcoAccount::Guest);
        CHECK_EQ(rooms.Seen().Username, std::string("HAWKEYE"));
        REQUIRE(keys->Now().has_value());
        CHECK(keys->Now()->AccountToken.empty());
        CHECK_EQ(keys->Now()->Username, std::string("HAWKEYE"));
        clientId = keys->Now()->ClientId;
        CHECK_EQ(mco.LastFields("register_peer")["username"], std::string("HAWKEYE"));

        // A name typed in INTERNET before JOIN GAME is the guest's in the room, and kept.
        rooms.Join(roomId, "", "MAVERICK");
        REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Room.has_value(); }));
        CHECK_EQ(mco.LastFields("register_peer")["username"], std::string("MAVERICK"));
        CHECK_EQ(keys->Now()->Username, std::string("MAVERICK"));
        rooms.Leave();
        REQUIRE(Within(HeardMs, [&] { return !rooms.Seen().Room.has_value(); }));
    }

    // The next start: the same guest, under the name INTERNET has now.
    MCMcoRooms again(TestSetup(mco, keys));
    again.OpenLobby("GOOSE");
    REQUIRE(Within(HeardMs, [&] { return again.Seen().Username == "GOOSE" && again.Seen().Rooms.size() == 1; }));
    CHECK_EQ(keys->Now()->ClientId, clientId);
    CHECK_EQ(mco.LastFields("register_peer")["client_id"], clientId);

    // A name MCO won't take: the guest is "Player", as MCO's launcher names its new guests.
    MCMcoRooms unnamed(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    unnamed.OpenLobby(" ");
    REQUIRE(Within(HeardMs, [&] { return unnamed.Seen().Account == MCMcoAccount::Guest; }));
    CHECK_EQ(unnamed.Seen().Username, std::string(MCMcoRooms::GuestNameNone));
}

TEST_CASE("mco rooms: the host's START with every guest READY carries the match: the host's game hosts on its port, "
          "the host's bridge opens, and the guest's game is answered through the relay; the match closes played")
{
    MCService mco;
    MCFakeMcoRelay::MCRelay relay;
    REQUIRE(relay.Port() != 0);
    const MCFakeMcoRelay::MCAnsweringGame hostGame;
    const auto port = [&] { return hostGame.Port(); };
    MCMcoRooms host(TestSetup(mco, std::make_shared<MCMemoryKeys>(), relay, Content, port));
    MCMcoRooms guest(TestSetup(mco, std::make_shared<MCMemoryKeys>(), relay));

    REQUIRE(SignedInWithLobby(host));
    host.Host("Night Raid", 4, "");
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Room.has_value(); }));
    CHECK(host.Seen().Room->Hosting);
    CHECK(mco.LastFields("register_peer")["engine_build"] == MCFakeMcoService::StockBuild);
    // One player alone can't START.
    CHECK(!MCMcoRooms::Startable(*host.Seen().Room));

    guest.OpenLobby();
    guest.PlayAsGuest("SHINOBI");
    REQUIRE(Within(HeardMs, [&] { return guest.Seen().Rooms.size() == 1; }));
    guest.Join(guest.Seen().Rooms[0].RoomId, "");
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Room && host.Seen().Room->Players.size() == 2; }));
    REQUIRE(MCMcoRooms::Startable(*host.Seen().Room));

    host.Start();
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Match == MCMcoMatchStage::Playing; }));
    const MCMcoSeen hosting = host.Seen();
    CHECK_EQ(hosting.GamePort, hostGame.Port());
    CHECK(hosting.SessionName.starts_with("MCO "));
    CHECK_EQ(hosting.Capacity, 2);
    CHECK_EQ(hosting.MatchName, std::string(MCFakeMcoService::AccountName));
    CHECK_EQ(mco.Asked("publish_ready"), size_t{1});

    // The guest hears the start: its bridge listens for its game.
    REQUIRE(Within(HeardMs, [&] { return guest.Seen().Match == MCMcoMatchStage::JoinGame; }));
    const uint16_t guestPort = guest.Seen().GamePort;
    CHECK(guestPort != 0);
    CHECK_EQ(guest.Seen().MatchName, std::string("SHINOBI"));

    // The guest's game asks for the session at its bridge: the host's game answers through the relay.
    MCSocketTransport sockets;
    const MCSocket::Handle guestGame = sockets.OpenUdpOn(MCSocket::LoopbackIp, 0);
    const MCSocket::Address bridge{MCSocket::LoopbackIp, guestPort};
    sockets.SendTo(guestGame, bridge, MCMcoRelay::Query(TestGame));
    std::array<uint8_t, MCMcoRelay::DatagramMost> datagram{};
    MCSocket::Address from;
    int size = 0;
    REQUIRE(Within(HeardMs, [&] { return (size = sockets.ReceiveFrom(guestGame, datagram, from)) > 0; }));
    CHECK(MCMcoRelay::IsAnswer(std::span(datagram).first(static_cast<size_t>(size))));
    CHECK_EQ(MCMcoRelay::AnswerPort(std::span(datagram).first(static_cast<size_t>(size))), guestPort);
    sockets.Close(guestGame);
    CHECK(relay.Hellos().size() >= 4);

    guest.GameInMatch();
    REQUIRE(Within(HeardMs, [&] { return guest.Seen().Match == MCMcoMatchStage::Playing; }));
    // Each polls its room saying its game is in the match, as MCO's launcher does (or the room drops the player).
    CHECK(Within(HeardMs, [&] { return mco.LastFieldsFrom("room_poll", "SHINOBI")["redux_process_running"] == "1"; }));
    CHECK(Within(
        HeardMs, [&]
        { return mco.LastFieldsFrom("room_poll", MCFakeMcoService::AccountName)["redux_process_running"] == "1"; }));
    CHECK(!mco.LastFieldsFrom("room_poll", "SHINOBI")["redux_process_session"].empty());

    // The match over: each back in the room, the host's closed as played (with the room's engine).
    guest.GameEnded();
    host.GameEnded();
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Match == MCMcoMatchStage::None; }));
    REQUIRE(Within(HeardMs, [&] { return guest.Seen().Match == MCMcoMatchStage::None; }));
    REQUIRE(Within(HeardMs, [&] { return mco.Closed().size() == 1; }));
    CHECK_EQ(mco.Closed()[0].second, std::string(MCFakeMcoService::StockBuild));
    CHECK(host.Seen().Room.has_value());
    CHECK(guest.Seen().Room.has_value());
    // The match isn't played again while its signal stays.
    std::this_thread::sleep_for(PollMost * 4);
    CHECK_EQ(guest.Seen().Match, MCMcoMatchStage::None);

    // LEAVE: the guest is back in the lobby; the host's leaving closes the room.
    guest.Leave();
    REQUIRE(Within(HeardMs, [&] { return !guest.Seen().Room.has_value(); }));
    host.Leave();
    REQUIRE(Within(HeardMs, [&] { return !host.Seen().Room.has_value(); }));
}

TEST_CASE("mco rooms: a match the host's game couldn't host is called off, and the room stays")
{
    MCService mco;
    MCFakeMcoRelay::MCRelay relay;
    // A port nothing answers on: the game never hosts.
    MCMcoRooms host(TestSetup(mco, std::make_shared<MCMemoryKeys>(), relay, Content, [] { return uint16_t{1}; }));
    REQUIRE(SignedInWithLobby(host));
    host.Host("Night Raid", 2, "secret");
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Room.has_value(); }));
    CHECK(mco.LastFields("register_peer")["password"] == "secret");
    mco.AddPlayer(mco.RoomIds().at(0), "BOB", true);
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Room->Players.size() == 2; }));

    host.Start();
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Match == MCMcoMatchStage::HostGame; }));
    host.GameFailed();
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Match == MCMcoMatchStage::None; }));
    CHECK_EQ(host.Seen().Refusal, std::string(MCMcoRooms::NoMatchText));
    REQUIRE(Within(HeardMs, [&] { return mco.Closed().size() == 1; }));
    CHECK(mco.Closed()[0].second.empty());
    CHECK(host.Seen().Room.has_value());
}

namespace
{
    /// <summary>The room's chat as INTERNET shows it: "BOB: gl hf", or MCO's own line.</summary>
    std::vector<std::string> ChatOf(const MCMcoSeen& seen)
    {
        std::vector<std::string> lines;

        if (seen.Room)
        {
            for (const MCMcoChatLine& line : seen.Room->Chat)
            {
                lines.push_back(line.Name.empty() ? line.Text : std::format("{}: {}", line.Name, line.Text));
            }
        }

        return lines;
    }

    bool Has(const std::vector<std::string>& lines, std::string_view line)
    {
        return std::ranges::find(lines, line) != lines.end();
    }
}

TEST_CASE("mco rooms: a joined room's chat: what was said before joining, the player's own line at once and MCO's copy "
          "in its place, others' lines, MCO's own sentences, and a refused line saying why")
{
    MCService mco;
    const std::string roomId(32, '1');
    mco.AddRoom(OthersRoom(roomId, "Solaris Night"));
    mco.AddPlayer(roomId, "BOB", true, true);
    mco.Say(roomId, "BOB", "gl hf");
    MCMcoRooms rooms(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    rooms.OpenLobby("HAWKEYE");
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Rooms.size() == 1; }));

    // Before joining, the room's history: as MCO's launcher's room window, the room's last lines.
    rooms.Join(roomId, "");
    REQUIRE(Within(HeardMs, [&] { return Has(ChatOf(rooms.Seen()), "HAWKEYE joined the room."); }));
    CHECK((ChatOf(rooms.Seen()) == std::vector<std::string>{"BOB: gl hf", "HAWKEYE joined the room."}));

    // The player's own line: shown at once, then MCO's copy in its place (once, with MCO's id).
    rooms.Say("  ready when you are  ");
    CHECK(Has(ChatOf(rooms.Seen()), "HAWKEYE: ready when you are"));
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Room->Chat.back().Id != 0; }));
    CHECK_EQ(std::ranges::count(ChatOf(rooms.Seen()), std::string("HAWKEYE: ready when you are")), 1);
    const std::vector<Json> said = mco.MessagesIn(roomId);
    REQUIRE(!said.empty());
    CHECK_EQ(said.back()["message"].get<std::string>(), std::string("ready when you are"));
    CHECK_EQ(mco.LastFields("send_message")["rich_text_version"], std::string("1"));
    // A blank line isn't sent.
    rooms.Say("   ");
    CHECK_EQ(mco.Asked("send_message"), size_t{1});

    // Others' lines, a GIF as what it was, and MCO's own sentences.
    mco.Say(roomId, "BOB", "launching in 10");
    mco.AddLine(roomId, {{"username", "BOB"}, {"message", ""}, {"type", "gif"}});
    mco.AddPlayer(roomId, "CLANNER", true);
    mco.AddLine(roomId, {{"sender_client_id", ""},
                         {"username", "System"},
                         {"message", ""},
                         {"room_event", "joined"},
                         {"event_player", "CLANNER"}});
    REQUIRE(Within(HeardMs, [&] { return Has(ChatOf(rooms.Seen()), "CLANNER joined the room."); }));
    const std::vector<std::string> chat = ChatOf(rooms.Seen());
    CHECK(Has(chat, "BOB: launching in 10"));
    CHECK(Has(chat, "BOB sent a GIF."));

    // A line MCO refuses gives way to MCO's sentence.
    mco.ChatRefused = true;
    rooms.Say("can anyone hear me");
    REQUIRE(Within(HeardMs, [&] { return Has(ChatOf(rooms.Seen()), "You can't chat in this room."); }));
    CHECK(!Has(ChatOf(rooms.Seen()), "HAWKEYE: can anyone hear me"));
}

/// <summary>
/// A room's line with a NUL in it (JSON's \u0000, should MCO pass one through) shows with it replaced: its line is made
/// (Printable) as the poll's answer is read, away from the lock the screens read MCO through.
/// </summary>
TEST_CASE("mco rooms: a joined room's line with a NUL in it shows with the NUL replaced")
{
    using namespace std::string_literals;
    MCService mco;
    const std::string roomId(32, '1');
    mco.AddRoom(OthersRoom(roomId, "Solaris Night"));
    mco.AddPlayer(roomId, "BOB", true, true);
    MCMcoRooms rooms(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    rooms.OpenLobby("HAWKEYE");
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Rooms.size() == 1; }));
    rooms.Join(roomId, "");
    REQUIRE(Within(HeardMs, [&] { return Has(ChatOf(rooms.Seen()), "HAWKEYE joined the room."); }));

    mco.Say(roomId, "BOB", "gl\0hf"s);
    REQUIRE(Within(HeardMs, [&] { return Has(ChatOf(rooms.Seen()), "BOB: gl?hf"); }));
}

TEST_CASE("mco rooms: a player removed from the room hears who removed them, and is back in the lobby")
{
    MCService mco;
    const std::string roomId(32, '1');
    mco.AddRoom(OthersRoom(roomId, "Solaris Night"));
    mco.AddPlayer(roomId, "BOB", true, true);
    MCMcoRooms rooms(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    rooms.OpenLobby("HAWKEYE");
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Rooms.size() == 1; }));
    rooms.Join(roomId, "");
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Room.has_value(); }));

    mco.Kick(roomId, "HAWKEYE", "BOB");
    REQUIRE(Within(HeardMs, [&] { return !rooms.Seen().Left.empty(); }));
    CHECK_EQ(rooms.Seen().Left, std::string("BOB removed you from the room."));
    CHECK(!rooms.Seen().Room.has_value());
    // The room's other players heard it in its chat.
    CHECK(Has(
        [&]
        {
            std::vector<std::string> events;

            for (const Json& line : mco.MessagesIn(roomId))
            {
                events.push_back(line.value("room_event", std::string()) + " " +
                                 line.value("event_player", std::string()));
            }

            return events;
        }(),
        "removed HAWKEYE"));

    // Removed without MCO saying by whom: the room's host is named.
    CHECK_EQ(MCMcoRooms::LeftText("kicked", "BOB", false), std::string("BOB removed you from the room."));
    CHECK_EQ(MCMcoRooms::LeftText("kicked", "", true), std::string("The host removed you from the room."));
}

// Port-only (Redux HD; SPEC-mco-hosting.md): an internet game on MCO too.

namespace
{
    /// <summary>The internet game the tests host on both: private, its code the room's password.</summary>
    MCMcoBoth SteelRain()
    {
        return {.Name = "Steel Rain", .MaxPlayers = 6, .Password = "K7QF", .GamePort = 28881};
    }

    /// <summary>The one room on the stand-in (the internet game's), once it's there.</summary>
    std::string OnlyRoom(const MCService& mco)
    {
        const std::vector<std::string> ids = mco.RoomIds();
        return ids.size() == 1 ? ids[0] : std::string();
    }
}

TEST_CASE("mco rooms: an internet game hosted on both is a room there, locked with its code, hosted under the name "
          "typed on INTERNET and described with its mission, with nothing of it on the screens")
{
    MCService mco;
    const auto keys = std::make_shared<MCMemoryKeys>();
    MCMcoRooms host(TestSetup(mco, keys));
    // The lobby opened with the computer's name (INTERNET's first), the game hosted under the one typed after.
    host.OpenLobby("ANN");
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Listed; }));

    MCMcoBoth both = SteelRain();
    both.GuestName = "FALCON";
    host.HostBoth(std::move(both));
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Room.has_value() && !OnlyRoom(mco).empty(); }));
    const MCMcoSeen hosting = host.Seen();
    CHECK(hosting.Room->Both);
    CHECK(hosting.Room->Hosting);
    CHECK(!hosting.Busy);
    CHECK(hosting.Refusal.empty());
    CHECK(!hosting.ClientId.empty());
    std::map<std::string, std::string> asked = mco.LastFields("register_peer");
    CHECK_EQ(asked["is_host"], std::string("1"));
    CHECK_EQ(asked["password"], std::string("K7QF"));
    CHECK_EQ(asked["room"], std::string("Steel Rain"));
    CHECK_EQ(asked["username"], std::string("FALCON"));
    CHECK_EQ(host.Seen().Username, std::string("FALCON"));
    REQUIRE(keys->Load().has_value());
    CHECK_EQ(keys->Load()->Username, std::string("FALCON"));
    const std::string roomId = OnlyRoom(mco);
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Room->RoomId == roomId; }));

    // The mission picked is the room's description; the same again isn't asked twice; fewer seats are told.
    host.Describe("Arena", 6);
    REQUIRE(Within(HeardMs, [&] { return mco.RoomOf(roomId)->Description == "Arena"; }));
    host.Describe("Arena", 6);
    host.Describe("Arena", 4);
    REQUIRE(Within(HeardMs, [&] { return mco.RoomOf(roomId)->MaxPlayers == 4; }));
    CHECK_EQ(mco.Asked("update_room"), size_t{2});
    CHECK_EQ(mco.LastFields("update_room")["new_name"], std::string("Steel Rain"));
    CHECK_EQ(mco.LastFields("update_room")["room_id"], roomId);
    CHECK(!mco.LastFields("update_room").contains("password"));

    host.Leave();
    REQUIRE(Within(HeardMs, [&] { return mco.RoomIds().empty(); }));
    // The room goes on MCO as it's asked; the host's own copy goes once the answer is back.
    REQUIRE(Within(HeardMs, [&] { return !host.Seen().Room.has_value(); }));
    CHECK(host.Seen().Left.empty());
}

/// <summary>
/// Port-only (Redux HD): the internet game's host never asks MCO to take its own seat out of its room, whoever names it
/// (a guest's word of its seat); another's seat is taken out as asked.
/// </summary>
TEST_CASE("mco rooms: an internet game's room never takes its host's own seat out")
{
    MCService mco;
    MCMcoRooms host(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    host.OpenLobby("ANN");
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Listed; }));
    host.HostBoth(SteelRain());
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Room.has_value() && !OnlyRoom(mco).empty(); }));
    const std::string roomId = OnlyRoom(mco);
    mco.AddPlayer(roomId, "CLANNER", false);
    const auto clannerSeat = [&]() -> std::string
    {
        const std::optional<MCMcoRoomSeen> room = host.Seen().Room;

        if (!room.has_value())
        {
            return {};
        }

        const auto seat = std::ranges::find(room->Players, "CLANNER", &MCMcoApi::MCRoomPlayer::Username);
        return seat != room->Players.end() ? seat->ClientId : std::string();
    };

    REQUIRE(Within(HeardMs, [&] { return !clannerSeat().empty(); }));
    const std::string clanner = clannerSeat();

    host.Kick(host.Seen().ClientId);
    host.Kick(clanner);
    REQUIRE(Within(HeardMs, [&] { return mco.Asked("kick_peer") > 0; }));
    CHECK_EQ(mco.Asked("kick_peer"), size_t{1});
    CHECK_EQ(mco.LastFields("kick_peer")["target_client_id"], clanner);
}

/// <summary>
/// Port-only (Redux HD; review's MCO 3): the lobby's revision changes only as its rooms do, so INTERNET's list isn't
/// made again at each of MCO's polls.
/// </summary>
TEST_CASE("mco rooms: an unchanged lobby leaves its revision as it was; a room more changes it")
{
    MCService mco;
    const std::string roomId(32, '1');
    mco.AddRoom(OthersRoom(roomId, "Solaris Night"));
    mco.AddPlayer(roomId, "BOB", true, true);
    MCMcoRooms rooms(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    rooms.OpenLobby("HAWKEYE");
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Rooms.size() == 1; }));
    const uint64_t listed = rooms.LobbyRevision();
    const size_t polls = mco.Asked("lobby_poll");
    REQUIRE(Within(HeardMs, [&] { return mco.Asked("lobby_poll") >= polls + 3; }));
    CHECK_EQ(rooms.LobbyRevision(), listed);
    CHECK_EQ(rooms.Seen().LobbyRevision, listed);

    mco.AddRoom(OthersRoom(std::string(32, '2'), "Bunker"));
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Rooms.size() == 2; }));
    CHECK(rooms.LobbyRevision() != listed);
    CHECK_EQ(rooms.ListedRooms().size(), size_t{2});
}

/// <summary>
/// Port-only (Redux HD; review WIP 15, MCO 6): the lobby's rooms are capped (MCMcoApi::RoomsKept) among MCO's Redux rooms
/// on its stock build, so one listed past as many rooms of other builds still shows.
/// </summary>
TEST_CASE("mco rooms: a Redux room MCO lists past the cap's worth of rooms on other builds still shows")
{
    constexpr std::string_view OtherBuild = "official-0.2.1.50";
    MCService mco;

    // The stand-in lists its rooms by id: the others' first, Solaris Night last.
    for (size_t room = 1; room <= MCMcoApi::RoomsKept; room++)
    {
        mco.AddRoom({.RoomId = std::format("{:032x}", room),
                     .Name = std::format("Old build {}", room),
                     .Build = std::string(OtherBuild),
                     .Content = Content});
    }

    const std::string solaris(MCMcoApi::ClientIdDigits, 'f');
    mco.AddRoom(OthersRoom(solaris, "Solaris Night"));
    mco.AddPlayer(solaris, "BOB", true, true);
    MCMcoRooms rooms(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    rooms.OpenLobby("HAWKEYE");
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Listed; }));
    const std::vector<MCMcoApi::MCRoom> listed = rooms.ListedRooms();
    REQUIRE_EQ(listed.size(), size_t{1});
    CHECK_EQ(listed[0].RoomId, solaris);
}

/// <summary>
/// Port-only (Redux HD; review WIP 15, MCO 5): a stock build MCO fails to say is asked again at its own retry times,
/// further apart each time, not at each lobby poll; once said, it's kept.
/// </summary>
TEST_CASE("mco rooms: the stock build MCO fails to say is asked again further apart, not at each lobby poll")
{
    constexpr size_t Polls = 20;
    // At each poll the build would be asked twenty times; doubling from the polls' cadence, about five.
    constexpr size_t BackedOffMost = 8;
    MCService mco;
    mco.StockFailing = true;
    MCMcoRooms rooms(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    rooms.OpenLobby("HAWKEYE");
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Listed; }));
    const size_t polls = mco.Asked("lobby_poll");
    REQUIRE(Within(HeardMs, [&] { return mco.Asked("lobby_poll") >= polls + Polls; }));
    CHECK(mco.Asked("redux_stock_status") >= 2);
    CHECK(mco.Asked("redux_stock_status") <= BackedOffMost);

    mco.StockFailing = false;
    const size_t asked = mco.Asked("redux_stock_status");
    REQUIRE(Within(HeardMs, [&] { return mco.Asked("redux_stock_status") == asked + 1; }));
    const size_t answered = mco.Asked("lobby_poll");
    REQUIRE(Within(HeardMs, [&] { return mco.Asked("lobby_poll") >= answered + Polls; }));
    CHECK_EQ(mco.Asked("redux_stock_status"), asked + 1);
}

/// <summary>
/// Review #17: a guest whose every try at its host's match fails (the relay unreachable) is told it couldn't connect,
/// never left reading that it waits for the host to start; the host's next START is tried afresh.
/// </summary>
TEST_CASE("mco rooms: a guest whose every try at its host's match fails is told it couldn't connect, and tries the "
          "host's next match afresh")
{
    constexpr int Tries = 5;
    constexpr auto RetryEvery = std::chrono::milliseconds(20);
    MCService mco;
    const std::string roomId(32, '1');
    mco.AddRoom(OthersRoom(roomId, "Solaris Night"));
    mco.AddPlayer(roomId, "BOB", true, true);
    const auto dials = std::make_shared<std::atomic<int>>(0);
    MCMcoSetup setup = TestSetup(mco, std::make_shared<MCMemoryKeys>());
    setup.MatchRetryEvery = RetryEvery;
    setup.Dial = [dials](const MCMcoApi::MCMatch&) -> MCMcoBridge::MCDial
    {
        return [dials]() -> std::expected<std::unique_ptr<MCMcoBridge::MCStream>, std::string>
        {
            (*dials)++;
            return std::unexpected(std::string("the stand-in relay can't be reached"));
        };
    };

    MCMcoRooms guest(std::move(setup));
    guest.OpenLobby("HAWKEYE");
    REQUIRE(Within(HeardMs, [&] { return guest.Seen().Rooms.size() == 1; }));
    guest.Join(roomId, "");
    REQUIRE(Within(HeardMs, [&] { return guest.Seen().Room.has_value(); }));

    mco.StartMatch(roomId);
    REQUIRE(Within(HeardMs, [&] { return guest.Seen().Refusal == MCMcoRooms::NoMatchText; }));
    CHECK_EQ(dials->load(), Tries);
    CHECK_EQ(guest.Seen().Match, MCMcoMatchStage::None);
    std::this_thread::sleep_for(RetryEvery * 4);
    CHECK_EQ(dials->load(), Tries);

    // The host's next START: tried afresh, its last refusal gone as it is.
    mco.StartMatch(roomId);
    REQUIRE(Within(HeardMs, [&] { return dials->load() > Tries; }));
    REQUIRE(Within(HeardMs, [&] { return dials->load() == 2 * Tries; }));
    REQUIRE(Within(HeardMs, [&] { return guest.Seen().Refusal == MCMcoRooms::NoMatchText; }));
}

/// <summary>
/// Port-only (Redux HD; review WIP 15, MCO 3): a guest's failed tries at one of its host's matches are that match's: the
/// host STARTing again mid-way, the new match has all its own tries before it's said the guest couldn't connect.
/// </summary>
TEST_CASE("mco rooms: a guest's failed tries at its host's match don't carry over into the host's next START")
{
    constexpr int Tries = 5;
    constexpr int FailedFirst = 2;
    constexpr auto RetryEvery = std::chrono::milliseconds(20);
    MCService mco;
    const std::string roomId(32, '1');
    mco.AddRoom(OthersRoom(roomId, "Solaris Night"));
    mco.AddPlayer(roomId, "BOB", true, true);
    const auto dials = std::make_shared<std::atomic<int>>(0);
    MCMcoSetup setup = TestSetup(mco, std::make_shared<MCMemoryKeys>());
    setup.MatchRetryEvery = RetryEvery;
    // The relay unreachable throughout; the host STARTs again as the guest's second try fails.
    setup.Dial = [dials, &mco, roomId](const MCMcoApi::MCMatch&) -> MCMcoBridge::MCDial
    {
        return [dials, &mco, roomId]() -> std::expected<std::unique_ptr<MCMcoBridge::MCStream>, std::string>
        {
            if (++(*dials) == FailedFirst)
            {
                mco.StartMatch(roomId);
            }

            return std::unexpected(std::string("the stand-in relay can't be reached"));
        };
    };

    MCMcoRooms guest(std::move(setup));
    guest.OpenLobby("HAWKEYE");
    REQUIRE(Within(HeardMs, [&] { return guest.Seen().Rooms.size() == 1; }));
    guest.Join(roomId, "");
    REQUIRE(Within(HeardMs, [&] { return guest.Seen().Room.has_value(); }));

    mco.StartMatch(roomId);
    REQUIRE(Within(HeardMs, [&] { return guest.Seen().Refusal == MCMcoRooms::NoMatchText; }));
    CHECK_EQ(dials->load(), FailedFirst + Tries);
    std::this_thread::sleep_for(RetryEvery * 4);
    CHECK_EQ(dials->load(), FailedFirst + Tries);
}

TEST_CASE("mco rooms: an internet game's guest sits quietly in its host's room, READY, plays none of its matches, and "
          "goes without a word")
{
    MCService mco;
    MCMcoRooms host(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    MCMcoRooms guest(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    host.OpenLobby("ANN");
    guest.OpenLobby("BOB");
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Listed && guest.Seen().Listed; }));
    host.HostBoth(SteelRain());
    REQUIRE(Within(HeardMs, [&] { return !OnlyRoom(mco).empty(); }));
    const std::string roomId = OnlyRoom(mco);
    guest.CloseLobby();

    guest.Sit(roomId, "Steel Rain", 6, "K7QF");
    REQUIRE(Within(HeardMs, [&] { return guest.Seen().Seated; }));
    CHECK(!guest.Seen().Room.has_value());
    CHECK(!guest.Seen().ClientId.empty());
    CHECK(mco.SeatOf(roomId, "BOB") == std::optional<bool>(true));
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Room && host.Seen().Room->Players.size() == 2; }));

    // The room's match goes on without the quiet seat's game, which reports it running: its seat stays.
    mco.StartMatch(roomId);
    std::this_thread::sleep_for(std::chrono::milliseconds(10 * PollMost.count()));
    CHECK(guest.Seen().Match == MCMcoMatchStage::None);
    CHECK(guest.Seen().Seated);
    CHECK(mco.SeatOf(roomId, "BOB").has_value());

    guest.Unsit();
    REQUIRE(Within(HeardMs, [&] { return !guest.Seen().Seated; }));
    CHECK(!mco.SeatOf(roomId, "BOB").has_value());

    // Taken out of the room, the seat goes without a word on the screens.
    guest.Sit(roomId, "Steel Rain", 6, "K7QF");
    REQUIRE(Within(HeardMs, [&] { return guest.Seen().Seated; }));
    mco.Kick(roomId, "BOB", "ANN");
    REQUIRE(Within(HeardMs, [&] { return !guest.Seen().Seated; }));
    CHECK(guest.Seen().Left.empty());
    CHECK(!guest.Seen().Room.has_value());
}

namespace
{
    /// <summary>
    /// The internet game's room hosted on both by <paramref name="host"/> (ANN), and <paramref name="guest"/> (BOB) sat
    /// quietly in it: the room's id; empty when it didn't come.
    /// </summary>
    std::string HostedWithSeat(MCService& mco, MCMcoRooms& host, MCMcoRooms& guest)
    {
        host.OpenLobby("ANN");
        guest.OpenLobby("BOB");

        if (!Within(HeardMs, [&] { return host.Seen().Listed && guest.Seen().Listed; }))
        {
            return {};
        }

        host.HostBoth(SteelRain());

        if (!Within(HeardMs, [&] { return !OnlyRoom(mco).empty(); }))
        {
            return {};
        }

        const std::string roomId = OnlyRoom(mco);
        guest.CloseLobby();
        guest.Sit(roomId, "Steel Rain", 6, "K7QF");
        return Within(HeardMs, [&] { return guest.Seen().Seated; }) ? roomId : std::string();
    }

    /// <summary>Whether <paramref name="rooms"/> hosts the internet game's room on both, another than <paramref name="notRoom"/>.</summary>
    bool HostsBoth(const MCMcoRooms& rooms, std::string_view notRoom = {})
    {
        const MCMcoSeen seen = rooms.Seen();
        return seen.Room.has_value() && seen.Room->Hosting && seen.Room->Both && !seen.Room->RoomId.empty() &&
               seen.Room->RoomId != notRoom;
    }
}

/// <summary>
/// SPEC-mco-hosting.md's "When the host leaves", by LEAVE: the host hands the internet game's MCO room to the game's new
/// host's quiet seat (transfer_host) and leaves; that game, the internet game rolled over to it, takes the same room as
/// its own, hosted on both, with MCO's waiting player still in it, then describes it and closes it as it leaves.
/// </summary>
TEST_CASE("mco rooms: an internet game's room is handed on with the game to its new host's quiet seat, the same room, "
          "its waiting players still in it")
{
    MCService mco;
    MCMcoRooms host(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    MCMcoRooms guest(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    const std::string roomId = HostedWithSeat(mco, host, guest);
    REQUIRE(!roomId.empty());
    mco.AddPlayer(roomId, "CLANNER", true);
    const std::string bob = guest.Seen().ClientId;

    // The new host's game waits to be handed the room; the old host hands it on as it leaves.
    guest.TakeBoth(SteelRain());
    host.HandOnBoth(bob);
    REQUIRE(Within(HeardMs, [&] { return HostsBoth(guest); }));
    const MCMcoSeen taken = guest.Seen();
    CHECK_EQ(taken.Room->RoomId, roomId);
    CHECK(!taken.Seated);
    CHECK_EQ(mco.Asked("transfer_host"), size_t{1});
    CHECK_EQ(mco.LastFields("transfer_host")["target_client_id"], bob);
    REQUIRE(Within(HeardMs, [&] { return !host.Seen().Room.has_value() && !mco.SeatOf(roomId, "ANN").has_value(); }));
    CHECK(mco.RoomIds() == std::vector<std::string>{roomId});
    REQUIRE(mco.RoomOf(roomId).has_value());
    CHECK_EQ(mco.RoomOf(roomId)->HostClient, bob);
    CHECK(mco.SeatOf(roomId, "CLANNER").has_value());
    REQUIRE(Within(HeardMs, [&] { return guest.Seen().Room->Players.size() == 2; }));

    // The room is the new host's own: described by it, and closed as it leaves.
    guest.Describe("Arena", 6);
    REQUIRE(Within(HeardMs, [&] { return mco.RoomOf(roomId)->Description == "Arena"; }));
    guest.LeaveBoth();
    REQUIRE(Within(HeardMs, [&] { return mco.RoomIds().empty(); }));
}

/// <summary>
/// SPEC-mco-hosting.md's "When the host leaves", a crash: the game an internet game rolled over to hosts the game's MCO
/// room as a new one when the old host's room is gone (MCO closed it as the host's connection was lost), when it isn't
/// handed on within the wait, or when it had no seat; a hand-on MCO refuses leaves the old host's room to close.
/// </summary>
TEST_CASE(
    "mco rooms: a game an internet game rolled over to hosts a new room when the old host's is gone, isn't handed "
    "on in time, or it had no seat")
{
    const auto keys = [] { return std::make_shared<MCMemoryKeys>(); };

    // The old host crashed: MCO closes its room, and the new host's game hosts its own at once (long before its wait).
    {
        MCService mco;
        MCMcoSetup waiting = TestSetup(mco, keys());
        waiting.HandOnWait = std::chrono::minutes(1);
        MCMcoRooms host(TestSetup(mco, keys()));
        MCMcoRooms guest(std::move(waiting));
        const std::string roomId = HostedWithSeat(mco, host, guest);
        REQUIRE(!roomId.empty());
        guest.TakeBoth(SteelRain());
        mco.HostLeaves(roomId);
        REQUIRE(Within(HeardMs, [&] { return HostsBoth(guest, roomId); }));
        CHECK_EQ(mco.Asked("transfer_host"), size_t{0});
        CHECK_EQ(mco.RoomIds().size(), size_t{1});
        CHECK_EQ(mco.LastFieldsFrom("register_peer", "BOB")["password"], std::string("K7QF"));
    }

    // Not handed on within the wait: the seat let go, and a new room; the old host's hand-on then refused (its new host
    // isn't in its room), its room closes as it leaves.
    {
        MCService mco;
        MCMcoSetup waiting = TestSetup(mco, keys());
        waiting.HandOnWait = std::chrono::milliseconds(200);
        MCMcoRooms host(TestSetup(mco, keys()));
        MCMcoRooms guest(std::move(waiting));
        const std::string roomId = HostedWithSeat(mco, host, guest);
        REQUIRE(!roomId.empty());
        const std::string bob = guest.Seen().ClientId;
        guest.TakeBoth(SteelRain());
        REQUIRE(Within(HeardMs, [&] { return HostsBoth(guest, roomId); }));
        CHECK(!mco.SeatOf(roomId, "BOB").has_value());
        CHECK_EQ(mco.RoomIds().size(), size_t{2});

        host.HandOnBoth(bob);
        REQUIRE(Within(HeardMs, [&] { return mco.RoomIds().size() == 1; }));
        CHECK(!mco.RoomOf(roomId).has_value());
        REQUIRE(Within(HeardMs, [&] { return !host.Seen().Room.has_value(); }));
        CHECK(host.Seen().Left.empty());
        CHECK(HostsBoth(guest, roomId));
    }

    // No seat in the old host's room: a new room at once.
    {
        MCService mco;
        MCMcoRooms solo(TestSetup(mco, keys()));
        solo.OpenLobby("CAT");
        REQUIRE(Within(HeardMs, [&] { return solo.Seen().Listed; }));
        solo.TakeBoth(SteelRain());
        REQUIRE(Within(HeardMs, [&] { return HostsBoth(solo) && !OnlyRoom(mco).empty(); }));
        CHECK_EQ(mco.Asked("transfer_host"), size_t{0});
    }
}

/// <summary>
/// SPEC-mco-hosting.md's "The chat": the internet game's room lines said in MCO's room from each game's own seat, the
/// host's and a guest's quiet one, nothing of it shown; a game with no such seat says nothing there.
/// </summary>
TEST_CASE("mco rooms: an internet game's lines are said in its MCO room from the host's seat and a guest's quiet one, "
          "and nowhere without a seat")
{
    MCService mco;
    MCMcoRooms host(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    MCMcoRooms guest(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    host.OpenLobby("ANN");
    guest.OpenLobby("BOB");
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Listed && guest.Seen().Listed; }));

    // No seat yet: nothing said.
    guest.SayBoth("too early");
    host.HostBoth(SteelRain());
    REQUIRE(Within(HeardMs, [&] { return !OnlyRoom(mco).empty(); }));
    const std::string roomId = OnlyRoom(mco);
    guest.CloseLobby();
    guest.Sit(roomId, "Steel Rain", 6, "K7QF");
    REQUIRE(Within(HeardMs, [&] { return guest.Seen().Seated; }));
    const auto saidBy = [&](std::string_view name, std::string_view text)
    {
        const std::vector<Json> said = mco.MessagesIn(roomId);
        return std::ranges::any_of(said, [&](const Json& line)
                                   { return line.value("username", "") == name && line.value("message", "") == text; });
    };

    host.SayBoth("  gl hf  ");
    guest.SayBoth("on my way");
    REQUIRE(Within(HeardMs, [&] { return saidBy("ANN", "gl hf") && saidBy("BOB", "on my way"); }));
    CHECK(!saidBy("BOB", "too early"));
    CHECK_EQ(mco.Asked("send_message"), size_t{2});
    // Nothing shown as said: the quiet seat has no room, and the host's lines are MCO's copies only.
    CHECK(!guest.Seen().Room.has_value());
    CHECK(std::ranges::none_of(host.Seen().Room->Chat, [](const MCMcoChatLine& line) { return line.Id == 0; }));

    // A blank line isn't sent; nor one MCO refuses said anywhere.
    host.SayBoth("   ");
    mco.ChatRefused = true;
    guest.SayBoth("can anyone hear me");
    REQUIRE(Within(HeardMs, [&] { return mco.Asked("send_message") == 3; }));
    CHECK(!guest.Seen().Room.has_value());
    CHECK(guest.Seen().Seated);
}

TEST_CASE("mco rooms: an internet game's room starts on MCO at LET IN, its bridge open on the game's own port and its "
          "match's name for MCO's players, closes played at the match's end, and leaves MCO quietly for a battle MCO "
          "won't start")
{
    MCService mco;
    MCFakeMcoRelay::MCRelay relay;
    REQUIRE(relay.Port() != 0);
    MCMcoRooms host(TestSetup(mco, std::make_shared<MCMemoryKeys>(), relay));
    MCMcoRooms guest(TestSetup(mco, std::make_shared<MCMemoryKeys>(), relay));
    host.OpenLobby("ANN");
    guest.OpenLobby("BOB");
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Listed && guest.Seen().Listed; }));
    MCMcoBoth both = SteelRain();
    size_t carried = 0;
    both.Carry = [&carried]
    {
        carried++;
        return std::shared_ptr<MCCarriedLink>();
    };

    host.HostBoth(std::move(both));
    REQUIRE(Within(HeardMs, [&] { return !OnlyRoom(mco).empty(); }));
    const std::string roomId = OnlyRoom(mco);

    // Alone in MCO's room, LET IN can't start it: said, the room kept.
    host.StartBoth(false);
    REQUIRE(Within(HeardMs, [&] { return !host.Seen().Refusal.empty(); }));
    CHECK_EQ(host.Seen().Refusal, std::string(MCMcoRooms::LetInFailedText));
    CHECK_EQ(mco.Asked("create_session"), size_t{0});
    CHECK(host.Seen().Room.has_value());

    // With the internet game's guest seated, READY: LET IN starts it, the game already hosting (no wait on its port).
    guest.CloseLobby();
    guest.Sit(roomId, "Steel Rain", 6, "K7QF");
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Room && host.Seen().Room->Players.size() == 2; }));
    REQUIRE_EQ(host.Seen().Refusal, std::string(MCMcoRooms::LetInFailedText));
    host.StartBoth(false);
    // LET IN asks afresh: the last one's failure goes at once (the room says it until then).
    CHECK(host.Seen().Refusal.empty());
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Match == MCMcoMatchStage::Playing; }));
    CHECK(host.Seen().Refusal.empty());
    CHECK_EQ(host.Seen().GamePort, uint16_t{0});
    CHECK_EQ(mco.Asked("create_session"), size_t{1});
    CHECK_EQ(mco.Asked("publish_ready"), size_t{1});
    // MCO's players join the internet game under the match's name, as MCO's relay helper wants (MCMcoSeats::JoinName).
    CHECK(host.Seen().SessionName.starts_with("MCO "));
    CHECK_EQ(host.Seen().SessionName.size(), std::string_view("MCO 0123456789ab").size());
    // Started already: the battle's start asks nothing more; the quiet seat plays none of it.
    host.StartBoth(true);
    std::this_thread::sleep_for(PollMost * 2);
    CHECK_EQ(mco.Asked("create_session"), size_t{1});
    CHECK(guest.Seen().Seated);
    CHECK_EQ(guest.Seen().Match, MCMcoMatchStage::None);

    // The room described during the match (a mission picked, a seat gone): MCO edits no room in a match, so it's told
    // once the match closes, never asked meanwhile.
    const size_t described = mco.Asked("update_room");
    host.Describe("Arena", 4);
    std::this_thread::sleep_for(PollMost * 2);
    CHECK_EQ(mco.Asked("update_room"), described);

    // The match over: closed as played, with the room's engine; the room waits again, then is described.
    host.BothMatchOver();
    REQUIRE(Within(HeardMs, [&] { return mco.Closed().size() == 1; }));
    REQUIRE(Within(HeardMs, [&] { return mco.RoomOf(roomId)->Description == "Arena"; }));
    CHECK_EQ(mco.RoomOf(roomId)->MaxPlayers, 4);
    CHECK_EQ(mco.Asked("update_room"), described + 1);
    CHECK_EQ(mco.Closed()[0].second, std::string(MCFakeMcoService::StockBuild));
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Match == MCMcoMatchStage::None; }));
    CHECK(host.Seen().Room.has_value());
    CHECK(host.Seen().SessionName.empty());

    // The guest gone, the battle's start finds MCO's room alone: it leaves MCO for the battle, without a word.
    guest.Unsit();
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Room && host.Seen().Room->Players.size() == 1; }));
    host.StartBoth(true);
    REQUIRE(Within(HeardMs, [&] { return mco.RoomIds().empty(); }));
    REQUIRE(Within(HeardMs, [&] { return !host.Seen().Room.has_value(); }));
    CHECK(host.Seen().Refusal.empty());
    CHECK(host.Seen().Left.empty());
    CHECK_EQ(mco.Asked("create_session"), size_t{1});
    CHECK_EQ(carried, size_t{0});
}

/// <summary>
/// Review #20: the relay dropping the host's bridge while MCO's players are let in ends the internet game's match: the
/// room waits again, LET IN said to have failed and on again, never stuck in a match no one can reach.
/// </summary>
TEST_CASE("mco rooms: an internet game's match ends as the relay drops its host's bridge, the room waiting again and "
          "LET IN said to have failed")
{
    MCService mco;
    MCFakeMcoRelay::MCRelay relay;
    REQUIRE(relay.Port() != 0);
    MCMcoRooms host(TestSetup(mco, std::make_shared<MCMemoryKeys>(), relay));
    MCMcoRooms guest(TestSetup(mco, std::make_shared<MCMemoryKeys>(), relay));
    const std::string roomId = HostedWithSeat(mco, host, guest);
    REQUIRE(!roomId.empty());
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Room && host.Seen().Room->Players.size() == 2; }));

    host.StartBoth(false);
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Match == MCMcoMatchStage::Playing; }));

    // The relay drops the host: the match is called off on MCO, the room kept, LET IN's failure said.
    relay.Close("host");
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Match == MCMcoMatchStage::None; }));
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Refusal == MCMcoRooms::LetInFailedText; }));
    CHECK_EQ(mco.Closed().size(), size_t{1});
    CHECK(host.Seen().Room.has_value());
    CHECK(host.Seen().SessionName.empty());

    // LET IN again starts a new match.
    host.StartBoth(false);
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Match == MCMcoMatchStage::Playing; }));
    CHECK_EQ(mco.Asked("create_session"), size_t{2});
}

namespace
{
    /// <summary>The scratch folders' group for the sign-in's file.</summary>
    constexpr std::string_view KeysGroup = "mco_keys_tests";

    /// <summary>A guest's sign-in as MCO could give it, named <paramref name="name"/>.</summary>
    MCMcoKept GuestKept(std::string name)
    {
        return {.ClientId = std::string(MCMcoApi::ClientIdDigits, 'a'),
                .PeerToken = std::string(MCMcoApi::TokenDigits, 'b'),
                .Username = std::move(name)};
    }

    /// <summary>Writes <paramref name="text"/> as the whole of <paramref name="file"/>.</summary>
    void WriteWhole(const std::filesystem::path& file, std::string_view text)
    {
        std::ofstream out(file, std::ios::binary | std::ios::trunc);
        out << text;
        REQUIRE(out.good());
    }
}

TEST_CASE("mco rooms: the sign-in is kept in the user folder's file, only its owner may read it, a later start reads "
          "it back and SIGN OUT removes it")
{
    const MCScratchFolder scratch(KeysGroup, "kept");
    // The user folder not made yet: the first save makes it.
    const std::filesystem::path user = scratch.Path() / "user";
    const std::filesystem::path file = user / MCMcoKeysFile::FileName;
    MCMcoKeysFile keys(user);
    CHECK(!keys.Load().has_value());

    const MCMcoKept guest = GuestKept("HAWKEYE");
    REQUIRE(keys.Save(guest));
    CHECK(MCMcoKeysFile(user).Load() == guest);
    CHECK(!std::filesystem::exists(std::filesystem::path(file).concat(".writing")));
#ifndef _WIN32
    CHECK(std::filesystem::status(file).permissions() ==
          (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write));
#endif

    // An account's in its place.
    const MCMcoKept account{.ClientId = std::string(MCMcoApi::ClientIdDigits, 'c'),
                            .PeerToken = std::string(MCMcoApi::TokenDigits, 'd'),
                            .AccountToken = std::string(MCMcoApi::TokenDigits, 'e'),
                            .Username = "FALCON"};
    REQUIRE(keys.Save(account));
    CHECK(MCMcoKeysFile(user).Load() == account);

    keys.Erase();
    CHECK(!std::filesystem::exists(file));
    CHECK(!MCMcoKeysFile(user).Load().has_value());
    // Signed out already: nothing to remove.
    keys.Erase();
}

TEST_CASE("mco rooms: a sign-in file that isn't one reads as none, and the next sign-in kept replaces it")
{
    const MCScratchFolder scratch(KeysGroup, "unread");
    const std::filesystem::path file = scratch.Path() / MCMcoKeysFile::FileName;
    MCMcoKeysFile keys(scratch.Path());

    WriteWhole(file, "not a sign-in");
    CHECK(!keys.Load().has_value());
    WriteWhole(file, MCMcoKeptText({.ClientId = "short", .PeerToken = std::string(MCMcoApi::TokenDigits, 'b')}));
    CHECK(!keys.Load().has_value());
    // Too long to be one, whatever it starts with.
    WriteWhole(file, MCMcoKeptText(GuestKept("HAWKEYE")) + std::string(8192, ' '));
    CHECK(!keys.Load().has_value());

    // A save cut short at an earlier start, readable by anyone: the next save is made anew.
    const std::filesystem::path writing = std::filesystem::path(file).concat(".writing");
    WriteWhole(writing, "{\"client_id\":");
#ifndef _WIN32
    std::filesystem::permissions(writing, std::filesystem::perms::others_read, std::filesystem::perm_options::add);
#endif
    REQUIRE(keys.Save(GuestKept("FALCON")));
    CHECK(keys.Load() == GuestKept("FALCON"));
    CHECK(!std::filesystem::exists(writing));
}

TEST_CASE("mco rooms: a guest kept in the user folder's file is back at the next start without asking MCO")
{
    const MCScratchFolder scratch(KeysGroup, "resumed");
    MCService mco;

    {
        MCMcoRooms guest(TestSetup(mco, std::make_shared<MCMcoKeysFile>(scratch.Path())));
        guest.OpenLobby();
        guest.PlayAsGuest("HAWKEYE");
        REQUIRE(Within(HeardMs, [&] { return guest.Seen().Account == MCMcoAccount::Guest && guest.Seen().Listed; }));
    }

    const size_t registered = mco.Asked("register_peer");
    MCMcoRooms later(TestSetup(mco, std::make_shared<MCMcoKeysFile>(scratch.Path())));
    later.Resume();
    REQUIRE(Within(HeardMs, [&] { return later.Seen().Account == MCMcoAccount::Guest; }));
    CHECK_EQ(later.Seen().Username, std::string("HAWKEYE"));
    CHECK_EQ(mco.Asked("register_peer"), registered);
}

/// <summary>
/// SPEC-mco-hosting.md's "The switch" with its rooms off and its hosts on: INTERNET never opens MCO's lobby, yet the
/// internet game is hosted there by the sign-in kept from the last start (never a new guest saved over it), and a guest
/// sits in its room as a guest under its player's name.
/// </summary>
TEST_CASE("mco rooms: an internet game hosted and sat in with MCO's lobby never opened takes the kept sign-in, never "
          "a new guest over it")
{
    MCService mco;
    const auto keys = std::make_shared<MCMemoryKeys>();
    std::string kept;

    {
        MCMcoRooms first(TestSetup(mco, keys));
        first.OpenLobby("ANN");
        REQUIRE(Within(HeardMs, [&] { return first.Seen().Listed; }));
        REQUIRE(keys->Load().has_value());
        kept = keys->Load()->ClientId;
    }

    // The next start: no lobby, the game hosted on both all the same, as the guest kept.
    MCMcoRooms host(TestSetup(mco, keys));
    MCMcoBoth both = SteelRain();
    both.GuestName = "ANN";
    host.HostBoth(std::move(both));
    REQUIRE(Within(HeardMs, [&] { return HostsBoth(host) && !OnlyRoom(mco).empty(); }));
    CHECK_EQ(host.Seen().ClientId, kept);
    REQUIRE(keys->Load().has_value());
    CHECK_EQ(keys->Load()->ClientId, kept);
    CHECK(!host.Seen().Busy);

    // A guest whose lobby never opened sits in it, a guest under its player's name.
    const std::string roomId = OnlyRoom(mco);
    MCMcoRooms guest(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    guest.Sit(roomId, "Steel Rain", 6, "K7QF", "BOB");
    REQUIRE(Within(HeardMs, [&] { return guest.Seen().Seated; }));
    CHECK(mco.SeatOf(roomId, "BOB").has_value());
    CHECK_EQ(guest.Seen().Username, std::string("BOB"));
}

/// <summary>
/// SPEC-mco-hosting.md's "When MCO doesn't answer": a host whose guest MCO signs out (peer_auth_failed) while the
/// internet game lives plays as a guest again under the host's name at its next try, quietly, and the game's room is
/// hosted there again; its tries don't each give up at once on the token MCO took away.
/// </summary>
TEST_CASE("mco rooms: an internet game's host MCO signed out plays as a guest again at its next try, and the room is "
          "hosted there again")
{
    MCService mco;
    MCMcoRooms host(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    host.OpenLobby("ANN");
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Listed; }));
    MCMcoBoth both = SteelRain();
    both.GuestName = "ANN";
    host.HostBoth(both);
    REQUIRE(Within(HeardMs, [&] { return HostsBoth(host); }));
    const std::string first = host.Seen().Room->RoomId;
    const std::string firstClient = host.Seen().ClientId;

    // MCO forgets the host's guest: the room's poll is refused, and the room is let go with the sign-in.
    mco.ForgetPlayer("ANN");
    REQUIRE(Within(HeardMs, [&] { return !host.Seen().Room.has_value(); }));
    CHECK(host.Seen().Account == MCMcoAccount::SignedOut);

    // The host's next try: a guest again under its name, and the room hosted.
    host.HostBoth(both);
    REQUIRE(Within(HeardMs, [&] { return HostsBoth(host, first); }));
    const MCMcoSeen again = host.Seen();
    CHECK(again.Account == MCMcoAccount::Guest);
    CHECK_EQ(again.Username, std::string("ANN"));
    CHECK(again.ClientId != firstClient);
    CHECK(!again.Busy);
    CHECK(!again.BothUnreachable);
}

/// <summary>
/// Port-only (Redux HD): a guest MCO signs out while it sits quietly in its host's room loses the seat with the sign-in,
/// whole: the next room it joins from INTERNET shows its players and its chat, as any room does.
/// </summary>
TEST_CASE("mco rooms: a guest MCO signs out in its quiet seat joins its next room afresh, the room's players and chat "
          "shown")
{
    MCService mco;
    MCMcoRooms host(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    MCMcoRooms guest(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    const std::string roomId = HostedWithSeat(mco, host, guest);
    REQUIRE(!roomId.empty());

    // MCO forgets BOB's guest: the quiet seat's poll is refused, and the seat goes with the sign-in.
    mco.ForgetPlayer("BOB");
    REQUIRE(Within(HeardMs, [&] { return guest.Seen().Account == MCMcoAccount::SignedOut; }));
    CHECK(!guest.Seen().Seated);
    CHECK_EQ(guest.Seen().SeatRoom, roomId);

    // INTERNET again: a guest anew, and a launcher's room joined is shown whole.
    const std::string otherId(MCMcoApi::ClientIdDigits, '1');
    mco.AddRoom(OthersRoom(otherId, "Solaris Night"));
    mco.AddPlayer(otherId, "CAT", true, true);
    mco.Say(otherId, "CAT", "hello there");
    guest.OpenLobby("BOB");
    REQUIRE(Within(HeardMs,
                   [&]
                   {
                       const MCMcoSeen seen = guest.Seen();
                       return seen.Account == MCMcoAccount::Guest && seen.Listed &&
                              std::ranges::any_of(seen.Rooms,
                                                  [&](const MCMcoApi::MCRoom& room) { return room.RoomId == otherId; });
                   }));
    guest.Join(otherId, "");
    REQUIRE(Within(HeardMs,
                   [&]
                   {
                       const std::optional<MCMcoRoomSeen> room = guest.Seen().Room;
                       return room.has_value() && room->Players.size() == 2 &&
                              std::ranges::any_of(room->Chat,
                                                  [](const MCMcoChatLine& line) { return line.Text == "hello there"; });
                   }));
    CHECK_EQ(guest.Seen().Room->Host, std::string("CAT"));
}

/// <summary>
/// SPEC-mco-hosting.md's "When MCO doesn't answer": the internet game's room given up after its polls fail says MCO
/// isn't answering (MCMcoSeats lets its waiting players go and says so); hosted again once MCO answers, it no longer does.
/// </summary>
TEST_CASE("mco rooms: an internet game's room given up as MCO stops answering says so until it's hosted there again")
{
    MCService mco;
    MCMcoRooms host(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    host.OpenLobby("ANN");
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Listed; }));
    host.HostBoth(SteelRain());
    REQUIRE(Within(HeardMs, [&] { return HostsBoth(host); }));
    const std::string first = host.Seen().Room->RoomId;
    CHECK(!host.Seen().BothUnreachable);

    mco.Unreachable = true;
    REQUIRE(Within(HeardMs, [&] { return !host.Seen().Room.has_value(); }));
    CHECK(host.Seen().BothUnreachable);
    CHECK(host.Seen().Left.empty());

    mco.Unreachable = false;
    host.HostBoth(SteelRain());
    REQUIRE(Within(HeardMs, [&] { return HostsBoth(host, first); }));
    CHECK(!host.Seen().BothUnreachable);
}

/// <summary>
/// MCO's retry_after: a poll MCO refuses as too busy waits as long as MCO asked before the next, and the launcher's
/// cadence (about once a second; 20-30 ms here) is back once MCO answers.
/// </summary>
TEST_CASE("mco rooms: a poll MCO turns away as too busy waits as long as MCO asks before the next, then polls at its "
          "cadence again")
{
    constexpr int BusySeconds = 1;
    // A poll turned away within the first of these (each comes every 20-30 ms), then well within the second it asked.
    constexpr auto FirstTurnedAway = std::chrono::milliseconds(100);
    constexpr auto WellWithinWait = std::chrono::milliseconds(500);
    constexpr size_t PollsAtCadence = 5;
    MCService mco;
    MCMcoRooms rooms(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    rooms.OpenLobby("ANN");
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Listed; }));

    // Turned away: the next poll waits the second MCO asked (at the cadence, some twenty would come meanwhile).
    mco.BusyForSeconds = BusySeconds;
    std::this_thread::sleep_for(FirstTurnedAway);
    const size_t turnedAway = mco.Asked("lobby_poll");
    std::this_thread::sleep_for(WellWithinWait);
    CHECK_EQ(mco.Asked("lobby_poll"), turnedAway);

    // Answered again: back at its cadence.
    mco.BusyForSeconds = 0;
    REQUIRE(Within(HeardMs, [&] { return mco.Asked("lobby_poll") >= turnedAway + PollsAtCadence; }));
    CHECK(rooms.Seen().Listed);
}

TEST_CASE("mco rooms: each failure in a row waits twice as long before MCO is asked again, about half a minute at most")
{
    constexpr auto Cadence = std::chrono::milliseconds(1000);
    CHECK_EQ(MCMcoRooms::FailureGap(Cadence, 0), Cadence);
    CHECK_EQ(MCMcoRooms::FailureGap(Cadence, 1), Cadence);
    CHECK_EQ(MCMcoRooms::FailureGap(Cadence, 2), Cadence * 2);
    CHECK_EQ(MCMcoRooms::FailureGap(Cadence, 3), Cadence * 4);
    CHECK_EQ(MCMcoRooms::FailureGap(Cadence, MCMcoRooms::FailureDoublingsMost + 1), Cadence * 32);
    CHECK_EQ(MCMcoRooms::FailureGap(Cadence, 1000), Cadence * 32);
}

/// <summary>
/// Port-only (Redux HD): MCO failing at once with no retry_after (a server error) isn't asked at the launcher's cadence
/// throughout: each poll in a row it fails waits twice as long before the next, and its cadence is back once it answers.
/// </summary>
TEST_CASE("mco rooms: polls MCO fails at once without asking to wait come further apart each time, and at its "
          "cadence once it answers")
{
    // At the cadence (20-30 ms here) some forty would come in a second; doubling from it, about six.
    constexpr auto Watched = std::chrono::milliseconds(1000);
    constexpr size_t BackedOffMost = 10;
    constexpr size_t PollsAtCadence = 5;
    MCService mco;
    MCMcoRooms rooms(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    rooms.OpenLobby("ANN");
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().Listed; }));

    mco.PollsFailing = true;
    const size_t before = mco.Asked("lobby_poll");
    std::this_thread::sleep_for(Watched);
    const size_t failed = mco.Asked("lobby_poll") - before;
    CHECK(failed >= 2);
    CHECK(failed <= BackedOffMost);
    CHECK(!rooms.Seen().LobbyTrouble.empty());

    mco.PollsFailing = false;
    REQUIRE(Within(HeardMs, [&] { return rooms.Seen().LobbyTrouble.empty(); }));
    const size_t answered = mco.Asked("lobby_poll");
    REQUIRE(Within(HeardMs, [&] { return mco.Asked("lobby_poll") >= answered + PollsAtCadence; }));
}

/// <summary>
/// Port-only (Redux HD): a room is given up after its polls have failed for a time (MCMcoSetup::RoomLostAfter), not a
/// number of them: MCO asking each to wait a second gives the room up within a few seconds, not ten polls' ten.
/// </summary>
TEST_CASE("mco rooms: a room whose polls MCO keeps turning away is given up after a time, not a count of them")
{
    constexpr int BusySeconds = 1;
    constexpr int GivenUpWithinMs = 4000;
    MCService mco;
    MCMcoSetup setup = TestSetup(mco, std::make_shared<MCMemoryKeys>());
    setup.RoomLostAfter = std::chrono::milliseconds(500);
    MCMcoRooms host(std::move(setup));
    host.OpenLobby("ANN");
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Listed; }));
    host.HostBoth(SteelRain());
    REQUIRE(Within(HeardMs, [&] { return HostsBoth(host); }));

    mco.BusyForSeconds = BusySeconds;
    CHECK(Within(GivenUpWithinMs, [&] { return !host.Seen().Room.has_value(); }));
    CHECK(host.Seen().BothUnreachable);
    mco.BusyForSeconds = 0;
}

/// <summary>
/// Port-only (Redux HD; review WIP 15, MCO 5): a room whose poll MCO turns away asking to wait long (its two minutes) is
/// given up once its polls have failed for MCMcoSetup::RoomLostAfter, not at the next poll, so the internet game's
/// waiting cards go in time.
/// </summary>
TEST_CASE("mco rooms: a room MCO asks to wait long for is given up after the room's time, not at its next poll")
{
    constexpr int BusySeconds = 120;
    constexpr int GivenUpWithinMs = 3000;
    MCService mco;
    MCMcoRooms host(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    host.OpenLobby("ANN");
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Listed; }));
    host.HostBoth(SteelRain());
    REQUIRE(Within(HeardMs, [&] { return HostsBoth(host); }));

    mco.BusyForSeconds = BusySeconds;
    const size_t polls = mco.Asked("room_poll");
    CHECK(Within(GivenUpWithinMs, [&] { return !host.Seen().Room.has_value(); }));
    CHECK(host.Seen().BothUnreachable);
    CHECK(mco.Asked("room_poll") <= polls + 1);
    mco.BusyForSeconds = 0;
}

/// <summary>
/// Port-only (Redux HD): a room description MCO turns away asking to wait (retry_after) isn't asked again before then,
/// however often its polls are answered meanwhile; once due, it's asked and taken.
/// </summary>
TEST_CASE("mco rooms: an internet game's room description MCO asks to wait for is asked again only once that's passed")
{
    constexpr int WaitSeconds = 1;
    constexpr auto WellWithinWait = std::chrono::milliseconds(600);
    MCService mco;
    MCMcoRooms host(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    host.OpenLobby("ANN");
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Listed; }));
    host.HostBoth(SteelRain());
    REQUIRE(Within(HeardMs, [&] { return HostsBoth(host) && !OnlyRoom(mco).empty(); }));
    const std::string roomId = OnlyRoom(mco);

    mco.UpdateRoomBusy = 1;
    mco.UpdateRoomRetryAfter = WaitSeconds;
    host.Describe("Arena", 4);
    REQUIRE(Within(HeardMs, [&] { return mco.Asked("update_room") == 1; }));
    const size_t polled = mco.Asked("room_poll");
    std::this_thread::sleep_for(WellWithinWait);
    CHECK(mco.Asked("room_poll") > polled);
    CHECK_EQ(mco.Asked("update_room"), size_t{1});

    // A newer description meanwhile waits too, and is the one asked.
    host.Describe("Bunker", 4);
    REQUIRE(Within(HeardMs, [&] { return mco.RoomOf(roomId)->Description == "Bunker"; }));
    CHECK_EQ(mco.Asked("update_room"), size_t{2});
    CHECK_EQ(mco.RoomOf(roomId)->MaxPlayers, 4);
}

/// <summary>
/// SPEC-mco-hosting.md's "Seats": the internet game's room's description and most players MCO was too busy to take
/// are asked again at its next poll's answer, so MCO's room never takes more players than the game has room for.
/// </summary>
TEST_CASE("mco rooms: an internet game's room description MCO was too busy for is asked again until it's taken")
{
    MCService mco;
    MCMcoRooms host(TestSetup(mco, std::make_shared<MCMemoryKeys>()));
    host.OpenLobby("ANN");
    REQUIRE(Within(HeardMs, [&] { return host.Seen().Listed; }));
    host.HostBoth(SteelRain());
    REQUIRE(Within(HeardMs, [&] { return HostsBoth(host) && !OnlyRoom(mco).empty(); }));
    const std::string roomId = OnlyRoom(mco);

    mco.UpdateRoomBusy = 1;
    host.Describe("Arena", 4);
    REQUIRE(Within(HeardMs, [&] { return mco.RoomOf(roomId)->MaxPlayers == 4; }));
    CHECK_EQ(mco.RoomOf(roomId)->Description, std::string("Arena"));
    CHECK_EQ(mco.Asked("update_room"), size_t{2});
}

namespace
{
    /// <summary>A transfer whose every request MCO accepts and never answers, until it's cancelled (or a long while).</summary>
    class MCStalledTransfer final : public MCHttpSource::MCGet
    {
    public:
        /// <summary>Longer than any test waits, and the real transfers' 30 s idle timeout's stand-in.</summary>
        static constexpr auto StallFor = std::chrono::seconds(20);

        std::expected<void, MCHttpSource::MCGetError> Get(const std::string& url, uint64_t /*from*/,
                                                          MCHttpSource::MCReply& reply) override
        {
            return Post(url, {}, reply);
        }

        std::expected<void, MCHttpSource::MCGetError> Post(const std::string& /*url*/,
                                                           const MCHttpSource::MCPost& /*post*/,
                                                           MCHttpSource::MCReply& /*reply*/) override
        {
            std::unique_lock lock(_Lock);
            Asked = true;
            _Woken.wait_for(lock, StallFor, [this] { return _Cancelled; });
            return std::unexpected(MCHttpSource::MCGetError{.Reason = "stopped"});
        }

        void Cancel() override
        {
            {
                const std::scoped_lock lock(_Lock);
                _Cancelled = true;
            }

            _Woken.notify_all();
        }

        /// <summary>A request is under way (or was).</summary>
        std::atomic<bool> Asked = false;

    private:
        std::mutex _Lock;
        std::condition_variable _Woken;
        bool _Cancelled = false;
    };
}

/// <summary>
/// Quitting never waits on MCO: a request under way when MCO in the game stops (MCO accepted it and stalls) is cut
/// short, so the game's exit isn't held up to the transfer's 30 s.
/// </summary>
TEST_CASE("mco rooms: quitting cuts short a request MCO stalls on rather than waiting for it")
{
    constexpr auto QuitMost = std::chrono::seconds(5);
    MCService mco;
    MCStalledTransfer* stalled = nullptr;
    MCMcoSetup setup = TestSetup(mco, std::make_shared<MCMemoryKeys>());
    setup.Get = [&stalled]
    {
        auto transfer = std::make_unique<MCStalledTransfer>();
        stalled = transfer.get();
        return transfer;
    };

    auto rooms = std::make_unique<MCMcoRooms>(std::move(setup));
    rooms->OpenLobby("ANN");
    REQUIRE(stalled != nullptr);
    REQUIRE(Within(HeardMs, [&] { return stalled->Asked.load(); }));

    const Clock::time_point quit = Clock::now();
    rooms.reset();
    CHECK(Clock::now() - quit < QuitMost);
}
