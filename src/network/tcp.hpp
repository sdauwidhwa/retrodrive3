#pragma once
#include <chrono>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace net {
using packet                             = std::vector<uint8_t>;
inline constexpr size_t max_packet_bytes = 2u * 1024u * 1024u;
class tcp_listener;
// Empty for host:port with a port of 1 to 65535, otherwise the reason it is not.
auto endpoint_problem(std::string_view endpoint) -> std::string_view;
class tcp_channel {
public:
    // Initial connection only: queued output is held until connected, never replayed after loss.
    static auto connect(std::string_view endpoint, std::chrono::milliseconds timeout = std::chrono::seconds{30}) -> std::unique_ptr<tcp_channel>;
    ~tcp_channel();
    auto               queue(packet message) -> void;
    auto               pump() -> std::vector<packet>;
    [[nodiscard]] auto closed() const noexcept -> bool;
    [[nodiscard]] auto connected() const noexcept -> bool;
    [[nodiscard]] auto pending_bytes() const noexcept -> size_t;

private:
    friend class tcp_listener;
    struct impl;
    explicit tcp_channel(std::unique_ptr<impl> value);
    std::unique_ptr<impl> m_impl;
};
class tcp_listener {
public:
    explicit tcp_listener(uint16_t port);
    ~tcp_listener();
    auto               accept() -> std::unique_ptr<tcp_channel>;
    [[nodiscard]] auto port() const noexcept -> uint16_t;

private:
    struct impl;
    std::unique_ptr<impl> m_impl;
};
}
