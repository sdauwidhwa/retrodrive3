#include "engine/shader_manager.hpp"
#include "engine/device_context.hpp"
#include "engine/exception.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <array>
#include <cstdint>
#include <dxc/dxcapi.h>
#include <fmt/format.h>
#include <fstream>
#include <string>

namespace {

template <typename T>
class com_ptr {
public:
    com_ptr() = default;
    ~com_ptr() {
        if (m_p_value)
            m_p_value->Release();
    }

    com_ptr(const com_ptr&)                    = delete;
    auto operator=(const com_ptr&) -> com_ptr& = delete;

    auto get() const -> T* {
        return m_p_value;
    }

    auto put() -> T** {
        return &m_p_value;
    }

    auto operator->() const -> T* {
        return m_p_value;
    }

private:
    T* m_p_value{nullptr};
};

auto compile_shader(const std::filesystem::path& path, const wchar_t* p_profile) -> std::vector<uint32_t> {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
        throw engine_exception(engine_error_code::shader_open_failed, path.string());

    const auto file_size = file.tellg();
    if (file_size <= 0)
        throw engine_exception(engine_error_code::shader_empty, path.string());

    std::string source(static_cast<size_t>(file_size), '\0');
    file.seekg(0);
    if (!file.read(source.data(), file_size))
        throw engine_exception(engine_error_code::shader_read_failed, path.string());

    com_ptr<IDxcUtils>          p_utils;
    com_ptr<IDxcCompiler3>      p_compiler;
    com_ptr<IDxcIncludeHandler> p_include_handler;

    if (FAILED(DxcCreateInstance(CLSID_DxcUtils, IID_PPV_ARGS(p_utils.put()))))
        throw engine_exception(engine_error_code::dxc_utils_creation_failed, path.string());
    if (FAILED(DxcCreateInstance(CLSID_DxcCompiler, IID_PPV_ARGS(p_compiler.put()))))
        throw engine_exception(engine_error_code::dxc_compiler_creation_failed, path.string());
    if (FAILED(p_utils->CreateDefaultIncludeHandler(p_include_handler.put())))
        throw engine_exception(engine_error_code::dxc_include_handler_creation_failed, path.string());

    const DxcBuffer source_buffer{
        .Ptr      = source.data(),
        .Size     = source.size(),
        .Encoding = DXC_CP_UTF8,
    };
    const auto                     include_directory = path.parent_path().wstring();
    std::array<const wchar_t*, 12> v_arguments{
        L"-E",
        L"main",
        L"-T",
        p_profile,
        L"-spirv",
        L"-fspv-target-env=vulkan1.3",
        L"-HV",
        L"2021",
        L"-I",
        include_directory.c_str(),
        L"-O3",
        L"-WX",
    };

    com_ptr<IDxcResult> p_result;
    const auto          compile_result = p_compiler->Compile(
        &source_buffer,
        v_arguments.data(),
        static_cast<uint32_t>(v_arguments.size()),
        p_include_handler.get(),
        IID_PPV_ARGS(p_result.put()));
    if (FAILED(compile_result))
        throw engine_exception(engine_error_code::dxc_compile_invocation_failed, path.string());

    com_ptr<IDxcBlobUtf8> p_diagnostics;
    p_result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(p_diagnostics.put()), nullptr);

    HRESULT status{};
    p_result->GetStatus(&status);
    if (FAILED(status)) {
        const auto* p_message = p_diagnostics.get() ? p_diagnostics->GetStringPointer() : "No diagnostics were returned";
        throw engine_exception(engine_error_code::shader_compilation_failed, p_message);
    }

    com_ptr<IDxcBlob> p_object;
    if (FAILED(p_result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(p_object.put()), nullptr)) || !p_object.get())
        throw engine_exception(engine_error_code::shader_object_missing, path.string());
    if (p_object->GetBufferSize() % sizeof(uint32_t) != 0)
        throw engine_exception(engine_error_code::shader_spirv_malformed, path.string());

    const auto* p_words = static_cast<const uint32_t*>(p_object->GetBufferPointer());
    return {p_words, p_words + p_object->GetBufferSize() / sizeof(uint32_t)};
}

} // namespace

shader_manager::~shader_manager() {
    reset();
}

auto shader_manager::initialize() noexcept -> void {
    reset();
}

auto shader_manager::load(const std::filesystem::path& path, const wchar_t* p_profile) -> VkShaderModule {
    const auto                     spirv = compile_shader(path, p_profile);
    const VkShaderModuleCreateInfo create_info{
        .sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = spirv.size() * sizeof(uint32_t),
        .pCode    = spirv.data(),
    };

    VkShaderModule module{VK_NULL_HANDLE};
    const auto     result = vkCreateShaderModule(device_context::instance().device(), &create_info, nullptr, &module);
    if (result != VK_SUCCESS)
        throw engine_exception(engine_error_code::vulkan_call_failed, "vkCreateShaderModule");

    m_v_modules.push_back(module);
    return module;
}

auto shader_manager::reset() noexcept -> void {
    if (!m_v_modules.empty()) {
        const VkDevice device = device_context::instance().device();
        if (device != VK_NULL_HANDLE) {
            for (const auto module : m_v_modules)
                vkDestroyShaderModule(device, module, nullptr);
        }
    }
    m_v_modules.clear();
}
