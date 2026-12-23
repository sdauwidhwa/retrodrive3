#pragma once
#include "network/protocol.hpp"
#include <atomic>
#include <chrono>
#include <thread>

namespace net {
struct host_status_answer {
    std::optional<host_status> status;    // Empty when the host did not answer; problem says why.
    std::string                problem;
    std::chrono::milliseconds  latency{}; // From the established connection to the answer.
};
// Asks a host for host_status without joining, on its own thread so name resolution never stalls the
// caller. Destroying the query abandons it.
class host_status_query {
public:
    explicit host_status_query(std::string endpoint);
    // Empty until answered or failed.
    auto answer() const -> const host_status_answer*;

private:
    host_status_answer m_answer;
    std::atomic<bool>  m_wz_finished{};
    std::jthread       m_thread;
};
}
