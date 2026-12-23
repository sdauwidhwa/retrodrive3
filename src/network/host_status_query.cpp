#include "network/host_status_query.hpp"

namespace net {
namespace {
constexpr auto k_host_status_timeout = std::chrono::seconds{5};

auto query(std::stop_token stop, const std::string& endpoint) -> host_status_answer {
    host_status_answer answer;
    try {
        const auto deadline = std::chrono::steady_clock::now() + k_host_status_timeout;
        auto       channel  = tcp_channel::connect(endpoint, k_host_status_timeout);
        channel->queue(encode(host_status_request{}));
        std::optional<std::chrono::steady_clock::time_point> connected;
        while (!stop.stop_requested()) {
            const auto packets = channel->pump();
            const auto now     = std::chrono::steady_clock::now();
            if (!connected && channel->connected())
                connected = now;
            for (const auto& bytes : packets) {
                const auto value = decode(bytes);
                if (const auto* status = std::get_if<host_status>(&value)) {
                    answer.status  = *status;
                    answer.latency = std::chrono::duration_cast<std::chrono::milliseconds>(now - connected.value_or(now));
                } else if (const auto* refusal = std::get_if<rejected>(&value))
                    answer.problem = refusal->reason;
                else
                    answer.problem = "The host answered with something other than its status.";
                return answer;
            }
            if (channel->closed())
                return {.problem = "The host closed the connection without answering; it may run an older build."};
            if (now > deadline)
                return {.problem = "No answer within 5 seconds."};
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
    } catch (const std::exception& error) {
        answer.problem = error.what();
    }
    return answer;
}
}

host_status_query::host_status_query(std::string endpoint)
    : m_thread([this, endpoint = std::move(endpoint)](std::stop_token stop) {
        m_answer = query(stop, endpoint);
        m_wz_finished.store(true, std::memory_order_release);
    }) {}

auto host_status_query::answer() const -> const host_status_answer* {
    return m_wz_finished.load(std::memory_order_acquire) ? &m_answer : nullptr;
}
}
