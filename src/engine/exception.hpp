#pragma once

#include <exception>
#include <string>
#include <string_view>
#include <utility>

enum class engine_error_code {
    unknown_application_option,
    application_option_value_missing,
    application_option_value_unexpected,

    executable_location_unavailable,

    vulkan_call_failed,
    vulkan_loader_version_unsupported,

    device_context_already_initialized,
    device_context_instance_not_initialized,
    device_context_surface_missing,
    device_context_device_already_initialized,
    device_context_device_not_initialized,
    no_suitable_vulkan_device,

    glfw_initialization_failed,
    glfw_vulkan_not_supported,
    glfw_window_creation_failed,
    glfw_required_extensions_unavailable,
    window_surface_missing,
    surface_presentation_unsupported,

    shader_open_failed,
    shader_empty,
    shader_read_failed,
    dxc_utils_creation_failed,
    dxc_compiler_creation_failed,
    dxc_include_handler_creation_failed,
    dxc_compile_invocation_failed,
    shader_compilation_failed,
    shader_object_missing,
    shader_spirv_malformed,

    image_dimensions_not_positive,
    image_depth_unsupported,
    image_byte_size_overflow,
    image_format_unsupported,
    image_row_stride_overflow,
    image_data_size_mismatch,
    image_requested_depth_unsupported,
    image_load_failed,
    image_empty_save,
    image_format_unresolved,
    image_write_failed,
};

inline auto engine_error_key(engine_error_code code) noexcept -> const char* {
    switch (code) {
    case engine_error_code::unknown_application_option:
        return "unknown_application_option";
    case engine_error_code::application_option_value_missing:
        return "application_option_value_missing";
    case engine_error_code::application_option_value_unexpected:
        return "application_option_value_unexpected";
    case engine_error_code::executable_location_unavailable:
        return "executable_location_unavailable";
    case engine_error_code::vulkan_call_failed:
        return "vulkan_call_failed";
    case engine_error_code::vulkan_loader_version_unsupported:
        return "vulkan_loader_version_unsupported";
    case engine_error_code::device_context_already_initialized:
        return "device_context_already_initialized";
    case engine_error_code::device_context_instance_not_initialized:
        return "device_context_instance_not_initialized";
    case engine_error_code::device_context_surface_missing:
        return "device_context_surface_missing";
    case engine_error_code::device_context_device_already_initialized:
        return "device_context_device_already_initialized";
    case engine_error_code::device_context_device_not_initialized:
        return "device_context_device_not_initialized";
    case engine_error_code::no_suitable_vulkan_device:
        return "no_suitable_vulkan_device";
    case engine_error_code::glfw_initialization_failed:
        return "glfw_initialization_failed";
    case engine_error_code::glfw_vulkan_not_supported:
        return "glfw_vulkan_not_supported";
    case engine_error_code::glfw_window_creation_failed:
        return "glfw_window_creation_failed";
    case engine_error_code::glfw_required_extensions_unavailable:
        return "glfw_required_extensions_unavailable";
    case engine_error_code::window_surface_missing:
        return "window_surface_missing";
    case engine_error_code::surface_presentation_unsupported:
        return "surface_presentation_unsupported";
    case engine_error_code::shader_open_failed:
        return "shader_open_failed";
    case engine_error_code::shader_empty:
        return "shader_empty";
    case engine_error_code::shader_read_failed:
        return "shader_read_failed";
    case engine_error_code::dxc_utils_creation_failed:
        return "dxc_utils_creation_failed";
    case engine_error_code::dxc_compiler_creation_failed:
        return "dxc_compiler_creation_failed";
    case engine_error_code::dxc_include_handler_creation_failed:
        return "dxc_include_handler_creation_failed";
    case engine_error_code::dxc_compile_invocation_failed:
        return "dxc_compile_invocation_failed";
    case engine_error_code::shader_compilation_failed:
        return "shader_compilation_failed";
    case engine_error_code::shader_object_missing:
        return "shader_object_missing";
    case engine_error_code::shader_spirv_malformed:
        return "shader_spirv_malformed";
    case engine_error_code::image_dimensions_not_positive:
        return "image_dimensions_not_positive";
    case engine_error_code::image_depth_unsupported:
        return "image_depth_unsupported";
    case engine_error_code::image_byte_size_overflow:
        return "image_byte_size_overflow";
    case engine_error_code::image_format_unsupported:
        return "image_format_unsupported";
    case engine_error_code::image_row_stride_overflow:
        return "image_row_stride_overflow";
    case engine_error_code::image_data_size_mismatch:
        return "image_data_size_mismatch";
    case engine_error_code::image_requested_depth_unsupported:
        return "image_requested_depth_unsupported";
    case engine_error_code::image_load_failed:
        return "image_load_failed";
    case engine_error_code::image_empty_save:
        return "image_empty_save";
    case engine_error_code::image_format_unresolved:
        return "image_format_unresolved";
    case engine_error_code::image_write_failed:
        return "image_write_failed";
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
