#include "network/protocol.hpp"
#include "runtime/build_compatibility.hpp"
#include "utils/serial/binary.hpp"
#include "utils/utf8.hpp"
#include <stdexcept>

namespace net {
auto valid_chat_text(std::string_view text) -> bool {
    if (text.empty() || text.size() > k_chat_text_bytes_maximum)
        return false;
    const auto decoded = to_u32string(text);
    return to_utf8(decoded) == text && std::ranges::none_of(decoded, [](char32_t c) { return c < 0x20 || (c >= 0x7f && c < 0xa0); });
}
auto encode(const message& value) -> packet {
    auto bytes = serial::to_binary(value);
    if (bytes.size() > max_packet_bytes)
        throw std::length_error("protocol message too large");
    return bytes;
}
auto decode(std::span<const uint8_t> bytes) -> message {
    if (bytes.empty() || bytes.size() > max_packet_bytes)
        throw std::invalid_argument("invalid protocol message length");
    if (bytes[0] == 0) {
        // A foreign build may lay out the rest differently. Stop at the ID so the server can refuse it.
        serial::binary_reader in{bytes.subspan(1)};
        hello                 greeting;
        serial::read_binary(in, greeting.build);
        if (!same_build(greeting.build))
            return greeting;
    }
    return serial::from_binary<message>(bytes);
}
}
