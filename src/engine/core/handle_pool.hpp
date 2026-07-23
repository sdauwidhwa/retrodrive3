#pragma once

#include <cstdint>
#include <limits>
#include <span>
#include <utility>
#include <vector>

#include <glm/ext/matrix_float4x4.hpp>
#include <glm/ext/matrix_transform.hpp>
#include <glm/ext/quaternion_float.hpp>
#include <glm/ext/vector_float3.hpp>
#include <glm/gtc/quaternion.hpp>

struct transform {
    glm::vec3 translation{0.0f, 0.0f, 0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 scale{1.0f, 1.0f, 1.0f};

    auto matrix() const noexcept -> glm::mat4 {
        auto result = glm::translate(glm::mat4{1.0f}, translation) * glm::mat4_cast(rotation);
        return glm::scale(result, scale);
    }
};

template <typename TTag>
struct compact_handle {
    static constexpr std::uint32_t invalid_index = std::numeric_limits<std::uint32_t>::max();

    std::uint32_t index{invalid_index};
    std::uint32_t generation{0};

    auto wz_valid() const noexcept -> bool {
        return index != invalid_index && generation != 0;
    }

    explicit operator bool() const noexcept {
        return wz_valid();
    }

    friend auto operator==(compact_handle, compact_handle) -> bool = default;
};

struct tag_bindless_texture {};
struct tag_mesh_asset {};
struct tag_rendered_object_simple {};
struct tag_rendered_object_primary {};
struct tag_primary_pbr_material {};

using handle_bindless_texture        = compact_handle<tag_bindless_texture>;
using handle_mesh_asset              = compact_handle<tag_mesh_asset>;
using handle_rendered_object_simple  = compact_handle<tag_rendered_object_simple>;
using handle_rendered_object_primary = compact_handle<tag_rendered_object_primary>;
using handle_primary_pbr_material    = compact_handle<tag_primary_pbr_material>;

template <typename TData, typename THandle>
class compact_pool {
public:
    auto create(TData data) -> THandle {
        std::uint32_t sparse_index{0};
        if (m_v_free_sparse.empty()) {
            sparse_index = static_cast<std::uint32_t>(m_v_generations.size());
            m_v_generations.push_back(1);
            m_v_sparse_to_dense.push_back(THandle::invalid_index);
        } else {
            sparse_index = m_v_free_sparse.back();
            m_v_free_sparse.pop_back();
        }

        const auto dense_index            = static_cast<std::uint32_t>(m_v_data.size());
        m_v_sparse_to_dense[sparse_index] = dense_index;
        m_v_dense_to_sparse.push_back(sparse_index);
        m_v_data.push_back(std::move(data));

        return {.index = sparse_index, .generation = m_v_generations[sparse_index]};
    }

    auto destroy(THandle handle) noexcept -> void {
        if (!wz_alive(handle))
            return;

        const std::uint32_t dense_index = m_v_sparse_to_dense[handle.index];
        const std::uint32_t last_dense  = static_cast<std::uint32_t>(m_v_data.size() - 1);
        if (dense_index != last_dense) {
            m_v_data[dense_index]             = std::move(m_v_data[last_dense]);
            const std::uint32_t moved_sparse  = m_v_dense_to_sparse[last_dense];
            m_v_dense_to_sparse[dense_index]  = moved_sparse;
            m_v_sparse_to_dense[moved_sparse] = dense_index;
        }

        m_v_data.pop_back();
        m_v_dense_to_sparse.pop_back();
        m_v_sparse_to_dense[handle.index] = THandle::invalid_index;
        {
            // Advance generation while keeping zero reserved as invalid.
            const auto next               = m_v_generations[handle.index] + 1;
            m_v_generations[handle.index] = next == 0 ? 1 : next;
        }
        m_v_free_sparse.push_back(handle.index);
    }

    auto get(THandle handle) noexcept -> TData* {
        if (!wz_alive(handle))
            return nullptr;
        return &m_v_data[m_v_sparse_to_dense[handle.index]];
    }

    auto get(THandle handle) const noexcept -> const TData* {
        if (!wz_alive(handle))
            return nullptr;
        return &m_v_data[m_v_sparse_to_dense[handle.index]];
    }

    auto wz_alive(THandle handle) const noexcept -> bool {
        return handle.wz_valid() && handle.index < m_v_generations.size() && m_v_generations[handle.index] == handle.generation &&
               m_v_sparse_to_dense[handle.index] != THandle::invalid_index;
    }

    auto items() noexcept -> std::span<TData> {
        return m_v_data;
    }

    auto items() const noexcept -> std::span<const TData> {
        return m_v_data;
    }

    auto size() const noexcept -> std::size_t {
        return m_v_data.size();
    }

    auto empty() const noexcept -> bool {
        return m_v_data.empty();
    }

    auto clear() noexcept -> void {
        m_v_data.clear();
        m_v_dense_to_sparse.clear();
        m_v_sparse_to_dense.clear();
        m_v_generations.clear();
        m_v_free_sparse.clear();
    }

private:
    std::vector<TData>         m_v_data;
    std::vector<std::uint32_t> m_v_dense_to_sparse;
    std::vector<std::uint32_t> m_v_sparse_to_dense;
    std::vector<std::uint32_t> m_v_generations;
    std::vector<std::uint32_t> m_v_free_sparse;
};
