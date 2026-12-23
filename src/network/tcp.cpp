#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include "network/tcp.hpp"
#include <array>
#include <charconv>
#include <chrono>
#include <cstring>
#include <deque>
#include <stdexcept>
#include <string>
#include <utility>

namespace net {
namespace {
#ifdef _WIN32
using native_socket           = SOCKET;
constexpr auto invalid_socket = INVALID_SOCKET;
auto           last_error() -> int { return WSAGetLastError(); }
auto           would_block(int error) -> bool { return error == WSAEWOULDBLOCK || error == WSAEINPROGRESS; }
auto           interrupted(int error) -> bool { return error == WSAEINTR; }
auto           retryable_connect_error(int error) -> bool {
    return error == WSAECONNREFUSED || error == WSAETIMEDOUT || error == WSAEHOSTUNREACH || error == WSAENETUNREACH || error == WSAENETDOWN || error == WSAECONNRESET || error == WSAECONNABORTED;
}
constexpr int connection_timeout_error = WSAETIMEDOUT;
auto          close_socket(native_socket value) noexcept -> void { closesocket(value); }
auto          initialize_network() -> void {
    struct runtime {
        runtime() {
            WSADATA data{};
            if (WSAStartup(MAKEWORD(2, 2), &data))
                throw std::runtime_error("WSAStartup failed");
        }
        ~runtime() { WSACleanup(); }
    };
    static runtime value;
}
auto nonblocking(native_socket value) -> void {
    u_long enabled = 1;
    if (ioctlsocket(value, FIONBIO, &enabled))
        throw std::runtime_error("nonblocking socket failed");
}
#else
using native_socket           = int;
constexpr auto invalid_socket = -1;
auto           last_error() -> int { return errno; }
auto           would_block(int error) -> bool { return error == EAGAIN || error == EWOULDBLOCK || error == EINPROGRESS; }
auto           interrupted(int error) -> bool { return error == EINTR; }
auto           retryable_connect_error(int error) -> bool {
    return error == ECONNREFUSED || error == ETIMEDOUT || error == EHOSTUNREACH || error == ENETUNREACH || error == ENETDOWN || error == ECONNRESET || error == ECONNABORTED;
}
constexpr int connection_timeout_error = ETIMEDOUT;
auto          close_socket(native_socket value) noexcept -> void { ::close(value); }
auto          initialize_network() -> void {}
auto          nonblocking(native_socket value) -> void {
    const auto flags = fcntl(value, F_GETFL, 0);
    if (flags < 0 || fcntl(value, F_SETFL, flags | O_NONBLOCK) < 0)
        throw std::runtime_error("nonblocking socket failed");
}
#endif
struct socket_owner {
    native_socket value{invalid_socket};
    ~socket_owner() {
        if (value != invalid_socket)
            close_socket(value);
    }
    auto reset() noexcept -> void {
        if (value != invalid_socket)
            close_socket(std::exchange(value, invalid_socket));
    }
};
auto fail(const char* operation) -> void { throw std::runtime_error(std::string{operation} + " (socket error " + std::to_string(last_error()) + ")"); }
}
struct tcp_channel::impl {
    socket_owner                          socket;
    bool                                  connecting{};
    bool                                  ended{};
    std::string                           endpoint;
    std::vector<sockaddr_in>              addresses;
    size_t                                next_address{};
    int                                   connect_error{};
    std::chrono::steady_clock::time_point deadline{}, next_attempt{}, attempt_deadline{};
    packet                                input;
    size_t                                consumed{};
    std::deque<packet>                    output;
    size_t                                output_offset{}, output_bytes{};

    auto retry(int error, std::chrono::steady_clock::time_point now) -> void {
        socket.reset();
        connect_error = error;
        if (!retryable_connect_error(error) && !interrupted(error)) {
            ended = true;
            throw std::runtime_error("connect to " + endpoint + " failed (socket error " + std::to_string(error) + ")");
        }
        next_attempt = now + std::chrono::milliseconds{250};
    }
    auto begin_attempt(std::chrono::steady_clock::time_point now) -> void {
        const auto& address = addresses[next_address++ % addresses.size()];
        socket.value        = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (socket.value == invalid_socket)
            fail("connect socket failed");
        nonblocking(socket.value);
        const auto result = ::connect(socket.value, reinterpret_cast<const sockaddr*>(&address), sizeof(address));
        if (result == 0) {
            connecting = false;
            addresses.clear();
            return;
        }
        const auto error = last_error();
        if (would_block(error))
            attempt_deadline = now + std::chrono::seconds{3};
        else
            retry(error, now);
    }
};
struct tcp_listener::impl {
    socket_owner socket;
    uint16_t     port{};
};
tcp_channel::tcp_channel(std::unique_ptr<impl> value)
    : m_impl(std::move(value)) {}
tcp_channel::~tcp_channel() = default;
auto tcp_channel::closed() const noexcept -> bool { return m_impl->ended && m_impl->input.empty(); }
auto tcp_channel::connected() const noexcept -> bool { return !m_impl->connecting && !m_impl->ended; }
auto tcp_channel::pending_bytes() const noexcept -> size_t { return m_impl->output_bytes; }
auto endpoint_problem(std::string_view endpoint) -> std::string_view {
    const auto separator = endpoint.rfind(':');
    if (separator == std::string_view::npos || !separator)
        return "Expected host:port, the host an IPv4 address or a DNS name.";
    const auto port = endpoint.substr(separator + 1);
    unsigned   value{};
    const auto parsed = std::from_chars(port.data(), port.data() + port.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != port.data() + port.size() || !value || value > 65535)
        return "Expected a port of 1 to 65535 after the colon.";
    return {};
}
auto tcp_channel::connect(std::string_view endpoint, std::chrono::milliseconds timeout) -> std::unique_ptr<tcp_channel> {
    initialize_network();
    if (timeout <= std::chrono::milliseconds::zero())
        throw std::invalid_argument("connection timeout must be positive");
    if (const auto problem = endpoint_problem(endpoint); !problem.empty())
        throw std::invalid_argument(std::string{problem});
    const auto        separator = endpoint.rfind(':');
    const std::string host{endpoint.substr(0, separator)}, service{endpoint.substr(separator + 1)};
    addrinfo          hints{};
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* resolved{};
    if (getaddrinfo(host.c_str(), service.c_str(), &hints, &resolved))
        throw std::runtime_error("cannot resolve server address");
    const std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> addresses(resolved, freeaddrinfo);
    auto                                                     value = std::make_unique<impl>();
    for (auto* address = resolved; address; address = address->ai_next) {
        if (address->ai_family != AF_INET || address->ai_addrlen != sizeof(sockaddr_in))
            continue;
        sockaddr_in copy{};
        std::memcpy(&copy, address->ai_addr, sizeof(copy));
        value->addresses.push_back(copy);
    }
    if (value->addresses.empty())
        throw std::runtime_error("server address has no IPv4 endpoint");
    value->endpoint   = endpoint;
    value->connecting = true;
    value->deadline   = std::chrono::steady_clock::now() + timeout;
    return std::unique_ptr<tcp_channel>(new tcp_channel(std::move(value)));
}
auto tcp_channel::queue(packet message) -> void {
    if (message.empty() || message.size() > max_packet_bytes || m_impl->ended)
        throw std::runtime_error("invalid/closed network output");
    if (m_impl->output_bytes + message.size() + 4 > 16u * 1024u * 1024u)
        throw std::runtime_error("peer output backlog exceeded");
    packet framed;
    framed.reserve(message.size() + 4);
    for (int i = 0; i < 4; ++i)
        framed.push_back(static_cast<uint8_t>(message.size() >> (8 * i)));
    framed.insert(framed.end(), message.begin(), message.end());
    m_impl->output_bytes += framed.size();
    m_impl->output.push_back(std::move(framed));
}
auto tcp_channel::pump() -> std::vector<packet> {
    auto&               value = *m_impl;
    std::vector<packet> messages;
    if (closed())
        return messages;
    if (value.connecting) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= value.deadline) {
            value.socket.reset();
            value.ended = true;
            throw std::runtime_error("connection to " + value.endpoint + " timed out while waiting for the server (last socket error " + std::to_string(value.connect_error) + ")");
        }
        if (value.socket.value == invalid_socket) {
            if (now < value.next_attempt)
                return messages;
            value.begin_attempt(now);
        }
        if (value.connecting) {
            if (value.socket.value == invalid_socket)
                return messages;
            if (now >= value.attempt_deadline) {
                value.retry(connection_timeout_error, now);
                return messages;
            }
#ifndef _WIN32
            if (value.socket.value >= FD_SETSIZE)
                throw std::runtime_error("socket exceeds select capacity");
#endif
            fd_set writable, failed;
            FD_ZERO(&writable);
            FD_ZERO(&failed);
            FD_SET(value.socket.value, &writable);
            FD_SET(value.socket.value, &failed);
            timeval   timeout{};
            const int result = select(static_cast<int>(value.socket.value + 1), nullptr, &writable, &failed, &timeout);
            if (result < 0) {
                if (interrupted(last_error()))
                    return messages;
                fail("connect readiness failed");
            }
            if (!result)
                return messages;
            int error{};
#ifdef _WIN32
            int size = sizeof(error);
#else
            socklen_t size = sizeof(error);
#endif
            if (getsockopt(value.socket.value, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size))
                fail("connect status failed");
            if (error) {
                value.retry(error, now);
                return messages;
            }
            value.connecting = false;
            value.addresses.clear();
        }
    }
    size_t sent = 0;
    while (!value.ended && !value.output.empty() && sent < 1024u * 1024u) {
        const auto& next = value.output.front();
#ifdef _WIN32
        const int flags = 0;
#else
        const int flags = MSG_NOSIGNAL;
#endif
        const auto amount = ::send(value.socket.value, reinterpret_cast<const char*>(next.data() + value.output_offset), static_cast<int>(next.size() - value.output_offset), flags);
        if (amount < 0) {
            const auto error = last_error();
            if (interrupted(error))
                continue;
            if (would_block(error))
                break;
            fail("send failed");
        }
        if (!amount)
            throw std::runtime_error("network send made no progress");
        value.output_offset += amount;
        value.output_bytes  -= amount;
        sent                += amount;
        if (value.output_offset == next.size()) {
            value.output.pop_front();
            value.output_offset = 0;
        }
    }
    std::array<uint8_t, 16384> buffer;
    size_t                     received = 0;
    while (!value.ended && received < 256u * 1024u && value.input.size() < max_packet_bytes + 4) {
        const auto capacity = std::min(buffer.size(), max_packet_bytes + 4 - value.input.size());
        const auto amount   = ::recv(value.socket.value, reinterpret_cast<char*>(buffer.data()), static_cast<int>(capacity), 0);
        if (amount < 0) {
            const auto error = last_error();
            if (interrupted(error))
                continue;
            if (would_block(error))
                break;
            fail("receive failed");
        }
        if (!amount) {
            value.ended = true;
            break;
        }
        value.input.insert(value.input.end(), buffer.begin(), buffer.begin() + amount);
        received += amount;
        if (value.input.size() - value.consumed > max_packet_bytes + 4 + 256u * 1024u)
            throw std::runtime_error("network input backlog exceeded");
    }
    while (value.input.size() - value.consumed >= 4 && messages.size() < 128) {
        uint32_t size = 0;
        for (int i = 0; i < 4; ++i)
            size |= uint32_t{value.input[value.consumed + i]} << (8 * i);
        if (!size || size > max_packet_bytes)
            throw std::runtime_error("invalid network frame size");
        if (value.input.size() - value.consumed < size + 4)
            break;
        const auto begin = value.input.begin() + static_cast<ptrdiff_t>(value.consumed + 4);
        messages.emplace_back(begin, begin + size);
        value.consumed += size + 4;
    }
    if (value.consumed) {
        value.input.erase(value.input.begin(), value.input.begin() + static_cast<ptrdiff_t>(value.consumed));
        value.consumed = 0;
    }
    if (value.ended && messages.size() < 128 && !value.input.empty())
        throw std::runtime_error("truncated network frame");
    return messages;
}
tcp_listener::tcp_listener(uint16_t port)
    : m_impl(std::make_unique<impl>()) {
    initialize_network();
    auto& value        = *m_impl;
    value.socket.value = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (value.socket.value == invalid_socket)
        fail("listen socket failed");
#ifndef _WIN32
    int reuse = 1;
    setsockopt(value.socket.value, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
#endif
    sockaddr_in address{};
    address.sin_family      = AF_INET;
    address.sin_port        = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(value.socket.value, reinterpret_cast<sockaddr*>(&address), sizeof(address)) || listen(value.socket.value, 16))
        fail("listen failed");
    nonblocking(value.socket.value);
#ifdef _WIN32
    int size = sizeof(address);
#else
    socklen_t size = sizeof(address);
#endif
    if (getsockname(value.socket.value, reinterpret_cast<sockaddr*>(&address), &size))
        fail("listen address failed");
    value.port = ntohs(address.sin_port);
}
tcp_listener::~tcp_listener() = default;
auto tcp_listener::port() const noexcept -> uint16_t { return m_impl->port; }
auto tcp_listener::accept() -> std::unique_ptr<tcp_channel> {
    const auto accepted = ::accept(m_impl->socket.value, nullptr, nullptr);
    if (accepted == invalid_socket) {
        const auto error = last_error();
        if (would_block(error) || interrupted(error))
            return {};
        fail("accept failed");
    }
    auto value          = std::make_unique<tcp_channel::impl>();
    value->socket.value = accepted;
    nonblocking(accepted);
    return std::unique_ptr<tcp_channel>(new tcp_channel(std::move(value)));
}
}
