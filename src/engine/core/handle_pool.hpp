#pragma once

#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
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
struct tag_dom_node {};

using handle_bindless_texture        = compact_handle<tag_bindless_texture>;
using handle_mesh_asset              = compact_handle<tag_mesh_asset>;
using handle_rendered_object_simple  = compact_handle<tag_rendered_object_simple>;
using handle_rendered_object_primary = compact_handle<tag_rendered_object_primary>;
using handle_primary_pbr_material    = compact_handle<tag_primary_pbr_material>;
using handle_dom_node                = compact_handle<tag_dom_node>;

// Naive pointer pool: every live object is its own heap allocation (owned by the slot vector),
// addressed directly by sparse index — never packed into a single contiguous array. That's the
// whole point: a TData* returned by get() stays valid for the object's entire lifetime, since
// nothing ever relocates it (unlike a swap-remove/dense-array scheme, where destroying one object
// can move a different, still-live object to a new address). The tradeoff is one heap allocation
// per object instead of amortized-contiguous storage — acceptable at this engine's stated scale
// (tens to hundreds of live objects per pool), and simpler than a paged/tombstone compromise that
// would still add complexity without yet having a concrete need for it.
template <typename TData, typename THandle>
class object_pool {
private:
    using slot_vector = std::vector<std::unique_ptr<TData>>;

public:
    class iterator {
    public:
        using iterator_category = std::forward_iterator_tag;
        using value_type        = TData;
        using difference_type   = std::ptrdiff_t;
        using pointer           = TData*;
        using reference         = TData&;

        iterator() = default;

        auto operator*() const noexcept -> TData& {
            return **m_current;
        }

        auto operator->() const noexcept -> TData* {
            return m_current->get();
        }

        auto operator++() noexcept -> iterator& {
            ++m_current;
            skip_empty();
            return *this;
        }

        auto operator++(int) noexcept -> iterator {
            iterator result = *this;
            ++(*this);
            return result;
        }

        friend auto operator==(const iterator&, const iterator&) -> bool = default;

    private:
        friend class object_pool;

        iterator(typename slot_vector::iterator current, typename slot_vector::iterator end) noexcept
            : m_current(current)
            , m_end(end) {
            skip_empty();
        }

        auto skip_empty() noexcept -> void {
            while (m_current != m_end && !*m_current)
                ++m_current;
        }

        typename slot_vector::iterator m_current{};
        typename slot_vector::iterator m_end{};
    };

    class const_iterator {
    public:
        using iterator_category = std::forward_iterator_tag;
        using value_type        = TData;
        using difference_type   = std::ptrdiff_t;
        using pointer           = const TData*;
        using reference         = const TData&;

        const_iterator() = default;

        auto operator*() const noexcept -> const TData& {
            return **m_current;
        }

        auto operator->() const noexcept -> const TData* {
            return m_current->get();
        }

        auto operator++() noexcept -> const_iterator& {
            ++m_current;
            skip_empty();
            return *this;
        }

        auto operator++(int) noexcept -> const_iterator {
            const_iterator result = *this;
            ++(*this);
            return result;
        }

        friend auto operator==(const const_iterator&, const const_iterator&) -> bool = default;

    private:
        friend class object_pool;

        const_iterator(typename slot_vector::const_iterator current, typename slot_vector::const_iterator end) noexcept
            : m_current(current)
            , m_end(end) {
            skip_empty();
        }

        auto skip_empty() noexcept -> void {
            while (m_current != m_end && !*m_current)
                ++m_current;
        }

        typename slot_vector::const_iterator m_current{};
        typename slot_vector::const_iterator m_end{};
    };

    // Both views skip destroyed (null) slots transparently in their iterators; empty()/begin()/
    // end() are the only surface callers need for range-for, matching how items() was used as a
    // std::span before.
    class view {
    public:
        view() = default;

        explicit view(slot_vector& slots) noexcept
            : m_p_slots(&slots) {}

        auto begin() const noexcept -> iterator {
            return {m_p_slots->begin(), m_p_slots->end()};
        }

        auto end() const noexcept -> iterator {
            return {m_p_slots->end(), m_p_slots->end()};
        }

        auto empty() const noexcept -> bool {
            return begin() == end();
        }

    private:
        slot_vector* m_p_slots{nullptr};
    };

    class const_view {
    public:
        const_view() = default;

        explicit const_view(const slot_vector& slots) noexcept
            : m_p_slots(&slots) {}

        auto begin() const noexcept -> const_iterator {
            return {m_p_slots->begin(), m_p_slots->end()};
        }

        auto end() const noexcept -> const_iterator {
            return {m_p_slots->end(), m_p_slots->end()};
        }

        auto empty() const noexcept -> bool {
            return begin() == end();
        }

    private:
        const slot_vector* m_p_slots{nullptr};
    };

    auto create(TData data) -> THandle {
        std::uint32_t index{0};
        if (m_v_free.empty()) {
            index = static_cast<std::uint32_t>(m_v_slots.size());
            m_v_generations.push_back(1);
            m_v_slots.push_back(std::make_unique<TData>(std::move(data)));
        } else {
            index            = m_v_free.back();
            m_v_free.pop_back();
            m_v_slots[index] = std::make_unique<TData>(std::move(data));
        }

        ++m_live_count;
        return {.index = index, .generation = m_v_generations[index]};
    }

    auto destroy(THandle handle) noexcept -> void {
        if (!wz_alive(handle))
            return;

        m_v_slots[handle.index].reset();
        {
            // Advance generation while keeping zero reserved as invalid.
            const auto next               = m_v_generations[handle.index] + 1;
            m_v_generations[handle.index] = next == 0 ? 1 : next;
        }
        m_v_free.push_back(handle.index);
        --m_live_count;
    }

    auto get(THandle handle) noexcept -> TData* {
        if (!wz_alive(handle))
            return nullptr;
        return m_v_slots[handle.index].get();
    }

    auto get(THandle handle) const noexcept -> const TData* {
        if (!wz_alive(handle))
            return nullptr;
        return m_v_slots[handle.index].get();
    }

    auto wz_alive(THandle handle) const noexcept -> bool {
        return handle.wz_valid() && handle.index < m_v_slots.size() && m_v_generations[handle.index] == handle.generation &&
               m_v_slots[handle.index] != nullptr;
    }

    auto items() noexcept -> view {
        return view{m_v_slots};
    }

    auto items() const noexcept -> const_view {
        return const_view{m_v_slots};
    }

    auto size() const noexcept -> std::size_t {
        return m_live_count;
    }

    auto empty() const noexcept -> bool {
        return m_live_count == 0;
    }

    auto clear() noexcept -> void {
        m_v_slots.clear();
        m_v_generations.clear();
        m_v_free.clear();
        m_live_count = 0;
    }

private:
    slot_vector                 m_v_slots;
    std::vector<std::uint32_t> m_v_generations;
    std::vector<std::uint32_t> m_v_free;
    std::size_t                 m_live_count{0};
};
