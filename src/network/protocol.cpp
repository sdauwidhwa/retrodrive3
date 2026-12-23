#include "network/protocol.hpp"
#include "runtime/build_compatibility.hpp"
#include "utils/serial/binary.hpp"
#include <stdexcept>

namespace net {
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
