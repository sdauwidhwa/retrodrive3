// Serializes a struct to JSON with no per-type code.
//
// Build with the reflection-enabled Clang as described in docs/build.md.

#include "simple_json.hpp"

#include <cstdio>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

enum class tier { free,
                  pro };

struct address {
    std::string city;
    int         zip;
};

struct user_info {
    std::string              name;
    int                      balance;
    bool                     active;
    double                   score;
    tier                     plan;
    unsigned                 level : 4;
    std::vector<std::string> tags;
    std::optional<address>   home;
    std::optional<address>   work;
    int                      lucky[3];

    int id() const { return internal_id; }

private:
    int internal_id = 7; // Not public, so not serialized.
};

// The queries the serializer is built from, checked at compile time.
using info = reflection<user_info>;
static_assert(info::variable_count == 10);
static_assert(std::is_same_v<info::variable_type<1>, int>);
static_assert(std::string_view(info::variable_name<7>) == "home");
static_assert(info::is_bit_field<5>);

int main() {
    user_info user;
    user.name     = "Ada \"Countess\" Lovelace\n";
    user.balance  = -42;
    user.active   = true;
    user.score    = 99.5;
    user.plan     = tier::pro;
    user.level    = 9;
    user.tags     = {"math", "engines"};
    user.home     = address{"London", 12345};
    user.lucky[0] = 3;
    user.lucky[1] = 7;
    user.lucky[2] = 11;

    std::puts(simple_json::to_json(user).c_str());
}
