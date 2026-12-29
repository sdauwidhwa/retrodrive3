#include "webassembly/webassembly_runtime.hpp"
#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <wasmtime.h>

namespace {
constexpr size_t k_host_values_maximum = 16;

auto error_text(wasmtime_error_t* error) -> std::string {
    wasm_name_t message;
    wasmtime_error_message(error, &message);
    std::string text(message.data, message.size);
    wasm_byte_vec_delete(&message);
    wasmtime_error_delete(error);
    return text;
}
auto trap_text(wasm_trap_t* trap) -> std::string {
    std::string          text;
    wasmtime_trap_code_t code{};
    if (wasmtime_trap_code(trap, &code) && code == WASMTIME_TRAP_CODE_OUT_OF_FUEL)
        text = "ran out of fuel";
    else {
        wasm_message_t message;
        wasm_trap_message(trap, &message);
        text.assign(message.data, message.size);
        wasm_byte_vec_delete(&message);
        while (!text.empty() && text.back() == '\0')
            text.pop_back();
    }
    wasm_trap_delete(trap);
    return text;
}

auto engine() -> wasm_engine_t* {
    static wasm_engine_t* const value = [] {
        wasm_config_t* config = wasm_config_new();
        wasmtime_config_strategy_set(config, WASMTIME_STRATEGY_CRANELIFT);
        wasmtime_config_cranelift_nan_canonicalization_set(config, true);
        wasmtime_config_consume_fuel_set(config, true);
        wasmtime_config_wasm_threads_set(config, false);
        wasmtime_config_shared_memory_set(config, false);
        wasmtime_config_wasm_relaxed_simd_set(config, false);
        return wasm_engine_new_with_config(config);
    }();
    return value;
}

auto value_kind(const webassembly_value& value) -> wasm_valkind_t {
    static constexpr std::array<wasm_valkind_t, 4> kinds{WASM_I32, WASM_I64, WASM_F32, WASM_F64};
    return kinds[value.index()];
}
auto to_wasmtime(const webassembly_value& value) -> wasmtime_val_t {
    wasmtime_val_t result{};
    std::visit(
        [&](auto held) {
            using held_type = decltype(held);
            if constexpr (std::is_same_v<held_type, int32_t>) {
                result.kind   = WASMTIME_I32;
                result.of.i32 = held;
            } else if constexpr (std::is_same_v<held_type, int64_t>) {
                result.kind   = WASMTIME_I64;
                result.of.i64 = held;
            } else if constexpr (std::is_same_v<held_type, float>) {
                result.kind   = WASMTIME_F32;
                result.of.f32 = held;
            } else {
                result.kind   = WASMTIME_F64;
                result.of.f64 = held;
            }
        },
        value);
    return result;
}
auto from_wasmtime(const wasmtime_val_t& value) -> webassembly_value {
    switch (value.kind) {
    case WASMTIME_I32:
        return value.of.i32;
    case WASMTIME_I64:
        return value.of.i64;
    case WASMTIME_F32:
        return value.of.f32;
    case WASMTIME_F64:
        return value.of.f64;
    default:
        throw webassembly_error("Only integer and float values cross between the game and WebAssembly");
    }
}

auto function_type(const webassembly_host_function& host) -> wasm_functype_t* {
    wasm_valtype_vec_t parameters, results;
    wasm_valtype_vec_new_uninitialized(&parameters, host.parameters.size());
    for (size_t index = 0; index < host.parameters.size(); ++index)
        parameters.data[index] = wasm_valtype_new(value_kind(host.parameters[index]));
    wasm_valtype_vec_new_uninitialized(&results, host.results.size());
    for (size_t index = 0; index < host.results.size(); ++index)
        results.data[index] = wasm_valtype_new(value_kind(host.results[index]));
    return wasm_functype_new(&parameters, &results);
}

auto host_callback(void* environment, wasmtime_caller_t* p_caller, const wasmtime_val_t* arguments, size_t argument_count, wasmtime_val_t* results, size_t result_count) -> wasm_trap_t* {
    auto& host = *static_cast<webassembly_host_function*>(environment);
    try {
        std::array<webassembly_value, k_host_values_maximum> inputs, outputs;
        for (size_t index = 0; index < argument_count; ++index)
            inputs[index] = from_wasmtime(arguments[index]);
        std::ranges::copy(host.results, outputs.begin());
        webassembly_caller caller(p_caller);
        host.call(caller, {inputs.data(), argument_count}, {outputs.data(), result_count});
        for (size_t index = 0; index < result_count; ++index)
            results[index] = to_wasmtime(outputs[index]);
        return nullptr;
    } catch (const std::exception& error) {
        return wasmtime_trap_new(error.what(), std::strlen(error.what()));
    }
}

auto caller_memory(void* p_caller, uint64_t address, uint64_t size) -> std::byte* {
    auto*             caller = static_cast<wasmtime_caller_t*>(p_caller);
    wasmtime_extern_t item;
    if (!wasmtime_caller_export_get(caller, "memory", 6, &item) || item.kind != WASMTIME_EXTERN_MEMORY)
        throw webassembly_error("The module exports no memory");
    auto* context = wasmtime_caller_context(caller);
    if (address + size > wasmtime_memory_data_size(context, &item.of.memory))
        throw webassembly_error(std::format("{} bytes at {} lie outside the module's memory", size, address));
    return reinterpret_cast<std::byte*>(wasmtime_memory_data(context, &item.of.memory)) + address;
}

auto same_kinds(const wasm_valtype_vec_t& types, std::span<const webassembly_value> values) -> bool {
    if (types.size != values.size())
        return false;
    for (size_t index = 0; index < types.size; ++index)
        if (wasm_valtype_kind(types.data[index]) != value_kind(values[index]))
            return false;
    return true;
}
} // namespace

auto webassembly_caller::read(uint32_t address, std::span<std::byte> destination) const -> void {
    if (!destination.empty())
        std::memcpy(destination.data(), caller_memory(m_p_caller, address, destination.size()), destination.size());
}
auto webassembly_caller::write(uint32_t address, std::span<const std::byte> source) -> void {
    if (!source.empty())
        std::memcpy(caller_memory(m_p_caller, address, source.size()), source.data(), source.size());
}
auto webassembly_caller::charge(uint64_t fuel) -> void {
    auto*    context   = wasmtime_caller_context(static_cast<wasmtime_caller_t*>(m_p_caller));
    uint64_t remaining = 0;
    if (auto* error = wasmtime_context_get_fuel(context, &remaining))
        throw webassembly_error(error_text(error));
    if (remaining < fuel)
        throw webassembly_error("ran out of fuel");
    if (auto* error = wasmtime_context_set_fuel(context, remaining - fuel))
        throw webassembly_error(error_text(error));
}

struct webassembly_module::implementation {
    wasmtime_module_t*       module{};
    std::vector<std::string> functions;
    ~implementation() {
        if (module)
            wasmtime_module_delete(module);
    }
};

webassembly_module::webassembly_module(std::span<const uint8_t> code)
    : m_implementation(std::make_unique<implementation>()) {
    if (auto* error = wasmtime_module_new(engine(), code.data(), code.size(), &m_implementation->module))
        throw webassembly_error(std::format("Not a valid WebAssembly module: {}", error_text(error)));
    wasm_exporttype_vec_t exports;
    wasmtime_module_exports(m_implementation->module, &exports);
    for (size_t i = 0; i < exports.size; ++i)
        if (wasm_externtype_kind(wasm_exporttype_type(exports.data[i])) == WASM_EXTERN_FUNC) {
            const auto* name = wasm_exporttype_name(exports.data[i]);
            m_implementation->functions.emplace_back(name->data, name->size);
        }
    wasm_exporttype_vec_delete(&exports);
}
webassembly_module::~webassembly_module() = default;
auto webassembly_module::exports_function(std::string_view export_name) const -> bool { return std::ranges::contains(m_implementation->functions, export_name); }

auto webassembly_module::call(std::string_view export_name, std::span<const webassembly_value> arguments, std::span<webassembly_host_function> host_functions, const webassembly_limits& limits) const -> std::vector<webassembly_value> {
    const std::unique_ptr<wasmtime_store_t, decltype(&wasmtime_store_delete)> store(wasmtime_store_new(engine(), nullptr, nullptr), wasmtime_store_delete);
    wasmtime_store_limiter(store.get(), limits.memory_bytes, 10'000, 1, 1, 1);
    auto* context = wasmtime_store_context(store.get());
    if (auto* error = wasmtime_context_set_fuel(context, limits.fuel))
        throw webassembly_error(error_text(error));

    const std::unique_ptr<wasmtime_linker_t, decltype(&wasmtime_linker_delete)> linker(wasmtime_linker_new(engine()), wasmtime_linker_delete);
    for (auto& host : host_functions) {
        if (host.parameters.size() > k_host_values_maximum || host.results.size() > k_host_values_maximum)
            throw webassembly_error(std::format("{}.{} takes or returns too many values", host.module, host.name));
        auto* type  = function_type(host);
        auto* error = wasmtime_linker_define_func(linker.get(), host.module.data(), host.module.size(), host.name.data(), host.name.size(), type, host_callback, &host, nullptr);
        wasm_functype_delete(type);
        if (error)
            throw webassembly_error(error_text(error));
    }

    wasmtime_instance_t instance;
    wasm_trap_t*        trap = nullptr;
    if (auto* error = wasmtime_linker_instantiate(linker.get(), context, m_implementation->module, &instance, &trap))
        throw webassembly_error(std::format("Could not instantiate the module: {}", error_text(error)));
    if (trap)
        throw webassembly_error(std::format("The module trapped while starting: {}", trap_text(trap)));

    wasmtime_extern_t item;
    if (!wasmtime_instance_export_get(context, &instance, export_name.data(), export_name.size(), &item) || item.kind != WASMTIME_EXTERN_FUNC)
        throw webassembly_error(std::format("The module exports no function {}", export_name));
    wasm_functype_t* type         = wasmtime_func_type(context, &item.of.func);
    const bool       wz_matching  = same_kinds(*wasm_functype_params(type), arguments);
    const size_t     result_count = wasm_functype_results(type)->size;
    wasm_functype_delete(type);
    if (!wz_matching)
        throw webassembly_error(std::format("{} takes other parameters", export_name));

    std::vector<wasmtime_val_t> inputs, outputs(result_count);
    for (const auto& argument : arguments)
        inputs.push_back(to_wasmtime(argument));
    if (auto* error = wasmtime_func_call(context, &item.of.func, inputs.data(), inputs.size(), outputs.data(), outputs.size(), &trap))
        throw webassembly_error(std::format("{} failed: {}", export_name, error_text(error)));
    if (trap)
        throw webassembly_error(std::format("{} trapped: {}", export_name, trap_text(trap)));
    std::vector<webassembly_value> results;
    for (const auto& output : outputs)
        results.push_back(from_wasmtime(output));
    return results;
}
