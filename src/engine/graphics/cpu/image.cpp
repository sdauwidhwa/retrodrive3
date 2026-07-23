#include "engine/graphics/cpu/image.hpp"
#include "engine/exception.hpp"

#define STBI_FAILURE_USERMSG
#define STBI_ONLY_BMP
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
// GCC 16's <emmintrin.h> rejects _mm_slli_si128/_mm_srli_si128 in stb_image's SSE2 chroma
// resample path as "not an 8-bit immediate" specifically when compiled through a precompiled
// header (reproduces with -include cmake_pch.hxx, not without it) — an always-inline-across-PCH-
// boundary front-end quirk, not a real non-constant argument. Disabling stb_image's SIMD path
// (its own documented escape hatch, see the "defining STBI_NO_SIMD" comment in stb_image.h) only
// costs some throughput on one JPEG chroma-upsampling code path; there's always a scalar fallback.
#define STBI_NO_SIMD
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <algorithm>
#include <cctype>
#include <limits>
#include <memory>
#include <string>
#include <utility>

namespace {

auto checked_byte_count(int width, int height, int depth) -> std::size_t {
    if (width <= 0 || height <= 0)
        throw engine_exception(engine_error_code::image_dimensions_not_positive);
    if (depth < 1 || depth > 4)
        throw engine_exception(engine_error_code::image_depth_unsupported);

    const auto w = static_cast<std::size_t>(width);
    const auto h = static_cast<std::size_t>(height);
    const auto d = static_cast<std::size_t>(depth);

    if (w > std::numeric_limits<std::size_t>::max() / h || w * h > std::numeric_limits<std::size_t>::max() / d)
        throw engine_exception(engine_error_code::image_byte_size_overflow);

    return w * h * d;
}

auto file_format_from_extension(const std::filesystem::path& path) -> cpu_image::file_format {
    auto extension = path.extension().string();
    for (char& character : extension)
        character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));

    if (extension == ".bmp")
        return cpu_image::file_format::bmp;
    if (extension == ".png")
        return cpu_image::file_format::png;
    if (extension == ".jpg" || extension == ".jpeg")
        return cpu_image::file_format::jpg;

    throw engine_exception(engine_error_code::image_format_unsupported, extension);
}

auto image_write_stride(int width, int depth) -> int {
    const auto stride = checked_byte_count(width, 1, depth);
    if (stride > static_cast<std::size_t>(std::numeric_limits<int>::max()))
        throw engine_exception(engine_error_code::image_row_stride_overflow);
    return static_cast<int>(stride);
}

} // namespace

cpu_image::cpu_image(int width, int height, int depth, std::vector<std::uint8_t> data)
    : m_depth(depth)
    , m_height(height)
    , m_width(width)
    , m_v_data(std::move(data)) {
    if (m_v_data.size() != checked_byte_count(m_width, m_height, m_depth))
        throw engine_exception(engine_error_code::image_data_size_mismatch);
}

auto cpu_image::load(const std::filesystem::path& path, int requested_depth) -> cpu_image {
    if (requested_depth < 0 || requested_depth > 4)
        throw engine_exception(engine_error_code::image_requested_depth_unsupported, path.string());

    int width{0};
    int height{0};
    int source_depth{0};

    const auto                                           filename = path.string();
    std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> p_pixels{
        stbi_load(filename.c_str(), &width, &height, &source_depth, requested_depth),
        stbi_image_free,
    };

    if (!p_pixels) {
        const char* p_reason = stbi_failure_reason();
        throw engine_exception(engine_error_code::image_load_failed, p_reason ? p_reason : "");
    }

    const int  depth     = requested_depth == 0 ? source_depth : requested_depth;
    const auto byte_size = checked_byte_count(width, height, depth);

    std::vector<std::uint8_t> data(p_pixels.get(), p_pixels.get() + byte_size);
    return cpu_image(width, height, depth, std::move(data));
}

auto cpu_image::save(const std::filesystem::path& path, file_format format, int jpg_quality) const -> void {
    if (wz_empty())
        throw engine_exception(engine_error_code::image_empty_save, path.string());

    const auto resolved_format = format == file_format::from_extension ? file_format_from_extension(path) : format;
    const auto filename        = path.string();
    int        result{0};

    switch (resolved_format) {
    case file_format::bmp:
        result = stbi_write_bmp(filename.c_str(), m_width, m_height, m_depth, m_v_data.data());
        break;
    case file_format::png:
        result = stbi_write_png(filename.c_str(), m_width, m_height, m_depth, m_v_data.data(), image_write_stride(m_width, m_depth));
        break;
    case file_format::jpg:
        result = stbi_write_jpg(filename.c_str(), m_width, m_height, m_depth, m_v_data.data(), std::clamp(jpg_quality, 1, 100));
        break;
    case file_format::from_extension:
        throw engine_exception(engine_error_code::image_format_unresolved, path.string());
    }

    if (result == 0)
        throw engine_exception(engine_error_code::image_write_failed, path.string());
}
