#pragma once

#include "platform/MCSocket.h"

#include <chrono>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string_view>
#include <thread>

// Port-only (Redux HD): a network whose connections to some ports are never answered, as a host's behind a firewall
// that drops them while its game's search answers still come; everything else goes to the network it's over, whose
// sockets its are (the test's network can be put over the game's while the game runs).
class MCUnansweredNet final : public MCNetTransport
{
public:
    /// <summary>Over <paramref name="over"/>, which outlives it.</summary>
    explicit MCUnansweredNet(MCNetTransport& over) : _Over(over) {}

    /// <summary>Connections to <paramref name="port"/> (at any address) begun from now on wait unanswered.</summary>
    void Unanswer(uint16_t port)
    {
        const std::scoped_lock lock(_Lock);
        _Ports.insert(port);
    }

    /// <summary>Connections to every port begun from now on wait unanswered (a rollover's to a machine's own port).</summary>
    void UnanswerAll()
    {
        const std::scoped_lock lock(_Lock);
        _All = true;
    }

    /// <summary>The connections waiting unanswered now (begun, not yet closed).</summary>
    size_t Waiting() const
    {
        const std::scoped_lock lock(_Lock);
        return _Waiting.size();
    }

    bool Startup() override { return _Over.Startup(); }

    std::optional<uint32_t> Resolve(std::string_view host) override { return _Over.Resolve(host); }

    MCSocket::Handle ListenTcp(uint16_t port) override { return _Over.ListenTcp(port); }

    MCSocket::Handle AcceptTcp(MCSocket::Handle listener, MCSocket::Address& from) override
    {
        return _Over.AcceptTcp(listener, from);
    }

    /// <summary>One never answered waits its whole time and fails, as the system's does.</summary>
    MCSocket::Handle ConnectTcp(const MCSocket::Address& to, int timeoutMs) override
    {
        if (!Unanswered(to))
        {
            return _Over.ConnectTcp(to, timeoutMs);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(timeoutMs));
        return MCSocket::InvalidHandle;
    }

    MCSocket::Handle BeginConnectTcp(const MCSocket::Address& to) override
    {
        if (!Unanswered(to))
        {
            return _Over.BeginConnectTcp(to);
        }

        // A socket of the network's stands for the connection, so its handle is no other socket's.
        const MCSocket::Handle socket = _Over.OpenUdp(0);

        if (socket != MCSocket::InvalidHandle)
        {
            const std::scoped_lock lock(_Lock);
            _Waiting.insert(socket);
        }

        return socket;
    }

    MCSocket::Connection ConnectedTcp(MCSocket::Handle socket) override
    {
        return IsWaiting(socket) ? MCSocket::Connection::Pending : _Over.ConnectedTcp(socket);
    }

    void KeepAlive(MCSocket::Handle socket) override
    {
        if (!IsWaiting(socket))
        {
            _Over.KeepAlive(socket);
        }
    }

    int Send(MCSocket::Handle socket, std::span<const uint8_t> data) override
    {
        return IsWaiting(socket) ? 0 : _Over.Send(socket, data);
    }

    int Receive(MCSocket::Handle socket, std::span<uint8_t> data) override
    {
        return IsWaiting(socket) ? 0 : _Over.Receive(socket, data);
    }

    MCSocket::Handle OpenUdp(uint16_t port) override { return _Over.OpenUdp(port); }

    bool SendTo(MCSocket::Handle socket, const MCSocket::Address& to, std::span<const uint8_t> data) override
    {
        return _Over.SendTo(socket, to, data);
    }

    int ReceiveFrom(MCSocket::Handle socket, std::span<uint8_t> data, MCSocket::Address& from) override
    {
        return _Over.ReceiveFrom(socket, data, from);
    }

    uint16_t LocalPort(MCSocket::Handle socket) override { return _Over.LocalPort(socket); }

    void Close(MCSocket::Handle socket) override
    {
        {
            const std::scoped_lock lock(_Lock);
            _Waiting.erase(socket);
        }

        _Over.Close(socket);
    }

    bool EndSending(MCSocket::Handle socket) override { return !IsWaiting(socket) && _Over.EndSending(socket); }

private:
    bool Unanswered(const MCSocket::Address& to) const
    {
        const std::scoped_lock lock(_Lock);
        return _All || _Ports.contains(to.Port);
    }

    bool IsWaiting(MCSocket::Handle socket) const
    {
        const std::scoped_lock lock(_Lock);
        return _Waiting.contains(socket);
    }

    MCNetTransport& _Over;
    mutable std::mutex _Lock;
    std::set<uint16_t> _Ports;
    bool _All = false;
    std::set<MCSocket::Handle> _Waiting;
};
