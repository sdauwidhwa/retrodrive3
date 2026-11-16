#pragma once

#include "perf/zone_marker.hpp"

#include <condition_variable>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>

// Thread-safe memoization for immutable values that are pure functions of a key. The first caller
// generates outside the map lock; concurrent callers for the same key wait on that one result.
// Different keys generate concurrently. Failed generations wake every waiter and are removed so a
// later call can retry.
template <typename TKey, typename TValue, typename THasher = std::hash<TKey>>
class deterministic_generation_cache {
public:
    using value_ptr = std::shared_ptr<const TValue>;

    deterministic_generation_cache() = default;

    deterministic_generation_cache(const deterministic_generation_cache&)                    = delete;
    auto operator=(const deterministic_generation_cache&) -> deterministic_generation_cache& = delete;
    deterministic_generation_cache(deterministic_generation_cache&&)                         = delete;
    auto operator=(deterministic_generation_cache&&) -> deterministic_generation_cache&      = delete;

    template <typename TGenerate>
    [[nodiscard]] auto get_or_generate(const TKey& key, TGenerate&& generate) -> value_ptr {
        std::shared_ptr<entry> selected;
        bool                   wz_generate_here = false;
        {
            std::scoped_lock lock(m_mutex);
            if (const auto found = m_entries.find(key); found != m_entries.end()) {
                selected = found->second;
            } else {
                selected = std::make_shared<entry>();
                m_entries.emplace(key, selected);
                wz_generate_here = true;
            }
        }

        if (wz_generate_here) {
            try {
                value_ptr generated = std::make_shared<const TValue>(std::invoke(std::forward<TGenerate>(generate)));
                {
                    std::scoped_lock lock(selected->mutex);
                    selected->value    = std::move(generated);
                    selected->complete = true;
                }
                selected->cv.notify_all();
            } catch (...) {
                {
                    std::scoped_lock lock(selected->mutex);
                    selected->failure  = std::current_exception();
                    selected->complete = true;
                }
                {
                    std::scoped_lock lock(m_mutex);
                    const auto       found = m_entries.find(key);
                    if (found != m_entries.end() && found->second == selected)
                        m_entries.erase(found);
                }
                selected->cv.notify_all();
            }
        } else {
            std::unique_lock lock(selected->mutex);
            if (!selected->complete) {
                perf_zone_cpu wait_zone("generation_cache_wait", std::source_location::current(), {}, zone_kind::cpu_wait);
                selected->cv.wait(lock, [&] { return selected->complete; });
            }
        }

        if (selected->failure)
            std::rethrow_exception(selected->failure);
        return selected->value;
    }

    // Observes an already-completed value without waiting for an in-progress generator. This lets
    // finite worker pools express generation dependencies as separately scheduled jobs instead of
    // occupying workers on condition-variable waits.
    [[nodiscard]] auto try_get(const TKey& key) -> value_ptr {
        std::shared_ptr<entry> selected;
        {
            std::scoped_lock lock(m_mutex);
            const auto       found = m_entries.find(key);
            if (found == m_entries.end())
                return {};
            selected = found->second;
        }

        std::scoped_lock lock(selected->mutex);
        if (!selected->complete || selected->failure)
            return {};
        return selected->value;
    }

    // Removing the lookup entry never invalidates values already returned to callers. This is used
    // by transient single-flight caches after a generated value has moved into its durable owner.
    auto erase(const TKey& key) -> bool {
        std::scoped_lock lock(m_mutex);
        return m_entries.erase(key) != 0;
    }

private:
    struct entry {
        std::mutex              mutex;
        std::condition_variable cv;
        value_ptr               value;
        std::exception_ptr      failure;
        bool                    complete{};
    };

    std::mutex                                                m_mutex;
    std::unordered_map<TKey, std::shared_ptr<entry>, THasher> m_entries;
};
