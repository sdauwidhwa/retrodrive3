#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

namespace graphics {

class cpu_image {
public:
    enum class file_format {
        from_extension,
        bmp,
        png,
        jpg,
    };

    cpu_image() = default;
    cpu_image(int width, int height, int depth, std::vector<std::uint8_t> data);

    static auto load(const std::filesystem::path& path, int requested_depth = 4) -> cpu_image;

    auto save(const std::filesystem::path& path, file_format format = file_format::from_extension, int jpg_quality = 90) const -> void;

    // Full box-filter mip chain, base level first (a copy of *this) down to 1x1 — every output
    // pixel is the average of the 2x2 (or 2x1/1x2 at an odd edge) source block beneath it, unlike
    // GPU-blit-based downsampling this never needs a live device/queue, so it's usable for any
    // offline/CPU-side asset prep (e.g. deriving a correct per-level normal map from an
    // already-downsampled albedo level, rather than downsampling a full-resolution normal map and
    // needing to renormalize afterward). max_levels caps the chain length (0 = full chain to 1x1).
    auto generate_mip_chain(int max_levels = 0) const -> std::vector<cpu_image>;

    auto width() const noexcept -> int {
        return m_width;
    }

    auto height() const noexcept -> int {
        return m_height;
    }

    auto depth() const noexcept -> int {
        return m_depth;
    }

    auto byte_size() const noexcept -> std::size_t {
        return m_v_data.size();
    }

    auto wz_empty() const noexcept -> bool {
        return m_v_data.empty();
    }

    auto pixels() noexcept -> std::span<std::uint8_t> {
        return {m_v_data.data(), m_v_data.size()};
    }

    auto pixels() const noexcept -> std::span<const std::uint8_t> {
        return {m_v_data.data(), m_v_data.size()};
    }

private:
    int m_depth{0};
    int m_height{0};
    int m_width{0};

    std::vector<std::uint8_t> m_v_data;
};
} // namespace graphics
