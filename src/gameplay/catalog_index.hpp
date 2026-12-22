#pragma once
#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

// A record's position in its compiled catalog (docs/game_data.md). Positions follow the order
// records first appear in load order, so they hold only for one content set: saves and peers
// check the content hash before trusting them.
template <class Record>
struct catalog_index {
    uint16_t value{};
    auto     operator<=>(const catalog_index&) const = default;
};
template <class Record>
auto catalog_size() noexcept -> size_t;
template <class Record>
auto serial_valid(catalog_index<Record> index) noexcept -> bool {
    return index.value < catalog_size<Record>();
}

// A reference to another record. Data files name it by string ID; compiling content resolves it.
template <class Record>
struct catalog_reference {
    std::string           id;
    catalog_index<Record> index;
};
template <class Record>
constexpr auto serial_skip(const catalog_reference<Record>*) {
    return std::array<std::string_view, 1>{"index"};
}
