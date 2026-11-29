#include "stdafx.h"
#include "MCFileSizeLimit.h"
#include "MCTest.h"
#include "lib/MCRandomId.h"
#include "network/MCInternetCopy.h"
#include "platform/MCFileSystem.h"
#include "platform/MCServiceSignaling.h"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <thread>

// The service's signals over its WebSockets (platform/MCServiceSignaling), each socket a scripted one: what the game
// sends the service, and what it makes of what the service sends, the malformed included; a dropped socket coming back
// to its place. The real sockets and service are the internet games' trial's (MCIceTrial: --ice-trial), and the
// service's own checks (tools/cloudflare/games in the workspace).

namespace
{
    constexpr std::string_view Service = "wss://service.test";
    constexpr std::string_view GameCode = "K7QF";
    constexpr std::string_view Guest = "g3";
    constexpr uint32_t GuestNumber = 3;
    constexpr uint32_t LinkNumber = 1;
    /// <summary>Longer than any signal the service passes (32 KB).</summary>
    constexpr size_t TooLongText = 33 * 1024;

    constexpr std::string_view Token = "0123456789abcdef0123456789abcdef";
    const MCServiceIdentity Identity{.Copy = "a1b2c3d4e5f60718293a4b5c6d7e8f90", .Version = "0.6.0 (812)"};
    /// <summary>Each socket's address ends with the protocol, the copy and its version (a space and brackets escaped).</summary>
    constexpr std::string_view Query = "?proto=1&copy=a1b2c3d4e5f60718293a4b5c6d7e8f90&v=0.6.0%20%28812%29";
    const std::string HostUrl = std::format("{}/host{}", Service, Query);
    const std::string JoinUrl = std::format("{}/join/K7QF{}", Service, Query);
    const std::string BackUrl = std::format("{}/game/K7QF{}&token={}", Service, Query, Token);
    const std::string TakeoverUrl = std::format("{}/takeover/K7QF{}&token={}", Service, Query, Token);

    constexpr std::string_view HostedMessage =
        R"({"t":"hosted","game":"K7QF","token":"0123456789abcdef0123456789abcdef",)"
        R"("ice":{"stun":["stun.cloudflare.com:3478"],"relays":[]}})";
    constexpr std::string_view GuestMessage =
        R"({"t":"guest","guest":"g3","ice":{"stun":["stun.cloudflare.com:3478"],)"
        R"("relays":[{"host":"turn.cloudflare.com","port":3478,"user":"u","password":"p"}]}})";
    constexpr std::string_view JoinedMessage =
        R"({"t":"joined","game":"K7QF","guest":"g1","token":"0123456789abcdef0123456789abcdef",)"
        R"("ice":{"stun":["stun.cloudflare.com:3478"],)"
        R"("relays":[{"host":"turn.cloudflare.com","port":443,"user":"u2","password":"p2"}]}})";
    /// <summary>The joined message saying the game is public, or private (the host's room's as the guest joins).</summary>
    std::string JoinedSaying(bool isPublic)
    {
        std::string joined(JoinedMessage);
        joined.insert(joined.size() - 1, std::format(R"(,"public":{})", isPublic));
        return joined;
    }

    /// <summary>A dropped socket tries to come back at once, and its place waits long past the test.</summary>
    const MCServiceComeback AtOnce{.PlaceKept = std::chrono::hours(1), .Tries = {}};

    /// <summary>
    /// The service's end of a scripted socket, which the test plays: what the game sent, what arrives for it, its state.
    /// The socket and the test share it, so it outlives a socket the signaling lets go.
    /// </summary>
    struct MCScriptedEnd
    {
        std::vector<MCWebSocket::Message> Sent;
        std::vector<MCWebSocket::Message> Arrived;
        MCWebSocket::State Now = MCWebSocket::State::Open;
        size_t Waiting = 0;
        /// <summary>Closed as a drop (CloseAway), its place kept.</summary>
        bool Away = false;
    };

    /// <summary>A socket whose far end the test plays (<see cref="MCScriptedEnd"/>).</summary>
    class MCScriptedSocket final : public MCWebSocket
    {
    public:
        explicit MCScriptedSocket(std::shared_ptr<MCScriptedEnd> end) : _End(std::move(end)) {}

        void SendText(std::string_view text) override { _End->Sent.push_back({false, std::string(text)}); }
        void SendBinary(std::span<const uint8_t> bytes) override
        {
            _End->Sent.push_back({true, {bytes.begin(), bytes.end()}});
        }

        std::vector<Message> Take() override { return std::exchange(_End->Arrived, {}); }
        State GetState() const override { return _End->Now; }
        std::string WhyClosed() const override { return "closed (1000)"; }
        size_t Unsent() const override { return _End->Waiting; }
        void Close() override { _End->Now = State::Closed; }

        void CloseAway() override
        {
            _End->Now = State::Closed;
            _End->Away = true;
        }

    private:
        std::shared_ptr<MCScriptedEnd> _End;
    };

    /// <summary>Opens scripted sockets, keeping each one's far end by its address for the test.</summary>
    struct MCScriptedService
    {
        /// <summary>Each socket opened, by its address: the signaling owns the sockets, the test shares their ends.</summary>
        std::vector<std::pair<std::string, std::shared_ptr<MCScriptedEnd>>> Opened;

        MCWebSocketOpener Opener()
        {
            return [this](const std::string& url)
            {
                auto end = std::make_shared<MCScriptedEnd>();
                Opened.emplace_back(url, end);
                return std::make_unique<MCScriptedSocket>(std::move(end));
            };
        }

        /// <summary>The far end of the latest socket opened to <paramref name="url"/>.</summary>
        MCScriptedEnd& At(std::string_view url)
        {
            const auto found = std::ranges::find_if(Opened.rbegin(), Opened.rend(),
                                                    [&](const auto& entry) { return entry.first == url; });
            REQUIRE(found != Opened.rend());
            return *found->second;
        }

        size_t OpenedTo(std::string_view url) const
        {
            return static_cast<size_t>(
                std::ranges::count_if(Opened, [&](const auto& entry) { return entry.first == url; }));
        }
    };

    MCWebSocket::Message Text(std::string_view text)
    {
        return {false, std::string(text)};
    }

    MCWebSocket::Message Binary(std::initializer_list<uint32_t> numbers, std::string_view bytes)
    {
        MCWebSocket::Message message{true, {}};

        for (const uint32_t number : numbers)
        {
            for (int shift = 0; shift < 32; shift += 8)
            {
                message.Data.push_back(static_cast<char>(number >> shift));
            }
        }

        message.Data += bytes;
        return message;
    }

    std::span<const uint8_t> Bytes(std::string_view text)
    {
        return std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size());
    }

    const MCIceLink::Signal Offer{.Kind = "offer", .Text = "v=0", .Mid = ""};

    bool AllGone(const std::vector<MCIceSignaling::Heard>& heard)
    {
        return std::ranges::all_of(heard, [](const MCIceSignaling::Heard& one)
                                   { return !one.Signal.has_value() && one.Bytes.empty(); });
    }
}

TEST_CASE(
    "service signaling: a host's game and its code, the relays for each guest, its signals and bytes, and a leaving")
{
    MCScriptedService service;
    MCServiceSignaling signaling(std::string(Service), service.Opener(), Identity, true);
    signaling.Host();
    MCScriptedEnd& host = service.At(HostUrl);
    CHECK(!signaling.HostedCode().has_value());

    // The room set before the service answered goes once the game is made.
    const MCServiceRoom room{
        .Name = "BOB'S GAME", .Public = true, .Max = 4, .Players = {"BOB"}, .Mission = "", .Battle = false};
    signaling.SetRoom(room);
    CHECK(host.Sent.empty());
    host.Arrived.push_back(Text(HostedMessage));
    CHECK(signaling.Take().empty());
    CHECK(signaling.HostedCode() == std::optional<std::string>(GameCode));
    REQUIRE_EQ(host.Sent.size(), size_t{1});
    CHECK_EQ(host.Sent[0].Data, std::string(R"({"battle":false,"max":4,"mission":"","name":"BOB'S GAME",)"
                                            R"("players":["BOB"],"public":true,"t":"room"})"));
    signaling.SetRoom(room);
    CHECK_EQ(host.Sent.size(), size_t{1});
    host.Sent.clear();

    // Each guest's links start with the relays the service made for that guest; others with STUN alone.
    host.Arrived.push_back(Text(GuestMessage));
    CHECK(signaling.Take().empty());
    const MCIceLink::Settings settings = signaling.LinkSettings(Guest);
    CHECK(settings.RelayOnly);
    CHECK(settings.Stun == std::vector<std::string>{"stun.cloudflare.com:3478"});
    REQUIRE_EQ(settings.Relays.size(), size_t{1});
    CHECK_EQ(settings.Relays[0].Port, uint16_t{3478});
    CHECK_EQ(settings.Relays[0].User, std::string("u"));
    CHECK(signaling.LinkSettings("g4").Relays.empty());
    CHECK(signaling.LinkSettings("g4").RelayOnly);

    // A guest's signal, then its bytes on a link the service carries, then its leaving.
    host.Arrived.push_back(Text(R"({"t":"signal","guest":"g3","link":1,"kind":"offer","text":"v=0","mid":""})"));
    host.Arrived.push_back(Binary({GuestNumber, LinkNumber}, "abc"));
    host.Arrived.push_back(Text(R"({"t":"left","guest":"g3"})"));
    const std::vector<MCIceSignaling::Heard> heard = signaling.Take();
    REQUIRE_EQ(heard.size(), size_t{3});
    CHECK(heard[0].Sender == MCIceSignaling::From::Guest);
    CHECK_EQ(heard[0].Peer, std::string(Guest));
    CHECK_EQ(heard[0].Link, LinkNumber);
    CHECK(heard[0].Signal == std::optional(Offer));
    CHECK(!heard[1].Signal.has_value());
    CHECK_EQ(std::string(heard[1].Bytes.begin(), heard[1].Bytes.end()), std::string("abc"));
    CHECK_EQ(heard[1].Link, LinkNumber);
    CHECK(!heard[2].Signal.has_value());
    CHECK(heard[2].Bytes.empty());
    CHECK_EQ(heard[2].Peer, std::string(Guest));

    // What the host says goes to that guest, by its name, and its bytes by its number.
    signaling.ToGuest(Guest, LinkNumber, {.Kind = "answer", .Text = "v=0 a", .Mid = "0"});
    signaling.BytesToGuest(Guest, LinkNumber, Bytes("xyz"));
    signaling.BytesToGuest("not a guest", LinkNumber, Bytes("xyz"));
    REQUIRE_EQ(host.Sent.size(), size_t{2});
    CHECK(!host.Sent[0].Binary);
    CHECK_EQ(host.Sent[0].Data,
             std::string(R"({"guest":"g3","kind":"answer","link":1,"mid":"0","t":"signal","text":"v=0 a"})"));
    CHECK(host.Sent[1].Binary);
    CHECK_EQ(host.Sent[1].Data, Binary({GuestNumber, LinkNumber}, "xyz").Data);

    // A name the service won't list, until the room's name changes.
    host.Arrived.push_back(Text(R"({"t":"name"})"));
    CHECK(signaling.Take().empty());
    CHECK(signaling.NameRefused());
    signaling.SetRoom({.Name = "ANOTHER", .Public = true, .Max = 4, .Players = {"BOB"}});
    CHECK(!signaling.NameRefused());

    // The host's network lists enough public games: this one plays by its code, unlisted, and stays public.
    CHECK(!signaling.Unlisted());
    host.Sent.clear();
    host.Arrived.push_back(Text(R"({"t":"unlisted"})"));
    CHECK(signaling.Take().empty());
    CHECK(signaling.Unlisted());
    CHECK(!signaling.Refusal().has_value());
    signaling.SetRoom({.Name = "ANOTHER", .Public = true, .Max = 4, .Players = {"BOB", "ANN"}});
    REQUIRE_EQ(host.Sent.size(), size_t{1});
    CHECK(host.Sent[0].Data.contains(R"("public":true)"));
    CHECK(signaling.LinkSettings(Guest).RelayOnly);

    // Port-only (SPEC-menus.md, "In the room"): a host's goodbye takes its room off the list, the room otherwise as it
    // stands; once only.
    host.Sent.clear();
    signaling.Unlist();
    REQUIRE_EQ(host.Sent.size(), size_t{1});
    CHECK_EQ(host.Sent[0].Data, std::string(R"({"battle":false,"max":4,"mission":"","name":"ANOTHER",)"
                                            R"("players":["BOB","ANN"],"public":false,"t":"room"})"));
    signaling.Unlist();
    CHECK_EQ(host.Sent.size(), size_t{1});
}

/// <summary>
/// The host's room goes as the service takes it (its budget: 8 at once, then one a second; past twice that it closes
/// the host): a burst of changes sends the first 8, and the rest wait, the latest kept, sent as the pace allows though
/// nothing changes after, so the service's last room is the room as it stands.
/// </summary>
TEST_CASE("service signaling: the host's room is paced as the service takes it, the latest sent as the pace allows")
{
    constexpr int32_t Changes = 20;
    const auto every = MCServiceRoomPace::DefaultEvery;
    std::chrono::steady_clock::time_point now{};
    MCScriptedService service;
    MCServiceSignaling signaling(std::string(Service), service.Opener(), Identity, true, {},
                                 {.Now = [&now] { return now; }});
    signaling.Host();
    MCScriptedEnd& host = service.At(HostUrl);
    host.Arrived.push_back(Text(HostedMessage));
    CHECK(signaling.Take().empty());
    const auto room = [](int32_t change)
    {
        return MCServiceRoom{
            .Name = "BOB'S GAME", .Public = true, .Max = 4, .Players = {"BOB"}, .Mission = std::format("M{}", change)};
    };

    const auto lastMission = [&host]
    {
        REQUIRE(!host.Sent.empty());
        return nlohmann::json::parse(host.Sent.back().Data).at("mission").get<std::string>();
    };

    for (int32_t change = 1; change <= Changes; change++)
    {
        signaling.SetRoom(room(change));
    }

    REQUIRE_EQ(host.Sent.size(), static_cast<size_t>(MCServiceRoomPace::DefaultBurst));
    CHECK_EQ(lastMission(), std::string("M8"));
    signaling.Take();
    CHECK_EQ(host.Sent.size(), static_cast<size_t>(MCServiceRoomPace::DefaultBurst));

    // A second on, the latest goes, though nothing changed since; then nothing more is due.
    now += every - std::chrono::milliseconds(1);
    signaling.Take();
    CHECK_EQ(host.Sent.size(), static_cast<size_t>(MCServiceRoomPace::DefaultBurst));
    now += std::chrono::milliseconds(1);
    signaling.Take();
    REQUIRE_EQ(host.Sent.size(), static_cast<size_t>(MCServiceRoomPace::DefaultBurst + 1));
    CHECK_EQ(lastMission(), std::string("M20"));
    now += every;
    signaling.Take();
    CHECK_EQ(host.Sent.size(), static_cast<size_t>(MCServiceRoomPace::DefaultBurst + 1));

    // One a second from here: a change goes at once, the next two wait, the later of them sent a second on.
    signaling.SetRoom(room(Changes + 1));
    signaling.SetRoom(room(Changes + 2));
    signaling.SetRoom(room(Changes + 3));
    REQUIRE_EQ(host.Sent.size(), static_cast<size_t>(MCServiceRoomPace::DefaultBurst + 2));
    CHECK_EQ(lastMission(), std::format("M{}", Changes + 1));
    now += every;
    signaling.Take();
    REQUIRE_EQ(host.Sent.size(), static_cast<size_t>(MCServiceRoomPace::DefaultBurst + 3));
    CHECK_EQ(lastMission(), std::format("M{}", Changes + 3));
}

TEST_CASE("service signaling: a joined game's links take relays only, unless the service says the game is private")
{
    // Before the service answers, and once it says the game is public, or says nothing of it: relays only.
    for (const std::string_view said : {std::string_view(R"(,"public":true)"), std::string_view()})
    {
        MCScriptedService service;
        MCServiceSignaling signaling(std::string(Service), service.Opener(), Identity, false);
        signaling.Join(GameCode);
        CHECK(signaling.LinkSettings(GameCode).RelayOnly);
        std::string joined(JoinedMessage);
        joined.insert(joined.size() - 1, said);
        service.At(JoinUrl).Arrived.push_back(Text(joined));
        CHECK(signaling.Take().empty());
        REQUIRE(signaling.Joined(GameCode));
        CHECK(signaling.LinkSettings(GameCode).RelayOnly);
    }

    MCScriptedService service;
    MCServiceSignaling signaling(std::string(Service), service.Opener(), Identity, false);
    signaling.Join(GameCode);
    std::string joined(JoinedMessage);
    joined.insert(joined.size() - 1, R"(,"public":false)");
    service.At(JoinUrl).Arrived.push_back(Text(joined));
    CHECK(signaling.Take().empty());
    REQUIRE(signaling.Joined(GameCode));
    CHECK(!signaling.LinkSettings(GameCode).RelayOnly);

    // A game that relays every link takes them through relays only, whatever the service says: a guest that knew its
    // game public (picked from the list) too.
    MCServiceSignaling always(std::string(Service), service.Opener(), Identity, true);
    always.Join(GameCode);
    service.At(JoinUrl).Arrived.push_back(Text(joined));
    CHECK(always.Take().empty());
    REQUIRE(always.Joined(GameCode));
    CHECK(always.LinkSettings(GameCode).RelayOnly);
    CHECK(always.GamePublic(GameCode));
}

/// <summary>
/// What the service said of a game's being public is never lowered: a guest's socket dropping and coming back to its
/// place keeps its links relayed, though the service answers it as private (its host made the room private since); and
/// a public game's guest taking it over as its host relays its own guests' links.
/// </summary>
TEST_CASE("service signaling: a public game's guest stays relay-only as its socket comes back, and as it takes over")
{
    MCScriptedService service;
    MCServiceSignaling signaling(std::string(Service), service.Opener(), Identity, false, AtOnce);
    signaling.Join(GameCode);
    service.At(JoinUrl).Arrived.push_back(Text(JoinedSaying(true)));
    CHECK(signaling.Take().empty());
    REQUIRE(signaling.Joined(GameCode));
    CHECK(signaling.LinkSettings(GameCode).RelayOnly);

    // Dropped, and back in its place: "back", or a service that answers with joined again and says private.
    service.At(JoinUrl).Now = MCWebSocket::State::Closed;
    CHECK_EQ(signaling.Take().size(), size_t{1});
    CHECK(signaling.Take().empty());
    service.At(BackUrl).Arrived.push_back(Text(R"({"t":"back","guest":"g1"})"));
    CHECK(signaling.Take().empty());
    REQUIRE(signaling.Joined(GameCode));
    CHECK(signaling.LinkSettings(GameCode).RelayOnly);
    CHECK(signaling.GamePublic(GameCode));

    service.At(BackUrl).Now = MCWebSocket::State::Closed;
    CHECK_EQ(signaling.Take().size(), size_t{1});
    CHECK(signaling.Take().empty());
    REQUIRE_EQ(service.OpenedTo(BackUrl), size_t{2});
    service.At(BackUrl).Arrived.push_back(Text(JoinedSaying(false)));
    CHECK(signaling.Take().empty());
    REQUIRE(signaling.Joined(GameCode));
    CHECK(signaling.LinkSettings(GameCode).RelayOnly);
    CHECK(signaling.GamePublic(GameCode));

    // Its session rolled over to it: it hosts the game, the links to its guests through relays only.
    REQUIRE(signaling.TakeOver(GameCode, std::chrono::seconds(30)));
    service.At(TakeoverUrl).Arrived.push_back(Text(HostedMessage));
    service.At(TakeoverUrl).Arrived.push_back(Text(GuestMessage));
    signaling.Take();
    CHECK(signaling.HostedCode() == std::optional<std::string>(GameCode));
    CHECK(signaling.LinkSettings(Guest).RelayOnly);
    CHECK(signaling.LinkSettings("g4").RelayOnly);
}

TEST_CASE("service signaling: a guest joins by the code, and what isn't the service's protocol is left alone")
{
    MCScriptedService service;
    MCServiceSignaling signaling(std::string(Service), service.Opener(), Identity, false);
    signaling.Join(GameCode);
    MCScriptedEnd& game = service.At(JoinUrl);
    CHECK(!signaling.Joined(GameCode));

    // Nothing without its token is a join.
    game.Arrived.push_back(Text(R"({"t":"joined","game":"K7QF","guest":"g1","ice":{"stun":[],"relays":[]}})"));
    CHECK(signaling.Take().empty());
    CHECK(!signaling.Joined(GameCode));
    game.Arrived.push_back(Text(JoinedMessage));
    CHECK(signaling.Take().empty());
    CHECK(signaling.Joined(GameCode));
    // A game the service doesn't say is private is public: its links take relays only.
    CHECK(signaling.LinkSettings(GameCode).RelayOnly);
    REQUIRE_EQ(signaling.LinkSettings(GameCode).Relays.size(), size_t{1});
    CHECK_EQ(signaling.LinkSettings(GameCode).Relays[0].Port, uint16_t{443});

    // The guest's signal and bytes go to the game's socket, without a guest's name.
    signaling.ToHost(GameCode, LinkNumber, Offer);
    signaling.BytesToHost(GameCode, LinkNumber, Bytes("abc"));
    REQUIRE_EQ(game.Sent.size(), size_t{2});
    CHECK_EQ(game.Sent[0].Data, std::string(R"({"kind":"offer","link":1,"mid":"","t":"signal","text":"v=0"})"));
    CHECK_EQ(game.Sent[1].Data, Binary({LinkNumber}, "abc").Data);

    // The host's bytes come back by the link's number.
    game.Arrived.push_back(Binary({LinkNumber}, "def"));
    std::vector<MCIceSignaling::Heard> heard = signaling.Take();
    REQUIRE_EQ(heard.size(), size_t{1});
    CHECK(heard[0].Sender == MCIceSignaling::From::Host);
    CHECK_EQ(heard[0].Peer, std::string(GameCode));
    CHECK_EQ(std::string(heard[0].Bytes.begin(), heard[0].Bytes.end()), std::string("def"));

    // Nothing malformed is heard, and none of it changes the relays.
    const std::string tooLong(TooLongText, 'x');

    for (const MCWebSocket::Message& message :
         {Text("not json"), Text("[]"), Text(R"({"t":"signal","link":-1,"kind":"offer","text":"v=0","mid":""})"),
          Text(R"({"t":"signal","link":4294967296,"kind":"offer","text":"v=0","mid":""})"),
          Text(R"({"t":"signal","link":1,"kind":"offer","mid":""})"),
          Text(std::format(R"({{"t":"signal","link":1,"kind":"offer","text":"{}","mid":""}})", tooLong)),
          Text(R"({"t":"joined","token":"0123456789abcdef0123456789abcdef","ice":{"stun":[],"relays":[]}})"),
          Text(R"({"t":"guest","guest":"g2","ice":{"stun":[],"relays":[]}})"), Text(R"({"t":"other"})"),
          Binary({}, "abc"), Binary({LinkNumber}, "")})
    {
        game.Arrived.push_back(message);
    }

    CHECK(signaling.Take().empty());
    CHECK_EQ(signaling.LinkSettings(GameCode).Relays.size(), size_t{1});

    // A name that isn't a code is no game, said once; the service's "gone" says the game ended, once, however its
    // socket closes after.
    signaling.ToHost("not a code", LinkNumber, Offer);
    heard = signaling.Take();
    REQUIRE_EQ(heard.size(), size_t{1});
    CHECK_EQ(heard[0].Peer, std::string("not a code"));
    CHECK(AllGone(heard));
    CHECK(signaling.Refusal("not a code") == std::optional(MCServiceRefusal::NoGame));
    CHECK(signaling.Take().empty());
    game.Arrived.push_back(Text(R"({"t":"gone"})"));
    game.Now = MCWebSocket::State::Closed;
    heard = signaling.Take();
    REQUIRE_EQ(heard.size(), size_t{1});
    CHECK_EQ(heard[0].Peer, std::string(GameCode));
    CHECK(AllGone(heard));
    CHECK(signaling.Take().empty());
    CHECK(signaling.Refusal(GameCode) == std::optional(MCServiceRefusal::GameOver));
    CHECK(signaling.WhyClosed(GameCode) == std::optional<std::string>("closed (1000)"));
    CHECK_EQ(service.OpenedTo(BackUrl), size_t{0});
}

TEST_CASE("service signaling: a guest's socket dropping says its game is gone once, then comes back to its place")
{
    MCScriptedService service;
    MCServiceSignaling signaling(std::string(Service), service.Opener(), Identity, false, AtOnce);
    signaling.Join(GameCode);
    service.At(JoinUrl).Arrived.push_back(Text(JoinedMessage));
    CHECK(signaling.Take().empty());

    // The host's socket away: the links through the service are gone, this socket stays.
    service.At(JoinUrl).Arrived.push_back(Text(R"({"t":"away"})"));
    std::vector<MCIceSignaling::Heard> heard = signaling.Take();
    REQUIRE_EQ(heard.size(), size_t{1});
    CHECK(AllGone(heard));
    CHECK(signaling.Joined(GameCode));

    service.At(JoinUrl).Now = MCWebSocket::State::Closed;
    heard = signaling.Take();
    REQUIRE_EQ(heard.size(), size_t{1});
    CHECK(heard[0].Sender == MCIceSignaling::From::Host);
    CHECK_EQ(heard[0].Peer, std::string(GameCode));
    CHECK(AllGone(heard));
    CHECK(!signaling.Refusal(GameCode).has_value());

    // Its next try goes back to its place with its token; it's in once the service says so, its relays kept.
    CHECK(signaling.Take().empty());
    MCScriptedEnd& back = service.At(BackUrl);
    CHECK(!signaling.Joined(GameCode));
    back.Arrived.push_back(Text(R"({"t":"back","guest":"g1"})"));
    CHECK(signaling.Take().empty());
    CHECK(signaling.Joined(GameCode));
    CHECK_EQ(signaling.LinkSettings(GameCode).Relays.size(), size_t{1});
    signaling.ToHost(GameCode, LinkNumber, Offer);
    CHECK_EQ(back.Sent.size(), size_t{1});

    // Too late, its place is gone: no more tries, and joining again opens a new socket.
    back.Now = MCWebSocket::State::Closed;
    CHECK_EQ(signaling.Take().size(), size_t{1});
    CHECK(signaling.Take().empty());
    MCScriptedEnd& again = service.At(BackUrl);
    again.Arrived.push_back(Text(R"({"t":"expired"})"));
    again.Now = MCWebSocket::State::Closed;
    CHECK_EQ(signaling.Take().size(), size_t{1});
    CHECK(signaling.Refusal(GameCode) == std::optional(MCServiceRefusal::PlaceGone));
    CHECK(signaling.Take().empty());
    CHECK_EQ(service.OpenedTo(BackUrl), size_t{2});
    signaling.Join(GameCode);
    CHECK_EQ(service.OpenedTo(JoinUrl), size_t{2});
}

TEST_CASE("service signaling: a dropped socket that can't come back while its place waits is given up")
{
    MCScriptedService service;
    MCServiceSignaling signaling(std::string(Service), service.Opener(), Identity, false,
                                 {.PlaceKept = std::chrono::milliseconds(0)});
    signaling.Join(GameCode);
    service.At(JoinUrl).Arrived.push_back(Text(JoinedMessage));
    CHECK(signaling.Take().empty());
    service.At(JoinUrl).Now = MCWebSocket::State::Closed;
    CHECK_EQ(signaling.Take().size(), size_t{1});
    CHECK(signaling.Take().empty());
    CHECK(signaling.Refusal(GameCode) == std::optional(MCServiceRefusal::Unreachable));
    CHECK_EQ(service.OpenedTo(BackUrl), size_t{0});
}

/// <summary>
/// Port-only (Redux HD): taking a game over keeps this game's socket to it open while the service hasn't made it the host
/// (that socket's own close would be its leaving), and a takeover the service hasn't taken by its wait's end gives up,
/// its socket closed, though that socket was never answered.
/// </summary>
TEST_CASE("service signaling: a takeover keeps its socket to the game until taken, and gives up at its wait's end")
{
    constexpr auto wait = std::chrono::milliseconds(50);
    MCScriptedService service;
    MCServiceSignaling signaling(std::string(Service), service.Opener(), Identity, false, AtOnce);
    signaling.Join(GameCode);
    service.At(JoinUrl).Arrived.push_back(Text(JoinedMessage));
    CHECK(signaling.Take().empty());
    REQUIRE(signaling.Joined(GameCode));

    REQUIRE(signaling.TakeOver(GameCode, wait));
    signaling.Take();
    CHECK(service.At(JoinUrl).Now == MCWebSocket::State::Open);
    CHECK(service.At(TakeoverUrl).Now == MCWebSocket::State::Open);
    CHECK(!signaling.Refusal().has_value());

    std::this_thread::sleep_for(wait);
    signaling.Take();
    CHECK(service.At(TakeoverUrl).Now == MCWebSocket::State::Closed);
    CHECK(signaling.Refusal() == std::optional(MCServiceRefusal::Refused));
    CHECK(!signaling.HostedCode().has_value());
    CHECK_EQ(service.OpenedTo(TakeoverUrl), size_t{1});
}

/// <summary>
/// A guest's socket coming back to its place while the game's guests are at the cap: the service refuses it as full
/// (closing it), and it tries again while its place waits, rather than giving the game up.
/// </summary>
TEST_CASE("service signaling: a guest's socket coming back to a full game tries again while its place waits")
{
    MCScriptedService service;
    MCServiceSignaling signaling(std::string(Service), service.Opener(), Identity, false, AtOnce);
    signaling.Join(GameCode);
    service.At(JoinUrl).Arrived.push_back(Text(JoinedMessage));
    CHECK(signaling.Take().empty());
    service.At(JoinUrl).Now = MCWebSocket::State::Closed;
    CHECK_EQ(signaling.Take().size(), size_t{1});
    CHECK(signaling.Take().empty());
    REQUIRE_EQ(service.OpenedTo(BackUrl), size_t{1});

    MCScriptedEnd& full = service.At(BackUrl);
    full.Arrived.push_back(Text(R"({"t":"full"})"));
    full.Now = MCWebSocket::State::Closed;
    signaling.Take();
    CHECK(!signaling.Refusal(GameCode).has_value());
    CHECK_EQ(service.OpenedTo(BackUrl), size_t{2});

    service.At(BackUrl).Arrived.push_back(Text(R"({"t":"back","guest":"g1"})"));
    CHECK(signaling.Take().empty());
    CHECK(signaling.Joined(GameCode));
    CHECK(!signaling.Refusal(GameCode).has_value());
}

TEST_CASE("service signaling: the service's refusals, each its reason, none tried again")
{
    const std::array<std::pair<std::string_view, MCServiceRefusal>, 9> refusals{{
        {"nogame", MCServiceRefusal::NoGame},
        {"hostaway", MCServiceRefusal::HostAway},
        {"battle", MCServiceRefusal::InBattle},
        {"full", MCServiceRefusal::Full},
        {"banned", MCServiceRefusal::Banned},
        {"slow", MCServiceRefusal::TooManyTries},
        {"update", MCServiceRefusal::Update},
        {"crowded", MCServiceRefusal::Crowded},
        {"removed", MCServiceRefusal::Removed},
    }};

    for (const auto& [type, refusal] : refusals)
    {
        MCScriptedService service;
        MCServiceSignaling signaling(std::string(Service), service.Opener(), Identity, false, AtOnce);
        signaling.Join(GameCode);
        service.At(JoinUrl).Arrived.push_back(Text(std::format(R"({{"t":"{}"}})", type)));
        service.At(JoinUrl).Now = MCWebSocket::State::Closed;
        const std::vector<MCIceSignaling::Heard> heard = signaling.Take();
        REQUIRE_EQ(heard.size(), size_t{1});
        CHECK(AllGone(heard));
        CHECK(signaling.Take().empty());

        if (signaling.Refusal(GameCode) != std::optional(refusal))
        {
            FAIL_CHECK(std::format("the service's \"{}\" isn't its refusal", type));
        }

        CHECK_EQ(service.Opened.size(), size_t{1});
    }

    // A socket that never got in has no place to come back to.
    MCScriptedService service;
    MCServiceSignaling signaling(std::string(Service), service.Opener(), Identity, false, AtOnce);
    signaling.Host();
    service.At(HostUrl).Now = MCWebSocket::State::Closed;
    CHECK(signaling.Take().empty());
    CHECK(signaling.Refusal() == std::optional(MCServiceRefusal::Unreachable));
    CHECK(signaling.Take().empty());
    CHECK_EQ(service.Opened.size(), size_t{1});
    signaling.Host();
    CHECK_EQ(service.Opened.size(), size_t{2});
}

TEST_CASE(
    "service signaling: the hosted game's socket dropping says each guest is gone, comes back, and says its room again")
{
    MCScriptedService service;
    MCServiceSignaling signaling(std::string(Service), service.Opener(), Identity, false, AtOnce);
    signaling.Host();
    MCScriptedEnd& host = service.At(HostUrl);
    host.Arrived.push_back(Text(HostedMessage));
    host.Arrived.push_back(Text(GuestMessage));
    host.Arrived.push_back(Text(R"({"t":"signal","guest":"g3","link":1,"kind":"offer","text":"v=0","mid":""})"));
    host.Arrived.push_back(Binary({5, LinkNumber}, "abc"));
    CHECK_EQ(signaling.Take().size(), size_t{2});
    const MCServiceRoom room{.Name = "BOB'S GAME", .Public = false, .Max = 2, .Players = {"BOB", "ANN"}};
    signaling.SetRoom(room);
    REQUIRE_EQ(host.Sent.size(), size_t{1});
    const std::string roomSaid = host.Sent[0].Data;

    // What the sockets hold unsent, together: the transport's window for the links the service carries.
    signaling.Join("X2Y3");
    host.Waiting = 100;
    service.At(std::format("{}/join/X2Y3{}", Service, Query)).Waiting = 20;
    CHECK_EQ(signaling.Unsent(), size_t{120});

    // The guests can't be reached through the service now: each is heard as gone, once. (The signaling's next try
    // opens the host's socket again, and the old one goes.)
    host.Now = MCWebSocket::State::Closed;
    std::vector<MCIceSignaling::Heard> heard = signaling.Take();
    std::erase_if(heard, [](const MCIceSignaling::Heard& one) { return one.Sender != MCIceSignaling::From::Guest; });
    REQUIRE_EQ(heard.size(), size_t{2});
    CHECK_EQ(heard[0].Peer, std::string(Guest));
    CHECK_EQ(heard[1].Peer, std::string("g5"));
    CHECK(AllGone(heard));
    CHECK(std::ranges::none_of(signaling.Take(), [](const MCIceSignaling::Heard& one)
                               { return one.Sender == MCIceSignaling::From::Guest; }));

    // Back in its place: the same code, the guests' relays kept, the room said again.
    MCScriptedEnd& back = service.At(BackUrl);
    back.Arrived.push_back(Text(R"({"t":"back"})"));
    CHECK(signaling.Take().empty());
    CHECK(signaling.HostedCode() == std::optional<std::string>(GameCode));
    CHECK_EQ(signaling.LinkSettings(Guest).Relays.size(), size_t{1});
    REQUIRE_EQ(back.Sent.size(), size_t{1});
    CHECK_EQ(back.Sent[0].Data, roomSaid);
}

TEST_CASE("service signaling: a host restarting leaves its place as a drop, and comes back to it with its token")
{
    // Hosting: the game's place, its code and token, to come back to.
    {
        MCScriptedService service;
        MCServiceSignaling signaling(std::string(Service), service.Opener(), Identity, true);
        signaling.Host();
        MCScriptedEnd& host = service.At(HostUrl);
        CHECK(!signaling.HostedToken().has_value());
        host.Arrived.push_back(Text(HostedMessage));
        CHECK(signaling.Take().empty());
        CHECK(signaling.HostedToken() == std::optional<std::string>(Token));

        // Leaving away: its socket closes as a drop, which the service keeps the place for.
        signaling.LeaveAway();
        CHECK(host.Away);
        CHECK(signaling.AllClosed());
    }

    // The new version comes back to the place: the same code once the service takes it back, and its room said again.
    MCScriptedService service;
    MCServiceSignaling signaling(std::string(Service), service.Opener(), Identity, true, AtOnce);
    signaling.HostAgain(GameCode, Token);
    CHECK_EQ(service.OpenedTo(HostUrl), size_t{0});
    MCScriptedEnd& back = service.At(BackUrl);
    signaling.SetRoom({.Name = "BOB'S GAME", .Public = true, .Max = 4, .Players = {"BOB"}});
    CHECK(!signaling.HostedCode().has_value());
    CHECK(back.Sent.empty());
    back.Arrived.push_back(Text(R"({"t":"back"})"));
    CHECK(signaling.Take().empty());
    CHECK(signaling.HostedCode() == std::optional<std::string>(GameCode));
    CHECK(signaling.HostedToken() == std::optional<std::string>(Token));
    REQUIRE_EQ(back.Sent.size(), size_t{1});
    CHECK(back.Sent[0].Data.contains(R"("t":"room")"));

    // A place gone (past its 5 minutes, or the game over) is refused: no other game is made in its stead.
    MCServiceSignaling late(std::string(Service), service.Opener(), Identity, true, AtOnce);
    late.HostAgain(GameCode, Token);
    MCScriptedEnd& expired = service.At(BackUrl);
    expired.Arrived.push_back(Text(R"({"t":"expired"})"));
    expired.Now = MCWebSocket::State::Closed;
    late.Take();
    CHECK(late.Refusal() == std::optional<MCServiceRefusal>(MCServiceRefusal::PlaceGone));
    CHECK(!late.HostedCode().has_value());
    CHECK_EQ(service.OpenedTo(HostUrl), size_t{0});
}

TEST_CASE("service signaling: a room's names go as the service takes them, plain ASCII within its lengths")
{
    // The game's Windows-1252: accented letters as plain ones, what has none left out, spaces run together and trimmed,
    // cut to the service's length; nothing left, the fallback.
    CHECK_EQ(MCServiceName("Pil\xf3to", MCServicePlayerNameMost, "PLAYER"), std::string("Piloto"));
    CHECK_EQ(MCServiceName("\xc6sir \xdf\x9c \xbfy\xbd?", 24, {}), std::string("AEsir ssoe y?"));
    CHECK_EQ(MCServiceName("  two   spaces\t ", 24, {}), std::string("two spaces"));
    CHECK_EQ(MCServiceName("\xa0\xa0"
                           "Edge\xa0",
                           24, {}),
             std::string("Edge"));
    CHECK_EQ(MCServiceName("ABCDEFGHIJKLMNO PQRSTUVWX", MCServicePlayerNameMost, {}), std::string("ABCDEFGHIJKLMNO"));
    CHECK_EQ(MCServiceName("\xd7\xf7", 24, "GAME"), std::string("x"));
    CHECK_EQ(MCServiceName("\xf7\x81", 24, "GAME"), std::string("GAME"));
    CHECK_EQ(MCServiceName("", MCServiceMissionMost, {}), std::string());
    // A game's name as the list shows it, which its MCO room takes too.
    CHECK_EQ(MCServiceGameName("Steel  Rain \xe9t\xe9 and a long tail"), std::string("Steel Rain ete and a lon"));
    CHECK_EQ(MCServiceGameName("\xf7"), std::string("GAME"));

    MCScriptedService service;
    MCServiceSignaling signaling(std::string(Service), service.Opener(), Identity, true);
    signaling.Host();
    MCScriptedEnd& host = service.At(HostUrl);
    host.Arrived.push_back(Text(HostedMessage));
    CHECK(signaling.Take().empty());
    signaling.SetRoom({.Name = "  ",
                       .Public = true,
                       .Max = 4,
                       .Players = {"Ren\xe9"
                                   "e",
                                   "\xbf\xbf"},
                       .Mission = "Escape from  \xc9lan"});
    REQUIRE_EQ(host.Sent.size(), size_t{1});
    CHECK_EQ(host.Sent[0].Data, std::string(R"({"battle":false,"max":4,"mission":"Escape from Elan","name":"GAME",)"
                                            R"("players":["Renee","PLAYER"],"public":true,"t":"room"})"));
}

// Port-only (Redux HD; SPEC-mco-hosting.md): a game hosted on MCO too names its MCO room, by which INTERNET leaves
// MCO's copy of it out.
TEST_CASE("service signaling: a room hosted on MCO too names its MCO room's id")
{
    MCScriptedService service;
    MCServiceSignaling signaling(std::string(Service), service.Opener(), Identity, true);
    signaling.Host();
    MCScriptedEnd& host = service.At(HostUrl);
    host.Arrived.push_back(Text(HostedMessage));
    CHECK(signaling.Take().empty());
    signaling.SetRoom(
        {.Name = "GAME", .Public = true, .Max = 6, .Players = {"BOB"}, .Mco = "0123456789abcdef0123456789abcdef"});
    REQUIRE_EQ(host.Sent.size(), size_t{1});
    CHECK_EQ(host.Sent[0].Data,
             std::string(R"({"battle":false,"max":6,"mco":"0123456789abcdef0123456789abcdef",)"
                         R"("mission":"","name":"GAME","players":["BOB"],"public":true,"t":"room"})"));
}

/// <summary>
/// Port-only (Redux HD; SPEC-mco-hosting.md's "REMOVE"): a host removing a guest while its socket to the service is away
/// says it once the socket is back in its place, after its room, so the guest's time kept out starts; it was lost.
/// </summary>
TEST_CASE("service signaling: a host's removal while its socket is away is said once it's back in its place")
{
    MCScriptedService service;
    MCServiceSignaling signaling(std::string(Service), service.Opener(), Identity, false, AtOnce);
    signaling.Host();
    MCScriptedEnd& host = service.At(HostUrl);
    host.Arrived.push_back(Text(HostedMessage));
    CHECK(signaling.Take().empty());
    signaling.SetRoom({.Name = "BOB'S GAME", .Public = false, .Max = 2, .Players = {"BOB", "ANN"}});
    REQUIRE_EQ(host.Sent.size(), size_t{1});

    // Away, the socket closed and then coming back: REMOVE waits for it to be back.
    host.Now = MCWebSocket::State::Closed;
    signaling.Take();
    signaling.Remove("g1");
    CHECK_EQ(host.Sent.size(), size_t{1});
    signaling.Take();
    MCScriptedEnd& back = service.At(BackUrl);
    CHECK(back.Sent.empty());

    back.Arrived.push_back(Text(R"({"t":"back"})"));
    CHECK(signaling.Take().empty());
    REQUIRE_EQ(back.Sent.size(), size_t{2});
    CHECK(back.Sent[0].Data.contains(R"("t":"room")"));
    CHECK_EQ(back.Sent[1].Data, std::string(R"({"guest":"g1","t":"remove"})"));

    // Said once: back in, the next removal goes at once.
    signaling.Remove("g2");
    REQUIRE_EQ(back.Sent.size(), size_t{3});
    CHECK_EQ(back.Sent[2].Data, std::string(R"({"guest":"g2","t":"remove"})"));
}

/// <summary>
/// Port-only (Redux HD; SPEC-mco-hosting.md's "REMOVE"): a host's removal said on a socket that drops before the
/// service has it is said again each time the socket is back in its place, until the service answers it (guestout),
/// and forgotten after its time kept out whatever happens (a service from before the answer never gives one). It was
/// lost, and the removed player could rejoin at once.
/// </summary>
TEST_CASE("service signaling: a host's removal is said again at each coming back until the service answers it")
{
    const auto hostIn = [](MCScriptedService& service, MCServiceSignaling& signaling)
    {
        signaling.Host();
        service.At(HostUrl).Arrived.push_back(Text(HostedMessage));
        CHECK(signaling.Take().empty());
        signaling.SetRoom({.Name = "BOB'S GAME", .Public = false, .Max = 2, .Players = {"BOB", "ANN"}});
    };

    // The host's socket drops (its first Take finds it closed, its next opens it again) and comes back to its place:
    // what it says once back.
    const auto dropAndBack = [](MCScriptedService& service, MCServiceSignaling& signaling,
                                MCScriptedEnd& in) -> MCScriptedEnd&
    {
        const size_t before = service.OpenedTo(BackUrl);
        in.Now = MCWebSocket::State::Closed;
        signaling.Take();
        signaling.Take();
        REQUIRE_EQ(service.OpenedTo(BackUrl), before + 1);
        MCScriptedEnd& back = service.At(BackUrl);
        back.Arrived.push_back(Text(R"({"t":"back"})"));
        CHECK(signaling.Take().empty());
        return back;
    };

    const std::string removeG1(R"({"guest":"g1","t":"remove"})");
    MCScriptedService service;
    MCServiceSignaling signaling(std::string(Service), service.Opener(), Identity, false, AtOnce);
    hostIn(service, signaling);
    MCScriptedEnd& host = service.At(HostUrl);
    signaling.Remove("g1");
    REQUIRE_EQ(host.Sent.size(), size_t{2});
    CHECK_EQ(host.Sent[1].Data, removeG1);

    // Unanswered: said again after the room at each coming back.
    MCScriptedEnd& back = dropAndBack(service, signaling, host);
    REQUIRE_EQ(back.Sent.size(), size_t{2});
    CHECK(back.Sent[0].Data.contains(R"("t":"room")"));
    CHECK_EQ(back.Sent[1].Data, removeG1);
    MCScriptedEnd& again = dropAndBack(service, signaling, back);
    REQUIRE_EQ(again.Sent.size(), size_t{2});
    CHECK_EQ(again.Sent[1].Data, removeG1);

    // Answered (an answer for another guest, or a malformed one, changes nothing): not said again, and the game goes on.
    again.Arrived.push_back(Text(R"({"t":"guestout","guest":"g2"})"));
    again.Arrived.push_back(Text(R"({"t":"guestout"})"));
    CHECK(signaling.Take().empty());
    MCScriptedEnd& unanswered = dropAndBack(service, signaling, again);
    REQUIRE_EQ(unanswered.Sent.size(), size_t{2});
    CHECK_EQ(unanswered.Sent[1].Data, removeG1);
    unanswered.Arrived.push_back(Text(R"({"t":"guestout","guest":"g1"})"));
    CHECK(signaling.Take().empty());
    CHECK(!signaling.Refusal().has_value());
    CHECK(signaling.HostedCode() == std::optional<std::string>(GameCode));
    MCScriptedEnd& answered = dropAndBack(service, signaling, unanswered);
    REQUIRE_EQ(answered.Sent.size(), size_t{1});
    CHECK(answered.Sent[0].Data.contains(R"("t":"room")"));

    // A name the service never gives a guest isn't sent at all.
    signaling.Remove("host");
    CHECK_EQ(answered.Sent.size(), size_t{1});

    // Past its time kept out, a removal the service never answered is forgotten: not said again.
    MCScriptedService old;
    MCServiceSignaling oldHost(std::string(Service), old.Opener(), Identity, false,
                               {.PlaceKept = std::chrono::hours(1), .Tries = {}, .RemovalKept = {}});
    hostIn(old, oldHost);
    MCScriptedEnd& oldIn = old.At(HostUrl);
    oldHost.Remove("g1");
    REQUIRE_EQ(oldIn.Sent.size(), size_t{2});
    MCScriptedEnd& oldBack = dropAndBack(old, oldHost, oldIn);
    REQUIRE_EQ(oldBack.Sent.size(), size_t{1});
    CHECK(oldBack.Sent[0].Data.contains(R"("t":"room")"));
}

/// <summary>
/// Port-only (SPEC-mco-hosting.md's "REMOVE"): the host removes its guest as the service names it, and a removed copy's
/// socket is refused with the time it's still kept out (none for any other refusal).
/// </summary>
TEST_CASE("service signaling: the host removes its guest, and a removed copy hears how long it's kept out")
{
    MCScriptedService host;
    MCServiceSignaling hosting(std::string(Service), host.Opener(), Identity, true);
    hosting.Remove("g1");
    hosting.Host();
    CHECK(host.At(HostUrl).Sent.empty());
    host.At(HostUrl).Arrived.push_back(Text(HostedMessage));
    CHECK(hosting.Take().empty());
    hosting.Remove("g1");
    REQUIRE_EQ(host.At(HostUrl).Sent.size(), size_t{1});
    CHECK_EQ(host.At(HostUrl).Sent[0].Data, std::string(R"({"guest":"g1","t":"remove"})"));

    MCScriptedService service;
    MCServiceSignaling signaling(std::string(Service), service.Opener(), Identity, false, AtOnce);
    signaling.Join(GameCode);
    service.At(JoinUrl).Arrived.push_back(Text(R"({"t":"removed","seconds":480})"));
    service.At(JoinUrl).Now = MCWebSocket::State::Closed;
    signaling.Take();
    CHECK(signaling.Refusal(GameCode) == std::optional(MCServiceRefusal::Removed));
    const std::optional<std::chrono::seconds> left = signaling.KeptOut(GameCode);
    REQUIRE(left.has_value());
    CHECK(*left <= std::chrono::seconds(480));
    CHECK(*left > std::chrono::seconds(470));

    MCScriptedService other;
    MCServiceSignaling full(std::string(Service), other.Opener(), Identity, false, AtOnce);
    full.Join(GameCode);
    other.At(JoinUrl).Arrived.push_back(Text(R"({"t":"full"})"));
    other.At(JoinUrl).Now = MCWebSocket::State::Closed;
    full.Take();
    CHECK(!full.KeptOut(GameCode).has_value());
}

TEST_CASE("internet copy: an ID made once and kept in internet.cfg, and one that isn't an ID made again")
{
    const std::filesystem::path file = MCFileSystem::UserRoot() / "internet.cfg";
    std::error_code error;
    std::filesystem::remove(file, error);

    const std::string id = MCInternetCopyId();
    CHECK(MCIsRandomId(id));
    CHECK(std::filesystem::exists(file));
    CHECK_EQ(MCInternetCopyId(), id);

    std::ofstream(file, std::ios::binary | std::ios::trunc) << "not the game's file";
    const std::string again = MCInternetCopyId();
    CHECK(MCIsRandomId(again));
    CHECK(again != id);
    CHECK_EQ(MCInternetCopyId(), again);
    std::filesystem::remove(file, error);
}

/// <summary>
/// Port-only (Redux HD): a run that can't write internet.cfg (a folder in its place here) has one ID for every game it
/// joins, not a new one at each (a removed player's cooldown went by it), and keeps it there once it can.
/// </summary>
TEST_CASE(
    "internet copy: a run that can't keep its ID has the same one at every ask, kept once the file can be written")
{
    const std::filesystem::path file = MCFileSystem::UserRoot() / "internet.cfg";
    std::error_code error;
    std::filesystem::remove(file, error);
    REQUIRE(std::filesystem::create_directory(file));

    const std::string id = MCInternetCopyId();
    CHECK(MCIsRandomId(id));
    CHECK_EQ(MCInternetCopyId(), id);
    CHECK_EQ(MCInternetCopyId(), id);

    // The folder gone, the file can be written: the run's ID is kept in it.
    std::filesystem::remove(file, error);
    CHECK_EQ(MCInternetCopyId(), id);
    CHECK(std::filesystem::is_regular_file(file));
    CHECK_EQ(MCInternetCopyId(), id);
    std::filesystem::remove(file, error);
}

#if !defined(_WIN32)
/// <summary>
/// Port-only (Redux HD): a run whose internet.cfg can be made but not written (a full disk, here no file past a few
/// bytes) keeps its one ID until the file is read back holding it, where a file made at all ended the run's ID and the
/// next join drew another (a removed player's 10 minutes dodged). Mac only (MCFileSizeLimit).
/// </summary>
TEST_CASE_ISOLATED("internet copy: a run whose internet.cfg is made but not written keeps its ID until it's read back")
{
    const std::filesystem::path file = MCFileSystem::UserRoot() / "internet.cfg";
    std::error_code error;
    std::filesystem::remove(file, error);
    // The file's header fits; its ID doesn't.
    constexpr rlim_t FullAt = 10;
    std::string id;

    {
        const MCFileSizeLimit full(FullAt);
        REQUIRE(full.Set());
        id = MCInternetCopyId();
        CHECK(MCIsRandomId(id));
        CHECK(std::filesystem::is_regular_file(file));
        CHECK_EQ(MCInternetCopyId(), id);
        CHECK_EQ(MCInternetCopyId(), id);
    }

    // With room on the disk, the run's ID is kept in the file, and read from it.
    CHECK_EQ(MCInternetCopyId(), id);
    CHECK_EQ(MCInternetCopyId(), id);
    std::filesystem::remove(file, error);
}
#endif
