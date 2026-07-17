#pragma once

#include <exception>
#include <string>
#include <string_view>
#include <utility>

enum class engine_error_code {
#define LINE(name, key) name,
#include "exception_codes.inc"
#undef LINE
};

inline auto engine_error_key(engine_error_code code) noexcept -> const char* {
    switch (code) {
#define LINE(name, key)           \
    case engine_error_code::name: \
        return key;
#include "exception_codes.inc"
#undef LINE
    }

    return "unknown_engine_error";
}

class engine_exception : public std::exception {
public:
    explicit engine_exception(engine_error_code code, std::string detail = {})
        : m_code(code)
        , m_detail(std::move(detail)) {}

    auto code() const noexcept -> engine_error_code {
        return m_code;
    }

    auto key() const noexcept -> std::string_view {
        return engine_error_key(m_code);
    }

    auto what() const noexcept -> const char* override {
        return engine_error_key(m_code);
    }

    auto detail() const noexcept -> std::string_view {
        return m_detail;
    }

private:
    engine_error_code m_code;
    std::string       m_detail;
};
