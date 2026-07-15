#include "platform_specific.hpp"
#include "engine/exception.hpp"

auto executable_directory() -> std::filesystem::path {
#ifdef _WIN32
    std::array<wchar_t, 32768> v_path{};
    const auto                 length = GetModuleFileNameW(nullptr, v_path.data(), static_cast<DWORD>(v_path.size()));
    if (length == 0 || length == v_path.size())
        throw engine_exception(engine_error_code::executable_location_unavailable);
    return std::filesystem::path(std::wstring_view(v_path.data(), length)).parent_path();
#elif defined(__linux__)
    return std::filesystem::read_symlink("/proc/self/exe").parent_path();
#else
    return std::filesystem::current_path();
#endif
}
