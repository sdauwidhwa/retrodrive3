#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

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
