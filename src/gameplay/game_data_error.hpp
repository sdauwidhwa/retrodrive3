#pragma once
#include <stdexcept>
#include <string>

// Paths name members and list indices joined by '/', such as "sockets/2/kind". The alternative of
// a variant adds nothing: "modules/0/seconds_per_unit".

// A record check that failed on one member.
struct game_data_field_error : std::runtime_error {
    std::string path;
    game_data_field_error(std::string at, const std::string& problem)
        : std::runtime_error(problem)
        , path(std::move(at)) {}
};
// A failed merge or compile. record is empty when no record is at fault, path when the whole record
// is; problem is the message without the record.
struct game_data_error : std::runtime_error {
    std::string record, path, problem;
    game_data_error(std::string id, std::string at, std::string what_failed, const std::string& message)
        : std::runtime_error(message)
        , record(std::move(id))
        , path(std::move(at))
        , problem(std::move(what_failed)) {}
};
